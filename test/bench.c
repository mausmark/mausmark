// Benchmark harness — a hosted consumer (libc, unity build) mirroring the
// test runner.
//
// Output is two levels. First the pipelines a caller actually runs, which are
// the same two the README's Performance table reports: source -> AST
// (mm_parse) and source -> HTML (mm_parse + mm_render_html), each against a
// memory-copy baseline. This single-buffer copy is a hot-cache floor, not a
// target for constructing and retaining an AST. For real file boundaries use
// bench-ast-batch, which copies each document to its own destination.
// Then, nested under those, the parts each decomposes into.
//
// source -> AST is mm_parse, which produces MmDoc: the flat node array the
// renderers read directly. There is no second representation and no conversion
// on the render path.
//
// It calls mm_parse / mm_render_html directly (not mm_to_html) so the timed
// loop reuses one allocation instead of paying mm_to_html's per-call
// mmap/munmap of a fresh arena.
//
// Methodology: monotonic wall clock; per-rep iteration counts calibrated so
// each rep runs ~TARGET_SEC (the calibration loop doubles as warmup); REPS
// repetitions with median/best/worst reported and ratios taken from medians.
// Core migration and frequency noise on heterogeneous CPUs only average out
// over long runs — single short samples are not comparable run to run.
//
// ops/s is whole-fixture calls per second, derived from the same sample as the
// MB/s column (it is exactly the reciprocal of the us column, not a second
// measurement). Unlike MB/s it carries the fixture's size, so it compares only
// against runs on the same input.
//
// Build knobs (env vars for build.sh, composable):
//   PROF=1   ./build.sh bench   # -g -fno-omit-frame-pointer, still -O2
//   STATS=1  ./build.sh bench   # -DBENCH_STATS event counters (inline copies,
//                               # html_escape paths, buf_write calls); counting
//                               # build — do not record throughput from it
//
// Profiling hooks (an external sampler drives the loop):
//   MAUSMARK_PROF=<phase>[:count] ./markdown_bench <fixture>
//   # phase: scan | parse | render | combined; count absent/<=0 = run forever
//
// `sample <pid>` attributes at function level but collapses everything inlined
// into the phase entry. For line-level attribution set MAUSMARK_PCSAMP=1 with
// a finite count: a SIGPROF handler records the interrupted PC every ~1 ms of
// CPU and dumps a per-PC histogram (with the image load address) to stderr on
// exit. Symbolize with `llvm-symbolizer --obj=<bin>.dSYM/...` (inline-aware;
// build the dSYM via compile-then-link + dsymutil, since a one-step
// compile+link discards the DWARF-bearing object).
#include "base.h"

#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include "render.c"

#include "os.h"
#include "os.c"

#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <sys/time.h>
#include <dlfcn.h>

#define REPS       5
#define TARGET_SEC 0.25

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

// Read a whole file into a malloc'd buffer. Returns length, or -1 on error.
static long read_file(const char *path, char **out) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return -1; }
    rewind(f);
    char *buf = malloc((size_t)n);
    if (!buf) { fclose(f); return -1; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if ((long)got != n) { free(buf); return -1; }
    *out = buf;
    return n;
}

// Read all of stdin into a malloc'd buffer. A pipe is not seekable, so grow the
// buffer geometrically instead of stat-then-read. Returns length, or -1 on error.
static long read_stdin(char **out) {
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    if (!buf) return -1;
    for (;;) {
        if (len == cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); return -1; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, cap - len, stdin);
        len += got;
        if (got == 0) break;
    }
    if (ferror(stdin)) { free(buf); return -1; }
    *out = buf;
    return (long)len;
}

static volatile u32 g_sink = 0;

// Event-count table from the same C list used to generate JS constants.
#define MM_NODE_NAME(name, value) [MM_NODE_##name] = #name,
static const char *node_names[] = {
    MM_NODE_KINDS(MM_NODE_NAME)
};
#undef MM_NODE_NAME

static void count_nodes(MmDoc *doc, isize *by_type) {
    for (isize i = 0; i < doc->node_count; i += 1)
        if (doc->nodes[i].type < countof(node_names)) by_type[doc->nodes[i].type]++;
}

// In-process PC sampler (MAUSMARK_PCSAMP=1 with a finite MAUSMARK_PROF count):
// SIGPROF at ~1 ms CPU intervals records the interrupted PC; at exit the
// histogram prints symbol+offset per unique PC. `sample` collapses everything
// inlined into one frame — this keeps the address, so line-level attribution
// is one `atos -o markdown_bench -l <load addr>` away.
#define PCSAMP_MAX (1 << 20)
static uintptr_t g_pc[PCSAMP_MAX];
static volatile long g_pc_n = 0;

static void pcsamp_handler(int sig, siginfo_t *si, void *uap) {
    (void)sig; (void)si;
    ucontext_t *uc = (ucontext_t *)uap;
#if defined(__aarch64__) && defined(__APPLE__)
    uintptr_t pc = (uintptr_t)uc->uc_mcontext->__ss.__pc;
#else
    uintptr_t pc = 0; (void)uc;
#endif
    long i = g_pc_n;
    if (i < PCSAMP_MAX) { g_pc[i] = pc; g_pc_n = i + 1; }
}

static int cmp_uptr(const void *a, const void *b) {
    uintptr_t x = *(const uintptr_t *)a, y = *(const uintptr_t *)b;
    return (x > y) - (x < y);
}

static void pcsamp_start(void) {
    struct sigaction sa = {0};
    sa.sa_sigaction = pcsamp_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    struct itimerval it = {{0, 1000}, {0, 1000}}; // 1 ms CPU-time intervals
    setitimer(ITIMER_PROF, &it, NULL);
}

static void pcsamp_report(void) {
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_PROF, &off, NULL);
    long n = g_pc_n;
    if (!n) { fprintf(stderr, "pcsamp: no samples\n"); return; }
    qsort(g_pc, (size_t)n, sizeof(uintptr_t), cmp_uptr);
    Dl_info di;
    void *load = dladdr((void *)pcsamp_report, &di) ? di.dli_fbase : NULL;
    fprintf(stderr, "pcsamp: %ld samples, load addr %p (atos -o <bin> -l %p <addr>...)\n",
            n, load, load);
    // Aggregate identical PCs; print every unique PC with its count, sorted by
    // address (post-sort by count is the reader's job — keep the dump simple).
    for (long i = 0; i < n;) {
        long j = i;
        while (j < n && g_pc[j] == g_pc[i]) j++;
        const char *sym = "?";
        uintptr_t off2 = 0;
        if (dladdr((void *)g_pc[i], &di) && di.dli_sname) {
            sym = di.dli_sname;
            off2 = g_pc[i] - (uintptr_t)di.dli_saddr;
        }
        fprintf(stderr, "%6ld  %p  %s+%lu\n", j - i, (void *)g_pc[i], sym, (unsigned long)off2);
        i = j;
    }
}

// Calibrate iterations to ~TARGET_SEC (also warmup), then time REPS reps of
// STMT and store the median/best/worst MB/s. mb is bytes/MiB of the workload.
#define TIME_PHASE(med, lo, hi, STMT)                                          \
    do {                                                                       \
        long iters = 1;                                                        \
        for (;;) {                                                             \
            double t0 = now_sec();                                             \
            for (long i = 0; i < iters; i++) { STMT; }                         \
            double dt = now_sec() - t0;                                        \
            if (dt >= 0.05) { iters = (long)((double)iters * (TARGET_SEC / dt)) + 1; break; } \
            iters *= 2;                                                        \
        }                                                                      \
        double mbps[REPS];                                                     \
        for (int r = 0; r < REPS; r++) {                                       \
            double t0 = now_sec();                                             \
            for (long i = 0; i < iters; i++) { STMT; }                         \
            double dt = now_sec() - t0;                                        \
            if (dt <= 0.0) dt = 1e-9;                                          \
            mbps[r] = mb * (double)iters / dt;                                 \
        }                                                                      \
        qsort(mbps, REPS, sizeof(double), cmp_double);                         \
        (med) = mbps[REPS / 2]; (lo) = mbps[0]; (hi) = mbps[REPS - 1];         \
    } while (0)

int main(int argc, char **argv) {
    // `--cm` times the CommonMark dialect instead of Markdown. The two are peers
    // and each is meant to run at full speed, so the difference between these two
    // runs on one fixture is the measurement that says whether that holds -- not
    // a conformance number, a throughput one. Everything else about the run is
    // identical, including the HTML mode: the output convention is a separate
    // axis and mixing it in would attribute renderer work to the parse dialect.
    //
    // `--cm-html` is that separate axis: the CommonMark output convention, which
    // is a different amount of renderer work (entity decoding, and the soft-break
    // whitespace strip in html_escape_text). It composes with `--cm` rather than
    // implying it, so either can be timed without the other.
    MmDialect dialect = MM_DIALECT_MARKDOWN;
    MmHtmlMode hmode = MM_HTML_FRAGMENT;
    const char *path = NULL;
    for (int i = 1; i < argc; i += 1) {
        if (!strcmp(argv[i], "--cm")) dialect = MM_DIALECT_COMMONMARK;
        else if (!strcmp(argv[i], "--cm-html")) hmode = MM_HTML_FRAGMENT | MM_HTML_COMMONMARK;
        else path = argv[i];
    }
    if (!path) path = "test/cases/mobydick.md";
    int use_stdin = strcmp(path, "-") == 0;

    char *src = NULL;
    long n = use_stdin ? read_stdin(&src) : read_file(path, &src);
    if (n <= 0) {
        fprintf(stderr, "bench: cannot read %s\n", use_stdin ? "<stdin>" : path);
        return 1;
    }
    if (use_stdin) path = "<stdin>";
    String input = {(u8 *)src, (isize)n};

    // This parser's AST runs well above the source size; over-provision and let
    // the correctness gate below report if it is still short.
    isize arena_size = (isize)n * 128 + (1 << 20);
    int out_cap = (int)(n * 8 + 4096);
    void *arena = malloc((size_t)arena_size);
    char *out = malloc((size_t)out_cap);
    char *cp = malloc((size_t)n);
    if (!arena || !out || !cp) { fprintf(stderr, "bench: out of memory\n"); return 1; }

    // Correctness gate: one parse must succeed before timing anything.
    MmDoc *doc = mm_parse(input, arena, arena_size, dialect);
    if (!doc) { fprintf(stderr, "bench: parse failed (arena too small for %ld bytes)\n", n); return 1; }
    mm_render_html(doc, out, out_cap, hmode);

    // Profiling mode: a tight per-phase loop for an external sampler (samply/
    // sample/xctrace). MAUSMARK_PROF=[phase][:count] with phase one of
    // scan|parse|render|combined (bare count or empty phase = parse, the old
    // form). count absent or <= 0 => run forever; a finite count lets the
    // process exit so the sampler saves.
    {
        const char *prof = getenv("MAUSMARK_PROF");
        if (prof) {
            const char *colon = strchr(prof, ':');
            long reps = atol(colon ? colon + 1 : prof);
            const char *pcs = getenv("MAUSMARK_PCSAMP");
            int pcsamp = pcs && *pcs == '1' && reps > 0;
            if (pcsamp) pcsamp_start();
#define PROF_LOOP(STMT) do { \
        if (reps <= 0) for (;;) { STMT; } \
        else for (long i = 0; i < reps; i++) { STMT; } } while (0)
            switch (prof[0]) {
            case 's': PROF_LOOP({ Arena *la = arena_init(arena, arena_size);
                                  NlStop ns = scan_nl_stop(input, la);
                                  g_sink += ns.nl ? (u32)ns.nl[0] : 0u; }); break;
            case 'r': PROF_LOOP({ mm_render_html(doc, out, out_cap, hmode);
                                  g_sink += (u32)(u8)out[0]; }); break;
            case 'c': PROF_LOOP({ MmDoc *d = mm_parse(input, arena, arena_size, dialect);
                                  mm_render_html(d, out, out_cap, hmode);
                                  g_sink += (u32)(u8)out[0]; }); break;
            default:  PROF_LOOP({ MmDoc *d = mm_parse(input, arena, arena_size, dialect);
                                  g_sink += d ? 1u : 0u; }); break;
            }
#undef PROF_LOOP
            if (pcsamp) pcsamp_report();
            return 0;
        }
    }

    // Node stats.
    isize nodes = doc->node_count;
    isize node_sz = (isize)sizeof(MmNode);

    double mb = (double)n / (1024.0 * 1024.0);
    double parse_med, parse_lo, parse_hi;
    double rptr_med, rptr_lo, rptr_hi;
    double comb_med, comb_lo, comb_hi;
    double base_med, base_lo, base_hi;

    // Scan only: input -> nl/stop/special bitmaps (the stateless SIMD substrate,
    // the front of the parse in isolation). Content-independent throughput;
    // compare across the syntax-dense and prose fixtures.
    double scan_med, scan_lo, scan_hi;
    TIME_PHASE(scan_med, scan_lo, scan_hi,
               { Arena *la = arena_init(arena, arena_size);
                 NlStop ns = scan_nl_stop(input, la);
                 g_sink += ns.nl ? (u32)ns.nl[0] : 0u; });

    // Parse only (re-inits the arena each call).
    TIME_PHASE(parse_med, parse_lo, parse_hi,
               { MmDoc *d = mm_parse(input, arena, arena_size, dialect); g_sink += d ? 1u : 0u; });

    // Render only, pointer tree. Parse once and keep doc valid in the arena.
    doc = mm_parse(input, arena, arena_size, dialect);
    TIME_PHASE(rptr_med, rptr_lo, rptr_hi,
               { mm_render_html(doc, out, out_cap, hmode); g_sink += (u32)(u8)out[0]; });


    // Combined parse+render (reparses the arena; doc/f are stale after this).
    TIME_PHASE(comb_med, comb_lo, comb_hi,
               { MmDoc *d = mm_parse(input, arena, arena_size, dialect);
                 mm_render_html(d, out, out_cap, hmode);
                 g_sink += (u32)(u8)out[0]; });

    // Baseline: libc memcpy of the same input (cache-resident). The asm barrier
    // marks the destination observed so the compiler cannot elide the copy.
    TIME_PHASE(base_med, base_lo, base_hi,
               { memcpy(cp, src, (size_t)n); __asm__ volatile("" : : "r"(cp) : "memory"); });

    // Per-MB times (s/MB) for the ceiling model.
    double t_parse = 1.0 / parse_med;
    double t_rptr  = 1.0 / rptr_med;
    double render_share = t_rptr / (t_parse + t_rptr);

    // Node array size, straight off the parse result. One array is all there is:
    // a link's url/title/label are child nodes, so they are already counted.
    isize da_bytes = doc ? doc->node_count * (isize)sizeof(MmNode) + (isize)sizeof(MmDoc)
                         : 0;

    // Two levels: the two end-to-end pipelines a caller actually runs, then the
    // parts each decomposes into. "source -> AST" is mm_parse, which writes the
    // node array the renderers read directly -- there is no second representation
    // and nothing is converted between the two.
    double x_ast  = base_med / parse_med;
    double x_html = base_med / comb_med;

    printf("%s\n", path);
    printf("%ld bytes, %lld nodes, %d reps ~%.0f ms each\n\n",
           n, (long long)nodes, REPS, TARGET_SEC * 1e3);

    // Spread as +-% of the median rather than raw lo..hi: what the reader wants
    // from it is "is this run trustworthy", and a percentage answers that
    // without a second number to compare against.
    #define SPREAD(lo, hi, med) ((hi) - (lo)) / (2.0 * (med)) * 100.0

    printf("  source -> AST  %9.0f MB/s %8.1f us %8.0f ops/s  %6.1fx memcpy  +-%.1f%%\n",
           parse_med, mb / parse_med * 1e6, parse_med / mb, x_ast,
           SPREAD(parse_lo, parse_hi, parse_med));
    printf("  source -> HTML %9.0f MB/s %8.1f us %8.0f ops/s  %6.1fx memcpy  +-%.1f%%\n",
            comb_med, mb / comb_med * 1e6, comb_med / mb, x_html,
            SPREAD(comb_lo, comb_hi, comb_med));
    printf("  memcpy         %9.0f MB/s %8.1f us %8.0f ops/s                  +-%.1f%%\n\n",
           base_med, mb / base_med * 1e6, base_med / mb, SPREAD(base_lo, base_hi, base_med));

    printf("  AST\n");
    printf("    scan         %9.0f MB/s %8.1f us %8.0f ops/s  %5.0f%% of AST   +-%.1f%%\n",
           scan_med, mb / scan_med * 1e6, scan_med / mb,
           (1.0 / scan_med) / (1.0 / parse_med) * 100.0, SPREAD(scan_lo, scan_hi, scan_med));
    printf("    node memory  %9.0f KB                          %lld x %lld B, %.1fx input\n\n",
           (double)(nodes * node_sz) / 1024.0, (long long)nodes, (long long)node_sz,
           (double)(nodes * node_sz) / (double)n);

    printf("  HTML\n");
    printf("    render       %9.0f MB/s %8.1f us %8.0f ops/s  %5.0f%% of HTML  +-%.1f%%  (from a parsed doc)\n\n",
           rptr_med, mb / rptr_med * 1e6, rptr_med / mb, render_share * 100.0,
           SPREAD(rptr_lo, rptr_hi, rptr_med));

    printf("  node array\n");
    printf("    size         %9.0f KB                          %lld x %lld B, %.2f B/input-byte\n",
           (double)da_bytes / 1024.0, (long long)(doc ? doc->node_count : 0),
           (long long)sizeof(MmNode), (double)da_bytes / (double)n);

    #undef SPREAD

    // Event report: one fresh parse + render, counted. Histograms are free
    // (post-hoc walks); the BSTAT counters need a STATS=1 build.
    {
#ifdef BENCH_STATS
        mem_zero(&g_bstat, sizeof g_bstat);
#endif
        MmDoc *d1 = mm_parse(input, arena, arena_size, dialect);
        mm_render_html(d1, out, out_cap, hmode);

        // Arena header sits at the aligned start of the malloc'd buffer. The
        // main arena is double-ended: the head is the node array and nothing
        // else, the tail is everything else that outlives the parse (scan
        // bitmaps, link data, inline copies, render caches). Report both — head
        // alone would look like the parse got dramatically cheaper when work
        // merely moved to the other end.
        Arena *ar = (Arena *)(((uintptr_t)arena + 15) & ~(uintptr_t)15);
        isize head = ar->ptr - ar->base;
        isize tail = (ar->base + ar->size) - ar->end;
        printf("  arena\n");
        printf("    head         %9lld KB                          %.1fx input, nodes\n",
               (long long)(head / 1024), (double)head / (double)n);
        printf("    tail         %9lld KB                          %.1fx input, bitmaps/links/copies/caches\n",
               (long long)(tail / 1024), (double)tail / (double)n);
        printf("    used         %9lld KB                          %.1fx input, after parse+render\n\n",
               (long long)((head + tail) / 1024), (double)(head + tail) / (double)n);

        isize by_type[countof(node_names)] = {0};
        count_nodes(d1, by_type);
        printf("  node types  (%.1f B input per node)\n", (double)n / (double)nodes);
        for (isize k = 0; k < countof(node_names); k++)
            if (by_type[k]) printf("    %-16s %8lld\n", node_names[k], (long long)by_type[k]);

#ifdef BENCH_STATS
        printf("\n  event counters  (parse+render of one doc)\n");
        printf("    inline runs     %8llu single-segment, %llu multi-segment zero-copy, %llu arena copy (%llu B copied)\n",
               (unsigned long long)g_bstat.inline_single, (unsigned long long)g_bstat.inline_zero_copy,
               (unsigned long long)g_bstat.inline_copied, (unsigned long long)g_bstat.inline_copied_bytes);
        printf("    tokens out      %8llu (%.3f per input byte; the array reserves ~2)\n",
               (unsigned long long)g_bstat.inline_tokens, (double)g_bstat.inline_tokens / (double)n);
        printf("    plain leaves    %8llu (%llu B, %.1f%% of input)\n",
                (unsigned long long)g_bstat.inline_plain,
                (unsigned long long)g_bstat.inline_plain_bytes,
                100.0 * (double)g_bstat.inline_plain_bytes / (double)n);
        printf("    stop-map hop    %8llu tries, %llu hits (%.0f%%), %llu lines swallowed (%.1f per hit)\n",
               (unsigned long long)g_bstat.hop_tries, (unsigned long long)g_bstat.hop_hits,
               g_bstat.hop_tries ? 100.0 * (double)g_bstat.hop_hits / (double)g_bstat.hop_tries : 0.0,
               (unsigned long long)g_bstat.hop_lines,
               g_bstat.hop_hits ? (double)g_bstat.hop_lines / (double)g_bstat.hop_hits : 0.0);
        printf("    para lines      %8llu hopped, %llu through the per-line loop\n",
               (unsigned long long)g_bstat.hop_lines, (unsigned long long)g_bstat.hop_loop_lines);
        printf("    quoted lines    %8llu hopped inside a blockquote\n",
               (unsigned long long)g_bstat.quote_hop_lines);
        printf("    html_escape     %8llu calls (%llu bitmap-path, %llu len<16), %llu bytes in\n",
               (unsigned long long)g_bstat.esc_calls, (unsigned long long)g_bstat.esc_bitmap,
               (unsigned long long)g_bstat.esc_short, (unsigned long long)g_bstat.esc_bytes);
        printf("      candidates    %8llu examined, %llu escaped, %llu false '\"', %llu kept entity\n",
               (unsigned long long)g_bstat.esc_cand, (unsigned long long)g_bstat.esc_real,
               (unsigned long long)g_bstat.esc_fp_quote, (unsigned long long)g_bstat.esc_fp_entity);
        printf("    buf_write       %8llu calls, %llu bytes (%.1f B/call)\n",
               (unsigned long long)g_bstat.buf_writes, (unsigned long long)g_bstat.buf_bytes,
               g_bstat.buf_writes ? (double)g_bstat.buf_bytes / (double)g_bstat.buf_writes : 0.0);
        printf("    entity_len      %8llu calls\n", (unsigned long long)g_bstat.entity_checks);
#endif
    }

    (void)g_sink;
    free(cp); free(out); free(arena); free(src);
    return 0; // informational, like the conformance check
}

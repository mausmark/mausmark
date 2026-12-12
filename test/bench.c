// Benchmark harness — a hosted consumer (libc, unity build) mirroring the
// test runner.
//
// Output: the pipelines a caller actually runs, source -> AST (mm_parse) and
// source -> HTML (mm_parse + mm_render_html), the render step between them
// (AST -> HTML, from an already-parsed document), and a memory-copy baseline.
// The single-buffer copy is a hot-cache floor, not a target for constructing
// and retaining an AST; for real file boundaries use bench-ast-batch. Then the
// arena footprint and the node-type histogram, and with --stats the counters.
//
// source -> AST is mm_parse, which produces MmDoc: the flat node array the
// renderers read directly. There is no second representation and no conversion
// on the render path.
//
// It calls mm_parse / mm_render_html directly (not mm_to_html) so the timed
// loop reuses one allocation instead of paying mm_to_html's per-call
// mmap/munmap of a fresh arena.
//
// Methodology: monotonic wall clock. Each phase calibrates a batch to
// ~BATCH_SEC (the calibration doubles as warmup), then times SAMPLES batches;
// a sample is the batch time per call. The table reports p50 first, then
// min, mean, p99 and max; MiB/s, ops/s (whole-fixture calls per second) and
// the memcpy ratio come from p50. The tail
// (p99, max) is where scheduler and frequency noise shows: compare p50s, and
// distrust a run whose p99 is far from its p50. bench-layout parses the MiB/s
// column.
//
// --svg=PATH also writes the per-phase distributions as an SVG: each phase on
// a scale relative to its own p50, with every sample, so spread compares across
// phases of different cost.
//
// Composable build modifiers:
//   ./build.sh bench --profile # -g -fno-omit-frame-pointer, still -O2
//   ./build.sh bench --stats   # -DBENCH_STATS event counters (inline copies,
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
#include <math.h>
#include <signal.h>
#include <sys/time.h>
#include <dlfcn.h>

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

static MmDoc *bench_parse(String input, void *arena, isize size, MmParseMode dialect) {
    MmDoc *doc = mm_parse(input, arena, size, dialect);
    if (!doc) {
        fprintf(stderr, "bench: parse failed (%lld input bytes)\n", (long long)input.len);
        exit(1);
    }
    return doc;
}

static void bench_render(MmDoc *doc, char *out, isize cap, MmHtmlMode mode) {
    isize written = mm_render_html(doc, out, cap, mode);
    if (written < 0) {
        fprintf(stderr, "bench: render failed (output capacity %lld bytes)\n", (long long)cap);
        exit(1);
    }
    g_sink += (u32)written;
    __asm__ volatile("" : : "r"(out) : "memory");
}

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

#define SAMPLES   200
#define BATCH_SEC 0.005

// Distribution of one phase, in microseconds per call; `us` sorted ascending.
typedef struct { const char *name; double us[SAMPLES]; double min, p25, p50, mean, p75, p99, max; } Phase;

// Nearest-rank percentile of the sorted samples.
static double phase_pct(const Phase *ph, int p) { return ph->us[(SAMPLES * p + 99) / 100 - 1]; }

static void phase_stats(Phase *ph) {
    double sum = 0;
    for (int i = 0; i < SAMPLES; i++) sum += ph->us[i];
    qsort(ph->us, SAMPLES, sizeof(double), cmp_double);
    ph->min = ph->us[0]; ph->max = ph->us[SAMPLES - 1]; ph->mean = sum / SAMPLES;
    ph->p25 = phase_pct(ph, 25); ph->p50 = phase_pct(ph, 50);
    ph->p75 = phase_pct(ph, 75); ph->p99 = phase_pct(ph, 99);
}

// Each phase on its own scale relative to its p50, shared across rows so spread
// compares between phases of different cost. The axis ends past the largest
// p99; a max beyond it gets an arrow. Light and dark themes via CSS.
static int write_svg(const char *svg_path, const char *path, long n, Phase **ph, int count) {
    FILE *f = fopen(svg_path, "w");
    if (!f) return 0;
    double lo = 0, hi = 0;
    for (int k = 0; k < count; k++) {
        double a = (ph[k]->min / ph[k]->p50 - 1) * 100, b = (ph[k]->p99 / ph[k]->p50 - 1) * 100;
        if (a < lo) lo = a;
        if (b > hi) hi = b;
    }
    hi = hi * 1.15 + 1;
    lo -= 1;
    const double left = 250, right = 680, row = 38, width = 880;
    double height = 60 + row * count + 60;
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
#define X(v) (left + ((v) < lo ? 0 : (v) > hi ? hi - lo : (v) - lo) / (hi - lo) * (right - left))
#define REL(k, v) (((v) / ph[k]->p50 - 1) * 100)
    fprintf(f, "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %.0f %.0f\" width=\"%.0f\" height=\"%.0f\" "
               "font-family=\"ui-monospace, SFMono-Regular, Menlo, monospace\" font-size=\"12\">\n", width, height, width, height);
    fprintf(f, "<style>svg{background:#fff;color:#1c1c1e} text{fill:currentColor} .title{font-weight:600} "
               ".head,.legend,.tick{fill:#6e6e73} .tick{text-anchor:middle;font-size:10px} .end{text-anchor:end} "
               ".p50v{text-anchor:end;font-weight:600} .axis{stroke:#8e8e93} .wick{stroke:#3a6ea5;stroke-width:1.5;fill:none} "
               ".box{fill:#3a6ea5;fill-opacity:.35;stroke:#3a6ea5} .p50{stroke:#1c1c1e;stroke-width:2} "
               ".p99{stroke:#c0392b;stroke-width:2} .mean{fill:#fff;stroke:#1c1c1e} .dot{fill:#3a6ea5;fill-opacity:.5} "
               "@media (prefers-color-scheme:dark){svg{background:#1c1c1e;color:#f2f2f7} .p50{stroke:#f2f2f7} "
               ".mean{fill:#1c1c1e;stroke:#f2f2f7}}</style>\n");
    fprintf(f, "<text x=\"20\" y=\"26\" class=\"title\">%s · %ld bytes · %d samples per phase</text>\n", base, n, SAMPLES);
    fprintf(f, "<text x=\"%.0f\" y=\"50\" class=\"head end\">p50</text>"
               "<text x=\"%.0f\" y=\"50\" class=\"head\">time relative to the phase's p50</text>"
               "<text x=\"%.0f\" y=\"50\" class=\"head end\">p99</text>"
               "<text x=\"%.0f\" y=\"50\" class=\"head end\">max (µs)</text>\n", left - 20, left, right + 90, right + 170);
    double y = 60;
    for (int k = 0; k < count; k++) {
        const Phase *p = ph[k];
        double m = y + row / 2;
        fprintf(f, "<text x=\"20\" y=\"%.1f\">%s</text><text x=\"%.0f\" y=\"%.1f\" class=\"p50v\">%.2f µs</text>\n",
                m + 4, p->name, left - 20, m + 4, p->p50);
        fprintf(f, "<line x1=\"%.1f\" x2=\"%.1f\" y1=\"%.1f\" y2=\"%.1f\" class=\"wick\"/>\n",
                X(REL(k, p->min)), X(REL(k, p->max)), m, m);
        if (REL(k, p->max) > hi)
            fprintf(f, "<path d=\"M%.1f %.1f L%.1f %.1f L%.1f %.1f\" class=\"wick\"/>\n",
                    right + 2, m - 4, right + 8, m, right + 2, m + 4);
        double x1 = X(REL(k, p->p25)), x3 = X(REL(k, p->p75));
        fprintf(f, "<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" class=\"box\"/>\n",
                x1, y + 9, x3 - x1 > 1 ? x3 - x1 : 1, row - 18);
        fprintf(f, "<line x1=\"%.1f\" x2=\"%.1f\" y1=\"%.1f\" y2=\"%.1f\" class=\"p50\"/>\n", X(0.0), X(0.0), y + 6, y + row - 6);
        fprintf(f, "<line x1=\"%.1f\" x2=\"%.1f\" y1=\"%.1f\" y2=\"%.1f\" class=\"p99\"/>\n",
                X(REL(k, p->p99)), X(REL(k, p->p99)), y + 10, y + row - 10);
        fprintf(f, "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"2.5\" class=\"mean\"/>\n", X(REL(k, p->mean)), m);
        for (int r = 0; r < SAMPLES; r++)
            fprintf(f, "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"0.9\" class=\"dot\"/>", X(REL(k, p->us[r])), y + row - 3);
        fprintf(f, "\n<text x=\"%.0f\" y=\"%.1f\" class=\"end\">%.2f</text><text x=\"%.0f\" y=\"%.1f\" class=\"end\">%.2f</text>\n",
                right + 90, m + 4, p->p99, right + 170, m + 4, p->max);
        y += row;
    }
    double range = hi - lo, step = range > 120 ? 50 : range > 40 ? 20 : range > 15 ? 5 : 2;
    fprintf(f, "<line x1=\"%.0f\" x2=\"%.0f\" y1=\"%.1f\" y2=\"%.1f\" class=\"axis\"/>\n", left, right, y + 4, y + 4);
    for (double t = ceil(lo / step) * step; t <= hi; t += step)
        fprintf(f, "<line x1=\"%.1f\" x2=\"%.1f\" y1=\"%.1f\" y2=\"%.1f\" class=\"axis\"/>"
                   "<text x=\"%.1f\" y=\"%.1f\" class=\"tick\">%+.0f%%</text>\n", X(t), X(t), y + 4, y + 8, X(t), y + 20, t + 0.0);
    fprintf(f, "<text x=\"20\" y=\"%.1f\" class=\"legend\">wick min..max (arrow: max beyond axis) · box p25..p75 · "
               "bar p50 · red tick p99 · circle mean · dots: every sample</text>\n</svg>\n", y + 44);
#undef X
#undef REL
    return fclose(f) == 0;
}

// Calibrate a batch to ~BATCH_SEC (the calibration doubles as warmup), then
// time SAMPLES batches of STMT.
#define TIME_PHASE(ph, STMT)                                                   \
    do {                                                                       \
        long iters = 1;                                                        \
        for (;;) {                                                             \
            double t0 = now_sec();                                             \
            for (long i = 0; i < iters; i++) { STMT; }                         \
            double dt = now_sec() - t0;                                        \
            if (dt >= 0.05) { iters = (long)((double)iters * (BATCH_SEC / dt)) + 1; break; } \
            iters *= 2;                                                        \
        }                                                                      \
        for (int r = 0; r < SAMPLES; r++) {                                    \
            double t0 = now_sec();                                             \
            for (long i = 0; i < iters; i++) { STMT; }                         \
            (ph).us[r] = (now_sec() - t0) / (double)iters * 1e6;               \
        }                                                                      \
        phase_stats(&(ph));                                                    \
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
    MmParseMode dialect = MM_DIALECT_MARKDOWN;
    MmHtmlMode hmode = MM_HTML_FRAGMENT;
    const char *path = NULL, *svg = NULL;
    for (int i = 1; i < argc; i += 1) {
        if (!strncmp(argv[i], "--svg=", 6)) svg = argv[i] + 6;
        else if (!strcmp(argv[i], "--cm")) dialect = MM_DIALECT_COMMONMARK;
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
    isize out_cap = (isize)n * 8 + 4096;
    void *arena = malloc((size_t)arena_size);
    char *out = malloc((size_t)out_cap);
    char *cp = malloc((size_t)n);
    if (!arena || !out || !cp) { fprintf(stderr, "bench: out of memory\n"); return 1; }

    MmDoc *doc = bench_parse(input, arena, arena_size, dialect);
    const char *prof = getenv("MAUSMARK_PROF");
    if (!prof || prof[0] == 'r' || prof[0] == 'c') {
        // Match the CLI's output ceiling. Grow only before sampling.
        const isize limit = (isize)n * 64 + (1 << 16);
        while (mm_render_html(doc, out, out_cap, hmode) < 0) {
            if (out_cap == limit) {
                fprintf(stderr, "bench: render failed at output limit (%lld bytes)\n", (long long)limit);
                return 1;
            }
            out_cap = out_cap > limit / 2 ? limit : out_cap * 2;
            char *grown = realloc(out, (size_t)out_cap);
            if (!grown) { fprintf(stderr, "bench: out of memory\n"); return 1; }
            out = grown;
        }
    }

    // Profiling mode: a tight per-phase loop for an external sampler (samply/
    // sample/xctrace). MAUSMARK_PROF=[phase][:count] with phase one of
    // scan|parse|render|combined (bare count or empty phase = parse, the old
    // form). count absent or <= 0 => run forever; a finite count lets the
    // process exit so the sampler saves.
    {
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
            case 'r': PROF_LOOP(bench_render(doc, out, out_cap, hmode)); break;
            case 'c': PROF_LOOP({ MmDoc *d = bench_parse(input, arena, arena_size, dialect);
                                  bench_render(d, out, out_cap, hmode); }); break;
            default:  PROF_LOOP({ MmDoc *d = bench_parse(input, arena, arena_size, dialect);
                                  g_sink += (u32)d->node_count; }); break;
            }
#undef PROF_LOOP
            if (pcsamp) pcsamp_report();
            return 0;
        }
    }

    // Node stats.
    isize nodes = doc->node_count;
    isize node_sz = (isize)sizeof(MmNode);

    static Phase parse = {.name = "source → AST"}, render = {.name = "AST → HTML"},
                 comb = {.name = "source → HTML"}, base = {.name = "memcpy"};

    // Parse only (re-inits the arena each call).
    TIME_PHASE(parse,
               { MmDoc *d = bench_parse(input, arena, arena_size, dialect); g_sink += (u32)d->node_count; });

    // Render only. Parse once and keep doc valid in the arena.
    doc = bench_parse(input, arena, arena_size, dialect);
    TIME_PHASE(render, bench_render(doc, out, out_cap, hmode));


    // Combined parse+render (reparses the arena; doc/f are stale after this).
    TIME_PHASE(comb,
               { MmDoc *d = bench_parse(input, arena, arena_size, dialect);
                 bench_render(d, out, out_cap, hmode); });

    // Baseline: libc memcpy of the same input (cache-resident). The asm barrier
    // marks the destination observed so the compiler cannot elide the copy.
    TIME_PHASE(base,
               { memcpy(cp, src, (size_t)n); __asm__ volatile("" : : "r"(cp) : "memory"); });

    const char *dname = dialect == MM_DIALECT_COMMONMARK ? "CommonMark" : "Markdown";
    const char *hname = (hmode & MM_HTML_COMMONMARK) ? "CommonMark HTML" : "Markdown HTML";
    printf("%s\n", path);
    printf("%ld bytes, %lld nodes, %s -> %s, %d samples of ~%.0f ms per phase\n\n",
           n, (long long)nodes, dname, hname, SAMPLES, BATCH_SEC * 1e3);
    // One header, one format: the columns line up by construction.
    printf("  %-16s %8s   %8s %8s %8s %8s %9s %10s %9s\n",
           "us per call", "p50", "min", "mean", "p99", "max", "MiB/s", "ops/s", "x memcpy");
#define ROW(label, ph, ratio) \
    printf("  %-16s %8.2f   %8.2f %8.2f %8.2f %8.2f %9.0f %10.0f %9s\n", label, (ph).p50, (ph).min, \
           (ph).mean, (ph).p99, (ph).max, (double)n / 1048576.0 / ((ph).p50 * 1e-6), 1e6 / (ph).p50, ratio)
    char a[16], c[16];
    snprintf(a, sizeof a, "%.1f", parse.p50 / base.p50);
    snprintf(c, sizeof c, "%.1f", comb.p50 / base.p50);
    ROW("source -> AST", parse, a);
    ROW("AST -> HTML", render, "");
    ROW("source -> HTML", comb, c);
    ROW("memcpy", base, "1.0");
#undef ROW
    printf("\n");

    // Event report: one fresh parse + render, counted. Histograms are free
    // (post-hoc walks); the BSTAT counters need a build with --stats.
    {
#ifdef BENCH_STATS
        mem_zero(&g_bstat, sizeof g_bstat);
#endif
        MmDoc *d1 = bench_parse(input, arena, arena_size, dialect);
        bench_render(d1, out, out_cap, hmode);

        // Arena header sits at the aligned start of the malloc'd buffer. The
        // main arena is double-ended: the head is the node array and nothing
        // else, the tail is everything else that outlives the parse (scan
        // bitmaps, link data, inline copies, render caches). Report both — head
        // alone would look like the parse got dramatically cheaper when work
        // merely moved to the other end.
        Arena *ar = (Arena *)(((uintptr_t)arena + 15) & ~(uintptr_t)15);
        isize head = ar->ptr - ar->base;
        isize tail = (ar->base + ar->size) - ar->end;
        printf("  %-12s %12s %10s\n", "memory", "bytes", "x input");
        printf("  arena head   %12lld %10.2f   node array: %lld nodes x %lld B\n", (long long)head,
               (double)head / (double)n, (long long)nodes, (long long)node_sz);
        printf("  arena tail   %12lld %10.2f   bitmaps, links, copies, render caches\n", (long long)tail, (double)tail / (double)n);
        printf("  arena used   %12lld %10.2f   after parse + render\n\n", (long long)(head + tail), (double)(head + tail) / (double)n);

        isize by_type[countof(node_names)] = {0};
        count_nodes(d1, by_type);
        printf("  node types   %.1f input bytes per node\n", (double)n / (double)nodes);
        int col = 0;
        for (isize k = 0; k < countof(node_names); k++) {
            if (!by_type[k]) continue;
            printf("%s%-12s %7lld", col % 4 ? "   " : "  ", node_names[k], (long long)by_type[k]);
            if (++col % 4 == 0) printf("\n");
        }
        if (col % 4) printf("\n");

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

    if (svg) {
        Phase *phases[] = {&parse, &render, &comb, &base};
        if (!write_svg(svg, path, n, phases, (int)countof(phases))) {
            fprintf(stderr, "bench: cannot write %s\n", svg);
            return 1;
        }
        printf("\n  distributions written to %s\n", svg);
    }
    (void)g_sink;
    free(cp); free(out); free(arena); free(src);
    return 0; // informational, like the conformance check
}

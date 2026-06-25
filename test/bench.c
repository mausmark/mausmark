// Benchmark harness — a hosted consumer (libc) that links the core (core.o),
// mirroring the test runner. Measures parse/render throughput against a
// memory-copy baseline. Target: parser within 10x of memcpy speed (AGENTS.md).
//
// It calls md_parse / md_render_html directly (not md_to_html) so the timed
// loop reuses one allocation instead of paying md_to_html's per-call
// mmap/munmap of a fresh arena.
//
// Stage-1 SoA evaluation: the phases below split parse from render and add a
// flat (struct-of-arrays) render path, so the render-side ceiling of an AST
// layout change can be measured before committing to a direct-build rewrite.
//
// Methodology: monotonic wall clock; per-rep iteration counts calibrated so
// each rep runs ~TARGET_SEC (the calibration loop doubles as warmup); REPS
// repetitions with median/best/worst reported and ratios taken from medians.
// Core migration and frequency noise on heterogeneous CPUs only average out
// over long runs — single short samples are not comparable run to run.
#include "../os.c"  // unity build: pull in the core so md_parse/etc inline here
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static volatile u32 g_sink = 0;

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
    const char *path = argc > 1 ? argv[1] : "test/cases/syntax.text";

    char *src = NULL;
    long n = read_file(path, &src);
    if (n <= 0) { fprintf(stderr, "bench: cannot read %s\n", path); return 1; }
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
    Node *doc = md_parse(input, arena, arena_size);
    if (!doc) { fprintf(stderr, "bench: parse failed (arena too small for %ld bytes)\n", n); return 1; }
    md_render_html(doc, out, out_cap, MD_HTML_FRAGMENT);

    // Profiling mode: tight parse loop for an external sampler (samply/sample/
    // xctrace). MAUSMARK_PROF is an iteration count (0 or non-numeric => run
    // forever); a finite count lets the process exit so the sampler saves.
    {
        const char *prof = getenv("MAUSMARK_PROF");
        if (prof) {
            long reps = atol(prof);
            if (reps <= 0) for (;;) { Node *d = md_parse(input, arena, arena_size); g_sink += d ? 1u : 0u; }
            for (long i = 0; i < reps; i++) { Node *d = md_parse(input, arena, arena_size); g_sink += d ? 1u : 0u; }
            return 0;
        }
    }

    // Node stats.
    isize nodes = md_node_count(doc);
    isize node_sz = md_node_size();

#ifdef MD_FLAT_PROTO
    // Flat-render correctness gate: must equal the pointer renderer byte-for-byte.
    char *out2 = malloc((size_t)out_cap);
    isize flat_size = nodes * 64 + (1 << 16);
    void *flat_scratch = malloc((size_t)flat_size);
    if (!out2 || !flat_scratch) { fprintf(stderr, "bench: out of memory (flat)\n"); return 1; }
    MdFlat *f = md_flatten(doc, flat_scratch, flat_size);
    if (!f) { fprintf(stderr, "bench: flatten failed\n"); return 1; }
    md_render_flat(f, out2, out_cap, MD_HTML_FRAGMENT);
    int flat_ok = (strlen(out) == strlen(out2)) && memcmp(out, out2, strlen(out)) == 0;
    double rflat_med, rflat_lo, rflat_hi;
    double flat_med, flat_lo, flat_hi;
#endif

    double mb = (double)n / (1024.0 * 1024.0);
    double parse_med, parse_lo, parse_hi;
    double rptr_med, rptr_lo, rptr_hi;
    double comb_med, comb_lo, comb_hi;
    double base_med, base_lo, base_hi;

    // Classify pre-pass only (cost isolation within parse).
    double cls_med, cls_lo, cls_hi;
    TIME_PHASE(cls_med, cls_lo, cls_hi,
               { g_sink += (u32)md_classify_only(input, arena, arena_size); });

    // Parse only (re-inits the arena each call).
    TIME_PHASE(parse_med, parse_lo, parse_hi,
               { Node *d = md_parse(input, arena, arena_size); g_sink += d ? 1u : 0u; });

    // Render only, pointer tree. Parse once and keep doc valid in the arena.
    doc = md_parse(input, arena, arena_size);
    TIME_PHASE(rptr_med, rptr_lo, rptr_hi,
               { md_render_html(doc, out, out_cap, MD_HTML_FRAGMENT); g_sink += (u32)(u8)out[0]; });

#ifdef MD_FLAT_PROTO
    // Render only, flat SoA. Flatten once, then time the linear walk.
    f = md_flatten(doc, flat_scratch, flat_size);
    TIME_PHASE(rflat_med, rflat_lo, rflat_hi,
               { md_render_flat(f, out2, out_cap, MD_HTML_FRAGMENT); g_sink += (u32)(u8)out2[0]; });

    // Flatten only (the prototype's extra pass).
    TIME_PHASE(flat_med, flat_lo, flat_hi,
               { MdFlat *g = md_flatten(doc, flat_scratch, flat_size); g_sink += g ? 1u : 0u; });
#endif

    // Combined parse+render (reparses the arena; doc/f are stale after this).
    TIME_PHASE(comb_med, comb_lo, comb_hi,
               { Node *d = md_parse(input, arena, arena_size);
                 md_render_html(d, out, out_cap, MD_HTML_FRAGMENT);
                 g_sink += (u32)(u8)out[0]; });

    // Baseline: libc memcpy of the same input (cache-resident). The asm barrier
    // marks the destination observed so the compiler cannot elide the copy.
    TIME_PHASE(base_med, base_lo, base_hi,
               { memcpy(cp, src, (size_t)n); __asm__ volatile("" : : "r"(cp) : "memory"); });

    // Per-MB times (s/MB) for the ceiling model.
    double t_parse = 1.0 / parse_med;
    double t_rptr  = 1.0 / rptr_med;
    double render_share = t_rptr / (t_parse + t_rptr);

    printf("input:        %ld bytes (%s)\n", n, path);
    printf("nodes:        %lld (sizeof Node = %lld B)\n", (long long)nodes, (long long)node_sz);
    printf("reps:         %d, ~%.0f ms each\n", REPS, TARGET_SEC * 1e3);
    printf("\n");
    printf("classify:     %9.2f MB/s median (%.2f..%.2f), %.3f us/doc  (%.0f%% of parse)\n",
           cls_med, cls_lo, cls_hi, mb / cls_med * 1e6, (1.0 / cls_med) / (1.0 / parse_med) * 100.0);
    printf("parse only:   %9.2f MB/s median (%.2f..%.2f), %.3f us/doc\n",
           parse_med, parse_lo, parse_hi, mb / parse_med * 1e6);
    printf("render ptr:   %9.2f MB/s median (%.2f..%.2f), %.3f us/doc\n",
           rptr_med, rptr_lo, rptr_hi, mb / rptr_med * 1e6);
#ifdef MD_FLAT_PROTO
    printf("render flat:  %9.2f MB/s median (%.2f..%.2f), %.3f us/doc  [%s]\n",
           rflat_med, rflat_lo, rflat_hi, mb / rflat_med * 1e6,
           flat_ok ? "byte-identical" : "MISMATCH");
    printf("flatten:      %9.2f MB/s median (%.2f..%.2f), %.3f us/doc\n",
           flat_med, flat_lo, flat_hi, mb / flat_med * 1e6);
#endif
    printf("parse+render: %9.2f MB/s median (%.2f..%.2f), %.3f us/doc\n",
           comb_med, comb_lo, comb_hi, mb / comb_med * 1e6);
    printf("memcpy:       %9.2f MB/s median (%.2f..%.2f)\n",
           base_med, base_lo, base_hi);
    printf("\n");
    printf("render share R:        %.1f%% of parse+render time\n", render_share * 100.0);
#ifdef MD_FLAT_PROTO
    printf("flat render speedup:   %.2fx vs pointer render\n", rflat_med / rptr_med);
#endif
    printf("node memory (AoS):     %.0f KB  (%lld nodes x %lld B)\n",
           (double)(nodes * node_sz) / 1024.0, (long long)nodes, (long long)node_sz);
    printf("ratio:        %.2fx of median memcpy (target <10x) %s\n",
           base_med / comb_med, base_med / comb_med < 10.0 ? "OK" : "OVER TARGET");

    (void)g_sink;
#ifdef MD_FLAT_PROTO
    free(flat_scratch); free(out2);
#endif
    free(cp); free(out); free(arena); free(src);
    return 0; // informational, like the conformance check
}

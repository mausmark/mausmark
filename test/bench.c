// Benchmark harness — a hosted consumer (libc) that links the core (core.o),
// mirroring the test runner. Measures parse+render throughput against a
// memory-copy baseline. Target: parser within 10x of memcpy speed (AGENTS.md).
//
// It calls md_parse / md_render_html directly (not md_to_html) so the timed
// loop reuses one allocation instead of paying md_to_html's per-call
// mmap/munmap of a fresh arena.
//
// Methodology: monotonic wall clock; per-rep iteration counts calibrated so
// each rep runs ~TARGET_SEC (the calibration loop doubles as warmup, for the
// memcpy phase too); REPS repetitions with median/best/worst reported and the
// ratio taken from medians. Core migration and frequency noise on heterogeneous
// CPUs only average out over long runs — single short samples are not
// comparable run to run.
#include "../markdown.h"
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

    volatile u32 sink = 0;
    double mb = (double)n / (1024.0 * 1024.0);

    // Parse phase: calibrate iterations to ~TARGET_SEC per rep (doubles as
    // warmup), then measure REPS reps.
    long parse_iters = 1;
    for (;;) {
        double t0 = now_sec();
        for (long i = 0; i < parse_iters; i++) {
            Node *d = md_parse(input, arena, arena_size);
            md_render_html(d, out, out_cap, MD_HTML_FRAGMENT);
            sink += (u32)(u8)out[0];
        }
        double dt = now_sec() - t0;
        if (dt >= 0.05) {
            parse_iters = (long)((double)parse_iters * (TARGET_SEC / dt)) + 1;
            break;
        }
        parse_iters *= 2;
    }

    double parse_mbps[REPS];
    for (int r = 0; r < REPS; r++) {
        double t0 = now_sec();
        for (long i = 0; i < parse_iters; i++) {
            Node *d = md_parse(input, arena, arena_size);
            md_render_html(d, out, out_cap, MD_HTML_FRAGMENT);
            sink += (u32)(u8)out[0];
        }
        double dt = now_sec() - t0;
        if (dt <= 0.0) dt = 1e-9;
        parse_mbps[r] = mb * (double)parse_iters / dt;
    }

    // Baseline: libc memcpy of the same input (cache-resident), so the parser is
    // compared against copying the exact bytes it processes. The asm barrier
    // marks the destination as observed so the compiler cannot elide the copy.
    long base_iters = 1;
    for (;;) {
        double t0 = now_sec();
        for (long i = 0; i < base_iters; i++) {
            memcpy(cp, src, (size_t)n);
            __asm__ volatile("" : : "r"(cp) : "memory");
        }
        double dt = now_sec() - t0;
        if (dt >= 0.05) {
            base_iters = (long)((double)base_iters * (TARGET_SEC / dt)) + 1;
            break;
        }
        base_iters *= 2;
    }

    double base_mbps[REPS];
    for (int r = 0; r < REPS; r++) {
        double t0 = now_sec();
        for (long i = 0; i < base_iters; i++) {
            memcpy(cp, src, (size_t)n);
            __asm__ volatile("" : : "r"(cp) : "memory");
        }
        double dt = now_sec() - t0;
        if (dt <= 0.0) dt = 1e-9;
        base_mbps[r] = mb * (double)base_iters / dt;
    }

    qsort(parse_mbps, REPS, sizeof(double), cmp_double);
    qsort(base_mbps, REPS, sizeof(double), cmp_double);
    double parse_med = parse_mbps[REPS / 2];
    double base_med = base_mbps[REPS / 2];
    double ratio = base_med / parse_med;

    printf("input:        %ld bytes (%s)\n", n, path);
    printf("reps:         %d x %ld iters (~%.0f ms each)\n", REPS, parse_iters, TARGET_SEC * 1e3);
    printf("parse+render: %.2f MB/s median (%.2f..%.2f), %.3f us/doc\n",
           parse_med, parse_mbps[0], parse_mbps[REPS - 1], mb / parse_med * 1e6);
    printf("memcpy:       %.2f MB/s median (%.2f..%.2f), same input\n",
           base_med, base_mbps[0], base_mbps[REPS - 1]);
    printf("ratio:        %.2fx of median memcpy (target <10x) %s\n",
           ratio, ratio < 10.0 ? "OK" : "OVER TARGET");

    (void)sink;
    free(cp); free(out); free(arena); free(src);
    return 0; // informational, like the conformance check
}

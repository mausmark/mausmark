// Memcpy-relative benchmark for lex. Times the single-pass lexer against a libc
// memcpy of the same bytes, so throughput is reported as a ratio to the memory-
// bandwidth floor, swept across chunk sizes. Methodology mirrors test/bench.c.
#include "base.h"
#include "lexer.c"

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
    if (n <= 0) { fprintf(stderr, "lexbench: cannot read %s\n", path); return 1; }
    String input = {(u8 *)src, (isize)n};

    // Token arena: worst case ~4 tokens/byte (see lex_n); over-provisioned.
    isize arena_size = (isize)(n * 4 + 1024) * (isize)sizeof(Token);
    void *arena_buf = malloc((size_t)arena_size);
    char *cp = malloc((size_t)n);
    if (!arena_buf || !cp) { fprintf(stderr, "lexbench: out of memory\n"); return 1; }

    // Profiling mode: a tight lex loop for an external sampler (samply/sample/
    // xctrace), same convention as test/bench.c. MAUSMARK_PROF is an iteration
    // count (0 or non-numeric => run forever); a finite count lets the process
    // exit so the sampler saves.
    {
        const char *prof = getenv("MAUSMARK_PROF");
        if (prof) {
            long reps = atol(prof);
            if (reps <= 0) for (;;) { Arena *a = arena_init(arena_buf, arena_size); TokenStream s = lex(input, a); g_sink += (u32)s.count; }
            for (long i = 0; i < reps; i++) { Arena *a = arena_init(arena_buf, arena_size); TokenStream s = lex(input, a); g_sink += (u32)s.count; }
            return 0;
        }
    }

    // Correctness gate + report token count.
    Arena *a0 = arena_init(arena_buf, arena_size);
    TokenStream s0 = lex(input, a0);
    if (s0.oom) { fprintf(stderr, "lexbench: arena too small\n"); return 1; }

    double mb = (double)n / (1024.0 * 1024.0);
    double base_med, base_lo, base_hi;
    TIME_PHASE(base_med, base_lo, base_hi,
               { memcpy(cp, src, (size_t)n); g_sink += (u32)(u8)cp[0]; });

    printf("input:     %ld bytes (%s)\n", n, path);
    printf("tokens:    %ld\n", (long)s0.count);
    printf("reps:      %d, ~%.0f ms each\n\n", REPS, TARGET_SEC * 1e3);
    printf("memcpy:    %9.2f MB/s\n\n", base_med);

    isize chunks[] = {64, 256, 1024, 4096, 16384, 65536};
    printf("lex (inline tokens):\n chunk      MB/s (med)        us/doc   xmemcpy\n");
    for (int ci = 0; ci < (int)(sizeof chunks / sizeof chunks[0]); ci++) {
        isize ch = chunks[ci];
        double med, lo, hi;
        TIME_PHASE(med, lo, hi,
                   { Arena *a = arena_init(arena_buf, arena_size);
                     TokenStream s = lex_n(input, a, ch);
                     g_sink += (u32)s.count; });
        printf("%6ld  %9.2f (%.0f..%.0f)  %7.3f   %5.2fx\n",
               (long)ch, med, lo, hi, mb / med * 1e6, base_med / med);
    }

    (void)base_lo; (void)base_hi;
    (void)g_sink;
    free(cp); free(arena_buf); free(src);
    return 0;
}

// Benchmark harness — a hosted consumer (libc) that links the core (core.o),
// mirroring the test runner. Measures parse+render throughput against a
// memory-copy baseline. Target: parser within 10x of memcpy speed (AGENTS.md).
//
// It calls md_parse / md_render_html directly (not md_to_html) so it can supply
// an arena sized for the workload; md_to_html's fixed 16KB stack arena is too
// small for documents of this size.
#include "../markdown.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ITERS  200
#define WARMUP 20

static double cpu_sec(void) { return (double)clock() / (double)CLOCKS_PER_SEC; }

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

    for (int i = 0; i < WARMUP; i++) {
        Node *d = md_parse(input, arena, arena_size);
        md_render_html(d, out, out_cap, MD_HTML_FRAGMENT);
    }

    double t0 = cpu_sec();
    for (int i = 0; i < ITERS; i++) {
        Node *d = md_parse(input, arena, arena_size);
        md_render_html(d, out, out_cap, MD_HTML_FRAGMENT);
        sink += (u32)(u8)out[0];
    }
    double dt = cpu_sec() - t0;
    if (dt <= 0.0) dt = 1e-9;

    // Baseline: libc memcpy of the same input (cache-resident), so the parser is
    // compared against copying the exact bytes it processes. The asm barrier
    // marks the destination as observed so the compiler cannot elide the copy.
    double b0 = cpu_sec();
    for (int i = 0; i < ITERS; i++) {
        memcpy(cp, src, (size_t)n);
        __asm__ volatile("" : : "r"(cp) : "memory");
    }
    double bdt = cpu_sec() - b0;
    if (bdt <= 0.0) bdt = 1e-9;

    double mb = (double)n * (double)ITERS / (1024.0 * 1024.0);
    double parse_mbps = mb / dt;
    double base_mbps = mb / bdt;
    double ratio = base_mbps / parse_mbps;

    printf("input:        %ld bytes (%s)\n", n, path);
    printf("iterations:   %d\n", ITERS);
    printf("parse+render: %.2f MB/s (%.3f us/doc)\n", parse_mbps, dt / (double)ITERS * 1e6);
    printf("memcpy:       %.2f MB/s (same input)\n", base_mbps);
    printf("ratio:        %.2fx (target <10x) %s\n", ratio, ratio < 10.0 ? "OK" : "OVER TARGET");

    (void)sink;
    free(cp); free(out); free(arena); free(src);
    return 0; // informational, like the conformance check
}

// CLI: a hosted consumer (libc) that links the core (core.o), like the test and
// bench harnesses. Reads markdown from a file argument or stdin, writes HTML to
// stdout. Rudimentary by design — no options beyond input source and mode.
//
//   mausmark [--full] [file]   # default: fragment; no file: read stdin
#include "markdown.h"
#include <stdio.h>
#include <stdlib.h>

// Read an entire stream into a malloc'd buffer (grows as needed). Returns length,
// or -1 on read/alloc error. Used for both files and stdin (no seek assumed).
static long read_all(FILE *f, char **out) {
    size_t cap = 1 << 16, n = 0;
    char *buf = malloc(cap);
    if (!buf) return -1;
    for (;;) {
        if (n == cap) {
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (!grown) { free(buf); return -1; }
            buf = grown;
        }
        size_t got = fread(buf + n, 1, cap - n, f);
        n += got;
        if (got == 0) break;
    }
    if (ferror(f)) { free(buf); return -1; }
    *out = buf;
    return (long)n;
}

int main(int argc, char **argv) {
    MdHtmlMode mode = MD_HTML_FRAGMENT;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (argv[i][1] == '-' && argv[i][2] == 'f' /* --full */) mode = MD_HTML_FULL;
            else { fprintf(stderr, "usage: %s [--full] [file]\n", argv[0]); return 2; }
        } else {
            path = argv[i];
        }
    }

    FILE *f = path ? fopen(path, "rb") : stdin;
    if (!f) { fprintf(stderr, "%s: cannot open %s\n", argv[0], path); return 1; }

    char *src = NULL;
    long n = read_all(f, &src);
    if (path) fclose(f);
    if (n < 0) { fprintf(stderr, "%s: read failed\n", argv[0]); return 1; }

    // AST + HTML both run above the source size; over-provision the output buffer.
    int out_cap = (int)(n * 8 + (1 << 16));
    char *out = malloc((size_t)out_cap);
    if (!out) { fprintf(stderr, "%s: out of memory\n", argv[0]); return 1; }

    String input = {(u8 *)src, (isize)n};
    int wrote = md_to_html(input, out, out_cap, mode);
    if (wrote < 0) { fprintf(stderr, "%s: conversion failed\n", argv[0]); return 1; }

    fwrite(out, 1, (size_t)wrote, stdout);
    free(out);
    free(src);
    return 0;
}

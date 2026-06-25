// CLI: a hosted consumer (libc) that links the core (core.o), like the test and
// bench harnesses. Reads markdown from a file argument or stdin, writes HTML to
// stdout. Rudimentary by design — no options beyond input source and mode.
//
//   mausmark [--full] [file]   # default: fragment; no file: read stdin
//
// Unity build: include the platform root (os.c -> markdown.c), so the whole
// program is one translation unit and the core inlines into this consumer.
#include "os.c"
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
    int tgmd = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (argv[i][1] == '-' && argv[i][2] == 'f' /* --full */) mode = MD_HTML_FULL;
            else if (argv[i][1] == '-' && argv[i][2] == 't' /* --tgmd */) tgmd = 1;
            else { fprintf(stderr, "usage: %s [--full|--tgmd] [file]\n", argv[0]); return 2; }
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
    int wrote;
    if (tgmd) {
        isize arena_size = n * 128 + (1 << 16);
        if (arena_size < (isize)64 * 1024 * 1024) arena_size = (isize)64 * 1024 * 1024;
        void *arena = malloc((size_t)arena_size);
        if (!arena) { fprintf(stderr, "%s: out of memory\n", argv[0]); return 1; }
        Node *doc = md_parse(input, arena, arena_size);
        if (!doc) { fprintf(stderr, "%s: conversion failed\n", argv[0]); return 1; }
        md_render_tgmd(doc, out, out_cap);
        wrote = 0;
        while (wrote < out_cap && out[wrote] != '\0') wrote++;
        free(arena);
    } else {
        wrote = md_to_html(input, out, out_cap, mode);
        if (wrote < 0) { fprintf(stderr, "%s: conversion failed\n", argv[0]); return 1; }
    }

    fwrite(out, 1, (size_t)wrote, stdout);
    free(out);
    free(src);
    return 0;
}

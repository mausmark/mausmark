#include "base.h"

#include "lexer.c"
#include "parser.h"
#include "parser.c"
#include "render.c"

#include "os.h"
#include "os.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Convenience entry: provision an arena, parse, render. Buffer-size policy is an
// OS-layer decision (this is the syscall boundary; the core stays freestanding).
// The arena is an anonymous mmap reservation sized for the worst-case AST
// blowup: pages commit lazily on first touch, so physical memory tracks what
// the parse actually allocates, not the reservation. Callers wanting a
// fixed/no-syscall buffer can use md_parse + md_render_html with their own
// arena directly.
int md_to_html(String input, char *output, int output_len, MdHtmlMode mode) {
    // Worst case is node-dense input (one ~3-node line per few bytes), well
    // above the ~5.4x blowup of prose; 128x covers it. Address space is cheap.
    isize floor_size = 64 * 1024 * 1024;
    isize arena_size = input.len * 128 + (64 * 1024);
    if (arena_size < floor_size) {
        arena_size = floor_size;
    }

    void *arena_buf = os_alloc(arena_size);
    if (!arena_buf) return -1;

    Node *doc = md_parse(input, arena_buf, arena_size);
    if (!doc) {
        os_free(arena_buf, arena_size);
        return -1;
    }

    md_render_html(doc, output, output_len, mode);

    // Length of the NUL-terminated rendered output.
    int len = 0;
    while (len < output_len && output[len] != '\0') len++;

    os_free(arena_buf, arena_size);
    return len;
}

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

// `format` subcommand: parse, re-emit as canonical Markdown, then re-parse the
// output and require an identical AST. A mismatch is treated as a bug — nothing
// is written and the process exits non-zero.
static int run_format(const char *prog, const char *path) {
    FILE *f = path ? fopen(path, "rb") : stdin;
    if (!f) {
        fprintf(stderr, "%s: cannot open %s\n", prog, path);
        return 1;
    }
    char *src = NULL;
    long n = read_all(f, &src);
    if (path) fclose(f);
    if (n < 0) {
        fprintf(stderr, "%s: read failed\n", prog);
        return 1;
    }

    int out_cap = (int)(n * 8 + (1 << 16));
    isize arena_size = n * 128 + (1 << 16);
    if (arena_size < 64 * 1024 * 1024) arena_size = 64 * 1024 * 1024;
    char *out = malloc((size_t)out_cap);
    void *arena_a = malloc((size_t)arena_size);
    void *arena_b = malloc((size_t)arena_size);
    if (!out || !arena_a || !arena_b) {
        fprintf(stderr, "%s: out of memory\n", prog); return 1;
    }

    String input = {(u8 *)src, (isize)n};
    Node *doc_a = md_parse(input, arena_a, arena_size);
    if (!doc_a) { fprintf(stderr, "%s: parse failed\n", prog); return 1; }
    md_render_fmt(doc_a, out, out_cap);
    int wrote = 0;
    while (wrote < out_cap && out[wrote] != '\0') wrote++;

    String formatted = {(u8 *)out, (isize)wrote};
    Node *doc_b = md_parse(formatted, arena_b, arena_size);
    if (!doc_b || !md_ast_equal(doc_a, doc_b)) {
        fprintf(stderr, "%s: format round-trip mismatch (AST changed); refusing to emit\n", prog);
        return 1;
    }

    fwrite(out, 1, (size_t)wrote, stdout);
    free(out); free(src); free(arena_a); free(arena_b);
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "format") == 0) {
        return run_format(argv[0], argc >= 3 ? argv[2] : NULL);
    }

    MdHtmlMode mode = MD_HTML_FRAGMENT;
    int tgmd = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i += 1) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (argv[i][1] == '-' && argv[i][2] == 'f' /* --full */) mode = MD_HTML_FULL;
            else if (argv[i][1] == '-' && argv[i][2] == 't' /* --tgmd */) tgmd = 1;
            else { fprintf(stderr, "usage: %s [--full|--tgmd] [file] | %s format [file]\n", argv[0], argv[0]); return 2; }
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

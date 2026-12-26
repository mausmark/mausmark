// Canonical-format check for one document on stdin, driven by fmt_check.mjs.
// Formats it, re-parses the output and requires the same mm_ast_dump, then
// formats again and requires the same bytes. Exit 0 = pass, 1 = fail with the
// first difference on stderr, 2 = could not run. An optional argument gives the
// MM_PARSE_* flags, as a number, for both parses.
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include <stdio.h>
#include <stdlib.h>

// On a failed check, show the first line where the two sides part, with the
// line before it for context.
static void report_diff(const char *la, String a, const char *lb, String b) {
    isize i = 0, line = 0, prev = 0;
    while (i < a.len && i < b.len && a.data[i] == b.data[i]) {
        if (a.data[i] == '\n') { prev = line; line = i + 1; }
        i += 1;
    }
    for (int k = 0; k < 2; k += 1) {
        String s = k ? b : a;
        isize end = line;
        while (end < s.len && s.data[end] != '\n') end += 1;
        fprintf(stderr, "%s%.*s%.*s\n", k ? lb : la, (int)(line - prev), (const char *)s.data + prev,
                (int)(end - line), (const char *)s.data + line);
    }
}

int main(int argc, char **argv) {
    MmParseMode mode = argc > 1 ? (MmParseMode)strtoul(argv[1], NULL, 0) : MM_DIALECT_MARKDOWN;
    isize cap = 1 << 20, n = 0;
    u8 *src = malloc((size_t)cap);
    for (;;) {
        if (!src) { fprintf(stderr, "out of memory\n"); return 2; }
        n += (isize)fread(src + n, 1, (size_t)(cap - n), stdin);
        if (n < cap) break;
        cap *= 2;
        src = realloc(src, (size_t)cap);
    }

    isize out_cap = n * 64 + (1 << 20);
    isize arena_size = n * 128 + (64 << 20);
    char *out = malloc((size_t)out_cap), *again = malloc((size_t)out_cap);
    char *dump_a = malloc((size_t)out_cap), *dump_b = malloc((size_t)out_cap);
    void *arena_a = malloc((size_t)arena_size), *arena_b = malloc((size_t)arena_size);
    if (!out || !again || !dump_a || !dump_b || !arena_a || !arena_b) { fprintf(stderr, "out of memory\n"); return 2; }

    MmDoc *a = mm_parse((String){src, n}, arena_a, arena_size, mode);
    if (!a) { fprintf(stderr, "parse failed\n"); return 2; }
    isize wrote = mm_render_fmt(a, out, out_cap);
    if (wrote < 0) { fprintf(stderr, "format failed\n"); return 2; }
    String formatted = {(u8 *)out, wrote};

    MmDoc *b = mm_parse(formatted, arena_b, arena_size, mode);
    if (!b) { fprintf(stderr, "re-parse failed\n"); return 2; }
    isize na = mm_ast_dump(a, dump_a, out_cap), nb = mm_ast_dump(b, dump_b, out_cap);
    if (na < 0 || nb < 0) { fprintf(stderr, "dump failed\n"); return 2; }
    String da = {(u8 *)dump_a, na}, db = {(u8 *)dump_b, nb};
    if (!str_eq(da, db)) {
        fprintf(stderr, "format changed the document's meaning\n");
        report_diff("  source dump:    ", da, "  formatted dump: ", db);
        return 1;
    }
    isize n2 = mm_render_fmt(b, again, out_cap);
    if (n2 < 0) { fprintf(stderr, "second format failed\n"); return 2; }
    String twice = {(u8 *)again, n2};
    if (!str_eq(formatted, twice)) {
        fprintf(stderr, "format is not stable (formatting its output changes it)\n");
        report_diff("  once:  ", formatted, "  twice: ", twice);
        return 1;
    }
    return 0;
}

#include "base.h"

#include "parser.h"
#include "parser.c"
#include "render.c"

#include "os.h"
#include "os.c"

static void eprint(String s) { os_write(OS_STDERR, s); }

// Convenience entry: provision an arena, parse, render. Buffer-size policy is an
// OS-layer decision (this is the syscall boundary; the core stays freestanding).
// The arena is one anonymous mmap reservation sized for the worst-case AST
// blowup: pages commit lazily on first touch, so physical memory tracks what
// the parse actually allocates, not the reservation. The reservation is held
// across calls and only grown (never unmapped mid-run); after each call its
// pages are decommitted so RSS drops without giving up the address space. A
// repeated caller therefore pays at most one mmap. Callers wanting a
// fixed/no-syscall buffer can use md_parse + md_render_html with their own
// arena directly. Not reentrant (single reservation); the CLI is single-threaded.
isize md_to_html(String input, char *output, isize output_len, MdHtmlMode mode, MdDialect dialect) {
    static void *g_arena;
    static isize g_arena_size;
    // Worst case is node-dense input (one ~3-node line per few bytes), well
    // above the ~5.4x blowup of prose; 128x covers it. Address space is cheap.
    isize floor_size = 64 * 1024 * 1024;
    isize need = input.len * 128 + (64 * 1024);
    if (need < floor_size) need = floor_size;

    if (g_arena_size < need) {
        if (g_arena) os_free(g_arena, g_arena_size); // grow: rare, at startup
        g_arena = os_alloc(need);
        g_arena_size = g_arena ? need : 0;
    }
    if (!g_arena) return -1;

    MdDoc *doc = md_parse(input, g_arena, g_arena_size, dialect);
    isize len = doc ? md_render_html(doc, output, output_len, mode) : -1;
    os_decommit(g_arena, g_arena_size); // release pages, keep the reservation
    return len;
}

// Read an entire stream into one large reservation: pages commit lazily on
// first touch, so physical memory tracks the input size, not the cap (same
// rationale as the md_to_html arena). No seek assumed, works for stdin.
// Returns length, or -1 on read error / input exceeding the reservation.
#define INPUT_CAP ((isize)1 << 30)
static isize read_all(File f, u8 **out) {
    u8 *buf = os_alloc(INPUT_CAP);
    if (!buf) return -1;
    isize n = 0;
    for (;;) {
        if (n == INPUT_CAP) {
            os_free(buf, INPUT_CAP);
            return -1;
        } // input too large
        isize got = os_read(f, buf + n, INPUT_CAP - n);
        if (got < 0) {
            os_free(buf, INPUT_CAP);
            return -1;
        }
        if (got == 0) break;
        n += got;
    }
    *out = buf;
    return n;
}

// `format` subcommand: parse, re-emit as canonical Markdown, then re-parse the
// output and require an identical AST. A mismatch is treated as a bug — nothing
// is written and the process exits non-zero.
//
// The round trip is only asserted for a Markdown source, because it is only
// lossless there. Converting CommonMark to Markdown drops what Markdown cannot
// say -- a fenced block becomes indented code and its info string is gone -- so
// a differing AST is the expected outcome, not a bug. See md_render_fmt.
static int run_format(String prog, String path, MdDialect dialect) {
    File f = path.len ? os_open_read(path) : OS_STDIN;
    if (!file_valid(f)) {
        eprint(prog);
        eprint(S(": cannot open "));
        eprint(path);
        eprint(S("\n"));
        return 1;
    }
    u8 *src = NULL;
    isize n = read_all(f, &src);
    if (path.len) os_close(f);
    if (n < 0) {
        eprint(prog);
        eprint(S(": read failed\n"));
        return 1;
    }

    isize out_cap = n * 8 + (1 << 16);
    isize arena_size = n * 128 + (1 << 16);
    if (arena_size < 64 * 1024 * 1024) arena_size = 64 * 1024 * 1024;
    char *out = os_alloc(out_cap);
    void *arena_a = os_alloc(arena_size);
    void *arena_b = os_alloc(arena_size);
    if (!out || !arena_a || !arena_b) {
        eprint(prog);
        eprint(S(": out of memory\n"));
        return 1;
    }

    String input = {src, n};
    MdDoc *doc_a = md_parse(input, arena_a, arena_size, dialect);
    if (!doc_a) {
        eprint(prog);
        eprint(S(": parse failed\n"));
        return 1;
    }
    isize wrote = md_render_fmt(doc_a, out, out_cap, dialect);
    if (wrote < 0) {
        eprint(prog);
        eprint(S(": output too large\n"));
        return 1;
    }

    String formatted = {(u8 *)out, wrote};
    if (dialect == MD_DIALECT_MARKDOWN) {
        MdDoc *doc_b = md_parse(formatted, arena_b, arena_size, MD_DIALECT_MARKDOWN);
        if (!doc_b || !md_ast_equal(doc_a, doc_b)) {
            eprint(prog);
            eprint(S(": format round-trip mismatch (AST changed); refusing to emit\n"));
            return 1;
        }
    }

    os_write(OS_STDOUT, formatted);
    return 0; // reservations reclaimed at process exit; no mid-run munmap
}

// Input dialect and output convention are separate axes: --cm-parse says what
// the source language is, --cm-render says which HTML serialization to write.
// --cm sets both, which is what anyone comparing against cmark wants; the split
// flags exist for deliberate mixing (reading CommonMark, writing Markdown.pl
// conventions, or the reverse).
static int parse_flags(String prog, int argc, char **argv, MdHtmlMode *mode, MdDialect *dialect,
                       String *path) {
    for (int i = 1; i < argc; i += 1) {
        // Whole-string compare: matching one byte of the flag name accepted any
        // `--f…`/`--c…`, so a typo silently selected a mode instead of failing.
        // A bare "-" is not a flag and stays a (nonexistent) path, as before.
        String a = str_from_cstr(argv[i]);
        if (a.len > 1 && a.data[0] == '-') {
            if (str_eq(a, S("--full"))) {
                *mode = (MdHtmlMode)((unsigned)*mode & ~(unsigned)MD_HTML_FRAGMENT);
            } else if (str_eq(a, S("--cm"))) {
                *mode = (MdHtmlMode)(*mode | MD_HTML_CM);
                *dialect = MD_DIALECT_COMMONMARK;
            } else if (str_eq(a, S("--cm-parse"))) {
                *dialect = MD_DIALECT_COMMONMARK;
            } else if (str_eq(a, S("--cm-render"))) {
                *mode = (MdHtmlMode)(*mode | MD_HTML_CM);
            } else {
                eprint(S("usage: "));
                eprint(prog);
                eprint(S(" [--full] [--cm|--cm-parse|--cm-render] [file] | "));
                eprint(prog);
                eprint(S(" format [--cm-parse] [file]\n"));
                return 2;
            }
        } else {
            *path = a;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    String prog = str_from_cstr(argv[0]);
    MdHtmlMode mode = MD_HTML_FRAGMENT;
    MdDialect dialect = MD_DIALECT_MARKDOWN;
    String path = {0};

    if (argc >= 2 && str_eq(str_from_cstr(argv[1]), S("format"))) {
        int bad = parse_flags(prog, argc - 1, argv + 1, &mode, &dialect, &path);
        if (bad) return bad;
        return run_format(prog, path, dialect);
    }

    int bad = parse_flags(prog, argc, argv, &mode, &dialect, &path);
    if (bad) return bad;

    File f = path.len ? os_open_read(path) : OS_STDIN;
    if (!file_valid(f)) {
        eprint(prog);
        eprint(S(": cannot open "));
        eprint(path);
        eprint(S("\n"));
        return 1;
    }

    u8 *src = NULL;
    isize n = read_all(f, &src);
    if (path.len) os_close(f);
    if (n < 0) {
        eprint(prog);
        eprint(S(": read failed\n"));
        return 1;
    }

    // AST + HTML both run above the source size; over-provision the output buffer.
    isize out_cap = n * 8 + (1 << 16);
    char *out = os_alloc(out_cap);
    if (!out) {
        eprint(prog);
        eprint(S(": out of memory\n"));
        return 1;
    }

    String input = {src, n};
    isize wrote = md_to_html(input, out, out_cap, mode, dialect);
    if (wrote < 0) {
        eprint(prog);
        eprint(S(": conversion failed\n"));
        return 1;
    }

    // No munmap before exit: process teardown reclaims the reservations, and
    // unmapping within a single run only burns syscalls.
    os_write(OS_STDOUT, (String){(u8 *)out, wrote});
    return 0;
}

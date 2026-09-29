#include "base.h"

#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include "render.c"

#include "os.h"
#include "os.c"

static void eprint(String s) { os_write(OS_STDERR, s); }

// Convenience entry: provision an arena, parse, render. Buffer-size policy is an
// OS-layer decision (this is the syscall boundary; the core stays freestanding).
// The arena is one anonymous mmap reservation sized for the worst-case AST
// blowup: pages commit lazily on first touch, so physical memory tracks what
// the parse actually allocates, not the reservation. Callers wanting a
// fixed/no-syscall buffer can use mm_parse + mm_render_html with their own
// arena directly. The CLI calls this once and exits, so the arena is neither
// unmapped nor decommitted: a MADV_FREE over the reservation was ~10% of a
// 1.2 MB run and does nothing process exit doesn't.
isize mm_to_html(String input, char *output, isize output_len, MmHtmlMode mode, MmDialect dialect) {
    // Worst case is node-dense input (one ~3-node line per few bytes), well
    // above the ~5.4x blowup of prose; 128x covers it. Address space is cheap.
    isize floor_size = 64 * 1024 * 1024;
    isize need = input.len * 128 + (64 * 1024);
    if (need < floor_size) need = floor_size;
    void *arena = os_alloc(need);
    if (!arena) return -1;
    MmDoc *doc = mm_parse(input, arena, need, dialect);
    return doc ? mm_render_html(doc, output, output_len, mode) : -1;
}

// Read an entire stream into one large reservation: pages commit lazily on
// first touch, so physical memory tracks the input size, not the cap (same
// rationale as the mm_to_html arena). No seek assumed, works for stdin.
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

// A named regular file is mapped rather than read: no copy into fresh pages and
// no fault per page of them. An exact-size read-only mapping is enough because
// the core never touches a byte outside [data, data + len) and never writes the
// input. stdin keeps read(): a redirected file's offset need not be 0, and a
// pipe cannot be mapped.
static isize load_input(String path, File f, u8 **out) {
    if (path.len) {
        String m = os_map_read(f);
        if (m.len > INPUT_CAP) return -1;
        if (m.len > 0) {
            *out = m.data;
            return m.len;
        }
    }
    return read_all(f, out);
}

// `format` subcommand: parse, re-emit as canonical Markdown, then re-parse the
// output and require an identical AST. A mismatch is treated as a bug — nothing
// is written and the process exits non-zero.
//
// The round trip is only asserted for a Markdown source, because it is only
// lossless there. Converting CommonMark to Markdown drops what Markdown cannot
// say -- a fenced block becomes indented code and its info string is gone -- so
// a differing AST is the expected outcome, not a bug. See mm_render_fmt.
static int run_format(String prog, String path, MmDialect dialect) {
    File f = path.len ? os_open_read(path) : OS_STDIN;
    if (!file_valid(f)) {
        eprint(prog);
        eprint(S(": cannot open "));
        eprint(path);
        eprint(S("\n"));
        return 1;
    }
    u8 *src = NULL;
    isize n = load_input(path, f, &src);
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
    MmDoc *doc_a = mm_parse(input, arena_a, arena_size, dialect);
    if (!doc_a) {
        eprint(prog);
        eprint(S(": parse failed\n"));
        return 1;
    }
    isize wrote = mm_render_fmt(doc_a, out, out_cap);
    if (wrote < 0) {
        eprint(prog);
        eprint(S(": output too large\n"));
        return 1;
    }

    String formatted = {(u8 *)out, wrote};
    if (dialect == MM_DIALECT_MARKDOWN) {
        MmDoc *doc_b = mm_parse(formatted, arena_b, arena_size, MM_DIALECT_MARKDOWN);
        if (!doc_b || !mm_ast_equal(doc_a, doc_b)) {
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
static int parse_flags(String prog, int argc, char **argv, MmHtmlMode *mode, MmDialect *dialect,
                       String *path) {
    for (int i = 1; i < argc; i += 1) {
        // Whole-string compare: matching one byte of the flag name accepted any
        // `--f…`/`--c…`, so a typo silently selected a mode instead of failing.
        // A bare "-" is not a flag and stays a (nonexistent) path, as before.
        String a = str_from_cstr(argv[i]);
        if (a.len > 1 && a.data[0] == '-') {
            if (str_eq(a, S("--full"))) {
                *mode = (MmHtmlMode)((unsigned)*mode & ~(unsigned)MM_HTML_FRAGMENT);
            } else if (str_eq(a, S("--cm"))) {
                *mode = (MmHtmlMode)(*mode | MM_HTML_COMMONMARK);
                *dialect = MM_DIALECT_COMMONMARK;
            } else if (str_eq(a, S("--cm-parse"))) {
                *dialect = MM_DIALECT_COMMONMARK;
            } else if (str_eq(a, S("--cm-render"))) {
                *mode = (MmHtmlMode)(*mode | MM_HTML_COMMONMARK);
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
    MmHtmlMode mode = MM_HTML_FRAGMENT;
    MmDialect dialect = MM_DIALECT_MARKDOWN;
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
    isize n = load_input(path, f, &src);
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
    isize wrote = mm_to_html(input, out, out_cap, mode, dialect);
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

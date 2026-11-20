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

// On a failed check, show the first line where the two sides part, with the
// line before it for context.
static void report_diff(String la, String a, String lb, String b) {
    isize i = 0, line = 0, prev = 0;
    while (i < a.len && i < b.len && a.data[i] == b.data[i]) {
        if (a.data[i] == '\n') { prev = line; line = i + 1; }
        i += 1;
    }
    for (int k = 0; k < 2; k += 1) {
        String s = k ? b : a;
        isize end = line;
        while (end < s.len && s.data[end] != '\n') end += 1;
        eprint(k ? lb : la);
        if (prev < line) eprint((String){s.data + prev, line - prev});
        eprint((String){s.data + line, end - line});
        eprint(S("\n"));
    }
}

// `format` subcommand: parse, re-emit as canonical Markdown, then check the
// output twice. Re-parsed, it must mean the same (equal mm_ast_dump), and
// formatted again it must come back byte for byte. Either failure is a bug:
// nothing is written and the process exits non-zero.
//
// The checks only run for a Markdown source, because only there is the output
// meaning-preserving. Converting CommonMark to Markdown drops what Markdown
// cannot say -- a fenced block becomes indented code and its info string is
// gone -- so a different meaning is the expected outcome. See mm_render_fmt.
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
    if (!out || !arena_a) {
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
    if (!(dialect & MM_PARSE_COMMONMARK)) {
        // Two dumps and a second format: each fits in what the output buffer's
        // sizing allows for.
        char *dump_a = os_alloc(out_cap), *dump_b = os_alloc(out_cap), *again = os_alloc(out_cap);
        void *arena_b = os_alloc(arena_size);
        MmDoc *doc_b = arena_b ? mm_parse(formatted, arena_b, arena_size, dialect) : NULL;
        if (!dump_a || !dump_b || !again || !doc_b) {
            eprint(prog);
            eprint(S(": check failed to run\n"));
            return 1;
        }
        isize na = mm_ast_dump(doc_a, dump_a, out_cap), nb = mm_ast_dump(doc_b, dump_b, out_cap);
        String da = {(u8 *)dump_a, na}, db = {(u8 *)dump_b, nb};
        if (na < 0 || nb < 0 || !str_eq(da, db)) {
            eprint(prog);
            eprint(S(": format changed the document's meaning; refusing to emit\n"));
            if (na >= 0 && nb >= 0) report_diff(S("  source dump:    "), da, S("  formatted dump: "), db);
            return 1;
        }
        isize n2 = mm_render_fmt(doc_b, again, out_cap);
        String twice = {(u8 *)again, n2};
        if (n2 < 0 || !str_eq(formatted, twice)) {
            eprint(prog);
            eprint(S(": format is not stable (formatting its output changes it); refusing to emit\n"));
            if (n2 >= 0) report_diff(S("  once:  "), formatted, S("  twice: "), twice);
            return 1;
        }
    }

    os_write(OS_STDOUT, formatted);
    return 0; // reservations reclaimed at process exit; no mid-run munmap
}

// Input dialect and output convention are separate axes: --cm-parse says what
// the source language is, --cm-render says which HTML serialization to write.
// --cm sets both; add --no-table for a cmark comparison. The split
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
                *dialect |= MM_PARSE_COMMONMARK;
            } else if (str_eq(a, S("--cm-parse"))) {
                *dialect |= MM_PARSE_COMMONMARK;
            } else if (str_eq(a, S("--no-table"))) {
                *dialect |= MM_PARSE_NO_TABLE;
            } else if (str_eq(a, S("--cm-render"))) {
                *mode = (MmHtmlMode)(*mode | MM_HTML_COMMONMARK);
            } else {
                eprint(S("usage: "));
                eprint(prog);
                eprint(S(" [--full] [--cm|--cm-parse|--cm-render] [--no-table] [file] | "));
                eprint(prog);
                eprint(S(" format [--cm-parse] [--no-table] [file]\n"));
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

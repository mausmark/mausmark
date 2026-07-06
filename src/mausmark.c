#include "base.h"

#include "lexer.c"
#include "parser.h"
#include "parser.c"
#include "render.c"

#include "os.h"
#include "os.c"

static void eprint(String s) { os_write(OS_STDERR, s); }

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
    while (len < output_len && output[len] != '\0') len += 1;

    os_free(arena_buf, arena_size);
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
static int run_format(String prog, String path) {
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
    Node *doc_a = md_parse(input, arena_a, arena_size);
    if (!doc_a) {
        eprint(prog);
        eprint(S(": parse failed\n"));
        return 1;
    }
    md_render_fmt(doc_a, out, (int)out_cap);
    isize wrote = 0;
    while (wrote < out_cap && out[wrote] != '\0') wrote += 1;

    String formatted = {(u8 *)out, wrote};
    Node *doc_b = md_parse(formatted, arena_b, arena_size);
    if (!doc_b || !md_ast_equal(doc_a, doc_b)) {
        eprint(prog);
        eprint(S(": format round-trip mismatch (AST changed); refusing to emit\n"));
        return 1;
    }

    os_write(OS_STDOUT, formatted);
    os_free(out, out_cap);
    os_free(src, INPUT_CAP);
    os_free(arena_a, arena_size);
    os_free(arena_b, arena_size);
    return 0;
}

int main(int argc, char **argv) {
    String prog = str_from_cstr(argv[0]);
    if (argc >= 2 && str_eq(str_from_cstr(argv[1]), S("format"))) {
        return run_format(prog, argc >= 3 ? str_from_cstr(argv[2]) : (String){0});
    }

    MdHtmlMode mode = MD_HTML_FRAGMENT;
    int tgmd = 0;
    String path = {0};
    for (int i = 1; i < argc; i += 1) {
        if (argv[i][0] == '-' && argv[i][1]) {
            if (argv[i][1] == '-' && argv[i][2] == 'f' /* --full */) {
                mode = MD_HTML_FULL;
            } else if (argv[i][1] == '-' && argv[i][2] == 't' /* --tgmd */) {
                tgmd = 1;
            } else {
                eprint(S("usage: "));
                eprint(prog);
                eprint(S(" [--full|--tgmd] [file] | "));
                eprint(prog);
                eprint(S(" format [file]\n"));
                return 2;
            }
        } else {
            path = str_from_cstr(argv[i]);
        }
    }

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
    isize wrote;
    if (tgmd) {
        isize arena_size = n * 128 + (1 << 16);
        if (arena_size < (isize)64 * 1024 * 1024) arena_size = (isize)64 * 1024 * 1024;
        void *arena = os_alloc(arena_size);
        if (!arena) {
            eprint(prog);
            eprint(S(": out of memory\n"));
            return 1;
        }
        Node *doc = md_parse(input, arena, arena_size);
        if (!doc) {
            eprint(prog);
            eprint(S(": conversion failed\n"));
            return 1;
        }
        md_render_tgmd(doc, out, (int)out_cap);
        wrote = 0;
        while (wrote < out_cap && out[wrote] != '\0') wrote += 1;
        os_free(arena, arena_size);
    } else {
        wrote = md_to_html(input, out, (int)out_cap, mode);
        if (wrote < 0) {
            eprint(prog);
            eprint(S(": conversion failed\n"));
            return 1;
        }
    }

    os_write(OS_STDOUT, (String){(u8 *)out, wrote});
    os_free(out, out_cap);
    os_free(src, INPUT_CAP);
    return 0;
}

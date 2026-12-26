#include "base.h"

#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include "render.c"

#include "os.h"
#include "os.c"

static void eprint(String s) { os_write(OS_STDERR, s); }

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

// Output buffer policy: start near the common case and double on overflow. Real
// documents stay around 1x their input; past OUT_RATIO_MAX something
// pathological is happening and the CLI bails out instead of reserving more.
// Rendering reuses the document, so a retry costs one render, not a parse.
#define OUT_RATIO_MAX 64
typedef isize (*RenderFn)(MmDoc *doc, char *out, isize cap, MmHtmlMode mode);

static isize render_html(MmDoc *doc, char *out, isize cap, MmHtmlMode mode) {
    return mm_render_html(doc, out, cap, mode);
}

static isize render_fmt(MmDoc *doc, char *out, isize cap, MmHtmlMode mode) {
    (void)mode;
    return mm_render_fmt(doc, out, cap);
}

static int fail(String prog, String msg) {
    eprint(prog);
    eprint(S(": "));
    eprint(msg);
    eprint(S("\n"));
    return 1;
}

static int usage(String prog) {
    eprint(S("usage: "));
    eprint(prog);
    eprint(S(" [--full] [--cm|--cm-parse|--cm-render] [--no-table] [--wikilink] [--math] [file|-]\n       "));
    eprint(prog);
    eprint(S(" format [--cm-parse] [--no-table] [--wikilink] [--math] [file|-]\n"));
    return 2;
}

// The arena is one anonymous mmap reservation sized for the worst-case AST
// blowup: pages commit lazily on first touch, so physical memory tracks what
// the parse actually allocates, not the reservation. Neither it nor the output
// buffers are unmapped: the process exits right after, and a MADV_FREE over the
// reservation was ~10% of a 1.2 MB run.
static int run(String prog, String path, MmHtmlMode mode, MmParseMode dialect, RenderFn render) {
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
    if (n < 0) return fail(prog, S("read failed"));

    // Worst case is node-dense input (one ~3-node line per few bytes), well
    // above the ~5.4x blowup of prose; 128x covers it. Address space is cheap.
    isize arena_size = n * 128 + (1 << 16);
    if (arena_size < 64 * 1024 * 1024) arena_size = 64 * 1024 * 1024;
    void *arena = os_alloc(arena_size);
    if (!arena) return fail(prog, S("out of memory"));
    MmDoc *doc = mm_parse((String){src, n}, arena, arena_size, dialect);
    if (!doc) return fail(prog, S("parse failed"));

    isize limit = n * OUT_RATIO_MAX + (1 << 16);
    for (isize cap = n * 2 + (1 << 16);; cap *= 2) {
        if (cap > limit) cap = limit;
        char *out = os_alloc(cap);
        if (!out) return fail(prog, S("out of memory"));
        isize wrote = render(doc, out, cap, mode);
        if (wrote >= 0) {
            if (!os_write(OS_STDOUT, (String){(u8 *)out, wrote})) return fail(prog, S("write failed"));
            return 0;
        }
        if (doc->arena->oom) return fail(prog, S("out of memory"));
        if (cap == limit) return fail(prog, S("output exceeds the size limit for this input"));
        os_free(out, cap);
    }
}

// Input dialect and output convention are separate axes: --cm-parse says what
// the source language is, --cm-render says which HTML serialization to write.
// --cm sets both; add --no-table for a cmark comparison. The split
// flags exist for deliberate mixing (reading CommonMark, writing Markdown.pl
// conventions, or the reverse). `format` takes only the parse flags: its
// output is always Markdown.
int main(int argc, char **argv) {
    String prog = str_from_cstr(argv[0]);
    MmHtmlMode mode = MM_HTML_FRAGMENT;
    MmParseMode dialect = MM_DIALECT_MARKDOWN;
    String path = {0};
    int have_path = 0;
    int format = argc >= 2 && str_eq(str_from_cstr(argv[1]), S("format"));

    for (int i = format ? 2 : 1; i < argc; i += 1) {
        // Whole-string compare: matching one byte of the flag name accepted any
        // `--f…`/`--c…`, so a typo silently selected a mode instead of failing.
        String a = str_from_cstr(argv[i]);
        if (a.len > 1 && a.data[0] == '-') {
            if (str_eq(a, S("--cm-parse"))) {
                dialect |= MM_PARSE_COMMONMARK;
            } else if (str_eq(a, S("--no-table"))) {
                dialect |= MM_PARSE_NO_TABLE;
            } else if (str_eq(a, S("--wikilink"))) {
                dialect |= MM_PARSE_WIKILINK;
            } else if (str_eq(a, S("--math"))) {
                dialect |= MM_PARSE_MATH;
            } else if (format) {
                return usage(prog);
            } else if (str_eq(a, S("--full"))) {
                mode = (MmHtmlMode)((unsigned)mode & ~(unsigned)MM_HTML_FRAGMENT);
            } else if (str_eq(a, S("--cm"))) {
                mode = (MmHtmlMode)(mode | MM_HTML_COMMONMARK);
                dialect |= MM_PARSE_COMMONMARK;
            } else if (str_eq(a, S("--cm-render"))) {
                mode = (MmHtmlMode)(mode | MM_HTML_COMMONMARK);
            } else {
                return usage(prog);
            }
        } else {
            // `format` past the first position is a misplaced command, not a
            // path; a file by that name is reachable as ./format.
            if (have_path || str_eq(a, S("format"))) return usage(prog);
            have_path = 1;
            if (!str_eq(a, S("-"))) path = a;
        }
    }
    return run(prog, path, mode, dialect, format ? render_fmt : render_html);
}

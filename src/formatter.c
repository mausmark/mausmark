// Canonical Markdown consumer. Unity roots provide base.h + parser.h +
// document.c; neither parser.c nor another renderer is required.
#ifndef MM_FORMAT_C
#define MM_FORMAT_C

#include "unicode_width.inc"

// Monospace scalar widths, independent of the host locale. Ambiguous-width
// characters are narrow. Invalid UTF-8 bytes each occupy one column.
static isize table_display_width(String s) {
    isize width = 0;
    for (isize i = 0; i < s.len;) {
        u32 c = s.data[i++];
        if (c < 128) { width++; continue; }
        int n = c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 :
            c >= 0xf0 && c <= 0xf4 ? 3 : 0;
        u32 cp = c & (u32)(0x7f >> (n + 1));
        int j = 0;
        while (j < n && i + j < s.len && (s.data[i + j] & 0xc0) == 0x80) {
            cp = (cp << 6) | (s.data[i + j] & 63u);
            j++;
        }
        if (!n || j != n || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) { width++; continue; }
        i += n;
        isize lo = 0, hi = countof(fmt_width_runs) - 1;
        while (lo < hi) {
            isize mid = (lo + hi) / 2;
            if ((fmt_width_runs[mid] >> 2) < cp) lo = mid + 1;
            else hi = mid;
        }
        width += fmt_width_runs[lo] & 3;
    }
    return width;
}

// Canonical Markdown output policy, not the input parser's selected dialect.
// `$` joins it when math is on (Para.math).
static inline b32 fmt_escapee(u8 c) {
    static const u8 escapee[256] = {
        ['\\'] = 1, ['`'] = 1, ['*'] = 1, ['_'] = 1, ['{'] = 1, ['}'] = 1,
        ['['] = 1, [']'] = 1, ['('] = 1, [')'] = 1, ['#'] = 1, ['+'] = 1,
        ['-'] = 1, ['.'] = 1, ['!'] = 1, ['>'] = 1,
    };
    return escapee[c] != 0;
}

// =============================================================================
// Canonical format -- one spelling per element, whatever the source wrote.
//
// Output is the Markdown dialect and a function of what the document means
// (mm_ast_dump), never of how it was spelled: re-parsing it should give the same
// dump, and formatting that again the same bytes. `fmt-check` tests both; the
// known gaps are listed at mm_render_fmt in parser.h.
//
// Content is either canonicalized -- container syntax, and TEXT in paragraphs,
// headings, emphasis and inline/full link text: escaped, whitespace normalized,
// rewrapped -- or verbatim: url, title, label, shortcut/collapsed link text,
// image alt, code, HTML and custom content go out byte for byte, never escaped
// and never wrapped.
//
// Layout
//   document       top-level blocks separated by one blank line, one final
//                  '\n'; an empty document is empty output. No trailing
//                  whitespace except a hard break's two spaces, an empty item's
//                  "- " and code content.
//   wrap           paragraphs refilled to FMT_WIDTH code points, prefix
//                  included. A break replaces a space in canonical text, and
//                  never lands before a line start that could open a block
//                  (> # = - + or digits + '.'); with no allowed break in reach
//                  the line runs long. A hard break, or a '\n'
//                  inside verbatim content, is a forced break.
//
// Blocks
//   paragraph      refilled. Its first line and the line after a hard break
//                  escape a leading block starter: \> \# \- \+ 1986\.
//   heading        ATX "# text", never wrapped. Level 1-2 text ending in '#'
//                  goes setext, since ATX strips a trailing '#' run even when
//                  it is escaped.
//   thematic break "___": '_' is never a bullet, and '_' breaks interrupt a
//                  paragraph in a container, where '-' ones do not.
//   code block     4 spaces past the content column; a blank line carries only
//                  the trimmed prefix. First in an item: marker, 1 + 4 spaces.
//   HTML block     depth 0 only; verbatim.
//   custom block   "{", verbatim lines, "}". First in an item: marker and one
//                  space, since the opener must not be indented.
//   math block     "$$", verbatim lines, "$$", without blank lines at the edges; on
//                  one line if it was.
//   blockquote     "> " on every line, ">" on blank ones; an empty quote is ">".
//   list           bullet '-' at even list depth, '*' at odd; ordered 1. 2. ...
//                  (Markdown gives the numbers no meaning). Markers padded to
//                  column 4: "-   ", "1.  ", "10. ". A tight list separates
//                  items, and an item's blocks, by '\n'; a loose one by a
//                  blank line.
//   list item      later lines 4 spaces per level; an empty item is "- ". In
//                  a tight item a nested list or quote is still followed by a
//                  blank line, or the next block would continue it lazily.
//   ref defs       lifted out of the tree into top-level groups of
//                  `  [label]: url "title"`. A definition goes after the
//                  top-level block holding its first reference; an
//                  unreferenced one after the top-level block holding or
//                  preceding it (document start if none); a losing duplicate
//                  right after its winner, so it cannot come to win. Within a
//                  group: referenced by first reference, then source order.
//
// Inlines
//   text           always escape \ ` * _ [ {; ']' inside inline/full link text;
//                  '!' right before a link. < > & = are not escapable in this
//                  dialect and go out raw. A whitespace run is one space.
//   emphasis       *em* and **strong**; the character alternates to '_' by
//                  emphasis depth, and flips when it would touch the same
//                  character, so delimiters never merge into a longer run.
//   code span      fence one longer than the longest backtick run; a space of
//                  padding each side when the content starts or ends with '`',
//                  starts and ends with a space, or is empty ("`  `").
//   inline link    [text](url "title"); url in <> when empty with a title, or
//                  spaced, paren-unbalanced, or ending in '\'.
//   full ref       [text][label]
//   short ref      [label], verbatim: the text is the label, and labels match
//                  by bytes. [label][] when it holds a bracket, or a '(', a ':'
//                  or a link follows.
//   autolink       <url>
//   image          ![alt] plus the tail for its style; alt verbatim, since
//                  Markdown does not parse it.
//   HTML, custom   verbatim ({...} around custom). An HTML block's opening tag
//                  keeps its indentation only when the closing tag relies on it.
//   math           $...$ or $$...$$, verbatim, line breaks included; on one line
//                  in a heading. A literal $ is escaped when math is on.
//   wikilink       [[...]] or ![[...]], interior verbatim, never wrapped.
//   hard break     two spaces, newline.
//   title          "...", else '...', else (...), else the first
//                  delimiter that reads back whole.
//
// CommonMark input converts with losses: fences and info strings, the start
// number and ')' delimiter; a backslash hard break becomes two spaces.
//
// Known limits (format refuses): a reference label wrapped across a prefixed
// line in a container has no LABEL node, so nothing can reproduce it (parser);
// lifting a definition out of a one-item list can remove the only blank line
// that made the list loose. With wikilinks on, a `[[` inside a reference label or
// braces goes out verbatim, and the refill can join it with a later line's `]]`.
// A math line that reads as a definition or table divider can become one when the
// lines before it are refilled; so can a lazy one that reads as a list item. Display
// math that starts a paragraph and ends its line at a backslash break becomes a block.
// =============================================================================

enum { FMT_PFX_MAX = 512, FMT_WIDTH = 72 };

// Concatenate two prefix slices into buf (clamped). Returns the joined slice.
static String fmt_pfx(u8 *buf, String a, String b) {
    isize n = 0;
    for (isize i = 0; i < a.len && n < FMT_PFX_MAX; i += 1) buf[n++] = a.data[i];
    for (isize i = 0; i < b.len && n < FMT_PFX_MAX; i += 1) buf[n++] = b.data[i];
    return (String){buf, n};
}

static String fmt_rtrim(String s) {
    while (s.len > 0 && s.data[s.len - 1] == ' ') s.len -= 1;
    return s;
}

static isize fmt_cols(const u8 *s, isize n) {
    isize c = 0;
    for (isize i = 0; i < n; i += 1) c += (s[i] & 0xC0) != 0x80;
    return c;
}

// End the current block's last line; a blank separator line is the enclosing
// prefix with its trailing spaces cut (">" inside a quote, empty elsewhere).
static void fmt_sep(Buf *b, String cont, int blank) {
    buf_byte(b, '\n');
    if (blank) {
        buf_write(b, fmt_rtrim(cont));
        buf_byte(b, '\n');
    }
}

static void fmt_uint(Buf *b, int v) {
    u8 tmp[12];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v > 0) {
        tmp[n++] = (u8)('0' + v % 10);
        v /= 10;
    }
    while (n > 0) buf_byte(b, tmp[--n]);
}

// Whether Markdown reads an inline title back whole: no delimiter inside may be followed by `)`.
static int fmt_title_fits(String title, u8 close) {
    for (isize i = 0; i < title.len; i += 1) {
        if (title.data[i] != close) continue;
        isize j = i + 1;
        while (j < title.len && (title.data[j] == ' ' || title.data[j] == '\t')) j += 1;
        if (j < title.len && title.data[j] == ')') return 0;
    }
    return 1;
}

static void fmt_title(Buf *b, String title, int definition) {
    int dq = str_find_char(title, '"') >= 0, sq = str_find_char(title, '\'') >= 0;
    // A definition's title ends at the last delimiter on its line, so any one will do.
    int parens = str_find_char(title, ')') >= 0 || (title.len && title.data[title.len - 1] == '\\');
    u8 open = !dq ? '"' : !sq ? '\'' : !parens ? '(' : definition || fmt_title_fits(title, '"') ? '"' : '\'';
    if (dq && sq && parens && open == '\'' && !fmt_title_fits(title, open)) { b->overflow = 1; return; }
    buf_byte(b, ' '); buf_byte(b, open); buf_write(b, title); buf_byte(b, open == '(' ? ')' : open);
}

// A bare destination runs to a space and needs balanced parentheses, and a
// trailing '\' would escape the closing ')'.
static int fmt_url_needs_angle(String u) {
    if (u.len == 0 || u.data[0] == '<' || u.data[u.len - 1] == '\\') return 1;
    int depth = 0;
    for (isize i = 0; i < u.len; i += 1) {
        u8 c = u.data[i];
        if (c == ' ' || c == '\t') return 1;
        if (c == '\\' && i + 1 < u.len && fmt_escapee(u.data[i + 1])) { i += 1; continue; }
        if (c == '(') depth += 1;
        else if (c == ')' && --depth < 0) return 1;
    }
    return depth != 0;
}

static void fmt_url(Buf *b, String u) {
    if (fmt_url_needs_angle(u)) { buf_byte(b, '<'); buf_write(b, u); buf_byte(b, '>'); }
    else buf_write(b, u);
}

// =============================================================================
// Paragraph builder: inline content rendered as one logical line, with the
// offsets of the spaces a line may break at. '\n' in it is a forced break.
// =============================================================================

typedef struct {
    Buf b;
    u32 *brk;          // offsets in b of breakable spaces, ascending
    isize nbrk, brk_cap;
    isize nhard;       // line starts after hard breaks, kept from the far end of brk
    int pending;       // a whitespace run waits to become one breakable space
    int started;       // this line has content, so a whitespace run is not leading
    isize open_at;     // start of the run of open markers just written, or -1
    int open_ctx;      // content preceded that run
    int line_state;    // 1 at a fixed line start, 2 in its leading digit run
    int link_text;     // inside inline/full link text: ']' is escaped
    int emph_depth;
    int math;          // '$' is syntax: escape it in text
    int one_line;      // a heading: no '\n' may go out
} Para;

static void p_break_at(Para *p, isize at) {
    if (p->nbrk + p->nhard >= p->brk_cap) { p->b.overflow = 1; return; }
    p->brk[p->nbrk++] = (u32)at;
}

static void p_flush(Para *p) {
    // A '\n' before it is a forced break; the space would lead the next line.
    if (p->pending && p->b.len > 0 && p->b.data[p->b.len - 1] != '\n') {
        p_break_at(p, p->b.len);
        buf_byte(&p->b, ' ');
    }
    p->pending = 0;
}

static void p_ws(Para *p) {
    if (p->open_at >= 0) {
        // Whitespace just inside an opener belongs before it: "* a*" would not
        // open. Only open markers follow open_at, so no break offset moves.
        Buf *b = &p->b;
        u8 before = p->open_ctx ? b->data[p->open_at - 1] : '\n';
        if (before == ' ' || before == '\n') return;
        if (b->len + 1 > b->cap) { b->overflow = 1; return; }
        for (isize k = b->len; k > p->open_at; k -= 1) b->data[k] = b->data[k - 1];
        b->data[p->open_at] = ' ';
        b->len += 1;
        p_break_at(p, p->open_at);
        p->open_at += 1;
        return;
    }
    if (p->started) p->pending = 1;
}

// Before an atom: code span, link tail, autolink, HTML, custom, image.
static void p_atom(Para *p) {
    p_flush(p);
    p->started = 1;
    p->open_at = -1;
    p->line_state = 0;
}

static void p_open(Para *p, String marker) {
    p_flush(p);
    if (p->open_at < 0) {
        p->open_at = p->b.len;
        p->open_ctx = p->started;
    }
    buf_write(&p->b, marker);
    p->started = 1;
    p->line_state = 0;
}

static void p_close(Para *p) {
    p->open_at = -1; // the caller writes the closer; a pending space moves after it
}

// Decoded TEXT. `bang_link`: a link follows, so a final '!' must not become an
// image opener.
// glued: the next node's output starts with a non-space byte right after s, so
// a period ending s is not followed by a space.
static void p_text(Para *p, String s, int bang_link, int glued) {
    for (isize i = 0; i < s.len; i += 1) {
        u8 c = s.data[i];
        if (char_is_space(c)) { p_ws(p); continue; }
        p_flush(p);
        p->started = 1;
        p->open_at = -1;
        int esc = c == '\\' || c == '`' || c == '*' || c == '_' || c == '[' || c == '{'
               || (c == ']' && p->link_text)
               || (c == '!' && bang_link && i + 1 == s.len) || (c == '$' && p->math);
        if (p->line_state == 1) {
            if (c == '#' || c == '-' || c == '+' || c == '>') esc = 1;
            p->line_state = char_is_digit(c) ? 2 : 0;
        } else if (p->line_state == 2) {
            if (c == '.') {
                // Decided by the next output byte, not by where this chunk
                // ends: an escape splits chunks differently on re-parse.
                if (i + 1 == s.len ? !glued : char_is_space(s.data[i + 1])) esc = 1;
                p->line_state = 0;
            } else if (!char_is_digit(c)) {
                p->line_state = 0;
            }
        }
        if (esc) buf_byte(&p->b, '\\');
        buf_byte(&p->b, c);
    }
}

// Hard break: two spaces and a forced break. Whatever whitespace came before it
// was the source's spelling of the break.
static void p_hard_break(Para *p) {
    p->pending = 0;
    buf_write(&p->b, S("  \n"));
    if (p->nbrk + p->nhard < p->brk_cap) {
        p->nhard += 1;
        p->brk[p->brk_cap - p->nhard] = (u32)p->b.len;
    } else p->b.overflow = 1;
    p->started = 0;
    p->open_at = -1;
    p->line_state = 1;
}

// Every text leaf in [first, end), with join bytes: a verbatim chunk run.
static void p_chunks(const MmDoc *doc, isize first, isize end, Buf *b) {
    for (isize j = first; j < end; j += 1) {
        MmNode nd = ND(doc, j);
        if (nd.type != MM_NODE_TEXT && nd.type != MM_NODE_LITERAL_TEXT) continue;
        if (nd.level == MM_JOIN_SPACE) buf_byte(b, ' ');
        else if (nd.level == MM_JOIN_NL) buf_byte(b, '\n');
        buf_write(b, node_text(doc, j));
    }
}

// Alt content has no formatting wrappers, but reference boundaries must keep
// their spelling: formatting does not choose a reference resolution policy.
static void p_alt_chunks(const MmDoc *doc, isize first, isize end, Buf *b) {
    for (isize j = first; j < end; j = ND(doc, j).skip) {
        MmNode nd = ND(doc, j);
        if (nd.type == MM_NODE_LINK || nd.type == MM_NODE_IMAGE) {
            isize content = 0;
            LinkData ld = node_link(doc, j, &content);
            buf_write(b, nd.type == MM_NODE_IMAGE ? S("![") : S("["));
            p_alt_chunks(doc, content, nd.skip, b);
            buf_byte(b, ']');
            if (nd.level == MM_REF_FULL) {
                buf_byte(b, '[');
                buf_write(b, ld.label);
                buf_byte(b, ']');
            } else if (nd.level == MM_REF_COLLAPSED) buf_write(b, S("[]"));
        } else p_chunks(doc, j, nd.skip, b);
    }
}

// Emit a code span, choosing a backtick fence longer than any internal run and
// padding when the parser's one-space strip would otherwise eat content or the
// content would touch the fence. Content is the concatenation of the node's
// chunk children, so the run counter carries across a chunk boundary.
static void p_code_span(const MmDoc *doc, Buf *b, isize ni) {
    int maxrun = 0, cur = 0;
    u8 first = 0, last = 0;
    isize total = 0;
    KIDS(doc, ni, k) {
        // A join contributes a real content byte between chunks: it breaks a
        // backtick run and can be the last byte overall.
        if (ND(doc, k).level != MM_JOIN_NONE) {
            u8 j = ND(doc, k).level == MM_JOIN_SPACE ? (u8)' ' : (u8)'\n';
            cur = 0;
            if (!total) first = j;
            last = j;
            total += 1;
        }
        String s = node_text(doc, k);
        for (isize i = 0; i < s.len; i += 1) {
            if (s.data[i] == '`') {
                cur += 1;
                if (cur > maxrun) maxrun = cur;
            } else {
                cur = 0;
            }
        }
        if (s.len) {
            if (!total) first = s.data[0];
            last = s.data[s.len - 1];
            total += s.len;
        }
    }
    int fence = maxrun + 1;
    int pad = total == 0 || first == '`' || last == '`' || (first == ' ' && last == ' ');
    for (int i = 0; i < fence; i += 1) buf_byte(b, '`');
    if (pad) buf_byte(b, ' ');
    KIDS(doc, ni, k) {
        if (ND(doc, k).level != MM_JOIN_NONE) buf_byte(b, ' ');
        buf_write(b, node_text(doc, k));
    }
    if (pad) buf_byte(b, ' ');
    for (int i = 0; i < fence; i += 1) buf_byte(b, '`');
}

// A link spelled with brackets: anything but an autolink.
static int is_bracket_link(MmNode nd) {
    return nd.type == MM_NODE_LINK && nd.level <= MM_REF_SHORTCUT;
}

// Output starting with '[', which a preceding '!' would turn into an image or embed.
static int opens_bracket(MmNode nd) {
    return is_bracket_link(nd) || (nd.type == MM_NODE_WIKILINK && !nd.level);
}

// A shortcut reference is only safe bare when what follows cannot extend it:
// '(' would make it an inline link, a '[' -- directly or after whitespace, which
// a rewrap may turn into a space -- a full one, and ':' a definition at a line
// start.
static int fmt_short_needs_brackets(const MmDoc *doc, isize next, isize end) {
    for (; next < end; next = ND(doc, next).skip) {
        MmNode nd = ND(doc, next);
        if (is_bracket_link(nd)) return 1;
        if (nd.type != MM_NODE_TEXT) return 0;
        String s = node_text(doc, next);
        if (nd.level == MM_JOIN_NONE && s.len > 0 && (s.data[0] == '(' || s.data[0] == ':')) return 1;
        for (isize i = 0; i < s.len; i += 1) if (!char_is_space(s.data[i])) return 0;
    }
    return 0;
}

static void p_inlines(const MmDoc *doc, Para *p, isize first, isize end);

// Whether node next's output begins with a non-space byte glued to what precedes
// it. Wrappers written with p_open (emphasis, bracket links, brace spans) are
// excluded: whitespace inside the opener is hoisted before it.
static int fmt_glued(const MmDoc *doc, isize next, isize end) {
    if (next >= end) return 0;
    MmNode nd = ND(doc, next);
    if (nd.type == MM_NODE_TEXT || nd.type == MM_NODE_LITERAL_TEXT) {
        String s = node_text(doc, next);
        return nd.level == MM_JOIN_NONE && s.len > 0 && !char_is_space(s.data[0]);
    }
    return nd.type == MM_NODE_CODE_SPAN || nd.type == MM_NODE_IMAGE || nd.type == MM_NODE_HTML_INLINE ||
           nd.type == MM_NODE_WIKILINK || nd.type == MM_NODE_MATH;
}

static void p_emph(const MmDoc *doc, Para *p, isize j, int strong) {
    p_flush(p);
    u8 d = (p->emph_depth & 1) ? '_' : '*';
    if (p->b.len > 0 && p->b.data[p->b.len - 1] == d) d = d == '*' ? '_' : '*';
    u8 m[2] = {d, d};
    String marker = {m, strong ? 2 : 1};
    p_open(p, marker);
    p->emph_depth += 1;
    p_inlines(doc, p, j + 1, ND(doc, j).skip);
    p->emph_depth -= 1;
    p_close(p);
    buf_write(&p->b, marker);
}

static void p_inline(const MmDoc *doc, Para *p, isize j, isize end) {
    MmNode nd = ND(doc, j);
    isize next = nd.skip;
    Buf *b = &p->b;
    switch (nd.type) {
        case MM_NODE_TABLE_CELL:
            p_inlines(doc, p, j + 1, nd.skip);
            break;
        case MM_NODE_TEXT:
        case MM_NODE_LITERAL_TEXT:
            if (nd.level != MM_JOIN_NONE) p_ws(p);
            p_text(p, node_text(doc, j), next < end && opens_bracket(ND(doc, next)), fmt_glued(doc, next, end));
            break;
        case MM_NODE_EMPH:
        case MM_NODE_STRONG:
            p_emph(doc, p, j, nd.type == MM_NODE_STRONG);
            break;
        case MM_NODE_CODE_SPAN:
            p_atom(p);
            p_code_span(doc, b, j);
            break;
        case MM_NODE_LINK: {
            isize content = j + 1;
            LinkData ld = node_link(doc, j, &content);
            if (nd.level == MM_REF_AUTOLINK_URI || nd.level == MM_REF_AUTOLINK_EMAIL) {
                p_atom(p);
                buf_byte(b, '<');
                buf_write(b, ld.url);
                buf_byte(b, '>');
                break;
            }
            // TODO: collapsed <-> shortcut is meaning-preserving only for a defined
            // label. Undefined, `[x][]` -> `[x]` and `[x]:` -> `[x][]:` change the
            // rendered text, and mm_ast_dump (collapsed == shortcut) cannot tell.
            // Candidate: label lookup in document.c, canonicalize resolved refs only,
            // dump unresolved ones as literal text.
            if ((nd.level == MM_REF_SHORTCUT || nd.level == MM_REF_COLLAPSED) && ld.label.data) {
                // The text is the label, matched by its bytes: send it verbatim.
                int brackets = str_find_char(ld.label, '[') >= 0 || str_find_char(ld.label, ']') >= 0
                            || fmt_short_needs_brackets(doc, next, end);
                p_atom(p);
                buf_byte(b, '[');
                buf_write(b, ld.label);
                buf_write(b, brackets ? S("][]") : S("]"));
                break;
            }
            p_open(p, S("["));
            p->link_text += 1;
            p_inlines(doc, p, content, nd.skip);
            p->link_text -= 1;
            p_close(p);
            if (nd.level == MM_REF_INLINE) {
                buf_write(b, S("]("));
                if (ld.url.data) fmt_url(b, ld.url);
                else if (ld.title.data) buf_write(b, S("<>"));
                if (ld.title.data) fmt_title(b, ld.title, 0);
                buf_byte(b, ')');
            } else if (nd.level == MM_REF_FULL) {
                // An undefined label leaves text, where the blank shows.
                buf_write(b, nd.aux ? S("] [") : S("]["));
                buf_write(b, ld.label);
                buf_byte(b, ']');
            } else {
                buf_write(b, fmt_short_needs_brackets(doc, next, end) ? S("][]") : S("]"));
            }
            break;
        }
        case MM_NODE_IMAGE: {
            isize content = j + 1;
            LinkData ld = node_link(doc, j, &content);
            p_atom(p);
            buf_write(b, S("!["));
            p_alt_chunks(doc, content, nd.skip, b);
            buf_byte(b, ']');
            if (nd.level == MM_REF_INLINE) {
                buf_byte(b, '(');
                if (ld.url.data) fmt_url(b, ld.url);
                else if (ld.title.data) buf_write(b, S("<>"));
                if (ld.title.data) fmt_title(b, ld.title, 0);
                buf_byte(b, ')');
            } else if (nd.level == MM_REF_FULL) {
                buf_write(b, nd.aux ? S(" [") : S("["));
                buf_write(b, ld.label);
                buf_byte(b, ']');
            } else if (nd.level == MM_REF_COLLAPSED || fmt_short_needs_brackets(doc, next, end)) {
                buf_write(b, S("[]"));
            }
            break;
        }
        case MM_NODE_HARD_BREAK:
            p_hard_break(p);
            break;
        case MM_NODE_HTML_INLINE:
            p_atom(p);
            if (nd.level == MM_JOIN_NL) buf_byte(b, '\n');
            if (nd.skip == j + 1) buf_write(b, node_text(doc, j));
            else {
                for (isize c = j + 1; c < nd.skip; c = ND(doc, c).skip) {
                    if (ND(doc, c).level == MM_JOIN_NL) buf_byte(b, '\n');
                    buf_write(b, node_text(doc, c));
                }
            }
            break;
        case MM_NODE_BRACE_SPAN:
            p_atom(p);
            buf_byte(b, '{');
            buf_write(b, node_text(doc, j));
            buf_byte(b, '}');
            break;
        case MM_NODE_MATH: {
            p_atom(p);
            String fence = nd.level ? S("$$") : S("$");
            buf_write(b, fence);
            isize at = b->len;
            p_chunks(doc, j + 1, nd.skip, b);
            if (p->one_line) {
                // A space just inside either single dollar disables math on reparse.
                isize stop = b->len;
                b->len = at;
                if (!nd.level) {
                    while (at < stop && char_is_space(b->data[at])) at += 1;
                    while (at < stop && char_is_space(b->data[stop - 1])) stop -= 1;
                }
                for (; at < stop; at += 1)
                    b->data[b->len++] = b->data[at] == '\n' ? ' ' : b->data[at];
            }
            buf_write(b, fence);
            break;
        }
        case MM_NODE_WIKILINK:
            p_atom(p);
            buf_write(b, nd.level ? S("![[") : S("[["));
            buf_write(b, node_text(doc, j));
            buf_write(b, S("]]"));
            break;
        case MM_NODE_URL:
        case MM_NODE_TITLE:
        case MM_NODE_LABEL:
            break;
        default: // Generic SPAN: its children only
            p_inlines(doc, p, j + 1, nd.skip);
            break;
    }
}

static void p_inlines(const MmDoc *doc, Para *p, isize first, isize end) {
    for (isize j = first; j < end; j = ND(doc, j).skip) p_inline(doc, p, j, end);
}

// A line may not start where the parser would read a block opener. '=' cannot be
// escaped in this dialect, so the fill avoids these starts instead. ("[x]:" cannot occur: a shortcut before ':' is written
// "[x][]".)
static int fmt_unsafe_start(const u8 *s, isize n) {
    if (n <= 0) return 0;
    u8 c = s[0];
    if (c == '>' || c == '#' || c == '=' || c == '-' || c == '+') return 1;
    // A soft wrap must not turn the previous line into a pipe-table header.
    // Reject divider prefixes without walking the rest of the paragraph.
    if (c == ':') return n > 1 && s[1] == '-';
    if (c == '|') {
        isize j = 1;
        while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
        return j < n && (s[j] == '-' || (s[j] == ':' && j + 1 < n && s[j + 1] == '-'));
    }
    isize i = 0;
    while (i < n && char_is_digit(s[i])) i += 1;
    return i > 0 && i < n && s[i] == '.';
}

// The first '-' of a line that reads as a table's delimiter row, or -1. A fill can
// avoid starting such a line, but not after a hard break: there the dash is escaped.
static isize fmt_delimiter_dash(String text) {
    if (!mm_pipe_columns(str_trim(text))) return -1;
    isize dash = 0;
    while (text.data[dash] != '-') dash++;
    return dash;
}

// Display math alone on its lines would be a block, so a fill breaks on neither side.
static int fmt_beside_display(const u8 *s, isize at, isize end) {
    return (at + 1 < end && s[at] == '$' && s[at + 1] == '$') || (at >= 3 && s[at - 3] == '$' && s[at - 2] == '$');
}

// Greedy fill of the built paragraph. Atoms are the runs between break offsets
// and forced '\n's. A line takes atoms while they fit; at the first that does
// not, it breaks there if that atom may start a line, else at the last earlier
// atom that may, else it runs long to the next one that may.
static void fmt_fill(Buf *out, const Para *p, String first, String cont) {
    const u8 *s = p->b.data;
    isize n = p->b.len, bi = 0, pos = 0, hard = 0;
    int line = 0;
    for (;;) {
        isize seg_end = pos;
        while (seg_end < n && s[seg_end] != '\n') seg_end += 1;
        isize be = bi;
        while (be < p->nbrk && (isize)p->brk[be] < seg_end) be += 1;
        isize m = be - bi; // breaks in this segment; atoms 0..m
        int after_hard = hard < p->nhard && (isize)p->brk[p->brk_cap - 1 - hard] == pos;
        hard += after_hard;
#define ATOM_START(k) ((k) == 0 ? pos : (isize)p->brk[bi + (k) - 1] + 1)
#define ATOM_END(k) ((k) == m ? seg_end : (isize)p->brk[bi + (k)])
#define ATOM_W(k) fmt_cols(s + ATOM_START(k), ATOM_END(k) - ATOM_START(k))
#define ATOM_UNSAFE(k) (fmt_unsafe_start(s + ATOM_START(k), seg_end - ATOM_START(k)) || \
                        (p->math && fmt_beside_display(s, ATOM_START(k), seg_end)))
        for (isize i = 0; i <= m;) {
            String pf = line == 0 ? first : cont;
            buf_write(out, pf);
            isize col = fmt_cols(pf.data, pf.len), w = ATOM_W(i), j = i + 1;
            isize last_safe = i;
            while (j <= m) {
                isize wj = ATOM_W(j);
                int safe = !ATOM_UNSAFE(j);
                if (col + w + 1 + wj <= FMT_WIDTH) {
                    if (safe) last_safe = j;
                    w += 1 + wj; j += 1; continue;
                }
                if (safe) break;
                if (last_safe > i) { j = last_safe; break; }
                w += 1 + wj;
                j += 1;
            }
            String text = {(u8 *)s + ATOM_START(i), ATOM_END(j - 1) - ATOM_START(i)};
            isize dash = after_hard && i == 0 ? fmt_delimiter_dash(text) : -1;
            if (dash >= 0) {
                buf_write(out, (String){text.data, dash});
                buf_byte(out, '\\');
                text = (String){text.data + dash, text.len - dash};
            }
            buf_write(out, text);
            line += 1;
            if (j <= m) buf_byte(out, '\n');
            i = j;
        }
#undef ATOM_START
#undef ATOM_END
#undef ATOM_W
#undef ATOM_UNSAFE
        if (seg_end >= n) break;
        buf_byte(out, '\n');
        pos = seg_end + 1;
        bi = be;
    }
}

// =============================================================================
// Blocks
// =============================================================================

typedef struct {
    const MmDoc *doc;
    Buf *out;
    Arena *a;
} Fmt;

// Render [first, end) into a paragraph builder whose scratch comes off the
// arena tail, sized from the source extent the nodes cover: escaping at most
// doubles a byte, and each node adds a few bytes of markers at most. The caller
// rewinds the arena after using the result.
static int fmt_build(Fmt *f, Para *p, isize first, isize end, int line_state) {
    const MmDoc *doc = f->doc;
    isize lo = doc->len, hi = 0;
    for (isize j = first; j < end; j += 1) {
        MmSlice payload = mm_node_payload(&ND(doc, j));
        if (!payload.len) continue;
        if ((isize)payload.off < lo) lo = payload.off;
        isize stop = (isize)payload.off + (isize)payload.len;
        if (stop > hi) hi = stop;
    }
    isize span = hi > lo ? hi - lo : 0, nodes = end - first;
    isize cap = arena_size_sum(arena_size_sum(arena_array_size(span, 2),
                                             arena_array_size(nodes, 16)), 64);
    isize brk_cap = arena_size_sum(arena_size_sum(span, nodes), 16);
    u8 *mem = arena_alloc_tail_nozero(f->a, cap);
    u32 *brk = arena_alloc_tail_array_nozero(f->a, brk_cap, sizeof(u32));
    if (!mem || !brk) { f->out->overflow = 1; return 0; }
    *p = (Para){0};
    p->b = buf_make(mem, cap);
    p->brk = brk;
    p->brk_cap = brk_cap;
    p->open_at = -1;
    p->line_state = line_state;
    p->math = (doc->mode & MM_PARSE_MATH) != 0;
    p->one_line = ND(doc, first - 1).type == MM_NODE_HEADING;
    p_inlines(doc, p, first, end);
    if (p->b.overflow) { f->out->overflow = 1; return 0; }
    return 1;
}

// A leaf block's content as one logical run: its chunk children with their
// join bytes, or its own slice. Off the arena tail; the caller rewinds.
// `lines`: code and custom blocks, whose lines carry no endings; the last
// line's is implied and spelled out here.
static String fmt_logical(Fmt *f, isize i, isize first, isize end, int lines) {
    const MmDoc *doc = f->doc;
    if (ND(doc, i).skip == i + 1) return node_text(doc, i);
    isize size = 0;
    for (isize j = first; j < end; j += 1)
        size = arena_size_sum(size, (isize)ND(doc, j).text_len + 1);
    size = arena_size_sum(size, 1);
    u8 *mem = arena_alloc_tail_nozero(f->a, size);
    if (!mem) { f->out->overflow = 1; return (String){0}; }
    Buf b = buf_make(mem, size);
    p_chunks(doc, first, end, &b);
    if (lines && first < end) buf_byte(&b, '\n');
    return (String){mem, b.len};
}

// Lines of `s`, the first after `first`, the rest after '\n' + `cont`, each
// line's text after `indent`. A blank line gets only the trimmed prefix. A final
// '\n' ends the last line rather than opening an empty one.
static void fmt_lines(Buf *out, String s, String first, String cont, String indent) {
    isize start = 0;
    int line = 0;
    if (s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
    for (isize i = 0; i <= s.len; i += 1) {
        if (i < s.len && s.data[i] != '\n') continue;
        String pf = line == 0 ? first : cont;
        if (line > 0) buf_byte(out, '\n');
        if (i == start) {
            buf_write(out, fmt_rtrim(pf));
        } else {
            buf_write(out, pf);
            buf_write(out, indent);
            buf_write(out, (String){s.data + start, i - start});
        }
        line += 1;
        start = i + 1;
    }
}

static void fmt_block(Fmt *f, isize i, String first, String cont, int ldepth);

static void fmt_item(Fmt *f, isize it, String base, String cont, String marker,
                     String padded, int ldepth, int loose) {
    const MmDoc *doc = f->doc;
    u8 cb[FMT_PFX_MAX], fb[FMT_PFX_MAX];
    String icont = fmt_pfx(cb, cont, S("    "));
    int k = 0, prev = 0;
    KIDS(doc, it, c) {
        MmNode nd = ND(doc, c);
        if (nd.type == MM_NODE_REF_DEFS) continue;
        String cfirst = icont;
        if (k == 0) {
            // An indented opener would not be one: code's indent is its own,
            // and a custom block's '{' must sit right after the prefix.
            int tight = nd.type == MM_NODE_CODE_BLOCK || nd.type == MM_NODE_CUSTOM;
            u8 mb[16];
            String mk = marker;
            if (tight) {
                mem_copy(mb, marker.data, marker.len);
                mb[marker.len] = ' ';
                mk = (String){mb, marker.len + 1};
            }
            cfirst = fmt_pfx(fb, base, tight ? mk : padded);
        } else {
            // A line right after a nested list or quote would continue its last
            // paragraph lazily; the blank line ends it without making this
            // list loose.
            fmt_sep(f->out, icont, loose || prev == MM_NODE_LIST || prev == MM_NODE_BLOCKQUOTE);
        }
        fmt_block(f, c, cfirst, icont, ldepth);
        prev = nd.type;
        k += 1;
    }
    if (k == 0) { // empty item: the marker needs its space to be one
        buf_write(f->out, base);
        buf_write(f->out, marker);
        buf_byte(f->out, ' ');
    }
}

static void fmt_list(Fmt *f, isize i, String first, String cont, int ldepth) {
    const MmDoc *doc = f->doc;
    MmNode nd = ND(doc, i);
    int ordered = (nd.aux & MM_AUX_ORDERED) != 0, loose = (nd.aux & MM_AUX_LOOSE) != 0;
    int num = 1, k = 0;
    KIDS(doc, i, it) {
        u8 mb[16], pb[16];
        Buf mk = buf_make(mb, sizeof mb);
        if (ordered) {
            fmt_uint(&mk, num++);
            buf_byte(&mk, '.');
        } else {
            buf_byte(&mk, (ldepth & 1) ? '*' : '-');
        }
        String marker = {mb, mk.len};
        Buf pd = buf_make(pb, sizeof pb);
        buf_write(&pd, marker);
        do buf_byte(&pd, ' '); while (pd.len < 4);
        if (k > 0) fmt_sep(f->out, cont, loose);
        fmt_item(f, it, k == 0 ? first : cont, cont, marker, (String){pb, pd.len}, ldepth + 1, loose);
        k += 1;
    }
}

// Width from the decimal point to the end, zero for an integer, -1 for text.
static isize fmt_decimal_tail(String s) {
    isize i = 0;
    if (i < s.len && s.data[i] == '~') i++;
    if (i < s.len && (s.data[i] == '-' || s.data[i] == '+')) i++;
    isize digits = i;
    while (i < s.len && char_is_digit(s.data[i])) i++;
    if (i == s.len) return i > digits ? 0 : -1;
    if (s.data[i] != '.') return -1;
    isize dot = i++;
    while (i < s.len && char_is_digit(s.data[i])) i++;
    return i == s.len && (dot > digits || i > dot + 1) ? i - dot : -1;
}

typedef struct { isize width, tail; } FmtCellSize;

// Pipe escaping belongs to the table layer, including inside verbatim inlines.
static isize fmt_table_cell(Fmt *f, isize cell, int emit, isize *tail, int *delimiter, int escape_dash) {
    u8 *mark = f->a->end;
    Para p;
    isize width = 0;
    if (fmt_build(f, &p, cell, ND(f->doc, cell).skip, 0)) {
        if (!emit) width = table_display_width((String){p.b.data, p.b.len});
        if (tail) *tail = fmt_decimal_tail((String){p.b.data, p.b.len});
        if (delimiter && *delimiter) {
            String s = str_trim((String){p.b.data, p.b.len});
            *delimiter = s.len && s.data[0] != '|' && s.data[s.len - 1] != '|' && mm_pipe_columns(s) == 1;
        }
        isize slashes = 0;
        for (isize k = 0; k < p.b.len; k += 1) {
            u8 c = p.b.data[k];
            if (c == '|' && !(slashes & 1)) {
                if (emit) buf_byte(f->out, '\\');
                width += 1;
            }
            if (c == '-' && escape_dash) {
                if (emit) buf_byte(f->out, '\\');
                width += 1;
                escape_dash = 0;
            }
            if (emit) buf_byte(f->out, c);
            slashes = c == '\\' ? slashes + 1 : 0;
        }
    }
    f->a->end = mark;
    return width;
}

static void fmt_table(Fmt *f, isize table, String first, String cont) {
    const MmDoc *doc = f->doc;
    isize cols = 0, header_cols = 0, cells = 0;
    KIDS(doc, table, row) {
        isize n = 0;
        KIDS(doc, row, cell) n += 1;
        cells += n;
        if (row == table + 1) header_cols = n;
        if (n > cols) cols = n;
    }
    if (!header_cols) { f->out->overflow = 1; return; }
    isize *width = arena_alloc_tail_array_nozero(f->a, cols, sizeof(isize));
    u8 *align = arena_alloc_tail_array_nozero(f->a, cols, sizeof(u8));
    FmtCellSize *sizes = arena_alloc_tail_array_nozero(f->a, cells, sizeof(*sizes));
    FmtCellSize *decimal = arena_alloc_tail_array_nozero(f->a, cols, sizeof(*decimal));
    if (!width || !align || !sizes || !decimal) { f->out->overflow = 1; return; }
    for (isize c = 0; c < cols; c += 1) {
        width[c] = 3; align[c] = MM_TABLE_ALIGN_DEFAULT;
        decimal[c] = (FmtCellSize){0};
    }
    isize measured = 0;
    int delimiter = 1;
    KIDS(doc, table, row) {
        int header = row == table + 1;
        isize c = 0;
        KIDS(doc, row, cell) {
            if (header) {
                align[c] = ND(doc, cell).level;
                width[c] = 3 + (align[c] == MM_TABLE_ALIGN_LEFT || align[c] == MM_TABLE_ALIGN_RIGHT ? 1 : align[c] == MM_TABLE_ALIGN_CENTER ? 2 : 0);
            }
            isize tail = -1;
            isize n = fmt_table_cell(f, cell, 0, !header && align[c] == MM_TABLE_ALIGN_RIGHT ? &tail : NULL,
                                     header ? &delimiter : NULL, 0);
            if (f->out->overflow) return;
            sizes[measured++] = (FmtCellSize){n, tail};
            if (tail >= 0) {
                if (n - tail > decimal[c].width) decimal[c].width = n - tail;
                if (tail > decimal[c].tail) decimal[c].tail = tail;
            }
            if (n > width[c]) width[c] = n;
            c += 1;
        }
    }
    // In a tight list, a header like `| - |` would divide the preceding paragraph.
    if (delimiter) {
        sizes[0].width += 1;
        if (sizes[0].width > width[0]) width[0] = sizes[0].width;
    }
    measured = 0;
    for (isize c = 0; c < header_cols; c++) {
        isize n = decimal[c].width + decimal[c].tail;
        if (n > width[c]) width[c] = n;
    }
    KIDS(doc, table, row) {
        int header = row == table + 1;
        if (!header) buf_byte(f->out, '\n');
        buf_write(f->out, header ? first : cont);
        buf_byte(f->out, '|');
        isize c = 0;
        KIDS(doc, row, cell) {
            if (f->out->overflow) return;
            buf_byte(f->out, ' ');
            FmtCellSize size = sizes[measured++];
            isize padding = width[c] - size.width;
            isize before = align[c] == MM_TABLE_ALIGN_RIGHT ? padding : align[c] == MM_TABLE_ALIGN_CENTER ? padding / 2 : 0;
            if (size.tail >= 0) before -= decimal[c].tail - size.tail;
            for (isize k = 0; k < before; k += 1) buf_byte(f->out, ' ');
            fmt_table_cell(f, cell, 1, NULL, NULL, delimiter && header && !c);
            for (isize k = before; k < padding; k += 1) buf_byte(f->out, ' ');
            buf_write(f->out, S(" |"));
            c += 1;
        }
        for (; c < header_cols; c += 1) {
            if (f->out->overflow) return;
            buf_byte(f->out, ' ');
            for (isize k = 0; k < width[c]; k += 1) buf_byte(f->out, ' ');
            buf_write(f->out, S(" |"));
        }
        if (header) {
            buf_byte(f->out, '\n');
            buf_write(f->out, cont);
            buf_byte(f->out, '|');
            for (c = 0; c < header_cols; c += 1) {
                int left = align[c] == MM_TABLE_ALIGN_LEFT || align[c] == MM_TABLE_ALIGN_CENTER;
                int right = align[c] == MM_TABLE_ALIGN_CENTER || align[c] == MM_TABLE_ALIGN_RIGHT;
                buf_byte(f->out, ' ');
                if (left) buf_byte(f->out, ':');
                for (isize k = left + right; k < width[c]; k += 1) buf_byte(f->out, '-');
                if (right) buf_byte(f->out, ':');
                buf_write(f->out, S(" |"));
            }
        }
    }
}

static void fmt_block(Fmt *f, isize i, String first, String cont, int ldepth) {
    const MmDoc *doc = f->doc;
    Buf *out = f->out;
    MmNode nd = ND(doc, i);
    u8 *mark = f->a->end;
    isize math, math_end;
    if (math_lines(doc, i, &math, &math_end)) {
        int one_line = nd.type == MM_NODE_MATH_BLOCK && math + 1 == math_end &&
                       ND(doc, math).text_off == nd.text_off + 2 &&
                       doc->base[ND(doc, math).text_off + ND(doc, math).text_len] == '$';
        buf_write(out, first);
        buf_write(out, S("$$"));
        if (one_line) buf_write(out, node_text(doc, math));
        else {
            buf_byte(out, '\n');
            if (math < math_end) {
                String s = fmt_logical(f, i, math, math_end, 1);
                if (s.len && ND(doc, math).level == MM_JOIN_NL) s = str_slice(s, 1, s.len - 1);
                fmt_lines(out, s, cont, cont, S(""));
                buf_byte(out, '\n');
            }
            buf_write(out, cont);
        }
        buf_write(out, S("$$"));
        f->a->end = mark;
        return;
    }
    switch (nd.type) {
        case MM_NODE_TABLE:
            fmt_table(f, i, first, cont);
            break;
        case MM_NODE_PARAGRAPH: {
            Para p;
            if (fmt_build(f, &p, i + 1, nd.skip, 1)) fmt_fill(out, &p, first, cont);
            break;
        }
        case MM_NODE_HEADING: {
            Para p;
            if (!fmt_build(f, &p, i + 1, nd.skip, 0)) break;
            String text = {p.b.data, p.b.len};
            if (nd.level <= 2 && text.len > 0 && text.data[text.len - 1] == '#') {
                f->a->end = mark;
                if (!fmt_build(f, &p, i + 1, nd.skip, 1)) break;
                text = (String){p.b.data, p.b.len};
                buf_write(out, first);
                buf_write(out, text);
                buf_byte(out, '\n');
                buf_write(out, cont);
                u8 u = nd.level == 1 ? '=' : '-';
                for (isize k = fmt_cols(text.data, text.len); k > 0; k -= 1) buf_byte(out, u);
                break;
            }
            buf_write(out, first);
            for (int k = 0; k < nd.level; k += 1) buf_byte(out, '#');
            if (text.len) buf_byte(out, ' ');
            buf_write(out, text);
            break;
        }
        case MM_NODE_THEMATIC_BREAK:
            buf_write(out, first);
            buf_write(out, S("___"));
            break;
        case MM_NODE_CODE_BLOCK: {
            // Content starts after a fenced block's info string (CommonMark
            // input), which Markdown cannot say and is dropped.
            isize content = i + 1;
            node_link(doc, i, &content);
            fmt_lines(out, fmt_logical(f, i, content, nd.skip, 1), first, cont, S("    "));
            break;
        }
        case MM_NODE_HTML_BLOCK: {
            // The payload starts at `<`, without the indentation before it. A block
            // that reaches an indented closer across a blank line needs it back:
            // a closer deeper than its opener would not end the block.
            u8 fb[FMT_PFX_MAX];
            isize indent = nd.skip > i + 1 ? (isize)ND(doc, i + 1).text_off - (isize)nd.text_off : 0;
            int blank = 0, closer = 0;
            if (indent > 0) KIDS(doc, i, c) {
                String line = node_text(doc, c), text = str_trim(line);
                blank |= !text.len;
                closer = line.len > text.len && text.len > 1 && line.data[0] == ' '
                      && text.data[0] == '<' && text.data[1] == '/';
            }
            String lead = blank && closer && indent <= 3
                ? fmt_pfx(fb, first, str_slice(S("   "), 0, indent)) : first;
            fmt_lines(out, fmt_logical(f, i, i + 1, nd.skip, 0), lead, cont, S(""));
            break;
        }
        case MM_NODE_CUSTOM: {
            buf_write(out, first);
            buf_byte(out, '{');
            String s = fmt_logical(f, i, i + 1, nd.skip, 1);
            if (s.len) {
                buf_byte(out, '\n');
                fmt_lines(out, s, cont, cont, S(""));
            }
            buf_byte(out, '\n');
            buf_write(out, cont);
            buf_byte(out, '}');
            break;
        }
        case MM_NODE_BLOCKQUOTE: {
            u8 fb[FMT_PFX_MAX], cb[FMT_PFX_MAX];
            String qfirst = fmt_pfx(fb, first, S("> ")), qcont = fmt_pfx(cb, cont, S("> "));
            int k = 0;
            KIDS(doc, i, c) {
                if (ND(doc, c).type == MM_NODE_REF_DEFS) continue;
                if (k > 0) fmt_sep(out, qcont, 1);
                fmt_block(f, c, k == 0 ? qfirst : qcont, qcont, ldepth);
                k += 1;
            }
            if (k == 0) buf_write(out, fmt_rtrim(qfirst));
            break;
        }
        case MM_NODE_LIST:
            fmt_list(f, i, first, cont, ldepth);
            break;
        case MM_NODE_LIST_ITEM: // driven by its list; reached directly, a bullet item
            fmt_item(f, i, first, cont, S("-"), S("-   "), ldepth + 1, (nd.aux & MM_AUX_LOOSE) != 0);
            break;
        case MM_NODE_REF_DEFS: // placed by mm_render_fmt, never in the tree walk
            break;
        default: {
            Para p;
            if (fmt_build(f, &p, i, nd.skip, 1)) fmt_fill(out, &p, first, cont);
            break;
        }
    }
    f->a->end = mark;
}

// =============================================================================
// Reference-definition placement (see the header). Definitions are indexed by
// ordinal 0..n-1 in document order.
// =============================================================================

typedef struct {
    LinkData *ld;
    isize *place;  // top-level ordinal the definition follows, -1 = start
    isize *key;    // order within the group
} DefPlan;

static int def_label_cmp(const void *ctx, isize a, isize b) {
    const DefPlan *d = ctx;
    return mm_label_cmp(d->ld[a].label, d->ld[b].label);
}

static int def_place_cmp(const void *ctx, isize a, isize b) {
    const DefPlan *d = ctx;
    if (d->place[a] != d->place[b]) return d->place[a] < d->place[b] ? -1 : 1;
    if (d->key[a] != d->key[b]) return d->key[a] < d->key[b] ? -1 : 1;
    return a < b ? -1 : a > b;
}

// Top-level ordinal of node x: the last top-level block starting at or before x.
static isize fmt_top_of(const isize *tstart, isize t, isize x) {
    isize lo = 0, hi = t;
    while (hi - lo > 1) {
        isize mid = lo + (hi - lo) / 2;
        if (tstart[mid] <= x) lo = mid;
        else hi = mid;
    }
    return lo;
}

static void fmt_def(Buf *b, LinkData ld) {
    buf_write(b, S("  ["));
    buf_write(b, ld.label);
    buf_write(b, S("]: "));
    if (ld.url.data) fmt_url(b, ld.url);
    else buf_write(b, S("<>"));
    if (ld.title.data) fmt_title(b, ld.title, 1);
}

isize mm_render_fmt(MmDoc *doc, char *output, isize output_len) {
    Buf b = buf_make(output, output_len);
    if (!doc || doc->node_count == 0) return b.overflow ? -1 : b.len;
    if (!doc->arena || doc->arena->oom) return -1;
    Arena *a = doc->arena;
    u8 *scratch_mark = a->end;

    Fmt f = {doc, &b, a};
    isize n = doc->ref_def_count;
    if (!n) {
        KIDS(doc, 0, c) {
            if (c != 1) buf_write(&b, S("\n\n"));
            fmt_block(&f, c, S(""), S(""), 0);
            if (a->oom || b.overflow) goto fmt_done;
        }
        if (ND(doc, 0).skip > 1) buf_byte(&b, '\n');
        goto fmt_done;
    }

    isize t = 0;
    KIDS(doc, 0, c) t += 1;
    isize *tstart = arena_alloc_tail_array_nozero(a, t + 1, sizeof(isize));
    LinkData *ld = arena_alloc_tail_array_nozero(a, n + 1, sizeof(LinkData));
    isize *dnode = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *place = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *key = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *first_ref = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *winner = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *by_label = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *order = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    isize *tmp = arena_alloc_tail_array_nozero(a, n + 1, sizeof(isize));
    if (!tstart || !ld || !dnode || !place || !key || !first_ref || !winner || !by_label || !order || !tmp)
        goto fmt_done;
    t = 0;
    KIDS(doc, 0, c) tstart[t++] = c;
    isize d = 0;
    for (isize i = 0; i < doc->node_count; i += 1) {
        if (doc->nodes[i].type != MM_NODE_REF_DEF) continue;
        dnode[d] = i;
        ld[d] = node_refdef(doc, i);
        if (a->oom) goto fmt_done;
        first_ref[d] = -1;
        by_label[d] = d;
        d += 1;
    }
    DefPlan plan = {ld, place, key};
    // Sorted by label, stably: the first of each equal run is the one that wins.
    mm_sort_idx(by_label, tmp, n, def_label_cmp, &plan);
    for (isize k = 0; k < n; k += 1) {
        int same = k > 0 && mm_label_cmp(ld[by_label[k - 1]].label, ld[by_label[k]].label) == 0;
        winner[by_label[k]] = same ? winner[by_label[k - 1]] : by_label[k];
    }
    // First reference per winner, in document order.
    for (isize i = 0; i < doc->node_count && n > 0; i += 1) {
        MmNode nd = doc->nodes[i];
        int ref = (nd.type == MM_NODE_LINK || nd.type == MM_NODE_IMAGE) && mm_ref_needs_lookup(nd.level);
        if (!ref) continue;
        String label = node_link(doc, i, NULL).label;
        if (a->oom) goto fmt_done;
        isize lo = 0, hi = n;
        while (lo < hi) {
            isize mid = lo + (hi - lo) / 2;
            if (mm_label_cmp(ld[by_label[mid]].label, label) < 0) lo = mid + 1;
            else hi = mid;
        }
        if (lo < n && mm_label_cmp(ld[by_label[lo]].label, label) == 0) {
            isize w = by_label[lo];
            if (first_ref[w] < 0) first_ref[w] = i;
        }
    }
    for (isize k = 0; k < n; k += 1) {
        if (winner[k] != k) continue;
        if (first_ref[k] >= 0) {
            place[k] = fmt_top_of(tstart, t, first_ref[k]);
            key[k] = first_ref[k];
        } else {
            isize top = fmt_top_of(tstart, t, dnode[k]);
            while (top >= 0 && ND(doc, tstart[top]).type == MM_NODE_REF_DEFS) top -= 1;
            place[k] = top;
            key[k] = doc->node_count + dnode[k];
        }
    }
    for (isize k = 0; k < n; k += 1) {
        if (winner[k] == k) continue;
        place[k] = place[winner[k]];
        key[k] = key[winner[k]];
    }
    for (isize k = 0; k < n; k += 1) order[k] = k;
    mm_sort_idx(order, tmp, n, def_place_cmp, &plan);

    isize next = 0;
    int wrote = 0;
    for (isize top = -1; top < t; top += 1) {
        if (top >= 0) {
            if (ND(doc, tstart[top]).type == MM_NODE_REF_DEFS) continue;
            if (wrote) buf_write(&b, S("\n\n"));
            fmt_block(&f, tstart[top], S(""), S(""), 0);
            if (a->oom || b.overflow) goto fmt_done;
            wrote = 1;
        }
        if (next < n && place[order[next]] == top) {
            if (wrote) buf_write(&b, S("\n\n"));
            for (int k = 0; next < n && place[order[next]] == top; next += 1, k += 1) {
                if (k > 0) buf_byte(&b, '\n');
                fmt_def(&b, ld[order[next]]);
            }
            wrote = 1;
        }
    }
    if (wrote) buf_byte(&b, '\n');
fmt_done: {
        int oom = a->oom;
        a->end = scratch_mark;
        a->oom = 0;
        return b.overflow || oom ? -1 : b.len;
    }
}

#endif // MM_FORMAT_C

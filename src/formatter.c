// Canonical Markdown output from the shared flat document.
#ifndef MM_FORMAT_C
#define MM_FORMAT_C

// =============================================================================
// Format Output Mode — re-emit the AST as canonical Markdown.
//
// Layout rules:
//   - blocks separated by one blank line;
//   - a marker block's marker ('>', '-'/'*'/'+', 'N.') is padded so content
//     starts at column 4, and appears only on the block's first line;
//   - continuation (wrapped) lines and later blocks of the same item are
//     indented 4 spaces per nesting level;
//   - a blockquote's blank separator line carries a bare '>' (keeps a
//     multi-paragraph quote one block); a list item's is a plain blank line;
//   - code blocks render 4-space indented (fenced info strings were discarded).
//
// Markdown input round-trips to an identical AST (verified by mm_ast_equal).
// CommonMark input is converted to Markdown and may lose unsupported syntax.
// =============================================================================

// The formatter reads source slices directly from its document.

enum { FMT_PFX_MAX = 512 };

// Escape characters that would otherwise start inline markdown syntax, so a
// literal that was escaped in the source ("\*") does not re-form a construct.
// The parser's escape unsplits to the same literal, and mm_ast_equal coalesces
// adjacent TEXT, so the extra node boundary the escape introduces does not
// matter.
static void md_escape(Buf *b, String s) {
    isize run = 0, i = 0;
    while (i < s.len) {
        u8 c = s.data[i];
        // '{' opens a custom span, so a literal one must go back out escaped or
        // it would re-parse as syntax. '}' needs no escape: it is only special
        // after an unescaped '{', and this run has none left.
        int esc = c == '\\' || c == '*' || c == '_' || c == '`' || c == '[' || c == '{';
        if (!esc) { i++; continue; }
        if (i > run) buf_write(b, (String){s.data + run, i - run});
        buf_byte(b, '\\');
        buf_byte(b, c);
        i++;
        run = i;
    }
    if (i > run) buf_write(b, (String){s.data + run, i - run});
}

// Concatenate two prefix slices into buf (clamped). Returns the joined slice.
static String fmt_pfx(u8 *buf, String a, String b) {
    isize n = 0;
    for (isize i = 0; i < a.len && n < FMT_PFX_MAX; i+= 1) buf[n++] = a.data[i];
    for (isize i = 0; i < b.len && n < FMT_PFX_MAX; i+= 1) buf[n++] = b.data[i];
    return (String){buf, n};
}

// Emit a code span, choosing a backtick fence longer than any internal run and
// padding with a space when the content abuts a backtick (CommonMark). Content
// is the concatenation of the node's chunk children, so the run counter carries
// across a chunk boundary and the first/last byte come from the first and last
// non-empty chunk.
static void fmt_code_span(const MmDoc *doc, Buf *b, isize ni) {
    int maxrun = 0, cur = 0;
    u8 first = 0, last = 0;
    isize total = 0;
    KIDS(doc, ni, k) {
        // A join contributes a real content byte (' ' or '\n') between chunks:
        // it breaks a backtick run and can be the first or last byte overall.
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
            }
            else cur = 0;
        }
        if (s.len) {
            if (!total) first = s.data[0];
            last = s.data[s.len - 1];
            total += s.len;
        }
    }
    int fence = maxrun + 1;
    int pad = total > 0 && (first == '`' || last == '`');
    for (int i = 0; i < fence; i += 1) buf_byte(b, '`');
    if (pad) buf_byte(b, ' ');
    KIDS(doc, ni, k) {
        if (ND(doc, k).level == MM_JOIN_SPACE) buf_byte(b, ' ');
        else if (ND(doc, k).level == MM_JOIN_NL) buf_byte(b, '\n');
        buf_write(b, node_text(doc, k));
    }
    if (pad) buf_byte(b, ' ');
    for (int i = 0; i < fence; i += 1) buf_byte(b, '`');
}

static isize fmt_ordered_period(String s) {
    isize i = 0;
    while (i < s.len && char_is_digit(s.data[i])) i += 1;
    return i > 0 && i + 1 < s.len && s.data[i] == '.' &&
           (s.data[i + 1] == ' ' || s.data[i + 1] == '\t') ? i : -1;
}

static int fmt_needs_block_escape(String s) {
    if (s.len == 0) return 0;
    u8 c = s.data[0];
    if (c == '#') {
        isize i = 0;
        while (i < s.len && s.data[i] == '#') i += 1;
        return i <= 6 && (i == s.len || s.data[i] == ' ' || s.data[i] == '\t');
    }
    if ((c == '+' || c == '-') &&
        (s.len == 1 || s.data[1] == ' ' || s.data[1] == '\t')) return 1;
    if (c == '-') {
        isize marks = 0;
        for (isize i = 0; i < s.len; i += 1) {
            if (s.data[i] == '-') marks += 1;
            else if (s.data[i] != ' ' && s.data[i] != '\t') return 0;
        }
        return marks >= 3;
    }
    return 0; // '*' and '_' are already escaped by md_escape.
}

// line_state: 1 at content start, 2 after an all-digit text node at content
// start (an escaped ordered-list period may be in the next text node), 0 after
// ordinary content.
static void fmt_text_part(Buf *b, String s, int *line_state) {
    if (*line_state == 2) {
        if (s.len > 1 && s.data[0] == '.' && (s.data[1] == ' ' || s.data[1] == '\t'))
            buf_byte(b, '\\');
        md_escape(b, s);
        if (s.len > 0) *line_state = 0;
        return;
    }
    if (*line_state == 1) {
        isize period = fmt_ordered_period(s);
        if (period >= 0) {
            md_escape(b, (String){s.data, period});
            buf_byte(b, '\\');
            md_escape(b, (String){s.data + period, s.len - period});
            *line_state = 0;
            return;
        }
        if (fmt_needs_block_escape(s)) buf_byte(b, '\\');
    }
    md_escape(b, s);
    if (s.len > 0) {
        isize i = 0;
        while (i < s.len && char_is_digit(s.data[i])) i += 1;
        *line_state = (*line_state == 1 && i == s.len) ? 2 : 0;
    }
}

// A soft break in formatted output. line_state goes back to 1 so the new line
// re-escapes a leading '#' or '1.' that would otherwise become a block marker --
// losing that breaks the round trip, not just the layout.
static void fmt_soft_break(Buf *b, String cont, int *line_state) {
    buf_byte(b, '\n');
    buf_write(b, cont);
    *line_state = 1;
}

// Escaped inline text, translating soft-break '\n' into newline + continuation.
static void fmt_text(Buf *b, String s, String cont, int *line_state) {
    isize start = 0;
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] == '\n') {
            String part = {s.data + start, i - start};
            fmt_text_part(b, part, line_state);
            buf_byte(b, '\n');
            buf_write(b, cont);
            *line_state = 1;
            start = i + 1;
        }
    }
    String part = {s.data + start, s.len - start};
    fmt_text_part(b, part, line_state);
}

static void fmt_title(Buf *b, String title) {
    u8 open = '"', close = '"';
    if (str_find_char(title, '"') >= 0) { open = '\''; close = '\''; }
    if (str_find_char(title, '"') >= 0 && str_find_char(title, '\'') >= 0) { open = '('; close = ')'; }
    if (close == ')' && str_find_char(title, ')') >= 0) { b->overflow = 1; return; }
    buf_byte(b, ' '); buf_byte(b, open); buf_write(b, title); buf_byte(b, close);
}

// Raw (unescaped) multi-line content, translating '\n' into newline + cont.
static void fmt_raw_wrapped(Buf *b, String s, String cont) {
    isize start = 0;
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] == '\n') {
            buf_write(b, (String){s.data + start, i - start});
            buf_byte(b, '\n');
            buf_write(b, cont);
            start = i + 1;
        }
    }
    buf_write(b, (String){s.data + start, s.len - start});
}

static void fmt_inline(const MmDoc *doc, isize i, Buf *b, String cont, int *line_start);

static void fmt_inline_children(const MmDoc *doc, isize i, Buf *b, String cont, int *line_start) {
    KIDS(doc, i, j) fmt_inline(doc, j, b, cont, line_start);
}

// A LINK's content children: its link text. `first` is node_link's content_out.
static void fmt_link_inline_children(const MmDoc *doc, isize i, isize first, Buf *b, String cont, int *line_start) {
    KIDS_FROM(doc, i, j, first) fmt_inline(doc, j, b, cont, line_start);
}

// Emit the part of a link/image after the closing ']' for its reference style:
// inline (url + optional title), full ([id]), collapsed ([]), shortcut (nothing).
// MM_REF_AUTOLINK_EMAIL never reaches here: fmt_inline's MM_NODE_LINK case re-emits
// the whole autolink as <email> (and images never carry that style).
static void fmt_link_tail(Buf *b, int style, LinkData ld) {
    switch (style) {
        case MM_REF_FULL:
            buf_byte(b, '[');
            buf_write(b, ld.label);
            buf_byte(b, ']');
            break;
        case MM_REF_COLLAPSED:
            buf_write(b, S("[]"));
            break;
        case MM_REF_SHORTCUT:
            break;
        default: // MM_REF_INLINE
            buf_byte(b, '(');
            buf_write(b, ld.url);
            if (ld.title.data) fmt_title(b, ld.title);
            buf_byte(b, ')');
            break;
    }
}

static void fmt_inline(const MmDoc *doc, isize i, Buf *b, String cont, int *line_start) {
    MmNode nd = ND(doc, i);
    switch (nd.type) {
        case MM_NODE_TEXT:
        case MM_NODE_LITERAL_TEXT:
            // The soft break IS the join: the chunk that follows one carries
            // MM_JOIN_NL, so the continuation indent is written from the tree
            // rather than from a scan for '\n'.
            if (nd.level == MM_JOIN_NL) fmt_soft_break(b, cont, line_start);
            else if (nd.level == MM_JOIN_SPACE) buf_byte(b, ' ');
            fmt_text(b, node_text(doc, i), cont, line_start);
            break;
        case MM_NODE_STRONG: {
            u8 d = nd.level ? (u8)nd.level : '*';
            *line_start = 0;
            buf_byte(b, d);
            buf_byte(b, d);
            fmt_inline_children(doc, i, b, cont, line_start);
            buf_byte(b, d);
            buf_byte(b, d);
            break;
        }
        case MM_NODE_EMPH: {
            u8 d = nd.level ? (u8)nd.level : '*';
            *line_start = 0;
            buf_byte(b, d);
            fmt_inline_children(doc, i, b, cont, line_start);
            buf_byte(b, d);
            break;
        }
        case MM_NODE_CODE_SPAN:
            *line_start = 0;
            fmt_code_span(doc, b, i);
            break;
        case MM_NODE_LINK: {
            isize content = 0;
            LinkData ld = node_link(doc, i, &content);
            // Autolink, either spelling: re-emit the source form <url>. ld.url
            // is the exact input slice between the angle brackets (see
            // angle_node), written raw -- routing it through fmt_text would
            // escape bytes like '_' inside it. Re-parsing yields the identical
            // AST (same MM_REF_AUTOLINK_* level, same url slice), which the
            // "[text](url)" shape would not: that reparses as a plain inline
            // link, losing the spelling the source chose. cmark's own Markdown
            // renderer goes the other way and normalises `[u](u)` *into* `<u>`;
            // this AST is meant to represent its input, so it keeps both.
            if (nd.level == MM_REF_AUTOLINK_EMAIL || nd.level == MM_REF_AUTOLINK_URI) {
                *line_start = 0;
                buf_byte(b, '<');
                buf_write(b, ld.url);
                buf_byte(b, '>');
                break;
            }
            *line_start = 0;
            buf_byte(b, '[');
            fmt_link_inline_children(doc, i, content, b, cont, line_start);
            buf_byte(b, ']');
            fmt_link_tail(b, nd.level, ld);
            break;
        }
        case MM_NODE_IMAGE: {
            isize content = 0;
            LinkData ld = node_link(doc, i, &content);
            *line_start = 0;
            buf_write(b, S("!["));
            // alt: the concatenation of the chunk children (see set_image_alt).
            KIDS_FROM(doc, i, j, content) {
                if (ND(doc, j).level == MM_JOIN_SPACE) buf_byte(b, ' ');
                else if (ND(doc, j).level == MM_JOIN_NL) buf_byte(b, '\n');
                buf_write(b, node_text(doc, j));
            }
            buf_byte(b, ']');
            fmt_link_tail(b, nd.level, ld);
            break;
        }
        case MM_NODE_HARD_BREAK:
            // Hard break: two trailing spaces. The newline after them comes from
            // the following text node, as its MM_JOIN_NL, which lands in the arm
            // above -- so there is nothing to write here.
            buf_write(b, S("  "));
            break;
        case MM_NODE_HTML_INLINE:
        case MM_NODE_HTML_BLOCK:
            *line_start = 0;
            fmt_raw_wrapped(b, node_text(doc, i), cont);
            break;
        case MM_NODE_CUSTOM:
            // Put back the braces the parser consumed, so the span survives the
            // round trip. The content goes out raw: it is a verbatim source
            // slice that re-lexes to this same node -- by construction it holds
            // no '}' and no line seam -- and escaping would alter the bytes the
            // node carries. No cont handling for the same reason: single line.
            *line_start = 0;
            buf_byte(b, '{');
            buf_write(b, node_text(doc, i));
            buf_byte(b, '}');
            break;
        case MM_NODE_SPAN:
        default:
            fmt_inline_children(doc, i, b, cont, line_start);
            break;
    }
}

// Width of the padded marker for an ordered item N (digits of N, '.', then
// spaces to reach column 4 with at least one trailing space).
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

// Stream a run of literal code bytes, prefixing each new line with cont+indent.
// Newlines are buffered in `pending` (returned) so the block-terminating newline
// — the final pending one with no content after it — is naturally dropped, and
// blank lines (consecutive newlines) are preserved as indented blank lines.
static int fmt_code_run(Buf *b, String s, String cont, String indent, int pending) {
    for (isize i = 0; i < s.len; i += 1) {
        u8 ch = s.data[i];
        if (ch == '\n') {
            pending += 1;
            continue;
        }
        while (pending > 0) {
            buf_byte(b, '\n');
            buf_write(b, cont);
            buf_write(b, indent);
            pending -= 1;
        }
        buf_byte(b, ch);
    }
    return pending;
}

static void fmt_block(const MmDoc *doc, isize i, Buf *b, String first, String cont);

// Render the block children of a list item. `mark` prefixes the item's first
// block only (later blocks indent to `cont`). `blank_sep` inserts a blank line
// between blocks (loose item) versus a single newline (tight item — e.g. a
// paragraph immediately followed by a nested sublist). `outer_first` is the
// item's first-line prefix (marker included); `cont` the continuation prefix.
static void fmt_children(
    const MmDoc *doc, isize parent, Buf *b,
    String outer_first, String outer_cont, String cont, String mark, int blank_sep
) {
    u8 fb[FMT_PFX_MAX];
    int i = 0;
    KIDS(doc, parent, c) {
        String base = i == 0 ? outer_first : outer_cont;
        String cfirst = fmt_pfx(fb, base, i == 0 ? mark : S(""));
        if (i > 0) {
            buf_byte(b, '\n');                 // close previous block's last line
            if (blank_sep) buf_byte(b, '\n');  // blank line between loose-item blocks
        }
        fmt_block(doc, c, b, cfirst, cont);
        i += 1;
    }
}

static void fmt_block(const MmDoc *doc, isize i, Buf *b, String first, String cont) {
    MmNode nd = ND(doc, i);
    switch (nd.type) {
        case MM_NODE_PARAGRAPH:
            buf_write(b, first);
            { int line_start = 1; fmt_inline_children(doc, i, b, cont, &line_start); }
            break;
        case MM_NODE_REF_DEFS: {
            // Each definition on its own line: [id]: url "title". Tight group.
            int k = 0;
            KIDS(doc, i, c) {
                if (k > 0) buf_byte(b, '\n');
                buf_write(b, k == 0 ? first : cont);
                LinkData ld = node_refdef(doc, c);
                buf_write(b, S("  ["));
                buf_write(b, ld.label); // id
                buf_write(b, S("]: "));
                buf_write(b, ld.url);
                if (ld.title.data) fmt_title(b, ld.title);
                k += 1;
            }
            break;
        }
        case MM_NODE_HEADING:
            buf_write(b, first);
            for (int k = 0; k < nd.level; k += 1) buf_byte(b, '#');
            buf_byte(b, ' ');
            { int line_start = 0; fmt_inline_children(doc, i, b, cont, &line_start); }
            break;
        case MM_NODE_THEMATIC_BREAK:
            buf_write(b, first);
            buf_write(b, S("- - -"));
            break;
        case MM_NODE_CODE_BLOCK: {
            // Always 4-space indented -- the output is the Markdown dialect,
            // which has no fenced code, so a CommonMark source's fence and its
            // info string are dropped here. That is the documented lossy
            // direction; see mm_render_fmt. The info string is a leading
            // MM_NODE_LABEL child, so content starts at node_link's content_out.
            String indent = S("    ");
            isize content = i + 1;
            node_link(doc, i, &content);
            buf_write(b, first);
            buf_write(b, indent);
            int pending = 0;
            if (nd.skip > content) {
                KIDS_FROM(doc, i, c, content) {
                    // A MM_JOIN_NL chunk is the newline (blank interior line, or a
                    // missing final one): it has no bytes of its own, so feed
                    // the join straight into the pending-newline counter that
                    // fmt_code_run would otherwise get from a '\n' in the slice.
                    if (ND(doc, c).level == MM_JOIN_NL) pending += 1;
                    pending = fmt_code_run(b, node_text(doc, c), cont, indent, pending);
                }
            } else {
                pending = fmt_code_run(b, node_text(doc, i), cont, indent, pending);
            }
            break;
        }
        case MM_NODE_HTML_INLINE:
        case MM_NODE_HTML_BLOCK: {
            buf_write(b, first);
            if (nd.skip > i + 1) {
                KIDS(doc, i, c) {
                    String s = node_text(doc, c);
                    // Last child: its skip closes the parent's subtree too.
                    int last = ND(doc, c).skip == nd.skip;
                    if (last && s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
                    fmt_raw_wrapped(b, s, cont);
                }
            } else {
                String s = node_text(doc, i);
                if (s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
                fmt_raw_wrapped(b, s, cont);
            }
            break;
        }
        case MM_NODE_CUSTOM: {
            // Block form: the delimiter lines back, content raw between them.
            // Each content chunk carries its own source '\n', which
            // fmt_raw_wrapped turns into newline + cont -- so the last one
            // leaves the cursor at a line start and '}' lands on its own line.
            // A MM_JOIN_NL chunk is a blank interior line: the join IS the newline.
            buf_write(b, first);
            buf_write(b, S("{\n"));
            buf_write(b, cont);
            KIDS(doc, i, c) {
                if (ND(doc, c).level == MM_JOIN_NL) { buf_byte(b, '\n'); buf_write(b, cont); }
                fmt_raw_wrapped(b, node_text(doc, c), cont);
            }
            buf_byte(b, '}');
            break;
        }
        case MM_NODE_BLOCKQUOTE: {
            u8 fb[FMT_PFX_MAX], cb[FMT_PFX_MAX];
            int k = 0;
            KIDS(doc, i, c) {
                String base = k == 0 ? first : cont;
                String cfirst = fmt_pfx(fb, base, S("> "));
                // A wrapped paragraph uses bare 2-space lazy continuation; any
                // other block keeps the quote marker on every line so it stays
                // inside the quote on re-parse (lazy continuation is paragraph-only).
                String ccont = ND(doc, c).type == MM_NODE_PARAGRAPH
                    ? fmt_pfx(cb, cont, S("  "))
                    : fmt_pfx(cb, cont, S("> "));
                if (k > 0) {
                    buf_byte(b, '\n');
                    buf_write(b, cont); buf_byte(b, '>'); buf_byte(b, '\n');
                }
                fmt_block(doc, c, b, cfirst, ccont);
                k += 1;
            }
            break;
        }
        case MM_NODE_LIST: {
            // MmDoc packs list flags bit0=ordered, bit1=loose (parser.h).
            u8 cc[FMT_PFX_MAX];
            u8 mb[16];
            String ccont = fmt_pfx(cc, cont, S("    "));
            int loose = (nd.aux & MM_AUX_LOOSE) != 0;
            int ordered = (nd.aux & MM_AUX_ORDERED) != 0;
            int num = 1;
            int k = 0;
            KIDS(doc, i, it) {
                // Build this item's marker, padded so content starts at column 4
                // with at least one trailing space.
                Buf mk = buf_make(mb, sizeof(mb));
                if (ordered) {
                    fmt_uint(&mk, num++);
                    buf_byte(&mk, '.');
                } else {
                    buf_byte(&mk, nd.level ? (u8)nd.level : '-');
                }
                while (mk.len < 4) buf_byte(&mk, ' ');
                if (mk.len > 0 && mb[mk.len - 1] != ' ') buf_byte(&mk, ' ');
                String marker = {mb, mk.len};
                u8 fb[FMT_PFX_MAX];
                String base = k == 0 ? first : cont;
                String cfirst = fmt_pfx(fb, base, marker);
                if (k > 0) {
                    buf_byte(b, '\n');
                    if (loose) { buf_write(b, cont); buf_byte(b, '\n'); }
                }
                // Render the item's block children: marker on the item's first
                // line only, later blocks indent to ccont. Tight items keep their
                // blocks adjacent; loose items separate them with a blank line.
                fmt_children(doc, it, b, cfirst, ccont, ccont, S(""), loose);
                k += 1;
            }
            break;
        }
        case MM_NODE_LIST_ITEM:
            // Items are driven by MM_NODE_LIST; if reached directly, treat plainly.
            fmt_children(doc, i, b, first, cont, cont, S(""), (nd.aux & MM_AUX_LOOSE) != 0);
            break;
        default:
            buf_write(b, first);
            { int line_start = 0; fmt_inline(doc, i, b, cont, &line_start); }
            break;
    }
}

isize mm_render_fmt(MmDoc *doc, char *output, isize output_len) {
    Buf b = buf_make(output, output_len);
    if (!doc || doc->node_count == 0) return b.overflow ? -1 : b.len;
    if (doc->arena && doc->arena->oom) return -1;

    u8 *scratch_mark = doc->arena ? doc->arena->end : NULL;

    int i = 0;
    KIDS(doc, 0, c) {
        if (i > 0) buf_write(&b, S("\n\n"));
        fmt_block(doc, c, &b, S(""), S(""));
        i += 1;
    }
    buf_byte(&b, '\n'); // final newline
    int oom = doc->arena && doc->arena->oom;
    if (doc->arena) {
        doc->arena->end = scratch_mark;
        doc->arena->oom = 0;
    }
    return b.overflow || oom ? -1 : b.len;
}

#endif // MM_FORMAT_C

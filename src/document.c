// Shared flat-document operations. Included by each unity-build root after
// base.h and parser.h, before the parser and renderers.
#ifndef MM_DOCUMENT_C
#define MM_DOCUMENT_C

// Parser and formatter must agree on which trimmed lines can divide a table.
#if defined(__wasm__) && defined(MAUSMARK_AST_ONLY)
__attribute__((noinline))
#endif
static isize mm_pipe_columns(String rule) {
    if (!rule.len) return 0;
    u8 last = rule.data[rule.len - 1];
    if (last != '|' && last != '-' && last != ':') return 0;
    isize i = rule.data[0] == '|', columns = 0;
    while (i < rule.len) {
        while (i < rule.len && (rule.data[i] == ' ' || rule.data[i] == '\t')) i++;
        if (i < rule.len && rule.data[i] == ':') i++;
        if (i == rule.len || rule.data[i] != '-') return 0;
        do { i++; } while (i < rule.len && rule.data[i] == '-');
        if (i < rule.len && rule.data[i] == ':') i++;
        while (i < rule.len && (rule.data[i] == ' ' || rule.data[i] == '\t')) i++;
        columns++;
        if (i == rule.len) break;
        if (rule.data[i++] != '|') return 0;
    }
    return columns;
}

// -----------------------------------------------------------------------------
// Strict structural equality, spelling included. `format` output is canonical,
// so its check is the semantic dump below, not this.
//
// MmNode boundaries inside a run of consecutive same-type chunks are NOT
// significant: the parser splits a run at a soft-wrap seam, and re-parsing the formatter's output may split it differently. So
// runs of TEXT compare as concatenated *logical* bytes, where a chunk's logical
// bytes are its join byte (JOIN_*) followed by its slice -- "code" plus a
// MM_JOIN_NL chunk must equal a single "code\n".
// -----------------------------------------------------------------------------
static inline isize mm_join_len(const MmNode *n) { return n->level == MM_JOIN_NONE ? 0 : 1; }

static inline u8 mm_byte_at(const MmDoc *d, const MmNode *n, isize i) {
    isize j = mm_join_len(n);
    if (i < j) return n->level == MM_JOIN_SPACE ? (u8)' ' : (u8)'\n';
    return d->base[n->text_off + (i - j)];
}

static inline isize mm_logical_len(const MmNode *n) { return mm_join_len(n) + n->text_len; }

// Compare the maximal TEXT runs starting at *ia / *ib within their parents,
// advancing each past its run. Returns 0 on mismatch.
static int mm_text_run_eq(MmDoc *da, isize *ia, isize ea, MmDoc *db, isize *ib, isize eb) {
    isize a = *ia, b = *ib, oa = 0, ob = 0;
    for (;;) {
        while (a < ea && da->nodes[a].type == MM_NODE_TEXT && oa >= mm_logical_len(&da->nodes[a])) { a += 1; oa = 0; }
        while (b < eb && db->nodes[b].type == MM_NODE_TEXT && ob >= mm_logical_len(&db->nodes[b])) { b += 1; ob = 0; }
        int ina = a < ea && da->nodes[a].type == MM_NODE_TEXT;
        int inb = b < eb && db->nodes[b].type == MM_NODE_TEXT;
        if (!ina && !inb) break;
        if (!ina || !inb) { *ia = a; *ib = b; return 0; }
        if (mm_byte_at(da, &da->nodes[a], oa) != mm_byte_at(db, &db->nodes[b], ob)) {
            *ia = a; *ib = b; return 0;
        }
        oa += 1; ob += 1;
    }
    *ia = a; *ib = b;
    return 1;
}

static int mm_node_eq(MmDoc *da, isize ia, MmDoc *db, isize ib);

static int mm_children_eq(MmDoc *da, isize pa, MmDoc *db, isize pb) {
    isize ea = da->nodes[pa].skip, eb = db->nodes[pb].skip;
    isize a = pa + 1, b = pb + 1;
    for (;;) {
        int ha = a < ea, hb = b < eb;
        if (!ha && !hb) return 1;
        if (!ha || !hb) return 0;
        if (da->nodes[a].type == MM_NODE_TEXT && db->nodes[b].type == MM_NODE_TEXT) {
            if (!mm_text_run_eq(da, &a, ea, db, &b, eb)) return 0;
            continue;
        }
        if (!mm_node_eq(da, a, db, b)) return 0;
        a = da->nodes[a].skip;
        b = db->nodes[b].skip;
    }
}

static int mm_node_eq(MmDoc *da, isize ia, MmDoc *db, isize ib) {
    MmNode *a = &da->nodes[ia], *b = &db->nodes[ib];
    if (a->type != b->type || a->level != b->level) return 0;
    if (!str_eq(mm_slice_text(da->base, da->len, mm_node_payload(a)),
                mm_slice_text(db->base, db->len, mm_node_payload(b)))) return 0;
    if (a->type == MM_NODE_LIST || a->type == MM_NODE_LIST_ITEM) {
        if ((a->aux & (MM_AUX_ORDERED | MM_AUX_LOOSE)) !=
            (b->aux & (MM_AUX_ORDERED | MM_AUX_LOOSE))) return 0;
    }
    // A link's url/title/label need no case of their own: they are children now,
    // so mm_children_eq compares them structurally like anything else.
    return mm_children_eq(da, ia, db, ib);
}

int mm_ast_equal(MmDoc *a, MmDoc *b) {
    if (a == b) return 1;
    if (!a || !b || a->node_count == 0 || b->node_count == 0) return 0;
    return mm_node_eq(a, 0, b, 0);
}

#ifndef MAUSMARK_AST_ONLY
typedef struct {
    String url, title, label;
} LinkData;

// -----------------------------------------------------------------------------
// Flat-AST accessors, shared by both renderers. `i` is a preorder index: a
// node's first child is i + 1 when skip[i] > i + 1, and the next sibling is at
// skip[j]. Text is a document offset resolved through mm_slice_text, so a slice
// costs no dereference and lands already in the coordinates the escape bitmap is
// indexed by.
// -----------------------------------------------------------------------------

#define ND(da, i) ((da)->nodes[i])

// A node's children. The bound is hoisted into a local: skip[i] is fixed for the
// whole render, but `da->nodes` points to mutable MmNode and the compiler cannot
// prove a buf_write into the output does not alias it, so leaving it in the
// condition costs a reload of the parent's skip on every sibling step.
#define KIDS_FROM(da, i, j, first) \
    for (isize j = (first), j##_end = ND(da, i).skip; j < j##_end; j = ND(da, j).skip)
#define KIDS(da, i, j)  KIDS_FROM(da, i, j, (i) + 1)

// Both renderers resolve text and link fields the same way, against the document
// bytes the offsets were carved from.
static inline String node_text(const MmDoc *doc, isize index) {
    return mm_slice_text(doc->base, doc->len, mm_node_payload(&ND(doc, index)));
}

// A link's url/title/label, read off its leading children. A part the source did
// not have has no child, and comes back as the empty String the renderers
// already test for. Discontinuous fields are reconstructed in the consumer's
// arena scope: persistent for a cached reference table, temporary otherwise.
//
// `content_out` (may be NULL) receives where the field run ended, so a caller
// that goes on to render the link's text does not walk those children twice.
// That is why skipping the field run does NOT live in KIDS: teaching the generic
// child walk to skip them cost 5-11% of render, because it lands a type load on
// every parent in the document to serve the few links. Every renderer path that
// needs the boundary is already reading the url here and gets it for free.
static String node_field_chunks(const MmDoc *da, isize field);

static LinkData node_link(const MmDoc *da, isize i, isize *content_out) {
    LinkData ld = {0};
    isize end = ND(da, i).skip, j = i + 1;
    for (; j < end; j = ND(da, j).skip) {
        MmNode nd = ND(da, j);
        if (nd.type != MM_NODE_URL && nd.type != MM_NODE_TITLE && nd.type != MM_NODE_LABEL) break;
        String s = mm_slice_text(da->base, da->len, (MmSlice){nd.text_off, nd.text_len});
        if (nd.skip > j + 1) s = node_field_chunks(da, j);
        if (nd.type == MM_NODE_URL)        ld.url = s;
        else if (nd.type == MM_NODE_TITLE) ld.title = s;
        else ld.label = s;
    }
    if (content_out) *content_out = j;
    return ld;
}

// Materialize fields with joins or gaps in the source.
static __attribute__((noinline, cold)) String node_field_chunks(
        const MmDoc *da, isize field) {
    isize size = 0;
    KIDS(da, field, c) size += ND(da, c).text_len + (ND(da, c).level == MM_JOIN_NONE ? 0 : 1);
    if (!da->arena) return (String){0};
    u8 *dst = arena_alloc_tail_nozero(da->arena, size);
    if (!dst) return (String){0};
    isize at = 0;
    KIDS(da, field, c) {
        u8 join = ND(da, c).level;
        if (join != MM_JOIN_NONE) dst[at++] = join == MM_JOIN_NL ? '\n' : ' ';
        String part = node_text(da, c);
        mem_copy(dst + at, part.data, part.len);
        at += part.len;
    }
    return (String){dst, at};
}

// Reference definitions share the link-field reader; the caller determines
// whether reconstructed bytes belong to persistent cache or temporary scratch.
static __attribute__((noinline, cold)) LinkData node_refdef(const MmDoc *da, isize i) {
    return node_link(da, i, NULL);
}

// -----------------------------------------------------------------------------
// Reference-label order, shared by the semantic dump and the formatter's
// definition placement. ASCII case-insensitive, the Markdown dialect's matching
// rule (render.c lookup_ref), so equal labels sort together and the first of a
// run in document order is the definition that wins.
// -----------------------------------------------------------------------------
static int mm_label_cmp(String a, String b) {
    isize n = a.len < b.len ? a.len : b.len;
    for (isize i = 0; i < n; i += 1) {
        u8 x = ascii_lower(a.data[i]), y = ascii_lower(b.data[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a.len < b.len ? -1 : a.len > b.len;
}

// Stable bottom-up merge sort of an index array; `cmp(ctx, a, b)` orders two
// items. Stability is the point: ties keep document order.
static void mm_sort_idx(isize *v, isize *tmp, isize n, int (*cmp)(const void *, isize, isize), const void *ctx) {
    for (isize w = 1; w < n; w *= 2) {
        for (isize lo = 0; lo < n; lo += 2 * w) {
            isize mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            isize i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = cmp(ctx, v[j], v[i]) < 0 ? v[j++] : v[i++];
            while (i < mid) tmp[k++] = v[i++];
            while (j < hi) tmp[k++] = v[j++];
        }
        mem_copy(v, tmp, n * (isize)sizeof(isize));
    }
}

// -----------------------------------------------------------------------------
// Semantic dump: the correctness check for canonical `format` output.
//
// Canonical output changes spelling -- delimiter and bullet characters, escapes,
// line breaks, heading style, where definitions sit -- so node-for-node equality
// (mm_ast_equal) cannot hold. Both documents are instead written as what they
// mean, and the two dumps must be byte-equal:
//   - one line per block, indented by depth; a paragraph's or heading's inline
//     content flattened onto its line;
//   - text as decoded (escape backslashes already sit outside the slices), each
//     whitespace run -- soft breaks included -- one space, dropped at both ends
//     and moved outside emphasis and link boundaries, so where the parser hangs
//     a soft break does not matter;
//   - emphasis without its delimiter; links by style, collapsed == shortcut;
//     fields and verbatim content (code, HTML, custom, alt) byte for byte;
//   - reference definitions taken out of the tree and listed at the end sorted
//     by label, stably, so position is ignored but the winner of a duplicate
//     stays first.
// Text is written raw except '\': markers are '\' plus a letter, so they cannot
// be confused with content.
// -----------------------------------------------------------------------------
typedef struct {
    Buf *b;
    int pending;   // a whitespace run waits to be written as one space
    int started;   // the line has content, so a whitespace run is not leading
    isize open_at; // start of the run of open markers just written, or -1
    int open_ctx;  // content preceded that run
} DumpInl;

static void di_flush(DumpInl *d) {
    if (d->pending) buf_byte(d->b, ' ');
    d->pending = 0;
}

static void di_ws(DumpInl *d) {
    if (d->open_at >= 0) {
        // Whitespace just inside an opener belongs before it.
        // After an overflow the buffer stopped growing, so open_at may be 0
        // even with content before it.
        Buf *b = d->b;
        if (b->overflow || !d->open_ctx || b->data[d->open_at - 1] == ' ') return;
        if (b->len + 1 > b->cap) { b->overflow = 1; return; }
        for (isize k = b->len; k > d->open_at; k -= 1) b->data[k] = b->data[k - 1];
        b->data[d->open_at] = ' ';
        b->len += 1;
        d->open_at += 1;
        return;
    }
    if (d->started) d->pending = 1;
}

static void di_content(DumpInl *d) {
    di_flush(d);
    d->started = 1;
    d->open_at = -1;
}

static void di_open(DumpInl *d, String marker) {
    di_flush(d);
    if (d->open_at < 0) {
        d->open_at = d->b->len;
        d->open_ctx = d->started;
    }
    buf_write(d->b, marker);
    d->started = 1;
}

static void di_close(DumpInl *d, String marker) {
    buf_write(d->b, marker); // a pending space moves after the closer
    d->open_at = -1;
}

static void dump_quoted_byte(Buf *b, u8 c) {
    if (c == '\\' || c == '"') { buf_byte(b, '\\'); buf_byte(b, c); }
    else if (c == '\n') buf_write(b, S("\\n"));
    else if (c == '\t') buf_write(b, S("\\t"));
    else buf_byte(b, c);
}

static void dump_quoted(Buf *b, String s) {
    for (isize i = 0; i < s.len; i += 1) dump_quoted_byte(b, s.data[i]);
}

// Chunk children [first, end) as one logical run: each chunk's join byte, then
// its slice. Every leaf below counts, so a wrapper cannot hide content.
static void dump_chunks(const MmDoc *doc, isize first, isize end, Buf *b) {
    for (isize j = first; j < end; j += 1) {
        MmNode nd = ND(doc, j);
        if (nd.type != MM_NODE_TEXT && nd.type != MM_NODE_LITERAL_TEXT) continue;
        if (nd.level == MM_JOIN_SPACE) buf_byte(b, ' ');
        else if (nd.level == MM_JOIN_NL) dump_quoted_byte(b, '\n');
        dump_quoted(b, node_text(doc, j));
    }
}

// The display formula that is all of block `i`, as its lines [*first, *end) without
// blank ones at either end. Markdown cannot tell a math block from a paragraph
// holding one formula (possible with lazy continuation lines), so neither does this.
static int math_lines(const MmDoc *doc, isize i, isize *first, isize *end) {
    MmNode nd = ND(doc, i);
    if (nd.type == MM_NODE_PARAGRAPH && nd.skip > i + 1) {
        i += 1;
        if (ND(doc, i).type != MM_NODE_MATH || !ND(doc, i).level || ND(doc, i).skip != nd.skip) return 0;
    } else if (nd.type != MM_NODE_MATH_BLOCK) return 0;
    *first = i + 1;
    *end = nd.skip;
    while (*first < *end && !str_trim(node_text(doc, *first)).len) *first += 1;
    while (*first < *end && !str_trim(node_text(doc, *end - 1)).len) *end -= 1;
    // A partially consumed tab emits spaces before the first nonblank slice.
    if (*first < *end && ND(doc, *first).level == MM_JOIN_NONE)
        while (*first > i + 1 && ND(doc, *first - 1).level == MM_JOIN_SPACE) *first -= 1;
    return 1;
}

static void dump_field(Buf *b, String name, String v) {
    if (!v.data) return;
    buf_byte(b, ' ');
    buf_write(b, name);
    buf_write(b, S("=\""));
    dump_quoted(b, v);
    buf_byte(b, '"');
}

static void dump_inline_text(String s, DumpInl *d) {
    for (isize k = 0; k < s.len; k += 1) {
        u8 c = s.data[k];
        if (char_is_space(c)) { di_ws(d); continue; }
        di_content(d);
        if (c == '\\') buf_byte(d->b, '\\');
        buf_byte(d->b, c);
    }
}

static void dump_inlines(const MmDoc *doc, isize first, isize end, DumpInl *d) {
    Buf *b = d->b;
    for (isize j = first; j < end;) {
        MmNode nd = ND(doc, j);
        switch (nd.type) {
            case MM_NODE_TEXT:
            case MM_NODE_LITERAL_TEXT: {
                if (nd.level != MM_JOIN_NONE) di_ws(d);
                dump_inline_text(node_text(doc, j), d);
                break;
            }
            case MM_NODE_EMPH:
            case MM_NODE_STRONG:
                di_open(d, nd.type == MM_NODE_EMPH ? S("\\E(") : S("\\S("));
                dump_inlines(doc, j + 1, nd.skip, d);
                di_close(d, S("\\)"));
                break;
            case MM_NODE_MATH:
            case MM_NODE_CODE_SPAN:
                di_content(d);
                buf_write(b, nd.type == MM_NODE_CODE_SPAN ? S("\\C\"") : nd.level ? S("\\Y\"") : S("\\X\""));
                dump_chunks(doc, j + 1, nd.skip, b);
                buf_byte(b, '"');
                break;
            case MM_NODE_LINK:
            case MM_NODE_IMAGE: {
                isize content = j + 1;
                LinkData ld = node_link(doc, j, &content);
                if (nd.level == MM_REF_AUTOLINK_URI || nd.level == MM_REF_AUTOLINK_EMAIL) {
                    di_content(d);
                    buf_write(b, nd.level == MM_REF_AUTOLINK_URI ? S("\\A") : S("\\M"));
                    dump_field(b, S("url"), ld.url);
                    break;
                }
                String style = nd.level == MM_REF_INLINE ? S("I")
                             : nd.level == MM_REF_FULL   ? S("F") : S("R");
                if (nd.type == MM_NODE_IMAGE) {
                    di_content(d);
                    buf_write(b, S("\\I"));
                    buf_write(b, style);
                    dump_field(b, S("url"), ld.url);
                    dump_field(b, S("title"), ld.title);
                    dump_field(b, S("label"), ld.label);
                    buf_write(b, S(" alt=\""));
                    dump_chunks(doc, content, nd.skip, b);
                    buf_byte(b, '"');
                    break;
                }
                di_open(d, S("\\L"));
                buf_write(b, style);
                dump_field(b, S("url"), ld.url);
                dump_field(b, S("title"), ld.title);
                dump_field(b, S("label"), ld.label);
                buf_byte(b, '(');
                dump_inlines(doc, content, nd.skip, d);
                di_close(d, S("\\)"));
                break;
            }
            case MM_NODE_HTML_INLINE: {
                // A tag spanning a container seam is one piece per line.
                di_content(d);
                buf_write(b, S("\\H\""));
                while (j < end && ND(doc, j).type == MM_NODE_HTML_INLINE) {
                    MmNode raw = ND(doc, j);
                    if (raw.level == MM_JOIN_NL) dump_quoted(b, S("\n"));
                    if (raw.skip == j + 1) dump_quoted(b, node_text(doc, j));
                    else {
                        for (isize c = j + 1; c < raw.skip; c = ND(doc, c).skip)
                            dump_quoted(b, node_text(doc, c));
                    }
                    j = ND(doc, j).skip;
                }
                buf_byte(b, '"');
                continue;
            }
            case MM_NODE_WIKILINK:
            case MM_NODE_BRACE_SPAN:
                di_open(d, nd.type == MM_NODE_BRACE_SPAN ? S("\\U\"") : nd.level ? S("\\V\"") : S("\\W\""));
                dump_quoted(b, node_text(doc, j));
                buf_write(b, S("\"("));
                dump_inlines(doc, j + 1, nd.skip, d);
                di_close(d, S("\\)"));
                break;
            case MM_NODE_HARD_BREAK:
                d->pending = 0;
                buf_write(b, S("\\B"));
                d->started = 0;
                d->open_at = -1;
                break;
            case MM_NODE_URL:
            case MM_NODE_TITLE:
            case MM_NODE_LABEL:
                break;
            default:
                dump_inlines(doc, j + 1, nd.skip, d);
                break;
        }
        j = nd.skip;
    }
}

static void dump_line_inlines(const MmDoc *doc, isize i, Buf *b) {
    DumpInl d = {b, 0, 0, -1, 0};
    buf_byte(b, ' ');
    dump_inlines(doc, i + 1, ND(doc, i).skip, &d);
}

static void dump_table(const MmDoc *doc, isize i, Buf *b, int depth) {
    isize header = i + 1, end = ND(doc, i).skip;
    buf_write(b, S("TABLE\n"));
    if (header >= end) return;
    isize header_end = ND(doc, header).skip;
    for (isize row = header; row < end; row = ND(doc, row).skip) {
        for (int k = 0; k < depth + 1; k += 1) buf_write(b, S("  "));
        buf_write(b, row == header ? S("HEADER\n") : S("ROW\n"));
        isize cell = row + 1, cell_end = ND(doc, row).skip;
        isize column = header + 1;
        while (cell < cell_end || column < header_end) {
            if (b->overflow) return;
            for (int k = 0; k < depth + 2; k += 1) buf_write(b, S("  "));
            buf_write(b, S("CELL"));
            if (row == header) {
                buf_byte(b, ' ');
                buf_byte(b, (u8)('0' + ND(doc, cell).level));
            }
            if (cell < cell_end) {
                dump_line_inlines(doc, cell, b);
                cell = ND(doc, cell).skip;
            } else {
                buf_byte(b, ' ');
            }
            buf_byte(b, '\n');
            if (column < header_end) column = ND(doc, column).skip;
        }
    }
}

static void dump_block(const MmDoc *doc, isize i, Buf *b, int depth) {
    MmNode nd = ND(doc, i);
    if (nd.type == MM_NODE_REF_DEFS) return;
    for (int k = 0; k < depth; k += 1) buf_write(b, S("  "));
    isize first, end;
    if (math_lines(doc, i, &first, &end)) {
        buf_write(b, S("MATH \""));
        if (first < end && ND(doc, first).level == MM_JOIN_NL) {
            dump_quoted(b, node_text(doc, first));
            first += 1;
        }
        dump_chunks(doc, first, end, b);
        buf_write(b, S("\"\n"));
        return;
    }
    switch (nd.type) {
        case MM_NODE_TABLE:
            dump_table(doc, i, b, depth);
            return;
        case MM_NODE_PARAGRAPH:
            buf_byte(b, 'P');
            dump_line_inlines(doc, i, b);
            break;
        case MM_NODE_HEADING:
            buf_byte(b, 'H');
            buf_byte(b, (u8)('0' + nd.level));
            dump_line_inlines(doc, i, b);
            break;
        case MM_NODE_THEMATIC_BREAK:
            buf_write(b, S("HR"));
            break;
        case MM_NODE_CODE_BLOCK: {
            isize content = i + 1;
            node_link(doc, i, &content);
            buf_write(b, S("CODE \""));
            if (nd.skip > i + 1) dump_chunks(doc, content, nd.skip, b);
            else dump_quoted(b, node_text(doc, i));
            buf_byte(b, '"');
            break;
        }
        case MM_NODE_HTML_BLOCK:
        case MM_NODE_CUSTOM:
            buf_write(b, nd.type == MM_NODE_HTML_BLOCK ? S("HTML \"") : S("CUSTOM \""));
            if (nd.skip > i + 1) dump_chunks(doc, i + 1, nd.skip, b);
            else dump_quoted(b, node_text(doc, i));
            buf_byte(b, '"');
            break;
        case MM_NODE_BLOCKQUOTE:
        case MM_NODE_LIST:
        case MM_NODE_LIST_ITEM:
        case MM_NODE_DOC:
            if (nd.type == MM_NODE_BLOCKQUOTE) buf_write(b, S("QUOTE"));
            else if (nd.type == MM_NODE_DOC) buf_write(b, S("DOC"));
            else {
                buf_write(b, nd.type == MM_NODE_LIST ? S("LIST") : S("ITEM"));
                if (nd.type == MM_NODE_LIST && (nd.aux & MM_AUX_ORDERED)) buf_write(b, S(" ordered"));
                if (nd.aux & MM_AUX_LOOSE) buf_write(b, S(" loose"));
            }
            buf_byte(b, '\n');
            KIDS(doc, i, c) dump_block(doc, c, b, depth + 1);
            return;
        default: {
            u8 t[24];
            buf_write(b, S("KIND "));
            buf_write(b, str_from_i64(t, nd.type));
            break;
        }
    }
    buf_byte(b, '\n');
}

static int dump_def_cmp(const void *ctx, isize a, isize b) {
    const LinkData *defs = ctx;
    return mm_label_cmp(defs[a].label, defs[b].label);
}

// Returns the dump length, or -1 if it did not fit or scratch ran out. Scratch
// comes off the document arena's tail and is given back.
isize mm_ast_dump(MmDoc *doc, char *out, isize cap) {
    Buf b = buf_make(out, cap);
    if (!doc || doc->node_count == 0 || !doc->arena) return -1;
    Arena *a = doc->arena;
    if (a->oom) return -1; // an error predating this scope belongs to the caller
    u8 *mark = a->end;
    dump_block(doc, 0, &b, 0);
    if (a->oom || b.overflow) goto dump_done;

    isize n = doc->ref_def_count;
    if (!n) goto dump_done; // no definitions need sorting or reconstruction
    isize *v = arena_alloc_tail_array_nozero(a, n, sizeof(isize));
    isize *tmp = arena_alloc_tail_array_nozero(a, n, sizeof(isize));
    LinkData *lds = arena_alloc_tail_array_nozero(a, n, sizeof(LinkData));
    if (!v || !tmp || !lds) goto dump_done;
    isize k = 0;
    for (isize i = 0; i < doc->node_count; i += 1) {
        if (doc->nodes[i].type != MM_NODE_REF_DEF) continue;
        lds[k] = node_refdef(doc, i);
        if (a->oom) goto dump_done;
        v[k] = k;
        k += 1;
    }
    mm_sort_idx(v, tmp, n, dump_def_cmp, lds);
    for (isize j = 0; j < n; j += 1) {
        LinkData ld = lds[v[j]];
        buf_write(&b, S("DEF"));
        dump_field(&b, S("label"), ld.label);
        dump_field(&b, S("url"), ld.url);
        dump_field(&b, S("title"), ld.title);
        buf_byte(&b, '\n');
    }
dump_done: {
        int oom = a->oom;
        a->end = mark;
        a->oom = 0;
        return b.overflow || oom ? -1 : b.len;
    }
}

#endif // !MAUSMARK_AST_ONLY

#endif // MM_DOCUMENT_C

// Shared flat-document operations. Included by each unity-build root after
// base.h and parser.h, before the parser and renderers.
#ifndef MM_DOCUMENT_C
#define MM_DOCUMENT_C

// -----------------------------------------------------------------------------
// Structural equality (round-trip verification for the `format` renderer).
//
// MmNode boundaries inside a run of consecutive same-type chunks are NOT
// significant: the parser splits a run at a soft-wrap seam or a 65535-byte
// boundary, and re-parsing the formatter's output may split it differently. So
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
    if (!str_eq(mm_slice_text(da->base, da->len, (MmSlice){a->text_off, a->text_len}),
                mm_slice_text(db->base, db->len, (MmSlice){b->text_off, b->text_len}))) return 0;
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
    return mm_slice_text(doc->base, doc->len,
                         (MmSlice){ND(doc, index).text_off, ND(doc, index).text_len});
}

// A link's url/title/label, read off its leading children. A part the source did
// not have has no child, and comes back as the empty String the renderers
// already test for. Reference-definition fields that span source lines are
// assembled separately, off this ordinary LINK / IMAGE path.
//
// `content_out` (may be NULL) receives where the field run ended, so a caller
// that goes on to render the link's text does not walk those children twice.
// That is why skipping the field run does NOT live in KIDS: teaching the generic
// child walk to skip them cost 5-11% of render, because it lands a type load on
// every parent in the document to serve the few links. Every renderer path that
// needs the boundary is already reading the url here and gets it for free.
static LinkData node_link(const MmDoc *da, isize i, isize *content_out) {
    LinkData ld = {0};
    isize end = ND(da, i).skip, j = i + 1;
    for (; j < end; j = ND(da, j).skip) {
        MmNode nd = ND(da, j);
        String s = mm_slice_text(da->base, da->len, (MmSlice){nd.text_off, nd.text_len});
        if (nd.type == MM_NODE_URL)        ld.url = s;
        else if (nd.type == MM_NODE_TITLE) ld.title = s;
        else if (nd.type == MM_NODE_LABEL) ld.label = s;
        else break; // past the leading field run
    }
    if (content_out) *content_out = j;
    return ld;
}

// Only a multi-line definition field reaches this slow path; ordinary link
// fields stay on the single-slice path in node_link.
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

// Only reference definitions can have multi-line fields. Keep node_link's
// ordinary LINK/IMAGE path unchanged and materialize exceptional fields while
// building the render-side definition table or writing the formatter output.
static __attribute__((noinline, cold)) LinkData node_refdef(const MmDoc *da, isize i) {
    LinkData ld = node_link(da, i, NULL);
    for (isize j = i + 1, end = ND(da, i).skip; j < end; j = ND(da, j).skip) {
        u8 type = ND(da, j).type;
        if (type != MM_NODE_URL && type != MM_NODE_TITLE && type != MM_NODE_LABEL) break;
        if (ND(da, j).skip == j + 1) continue;
        String s = node_field_chunks(da, j);
        if (type == MM_NODE_URL) ld.url = s;
        else if (type == MM_NODE_TITLE) ld.title = s;
        else ld.label = s;
    }
    return ld;
}


#endif // !MAUSMARK_AST_ONLY

#endif // MM_DOCUMENT_C

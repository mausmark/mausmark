// =============================================================================
// Renderers — output layer over the parser AST.
//
// Amalgamation unit: #included into the platform root after parser.c (one TU
// per binary), so it sees the parser's internal types (Node, NodeType, LinkData,
// DocSrc) and the base-layer helpers (Buf, String, arena_*, bits_next, the
// SWAR/NEON scanners).
// No parsing, no platform decisions: every entry point takes a parsed AST and
// writes to a caller buffer. Not side-effect free, though — md_render_html
// allocates HTML-only scratch (the escape bitmap, the reference-def list) into
// the doc's parse arena (DocSrc.arena) and caches the bitmap on the doc, so a
// render can trip that arena's sticky oom and mutates cached state on the tree.
// TODO: review overall memory usage / arena ownership across parse+render.
//
// Targets:
//   - md_render_html  : AST -> HTML string
//   - md_render_fmt   : AST -> canonical Markdown
// =============================================================================
#ifndef RENDER_C
#define RENDER_C

// =============================================================================
// HTML Renderer
// =============================================================================

// Render fast-path context: when a String is a slice of the parsed input, the
// pre-pass escape bitmap finds the next escape candidate without rescanning.
typedef struct {
    const u8 *base;
    isize len;
    const u64 *esc; // NULL disables the bitmap path
    LinkRef *refs;  // link reference definitions, for resolving reference links
} RenderSrc;

// Generated lookup data from CommonMark 0.31.2. These are renderer data: the
// AST keeps entity spellings and reference labels as source slices, and the
// selected output convention decides how to process them.
#include "commonmark_entities.inc"
#include "commonmark_case_fold.inc"

// -----------------------------------------------------------------------------
// Flat-AST accessors, shared by both renderers. `i` is a preorder index: a
// node's first child is i + 1 when skip[i] > i + 1, and the next sibling is at
// skip[j]. Text is a document offset resolved through ast_get_string, so a slice
// costs no dereference and lands already in the coordinates the escape bitmap is
// indexed by.
// -----------------------------------------------------------------------------

#define ND(da, i) ((da)->nodes[i])

// A node's children. The bound is hoisted into a local: skip[i] is fixed for the
// whole render, but `da->nodes` points to mutable MdNode and the compiler cannot
// prove a buf_write into the output does not alias it, so leaving it in the
// condition costs a reload of the parent's skip on every sibling step.
#define KIDS_FROM(da, i, j, first) \
    for (isize j = (first), j##_end = ND(da, i).skip; j < j##_end; j = ND(da, j).skip)
#define KIDS(da, i, j)  KIDS_FROM(da, i, j, (i) + 1)

// Both renderers resolve text and link fields the same way, against the document
// bytes the offsets were carved from.
static inline String node_text(const MdDoc *da, isize i, const u8 *base, isize len) {
    return ast_get_string(base, len, (StrSlice){ND(da, i).text_off, ND(da, i).text_len});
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
static LinkData node_link(const MdDoc *da, isize i, const u8 *base, isize len, isize *content_out) {
    LinkData ld = {0};
    isize end = ND(da, i).skip, j = i + 1;
    for (; j < end; j = ND(da, j).skip) {
        MdNode nd = ND(da, j);
        String s = ast_get_string(base, len, (StrSlice){nd.text_off, nd.text_len});
        if (nd.type == NODE_URL)        ld.url = s;
        else if (nd.type == NODE_TITLE) ld.title = s;
        else if (nd.type == NODE_LABEL) ld.label = s;
        else break; // past the leading field run
    }
    if (content_out) *content_out = j;
    return ld;
}

// Only a multi-line definition field reaches this slow path; ordinary link
// fields stay on the single-slice path in node_link.
static __attribute__((noinline, cold)) String node_field_chunks(
        const MdDoc *da, isize field, const u8 *base, isize len) {
    isize size = 0;
    KIDS(da, field, c) size += ND(da, c).text_len + (ND(da, c).level == JOIN_NONE ? 0 : 1);
    if (!da->arena) return (String){0};
    u8 *dst = arena_alloc_tail_nozero(da->arena, size);
    if (!dst) return (String){0};
    isize at = 0;
    KIDS(da, field, c) {
        u8 join = ND(da, c).level;
        if (join != JOIN_NONE) dst[at++] = join == JOIN_NL ? '\n' : ' ';
        String part = node_text(da, c, base, len);
        mem_copy(dst + at, part.data, part.len);
        at += part.len;
    }
    return (String){dst, at};
}

// Only reference definitions can have multi-line fields. Keep node_link's
// ordinary LINK/IMAGE path unchanged and materialize exceptional fields while
// building the render-side definition table or writing the formatter output.
static __attribute__((noinline, cold)) LinkData node_refdef(
        const MdDoc *da, isize i, const u8 *base, isize len) {
    LinkData ld = node_link(da, i, base, len, NULL);
    for (isize j = i + 1, end = ND(da, i).skip; j < end; j = ND(da, j).skip) {
        u8 type = ND(da, j).type;
        if (type != NODE_URL && type != NODE_TITLE && type != NODE_LABEL) break;
        if (ND(da, j).skip == j + 1) continue;
        String s = node_field_chunks(da, j, base, len);
        if (type == NODE_URL) ld.url = s;
        else if (type == NODE_TITLE) ld.title = s;
        else ld.label = s;
    }
    return ld;
}


// Collect the document's reference definitions into a lookup list. Definitions
// live only in the tree, as NODE_REF_DEF nodes wherever they were found; over the
// flat array they are picked out by type in one linear scan, which finds the ones
// nested in blockquotes and list items for free. Resolution policy lives here,
// not in the parser: appending keeps the list in document order, so lookup_ref
// (first match) yields first-definition-wins, which is CommonMark's rule.
// Appending rather than making lookup_ref walk to the last match is deliberate --
// that scan is already the hottest thing in render on link-dense input, and
// taking away its early exit would cost every lookup to serve duplicate ids that
// almost never occur. The parser's only contribution is has_refs.
static LinkRef *collect_refs(MdDoc *doc, Arena *a) {
    LinkRef *head = NULL, **tailp = &head;
    if (!doc || !a || !doc->has_refs) return NULL; // set at parse time
    for (isize i = 0; i < doc->node_count; i += 1) {
        if (doc->nodes[i].type != NODE_REF_DEF) continue;
        LinkRef *r = arena_alloc_tail(a, (isize)sizeof(LinkRef));
        if (!r) return head;
        LinkData ld = node_refdef(doc, i, doc->base, doc->len);
        r->id    = ld.label;
        r->url   = ld.url;
        r->title = ld.title;
        *tailp = r; // r->next is already NULL: arena_alloc_tail zeroes
        tailp = &r->next;
    }
    return head;
}

typedef struct {
    String s;
    isize pos;
    const u8 *piece;
    isize piece_len;
    isize piece_pos;
    u8 ascii;
    int wrote;
    int pending_space;
} FoldIter;

static int utf8_next(String s, isize pos, u32 *cp) {
    if (pos >= s.len) return 0;
    u8 a = s.data[pos];
    if (a < 0x80) { *cp = a; return 1; }
    int n = (a >= 0xC2 && a <= 0xDF) ? 2
          : (a >= 0xE0 && a <= 0xEF) ? 3
          : (a >= 0xF0 && a <= 0xF4) ? 4 : 1;
    if (n == 1) { *cp = a; return 1; } // invalid lead: never read three more bytes
    if (pos + n > s.len) { *cp = a; return 1; }
    for (int i = 1; i < n; i += 1) {
        if ((s.data[pos + i] & 0xC0) != 0x80) { *cp = a; return 1; }
    }
    if (n == 2) {
        *cp = ((u32)(a & 0x1F) << 6) | (u32)(s.data[pos + 1] & 0x3F);
    } else if (n == 3) {
        *cp = ((u32)(a & 0x0F) << 12) | ((u32)(s.data[pos + 1] & 0x3F) << 6)
            | (u32)(s.data[pos + 2] & 0x3F);
        if (*cp < 0x800 || (*cp >= 0xD800 && *cp < 0xE000)) { *cp = a; return 1; }
    } else {
        *cp = ((u32)(a & 0x07) << 18) | ((u32)(s.data[pos + 1] & 0x3F) << 12)
            | ((u32)(s.data[pos + 2] & 0x3F) << 6) | (u32)(s.data[pos + 3] & 0x3F);
        if (*cp < 0x10000 || *cp >= 0x110000) { *cp = a; return 1; }
    }
    return n;
}

static int cm_label_space(u32 cp) {
    return cp == 9 || cp == 10 || cp == 11 || cp == 12 || cp == 13 || cp == 32;
}

static void fold_piece(FoldIter *it, u32 cp, const u8 *raw, int raw_len) {
    if (cp >= 'A' && cp <= 'Z') {
        it->ascii = (u8)(cp + ('a' - 'A'));
        it->piece = &it->ascii;
        it->piece_len = 1;
        it->piece_pos = 0;
        return;
    }
    if (cp < CF_MAX) {
        int lo = 0, hi = CF_TABLE_SIZE;
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            u32 value = cf_table[mid], key = CF_CODE_POINT(value);
            if (cp < key) hi = mid;
            else if (cp > key) lo = mid + 1;
            else {
                it->piece = cf_repl + CF_REPL_IDX(value);
                it->piece_len = (isize)CF_REPL_SIZE(value);
                it->piece_pos = 0;
                return;
            }
        }
    }
    it->piece = raw;
    it->piece_len = raw_len;
    it->piece_pos = 0;
}

// One byte of a fully case-folded, trimmed, whitespace-collapsed reference
// label. Streaming avoids allocating normalized copies during the linear ref
// lookup and supports folds such as U+1E9E -> "ss".
static int fold_next(FoldIter *it) {
    if (it->piece_pos < it->piece_len) return it->piece[it->piece_pos++];
    while (it->pos < it->s.len) {
        isize at = it->pos;
        u32 cp = 0;
        int n = utf8_next(it->s, at, &cp);
        it->pos += n;
        if (cm_label_space(cp)) {
            if (it->wrote) it->pending_space = 1;
            continue;
        }
        fold_piece(it, cp, it->s.data + at, n);
        it->wrote = 1;
        if (it->pending_space) {
            it->pending_space = 0;
            return ' ';
        }
        return it->piece[it->piece_pos++];
    }
    return -1;
}

static int str_eq_folded(String a, String b) {
    FoldIter ia = {.s = a}, ib = {.s = b};
    int ca = fold_next(&ia), cb = fold_next(&ib);
    if (ca < 0 || cb < 0) return 0;
    for (;;) {
        if (ca != cb) return 0;
        ca = fold_next(&ia);
        cb = fold_next(&ib);
        if (ca < 0 || cb < 0) return ca == cb;
    }
}

static LinkRef *lookup_ref_cm(LinkRef *head, String id) {
    for (LinkRef *r = head; r; r = r->next) {
        if (str_eq_folded(r->id, id)) return r;
    }
    return NULL;
}

// & < > " candidate bitmap over the input, one sweep per document. Escaping is
// the HTML renderer's own peculiarity (a DOM renderer escapes nothing), so the
// build lives here rather than in the scan substrate; the parse arena
// (DocSrc.arena) provides the scratch, and the result is cached for repeat renders.
static const u64 *esc_bitmap_build(const u8 *d, isize n, Arena *a) {
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    u64 *esc = arena_alloc_tail_nozero(a, words * (isize)sizeof(u64));
    if (!esc) return NULL;
    isize i = 0;
#if defined(__aarch64__)
    uint8x16_t ca = vdupq_n_u8('&'), cl = vdupq_n_u8('<');
    uint8x16_t cg = vdupq_n_u8('>'), cq = vdupq_n_u8('"');
    for (; i + 64 <= n; i += 64) {
        uint8x16_t t[4];
        for (int k = 0; k < 4; k += 1) {
            uint8x16_t x = vld1q_u8(d + i + (k << 4));
            t[k] = vorrq_u8(vorrq_u8(vceqq_u8(x, ca), vceqq_u8(x, cl)),
                            vorrq_u8(vceqq_u8(x, cg), vceqq_u8(x, cq)));
        }
        esc[i >> 6] = bits64(t[0], t[1], t[2], t[3]); // 1 bit/byte, bits_next layout
    }
    for (isize w = i >> 6; w < words; w += 1) esc[w] = 0;
#elif defined(__wasm_simd128__)
    v128_t ca = wasm_i8x16_splat('&'), cl = wasm_i8x16_splat('<');
    v128_t cg = wasm_i8x16_splat('>'), cq = wasm_i8x16_splat('"');
    for (; i + 64 <= n; i += 64) {
        v128_t t[4];
        for (int k = 0; k < 4; k += 1) {
            v128_t x = wasm_v128_load(d + i + (k << 4));
            t[k] = wasm_v128_or(wasm_v128_or(wasm_i8x16_eq(x, ca), wasm_i8x16_eq(x, cl)),
                                wasm_v128_or(wasm_i8x16_eq(x, cg), wasm_i8x16_eq(x, cq)));
        }
        esc[i >> 6] = wasm_bits64(t[0], t[1], t[2], t[3]); // 1 bit/byte, bits_next layout
    }
    for (isize w = i >> 6; w < words; w += 1) esc[w] = 0;
#else
    mem_zero(esc, words * (isize)sizeof(u64));
#endif
    for (; i < n; i += 1) {
        u8 c = d[i];
        if (c == '&' || c == '<' || c == '>' || c == '"') esc[i >> 6] |= 1ULL << (i & 63);
    }
    return esc;
}

// Length of a complete HTML entity starting at s.data[i] == '&', else 0.
// Forms: &name; (1-32 alnum, alpha first), &#1234567; , &#xABCDEF; .
static isize entity_len(String s, isize i) {
    BSTAT(entity_checks, 1);
    isize j = i + 1;
    if (j < s.len && s.data[j] == '#') {
        j += 1;
        isize d = 0;
        if (j < s.len && (s.data[j] == 'x' || s.data[j] == 'X')) {
            j += 1;
            while (
                j < s.len && d < 6 && (char_is_digit(s.data[j]) || ((s.data[j] | 0x20) >= 'a' && (s.data[j] | 0x20) <= 'f'))
            ) {
                j += 1;
                d += 1;
            }
        } else {
            while (j < s.len && d < 7 && char_is_digit(s.data[j])) {
                j += 1;
                d += 1;
            }
        }
        if (d == 0 || j >= s.len || s.data[j] != ';') return 0;
        return j + 1 - i;
    }
    if (j >= s.len || !char_is_alpha(s.data[j])) return 0;
    isize n = 0;
    while (j < s.len && n < 32 && char_is_alnum(s.data[j])) {
        j += 1;
        n += 1;
    }
    if (j >= s.len || s.data[j] != ';') return 0;
    return j + 1 - i;
}

static int bytes_cmp(const u8 *a, isize an, const u8 *b, isize bn) {
    isize n = an < bn ? an : bn;
    for (isize i = 0; i < n; i += 1) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return an == bn ? 0 : (an < bn ? -1 : 1);
}

static String named_entity(String name) {
    int lo = 0, hi = ENT_TABLE_SIZE;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        u32 value = cmark_entities[mid];
        const u8 *text = cmark_entity_text + ENT_TEXT_IDX(value);
        isize name_len = (isize)ENT_NAME_SIZE(value);
        int cmp = bytes_cmp(name.data, name.len, text, name_len);
        if (cmp < 0) hi = mid;
        else if (cmp > 0) lo = mid + 1;
        else return (String){(u8 *)text + name_len, (isize)ENT_REPL_SIZE(value)};
    }
    return (String){0};
}

static int utf8_encode(u32 cp, u8 out[4]) {
    if (cp < 0x80) { out[0] = (u8)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (u8)(0xC0 | (cp >> 6));
        out[1] = (u8)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (u8)(0xE0 | (cp >> 12));
        out[1] = (u8)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (u8)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (u8)(0xF0 | (cp >> 18));
    out[1] = (u8)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (u8)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (u8)(0x80 | (cp & 0x3F));
    return 4;
}

// Decode an entity beginning at s[amp] == '&'. Returns source bytes consumed,
// including '&' and ';', or zero when the spelling is not a CommonMark entity.
static isize cm_entity_decode(String s, isize amp, String *replacement, u8 numeric[4]) {
    isize i = amp + 1;
    if (i >= s.len) return 0;
    if (s.data[i] == '#') {
        i += 1;
        int hex = i < s.len && (s.data[i] == 'x' || s.data[i] == 'X');
        if (hex) i += 1;
        isize first = i, max_digits = hex ? 6 : 7;
        u32 cp = 0;
        while (i < s.len) {
            u8 c = s.data[i];
            int digit = hex ? (char_is_digit(c) ? c - '0'
                            : ((c | 0x20) >= 'a' && (c | 0x20) <= 'f') ? (c | 0x20) - 'a' + 10 : -1)
                            : (char_is_digit(c) ? c - '0' : -1);
            if (digit < 0) break;
            if (cp < 0x110000) cp = cp * (u32)(hex ? 16 : 10) + (u32)digit;
            if (cp >= 0x110000) cp = 0x110000;
            i += 1;
        }
        isize digits = i - first;
        if (digits < 1 || digits > max_digits || i >= s.len || s.data[i] != ';') return 0;
        if (cp == 0 || (cp >= 0xD800 && cp < 0xE000) || cp >= 0x110000) cp = 0xFFFD;
        replacement->data = numeric;
        replacement->len = utf8_encode(cp, numeric);
        return i + 1 - amp;
    }
    isize first = i;
    while (i < s.len && i - first <= ENT_MAX_LENGTH && char_is_alnum(s.data[i])) i += 1;
    if (i >= s.len || s.data[i] != ';') return 0;
    isize name_len = i - first;
    if (name_len < ENT_MIN_LENGTH || name_len > ENT_MAX_LENGTH) return 0;
    *replacement = named_entity((String){s.data + first, name_len});
    return replacement->data ? i + 1 - amp : 0;
}

typedef struct {
    String source;
    isize pos;
    String replacement;
    isize replacement_pos;
    u8 numeric[4];
} EntityIter;

// One byte after CommonMark entity replacement. Invalid entity-looking source
// remains byte-for-byte input and is escaped by the output context later.
static int entity_next(EntityIter *it) {
    if (it->replacement_pos < it->replacement.len)
        return it->replacement.data[it->replacement_pos++];
    it->replacement = (String){0};
    it->replacement_pos = 0;
    if (it->pos >= it->source.len) return -1;
    if (it->source.data[it->pos] == '&') {
        isize consumed = cm_entity_decode(it->source, it->pos, &it->replacement, it->numeric);
        if (consumed) {
            it->pos += consumed;
            return it->replacement.data[it->replacement_pos++];
        }
    }
    return it->source.data[it->pos++];
}

// Escape HTML specials, flushing clean runs in one buf_write. Always escapes
// &, <, >; quote!=0 also escapes ". Attributes always pass 1 (a literal " would
// close them). Text and code contexts pass MD_HTML_CM: cmark escapes " there
// too, from one houdini table shared with its attribute path, and the spec's
// expected output inherits that -- while Markdown.pl leaves body-text " alone.
// The tell that it is an escaper artifact rather than a rule is that cmark does
// NOT escape ', which needs it exactly as little and exactly as much; no spec
// example contains &#39;. So it rides the CM bit, like item 0's newline
// convention. Input slices jump candidate-to-candidate via the esc bitmap (which
// marks all of & < > ", so a " costs a wasted re-entry when quote is 0); other
// strings scan word/vector-at-a-time. keep_entities leaves complete HTML
// entities untouched (text/attrs); code contexts pass 0.
static void html_escape(Buf *hb, String s, const RenderSrc *src, int quote, int keep_entities) {
    // Every caller passes an ast_get_string result or a sub-slice of one, so the
    // slice is inside [base, base+len) by construction and the bitmap is usable
    // whenever it exists -- the containment test this used to re-derive per call
    // could only ever fail via a NULL slice, which ast_get_string pairs with a
    // zero length, so the early return covers it. That return also drops the work
    // for an absent title or empty url, which every link used to pay for.
    //
    // If a future caller hands this an arena-built string rather than a document
    // slice, restore the containment test: indexing the bitmap by a bogus offset
    // is silent wrong output, not a crash.
    int use_bits = src->esc != NULL;
    BSTAT(esc_calls, 1); BSTAT(esc_bytes, s.len);
    BSTAT(esc_bitmap, use_bits); BSTAT(esc_short, s.len < 16);
    if (s.len <= 0) return;
    isize base = use_bits ? s.data - src->base : 0;
    isize run = 0, i = 0;
    while (i < s.len) {
        if (use_bits) {
            i = bits_next(src->esc, base + i, base + s.len) - base;
        } else {
#if defined(__aarch64__)
            while (i + 16 <= s.len) {
                uint8x16_t x = vld1q_u8(s.data + i);
                uint8x16_t sp = vorrq_u8(
                    vorrq_u8(vceqq_u8(x, vdupq_n_u8('&')), vceqq_u8(x, vdupq_n_u8('<'))),
                    vorrq_u8(vceqq_u8(x, vdupq_n_u8('>')), vceqq_u8(x, vdupq_n_u8('"')))
                );
                u64 m = neon_nonzero_mask(sp);
                if (m) {
                    i += __builtin_ctzll(m) >> 2;
                    break;
                }
                i += 16;
            }
#endif
            // SWAR step covers the sub-16-byte tail (and everything on
            // non-NEON); landing on a candidate found above costs one load.
            while (i + 8 <= s.len) {
                u64 x = load8(s.data + i);
                u64 m = HASZERO(x ^ BCAST('&')) | HASZERO(x ^ BCAST('<'))
                      | HASZERO(x ^ BCAST('>')) | HASZERO(x ^ BCAST('"'));
                if (m) {
                    i += __builtin_ctzll(m) >> 3;
                    break;
                }
                i += 8;
            }
        }
        if (i >= s.len) break;
        u8 c = s.data[i];
        // A candidate that turns out not to need escaping costs a full re-entry
        // into the scan above (a fresh bits_next on the bitmap path). Two kinds
        // produce that, and both are counted so their real frequency is known
        // before either is optimized: a '"' in a quote==0 context (the bitmap
        // marks '"' unconditionally; under MD_HTML_CM text and code escape it, so
        // this one only fires in the default mode), and a '&' that begins a
        // complete entity being kept verbatim.
        BSTAT(esc_cand, 1);
        if (c != '&' && c != '<' && c != '>' && !(quote && c == '"')) {
            BSTAT(esc_fp_quote, c == '"');
            i += 1;
            continue;
        }
        if (c == '&' && keep_entities && entity_len(s, i)) {
            BSTAT(esc_fp_entity, 1);
            i++;
            continue;
        } // stays in the run
        BSTAT(esc_real, 1);
        if (i > run) buf_write(hb, (String){s.data + run, i - run});
        switch (c) {
            case '&': buf_write(hb, S("&amp;"));  break;
            case '<': buf_write(hb, S("&lt;"));   break;
            case '>': buf_write(hb, S("&gt;"));   break;
            case '"': buf_write(hb, S("&quot;")); break;
        }
        i += 1;
        run = i;
    }
    if (i > run) buf_write(hb, (String){s.data + run, i - run});
}

// CommonMark decodes entities in text, so this pass finds each '&' and hands the
// runs on either side to html_escape. The search goes through the same escape
// bitmap html_escape itself uses, not a byte walk: without it, CM text was
// scanned twice over -- once here for '&', once again inside html_escape for the
// same bitmap's candidates. The bitmap marks '&' along with < > ", so a
// non-'&' candidate costs one re-entry, which is the trade html_escape already
// makes and already counts. A generated string (an entity replacement) has no
// bitmap and keeps the byte walk.
static void html_escape_cm(Buf *hb, String s, const RenderSrc *src, int quote) {
    if (s.len <= 0) return;
    isize run = 0;
    RenderSrc generated = {0};
    const u64 *bits = src->esc;
    isize base = bits ? s.data - src->base : 0;
    for (isize i = 0; i < s.len;) {
        if (bits) {
            i = bits_next(bits, base + i, base + s.len) - base;
            if (i >= s.len) break;
        }
        if (s.data[i] != '&') { i += 1; continue; }
        String replacement = {0};
        u8 numeric[4];
        isize consumed = cm_entity_decode(s, i, &replacement, numeric);
        if (!consumed) { i += 1; continue; }
        html_escape(hb, (String){s.data + run, i - run}, src, quote, 0);
        html_escape(hb, replacement, &generated, quote, 0);
        i += consumed;
        run = i;
    }
    html_escape(hb, (String){s.data + run, s.len - run}, src, quote, 0);
}

// Bytes that survive a URL verbatim (cmark's houdini HREF_SAFE set). Note '&'
// is href-safe but still HTML-escapes to &amp; downstream, while < > " are all
// unsafe here — so a safe run can hold no HTML special other than '&', which is
// why href_write can hand safe runs straight to html_escape.
// A 128-bit bitmap, not a switch: this runs per URL byte, and the equivalent
// case-list compiled to a comparison chain that cost ~20% of render throughput
// on link-dense input. Bytes >= 0x80 fall out as unsafe without a branch, which
// is what percent-encodes UTF-8 a byte at a time.
// Set is alnum + !#$%&'()*+,-./:;=?@_~  (test_href_safe_set asserts this).
#define HREF_SAFE_LO 0xAFFFFFFA00000000ull  // 0x00..0x3F
#define HREF_SAFE_HI 0x47FFFFFE87FFFFFFull  // 0x40..0x7F

static b32 href_is_safe(u8 c) {
    u64 m = (c < 64) ? HREF_SAFE_LO : HREF_SAFE_HI;
    return c < 128 && ((m >> (c & 63)) & 1);
}

#if defined(__aarch64__) || defined(__wasm_simd128__)
// Nibble-pair LUTs for the *unsafe* ASCII bytes, same construction as parser.c's
// g_lo_lut/g_hi_lut: c is unsafe-ASCII iff lo[lo(c)] & hi[hi(c)]. Only high
// nibbles 0..7 get a bit, so >= 0x80 reads as safe here and is caught by a
// separate compare -- which is what makes every UTF-8 byte encode.
// test_href_safe_set checks these against href_is_safe over all 256 bytes.
static const u8 g_href_lo_lut[16] = {
    0x47, 0x03, 0x07, 0x03, 0x03, 0x03, 0x03, 0x03,
    0x03, 0x03, 0x03, 0xA3, 0xAB, 0xA3, 0x2B, 0x83,
};
static const u8 g_href_hi_lut[16] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
#endif

// Index of the first byte needing percent-encoding, or n if there is none.
// Vectorized because the answer is almost always "none": a scalar walk of every
// URL cost 12-30% of render throughput on link-dense input, where html_escape
// itself resolves a clean slice through the esc bitmap in about one query.
static isize href_first_unsafe(const u8 *d, isize n) {
    isize i = 0;
#if defined(__aarch64__)
    uint8x16_t lo_lut = vld1q_u8(g_href_lo_lut), hi_lut = vld1q_u8(g_href_hi_lut);
    uint8x16_t nib = vdupq_n_u8(0x0F), hib = vdupq_n_u8(0x80);
    for (; i + 16 <= n; i += 16) {
        uint8x16_t x = vld1q_u8(d + i);
        uint8x16_t l = vqtbl1q_u8(lo_lut, vandq_u8(x, nib));
        uint8x16_t h = vqtbl1q_u8(hi_lut, vshrq_n_u8(x, 4));
        uint8x16_t bad = vorrq_u8(vtstq_u8(l, h), vtstq_u8(x, hib));
        u64 m = neon_nonzero_mask(bad);
        if (m) return i + (isize)(__builtin_ctzll(m) >> 2);
    }
#elif defined(__wasm_simd128__)
    v128_t lo_lut = wasm_v128_load(g_href_lo_lut), hi_lut = wasm_v128_load(g_href_hi_lut);
    v128_t nib = wasm_i8x16_splat(0x0F), zero = wasm_i8x16_splat(0);
    for (; i + 16 <= n; i += 16) {
        v128_t x = wasm_v128_load(d + i);
        v128_t l = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(x, nib));
        v128_t h = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(x, 4));
        v128_t bad = wasm_v128_or(wasm_i8x16_ne(wasm_v128_and(l, h), zero),
                                  wasm_i8x16_lt(x, zero)); // signed lt 0 == byte >= 0x80
        if (wasm_v128_any_true(bad)) {
            for (isize k = i; k < i + 16; k += 1) if (!href_is_safe(d[k])) return k;
        }
    }
#endif
    for (; i < n; i += 1) if (!href_is_safe(d[i])) return i;
    return n;
}

// Percent-encode a backslash-free destination segment, then HTML-escape it.
// Order matters: '"' has to reach the URL as %22, not &quot; (CommonMark).
// Multi-byte UTF-8 is encoded byte by byte, which is what yields %C3%B6 per
// codepoint.
//
// This is unconditional, like the HTML escaping it wraps. Both turn AST content
// into a valid HTML *string*, which is this renderer's job -- there is no
// dialect in which a raw space or quote belongs in an href. Consumers that
// build DOM nodes instead (a consumer of the flat AST) get the raw slice and
// let the browser normalize.
// The scan is split out so a caller that has already located the first unsafe
// byte does not repeat it (see html_escape_destination).
static void href_write_at(Buf *hb, String s, const RenderSrc *src, isize run, int keep_entities) {
    if (run >= s.len) { // overwhelmingly the common case
        html_escape(hb, s, src, 1, keep_entities);
        return;
    }
    static const char hex[] = "0123456789ABCDEF";
    html_escape(hb, (String){s.data, run}, src, 1, keep_entities);
    for (isize i = run; i < s.len; i += 1) {
        if (href_is_safe(s.data[i])) continue;
        if (i > run) html_escape(hb, (String){s.data + run, i - run}, src, 1, keep_entities);
        buf_byte(hb, '%');
        buf_byte(hb, (u8)hex[s.data[i] >> 4]);
        buf_byte(hb, (u8)hex[s.data[i] & 15]);
        run = i + 1;
    }
    if (s.len > run) html_escape(hb, (String){s.data + run, s.len - run}, src, 1, keep_entities);
}

// Destinations are kept losslessly in the AST, but Markdown backslash escapes
// are syntax, not part of the URL seen by output consumers.
static void html_escape_destination(Buf *hb, String s, const RenderSrc *src) {
    // One sweep answers both questions, because '\' is itself href-unsafe (it
    // encodes to %5C): if there is no unsafe byte there is no backslash either,
    // so a clean destination -- the overwhelming case -- goes straight to
    // html_escape. This was two full vector sweeps over every URL, a find_any4
    // for '\' here and href_first_unsafe inside href_write, to reach that same
    // conclusion.
    isize bad = href_first_unsafe(s.data, s.len);
    if (bad >= s.len) {
        html_escape(hb, s, src, 1, 1);
        return;
    }
    // Unsafe bytes present, so a backslash is now possible -- and cannot precede
    // `bad`, since a backslash would itself have stopped the scan there.
    if (find_any4(s.data, bad, s.len, '\\', '\\', '\\', '\\') >= s.len) {
        href_write_at(hb, s, src, bad, 1);
        return;
    }
    // Escape-bearing destination: each piece between stripped backslashes is a
    // fresh range, so each does need its own scan.
    isize start = 0;
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] != '\\' || i + 1 >= s.len || !is_escapee(s.data[i + 1])) continue;
        String p = {s.data + start, i - start};
        href_write_at(hb, p, src, href_first_unsafe(p.data, p.len), 1);
        start = ++i;
    }
    String p = {s.data + start, s.len - start};
    href_write_at(hb, p, src, href_first_unsafe(p.data, p.len), 1);
}

static int cm_is_escapee(u8 c) {
    return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40)
        || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E);
}

static void html_byte(Buf *hb, u8 c, int quote, int secure) {
    if (c == '&') buf_write(hb, S("&amp;"));
    else if (c == '<') buf_write(hb, S("&lt;"));
    else if (c == '>') buf_write(hb, S("&gt;"));
    else if (c == '"' && quote) buf_write(hb, S("&quot;"));
    else if (c == '\'' && secure) buf_write(hb, S("&#x27;"));
    else buf_byte(hb, c);
}

static void href_byte(Buf *hb, u8 c) {
    if (href_is_safe(c)) { html_byte(hb, c, 1, 1); return; }
    static const char hex[] = "0123456789ABCDEF";
    buf_byte(hb, '%');
    buf_byte(hb, (u8)hex[c >> 4]);
    buf_byte(hb, (u8)hex[c & 15]);
}

// `raw` suppresses backslash-escape resolution: an autolink's destination is the
// URI as written, so a '\' there is a literal byte to percent-encode rather than
// an escape marker (#20, #603). An inline link's destination still resolves them.
static void html_escape_destination_cm(Buf *hb, String s, const RenderSrc *src, int raw) {
    (void)src;
    if (s.len <= 0) return;
    EntityIter it = {.source = s};
    for (;;) {
        int c = entity_next(&it);
        if (c < 0) break;
        if (c != '\\' || raw) { href_byte(hb, (u8)c); continue; }
        int next = entity_next(&it);
        if (next < 0) { href_byte(hb, '\\'); break; }
        if (!cm_is_escapee((u8)next)) href_byte(hb, '\\');
        href_byte(hb, (u8)next);
    }
}

static void html_escape_title(Buf *hb, String s, const RenderSrc *src, int cm) {
    if (!cm) { html_escape(hb, s, src, 1, 1); return; }
    EntityIter it = {.source = s};
    for (;;) {
        int c = entity_next(&it);
        if (c < 0) break;
        if (c != '\\') { html_byte(hb, (u8)c, 1, 0); continue; }
        int next = entity_next(&it);
        if (next < 0) { html_byte(hb, '\\', 1, 0); break; }
        if (!cm_is_escapee((u8)next)) html_byte(hb, '\\', 1, 0);
        html_byte(hb, (u8)next, 1, 0);
    }
}

// A newline before a block's open tag unless one is already there. Both output
// conventions are built on this: every block therefore self-terminates and no
// block ever doubles a separator, which is what makes tight/loose <li> fall out
// for free -- a tight item's paragraph writes no tags so its text lands right
// after "<li>", while a block child's own leading cr turns "<li>" into "<li>\n".
static void buf_cr(Buf *b) {
    if (b->len > 0 && b->data[b->len - 1] != '\n') buf_byte(b, '\n');
}

// A block's leading break. MD_HTML_CM wants the newline alone (one line per
// block, no indent); the default convention adds this block's nesting indent, so
// containers read as indented HTML. Same call in both, which is why indentation
// belongs to a block's own opening rather than to a separator between siblings:
// a child that emits nothing (a nested NODE_REF_DEFS, an empty NODE_CUSTOM)
// leaves no stray indent behind, and no caller needs to track a first child.
//
// Depth counts BLOCKQUOTE/LIST/LIST_ITEM levels only, and only the open tag is
// indented -- never a block's interior. A paragraph's newlines are soft-break
// content and a code block's body is verbatim, so indenting inside either would
// change the text. That is the bug Markdown.pl's blanket s/^/  / has, and the
// reason it needs a <pre> fixup.
//
// Two spaces per level, and the loop is deliberate: skipping the buf_cr at depth 0
// (provably a no-op, the NODE_DOC loop already ended the line) and writing the
// indent as one sliced buf_write both measured *worse* than this on mobydick.md.
// Keep indentation at the block opening, not in a sibling separator.
static void blk_cr(Buf *b, int cm, int depth) {
    buf_cr(b);
    if (!cm) for (int k = 0; k < depth; k += 1) buf_write(b, S("  "));
}

// -----------------------------------------------------------------------------
// The HTML renderer walks the flat index AST (MdDoc/MdNode, parser.h), not the
// pointer tree: `i` is a preorder index, a node's first child is i+1 when
// skip[i] > i+1, and the next sibling is at skip[j]. Text is a document offset
// resolved through ast_get_string, so a slice costs no dereference and lands
// already in the coordinates the escape bitmap is indexed by.
// -----------------------------------------------------------------------------

// `depth` is the block nesting level, for blk_cr's indent. Inline paths carry it
// through untouched -- an inline node never starts a line, so it never indents.
static void render_node(const MdDoc *da, isize i, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth);

// Consecutive source-contiguous TEXT leaves are one logical run split only by
// the node's 16-bit length cap. Render them as one range so a construct such as
// an entity can straddle that storage boundary. Noncontiguous seam chunks stay
// separate because their source gap is not content.
// Does a soft line break sit at `next`? The break is the following chunk's
// JOIN_NL, so this is what a consumer reads instead of scanning for a '\n'.
static inline int soft_break_at(const MdDoc *da, isize next, isize end) {
    if (next >= end) return 0;
    MdNode n = ND(da, next);
    return n.type == NODE_TEXT && n.level == JOIN_NL;
}

static void render_child_range(const MdDoc *da, isize first, isize end, Buf *hb,
                               MdHtmlMode mode, const RenderSrc *src, int depth) {
    const int cm = (mode & MD_HTML_CM) != 0;
    for (isize j = first; j < end;) {
        MdNode nd = ND(da, j);
        if (nd.type == NODE_TEXT && nd.skip == j + 1) {
            if (nd.level == JOIN_SPACE) buf_byte(hb, ' ');
            else if (nd.level == JOIN_NL) buf_byte(hb, '\n');
            u32 off = nd.text_off;
            isize len = nd.text_len;
            isize next = nd.skip;
            // Extend the run one unit at a time. A unit is a contiguous
            // JOIN_NONE chunk, or a soft break plus the chunk after it,
            // absorbing the document's own '\n' as the gap byte. That second
            // case is what keeps a per-line tree from costing this renderer
            // anything: the paragraph goes back to being one slice and one
            // html_escape call (see the gate below for when it can).
            while (next < end) {
                MdNode more = ND(da, next);
                isize at = next;
                isize gap = 0;
                // A soft break's '\n' is a real document byte sitting exactly
                // at off+len, so the run is source-contiguous across it and can
                // be escaped in one call. Under CommonMark that is only true
                // when the strip has nothing to remove -- otherwise the slice
                // would have to be taken apart again per line, which is what
                // TEXT_NO_WS_NL answers for the whole leaf. Without the fact the
                // CM path escapes line by line: correct, and 34% more calls.
                if (more.type == NODE_TEXT && more.level == JOIN_NL
                    && (!cm || ((nd.aux & more.aux) & TEXT_NO_WS_NL))) {
                    gap = 1;
                } else if (more.level != JOIN_NONE) {
                    // Any other join is a byte the source does not hold, so the
                    // chunk cannot join its predecessor's slice -- alt_text has
                    // always tested this. Also stops two zero-length join chunks,
                    // which are contiguous by text_off and would merge away.
                    break;
                }
                if (more.type != NODE_TEXT || more.skip != at + 1) break;
                if ((isize)more.text_off != (isize)off + len + gap) break;
                // Merging across the gap must not invent content: the byte has to
                // be the newline the break stands for. It is not, when a stripped
                // container prefix sits in between.
                if (gap && ((isize)off + len >= src->len || src->base[off + len] != '\n')) break;
                len += gap + more.text_len;
                next = more.skip;
            }
            String text = {0};
            if ((isize)off + len <= src->len)
                text = (String){(u8 *)src->base + off, len};
            // CommonMark drops a source line's trailing whitespace at a soft
            // break. The break is structure, not a byte in the slice, so this is
            // the only place that can see it -- and it happens on the source
            // bytes, before escaping, because an entity that decodes to a space
            // is content and must survive.
            if (cm && soft_break_at(da, next, end)) {
                while (text.len > 0 && (text.data[text.len - 1] == ' '
                       || (text.data[text.len - 1] >= '\t' && text.data[text.len - 1] <= '\r')))
                    text.len -= 1;
            }
            // No split loop either way: the slice is one source line, or a run
            // of them whose breaks were merged above because nothing needed
            // stripping. A '\n' left inside is then ordinary content, and the
            // escaper copies it through in a clean run.
            if (cm) html_escape_cm(hb, text, src, 1);
            else html_escape(hb, text, src, 0, 1);
            j = next;
            continue;
        }
        render_node(da, j, hb, mode, src, depth);
        j = nd.skip;
    }
}

static void render_children(const MdDoc *da, isize i, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    render_child_range(da, i + 1, ND(da, i).skip, hb, mode, src, depth);
}

// A LINK's content children: its link text. `first` is node_link's content_out.
static void render_link_children(const MdDoc *da, isize i, isize first, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    render_child_range(da, first, ND(da, i).skip, hb, mode, src, depth);
}

// Emit a run of chunk children (a code span's content, a code block's lines),
// inserting each chunk's join byte before it. See the JOIN_* enum in parser.c:
// the join is how a run reproduces a byte the document does not contain, which
// is what keeps every chunk a verbatim slice. `cm` is the quote flag, not a
// layout switch: code content escapes " under MD_HTML_CM like text does.
// `first` is where the content children begin: node_link's content_out, so a
// leading field run (a code block's info string) is not emitted as content.
static void chunk_run_from(const MdDoc *da, isize i, isize first, Buf *hb, const RenderSrc *src, int cm) {
    KIDS_FROM(da, i, j, first) {
        if (ND(da, j).level == JOIN_SPACE) buf_byte(hb, ' ');
        else if (ND(da, j).level == JOIN_NL) buf_byte(hb, '\n');
        html_escape(hb, node_text(da, j, src->base, src->len), src, cm, 0);
    }
}

static void chunk_run(const MdDoc *da, isize i, Buf *hb, const RenderSrc *src, int cm) {
    chunk_run_from(da, i, i + 1, hb, src, cm);
}

// An image's alt text: every text leaf under the image, markup dropped. That is
// CommonMark's rule -- alt is the plain-text rendering of the label -- and it is
// also what the Markdown dialect's literal alt produces, since there the label
// is a flat run of TEXT chunks and the walk never descends. quote=1 because it
// lands in an attribute.
//
// Two things the walk must not do. A wrapper (emphasis, a code span) is stepped
// *into*, not over, so its content reaches the attribute; and a nested link or
// image is entered at node_link's content_out, because its url and title are
// leading field children that would otherwise be emitted as alt text.
static void alt_text(const MdDoc *da, isize i, isize first, Buf *hb, const RenderSrc *src, int quote, int cm) {
    for (isize j = first, end = ND(da, i).skip; j < end;) {
        MdNode nd = ND(da, j);
        if (nd.type != NODE_TEXT && nd.type != NODE_TEXT_RAW) {
            if (nd.type == NODE_LINK || nd.type == NODE_IMAGE) {
                isize inner = j + 1;
                node_link(da, j, src->base, src->len, &inner);
                j = inner;
            } else {
                j += 1;  // descend into the wrapper
            }
            continue;
        }
        if (nd.level == JOIN_SPACE) buf_byte(hb, ' ');
        else if (nd.level == JOIN_NL) buf_byte(hb, '\n');
        u32 off = nd.text_off;
        isize len = nd.text_len;
        isize next = nd.skip;
        while (next < end) {
            MdNode more = ND(da, next);
            if (more.type != NODE_TEXT || more.skip != next + 1
                || more.level != JOIN_NONE
                || (isize)more.text_off != (isize)off + len) break;
            len += more.text_len;
            next = more.skip;
        }
        String text = {0};
        if ((isize)off + len <= src->len)
            text = (String){(u8 *)src->base + off, len};
        if (cm && nd.type != NODE_TEXT_RAW) html_escape_cm(hb, text, src, quote);
        else html_escape(hb, text, src, quote, nd.type != NODE_TEXT_RAW);
        j = next;
    }
}

// A reference link/image whose label has no matching definition is rendered as
// the literal source text: the bracketed text plus the style-specific tail
// ("[id]" for full, "[]" for collapsed, nothing for shortcut).
static void render_ref_literal(const MdDoc *da, isize i, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    isize content = 0;
    LinkData ld = node_link(da, i, src->base, src->len, &content);
    // Both branches render the children, not the alt: this is the source text,
    // so an image's label keeps the markup that alt_text exists to drop. With an
    // inline-resolved alt the label can hold a whole nested link, and rendering
    // it as alt would swallow its brackets (`![[foo]]` -> `![foo]`).
    buf_write(hb, ND(da, i).type == NODE_IMAGE ? S("![") : S("["));
    render_link_children(da, i, content, hb, mode, src, depth);
    buf_byte(hb, ']');
    if (ND(da, i).level == REF_FULL) {
        buf_byte(hb, '[');
        // A failed reference's label reverts to ordinary inline content, so its
        // backslash escapes resolve -- `[bar][foo\!]` is `[bar][foo!]` (#545).
        // html_escape_title is that exact transform (entity decode, then drop a
        // backslash before an escapee); the name says title only because that
        // was its first caller.
        if (mode & MD_HTML_CM) html_escape_title(hb, ld.label, src, 1);
        else html_escape(hb, ld.label, src, 0, 1);
        buf_byte(hb, ']');
    } else if (ND(da, i).level == REF_COLLAPSED) {
        buf_write(hb, S("[]"));
    }
}

// Plain text of a subtree, escaped, for <title> (tags are not allowed there).
// Walks [i, end) in preorder: every TEXT node in the range contributes, which
// covers a code span's chunk children as well. quote=0 unconditionally: <title>
// is an element, not an attribute, and full-document mode is mausmark's own --
// no spec example renders it, so the CM quote convention does not reach here.
static void title_text(const MdDoc *da, isize i, isize end, Buf *hb, const RenderSrc *src, int *wrote) {
    for (isize j = i; j < end; j += 1) {
        u8 type = ND(da, j).type;
        if ((type != NODE_TEXT && type != NODE_TEXT_RAW) || ND(da, j).text_len == 0) continue;
        html_escape(hb, node_text(da, j, src->base, src->len), src, 0, type != NODE_TEXT_RAW);
        *wrote = 1;
    }
}

static void render_node(const MdDoc *da, isize i, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    int cm = mode & MD_HTML_CM;
    MdNode nd = ND(da, i);

    switch (nd.type) {
        case NODE_DOC: {
            if (!(mode & MD_HTML_FRAGMENT)) {
                // Minimal valid HTML5 document; a non-empty <title> is
                // required, taken from the first top-level header.
                buf_write(hb, S("<!doctype html>\n<html>\n<head><meta charset=\"utf-8\"><title>"));
                isize h = -1;
                KIDS(da, i, j) { if (ND(da, j).type == NODE_HEADER) { h = j; break; } }
                int wrote = 0;
                if (h >= 0) title_text(da, h + 1, ND(da, h).skip, hb, src, &wrote);
                if (!wrote) buf_write(hb, S("Document"));
                buf_write(hb, S("</title></head>\n<body>\n"));
            }
            // Top-level blocks are separated by a blank line (Markdown.pl style);
            // under MD_HTML_CM each block self-terminates instead, so no separator.
            // Reference-definition blocks are invisible: skip them entirely so no
            // separator is emitted around them (HTML stays as if they weren't there).
            int first = 1;
            KIDS(da, i, j) {
                if (ND(da, j).type == NODE_REF_DEFS) continue;
                if (!first && !cm) buf_write(hb, S("\n\n"));
                first = 0;
                render_node(da, j, hb, mode, src, depth);
            }
            if (!(mode & MD_HTML_FRAGMENT)) {
                if (!cm) buf_byte(hb, '\n');
                else buf_cr(hb);
                buf_write(hb, S("</body>\n</html>"));
            }
            break;
        }

        case NODE_PARAGRAPH:
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<p>"));
            render_children(da, i, hb, mode, src, depth);
            buf_write(hb, S("</p>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_HEADER:
            blk_cr(hb, cm, depth);
            buf_byte(hb, '<');
            buf_byte(hb, 'h');
            buf_byte(hb, (u8)('0' + nd.level));
            buf_byte(hb, '>');
            render_children(da, i, hb, mode, src, depth);
            buf_byte(hb, '<');
            buf_byte(hb, '/');
            buf_byte(hb, 'h');
            buf_byte(hb, (u8)('0' + nd.level));
            buf_byte(hb, '>');
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_TEXT:
            // A text chunk holds no '\n': the line ends are structure (JOIN_NL),
            // so there is nothing here for a per-line split loop to find. The
            // trailing-whitespace strip at a break happens in render_child_range,
            // which is where the break is visible.
            if (cm) html_escape_cm(hb, node_text(da, i, src->base, src->len), src, 1);
            else html_escape(hb, node_text(da, i, src->base, src->len), src, 0, 1);
            break;

        case NODE_TEXT_RAW:
            // The escaped '&' is not an entity introducer. A distinct node
            // already stopped the coalescing loop from absorbing its suffix.
            html_escape(hb, node_text(da, i, src->base, src->len), src, cm, 0);
            break;

        case NODE_EMPH:
            buf_write(hb, S("<em>"));
            render_children(da, i, hb, mode, src, depth);
            buf_write(hb, S("</em>"));
            break;

        case NODE_STRONG:
            buf_write(hb, S("<strong>"));
            render_children(da, i, hb, mode, src, depth);
            buf_write(hb, S("</strong>"));
            break;

        case NODE_CODE_SPAN:
            buf_write(hb, S("<code>"));
            // One <code> over the concatenation of the chunk children (see the
            // parser). Chunking is why they cannot be separate CODE_SPAN
            // siblings: that would emit one element each.
            chunk_run(da, i, hb, src, cm);
            buf_write(hb, S("</code>"));
            break;

        case NODE_LINK: {
            isize content = 0;
            LinkData ld = node_link(da, i, src->base, src->len, &content);
            // REF_AUTOLINK_EMAIL is not a reference style -- treat it like
            // REF_INLINE for resolution purposes (skip label lookup), but its
            // url is the bare email; the "mailto:" prefix is added below.
            if (ref_needs_lookup(nd.level)) {
                // Reference link: resolve the label now. No definition => literal.
                LinkRef *r = src ? (cm ? lookup_ref_cm(src->refs, ld.label)
                                       : lookup_ref(src->refs, ld.label)) : NULL;
                if (!r) {
                    render_ref_literal(da, i, hb, mode, src, depth);
                    break;
                }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<a href=\""));
            if (nd.level == REF_AUTOLINK_EMAIL) buf_write(hb, S("mailto:"));
            if (cm) html_escape_destination_cm(hb, ld.url, src,
                    nd.level == REF_AUTOLINK_URI || nd.level == REF_AUTOLINK_EMAIL);
            else html_escape_destination(hb, ld.url, src);
            buf_byte(hb, '"');
            // Presence, not length: a zero-length NODE_TITLE means the source
            // wrote `""`, which is title="" and not "no title" (parser.h).
            if (ld.title.data) {
                buf_write(hb, S(" title=\""));
                html_escape_title(hb, ld.title, src, cm);
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            render_link_children(da, i, content, hb, mode, src, depth);
            buf_write(hb, S("</a>"));
            break;
        }

        case NODE_IMAGE: {
            isize content = 0;
            LinkData ld = node_link(da, i, src->base, src->len, &content);
            if (nd.level != REF_INLINE) {
                LinkRef *r = src ? (cm ? lookup_ref_cm(src->refs, ld.label)
                                       : lookup_ref(src->refs, ld.label)) : NULL;
                if (!r) { render_ref_literal(da, i, hb, mode, src, depth); break; }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<img src=\""));
            if (cm) html_escape_destination_cm(hb, ld.url, src, 0); // never an autolink
            else html_escape_destination(hb, ld.url, src);
            buf_write(hb, S("\" alt=\""));
            alt_text(da, i, content, hb, src, 1, cm);
            if (ld.title.data) {
                buf_write(hb, S("\" title=\""));
                html_escape_title(hb, ld.title, src, cm);
            }
            buf_write(hb, S("\" />"));
            break;
        }

        case NODE_HR:
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<hr />"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_CODE_BLOCK: {
            // Content is either chunk children (parser) or the node's own slice.
            // Only the open tag is indented: the body is verbatim, so </code></pre>
            // lands wherever the content's last newline left it (column 0).
            //
            // A fenced block's info string is a leading NODE_LABEL child, the
            // same shape link fields use, so node_link reads it and reports
            // where the content starts. Only the first word of it names the
            // class, per CommonMark.
            isize content = i + 1;
            LinkData info = node_link(da, i, src->base, src->len, &content);
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<pre><code"));
            if (info.label.len) {
                isize w = 0;
                while (w < info.label.len && !char_is_space(info.label.data[w])) w += 1;
                buf_write(hb, S(" class=\"language-"));
                // The word split is on the raw slice: CommonMark takes the info
                // string's first word before resolving escapes, so an entity
                // decoding to a space does not split it. The word itself is then
                // an attribute value needing entity decoding and backslash
                // unescaping -- the same job html_escape_title does, and it
                // carries the non-CM branch too.
                html_escape_title(hb, (String){info.label.data, w}, src, cm);
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            if (nd.skip > content) {
                chunk_run_from(da, i, content, hb, src, cm);
            } else if (nd.skip == i + 1) {
                html_escape(hb, node_text(da, i, src->base, src->len), src, cm, 0);
            }
            buf_write(hb, S("</code></pre>"));
            if (cm) buf_byte(hb, '\n');
            break;
        }

        case NODE_BLOCKQUOTE:
            // The newline after the open tag is unconditional, not left to the
            // first child's blk_cr: raw HTML and NODE_CUSTOM emit no leading
            // break, so a container whose first child is one would otherwise
            // glue it to the tag. A child that does blk_cr finds the newline already there and
            // contributes only its indent.
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<blockquote>\n"));
            render_children(da, i, hb, mode, src, depth + 1);
            blk_cr(hb, cm, depth);
            buf_write(hb, S("</blockquote>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_LIST:
            // MdDoc packs list flags bit0=ordered, bit1=loose (parser.h).
            blk_cr(hb, cm, depth);
            if (nd.aux & 1) {
                // `start` is on the node as a digit slice, and only when the
                // parse dialect gave the number meaning -- so this is gated by
                // the slice being there, not by the output convention. cmark
                // omits the attribute for 1 and strips leading zeros, so `003.`
                // is start="3" and `1.` is a bare <ol>.
                String digits = node_text(da, i, src->base, src->len);
                // Leading zeros are stripped and the attribute is then omitted
                // for exactly "1". No integer conversion: the digits are a
                // document slice and stay one, which is also why a 9-digit cap
                // in the parser is all that keeps this in range.
                isize z = 0;
                while (z < digits.len - 1 && digits.data[z] == '0') z += 1;
                String num = {digits.data + z, digits.len - z};
                buf_write(hb, S("<ol"));
                if (num.len && !(num.len == 1 && num.data[0] == '1')) {
                    buf_write(hb, S(" start=\""));
                    buf_write(hb, num);
                    buf_byte(hb, '"');
                }
                buf_byte(hb, '>');
            } else {
                buf_write(hb, S("<ul>"));
            }
            buf_byte(hb, '\n'); // unconditional, same reason as NODE_BLOCKQUOTE
            render_children(da, i, hb, mode, src, depth + 1);
            blk_cr(hb, cm, depth);
            buf_write(hb, (nd.aux & 1) ? S("</ol>") : S("</ul>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_LIST_ITEM: {
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<li>"));
            int loose = nd.aux & 2;
            int block_child = 0; // did a child start its own line? decides </li>
            KIDS(da, i, j) {
                u8 kt = ND(da, j).type;
                if (kt == NODE_REF_DEFS || kt == NODE_REF_DEF) continue; // emits nothing
                if (!loose && kt == NODE_PARAGRAPH) {
                    // Tight item: paragraph content renders without <p> tags.
                    render_children(da, j, hb, mode, src, depth + 1);
                    continue;
                }
                render_node(da, j, hb, mode, src, depth + 1);
                block_child = 1;
            }
            // </li> goes on its own aligned line only when a block child put us on
            // one. Under MD_HTML_CM, block children (including HTML_BLOCK) emit
            // their own trailing newline; inline content stays on the <li> line.
            // Either way a tight item's inline content must not gain a newline.
            if (block_child && !cm) blk_cr(hb, cm, depth);
            buf_write(hb, S("</li>"));
            if (cm) buf_byte(hb, '\n');
            break;
        }

        case NODE_HTML_SPAN:
        case NODE_HTML_BLOCK:
            // Either one raw input slice (top level) or per-line chunk children
            // (block assembled inside containers).
            // Only a block gets CommonMark's surrounding line breaks; an inline
            // raw tag inside a paragraph must never acquire them (#175).
            if (cm && nd.type == NODE_HTML_BLOCK) buf_cr(hb);
            if (nd.skip > i + 1) {
                KIDS(da, i, j) {
                    if (ND(da, j).level == JOIN_NL) buf_byte(hb, '\n');
                    buf_write(hb, node_text(da, j, src->base, src->len));
                }
            } else {
                buf_write(hb, node_text(da, i, src->base, src->len));
            }
            if (cm && nd.type == NODE_HTML_BLOCK) buf_cr(hb);
            break;

        case NODE_LINE_BREAK:
            // The parser deliberately retains exactly one of the source spaces
            // that formed this break. Remove that byte, not all output
            // whitespace: a preceding entity may itself have decoded to space.
            if (cm && hb->len > 0 && hb->data[hb->len - 1] == ' ') hb->len -= 1;
            buf_write(hb, S("<br />"));
            break;

        case NODE_SPAN:
            render_children(da, i, hb, mode, src, depth);
            break;

        case NODE_CUSTOM:
            // Custom nodes: for now, just output raw text. The block form (a
            // lone '{' / '}' pair) carries its lines as chunk children like a
            // code block; the inline form is a leaf holding its own slice. Raw
            // in both cases, so no chunk_run -- that escapes.
            if (nd.skip > i + 1) {
                KIDS(da, i, j) {
                    if (ND(da, j).level == JOIN_NL) buf_byte(hb, '\n');
                    buf_write(hb, node_text(da, j, src->base, src->len));
                }
            } else if (nd.text_len > 0) {
                buf_write(hb, node_text(da, i, src->base, src->len));
            }
            break;

        case NODE_REF_DEFS:
        case NODE_REF_DEF:
            break; // link reference definitions produce no HTML
    }
}

isize md_render_html(MdDoc *doc, char *output, isize output_len, MdHtmlMode mode) {
    Buf hb = buf_make(output, output_len);
    if (!doc || doc->node_count == 0) return hb.overflow ? -1 : hb.len;
    Arena *a = doc->arena;
    if (a && a->oom) return -1;

    // Render caches live on the document, built on first use. They come off the
    // arena's tail, so a failed build rewinds `end`.
    if (!doc->esc_bits && a && doc->len) {
        u8 *mark = a->end;
        doc->esc_bits = esc_bitmap_build(doc->base, doc->len, a);
        if (a->oom) {
            // The bitmap is only an optimization; render without it when the
            // arena has no room for the persistent cache.
            a->end = mark;
            a->oom = 0;
            doc->esc_bits = NULL;
        }
    }
    // The reference table is not optional: a document with definitions renders
    // wrong without it (unresolved links), so a build that cannot fit fails the
    // render and leaves the arena untouched, rather than emitting degraded
    // output or rebuilding on every repeat render.
    if (doc->has_refs && !doc->refs && a) {
        u8 *mark = a->end;
        int old_oom = a->oom;
        doc->refs = collect_refs(doc, a);
        if (a->oom) {
            a->end = mark;
            a->oom = old_oom;
            doc->refs = NULL;
            return -1;
        }
    }

    RenderSrc src = {doc->base, doc->len, doc->esc_bits, doc->refs};
    render_node(doc, 0, &hb, mode, &src, 0);
    return hb.overflow ? -1 : hb.len;
}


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
// Re-parsing the output yields an identical AST (verified by md_ast_equal).
// =============================================================================

// The formatter's document context: the flat AST plus the bytes its offsets are
// carved from. Threaded by pointer so each fmt_* function keeps its existing
// prefix/state parameters rather than growing three more.
typedef struct { const MdDoc *da; const u8 *base; isize len; } FmtCtx;
#define FTEXT(f, i) node_text((f)->da, (i), (f)->base, (f)->len)

enum { FMT_PFX_MAX = 512 };

// Escape characters that would otherwise start inline markdown syntax, so a
// literal that was escaped in the source ("\*") does not re-form a construct.
// The parser's escape unsplits to the same literal, and md_ast_equal coalesces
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
static void fmt_code_span(const FmtCtx *f, Buf *b, isize ni) {
    int maxrun = 0, cur = 0;
    u8 first = 0, last = 0;
    isize total = 0;
    KIDS(f->da, ni, k) {
        // A join contributes a real content byte (' ' or '\n') between chunks:
        // it breaks a backtick run and can be the first or last byte overall.
        if (ND(f->da, k).level != JOIN_NONE) {
            u8 j = ND(f->da, k).level == JOIN_SPACE ? (u8)' ' : (u8)'\n';
            cur = 0;
            if (!total) first = j;
            last = j;
            total += 1;
        }
        String s = FTEXT(f, k);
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
    KIDS(f->da, ni, k) {
        if (ND(f->da, k).level == JOIN_SPACE) buf_byte(b, ' ');
        else if (ND(f->da, k).level == JOIN_NL) buf_byte(b, '\n');
        buf_write(b, FTEXT(f, k));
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

static void fmt_inline(const FmtCtx *f, isize i, Buf *b, String cont, int *line_start);

static void fmt_inline_children(const FmtCtx *f, isize i, Buf *b, String cont, int *line_start) {
    KIDS(f->da, i, j) fmt_inline(f, j, b, cont, line_start);
}

// A LINK's content children: its link text. `first` is node_link's content_out.
static void fmt_link_inline_children(const FmtCtx *f, isize i, isize first, Buf *b, String cont, int *line_start) {
    KIDS_FROM(f->da, i, j, first) fmt_inline(f, j, b, cont, line_start);
}

// Emit the part of a link/image after the closing ']' for its reference style:
// inline (url + optional title), full ([id]), collapsed ([]), shortcut (nothing).
// REF_AUTOLINK_EMAIL never reaches here: fmt_inline's NODE_LINK case re-emits
// the whole autolink as <email> (and images never carry that style).
static void fmt_link_tail(Buf *b, int style, LinkData ld) {
    switch (style) {
        case REF_FULL:
            buf_byte(b, '[');
            buf_write(b, ld.label);
            buf_byte(b, ']');
            break;
        case REF_COLLAPSED:
            buf_write(b, S("[]"));
            break;
        case REF_SHORTCUT:
            break;
        default: // REF_INLINE
            buf_byte(b, '(');
            buf_write(b, ld.url);
            if (ld.title.data) fmt_title(b, ld.title);
            buf_byte(b, ')');
            break;
    }
}

static void fmt_inline(const FmtCtx *f, isize i, Buf *b, String cont, int *line_start) {
    MdNode nd = ND(f->da, i);
    switch (nd.type) {
        case NODE_TEXT:
        case NODE_TEXT_RAW:
            // The soft break IS the join: the chunk that follows one carries
            // JOIN_NL, so the continuation indent is written from the tree
            // rather than from a scan for '\n'.
            if (nd.level == JOIN_NL) fmt_soft_break(b, cont, line_start);
            else if (nd.level == JOIN_SPACE) buf_byte(b, ' ');
            fmt_text(b, FTEXT(f, i), cont, line_start);
            break;
        case NODE_STRONG: {
            u8 d = nd.level ? (u8)nd.level : '*';
            *line_start = 0;
            buf_byte(b, d);
            buf_byte(b, d);
            fmt_inline_children(f, i, b, cont, line_start);
            buf_byte(b, d);
            buf_byte(b, d);
            break;
        }
        case NODE_EMPH: {
            u8 d = nd.level ? (u8)nd.level : '*';
            *line_start = 0;
            buf_byte(b, d);
            fmt_inline_children(f, i, b, cont, line_start);
            buf_byte(b, d);
            break;
        }
        case NODE_CODE_SPAN:
            *line_start = 0;
            fmt_code_span(f, b, i);
            break;
        case NODE_LINK: {
            isize content = 0;
            LinkData ld = node_link(f->da, i, f->base, f->len, &content);
            // Autolink, either spelling: re-emit the source form <url>. ld.url
            // is the exact input slice between the angle brackets (see
            // angle_node), written raw -- routing it through fmt_text would
            // escape bytes like '_' inside it. Re-parsing yields the identical
            // AST (same REF_AUTOLINK_* level, same url slice), which the
            // "[text](url)" shape would not: that reparses as a plain inline
            // link, losing the spelling the source chose. cmark's own Markdown
            // renderer goes the other way and normalises `[u](u)` *into* `<u>`;
            // this AST is meant to represent its input, so it keeps both.
            if (nd.level == REF_AUTOLINK_EMAIL || nd.level == REF_AUTOLINK_URI) {
                *line_start = 0;
                buf_byte(b, '<');
                buf_write(b, ld.url);
                buf_byte(b, '>');
                break;
            }
            *line_start = 0;
            buf_byte(b, '[');
            fmt_link_inline_children(f, i, content, b, cont, line_start);
            buf_byte(b, ']');
            fmt_link_tail(b, nd.level, ld);
            break;
        }
        case NODE_IMAGE: {
            isize content = 0;
            LinkData ld = node_link(f->da, i, f->base, f->len, &content);
            *line_start = 0;
            buf_write(b, S("!["));
            // alt: the concatenation of the chunk children (see set_image_alt).
            KIDS_FROM(f->da, i, j, content) {
                if (ND(f->da, j).level == JOIN_SPACE) buf_byte(b, ' ');
                else if (ND(f->da, j).level == JOIN_NL) buf_byte(b, '\n');
                buf_write(b, FTEXT(f, j));
            }
            buf_byte(b, ']');
            fmt_link_tail(b, nd.level, ld);
            break;
        }
        case NODE_LINE_BREAK:
            // Hard break: two trailing spaces. The newline after them comes from
            // the following text node, as its JOIN_NL, which lands in the arm
            // above -- so there is nothing to write here.
            buf_write(b, S("  "));
            break;
        case NODE_HTML_SPAN:
        case NODE_HTML_BLOCK:
            *line_start = 0;
            fmt_raw_wrapped(b, FTEXT(f, i), cont);
            break;
        case NODE_CUSTOM:
            // Put back the braces the parser consumed, so the span survives the
            // round trip. The content goes out raw: it is a verbatim source
            // slice that re-lexes to this same node -- by construction it holds
            // no '}' and no line seam -- and escaping would alter the bytes the
            // node carries. No cont handling for the same reason: single line.
            *line_start = 0;
            buf_byte(b, '{');
            buf_write(b, FTEXT(f, i));
            buf_byte(b, '}');
            break;
        case NODE_SPAN:
        default:
            fmt_inline_children(f, i, b, cont, line_start);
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

static void fmt_block(const FmtCtx *f, isize i, Buf *b, String first, String cont);

// Render the block children of a list item. `mark` prefixes the item's first
// block only (later blocks indent to `cont`). `blank_sep` inserts a blank line
// between blocks (loose item) versus a single newline (tight item — e.g. a
// paragraph immediately followed by a nested sublist). `outer_first` is the
// item's first-line prefix (marker included); `cont` the continuation prefix.
static void fmt_children(
    const FmtCtx *f, isize parent, Buf *b,
    String outer_first, String outer_cont, String cont, String mark, int blank_sep
) {
    u8 fb[FMT_PFX_MAX];
    int i = 0;
    KIDS(f->da, parent, c) {
        String base = i == 0 ? outer_first : outer_cont;
        String cfirst = fmt_pfx(fb, base, i == 0 ? mark : S(""));
        if (i > 0) {
            buf_byte(b, '\n');                 // close previous block's last line
            if (blank_sep) buf_byte(b, '\n');  // blank line between loose-item blocks
        }
        fmt_block(f, c, b, cfirst, cont);
        i += 1;
    }
}

static void fmt_block(const FmtCtx *f, isize i, Buf *b, String first, String cont) {
    MdNode nd = ND(f->da, i);
    switch (nd.type) {
        case NODE_PARAGRAPH:
            buf_write(b, first);
            { int line_start = 1; fmt_inline_children(f, i, b, cont, &line_start); }
            break;
        case NODE_REF_DEFS: {
            // Each definition on its own line: [id]: url "title". Tight group.
            int k = 0;
            KIDS(f->da, i, c) {
                if (k > 0) buf_byte(b, '\n');
                buf_write(b, k == 0 ? first : cont);
                LinkData ld = node_refdef(f->da, c, f->base, f->len);
                buf_write(b, S("  ["));
                buf_write(b, ld.label); // id
                buf_write(b, S("]: "));
                buf_write(b, ld.url);
                if (ld.title.data) fmt_title(b, ld.title);
                k += 1;
            }
            break;
        }
        case NODE_HEADER:
            buf_write(b, first);
            for (int k = 0; k < nd.level; k += 1) buf_byte(b, '#');
            buf_byte(b, ' ');
            { int line_start = 0; fmt_inline_children(f, i, b, cont, &line_start); }
            break;
        case NODE_HR:
            buf_write(b, first);
            buf_write(b, S("- - -"));
            break;
        case NODE_CODE_BLOCK: {
            // Always 4-space indented -- the output is the Markdown dialect,
            // which has no fenced code, so a CommonMark source's fence and its
            // info string are dropped here. That is the documented lossy
            // direction; see md_render_fmt. The info string is a leading
            // NODE_LABEL child, so content starts at node_link's content_out.
            String indent = S("    ");
            isize content = i + 1;
            node_link(f->da, i, f->base, f->len, &content);
            buf_write(b, first);
            buf_write(b, indent);
            int pending = 0;
            if (nd.skip > content) {
                KIDS_FROM(f->da, i, c, content) {
                    // A JOIN_NL chunk is the newline (blank interior line, or a
                    // missing final one): it has no bytes of its own, so feed
                    // the join straight into the pending-newline counter that
                    // fmt_code_run would otherwise get from a '\n' in the slice.
                    if (ND(f->da, c).level == JOIN_NL) pending += 1;
                    pending = fmt_code_run(b, FTEXT(f, c), cont, indent, pending);
                }
            } else {
                pending = fmt_code_run(b, FTEXT(f, i), cont, indent, pending);
            }
            break;
        }
        case NODE_HTML_SPAN:
        case NODE_HTML_BLOCK: {
            buf_write(b, first);
            if (nd.skip > i + 1) {
                KIDS(f->da, i, c) {
                    String s = FTEXT(f, c);
                    // Last child: its skip closes the parent's subtree too.
                    int last = ND(f->da, c).skip == nd.skip;
                    if (last && s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
                    fmt_raw_wrapped(b, s, cont);
                }
            } else {
                String s = FTEXT(f, i);
                if (s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
                fmt_raw_wrapped(b, s, cont);
            }
            break;
        }
        case NODE_CUSTOM: {
            // Block form: the delimiter lines back, content raw between them.
            // Each content chunk carries its own source '\n', which
            // fmt_raw_wrapped turns into newline + cont -- so the last one
            // leaves the cursor at a line start and '}' lands on its own line.
            // A JOIN_NL chunk is a blank interior line: the join IS the newline.
            buf_write(b, first);
            buf_write(b, S("{\n"));
            buf_write(b, cont);
            KIDS(f->da, i, c) {
                if (ND(f->da, c).level == JOIN_NL) { buf_byte(b, '\n'); buf_write(b, cont); }
                fmt_raw_wrapped(b, FTEXT(f, c), cont);
            }
            buf_byte(b, '}');
            break;
        }
        case NODE_BLOCKQUOTE: {
            u8 fb[FMT_PFX_MAX], cb[FMT_PFX_MAX];
            int k = 0;
            KIDS(f->da, i, c) {
                String base = k == 0 ? first : cont;
                String cfirst = fmt_pfx(fb, base, S("> "));
                // A wrapped paragraph uses bare 2-space lazy continuation; any
                // other block keeps the quote marker on every line so it stays
                // inside the quote on re-parse (lazy continuation is paragraph-only).
                String ccont = ND(f->da, c).type == NODE_PARAGRAPH
                    ? fmt_pfx(cb, cont, S("  "))
                    : fmt_pfx(cb, cont, S("> "));
                if (k > 0) {
                    buf_byte(b, '\n');
                    buf_write(b, cont); buf_byte(b, '>'); buf_byte(b, '\n');
                }
                fmt_block(f, c, b, cfirst, ccont);
                k += 1;
            }
            break;
        }
        case NODE_LIST: {
            // MdDoc packs list flags bit0=ordered, bit1=loose (parser.h).
            u8 cc[FMT_PFX_MAX];
            u8 mb[16];
            String ccont = fmt_pfx(cc, cont, S("    "));
            int loose = (nd.aux & 2) != 0;
            int ordered = (nd.aux & 1) != 0;
            int num = 1;
            int k = 0;
            KIDS(f->da, i, it) {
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
                fmt_children(f, it, b, cfirst, ccont, ccont, S(""), loose);
                k += 1;
            }
            break;
        }
        case NODE_LIST_ITEM:
            // Items are driven by NODE_LIST; if reached directly, treat plainly.
            fmt_children(f, i, b, first, cont, cont, S(""), (nd.aux & 2) != 0);
            break;
        default:
            buf_write(b, first);
            { int line_start = 0; fmt_inline(f, i, b, cont, &line_start); }
            break;
    }
}

isize md_render_fmt(MdDoc *doc, char *output, isize output_len, MdDialect source) {
    (void)source;  // output is always Markdown; `source` documents what that costs
    Buf b = buf_make(output, output_len);
    if (!doc || doc->node_count == 0) return b.overflow ? -1 : b.len;
    if (doc->arena && doc->arena->oom) return -1;

    u8 *scratch_mark = doc->arena ? doc->arena->end : NULL;

    FmtCtx f = {doc, doc->base, doc->len};
    int i = 0;
    KIDS(doc, 0, c) {
        if (i > 0) buf_write(&b, S("\n\n"));
        fmt_block(&f, c, &b, S(""), S(""));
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

#endif // RENDER_C

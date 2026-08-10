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
// already test for -- as does a part whose value spanned a soft-wrap seam and so
// had no single document range (see STR_SLICE_UNREPRESENTABLE in parser.h): an
// unrepresentable label simply fails its lookup and the link renders as literal
// source text.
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
        LinkData ld = node_link(doc, i, doc->base, doc->len, NULL);
        r->id    = ld.label;
        r->url   = ld.url;
        r->title = ld.title;
        *tailp = r; // r->next is already NULL: arena_alloc_tail zeroes
        tailp = &r->next;
    }
    return head;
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
static void href_write_at(Buf *hb, String s, const RenderSrc *src, isize run) {
    if (run >= s.len) { // overwhelmingly the common case
        html_escape(hb, s, src, 1, 1);
        return;
    }
    static const char hex[] = "0123456789ABCDEF";
    html_escape(hb, (String){s.data, run}, src, 1, 1);
    for (isize i = run; i < s.len; i += 1) {
        if (href_is_safe(s.data[i])) continue;
        if (i > run) html_escape(hb, (String){s.data + run, i - run}, src, 1, 1);
        buf_byte(hb, '%');
        buf_byte(hb, (u8)hex[s.data[i] >> 4]);
        buf_byte(hb, (u8)hex[s.data[i] & 15]);
        run = i + 1;
    }
    if (s.len > run) html_escape(hb, (String){s.data + run, s.len - run}, src, 1, 1);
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
        href_write_at(hb, s, src, bad);
        return;
    }
    // Escape-bearing destination: each piece between stripped backslashes is a
    // fresh range, so each does need its own scan.
    isize start = 0;
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] != '\\' || i + 1 >= s.len || !is_escapee(s.data[i + 1])) continue;
        String p = {s.data + start, i - start};
        href_write_at(hb, p, src, href_first_unsafe(p.data, p.len));
        start = ++i;
    }
    String p = {s.data + start, s.len - start};
    href_write_at(hb, p, src, href_first_unsafe(p.data, p.len));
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
// See the item 0 notes in cmark-todo.md before retrying.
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

// A leaf TEXT node is one html_escape, and it is the majority of nodes in prose
// (6087 of 10596 on mobydick-hard) -- handle it here rather than paying
// render_node's prologue, which spills every callee-saved register, per node.
static inline void render_child(const MdDoc *da, isize j, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    MdNode nd = ND(da, j);
    if (nd.type == NODE_TEXT && nd.skip == j + 1) {
        html_escape(hb, node_text(da, j, src->base, src->len), src, mode & MD_HTML_CM, 1);
        return;
    }
    render_node(da, j, hb, mode, src, depth);
}

static void render_children(const MdDoc *da, isize i, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    KIDS(da, i, j) render_child(da, j, hb, mode, src, depth);
}

// A LINK's content children: its link text. `first` is node_link's content_out.
static void render_link_children(const MdDoc *da, isize i, isize first, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    KIDS_FROM(da, i, j, first) render_child(da, j, hb, mode, src, depth);
}

// Emit a run of chunk children (a code span's content, a code block's lines),
// inserting each chunk's join byte before it. See the JOIN_* enum in parser.c:
// the join is how a run reproduces a byte the document does not contain, which
// is what keeps every chunk a verbatim slice. `cm` is the quote flag, not a
// layout switch: code content escapes " under MD_HTML_CM like text does.
static void chunk_run(const MdDoc *da, isize i, Buf *hb, const RenderSrc *src, int cm) {
    KIDS(da, i, j) {
        if (ND(da, j).level == JOIN_SPACE) buf_byte(hb, ' ');
        else if (ND(da, j).level == JOIN_NL) buf_byte(hb, '\n');
        html_escape(hb, node_text(da, j, src->base, src->len), src, cm, 0);
    }
}

// An image's alt text: the concatenation of its chunk children (see the parser's
// set_image_alt). quote=1 because it lands in an attribute.
static void alt_text(const MdDoc *da, isize i, isize first, Buf *hb, const RenderSrc *src, int quote) {
    KIDS_FROM(da, i, j, first) {
        if (ND(da, j).level == JOIN_SPACE) buf_byte(hb, ' ');
        else if (ND(da, j).level == JOIN_NL) buf_byte(hb, '\n');
        html_escape(hb, node_text(da, j, src->base, src->len), src, quote, 1);
    }
}

// A reference link/image whose label has no matching definition is rendered as
// the literal source text: the bracketed text plus the style-specific tail
// ("[id]" for full, "[]" for collapsed, nothing for shortcut).
static void render_ref_literal(const MdDoc *da, isize i, Buf *hb, MdHtmlMode mode, const RenderSrc *src, int depth) {
    isize content = 0;
    LinkData ld = node_link(da, i, src->base, src->len, &content);
    if (ND(da, i).type == NODE_IMAGE) {
        buf_write(hb, S("!["));
        alt_text(da, i, content, hb, src, 0);
    } else {
        buf_byte(hb, '[');
        render_link_children(da, i, content, hb, mode, src, depth);
    }
    buf_byte(hb, ']');
    if (ND(da, i).level == REF_FULL) {
        buf_byte(hb, '[');
        // TODO: quote=0 even under MD_HTML_CM, so a label holding a " escapes
        // differently from the link children just above it, which go through
        // render_child. No spec example reaches it, and the fix has to be mirrored
        // in dom_equiv.mjs's refLiteral, so it is left visible rather than guessed.
        html_escape(hb, ld.label, src, 0, 1);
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
        if (ND(da, j).type != NODE_TEXT || ND(da, j).text_len == 0) continue;
        html_escape(hb, node_text(da, j, src->base, src->len), src, 0, 1);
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
            html_escape(hb, node_text(da, i, src->base, src->len), src, cm, 1);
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
            if (nd.level != REF_INLINE && nd.level != REF_AUTOLINK_EMAIL) {
                // Reference link: resolve the label now. No definition => literal.
                LinkRef *r = src ? lookup_ref(src->refs, ld.label) : NULL;
                if (!r) {
                    render_ref_literal(da, i, hb, mode, src, depth);
                    break;
                }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<a href=\""));
            if (nd.level == REF_AUTOLINK_EMAIL) buf_write(hb, S("mailto:"));
            html_escape_destination(hb, ld.url, src);
            buf_byte(hb, '"');
            if (ld.title.len > 0) {
                buf_write(hb, S(" title=\""));
                html_escape(hb, ld.title, src, 1, 1);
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
                LinkRef *r = src ? lookup_ref(src->refs, ld.label) : NULL;
                if (!r) { render_ref_literal(da, i, hb, mode, src, depth); break; }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<img src=\""));
            html_escape_destination(hb, ld.url, src);
            buf_write(hb, S("\" alt=\""));
            alt_text(da, i, content, hb, src, 1);
            if (ld.title.len > 0) {
                buf_write(hb, S("\" title=\""));
                html_escape(hb, ld.title, src, 1, 1);
            }
            buf_write(hb, S("\" />"));
            break;
        }

        case NODE_HR:
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<hr />"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_CODE_BLOCK:
            // Content is either chunk children (parser) or the node's own slice.
            // Only the open tag is indented: the body is verbatim, so </code></pre>
            // lands wherever the content's last newline left it (column 0).
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<pre><code>"));
            if (nd.skip > i + 1) {
                chunk_run(da, i, hb, src, cm);
            } else {
                html_escape(hb, node_text(da, i, src->base, src->len), src, cm, 0);
            }
            buf_write(hb, S("</code></pre>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_BLOCKQUOTE:
            // The newline after the open tag is unconditional, not left to the
            // first child's blk_cr: NODE_HTML and NODE_CUSTOM emit no leading
            // break (they are block/inline-ambiguous, see NODE_HTML), so a
            // container whose first child is one would otherwise glue it to the
            // tag. A child that does blk_cr finds the newline already there and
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
            buf_write(hb, (nd.aux & 1) ? S("<ol>") : S("<ul>"));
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
            // one, and only in the default convention: there a block writes a
            // *leading* break, so nothing has ended the line yet. Under
            // MD_HTML_CM a block child already wrote its own trailing '\n', and the
            // two nodes that do not -- NODE_HTML and NODE_CUSTOM, which get no cr at
            // all because block and inline are indistinguishable there -- must keep
            // not getting one: a cr here costs `- <div>` (spec 175) its exact match.
            // Either way a tight item's inline content must not gain a newline.
            if (block_child && !cm) blk_cr(hb, cm, depth);
            buf_write(hb, S("</li>"));
            if (cm) buf_byte(hb, '\n');
            break;
        }

        case NODE_HTML:
            // Either one raw input slice (top level) or per-line chunk children
            // (block assembled inside containers).
            // No cr under MD_HTML_CM: NODE_HTML is both the block and the inline
            // raw-HTML node (parser.c parse_html_block / angle_node), and nothing
            // here tells them apart, so a cr would break inline HTML mid-paragraph.
            // Block-level HTML carries its own line structure in the slice anyway.
            if (nd.skip > i + 1) {
                KIDS(da, i, j) buf_write(hb, node_text(da, j, src->base, src->len));
            } else {
                buf_write(hb, node_text(da, i, src->base, src->len));
            }
            break;

        case NODE_LINE_BREAK:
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
            if (ld.title.len > 0) fmt_title(b, ld.title);
            buf_byte(b, ')');
            break;
    }
}

static void fmt_inline(const FmtCtx *f, isize i, Buf *b, String cont, int *line_start) {
    MdNode nd = ND(f->da, i);
    switch (nd.type) {
        case NODE_TEXT:
            // No join handling here: joins only ever sit on the chunk children of
            // a code span or code block, which fmt_code_span and fmt_block's
            // NODE_CODE_BLOCK case consume directly. A join reaching a paragraph's
            // TEXT would be a parser bug, and md_ast_equal compares joins, so the
            // format round-trip check would catch it rather than this hiding it.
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
            // Email autolink: re-emit the source form <email>. ld.url is the
            // exact input slice between the angle brackets (see angle_node),
            // written raw -- routing it through fmt_text would escape bytes
            // like '_' inside the address. Re-parsing yields the identical
            // AST (level REF_AUTOLINK_EMAIL, same url slice content), which
            // the "[text](mailto:...)" shape would not (it reparses as a
            // plain inline link), so this keeps fmt's documented invariant.
            if (nd.level == REF_AUTOLINK_EMAIL) {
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
            // Hard break: two trailing spaces. The following text node begins
            // with the '\n' that fmt_text turns into newline + continuation.
            buf_write(b, S("  "));
            break;
        case NODE_HTML:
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
                LinkData ld = node_link(f->da, c, f->base, f->len, NULL);
                buf_write(b, S("  ["));
                buf_write(b, ld.label); // id
                buf_write(b, S("]: "));
                buf_write(b, ld.url);
                if (ld.title.len > 0) fmt_title(b, ld.title);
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
            // Always 4-space indented. The first line gets `first` + indent;
            // fmt_code_run prefixes later lines with cont + indent and drops the
            // block-terminating newline.
            String indent = S("    ");
            buf_write(b, first);
            buf_write(b, indent);
            int pending = 0;
            if (nd.skip > i + 1) {
                KIDS(f->da, i, c) {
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
        case NODE_HTML: {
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

isize md_render_fmt(MdDoc *doc, char *output, isize output_len) {
    Buf b = buf_make(output, output_len);
    if (!doc || doc->node_count == 0) return b.overflow ? -1 : b.len;
    if (doc->arena && doc->arena->oom) return -1;

    FmtCtx f = {doc, doc->base, doc->len};
    int i = 0;
    KIDS(doc, 0, c) {
        if (i > 0) buf_write(&b, S("\n\n"));
        fmt_block(&f, c, &b, S(""), S(""));
        i += 1;
    }
    buf_byte(&b, '\n'); // final newline
    return b.overflow ? -1 : b.len;
}

#endif // RENDER_C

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
//   - md_render_tgmd  : AST -> Telegram rich-message Markdown
//   - md_flatten_dom  : AST -> preorder SoA columns for the WASM JS-DOM boundary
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

// Link reference definitions live only in the tree, grouped in NODE_REF_DEFS
// blocks (children are NODE_REF_DEF: id in raw_text, url/title in ->link). A
// NODE_REF_DEFS block only ever attaches to a block container (doc, blockquote,
// list, list item) — never inside a paragraph/heading or an inline subtree — so
// the walk descends into block containers only and skips the inline-heavy bulk
// of the tree. Each renderer calls this once and resolves reference links via
// lookup_ref; the parser keeps no table. Prepending in document order puts the
// last definition of a duplicated id at the head, so lookup_ref (first match)
// yields last-definition-wins.
static void collect_refs_walk(Node *n, LinkRef **head, Arena *a) {
    for (Node *c = n->first_child; c; c = c->next_sibling) {
        switch (c->type) {
            case NODE_REF_DEFS:
                for (Node *d = c->first_child; d; d = d->next_sibling) {
                    if (d->type != NODE_REF_DEF) continue;
                    LinkData ld = d->link ? *d->link : (LinkData){0};
                    LinkRef *r = arena_alloc(a, (isize)sizeof(LinkRef));
                    if (!r) return;
                    r->id = d->raw_text;
                    r->url = ld.url;
                    r->title = ld.title;
                    r->next = *head;
                    *head = r;
                }
                break;
            case NODE_BLOCKQUOTE:
            case NODE_LIST:
            case NODE_LIST_ITEM:
                collect_refs_walk(c, head, a); // may hold nested ref-def blocks
                break;
            default:
                break; // paragraphs, headings, code, inlines: no ref defs
        }
    }
}

static LinkRef *collect_refs(Node *doc, Arena *a) {
    LinkRef *head = NULL;
    // No ref defs in the document -> nothing to walk (set at parse time).
    if (doc && a && doc->src && doc->src->has_refs) collect_refs_walk(doc, &head, a);
    return head;
}

// & < > " candidate bitmap over the input, one sweep per document. Escaping is
// the HTML renderer's own peculiarity (a DOM renderer escapes nothing), so the
// build lives here rather than in the scan substrate; the parse arena
// (DocSrc.arena) provides the scratch, and the result is cached for repeat renders.
static const u64 *esc_bitmap_build(const u8 *d, isize n, Arena *a) {
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    u64 *esc = arena_alloc_nozero(a, words * (isize)sizeof(u64));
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
// &, <, >; quote!=0 also escapes " (body text leaves a literal " — it only
// closes an attribute). Input slices jump candidate-to-candidate via the esc
// bitmap (which marks all of & < > "; in text context the " hits are false
// positives, treated as plain); other strings scan word/vector-at-a-time.
// keep_entities leaves complete HTML entities untouched (text/attrs); code
// contexts pass 0.
static void html_escape(Buf *hb, String s, const RenderSrc *src, int quote, int keep_entities) {
    int use_bits = src->esc && s.data >= src->base && s.data + s.len <= src->base + src->len;
    BSTAT(esc_calls, 1); BSTAT(esc_bytes, s.len);
    BSTAT(esc_bitmap, use_bits); BSTAT(esc_short, s.len < 16);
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
        if (c != '&' && c != '<' && c != '>' && !(quote && c == '"')) {
            i += 1;
            continue;
        }
        if (c == '&' && keep_entities && entity_len(s, i)) {
            i++;
            continue;
        } // stays in the run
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
// Percent-encode a backslash-free destination segment, then HTML-escape it.
// Order matters: '"' has to reach the URL as %22, not &quot; (CommonMark).
// Multi-byte UTF-8 encodes a byte at a time, which is what yields %C3%B6 per
// codepoint.
//
// This is unconditional, like the HTML escaping it wraps. Both turn AST content
// into a valid HTML *string*, which is this renderer's job -- there is no
// dialect in which a raw space or quote belongs in an href. Consumers that
// build DOM nodes instead (md_flatten_dom's url column) get the raw slice and
// let the browser normalize.
static void href_write(Buf *hb, String s, const RenderSrc *src) {
    static const char hex[] = "0123456789ABCDEF";
    isize run = href_first_unsafe(s.data, s.len);
    if (run >= s.len) { // overwhelmingly the common case
        html_escape(hb, s, src, 1, 1);
        return;
    }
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
    // Backslash escapes are rare in URLs; SIMD-scan for one and take the single
    // href_write pass when there is none (avoids a second per-byte walk of the
    // whole URL on the common path).
    if (find_any4(s.data, 0, s.len, '\\', '\\', '\\', '\\') >= s.len) {
        href_write(hb, s, src);
        return;
    }
    isize start = 0;
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] != '\\' || i + 1 >= s.len || !is_escapee(s.data[i + 1])) continue;
        href_write(hb, (String){s.data + start, i - start}, src);
        start = ++i;
    }
    href_write(hb, (String){s.data + start, s.len - start}, src);
}

static String destination_unescape(String s, Arena *a) {
    isize i = 0;
    while (i + 1 < s.len && !(s.data[i] == '\\' && is_escapee(s.data[i + 1]))) i += 1;
    if (i + 1 >= s.len) return s;
    u8 *out = arena_alloc_nozero(a, s.len);
    if (!out) return (String){0};
    isize n = 0;
    for (i = 0; i < s.len; i += 1) {
        if (s.data[i] == '\\' && i + 1 < s.len && is_escapee(s.data[i + 1])) i += 1;
        out[n++] = s.data[i];
    }
    return (String){out, n};
}

// MD_HTML_CM's whole convention, in one helper: a newline before a block's open
// tag unless one is already there, and a newline after its close tag. Every
// block therefore self-terminates and no block ever doubles a separator, which
// is what makes tight/loose <li> fall out for free -- a tight item's paragraph
// writes no tags so its text lands right after "<li>", while a block child's
// own leading cr turns "<li>" into "<li>\n".
static void buf_cr(Buf *b) {
    if (b->len > 0 && b->data[b->len - 1] != '\n') buf_byte(b, '\n');
}

static void render_node(Node *node, Buf *hb, MdHtmlMode mode, const RenderSrc *src);

static void render_children(Node *node, Buf *hb, MdHtmlMode mode, const RenderSrc *src) {
    for (Node *child = node->first_child; child; child = child->next_sibling) {
        render_node(child, hb, mode, src);
    }
}

// A reference link/image whose label has no matching definition is rendered as
// the literal source text: the bracketed text plus the style-specific tail
// ("[id]" for full, "[]" for collapsed, nothing for shortcut).
static void render_ref_literal(Node *node, Buf *hb, MdHtmlMode mode, const RenderSrc *src) {
    LinkData ld = node->link ? *node->link : (LinkData){0};
    if (node->type == NODE_IMAGE) {
        buf_write(hb, S("!["));
        html_escape(hb, node->raw_text, src, 0, 1); // alt text
    } else {
        buf_byte(hb, '[');
        render_children(node, hb, mode, src);
    }
    buf_byte(hb, ']');
    if (node->level == REF_FULL) {
        buf_byte(hb, '[');
        html_escape(hb, ld.label, src, 0, 1);
        buf_byte(hb, ']');
    } else if (node->level == REF_COLLAPSED) {
        buf_write(hb, S("[]"));
    }
}

// Plain text of a subtree, escaped, for <title> (tags are not allowed there).
static void title_text(Node *node, Buf *hb, const RenderSrc *src, int *wrote) {
    for (; node; node = node->next_sibling) {
        if (
            node->raw_text.len &&
            (node->type == NODE_TEXT || node->type == NODE_CODE_SPAN)
        ) {
            html_escape(hb, node->raw_text, src, 0, 1);
            *wrote = 1;
        }
        title_text(node->first_child, hb, src, wrote);
    }
}

static void render_node(Node *node, Buf *hb, MdHtmlMode mode, const RenderSrc *src) {
    if (!node) return;

    int cm = mode & MD_HTML_CM;

    switch (node->type) {
        case NODE_DOC: {
            if (!(mode & MD_HTML_FRAGMENT)) {
                // Minimal valid HTML5 document; a non-empty <title> is
                // required, taken from the first top-level header.
                buf_write(hb, S("<!doctype html>\n<html>\n<head><meta charset=\"utf-8\"><title>"));
                Node *h = node->first_child;
                while (h && h->type != NODE_HEADER) h = h->next_sibling;
                int wrote = 0;
                if (h) title_text(h->first_child, hb, src, &wrote);
                if (!wrote) buf_write(hb, S("Document"));
                buf_write(hb, S("</title></head>\n<body>\n"));
            }
            // Top-level blocks are separated by a blank line (Markdown.pl style);
            // under MD_HTML_CM each block self-terminates instead, so no separator.
            // Reference-definition blocks are invisible: skip them entirely so no
            // separator is emitted around them (HTML stays as if they weren't there).
            int first = 1;
            for (Node *child = node->first_child; child; child = child->next_sibling) {
                if (child->type == NODE_REF_DEFS) continue;
                if (!first && !cm) buf_write(hb, S("\n\n"));
                first = 0;
                render_node(child, hb, mode, src);
            }
            if (!(mode & MD_HTML_FRAGMENT)) {
                if (!cm) buf_byte(hb, '\n');
                else buf_cr(hb);
                buf_write(hb, S("</body>\n</html>"));
            }
            break;
        }

        case NODE_PARAGRAPH:
            if (cm) buf_cr(hb);
            buf_write(hb, S("<p>"));
            render_children(node, hb, mode, src);
            buf_write(hb, S("</p>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_HEADER:
            if (cm) buf_cr(hb);
            buf_byte(hb, '<');
            buf_byte(hb, 'h');
            buf_byte(hb, (u8)('0' + node->level));
            buf_byte(hb, '>');
            render_children(node, hb, mode, src);
            buf_byte(hb, '<');
            buf_byte(hb, '/');
            buf_byte(hb, 'h');
            buf_byte(hb, (u8)('0' + node->level));
            buf_byte(hb, '>');
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_TEXT:
            html_escape(hb, node->raw_text, src, 0, 1);
            break;

        case NODE_EMPH:
            buf_write(hb, S("<em>"));
            render_children(node, hb, mode, src);
            buf_write(hb, S("</em>"));
            break;

        case NODE_STRONG:
            buf_write(hb, S("<strong>"));
            render_children(node, hb, mode, src);
            buf_write(hb, S("</strong>"));
            break;

        case NODE_CODE_SPAN:
            buf_write(hb, S("<code>"));
            html_escape(hb, node->raw_text, src, 0, 0);
            buf_write(hb, S("</code>"));
            break;

        case NODE_LINK: {
            LinkData ld = node->link ? *node->link : (LinkData){0};
            // REF_AUTOLINK_EMAIL is not a reference style -- treat it like
            // REF_INLINE for resolution purposes (skip label lookup), but its
            // url is the bare email; the "mailto:" prefix is added below.
            if (node->level != REF_INLINE && node->level != REF_AUTOLINK_EMAIL) {
                // Reference link: resolve the label now. No definition => literal.
                LinkRef *r = src ? lookup_ref(src->refs, ld.label) : NULL;
                if (!r) {
                    render_ref_literal(node, hb, mode, src);
                    break;
                }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<a href=\""));
            if (node->level == REF_AUTOLINK_EMAIL) buf_write(hb, S("mailto:"));
            html_escape_destination(hb, ld.url, src);
            buf_byte(hb, '"');
            if (ld.title.len > 0) {
                buf_write(hb, S(" title=\""));
                html_escape(hb, ld.title, src, 1, 1);
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            render_children(node, hb, mode, src);
            buf_write(hb, S("</a>"));
            break;
        }

        case NODE_IMAGE: {
            LinkData ld = node->link ? *node->link : (LinkData){0};
            if (node->level != REF_INLINE) {
                LinkRef *r = src ? lookup_ref(src->refs, ld.label) : NULL;
                if (!r) { render_ref_literal(node, hb, mode, src); break; }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<img src=\""));
            html_escape_destination(hb, ld.url, src);
            buf_write(hb, S("\" alt=\""));
            html_escape(hb, node->raw_text, src, 1, 1);
            if (ld.title.len > 0) {
                buf_write(hb, S("\" title=\""));
                html_escape(hb, ld.title, src, 1, 1);
            }
            buf_write(hb, S("\" />"));
            break;
        }

        case NODE_HR:
            if (cm) buf_cr(hb);
            buf_write(hb, S("<hr />"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_CODE_BLOCK:
            // Content is either child text slices (parser) or raw_text (custom AST).
            if (cm) buf_cr(hb);
            buf_write(hb, S("<pre><code>"));
            if (node->first_child) {
                for (Node *child = node->first_child; child; child = child->next_sibling) {
                    html_escape(hb, child->raw_text, src, 0, 0);
                }
            } else {
                html_escape(hb, node->raw_text, src, 0, 0);
            }
            buf_write(hb, S("</code></pre>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_BLOCKQUOTE:
            if (cm) buf_cr(hb);
            buf_write(hb, cm ? S("<blockquote>\n") : S("<blockquote>"));
            render_children(node, hb, mode, src);
            if (cm) buf_cr(hb);
            buf_write(hb, S("</blockquote>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_LIST:
            if (cm) buf_cr(hb);
            buf_write(hb, node->list_meta.ordered ? S("<ol>") : S("<ul>"));
            if (cm) buf_byte(hb, '\n');
            render_children(node, hb, mode, src);
            if (cm) buf_cr(hb);
            buf_write(hb, node->list_meta.ordered ? S("</ol>") : S("</ul>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_LIST_ITEM:
            if (cm) buf_cr(hb);
            buf_write(hb, S("<li>"));
            if (node->list_meta.loose) {
                render_children(node, hb, mode, src);
            } else {
                // Tight item: paragraph content renders without <p> tags.
                for (Node *child = node->first_child; child; child = child->next_sibling) {
                    if (child->type == NODE_PARAGRAPH) {
                        render_children(child, hb, mode, src);
                    } else {
                        render_node(child, hb, mode, src);
                    }
                }
            }
            // No cr before </li>: a block child already left a '\n', a tight
            // item's inline content must not gain one.
            buf_write(hb, S("</li>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case NODE_HTML:
            // Either one raw input slice (top level) or per-line child slices
            // (block assembled inside containers).
            // No cr under MD_HTML_CM: NODE_HTML is both the block and the inline
            // raw-HTML node (parser.c parse_html_block / angle_node), and nothing
            // here tells them apart, so a cr would break inline HTML mid-paragraph.
            // Block-level HTML carries its own line structure in the slice anyway.
            if (node->first_child) {
                for (Node *child = node->first_child; child; child = child->next_sibling) {
                    buf_write(hb, child->raw_text);
                }
            } else {
                buf_write(hb, node->raw_text);
            }
            break;

        case NODE_LINE_BREAK:
            buf_write(hb, S("<br />"));
            break;

        case NODE_SPAN:
            render_children(node, hb, mode, src);
            break;

        case NODE_CUSTOM:
            // Custom nodes: for now, just output raw text
            if (node->raw_text.len > 0) {
                buf_write(hb, node->raw_text);
            }
            break;

        case NODE_REF_DEFS:
        case NODE_REF_DEF:
            break; // link reference definitions produce no HTML
    }
}

isize md_render_html(Node *doc, char *output, isize output_len, MdHtmlMode mode) {
    Buf hb = buf_make(output, output_len);
    RenderSrc src = {0};
    if (doc && doc->type == NODE_DOC && doc->src) {
        DocSrc *ds = doc->src;
        if (ds->arena && ds->arena->oom) return -1;
        if (!ds->esc_bits && ds->arena && ds->len) {
            u8 *mark = ds->arena->ptr;
            ds->esc_bits = esc_bitmap_build(ds->base, ds->len, ds->arena);
            if (ds->arena->oom) {
                // The bitmap is only an optimization; render without it when
                // the parse arena has no room for the persistent cache.
                ds->arena->ptr = mark;
                ds->arena->oom = 0;
                ds->esc_bits = NULL;
            }
        }
        // Reference table: derived from the tree and cached on the doc on first
        // render, like esc_bits above. A doc with ref defs renders wrong without
        // it (unresolved links), so a build that cannot fit fails the render
        // (-1) and leaves the arena untouched — rather than emit degraded output
        // or rebuild-and-grow the arena on every repeat render.
        if (ds->has_refs && !ds->refs && ds->arena) {
            u8 *mark = ds->arena->ptr;
            int old_oom = ds->arena->oom;
            ds->refs = collect_refs(doc, ds->arena);
            if (ds->arena->oom) {
                ds->arena->ptr = mark;
                ds->arena->oom = old_oom;
                ds->refs = NULL;
                return -1;
            }
        }
        src.base = ds->base;
        src.len = ds->len;
        src.esc = ds->esc_bits;
        src.refs = ds->refs;
        render_node(doc, &hb, mode, &src);
        return hb.overflow ? -1 : hb.len;
    }
    render_node(doc, &hb, mode, &src);
    return hb.overflow ? -1 : hb.len;
}

// =============================================================================
// SoA flatten for the JS-DOM boundary (WASM mm_parse_dom export).
//
// Preorder columns; skip[i] is one past node i's subtree end, so the tree is
// walkable without sibling pointers: first_child = i+1 iff skip[i] > i+1, and
// the sibling step is j = skip[j]. text/url/title columns hold slice-start
// pointers into linear memory (NULL when absent); on wasm32 each is a 4-byte
// offset JS reads straight as an Int32 index into memory.buffer. JS performs the
// same walk over typed-array views — no per-node struct layout crosses the line.
// =============================================================================

static void dom_emit(MdDom *d, isize *cur, Node *node, LinkRef *refs, Arena *a) {
    isize idx = *cur;
    *cur += 1;
    d->type[idx] = (u8)node->type;
    d->text[idx] = node->raw_text.data;
    d->text_len[idx] = (i32)node->raw_text.len;
    i32 aux = 0;
    if (node->type == NODE_HEADER) {
        aux = node->level;
    } else if (node->type == NODE_LIST || node->type == NODE_LIST_ITEM) {
        aux = (node->list_meta.ordered ? 2 : 0) | (node->list_meta.loose ? 1 : 0);
    }
    d->aux[idx] = aux;
    if ((node->type == NODE_LINK || node->type == NODE_IMAGE) && node->link) {
        LinkData ld = *node->link;
        int unresolved = 0;
        if (node->type == NODE_LINK && node->level == REF_AUTOLINK_EMAIL) {
            // Email autolink: the parser stores the bare email (an input
            // slice, not a copy -- see angle_node). The JS-DOM boundary reads
            // url as a pointer+length into wasm linear memory, so it can't
            // cheaply prepend "mailto:" the way a byte-buffer renderer can;
            // rebuild the "mailto:"+email string here, in this flatten call's
            // own scratch arena `a` (still linear memory JS can address), so
            // the column keeps pointing at real, readable bytes and the JS
            // output is byte-identical to before this change.
            isize m = 7 + ld.url.len;
            u8 *buf = arena_alloc_nozero(a, m);
            if (buf) {
                mem_copy(buf, "mailto:", 7);
                mem_copy(buf + 7, ld.url.data, ld.url.len);
                ld.url = (String){buf, m};
            }
        } else if (node->level != REF_INLINE) {
            // Reference link/image: resolve the label against the collected
            // defs. Unresolved (no matching def) keeps the empty url from the parser.
            LinkRef *r = lookup_ref(refs, ld.label);
            if (r) {
                ld.url = r->url;
                ld.title = r->title;
            } else { unresolved = 1; ld.title = ld.label; }
        }
        if (unresolved) aux |= 0x100 | ((i32)node->level << 9);
        d->aux[idx] = aux;
        ld.url = destination_unescape(ld.url, a);
        if (a->oom) return;
        d->url[idx] = ld.url.data;
        d->url_len[idx] = (i32)ld.url.len;
        d->title[idx] = ld.title.data;
        d->title_len[idx] = (i32)ld.title.len;
    } else {
        d->url[idx] = 0;
        d->url_len[idx] = 0;
        d->title[idx] = 0;
        d->title_len[idx] = 0;
    }
    for (Node *c = node->first_child; c; c = c->next_sibling) {
        if (c->type == NODE_REF_DEFS) continue; // non-visual; excluded from the DOM
        dom_emit(d, cur, c, refs, a);
    }
    d->skip[idx] = (i32)*cur;
}

MdDom *md_flatten_dom(Node *doc, void *scratch, isize scratch_size) {
    Arena *a = arena_init(scratch, scratch_size);
    if (!a || !doc) return NULL;
    isize n = md_node_count(doc);
    MdDom *d = arena_alloc(a, (isize)sizeof(MdDom));
    if (!d) return NULL;
    d->n         = n;
    d->type      = arena_alloc(a, n * (isize)sizeof(u8));
    d->skip      = arena_alloc(a, n * (isize)sizeof(i32));
    d->aux       = arena_alloc(a, n * (isize)sizeof(i32));
    d->text      = arena_alloc(a, n * (isize)sizeof(const u8 *));
    d->text_len  = arena_alloc(a, n * (isize)sizeof(i32));
    d->url       = arena_alloc(a, n * (isize)sizeof(const u8 *));
    d->url_len   = arena_alloc(a, n * (isize)sizeof(i32));
    d->title     = arena_alloc(a, n * (isize)sizeof(const u8 *));
    d->title_len = arena_alloc(a, n * (isize)sizeof(i32));
    if (a->oom) return NULL;
    LinkRef *refs = collect_refs(doc, a); // resolve reference links from the tree
    if (a->oom) return NULL;
    isize cur = 0;
    dom_emit(d, &cur, doc, refs, a);
    if (a->oom) return NULL;
    d->n = cur; // ref-def subtrees are skipped, so the emitted count may be < n
    return d;
}

// =============================================================================
// Index-based AST flatten for a document-store system.
//
// Same preorder/skip[] convention as md_flatten_dom above, but lossless: it
// does not skip NODE_REF_DEFS subtrees and does not resolve reference links
// against collect_refs (that stays a render-time derived lookup — the
// NODE_REF_DEF nodes themselves round-trip here unresolved, exactly as
// parsed). Node16 carries no pointers; text_off is doc_base-relative so the
// resulting DocArena is a pure structural index over the caller's own bytes.
// =============================================================================

// Split-eligible: rendering just concatenates raw content (NODE_TEXT,
// NODE_CODE_BLOCK, NODE_HTML, NODE_CUSTOM), so a run longer than one Node16's
// 16-bit text_len can be represented losslessly as several consecutive
// sibling leaves of the same type/level whose text_off/text_len chunks
// reconstruct the original bytes when concatenated in order. Other raw_text-
// bearing types (NODE_CODE_SPAN, NODE_IMAGE alt, NODE_REF_DEF id) are one
// atomic token, not a concatenable run -- splitting those into siblings would
// change rendered meaning (e.g. two <code> elements instead of one), so they
// are truncated instead (see translate_atomic).
static int is_split_eligible(u8 type) {
    return type == NODE_TEXT || type == NODE_CODE_BLOCK ||
           type == NODE_HTML || type == NODE_CUSTOM;
}

// True iff s is a slice of the document buffer itself (doc_base/doc_len) --
// the common case: the parser is zero-copy except for the arena-copy paths
// CopyMap exists for (resolve_segs' multi-line-graf copy, and the seam
// code-span copy, which CopyMap does not register -- see translate_atomic).
static int is_direct_slice(String s, const u8 *doc_base, isize doc_len) {
    return s.data && s.data >= doc_base && s.data + s.len <= doc_base + doc_len;
}

// The CopyMap (if any, out of doc->src->copies) whose arena copy s falls
// inside, or NULL if s isn't a slice of any registered copy.
static CopyMap *find_copy(String s, CopyMap *copies) {
    for (CopyMap *cm = copies; cm; cm = cm->next) {
        if (s.data >= cm->buf && s.data + s.len <= cm->buf + cm->buf_len) return cm;
    }
    return NULL;
}

// Visitor callback for copymap_visit_runs: called once per doc-coordinate
// run, in order. A run's length is arbitrary here (not yet capped at 65535);
// callers cap/chunk as their use requires (count_run_cb/emit_run_cb split
// further; single_run_cb just wants to know there was exactly one).
typedef void (*RunFn)(void *ctx, u32 off, u32 len);

// Walk a CopyMap's segs to translate [copy_start, copy_end) -- a byte range
// inside the arena copy cm->buf -- into document-coordinate runs. The copy's
// layout is segs[0] bytes, then (if nseg > 1) a '\n' seam byte, segs[1]
// bytes, seam, ... (see resolve_segs). A seam byte between segs[i] and
// segs[i+1] is doc-contiguous with the END of segs[i]'s range: it IS the real
// newline byte at doc offset segs[i].off + segs[i].len -- segs[i] can only be
// a non-final seg of a multi-seg copy if parsing continued past a real '\n'
// there, so that byte is always present in the document (a seg is only ever
// the LAST entry of a graf's Seg run when there's nothing after it to
// continue past, so the "off+len is a real newline" property is never needed
// for it, and never asserted). segs[i+1] then starts at its own, generally
// non-contiguous, document offset (stripped continuation whitespace / a
// blockquote prefix sits in the gap). So a run only ever grows by merging a
// seam onto the seg immediately before it, never across that gap into the
// next seg -- this function performs exactly that merge and calls fn once
// per resulting maximal contiguous run, in document order.
static void copymap_visit_runs(const CopyMap *cm, isize copy_start, isize copy_end,
                                RunFn fn, void *ctx) {
    isize pos = 0;
    u32 pend_off = 0, pend_len = 0;
    int have_pend = 0;
    for (isize i = 0; i < cm->nseg && pos < copy_end; i += 1) {
        Seg sg = cm->segs[i];
        isize seg_cs = pos, seg_ce = pos + sg.len;
        isize a = seg_cs > copy_start ? seg_cs : copy_start;
        isize b = seg_ce < copy_end ? seg_ce : copy_end;
        if (b > a) {
            u32 doc_off = sg.off + (u32)(a - seg_cs);
            u32 doc_len = (u32)(b - a);
            if (have_pend && pend_off + pend_len == doc_off) {
                pend_len += doc_len;
            } else {
                if (have_pend) fn(ctx, pend_off, pend_len);
                pend_off = doc_off; pend_len = doc_len; have_pend = 1;
            }
        }
        pos = seg_ce;
        if (i + 1 < cm->nseg) { // the seam '\n' between this seg and the next
            isize seam_cs = pos, seam_ce = pos + 1;
            isize sa = seam_cs > copy_start ? seam_cs : copy_start;
            isize sb = seam_ce < copy_end ? seam_ce : copy_end;
            if (sb > sa) {
                u32 doc_off = sg.off + sg.len; // the real newline byte, see comment above
                if (have_pend && pend_off + pend_len == doc_off) {
                    pend_len += 1;
                } else {
                    if (have_pend) fn(ctx, pend_off, pend_len);
                    pend_off = doc_off; pend_len = 1; have_pend = 1;
                }
            }
            pos = seam_ce;
        }
    }
    if (have_pend) fn(ctx, pend_off, pend_len);
}

// count_arena_nodes' callback: total Node16 chunks (each <=65535 bytes) a
// doc-coordinate run splits into.
static void count_run_cb(void *ctx, u32 off, u32 len) {
    (void)off;
    isize *chunks = ctx;
    *chunks += (len + 65534) / 65535; // ceil division; always >=1 since len > 0
}

// arena_emit's callback: emit one same-type/level sibling Node16 leaf per
// <=65535-byte chunk of a doc-coordinate run (splitting further if the run
// itself exceeds 65535 -- Phase 2's cap, applied uniformly here whether the
// run came directly from the document or from copy-registry translation).
typedef struct { Node16 *nodes; isize *cur; u8 type; u8 level; } EmitRunCtx;
static void emit_run_cb(void *ctx_, u32 off, u32 len) {
    EmitRunCtx *ctx = ctx_;
    isize remaining = len;
    while (remaining > 0) {
        u16 clen = (u16)(remaining > 65535 ? 65535 : remaining);
        isize i = *ctx->cur;
        *ctx->cur += 1;
        ctx->nodes[i].type = ctx->type;
        ctx->nodes[i].level = ctx->level;
        ctx->nodes[i].aux = 0;
        ctx->nodes[i].text_off = off;
        ctx->nodes[i].text_len = clen;
        ctx->nodes[i]._pad = 0;
        ctx->nodes[i].skip = (i32)*ctx->cur; // each chunk is its own leaf: skip = idx+1
        off += clen;
        remaining -= clen;
    }
}

// translate_atomic's callback: capture the first run and count how many were
// visited -- an atomic field is representable only if there's exactly one.
typedef struct { u32 off; u32 len; int n; } SingleRunCtx;
static void single_run_cb(void *ctx_, u32 off, u32 len) {
    SingleRunCtx *ctx = ctx_;
    if (ctx->n == 0) { ctx->off = off; ctx->len = len; }
    ctx->n += 1;
}

// Translate one atomic (non-split-eligible) String field -- a node's raw_text
// when the type is not split-eligible (NODE_CODE_SPAN, NODE_IMAGE alt,
// NODE_REF_DEF id, or a plain container whose raw_text is {NULL,0}), or a
// LinkData url/title/label -- to a single StrSlice.
//   - NULL/empty -> {0,0} ("absent").
//   - A direct doc slice -> its offset, truncated to 65535 bytes if longer
//     (same accepted-limitation stance as before this change: an atomic
//     field is one token, not a concatenable run, so it's truncated rather
//     than split).
//   - A slice inside a registered CopyMap that collapses to exactly one
//     document-coordinate run (the common case: it didn't itself straddle
//     the whitespace/prefix gap between two lines) -> that run, same
//     truncation stance.
//   - Anything else -- a translation spanning more than one run, or bytes
//     the registry doesn't recognize at all (the seam-normalized code-span
//     buffer `cp` in resolve_tokens, which replaces '\n' with ' ' and so
//     cannot be mapped back to a verbatim document range; the static "\n"
//     literal the block pass hangs on code blocks for blank interior lines /
//     a missing EOF newline; any hand-built AST string) -- is
//     unrepresentable: STR_SLICE_UNREPRESENTABLE (content exists in the
//     tree, but retrieving it verbatim needs a reparse; ast_get_string
//     returns empty for it).
static StrSlice translate_atomic(String s, const u8 *doc_base, isize doc_len, CopyMap *copies) {
    if (!s.data || s.len == 0) return (StrSlice){0, 0};
    if (is_direct_slice(s, doc_base, doc_len)) {
        u32 off = (u32)(s.data - doc_base);
        u16 len = (u16)(s.len > 65535 ? 65535 : s.len);
        return (StrSlice){off, len};
    }
    CopyMap *cm = find_copy(s, copies);
    SingleRunCtx ctx = {0, 0, 0};
    if (cm) copymap_visit_runs(cm, s.data - cm->buf, s.data - cm->buf + s.len, single_run_cb, &ctx);
    if (cm && ctx.n == 1) {
        u16 len = (u16)(ctx.len > 65535 ? 65535 : ctx.len);
        return (StrSlice){ctx.off, len};
    }
    return (StrSlice){STR_SLICE_UNREPRESENTABLE, (u16)(s.len > 65535 ? 65535 : s.len)};
}

// Extra sibling chunks a long split-eligible run will produce, on top of the
// 1 node/subtree-root count md_node_count already includes for it: Phase 2's
// direct-doc-slice >65535-byte split, or (Phase 3.5) a copy-registry
// translation whose seam-merged runs don't collapse to one (see
// copymap_visit_runs). Also accumulates *link_count, the number of LINK/
// IMAGE/REF_DEF nodes carrying a non-NULL ->link (i.e. how many LinkData16
// entries md_flatten_arena needs to allocate), so one recursive walk sizes
// both arrays. Must stay in lockstep with arena_emit's matching branch below
// -- both share is_split_eligible/is_direct_slice/find_copy/
// copymap_visit_runs so the classification can't drift between the two passes.
static isize count_arena_nodes(Node *node, isize *link_count,
                                const u8 *doc_base, isize doc_len, CopyMap *copies) {
    isize n = 1;
    if ((node->type == NODE_LINK || node->type == NODE_IMAGE || node->type == NODE_REF_DEF) &&
        node->link) {
        (*link_count)++;
    }
    // Leaf-invariant guard: real parser output never sets both raw_text and
    // first_child on one node -- e.g. container-form NODE_CODE_BLOCK holds
    // its content in per-line NODE_TEXT children instead, leaving raw_text at
    // {NULL,0} (see arena_emit's comment). md_flatten_arena takes a generic
    // Node*, not necessarily parser output, so !first_child is checked
    // explicitly here rather than assumed; a node that violates it falls
    // through to plain truncation (1 node, no extra chunks) in both this
    // count and arena_emit below, so the two stay consistent either way.
    if (is_split_eligible(node->type) && !node->first_child && node->raw_text.len > 0) {
        String rt = node->raw_text;
        if (is_direct_slice(rt, doc_base, doc_len)) {
            if (rt.len > 65535) {
                isize chunks = (rt.len + 65534) / 65535; // ceil division
                n += chunks - 1; // this node already contributed 1 above
            }
        } else {
            CopyMap *cm = find_copy(rt, copies);
            isize chunks = 0;
            if (cm) copymap_visit_runs(cm, rt.data - cm->buf, rt.data - cm->buf + rt.len, count_run_cb, &chunks);
            n += (cm ? chunks : 1) - 1; // not found in the registry -> 1 sentinel node
        }
    }
    for (Node *c = node->first_child; c; c = c->next_sibling)
        n += count_arena_nodes(c, link_count, doc_base, doc_len, copies);
    return n;
}

static void arena_emit(Node16 *nodes, isize *cur, Node *node,
                        const u8 *doc_base, isize doc_len, CopyMap *copies,
                        LinkData16 *link_data, isize *link_cur) {
    // Long-run split (Phase 2) / copy-registry translation (Phase 3.5): see
    // count_arena_nodes above for the matching sizing pass and the
    // leaf-invariant guard this mirrors. A node that is split-eligible, has
    // no children, and whose content either exceeds one Node16's text_len (a
    // direct doc slice) or needs registry translation is emitted as a chain
    // of same-type/level sibling leaves instead of a single (truncating)
    // entry.
    if (is_split_eligible(node->type) && !node->first_child && node->raw_text.len > 0) {
        String rt = node->raw_text;
        if (is_direct_slice(rt, doc_base, doc_len)) {
            if (rt.len > 65535) {
                isize remaining = rt.len;
                u32 off = (u32)(rt.data - doc_base);
                while (remaining > 0) {
                    u16 chunk_len = (u16)(remaining > 65535 ? 65535 : remaining);
                    isize i = *cur;
                    *cur += 1;
                    nodes[i].type = node->type;
                    nodes[i].level = node->level;
                    nodes[i].aux = 0;
                    nodes[i].text_off = off;
                    nodes[i].text_len = chunk_len;
                    nodes[i]._pad = 0;
                    nodes[i].skip = (i32)*cur; // each chunk is its own leaf: skip = idx+1
                    off += chunk_len;
                    remaining -= chunk_len;
                }
                return; // split-eligible leaves never have children to recurse into
            }
            // else: direct slice, fits in one Node16 -- fall through below.
        } else {
            CopyMap *cm = find_copy(rt, copies);
            if (cm) {
                EmitRunCtx ectx = {nodes, cur, node->type, node->level};
                copymap_visit_runs(cm, rt.data - cm->buf, rt.data - cm->buf + rt.len, emit_run_cb, &ectx);
            } else {
                // Unrepresentable (see translate_atomic): single sentinel leaf.
                isize i = *cur;
                *cur += 1;
                nodes[i].type = node->type;
                nodes[i].level = node->level;
                nodes[i].aux = 0;
                nodes[i].text_off = STR_SLICE_UNREPRESENTABLE;
                nodes[i].text_len = (u16)(rt.len > 65535 ? 65535 : rt.len);
                nodes[i]._pad = 0;
                nodes[i].skip = (i32)*cur;
            }
            return; // split-eligible leaves never have children to recurse into
        }
    }

    isize idx = *cur;
    *cur += 1;
    nodes[idx].type = node->type;
    nodes[idx].level = node->level;
    nodes[idx].aux = 0;
    if (node->type == NODE_LIST || node->type == NODE_LIST_ITEM) {
        // DocArena packs bit0=ordered, bit1=loose here -- the opposite bit
        // order from MdDom's dom_emit, which packs (ordered<<1)|loose. Follow
        // the plan's DocArena layout, not MdDom's.
        nodes[idx].aux = (i16)((node->list_meta.ordered ? 1 : 0) | (node->list_meta.loose ? 2 : 0));
    } else if (node->type == NODE_LINK || node->type == NODE_IMAGE || node->type == NODE_REF_DEF) {
        if (node->link) {
            isize li = *link_cur;
            *link_cur += 1;
            link_data[li].url   = translate_atomic(node->link->url, doc_base, doc_len, copies);
            link_data[li].title = translate_atomic(node->link->title, doc_base, doc_len, copies);
            link_data[li].label = translate_atomic(node->link->label, doc_base, doc_len, copies);
            // aux is i16: cap at 32767 entries so an oversized document
            // degrades gracefully (aux = -1, "no link data") instead of
            // wrapping/corrupting the index. link_data itself still holds
            // the entry -- only the back-reference from the node is dropped.
            nodes[idx].aux = (i16)(li < 32767 ? li : -1);
        } else {
            nodes[idx].aux = -1; // no link data for this node
        }
    }
    // Non-split-eligible raw_text-bearing types (NODE_CODE_SPAN, NODE_IMAGE
    // alt, NODE_REF_DEF id), any split-eligible node that unexpectedly has
    // children (see the guard above), and split-eligible leaves whose
    // content already fits in one Node16 all land here: translate_atomic
    // handles direct/copy-registry/sentinel classification uniformly
    // (truncating rather than splitting -- see its comment).
    StrSlice ts = translate_atomic(node->raw_text, doc_base, doc_len, copies);
    nodes[idx].text_off = ts.off;
    nodes[idx].text_len = ts.len;
    nodes[idx]._pad = 0;
    for (Node *c = node->first_child; c; c = c->next_sibling) {
        arena_emit(nodes, cur, c, doc_base, doc_len, copies, link_data, link_cur);
    }
    nodes[idx].skip = (i32)*cur;
}

DocArena *md_flatten_arena(Node *doc, const u8 *doc_base, isize doc_len, void *scratch, isize scratch_size) {
    Arena *a = arena_init(scratch, scratch_size);
    if (!a || !doc) return NULL;
    // Registry of arena-copied (non-zero-copy) multi-line grafs -- see
    // CopyMap (parser.c) -- hung off the doc's DocSrc. NULL for a hand-built
    // AST (doc->src == NULL, or a root that isn't even NODE_DOC), same as if
    // parsing had produced no copies at all: a string that isn't a direct
    // doc_base/doc_len slice then gets the sentinel (translate_atomic).
    CopyMap *copies = (doc->type == NODE_DOC && doc->src) ? doc->src->copies : NULL;
    isize link_count = 0;
    isize n = count_arena_nodes(doc, &link_count, doc_base, doc_len, copies);
    DocArena *d = arena_alloc(a, (isize)sizeof(DocArena));
    if (!d) return NULL;
    d->nodes = arena_alloc(a, n * (isize)sizeof(Node16));
    d->node_count = n;
    d->link_data = arena_alloc(a, link_count * (isize)sizeof(LinkData16));
    d->link_data_count = link_count;
    if (a->oom) return NULL;
    isize cur = 0;
    isize link_cur = 0;
    arena_emit(d->nodes, &cur, doc, doc_base, doc_len, copies, d->link_data, &link_cur);
    return d;
}

// =============================================================================
// Telegram Markdown Output Mode — re-emit the AST as Telegram rich-message
// Markdown (the string passed verbatim in sendRichMessage's
// rich_message.markdown). Normalizes mixed source syntax to one canonical
// Telegram-accepted form: _em_/*em* -> *em*, __b__/**b** -> **b**, setext
// headers -> atx '#', indented code -> fenced ```. Minimal POC: covers the
// common block/inline nodes mausmark parses. Telegram extensions mausmark can't
// parse yet (==mark==, ||spoiler||, tables, task lists) are simply not produced.
// =============================================================================

// Escape characters that would otherwise start inline markdown syntax. The
// format mode (full=0) escapes the inline-construct starters so a literal that
// was escaped in the source ("\*") does not re-form a construct; the parser's
// escape unsplits to the same literal, and md_ast_equal coalesces adjacent TEXT
// so the extra node boundary the escape introduces does not matter. full=1
// (Telegram) additionally escapes '~' and '|' (Telegram-only syntax).
static void md_escape(Buf *b, String s, int full) {
    isize run = 0, i = 0;
    while (i < s.len) {
        u8 c = s.data[i];
        int esc = c == '\\' || c == '*' || c == '_' || c == '`' || c == '[' ||
                  (full && (c == ']' || c == '~' || c == '|'));
        if (!esc) { i++; continue; }
        if (i > run) buf_write(b, (String){s.data + run, i - run});
        buf_byte(b, '\\');
        buf_byte(b, c);
        i++;
        run = i;
    }
    if (i > run) buf_write(b, (String){s.data + run, i - run});
}

static void tgmd_uint(Buf *b, int v) {
    u8 tmp[12];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v > 0) { tmp[n++] = (u8)('0' + v % 10); v /= 10; }
    while (n > 0) buf_byte(b, tmp[--n]);
}

static void tgmd_destination(Buf *b, String s) {
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] == '\\' && i + 1 < s.len && is_escapee(s.data[i + 1])) i += 1;
        buf_byte(b, s.data[i]);
    }
}

static void tgmd_inline(Node *node, Buf *b, LinkRef *refs);
static void tgmd_block(Node *node, Buf *b, LinkRef *refs);

static void tgmd_inline_children(Node *node, Buf *b, LinkRef *refs) {
    for (Node *c = node->first_child; c; c = c->next_sibling) tgmd_inline(c, b, refs);
}

static void tgmd_inline(Node *node, Buf *b, LinkRef *refs) {
    switch (node->type) {
        case NODE_TEXT:
            md_escape(b, node->raw_text, 1);
            break;
        case NODE_STRONG:
            buf_write(b, S("**"));
            tgmd_inline_children(node, b, refs);
            buf_write(b, S("**"));
            break;
        case NODE_EMPH:
            buf_byte(b, '*');
            tgmd_inline_children(node, b, refs);
            buf_byte(b, '*');
            break;
        case NODE_CODE_SPAN:
            buf_byte(b, '`');
            buf_write(b, node->raw_text);
            buf_byte(b, '`');
            break;
        case NODE_LINK: {
            LinkData ld = node->link ? *node->link : (LinkData){0};
            if (node->level != REF_INLINE && node->level != REF_AUTOLINK_EMAIL) {
                LinkRef *r = lookup_ref(refs, ld.label);
                if (r) { ld.url = r->url; ld.title = r->title; }
            }
            buf_byte(b, '[');
            tgmd_inline_children(node, b, refs);
            buf_write(b, S("]("));
            if (node->level == REF_AUTOLINK_EMAIL) buf_write(b, S("mailto:"));
            tgmd_destination(b, ld.url);
            buf_byte(b, ')');
            break;
        }
        case NODE_IMAGE: {
            LinkData ld = node->link ? *node->link : (LinkData){0};
            if (node->level != REF_INLINE) {
                LinkRef *r = lookup_ref(refs, ld.label);
                if (r) { ld.url = r->url; ld.title = r->title; }
            }
            buf_write(b, S("!["));
            buf_write(b, node->raw_text); // alt
            buf_write(b, S("]("));
            tgmd_destination(b, ld.url);
            buf_byte(b, ')');
            break;
        }
        case NODE_LINE_BREAK:
            buf_byte(b, '\n');
            break;
        case NODE_HTML:
            buf_write(b, node->raw_text); // inline raw HTML passthrough
            break;
        case NODE_SPAN:
        default:
            tgmd_inline_children(node, b, refs);
            break;
    }
}

static void tgmd_block(Node *node, Buf *b, LinkRef *refs) {
    switch (node->type) {
        case NODE_PARAGRAPH:
            tgmd_inline_children(node, b, refs);
            break;
        case NODE_HEADER:
            for (int i = 0; i < node->level; i++) buf_byte(b, '#');
            buf_byte(b, ' ');
            tgmd_inline_children(node, b, refs);
            break;
        case NODE_HR:
            buf_write(b, S("---"));
            break;
        case NODE_BLOCKQUOTE: {
            int first = 1;
            for (Node *c = node->first_child; c; c = c->next_sibling) {
                if (!first) buf_write(b, S("\n>\n"));
                first = 0;
                buf_write(b, S("> "));
                if (c->type == NODE_PARAGRAPH) tgmd_inline_children(c, b, refs);
                else tgmd_inline(c, b, refs);
            }
            break;
        }
        case NODE_LIST: {
            int num = 1, first = 1;
            for (Node *it = node->first_child; it; it = it->next_sibling) {
                if (!first) buf_byte(b, '\n');
                first = 0;
                if (node->list_meta.ordered) {
                    tgmd_uint(b, num++);
                    buf_write(b, S(". "));
                } else {
                    buf_write(b, S("- "));
                }
                int firstc = 1;
                for (Node *c = it->first_child; c; c = c->next_sibling) {
                    if (!firstc) buf_byte(b, ' ');
                    firstc = 0;
                    if (c->type == NODE_PARAGRAPH) tgmd_inline_children(c, b, refs);
                    else tgmd_block(c, b, refs);
                }
            }
            break;
        }
        case NODE_CODE_BLOCK:
            buf_write(b, S("```\n"));
            if (node->first_child) {
                for (Node *c = node->first_child; c; c = c->next_sibling)
                    buf_write(b, c->raw_text); // line slices keep their trailing \n
            } else {
                buf_write(b, node->raw_text);
            }
            if (b->len > 0 && b->data[b->len - 1] != '\n') buf_byte(b, '\n');
            buf_write(b, S("```"));
            break;
        case NODE_HTML:
            if (node->first_child) {
                for (Node *c = node->first_child; c; c = c->next_sibling)
                    buf_write(b, c->raw_text);
            } else {
                buf_write(b, node->raw_text);
            }
            break;
        default:
            tgmd_inline(node, b, refs);
            break;
    }
}

isize md_render_tgmd(Node *doc, char *output, isize output_len) {
    Buf b = buf_make(output, output_len);
    if (doc) {
        Arena *a = doc->src ? doc->src->arena : NULL;
        u8 *mark = a ? a->ptr : NULL;
        int old_oom = a ? a->oom : 0;
        LinkRef *refs = doc->src ? collect_refs(doc, a) : NULL;
        if (a && a->oom) { a->ptr = mark; a->oom = old_oom; return -1; }
        Node *prev = 0;
        for (Node *c = doc->first_child; c; c = c->next_sibling) {
            if (prev) buf_write(&b, S("\n\n"));
            // Telegram collapses a bare blank line, so force a visible gap before
            // a paragraph that follows a heading or another paragraph with <br>.
            if (prev && c->type == NODE_PARAGRAPH &&
                (prev->type == NODE_HEADER || prev->type == NODE_PARAGRAPH)) {
                buf_write(&b, S("<br>\n"));
            }
            tgmd_block(c, &b, refs);
            prev = c;
        }
        if (a) { a->ptr = mark; a->oom = old_oom; }
    }
    return b.overflow ? -1 : b.len;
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

enum { FMT_PFX_MAX = 512 };

// Concatenate two prefix slices into buf (clamped). Returns the joined slice.
static String fmt_pfx(u8 *buf, String a, String b) {
    isize n = 0;
    for (isize i = 0; i < a.len && n < FMT_PFX_MAX; i+= 1) buf[n++] = a.data[i];
    for (isize i = 0; i < b.len && n < FMT_PFX_MAX; i+= 1) buf[n++] = b.data[i];
    return (String){buf, n};
}

// Emit a code span, choosing a backtick fence longer than any internal run and
// padding with a space when the content abuts a backtick (CommonMark).
static void fmt_code_span(Buf *b, String s) {
    int maxrun = 0, cur = 0;
    for (isize i = 0; i < s.len; i+= 1) {
        if (s.data[i] == '`') {
            cur+= 1;
            if (cur > maxrun) maxrun = cur;
        }
        else cur = 0;
    }
    int fence = maxrun + 1;
    int pad = s.len > 0 && (s.data[0] == '`' || s.data[s.len - 1] == '`');
    for (int i = 0; i < fence; i += 1) buf_byte(b, '`');
    if (pad) buf_byte(b, ' ');
    buf_write(b, s);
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
        md_escape(b, s, 0);
        if (s.len > 0) *line_state = 0;
        return;
    }
    if (*line_state == 1) {
        isize period = fmt_ordered_period(s);
        if (period >= 0) {
            md_escape(b, (String){s.data, period}, 0);
            buf_byte(b, '\\');
            md_escape(b, (String){s.data + period, s.len - period}, 0);
            *line_state = 0;
            return;
        }
        if (fmt_needs_block_escape(s)) buf_byte(b, '\\');
    }
    md_escape(b, s, 0);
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

static void fmt_inline(Node *n, Buf *b, String cont, int *line_start);

static void fmt_inline_children(Node *n, Buf *b, String cont, int *line_start) {
    for (Node *c = n->first_child; c; c = c->next_sibling) fmt_inline(c, b, cont, line_start);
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

static void fmt_inline(Node *n, Buf *b, String cont, int *line_start) {
    switch (n->type) {
        case NODE_TEXT:
            fmt_text(b, n->raw_text, cont, line_start);
            break;
        case NODE_STRONG: {
            u8 d = n->level ? (u8)n->level : '*';
            *line_start = 0;
            buf_byte(b, d);
            buf_byte(b, d);
            fmt_inline_children(n, b, cont, line_start);
            buf_byte(b, d);
            buf_byte(b, d);
            break;
        }
        case NODE_EMPH: {
            u8 d = n->level ? (u8)n->level : '*';
            *line_start = 0;
            buf_byte(b, d);
            fmt_inline_children(n, b, cont, line_start);
            buf_byte(b, d);
            break;
        }
        case NODE_CODE_SPAN:
            *line_start = 0;
            fmt_code_span(b, n->raw_text);
            break;
        case NODE_LINK: {
            LinkData ld = n->link ? *n->link : (LinkData){0};
            // Email autolink: re-emit the source form <email>. ld.url is the
            // exact input slice between the angle brackets (see angle_node),
            // written raw -- routing it through fmt_text would escape bytes
            // like '_' inside the address. Re-parsing yields the identical
            // AST (level REF_AUTOLINK_EMAIL, same url slice content), which
            // the "[text](mailto:...)" shape would not (it reparses as a
            // plain inline link), so this keeps fmt's documented invariant.
            if (n->level == REF_AUTOLINK_EMAIL) {
                *line_start = 0;
                buf_byte(b, '<');
                buf_write(b, ld.url);
                buf_byte(b, '>');
                break;
            }
            *line_start = 0;
            buf_byte(b, '[');
            fmt_inline_children(n, b, cont, line_start);
            buf_byte(b, ']');
            fmt_link_tail(b, n->level, ld);
            break;
        }
        case NODE_IMAGE: {
            LinkData ld = n->link ? *n->link : (LinkData){0};
            *line_start = 0;
            buf_write(b, S("!["));
            buf_write(b, n->raw_text); // alt
            buf_byte(b, ']');
            fmt_link_tail(b, n->level, ld);
            break;
        }
        case NODE_LINE_BREAK:
            // Hard break: two trailing spaces. The following text node begins
            // with the '\n' that fmt_text turns into newline + continuation.
            buf_write(b, S("  "));
            break;
        case NODE_HTML:
            *line_start = 0;
            fmt_raw_wrapped(b, n->raw_text, cont);
            break;
        case NODE_SPAN:
        default:
            fmt_inline_children(n, b, cont, line_start);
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

static void fmt_block(Node *n, Buf *b, String first, String cont);

// Render the block children of a list item. `mark` prefixes the item's first
// block only (later blocks indent to `cont`). `blank_sep` inserts a blank line
// between blocks (loose item) versus a single newline (tight item — e.g. a
// paragraph immediately followed by a nested sublist). `outer_first` is the
// item's first-line prefix (marker included); `cont` the continuation prefix.
static void fmt_children(
    Node *parent, Buf *b, String outer_first, String outer_cont, String cont, String mark, int blank_sep
) {
    u8 fb[FMT_PFX_MAX];
    int i = 0;
    for (Node *c = parent->first_child; c; c = c->next_sibling, i += 1) {
        String base = i == 0 ? outer_first : outer_cont;
        String cfirst = fmt_pfx(fb, base, i == 0 ? mark : S(""));
        if (i > 0) {
            buf_byte(b, '\n');                 // close previous block's last line
            if (blank_sep) buf_byte(b, '\n');  // blank line between loose-item blocks
        }
        fmt_block(c, b, cfirst, cont);
    }
}

static void fmt_block(Node *n, Buf *b, String first, String cont) {
    switch (n->type) {
        case NODE_PARAGRAPH:
            buf_write(b, first);
            { int line_start = 1; fmt_inline_children(n, b, cont, &line_start); }
            break;
        case NODE_REF_DEFS: {
            // Each definition on its own line: [id]: url "title". Tight group.
            int i = 0;
            for (Node *c = n->first_child; c; c = c->next_sibling, i += 1) {
                if (i > 0) buf_byte(b, '\n');
                buf_write(b, i == 0 ? first : cont);
                LinkData ld = c->link ? *c->link : (LinkData){0};
                buf_write(b, S("  ["));
                buf_write(b, c->raw_text); // id
                buf_write(b, S("]: "));
                buf_write(b, ld.url);
                if (ld.title.len > 0) fmt_title(b, ld.title);
            }
            break;
        }
        case NODE_HEADER:
            buf_write(b, first);
            for (int i = 0; i < n->level; i += 1) buf_byte(b, '#');
            buf_byte(b, ' ');
            { int line_start = 0; fmt_inline_children(n, b, cont, &line_start); }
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
            if (n->first_child) {
                for (Node *c = n->first_child; c; c = c->next_sibling) {
                    pending = fmt_code_run(b, c->raw_text, cont, indent, pending);
                }
            } else {
                pending = fmt_code_run(b, n->raw_text, cont, indent, pending);
            }
            break;
        }
        case NODE_HTML: {
            buf_write(b, first);
            if (n->first_child) {
                for (Node *c = n->first_child; c; c = c->next_sibling) {
                    String s = c->raw_text;
                    if (c->next_sibling == NULL && s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
                    fmt_raw_wrapped(b, s, cont);
                }
            } else {
                String s = n->raw_text;
                if (s.len > 0 && s.data[s.len - 1] == '\n') s.len -= 1;
                fmt_raw_wrapped(b, s, cont);
            }
            break;
        }
        case NODE_BLOCKQUOTE: {
            u8 fb[FMT_PFX_MAX], cb[FMT_PFX_MAX];
            int i = 0;
            for (Node *c = n->first_child; c; c = c->next_sibling, i += 1) {
                String base = i == 0 ? first : cont;
                String cfirst = fmt_pfx(fb, base, S("> "));
                // A wrapped paragraph uses bare 2-space lazy continuation; any
                // other block keeps the quote marker on every line so it stays
                // inside the quote on re-parse (lazy continuation is paragraph-only).
                String ccont = c->type == NODE_PARAGRAPH
                    ? fmt_pfx(cb, cont, S("  "))
                    : fmt_pfx(cb, cont, S("> "));
                if (i > 0) {
                    buf_byte(b, '\n');
                    buf_write(b, cont); buf_byte(b, '>'); buf_byte(b, '\n');
                }
                fmt_block(c, b, cfirst, ccont);
            }
            break;
        }
        case NODE_LIST: {
            u8 cc[FMT_PFX_MAX];
            u8 mb[16];
            String ccont = fmt_pfx(cc, cont, S("    "));
            int loose = n->list_meta.loose;
            int num = 1;
            int i = 0;
            for (Node *it = n->first_child; it; it = it->next_sibling, i += 1) {
                // Build this item's marker, padded so content starts at column 4
                // with at least one trailing space.
                Buf mk = buf_make(mb, sizeof(mb));
                if (n->list_meta.ordered) {
                    fmt_uint(&mk, num++);
                    buf_byte(&mk, '.');
                } else {
                    buf_byte(&mk, n->level ? (u8)n->level : '-');
                }
                while (mk.len < 4) buf_byte(&mk, ' ');
                if (mk.len > 0 && mb[mk.len - 1] != ' ') buf_byte(&mk, ' ');
                String marker = {mb, mk.len};
                u8 fb[FMT_PFX_MAX];
                String base = i == 0 ? first : cont;
                String cfirst = fmt_pfx(fb, base, marker);
                if (i > 0) {
                    buf_byte(b, '\n');
                    if (loose) { buf_write(b, cont); buf_byte(b, '\n'); }
                }
                // Render the item's block children: marker on the item's first
                // line only, later blocks indent to ccont. Tight items keep their
                // blocks adjacent; loose items separate them with a blank line.
                fmt_children(it, b, cfirst, ccont, ccont, S(""), loose);
            }
            break;
        }
        case NODE_LIST_ITEM:
            // Items are driven by NODE_LIST; if reached directly, treat plainly.
            fmt_children(n, b, first, cont, cont, S(""), n->list_meta.loose);
            break;
        default:
            buf_write(b, first);
            { int line_start = 0; fmt_inline(n, b, cont, &line_start); }
            break;
    }
}

isize md_render_fmt(Node *doc, char *output, isize output_len) {
    Buf b = buf_make(output, output_len);
    if (doc) {
        int i = 0;
        for (Node *c = doc->first_child; c; c = c->next_sibling, i += 1) {
            if (i > 0) buf_write(&b, S("\n\n"));
            fmt_block(c, &b, S(""), S(""));
        }
        buf_byte(&b, '\n'); // final newline
    }
    return b.overflow ? -1 : b.len;
}

#endif // RENDER_C

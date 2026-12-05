// =============================================================================
// HTML rendering over the source-backed flat document.
//
// Unity consumer: included after base.h + parser.h + document.c, without
// requiring parser.c or another renderer. It sees base-layer helpers (Buf,
// String, arena_*, bits_next and the SWAR/NEON scanners).
// No parsing, no platform decisions: every entry point takes a parsed AST and
// writes to a caller buffer. Not side-effect free, though — mm_render_html
// caches the escape bitmap and reference-def list (including reconstructed
// fields) in the document arena's tail. Inline-field reconstructions are
// render-scoped scratch and reclaimed afterward. Failed cache builds roll back;
// successful caches survive even if the output buffer is too small.
//
// Entry point: mm_render_html (AST -> HTML string).
// =============================================================================
#ifndef MM_RENDER_C
#define MM_RENDER_C

// Reference resolution belongs to the renderer. The parser preserves raw
// definitions as nodes and only records whether any were seen.
typedef struct LinkRef {
    String id, url, title;
    struct LinkRef *next;
    u32 folded_hash; // zero until first CommonMark lookup
} LinkRef;

static LinkRef *lookup_ref(LinkRef *head, String id) {
    for (LinkRef *ref = head; ref; ref = ref->next)
        if (str_eq_ascii_ci(ref->id, id)) return ref;
    return NULL;
}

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

// Normalized multiline metadata can live in the arena, outside the input.
// Only source-backed slices have entries in the escape bitmap.
static inline isize esc_offset(String s, const RenderSrc *src) {
    if (!src->esc || s.len > src->len) return -1;
    uintptr_t off = (uintptr_t)s.data - (uintptr_t)src->base;
    return off <= (uintptr_t)(src->len - s.len) ? (isize)off : -1;
}
// Our lookup layouts, generated directly from HTML and Unicode standards.
// These are renderer data: the
// AST keeps entity spellings and reference labels as source slices, and the
// selected output convention decides how to process them.
#include "html_entities.inc"
#include "unicode_fold.inc"

// Collect the document's reference definitions into a lookup list. Definitions
// live only in the tree, as MM_NODE_REF_DEF nodes wherever they were found; over the
// flat array they are picked out by type in one linear scan, which finds the ones
// nested in blockquotes and list items for free. Resolution policy lives here,
// not in the parser: appending keeps the list in document order, so lookup_ref
// (first match) yields first-definition-wins, which is CommonMark's rule.
// Appending rather than making lookup_ref walk to the last match is deliberate --
// that scan is already the hottest thing in render on link-dense input, and
// taking away its early exit would cost every lookup to serve duplicate ids that
// almost never occur.
static LinkRef *collect_refs(MmDoc *doc, Arena *a) {
    LinkRef *head = NULL, **tailp = &head;
    if (!doc || !a || !doc->ref_def_count) return NULL;
    for (isize i = 0; i < doc->node_count; i += 1) {
        if (doc->nodes[i].type != MM_NODE_REF_DEF) continue;
        LinkRef *r = arena_alloc_tail(a, (isize)sizeof(LinkRef));
        if (!r) return NULL;
        LinkData ld = node_refdef(doc, i);
        if (a->oom) return NULL;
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
    u8 encoded[4];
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

static int utf8_encode(u32 cp, u8 out[4]);

static void fold_piece(FoldIter *it, u32 cp, const u8 *raw, int raw_len) {
    if (cp >= 'A' && cp <= 'Z') {
        it->ascii = (u8)(cp + ('a' - 'A'));
        it->piece = &it->ascii;
        it->piece_len = 1;
        it->piece_pos = 0;
        return;
    }
    // ASCII uppercase was handled above; all other ASCII bytes fold to
    // themselves and cannot match the Unicode replacement table.
    if (cp >= 128) {
        u32 folded = unicode_fold_scalar(cp);
        if (folded != cp) {
            it->piece_len = utf8_encode(folded, it->encoded);
            it->piece = it->encoded;
            it->piece_pos = 0;
            return;
        }
        const u8 *expanded = unicode_fold_expansion(cp, &it->piece_len);
        if (expanded) {
            it->piece = expanded;
            it->piece_pos = 0;
            return;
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

static u32 folded_label_hash(String label) {
    FoldIter it = {.s = label};
    u32 hash = 2166136261u;
    for (int c; (c = fold_next(&it)) >= 0;)
        hash = (hash ^ (u32)c) * 16777619u;
    return hash ? hash : 1;
}

static LinkRef *lookup_ref_cm(LinkRef *head, String id) {
    if (!head) return NULL;
    if (!head->next) return str_eq_folded(head->id, id) ? head : NULL;
    u32 hash = folded_label_hash(id);
    for (LinkRef *r = head; r; r = r->next) {
        if (!r->folded_hash) r->folded_hash = folded_label_hash(r->id);
        if (r->folded_hash == hash && str_eq_folded(r->id, id)) return r;
    }
    return NULL;
}

// & < > " candidate bitmap over the input, one sweep per document. Escaping is
// the HTML renderer's own peculiarity (a DOM renderer escapes nothing), so the
// build lives here rather than in the scan substrate; the parse arena
// arena provides the scratch, and the result is cached for repeat renders.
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

// Output convention, deliberately independent of the parser's escape table.
static inline b32 md_html_escapee(u8 c) {
    static const u8 escapee[256] = {
        ['\\'] = 1, ['`'] = 1, ['*'] = 1, ['_'] = 1, ['{'] = 1, ['}'] = 1,
        ['['] = 1, [']'] = 1, ['('] = 1, [')'] = 1, ['#'] = 1, ['+'] = 1,
        ['-'] = 1, ['.'] = 1, ['!'] = 1,
    };
    return escapee[c] != 0;
}

static String named_entity(String name) {
    isize lo = 0, hi = (isize)(sizeof(html_entities) / sizeof(html_entities[0]));
    while (lo < hi) {
        isize mid = lo + (hi - lo) / 2;
        const u8 *text = html_entity_names + html_entities[mid].name;
        isize name_len = html_entities[mid].name_len;
        int cmp = bytes_cmp(name.data, name.len, text, name_len);
        if (cmp < 0) hi = mid;
        else if (cmp > 0) lo = mid + 1;
        else return (String){(u8 *)html_entity_bytes + html_entities[mid].replacement,
                             html_entities[mid].replacement_len};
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
    while (i < s.len && i - first <= HTML_ENTITY_MAX_LENGTH && char_is_alnum(s.data[i])) i += 1;
    if (i >= s.len || s.data[i] != ';') return 0;
    isize name_len = i - first;
    if (name_len < HTML_ENTITY_MIN_LENGTH || name_len > HTML_ENTITY_MAX_LENGTH) return 0;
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
// close them). Text and code contexts pass MM_HTML_COMMONMARK: cmark escapes " there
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
    if (s.len <= 0) return;
    isize base = esc_offset(s, src);
    int use_bits = base >= 0;
    BSTAT(esc_calls, 1); BSTAT(esc_bytes, s.len);
    BSTAT(esc_bitmap, use_bits); BSTAT(esc_short, s.len < 16);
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
        // marks '"' unconditionally; under MM_HTML_COMMONMARK text and code escape it, so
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
    isize base = esc_offset(s, src);
    const u64 *bits = base >= 0 ? src->esc : NULL;
    isize i = bits ? bits_next(bits, base, base + s.len) - base : 0;
    // Both passes use the same bitmap: the prefix needs neither entity
    // decoding nor HTML escaping. For ordinary prose this is the whole slice.
    if (i) buf_write(hb, (String){s.data, i});
    run = i;
    while (i < s.len) {
        isize consumed = 0;
        if (s.data[i] == '&') {
            String replacement = {0};
            u8 numeric[4];
            consumed = cm_entity_decode(s, i, &replacement, numeric);
            if (consumed) {
                html_escape(hb, (String){s.data + run, i - run}, src, quote, 0);
                html_escape(hb, replacement, &generated, quote, 0);
                run = i + consumed;
            }
        }
        i += consumed ? consumed : 1;
        if (bits) i = bits_next(bits, base + i, base + s.len) - base;
    }
    if (run < s.len) html_escape(hb, (String){s.data + run, s.len - run}, src, quote, 0);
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
        if (s.data[i] != '\\' || i + 1 >= s.len || !md_html_escapee(s.data[i + 1])) continue;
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
    // A URI-safe byte can still start an entity or need HTML attribute escaping.
    // Backslashes and double quotes are already excluded by href_first_unsafe.
    if (href_first_unsafe(s.data, s.len) == s.len &&
        find_any4(s.data, 0, s.len, '&', '\'', '&', '\'') == s.len) {
        buf_write(hb, s);
        return;
    }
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

// A source field as an attribute value or text: entities decoded and backslash
// escapes resolved under CommonMark, then HTML-escaped. Used for titles,
// reference labels and info strings alike.
static void html_escape_field(Buf *hb, String s, const RenderSrc *src, int cm) {
    if (!cm) { html_escape(hb, s, src, 1, 1); return; }
    if (find_any4(s.data, 0, s.len, '&', '\\', '&', '\\') == s.len) {
        html_escape(hb, s, src, 1, 0);
        return;
    }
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

// A block's leading break. MM_HTML_COMMONMARK wants the newline alone (one line per
// block, no indent); the default convention adds this block's nesting indent, so
// containers read as indented HTML. Same call in both, which is why indentation
// belongs to a block's own opening rather than to a separator between siblings:
// a child that emits nothing (a nested MM_NODE_REF_DEFS, an empty MM_NODE_CUSTOM)
// leaves no stray indent behind, and no caller needs to track a first child.
//
// Depth counts BLOCKQUOTE/LIST/LIST_ITEM levels only, and only the open tag is
// indented -- never a block's interior. A paragraph's newlines are soft-break
// content and a code block's body is verbatim, so indenting inside either would
// change the text. That is the bug Markdown.pl's blanket s/^/  / has, and the
// reason it needs a <pre> fixup.
//
// Two spaces per level, and the loop is deliberate: skipping the buf_cr at depth 0
// (provably a no-op, the MM_NODE_DOC loop already ended the line) and writing the
// indent as one sliced buf_write both measured *worse* than this on mobydick.md.
// Keep indentation at the block opening, not in a sibling separator.
static void blk_cr(Buf *b, int cm, int depth) {
    buf_cr(b);
    if (!cm) for (int k = 0; k < depth; k += 1) buf_write(b, S("  "));
}

// -----------------------------------------------------------------------------
// The HTML renderer walks the flat index AST (MmDoc/MmNode, parser.h), not the
// pointer tree: `i` is a preorder index, a node's first child is i+1 when
// skip[i] > i+1, and the next sibling is at skip[j]. Text is a document offset
// resolved through mm_slice_text, so a slice costs no dereference and lands
// already in the coordinates the escape bitmap is indexed by.
// -----------------------------------------------------------------------------

// `depth` is the block nesting level, for blk_cr's indent. Inline paths carry it
// through untouched -- an inline node never starts a line, so it never indents.
static void render_node(const MmDoc *da, isize i, Buf *hb, MmHtmlMode mode, const RenderSrc *src, int depth);

// Does a soft line break sit at `next`? The break is the following chunk's
// MM_JOIN_NL, so this is what a consumer reads instead of scanning for a '\n'.
static inline int soft_break_at(const MmDoc *da, isize next, isize end) {
    if (next >= end) return 0;
    MmNode n = ND(da, next);
    return n.type == MM_NODE_TEXT && n.level == MM_JOIN_NL;
}

static void render_child_range(const MmDoc *da, isize first, isize end, Buf *hb,
                               MmHtmlMode mode, const RenderSrc *src, int depth) {
    const int cm = (mode & MM_HTML_COMMONMARK) != 0;
    for (isize j = first; j < end;) {
        MmNode nd = ND(da, j);
        if (nd.type == MM_NODE_TEXT && nd.skip == j + 1) {
            if (nd.level == MM_JOIN_SPACE) buf_byte(hb, ' ');
            else if (nd.level == MM_JOIN_NL) buf_byte(hb, '\n');
            u32 off = nd.text_off;
            isize len = nd.text_len;
            isize next = nd.skip;
            // Extend the run one unit at a time. A unit is a contiguous
            // MM_JOIN_NONE chunk, or a soft break plus the chunk after it,
            // absorbing the document's own '\n' as the gap byte. That second
            // case is what keeps a per-line tree from costing this renderer
            // anything: the paragraph goes back to being one slice and one
            // html_escape call (see the gate below for when it can).
            while (next < end) {
                MmNode more = ND(da, next);
                isize at = next;
                isize gap = 0;
                // A soft break's '\n' is a real document byte sitting exactly
                // at off+len, so the run is source-contiguous across it and can
                // be escaped in one call. Under CommonMark that is only true
                // when the strip has nothing to remove -- otherwise the slice
                // would have to be taken apart again per line, which is what
                // MM_TEXT_NO_WS_NL answers for the whole leaf. Without the fact the
                // CM path escapes line by line: correct, and 34% more calls.
                if (more.type == MM_NODE_TEXT && more.level == MM_JOIN_NL
                    && (!cm || ((nd.aux & more.aux) & MM_TEXT_NO_WS_NL))) {
                    gap = 1;
                } else if (more.level != MM_JOIN_NONE) {
                    // Any other join is a byte the source does not hold, so the
                    // chunk cannot join its predecessor's slice -- image_text has
                    // always tested this. Also stops two zero-length join chunks,
                    // which are contiguous by text_off and would merge away.
                    break;
                }
                if (more.type != MM_NODE_TEXT || more.skip != at + 1) break;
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

static void render_children(const MmDoc *da, isize i, Buf *hb, MmHtmlMode mode, const RenderSrc *src, int depth) {
    render_child_range(da, i + 1, ND(da, i).skip, hb, mode, src, depth);
}

// A LINK's content children: its link text. `first` is node_link's content_out.
// Emit a run of chunk children (a code span's content, a code block's lines),
// inserting each chunk's join byte before it. See the JOIN_* enum in parser.c:
// the join is how a run reproduces a byte the document does not contain, which
// is what keeps every chunk a verbatim slice. `cm` is the quote flag, not a
// layout switch: code content escapes " under MM_HTML_COMMONMARK like text does.
// `first` is where the content children begin: node_link's content_out, so a
// leading field run (a code block's info string) is not emitted as content.
static void chunk_run_from(const MmDoc *da, isize i, isize first, Buf *hb, const RenderSrc *src, int cm) {
    KIDS_FROM(da, i, j, first) {
        if (ND(da, j).level == MM_JOIN_SPACE) buf_byte(hb, ' ');
        else if (ND(da, j).level == MM_JOIN_NL) buf_byte(hb, '\n');
        String text = node_text(da, j);
        // Consecutive code lines often still contain their join in the source.
        // Don't copy through stripped indentation or a normalized line break.
        while (text.len && ND(da, j).skip < j_end) {
            isize next = ND(da, j).skip;
            MmNode n = ND(da, next);
            isize gap = n.level != MM_JOIN_NONE;
            isize at = text.data - da->base + text.len;
            if ((isize)n.text_off != at + gap || (u64)n.text_off + n.text_len > (u64)da->len) break;
            if (gap && da->base[at] != (n.level == MM_JOIN_NL ? '\n' : ' ')) break;
            text.len += gap + n.text_len;
            j = next;
        }
        html_escape(hb, text, src, cm, 0);
    }
}

static void chunk_run(const MmDoc *da, isize i, Buf *hb, const RenderSrc *src, int cm) {
    chunk_run_from(da, i, i + 1, hb, src, cm);
}

// The definition a reference node's label names, by the render dialect's
// matching rule; NULL when there is none. Callers ask only for nodes where
// mm_ref_needs_lookup holds.
static LinkRef *ref_lookup(const RenderSrc *src, String label, int cm) {
    if (!src) return NULL;
    return cm ? lookup_ref_cm(src->refs, label) : lookup_ref(src->refs, label);
}

// An image description is alt text held as chunks and reference boundaries: the literal
// source in Markdown, the text between the markup in CommonMark (the parser
// dropped it). Markdown escapes for the output context only. CommonMark gives
// the chunks the ordinary text rules: TEXT decodes entities, LITERAL_TEXT does
// not. This serves both alt attributes (alt = 1) and the text of unresolved
// references.
static void image_text(const MmDoc *da, isize i, isize first, Buf *hb, const RenderSrc *src, int quote, int cm,
                       int alt) {
    for (isize j = first, end = ND(da, i).skip; j < end;) {
        MmNode nd = ND(da, j);
        if (nd.type == MM_NODE_LINK || nd.type == MM_NODE_IMAGE) {
            isize content = 0;
            LinkData ld = node_link(da, j, &content);
            LinkRef *ref = mm_ref_needs_lookup(nd.level) ? ref_lookup(src, ld.label, cm) : NULL;
            if (!ref) buf_write(hb, nd.type == MM_NODE_IMAGE ? S("![") : S("["));
            image_text(da, j, content, hb, src, quote, cm, alt);
            if (!ref) {
                buf_byte(hb, ']');
                if (nd.level == MM_REF_FULL) {
                    // Only CommonMark descriptions hold reference nodes; the
                    // label decodes like render_ref_literal's.
                    buf_byte(hb, '[');
                    html_escape_field(hb, ld.label, src, 1);
                    buf_byte(hb, ']');
                } else if (nd.level == MM_REF_COLLAPSED) buf_write(hb, S("[]"));
            }
            j = nd.skip;
            continue;
        }
        // CommonMark gives an alt attribute the plain-text rendering of a
        // line break: one space, the line's trailing whitespace dropped
        // (cmark). As the literal text of an unresolved reference it stays.
        int alt_break = cm && alt;
        if (nd.level == MM_JOIN_SPACE || (alt_break && nd.level == MM_JOIN_NL)) buf_byte(hb, ' ');
        else if (nd.level == MM_JOIN_NL) buf_byte(hb, '\n');
        u32 off = nd.text_off;
        isize len = nd.text_len;
        isize next = nd.skip;
        while (next < end) {
            MmNode more = ND(da, next);
            if (more.type != nd.type || more.skip != next + 1
                || more.level != MM_JOIN_NONE
                || (isize)more.text_off != (isize)off + len) break;
            len += more.text_len;
            next = more.skip;
        }
        String text = {0};
        if ((isize)off + len <= src->len)
            text = (String){(u8 *)src->base + off, len};
        // Only a text chunk's level is a join; a link's holds its reference style.
        if (alt_break && next < end && ND(da, next).level == MM_JOIN_NL &&
            (ND(da, next).type == MM_NODE_TEXT || ND(da, next).type == MM_NODE_LITERAL_TEXT))
            while (text.len && (text.data[text.len - 1] == ' ' || text.data[text.len - 1] == '\t')) text.len -= 1;
        if (cm && nd.type == MM_NODE_TEXT) html_escape_cm(hb, text, src, quote);
        else html_escape(hb, text, src, quote, 0);
        j = next;
    }
}

// A reference link/image whose label has no matching definition is rendered as
// the literal source text: the bracketed text plus the style-specific tail
// ("[id]" for full, "[]" for collapsed, nothing for shortcut).
static void render_ref_literal(const MmDoc *da, isize i, Buf *hb, MmHtmlMode mode, const RenderSrc *src, int depth) {
    isize content = 0;
    LinkData ld = node_link(da, i, &content);
    // An unresolved reference is ordinary source text, not an attribute.
    // Image descriptions have flattened content; link labels have inline children.
    int image = ND(da, i).type == MM_NODE_IMAGE;
    buf_write(hb, image ? S("![") : S("["));
    const int cm = (mode & MM_HTML_COMMONMARK) != 0;
    if (image) image_text(da, i, content, hb, src, cm, cm, 0);
    else render_child_range(da, content, ND(da, i).skip, hb, mode, src, depth);
    buf_byte(hb, ']');
    if (ND(da, i).level == MM_REF_FULL) {
        buf_byte(hb, '[');
        // A failed reference's label reverts to ordinary inline content, so its
        // backslash escapes resolve -- `[bar][foo\!]` is `[bar][foo!]` (#545).
        // html_escape_field is that exact transform (entity decode, then drop a
        // backslash before an escapee).
        if (cm) html_escape_field(hb, ld.label, src, 1);
        else html_escape(hb, ld.label, src, 0, 1);
        buf_byte(hb, ']');
    } else if (ND(da, i).level == MM_REF_COLLAPSED) {
        buf_write(hb, S("[]"));
    }
}

// Plain text of a subtree, escaped, for <title> (tags are not allowed there).
// Walks [i, end) in preorder: every TEXT node in the range contributes, which
// covers a code span's chunk children as well. quote=0 unconditionally: <title>
// is an element, not an attribute, and full-document mode is mausmark's own --
// no spec example renders it, so the CM quote convention does not reach here.
static void title_text(const MmDoc *da, isize i, isize end, Buf *hb, const RenderSrc *src, int *wrote) {
    for (isize j = i; j < end; j += 1) {
        u8 type = ND(da, j).type;
        if (type != MM_NODE_TEXT && type != MM_NODE_LITERAL_TEXT) continue;
        // A chunk's join is text too: `a` / `b` titles as "a b", not "ab".
        if (*wrote && ND(da, j).level != MM_JOIN_NONE) buf_byte(hb, ' ');
        if (ND(da, j).text_len == 0) continue;
        html_escape(hb, node_text(da, j), src, 0, type != MM_NODE_LITERAL_TEXT);
        *wrote = 1;
    }
}

// Raw HTML and custom blocks share the same source-backed chunk encoding.
static void render_raw(const MmDoc *doc, isize index, Buf *out) {
    if (ND(doc, index).skip == index + 1) {
        buf_write(out, node_text(doc, index));
        return;
    }
    KIDS(doc, index, child) {
        if (ND(doc, child).level == MM_JOIN_NL) buf_byte(out, '\n');
        // Lines contiguous in the source, LF between them, go out as one write.
        MmSlice run = {ND(doc, child).text_off, ND(doc, child).text_len};
        while (ND(doc, child).skip < child_end) {
            MmNode next = ND(doc, ND(doc, child).skip);
            u32 at = run.off + run.len;
            if (next.level != MM_JOIN_NL || next.text_off != at + 1 || (isize)at >= doc->len ||
                doc->base[at] != '\n') break;
            run.len += 1 + next.text_len;
            child = ND(doc, child).skip;
        }
        buf_write(out, mm_slice_text(doc->base, doc->len, run));
    }
}

static void table_html_alignment(Buf *out, u8 align) {
    if (align == MM_TABLE_ALIGN_LEFT) buf_write(out, S(" align=\"left\""));
    else if (align == MM_TABLE_ALIGN_CENTER) buf_write(out, S(" align=\"center\""));
    else if (align == MM_TABLE_ALIGN_RIGHT) buf_write(out, S(" align=\"right\""));
}

// The preceding table tag already ended its line. Keep the enclosing block
// indent, including on closing tags, without changing root or CM output.
static void table_line(Buf *out, int cm, int depth, String tag) {
    if (!cm) for (int k = 0; k < depth; k++) buf_write(out, S("  "));
    buf_write(out, tag);
}

static void render_node(const MmDoc *da, isize i, Buf *hb, MmHtmlMode mode, const RenderSrc *src, int depth) {
    const int cm = (mode & MM_HTML_COMMONMARK) != 0;
    MmNode nd = ND(da, i);

    switch (nd.type) {
        case MM_NODE_DOC: {
            if (!(mode & MM_HTML_FRAGMENT)) {
                // Minimal valid HTML5 document; a non-empty <title> is
                // required, taken from the first top-level header.
                buf_write(hb, S("<!doctype html>\n<html>\n<head><meta charset=\"utf-8\"><title>"));
                isize h = -1;
                KIDS(da, i, j) { if (ND(da, j).type == MM_NODE_HEADING) { h = j; break; } }
                int wrote = 0;
                if (h >= 0) title_text(da, h + 1, ND(da, h).skip, hb, src, &wrote);
                if (!wrote) buf_write(hb, S("Document"));
                buf_write(hb, S("</title></head>\n<body>\n"));
            }
            // Top-level blocks are separated by a blank line (Markdown.pl style);
            // under MM_HTML_COMMONMARK each block self-terminates instead, so no separator.
            // Reference-definition blocks are invisible: skip them entirely so no
            // separator is emitted around them (HTML stays as if they weren't there).
            int first = 1;
            KIDS(da, i, j) {
                if (ND(da, j).type == MM_NODE_REF_DEFS) continue;
                if (!first && !cm) buf_write(hb, S("\n\n"));
                first = 0;
                render_node(da, j, hb, mode, src, depth);
            }
            if (!(mode & MM_HTML_FRAGMENT)) {
                if (!cm) buf_byte(hb, '\n');
                else buf_cr(hb);
                buf_write(hb, S("</body>\n</html>"));
            }
            break;
        }

        case MM_NODE_PARAGRAPH:
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<p>"));
            render_children(da, i, hb, mode, src, depth);
            buf_write(hb, S("</p>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case MM_NODE_TABLE: {
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<table>\n"));
            isize head = i + 1, end = nd.skip;
            if (head < end) {
                table_line(hb, cm, depth, S("<thead>\n"));
                table_line(hb, cm, depth, S("<tr>\n"));
                KIDS(da, head, cell) {
                    if (hb->overflow) break;
                    table_line(hb, cm, depth, S("<th"));
                    table_html_alignment(hb, ND(da, cell).level);
                    buf_byte(hb, '>');
                    render_children(da, cell, hb, mode, src, depth);
                    buf_write(hb, S("</th>\n"));
                }
                table_line(hb, cm, depth, S("</tr>\n"));
                table_line(hb, cm, depth, S("</thead>\n"));
                isize row = ND(da, head).skip;
                if (row < end) {
                    table_line(hb, cm, depth, S("<tbody>\n"));
                    for (; row < end && !hb->overflow; row = ND(da, row).skip) {
                        table_line(hb, cm, depth, S("<tr>\n"));
                        isize cell = row + 1;
                        KIDS(da, head, column) {
                            if (hb->overflow) break;
                            table_line(hb, cm, depth, S("<td"));
                            table_html_alignment(hb, ND(da, column).level);
                            buf_byte(hb, '>');
                            if (cell < ND(da, row).skip) {
                                render_children(da, cell, hb, mode, src, depth);
                                cell = ND(da, cell).skip;
                            }
                            buf_write(hb, S("</td>\n"));
                        }
                        table_line(hb, cm, depth, S("</tr>\n"));
                    }
                    table_line(hb, cm, depth, S("</tbody>\n"));
                }
            }
            table_line(hb, cm, depth, S("</table>"));
            if (cm) buf_byte(hb, '\n');
            break;
        }

        case MM_NODE_HEADING:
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

        case MM_NODE_LITERAL_TEXT:
            // The escaped '&' is not an entity introducer. A distinct node
            // already stopped the coalescing loop from absorbing its suffix.
            html_escape(hb, node_text(da, i), src, cm, 0);
            break;

        case MM_NODE_EMPH:
            buf_write(hb, S("<em>"));
            render_children(da, i, hb, mode, src, depth);
            buf_write(hb, S("</em>"));
            break;

        case MM_NODE_STRONG:
            buf_write(hb, S("<strong>"));
            render_children(da, i, hb, mode, src, depth);
            buf_write(hb, S("</strong>"));
            break;

        case MM_NODE_CODE_SPAN:
            buf_write(hb, S("<code>"));
            // One <code> over the concatenation of the chunk children (see the
            // parser). Chunking is why they cannot be separate CODE_SPAN
            // siblings: that would emit one element each.
            chunk_run(da, i, hb, src, cm);
            buf_write(hb, S("</code>"));
            break;

        case MM_NODE_LINK: {
            isize content = 0;
            LinkData ld = node_link(da, i, &content);
            // MM_REF_AUTOLINK_EMAIL is not a reference style -- treat it like
            // MM_REF_INLINE for resolution purposes (skip label lookup), but its
            // url is the bare email; the "mailto:" prefix is added below.
            if (mm_ref_needs_lookup(nd.level)) {
                // Reference link: resolve the label now. No definition => literal.
                LinkRef *r = ref_lookup(src, ld.label, cm);
                if (!r) {
                    render_ref_literal(da, i, hb, mode, src, depth);
                    break;
                }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<a href=\""));
            if (nd.level == MM_REF_AUTOLINK_EMAIL) buf_write(hb, S("mailto:"));
            if (cm) html_escape_destination_cm(hb, ld.url, src,
                    nd.level == MM_REF_AUTOLINK_URI || nd.level == MM_REF_AUTOLINK_EMAIL);
            else html_escape_destination(hb, ld.url, src);
            buf_byte(hb, '"');
            // Presence, not length: a zero-length MM_NODE_TITLE means the source
            // wrote `""`, which is title="" and not "no title" (parser.h).
            if (ld.title.data) {
                buf_write(hb, S(" title=\""));
                html_escape_field(hb, ld.title, src, cm);
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            render_child_range(da, content, ND(da, i).skip, hb, mode, src, depth);
            buf_write(hb, S("</a>"));
            break;
        }

        case MM_NODE_IMAGE: {
            isize content = 0;
            LinkData ld = node_link(da, i, &content);
            if (mm_ref_needs_lookup(nd.level)) {
                LinkRef *r = ref_lookup(src, ld.label, cm);
                if (!r) { render_ref_literal(da, i, hb, mode, src, depth); break; }
                ld.url = r->url;
                ld.title = r->title;
            }
            buf_write(hb, S("<img src=\""));
            if (cm) html_escape_destination_cm(hb, ld.url, src, 0); // never an autolink
            else html_escape_destination(hb, ld.url, src);
            buf_write(hb, S("\" alt=\""));
            image_text(da, i, content, hb, src, 1, cm, 1);
            if (ld.title.data) {
                buf_write(hb, S("\" title=\""));
                html_escape_field(hb, ld.title, src, cm);
            }
            buf_write(hb, S("\" />"));
            break;
        }

        case MM_NODE_THEMATIC_BREAK:
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<hr />"));
            if (cm) buf_byte(hb, '\n');
            break;

        case MM_NODE_CODE_BLOCK: {
            // Content is either chunk children (parser) or the node's own slice.
            // Only the open tag is indented: the body is verbatim, so </code></pre>
            // lands wherever the content's last newline left it (column 0).
            //
            // A fenced block's info string is a leading MM_NODE_LABEL child, the
            // same shape link fields use, so node_link reads it and reports
            // where the content starts. Only the first word of it names the
            // class, per CommonMark.
            isize content = i + 1;
            LinkData info = node_link(da, i, &content);
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<pre><code"));
            if (info.label.len) {
                buf_write(hb, S(" class=\"language-"));
                // The first word is taken after entities and escapes resolve,
                // as cmark does: `a&#32;b` names language-a. Decoding (the job
                // html_escape_field does, non-CM branch included) never turns
                // a byte into whitespace by escaping, so cutting the output at
                // its first whitespace byte is that split.
                isize w = hb->len;
                html_escape_field(hb, info.label, src, cm);
                while (w < hb->len && !char_is_space(hb->data[w])) w += 1;
                if (!hb->overflow) hb->len = w;
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            if (nd.skip > content) {
                chunk_run_from(da, i, content, hb, src, cm);
                buf_byte(hb, '\n'); // lines carry no ending; the last one's is implied
            } else if (nd.skip == i + 1) {
                html_escape(hb, node_text(da, i), src, cm, 0);
            }
            buf_write(hb, S("</code></pre>"));
            if (cm) buf_byte(hb, '\n');
            break;
        }

        case MM_NODE_BLOCKQUOTE:
            // The newline after the open tag is unconditional, not left to the
            // first child's blk_cr: raw HTML and MM_NODE_CUSTOM emit no leading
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

        case MM_NODE_LIST:
            // List flags are shared with the formatter and AST consumers.
            blk_cr(hb, cm, depth);
            if (nd.aux & MM_AUX_ORDERED) {
                // `start` is on the node as a digit slice, and only when the
                // parse dialect gave the number meaning -- so this is gated by
                // the slice being there, not by the output convention. cmark
                // omits the attribute for 1 and strips leading zeros, so `003.`
                // is start="3" and `1.` is a bare <ol>.
                String digits = node_text(da, i);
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
            buf_byte(hb, '\n'); // unconditional, same reason as MM_NODE_BLOCKQUOTE
            render_children(da, i, hb, mode, src, depth + 1);
            blk_cr(hb, cm, depth);
            buf_write(hb, (nd.aux & MM_AUX_ORDERED) ? S("</ol>") : S("</ul>"));
            if (cm) buf_byte(hb, '\n');
            break;

        case MM_NODE_LIST_ITEM: {
            blk_cr(hb, cm, depth);
            buf_write(hb, S("<li>"));
            int loose = nd.aux & MM_AUX_LOOSE;
            int block_child = 0; // did a child start its own line? decides </li>
            KIDS(da, i, j) {
                u8 kt = ND(da, j).type;
                if (kt == MM_NODE_REF_DEFS || kt == MM_NODE_REF_DEF) continue; // emits nothing
                if (!loose && kt == MM_NODE_PARAGRAPH) {
                    // Tight item: paragraph content renders without <p> tags.
                    render_children(da, j, hb, mode, src, depth + 1);
                    continue;
                }
                render_node(da, j, hb, mode, src, depth + 1);
                block_child = 1;
            }
            // </li> goes on its own aligned line only when a block child put us on
            // one. Under MM_HTML_COMMONMARK, block children (including HTML_BLOCK) emit
            // their own trailing newline; inline content stays on the <li> line.
            // Either way a tight item's inline content must not gain a newline.
            if (block_child && !cm) blk_cr(hb, cm, depth);
            buf_write(hb, S("</li>"));
            if (cm) buf_byte(hb, '\n');
            break;
        }

        case MM_NODE_HTML_INLINE:
        case MM_NODE_HTML_BLOCK:
            // Either one raw input slice (top level) or per-line chunk children
            // (block assembled inside containers).
            // Only a block gets CommonMark's surrounding line breaks; an inline
            // raw tag inside a paragraph must never acquire them (#175).
            if (cm && nd.type == MM_NODE_HTML_BLOCK) buf_cr(hb);
            if (nd.level == MM_JOIN_NL) buf_byte(hb, '\n'); // a later line of a split tag
            render_raw(da, i, hb);
            if (cm && nd.type == MM_NODE_HTML_BLOCK) buf_cr(hb);
            break;

        case MM_NODE_HARD_BREAK:
            // A two-space break leaves exactly one of its source spaces at the
            // end of the preceding TEXT. Remove that byte only: a backslash
            // break leaves none, and an entity may itself decode to a space.
            if (cm && hb->len > 0 && hb->data[hb->len - 1] == ' ' && i > 0 &&
                ND(da, i - 1).type == MM_NODE_TEXT) {
                String prev = node_text(da, i - 1);
                if (prev.len && prev.data[prev.len - 1] == ' ') hb->len -= 1;
            }
            buf_write(hb, S("<br />"));
            break;

        case MM_NODE_BRACE_SPAN:
            buf_byte(hb, '{');
            render_children(da, i, hb, mode, src, depth);
            buf_byte(hb, '}');
            break;

        case MM_NODE_CUSTOM:
            // Lines carry no ending; the last one's is implied.
            render_raw(da, i, hb);
            if (nd.skip > i + 1) buf_byte(hb, '\n');
            break;

        case MM_NODE_REF_DEFS:
        case MM_NODE_REF_DEF:
            break; // link reference definitions produce no HTML
    }
}

isize mm_render_html(MmDoc *doc, char *output, isize output_len, MmHtmlMode mode) {
    Buf hb = buf_make(output, output_len);
    if (!doc || doc->node_count == 0) return hb.overflow ? -1 : hb.len;
    Arena *a = doc->arena;
    if (a && a->oom) return -1;

    // The reference table is not optional: a document with definitions renders
    // wrong without it (unresolved links), so a build that cannot fit fails the
    // render and leaves the arena untouched, rather than emitting degraded
    // output or rebuilding on every repeat render.
    // Build required state before optional optimizations: the escape bitmap
    // must not consume the only space available for reference resolution.
    if (doc->ref_def_count && !doc->refs) {
        if (!a) return -1;
        u8 *mark = a->end;
        LinkRef *refs = collect_refs(doc, a);
        if (!refs || a->oom) {
            a->end = mark;
            a->oom = 0;
            return -1;
        }
        doc->refs = refs;
    }
    // Optional cache: failure leaves its arena space available for field scratch.
    if (!doc->esc_bits && a && doc->len) {
        u8 *mark = a->end;
        const u64 *esc = esc_bitmap_build(doc->base, doc->len, a);
        if (a->oom) {
            a->end = mark;
            a->oom = 0;
        } else {
            doc->esc_bits = esc;
        }
    }

    RenderSrc src = {doc->base, doc->len, doc->esc_bits, doc->refs};
    // Discontinuous inline fields are reconstructed only for this render. Keep
    // persistent escape/reference caches above, but reclaim all field scratch.
    u8 *scratch_mark = a ? a->end : NULL;
    render_node(doc, 0, &hb, mode, &src, 0);
    int oom = a && a->oom;
    if (a) {
        a->end = scratch_mark;
        a->oom = 0;
    }
    return hb.overflow || oom ? -1 : hb.len;
}


#endif // MM_RENDER_C

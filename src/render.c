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

    switch (node->type) {
        case NODE_DOC: {
            if (mode == MD_HTML_FULL) {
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
            // Top-level blocks are separated by a blank line (Markdown.pl style).
            // Reference-definition blocks are invisible: skip them entirely so no
            // separator is emitted around them (HTML stays as if they weren't there).
            int first = 1;
            for (Node *child = node->first_child; child; child = child->next_sibling) {
                if (child->type == NODE_REF_DEFS) continue;
                if (!first) buf_write(hb, S("\n\n"));
                first = 0;
                render_node(child, hb, mode, src);
            }
            if (mode == MD_HTML_FULL) {
                buf_write(hb, S("\n</body>\n</html>"));
            }
            break;
        }

        case NODE_PARAGRAPH:
            buf_write(hb, S("<p>"));
            render_children(node, hb, mode, src);
            buf_write(hb, S("</p>"));
            break;

        case NODE_HEADER:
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
            if (node->level != REF_INLINE) {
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
            html_escape(hb, ld.url, src, 1, 1);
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
            html_escape(hb, ld.url, src, 1, 1);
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
            buf_write(hb, S("<hr />"));
            break;

        case NODE_CODE_BLOCK:
            // Content is either child text slices (parser) or raw_text (custom AST).
            buf_write(hb, S("<pre><code>"));
            if (node->first_child) {
                for (Node *child = node->first_child; child; child = child->next_sibling) {
                    html_escape(hb, child->raw_text, src, 0, 0);
                }
            } else {
                html_escape(hb, node->raw_text, src, 0, 0);
            }
            buf_write(hb, S("</code></pre>"));
            break;

        case NODE_BLOCKQUOTE:
            buf_write(hb, S("<blockquote>"));
            render_children(node, hb, mode, src);
            buf_write(hb, S("</blockquote>"));
            break;

        case NODE_LIST:
            buf_write(hb, node->list_meta.ordered ? S("<ol>") : S("<ul>"));
            render_children(node, hb, mode, src);
            buf_write(hb, node->list_meta.ordered ? S("</ol>") : S("</ul>"));
            break;

        case NODE_LIST_ITEM:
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
            buf_write(hb, S("</li>"));
            break;

        case NODE_HTML:
            // Either one raw input slice (top level) or per-line child slices
            // (block assembled inside containers).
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
        if (!ds->esc_bits && ds->arena && ds->len) {
            ds->esc_bits = esc_bitmap_build(ds->base, ds->len, ds->arena);
        }
        src.base = ds->base;
        src.len = ds->len;
        src.esc = ds->esc_bits;
        src.refs = collect_refs(doc, ds->arena);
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

static void dom_emit(MdDom *d, isize *cur, Node *node, LinkRef *refs) {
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
        // Reference link/image: resolve the label against the collected defs.
        // Unresolved (no matching def) keeps the empty url from the parser.
        if (node->level != REF_INLINE) {
            LinkRef *r = lookup_ref(refs, ld.label);
            if (r) {
                ld.url = r->url;
                ld.title = r->title;
            }
        }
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
        dom_emit(d, cur, c, refs);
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
    isize cur = 0;
    dom_emit(d, &cur, doc, refs);
    d->n = cur; // ref-def subtrees are skipped, so the emitted count may be < n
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
            if (node->level != REF_INLINE) {
                LinkRef *r = lookup_ref(refs, ld.label);
                if (r) { ld.url = r->url; ld.title = r->title; }
            }
            buf_byte(b, '[');
            tgmd_inline_children(node, b, refs);
            buf_write(b, S("]("));
            buf_write(b, ld.url);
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
            buf_write(b, ld.url);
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
        LinkRef *refs = doc->src ? collect_refs(doc, doc->src->arena) : NULL;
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

// Escaped inline text, translating soft-break '\n' into newline + continuation.
static void fmt_text(Buf *b, String s, String cont) {
    isize start = 0;
    for (isize i = 0; i < s.len; i += 1) {
        if (s.data[i] == '\n') {
            md_escape(b, (String){s.data + start, i - start}, 0);
            buf_byte(b, '\n');
            buf_write(b, cont);
            start = i + 1;
        }
    }
    md_escape(b, (String){s.data + start, s.len - start}, 0);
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

static void fmt_inline(Node *n, Buf *b, String cont);

static void fmt_inline_children(Node *n, Buf *b, String cont) {
    for (Node *c = n->first_child; c; c = c->next_sibling) fmt_inline(c, b, cont);
}

// Emit the part of a link/image after the closing ']' for its reference style:
// inline (url + optional title), full ([id]), collapsed ([]), shortcut (nothing).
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
            if (ld.title.len > 0) {
                buf_write(b, S(" \""));
                buf_write(b, ld.title);
                buf_byte(b, '"');
            }
            buf_byte(b, ')');
            break;
    }
}

static void fmt_inline(Node *n, Buf *b, String cont) {
    switch (n->type) {
        case NODE_TEXT:
            fmt_text(b, n->raw_text, cont);
            break;
        case NODE_STRONG: {
            u8 d = n->level ? (u8)n->level : '*';
            buf_byte(b, d);
            buf_byte(b, d);
            fmt_inline_children(n, b, cont);
            buf_byte(b, d);
            buf_byte(b, d);
            break;
        }
        case NODE_EMPH: {
            u8 d = n->level ? (u8)n->level : '*';
            buf_byte(b, d);
            fmt_inline_children(n, b, cont);
            buf_byte(b, d);
            break;
        }
        case NODE_CODE_SPAN:
            fmt_code_span(b, n->raw_text);
            break;
        case NODE_LINK: {
            LinkData ld = n->link ? *n->link : (LinkData){0};
            buf_byte(b, '[');
            fmt_inline_children(n, b, cont);
            buf_byte(b, ']');
            fmt_link_tail(b, n->level, ld);
            break;
        }
        case NODE_IMAGE: {
            LinkData ld = n->link ? *n->link : (LinkData){0};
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
            fmt_raw_wrapped(b, n->raw_text, cont);
            break;
        case NODE_SPAN:
        default:
            fmt_inline_children(n, b, cont);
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
            fmt_inline_children(n, b, cont);
            break;
        case NODE_REF_DEFS: {
            // Each definition on its own line: [id]: url "title". Tight group.
            int i = 0;
            for (Node *c = n->first_child; c; c = c->next_sibling, i += 1) {
                if (i > 0) buf_byte(b, '\n');
                buf_write(b, i == 0 ? first : cont);
                LinkData ld = c->link ? *c->link : (LinkData){0};
                buf_byte(b, '[');
                buf_write(b, c->raw_text); // id
                buf_write(b, S("]: "));
                buf_write(b, ld.url);
                if (ld.title.len > 0) {
                    buf_write(b, S(" \""));
                    buf_write(b, ld.title);
                    buf_byte(b, '"');
                }
            }
            break;
        }
        case NODE_HEADER:
            buf_write(b, first);
            for (int i = 0; i < n->level; i += 1) buf_byte(b, '#');
            buf_byte(b, ' ');
            fmt_inline_children(n, b, cont);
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
                String cfirst = fmt_pfx(fb, base, S(">   "));
                // A wrapped paragraph uses bare 4-space lazy continuation; any
                // other block keeps the quote marker on every line so it stays
                // inside the quote on re-parse (lazy continuation is paragraph-only).
                String ccont = c->type == NODE_PARAGRAPH
                    ? fmt_pfx(cb, cont, S("    "))
                    : fmt_pfx(cb, cont, S(">   "));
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
            fmt_inline(n, b, cont);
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

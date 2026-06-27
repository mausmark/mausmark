// =============================================================================
// Renderers — output layer over the parser AST.
//
// Amalgamation unit: #included at the end of markdown.c (one TU per binary), so
// it sees the parser's internal types (Node, NodeType, LinkData, DocSrc) and the
// base-layer helpers (Buf, String, arena_*, bits_next, the SWAR/NEON scanners).
// Pure: every entry point takes a parsed AST and writes to a caller buffer; no
// parsing, no platform decisions.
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
} RenderSrc;

// Length of a complete HTML entity starting at s.data[i] == '&', else 0.
// Forms: &name; (1-32 alnum, alpha first), &#1234567; , &#xABCDEF; .
static isize entity_len(String s, isize i) {
    isize j = i + 1;
    if (j < s.len && s.data[j] == '#') {
        j++;
        isize d = 0;
        if (j < s.len && (s.data[j] == 'x' || s.data[j] == 'X')) {
            j++;
            while (j < s.len && d < 6 &&
                   (char_is_digit(s.data[j]) || ((s.data[j] | 0x20) >= 'a' && (s.data[j] | 0x20) <= 'f'))) { j++; d++; }
        } else {
            while (j < s.len && d < 7 && char_is_digit(s.data[j])) { j++; d++; }
        }
        if (d == 0 || j >= s.len || s.data[j] != ';') return 0;
        return j + 1 - i;
    }
    if (j >= s.len || !char_is_alpha(s.data[j])) return 0;
    isize n = 0;
    while (j < s.len && n < 32 && char_is_alnum(s.data[j])) { j++; n++; }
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
    isize base = use_bits ? s.data - src->base : 0;
    isize run = 0, i = 0;
    while (i < s.len) {
        if (use_bits) {
            i = bits_next(src->esc, base + i, base + s.len) - base;
        } else {
#if defined(__aarch64__)
            while (i + 16 <= s.len) {
                uint8x16_t x = vld1q_u8(s.data + i);
                uint8x16_t sp = vorrq_u8(vorrq_u8(vceqq_u8(x, vdupq_n_u8('&')),
                                                  vceqq_u8(x, vdupq_n_u8('<'))),
                                         vorrq_u8(vceqq_u8(x, vdupq_n_u8('>')),
                                                  vceqq_u8(x, vdupq_n_u8('"'))));
                u64 m = neon_nonzero_mask(sp);
                if (m) { i += __builtin_ctzll(m) >> 2; break; }
                i += 16;
            }
#else
            while (i + 8 <= s.len) {
                u64 x = load8(s.data + i);
                u64 m = HASZERO(x ^ BCAST('&')) | HASZERO(x ^ BCAST('<'))
                      | HASZERO(x ^ BCAST('>')) | HASZERO(x ^ BCAST('"'));
                if (m) { i += __builtin_ctzll(m) >> 3; break; }
                i += 8;
            }
#endif
        }
        if (i >= s.len) break;
        u8 c = s.data[i];
        if (c != '&' && c != '<' && c != '>' && !(quote && c == '"')) { i++; continue; }
        if (c == '&' && keep_entities && entity_len(s, i)) { i++; continue; } // stays in the run
        if (i > run) buf_write(hb, (String){s.data + run, i - run});
        switch (c) {
            case '&': buf_write(hb, S("&amp;"));  break;
            case '<': buf_write(hb, S("&lt;"));   break;
            case '>': buf_write(hb, S("&gt;"));   break;
            case '"': buf_write(hb, S("&quot;")); break;
        }
        i++;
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

static void render_node(Node *node, Buf *hb, MdHtmlMode mode, const RenderSrc *src) {
    if (!node) return;

    switch (node->type) {
        case NODE_DOC: {
            if (mode == MD_HTML_FULL) {
                buf_write(hb, S("<html><body>"));
            }
            // Top-level blocks are separated by a blank line (Markdown.pl style).
            int first = 1;
            for (Node *child = node->first_child; child; child = child->next_sibling) {
                if (!first) buf_write(hb, S("\n\n"));
                first = 0;
                render_node(child, hb, mode, src);
            }
            if (mode == MD_HTML_FULL) {
                buf_write(hb, S("</body></html>"));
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
                    if (child->type == NODE_PARAGRAPH) render_children(child, hb, mode, src);
                    else render_node(child, hb, mode, src);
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
    }
}

void md_render_html(Node *doc, char *output, int output_len, MdHtmlMode mode) {
    Buf hb = buf_make(output, output_len);
    RenderSrc src = {0};
    if (doc && doc->type == NODE_DOC && doc->src) {
        src.base = doc->src->base;
        src.len = doc->src->len;
        src.esc = doc->src->esc_bits;
    }
    render_node(doc, &hb, mode, &src);
    if (hb.len < hb.cap) {
        output[hb.len] = '\0';
    }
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

static void dom_emit(MdDom *d, isize *cur, Node *node) {
    isize idx = (*cur)++;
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
        d->url[idx]       = node->link->url.data;
        d->url_len[idx]   = (i32)node->link->url.len;
        d->title[idx]     = node->link->title.data;
        d->title_len[idx] = (i32)node->link->title.len;
    } else {
        d->url[idx] = 0;   d->url_len[idx] = 0;
        d->title[idx] = 0; d->title_len[idx] = 0;
    }
    for (Node *c = node->first_child; c; c = c->next_sibling) dom_emit(d, cur, c);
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
    isize cur = 0;
    dom_emit(d, &cur, doc);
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

// Escape characters that would otherwise start Telegram markdown syntax. Code
// spans / URLs are emitted raw (the caller skips this for those contexts).
static void tgmd_escape(Buf *b, String s) {
    isize run = 0, i = 0;
    while (i < s.len) {
        u8 c = s.data[i];
        if (c != '\\' && c != '*' && c != '_' && c != '`' &&
            c != '[' && c != ']' && c != '~' && c != '|') { i++; continue; }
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

static void tgmd_inline(Node *node, Buf *b);
static void tgmd_block(Node *node, Buf *b);

static void tgmd_inline_children(Node *node, Buf *b) {
    for (Node *c = node->first_child; c; c = c->next_sibling) tgmd_inline(c, b);
}

static void tgmd_inline(Node *node, Buf *b) {
    switch (node->type) {
        case NODE_TEXT:
            tgmd_escape(b, node->raw_text);
            break;
        case NODE_STRONG:
            buf_write(b, S("**"));
            tgmd_inline_children(node, b);
            buf_write(b, S("**"));
            break;
        case NODE_EMPH:
            buf_byte(b, '*');
            tgmd_inline_children(node, b);
            buf_byte(b, '*');
            break;
        case NODE_CODE_SPAN:
            buf_byte(b, '`');
            buf_write(b, node->raw_text);
            buf_byte(b, '`');
            break;
        case NODE_LINK: {
            LinkData ld = node->link ? *node->link : (LinkData){0};
            buf_byte(b, '[');
            tgmd_inline_children(node, b);
            buf_write(b, S("]("));
            buf_write(b, ld.url);
            buf_byte(b, ')');
            break;
        }
        case NODE_IMAGE: {
            LinkData ld = node->link ? *node->link : (LinkData){0};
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
            tgmd_inline_children(node, b);
            break;
    }
}

static void tgmd_block(Node *node, Buf *b) {
    switch (node->type) {
        case NODE_PARAGRAPH:
            tgmd_inline_children(node, b);
            break;
        case NODE_HEADER:
            for (int i = 0; i < node->level; i++) buf_byte(b, '#');
            buf_byte(b, ' ');
            tgmd_inline_children(node, b);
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
                if (c->type == NODE_PARAGRAPH) tgmd_inline_children(c, b);
                else tgmd_inline(c, b);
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
                    if (c->type == NODE_PARAGRAPH) tgmd_inline_children(c, b);
                    else tgmd_block(c, b);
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
            tgmd_inline(node, b);
            break;
    }
}

void md_render_tgmd(Node *doc, char *output, int output_len) {
    Buf b = buf_make(output, output_len);
    if (doc) {
        Node *prev = 0;
        for (Node *c = doc->first_child; c; c = c->next_sibling) {
            if (prev) buf_write(&b, S("\n\n"));
            // Telegram collapses a bare blank line, so force a visible gap before
            // a paragraph that follows a heading or another paragraph with <br>.
            if (prev && c->type == NODE_PARAGRAPH &&
                (prev->type == NODE_HEADER || prev->type == NODE_PARAGRAPH)) {
                buf_write(&b, S("<br>\n"));
            }
            tgmd_block(c, &b);
            prev = c;
        }
    }
    if (b.len < b.cap) output[b.len] = '\0';
}

#endif // RENDER_C

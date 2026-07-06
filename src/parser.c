// =============================================================================
// Markdown Parser (single-pass) — builds the AST from lex's token stream.
//
// Consumes lexer.c's flat {off,len,kind} token stream directly and emits the
// Node AST that render.c and the test suite expect. Replaced the previous
// two-phase lexer/parser pipeline at the 2026-07-02 cutover.
//
// Amalgamation unit: #included into a platform root (mausmark.c / test.c /
// bench.c) after base.h + lexer.c + parser.h, forming one TU per binary.
// =============================================================================
#ifndef PARSER_C
#define PARSER_C

// -----------------------------------------------------------------------------
// AST types — the stable contract shared with render.c and the tests.
// -----------------------------------------------------------------------------

// Link reference definitions ([id]: url "title").
typedef struct LinkRef {
    String id;
    String url;
    String title;
    struct LinkRef *next;
} LinkRef;

typedef enum {
    NODE_DOC,
    NODE_PARAGRAPH,
    NODE_HEADER,
    NODE_BLOCKQUOTE,
    NODE_LIST,
    NODE_LIST_ITEM,
    NODE_CODE_BLOCK,
    NODE_HR,
    NODE_TEXT,
    NODE_EMPH,
    NODE_STRONG,
    NODE_CODE_SPAN,
    NODE_LINK,
    NODE_IMAGE,
    NODE_HTML,
    NODE_LINE_BREAK,
    NODE_SPAN,   // inline container: renders children with no wrapping tag
    NODE_CUSTOM,
    NODE_REF_DEFS, // block of one or more link reference definitions (not rendered)
    NODE_REF_DEF,  // one "[id]: url \"title\"" definition (id in raw_text)
} NodeType;

typedef struct {
    String url;
    String title;
    String label;           // reference id for a full reference link; else empty
} LinkData;                 // NODE_LINK, NODE_IMAGE, NODE_REF_DEF

// Reference style of a LINK/IMAGE, stored in the node's `level` field.
enum { REF_INLINE = 0, REF_FULL = 1, REF_COLLAPSED = 2, REF_SHORTCUT = 3 };

typedef struct {
    const u8 *base;         // input extent the AST slices point into
    isize len;
    const u64 *esc_bits;    // escape-candidate bitmap (NULL until a renderer builds it)
    int has_refs;           // >=1 link reference definition present; else skip collect_refs
    Arena *arena;           // parse arena; renderer scratch (esc_bits build)
} DocSrc;                   // NODE_DOC: render fast-path context

struct Node {
    u8 type;                // NodeType
    u8 level;               // header 1-6 | emph/strong delim char | REF_* | list bullet
    String raw_text;        // TEXT, CODE_SPAN, IMAGE alt, NODE_HTML slice, CUSTOM
    struct Node *first_child;
    struct Node *next_sibling;
    union {
        LinkData *link;     // NODE_LINK, NODE_IMAGE
        DocSrc   *src;      // NODE_DOC
        struct {
            int ordered;
            int loose;      // blank-separated items: <p>-wrap item content
        } list_meta;        // NODE_LIST, NODE_LIST_ITEM
    };
};

// -----------------------------------------------------------------------------
// AST helpers (lexer-agnostic; duplicated from parser.c).
// -----------------------------------------------------------------------------
static Node *node_create(Arena *a, NodeType type) {
    Node *n = arena_alloc(a, sizeof(Node));
    if (!n) return NULL;
    n->type = (u8)type;
    return n;
}

static Node *node_link_child(Node *parent, Node **tailp, Node *child) {
    if (!parent || !child) return *tailp;
    if (*tailp) {
        (*tailp)->next_sibling = child;
    } else {
        parent->first_child = child;
    }
    return *tailp = child;
}

static Node *node_create_text(Arena *a, String text) {
    Node *n = node_create(a, NODE_TEXT);
    if (n) n->raw_text = text;
    return n;
}

static LinkData *node_link_data(Arena *a, Node *n) {
    LinkData *ld = arena_alloc(a, sizeof(LinkData));
    n->link = ld;
    return ld;
}

static int ascii_lower(u8 c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int str_eq_ci(String a, String b) {
    if (a.len != b.len) return 0;
    for (isize i = 0; i < a.len; i += 1) {
        if (ascii_lower(a.data[i]) != ascii_lower(b.data[i])) return 0;
    }
    return 1;
}

// Resolve a reference id against a definition list (case-insensitive). The list
// is built render-side from the tree (render.c collect_refs); the parser keeps
// no table.
static LinkRef *lookup_ref(LinkRef *head, String id) {
    for (LinkRef *r = head; r; r = r->next) {
        if (str_eq_ci(r->id, id)) return r;
    }
    return NULL;
}

// -----------------------------------------------------------------------------
// AST-only public API (lexer-agnostic; duplicated from parser.c).
// -----------------------------------------------------------------------------
isize md_node_size(void) { return (isize)sizeof(Node); }

isize md_node_count(Node *doc) {
    if (!doc) return 0;
    isize n = 1;
    for (Node *c = doc->first_child; c; c = c->next_sibling) n += md_node_count(c);
    return n;
}

static int str_bytes_eq(String a, String b) {
    if (a.len != b.len) return 0;
    for (isize i = 0; i < a.len; i += 1) if (a.data[i] != b.data[i]) return 0;
    return 1;
}

typedef struct { Node *cur; Node *ret[16]; int rsp; } ChildIter;

static void it_init(ChildIter *it, Node *first) {
    it->cur = first;
    it->rsp = 0;
}

static Node *it_next(ChildIter *it) {
    for (;;) {
        if (!it->cur) {
            if (it->rsp == 0) return NULL;
            it->cur = it->ret[--it->rsp];
            continue;
        }
        Node *n = it->cur;
        it->cur = n->next_sibling;
        if (n->type == NODE_SPAN) {
            if (n->first_child && it->rsp < 16) {
                it->ret[it->rsp++] = it->cur;
                it->cur = n->first_child;
            }
            continue;
        }
        return n;
    }
}

static int text_run_eq(ChildIter *ia_it, Node **na, ChildIter *ib_it, Node **nb) {
    Node *a = *na;
    Node *b = *nb;
    isize ia = 0;
    isize ib = 0;
    for (;;) {
        while (a && a->type == NODE_TEXT && ia >= a->raw_text.len) {
            a = it_next(ia_it);
            ia = 0;
        }
        while (b && b->type == NODE_TEXT && ib >= b->raw_text.len) {
            b = it_next(ib_it);
            ib = 0;
        }
        int ina = a && a->type == NODE_TEXT && ia < a->raw_text.len;
        int inb = b && b->type == NODE_TEXT && ib < b->raw_text.len;
        if (!ina && !inb) break;
        if (!ina || !inb || a->raw_text.data[ia] != b->raw_text.data[ib]) {
            *na = a;
            *nb = b;
            return 0;
        }
        ia += 1;
        ib += 1;
    }
    *na = a;
    *nb = b;
    return 1;
}

int md_ast_equal(Node *a, Node *b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    if (a->type != b->type) return 0;
    if (a->level != b->level) return 0;
    if (!str_bytes_eq(a->raw_text, b->raw_text)) return 0;
    switch (a->type) {
        case NODE_LINK:
        case NODE_IMAGE:
        case NODE_REF_DEF: {
            LinkData *la = a->link, *lb = b->link;
            String ua = la ? la->url : (String){0}, ub = lb ? lb->url : (String){0};
            String ta = la ? la->title : (String){0}, tb = lb ? lb->title : (String){0};
            String na = la ? la->label : (String){0}, nb = lb ? lb->label : (String){0};
            if (!str_bytes_eq(ua, ub) || !str_bytes_eq(ta, tb) || !str_bytes_eq(na, nb)) return 0;
            break;
        }
        case NODE_LIST:
            if (a->list_meta.ordered != b->list_meta.ordered) return 0;
            if (a->list_meta.loose != b->list_meta.loose) return 0;
            break;
        case NODE_LIST_ITEM:
            if (a->list_meta.loose != b->list_meta.loose) return 0;
            break;
        default:
            break;
    }
    ChildIter ita;
    ChildIter itb;
    it_init(&ita, a->first_child);
    it_init(&itb, b->first_child);
    Node *ca = it_next(&ita);
    Node *cb = it_next(&itb);
    while (ca && cb) {
        if (ca->type == NODE_TEXT && cb->type == NODE_TEXT) {
            if (!text_run_eq(&ita, &ca, &itb, &cb)) return 0;
            continue;
        }
        if (!md_ast_equal(ca, cb)) return 0;
        ca = it_next(&ita);
        cb = it_next(&itb);
    }
    return ca == NULL && cb == NULL;
}

void md_free(Node *doc) {
    // Arena-allocated: nothing to free. Kept for API stability.
    (void)doc;
}

// =============================================================================
// New parser: lex token stream -> AST.
//
// Block structure and iteration are token-driven: lines are delimited by
// TOKF_AT_LINE_START, container prefixes arrive pre-matched as TOK_QUOTE /
// TOK_ITEM_CONT, code/HTML lines arrive as mode tokens. Inline content is
// resolved from the SAME tokens (no re-lex): a paragraph's lines are assembled
// into a graf (multi-line grafs are copied+normalized into the arena and the
// tokens rebased onto the copy) and a ported resolve_inline delimiter stack
// walks them. Raw input bytes are read only for content extraction inside
// token-delimited spans (link urls/titles, refdefs, setext char check) — the
// same boundary the production token parser draws.
// =============================================================================
typedef struct {
    Arena *arena;
    String input;
    int pos;          // raw cursor for the refdef / HTML-block bridges only
    TokenStream ts;   // lex output: flat {off,len,kind,flags}
    int has_refs;     // set when a link reference definition is parsed
} Parser;

// -----------------------------------------------------------------------------
// Raw-line helpers.
// -----------------------------------------------------------------------------
static String read_line(Parser *p) {
    int start = p->pos;
    p->pos = (int)scan_newline(p->input.data, start, p->input.len);
    int len = p->pos - start;
    if (p->pos < p->input.len) p->pos += 1; // consume '\n'
    return (String){p->input.data + start, len};
}

static String peek_line(Parser *p) {
    int start = p->pos;
    int end = (int)scan_newline(p->input.data, start, p->input.len);
    return (String){p->input.data + start, end - start};
}

static int is_blank(String s) {
    for (isize i = 0; i < s.len; i += 1) if (!char_is_space(s.data[i])) return 0;
    return 1;
}

// Setext underline (ported from parser.c parser_is_setext_underline): a line
// of >= 3 identical '='/'-' and nothing else. 1 for h1, 2 for h2, 0 otherwise.
static int setext_underline(String line) {
    if (line.len < 3) return 0;
    u8 c = line.data[0];
    if (c != '=' && c != '-') return 0;
    for (int i = 1; i < line.len; i += 1) {
        if (line.data[i] != c) return 0;
    }
    return c == '=' ? 1 : 2;
}

// A line that is nothing but a closed quoted/paren title (any leading ws):
// the optional continuation line of a link definition. (Ported from parser.c.)
static int parse_title_line(String line, String *title) {
    int i = 0;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    if (i >= line.len) return 0;
    u8 q = line.data[i];
    if (q != '"' && q != '\'' && q != '(') return 0;
    u8 close = q == '(' ? ')' : q;
    i += 1;
    int ts = i;
    while (i < line.len && line.data[i] != close) i += 1;
    if (i >= line.len) return 0;
    *title = str_slice(line, ts, i - ts);
    i += 1;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    return i >= line.len;
}

// Parse "[id]: url \"title\"" (id up to 3 spaces indent). Returns 1 on match.
// The title may instead sit alone on `next`; *used_next reports that.
// (Ported from parser.c.)
static int parse_link_def(String line, String next, String *id, String *url,
                          String *title, int *used_next) {
    *used_next = 0;
    int i = 0;
    while (i < line.len && line.data[i] == ' ') i += 1;
    if (i > 3) return 0; // 4+ spaces is an indented code block, not a definition
    if (i >= line.len || line.data[i] != '[') return 0;
    i += 1;
    int id_start = i;
    while (i < line.len && line.data[i] != ']') i += 1;
    if (i >= line.len) return 0;
    *id = str_slice(line, id_start, i - id_start);
    i += 1; // ]
    if (i >= line.len || line.data[i] != ':') return 0;
    i += 1; // :
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;

    int url_start;
    int url_end;
    if (i < line.len && line.data[i] == '<') {
        i += 1;
        url_start = i;
        while (i < line.len && line.data[i] != '>') i += 1;
        url_end = i;
        if (i < line.len) i += 1;
    } else {
        url_start = i;
        while (i < line.len && line.data[i] != ' ' && line.data[i] != '\t') i += 1;
        url_end = i;
    }
    if (url_end == url_start) return 0; // empty url => not a definition
    *url = str_slice(line, url_start, url_end - url_start);

    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    *title = (String){0};
    if (i >= line.len) {
        // Bare url: the title may follow alone on the next line.
        if (parse_title_line(next, title)) *used_next = 1;
        return 1;
    }
    if (i < line.len) {
        // Anything after the url must be a properly closed title; otherwise the
        // line is prose that merely looks like a definition.
        u8 q = line.data[i];
        if (q != '"' && q != '\'' && q != '(') return 0;
        u8 close = q == '(' ? ')' : q;
        i += 1;
        int ts = i;
        while (i < line.len && line.data[i] != close) i += 1;
        if (i >= line.len) return 0; // unterminated title
        *title = str_slice(line, ts, i - ts);
        i += 1;
        while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
        if (i < line.len) return 0; // trailing garbage
    }
    return 1;
}

// -----------------------------------------------------------------------------
// HTML block body scan (raw bridge; the ENTRY decision is lex's TOK_HTML_LINE —
// this only finds where the block ends, spanning interior blanks for named tags).
// -----------------------------------------------------------------------------

static int close_tag_at(String line, int i, String name) {
    if (i + 2 + (int)name.len >= line.len + 1) return 0;
    if (line.data[i] != '<' || line.data[i + 1] != '/') return 0;
    int j = i + 2;
    int k = 0;
    while (
        j < line.len && k < name.len && ascii_lower(line.data[j]) == ascii_lower(name.data[k])
    ) {
        j += 1;
        k += 1;
    }
    return k == name.len && j < line.len && line.data[j] == '>';
}

static int line_has_close_tag(String line, String name, int anywhere) {
    if (!anywhere) {
        int i = 0;
        while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
        return close_tag_at(line, i, name);
    }
    for (int i = 0; i + 2 + (int)name.len < line.len + 1; i += 1) {
        if (close_tag_at(line, i, name)) return 1;
    }
    return 0;
}

static Node *parse_html_block(Parser *p) {
    Node *html = node_create(p->arena, NODE_HTML);
    if (!html) return NULL;
    int start = p->pos;
    String first = peek_line(p);
    String name = {0};
    int has_close = 0;
    if (first.len >= 2 && first.data[1] != '!') {
        int i = 1;
        if (first.data[i] == '/') i += 1;
        int s = i;
        while (i < first.len && char_is_alnum(first.data[i])) i += 1;
        name = str_slice(first, s, i - s);
        has_close = !str_eq_ci(name, S("hr"));
    }
    int end = start;
    int found = 0;
    int opening = 1;
    int blank_end = -1;
    int blank_pos = -1;
    while (p->pos < p->input.len) {
        int line_start = p->pos;
        String line = read_line(p);
        if (is_blank(line)) {
            if (!has_close) {
                p->pos = line_start;
                break;
            }
            if (blank_end < 0) {
                blank_end = end;
                blank_pos = line_start;
            }
            continue;
        }
        end = line_start + (int)line.len;
        if (has_close && line_has_close_tag(line, name, opening)) {
            found = 1;
            break;
        }
        opening = 0;
    }
    if (has_close && !found && blank_end >= 0) {
        end = blank_end;
        p->pos = blank_pos;
    }
    html->raw_text = str_slice(p->input, start, end - start);
    return html;
}

// -----------------------------------------------------------------------------
// Graf accumulation and assembly. A paragraph collects its lines as token
// ranges + byte ranges; at flush the graf is assembled for the token-driven
// inline resolver: single-line grafs stay zero-copy over the input, multi-line
// grafs are copied into the arena joined with '\n' with continuation leading
// whitespace stripped (the token equivalent of production's graf join +
// normalize_graf) and the tokens rebased onto the copy.
// -----------------------------------------------------------------------------
typedef struct GrafLine {
    isize ts, te;   // body tokens [ts, te)
    u32   boff, bend; // body bytes [boff, bend), no trailing '\n'
    struct GrafLine *next;
} GrafLine;

typedef struct {
    Node *node;      // the NODE_PARAGRAPH, already in the tree
    GrafLine *head, *tail;
    isize ntoks;
    int hard_break;  // some line ends with 2+ spaces: run the br pass
} Para;

static void para_append(Parser *p, Para *para, isize ts, isize te, u32 boff, u32 bend) {
    const u8 *d = p->input.data;
    if (bend >= boff + 2 && d[bend - 1] == ' ' && d[bend - 2] == ' ') para->hard_break = 1;
    GrafLine *gl = arena_alloc(p->arena, sizeof(GrafLine));
    if (!gl) return;
    gl->ts = ts;
    gl->te = te;
    gl->boff = boff;
    gl->bend = bend;
    if (para->tail) para->tail->next = gl;
    else para->head = gl;
    para->tail = gl;
    para->ntoks += te - ts;
}

// The assembled graf: token array `t[0..n)` sliced against byte store `D`,
// content ending at byte offset `end` (in D coordinates).
typedef struct { const u8 *D; isize end; Token *t; isize n; } Graf;

// Trim whitespace off the graf's outer edges. The edges live inside the first/
// last TEXT tokens (markers and delimiter runs never carry outer whitespace);
// a token trimmed to nothing is dropped and the trim continues.
static void graf_trim(Graf *g) {
    while (g->n > 0 && g->t[0].kind == (u8)TOK_TEXT) {
        Token *t0 = &g->t[0];
        u32 o = t0->off;
        u32 e = t0->off + t0->len;
        while (o < e && (g->D[o] == ' ' || g->D[o] == '\t')) o += 1;
        t0->off = o;
        t0->len = e - o;
        if (t0->len) break;
        g->t += 1;
        g->n -= 1;
    }
    while (g->n > 0 && g->t[g->n - 1].kind == (u8)TOK_TEXT) {
        Token *tl = &g->t[g->n - 1];
        u32 o = tl->off;
        u32 e = tl->off + tl->len;
        while (e > o && (g->D[e - 1] == ' ' || g->D[e - 1] == '\t')) e -= 1;
        tl->len = e - o;
        if (tl->len) break;
        g->n -= 1;
    }
    g->end = g->n ? (isize)(g->t[g->n - 1].off + g->t[g->n - 1].len) : 0;
}

// A zero-copy multi-line graf can't serve constructs that need the joined
// byte view: a code span whose closer sits on a later line (its slice would
// carry the next line's container prefix), a link whose "](...)" completion
// is not on its own line, and a '<' retry (lex_angle scans raw bytes past the
// seam). Detect them on the assembled token array — TOKF_SEAM marks the line
// boundaries — and send those grafs to the copy path. Conservative failures
// only cost the copy, not correctness.
static int graf_zero_copy_ok(const u8 *d, isize dlen, const Token *tk, isize n) {
    for (isize i = 0; i < n;) {
        Token t = tk[i];
        if (t.kind == (u8)TOK_ANGLE_OPEN) return 0;
        if (t.kind == (u8)TOK_CODE) {
            // Mirror the resolver's matching: next TOK_CODE of equal length.
            isize j = i + 1;
            while (j < n && !(tk[j].kind == (u8)TOK_CODE && tk[j].len == t.len)) j += 1;
            if (j < n) {
                for (isize s = i + 1; s < j; s += 1) if (tk[s].flags & TOKF_SEAM) return 0;
                i = j + 1;
            } else {
                i += 1;
            }
            continue;
        }
        if (t.kind == (u8)TOK_LINK_OPEN || t.kind == (u8)TOK_BANG) {
            isize lend = n;
            for (isize s = i + 1; s < n; s += 1) {
                if (tk[s].flags & TOKF_SEAM) {
                    lend = s;
                    break;
                }
            }
            isize j = i + 1;
            int depth = 0;
            isize close = -1;
            for (; j < lend; j += 1) {
                if (tk[j].kind == (u8)TOK_LINK_OPEN) depth += 1;
                else if (tk[j].kind == (u8)TOK_LINK_CLOSE) {
                    if (depth == 0) {
                        close = j;
                        break;
                    }
                    depth -= 1;
                }
            }
            if (close < 0) return 0;
            isize after = (isize)(tk[close].off + tk[close].len);
            if (after < dlen && d[after] == '(') {
                isize q = close + 1;
                while (q < lend && tk[q].kind != (u8)TOK_PAREN_CLOSE) q += 1;
                if (q >= lend) return 0;
            }
        }
        i += 1;
    }
    return 1;
}

static Graf graf_build(Parser *p, GrafLine *head, isize ntoks) {
    Graf g = {0};
    if (!head || ntoks <= 0) return g;
    const Token *T = p->ts.tokens;
    const u8 *d = p->input.data;
    Token *gt;
    isize gn = 0;

    if (!head->next) { // single line: zero-copy, offsets stay input-absolute
        gt = arena_alloc_nozero(p->arena, ntoks * (isize)sizeof(Token));
        if (!gt) return g;
        for (isize i = head->ts; i < head->te; i += 1) gt[gn++] = T[i];
        g.D = d;
        g.t = gt;
        g.n = gn;
        graf_trim(&g);
        BSTAT(graf_single, 1);
        return g;
    }

    isize total = 0;
    isize nlines = 0;
    for (GrafLine *l = head; l; l = l->next) {
        total += (isize)(l->bend - l->boff) + 1;
        nlines += 1;
    }

    // Multi-line, zero-copy first: tokens stay input-absolute; each seam is
    // the input's own '\n' byte emitted as a TOKF_SEAM text token, and the
    // continuation-line leading strip is a token clip. The resolver flushes
    // its text run at a line-initial token that doesn't touch the run, so
    // container prefix bytes between the lines never leak into a node.
    gt = arena_alloc_nozero(p->arena, (ntoks + nlines) * (isize)sizeof(Token));
    if (!gt) return g;
    u32 prev_bend = 0;
    for (GrafLine *l = head; l; l = l->next) {
        u32 cs = l->boff, ce = l->bend;
        while (cs < ce && (d[cs] == ' ' || d[cs] == '\t')) cs += 1; // leading strip
        if (l != head)
            gt[gn++] = (Token){prev_bend, 1, (u8)TOK_TEXT, (u8)TOKF_SEAM, {0}};
        int first = (l != head);
        for (isize i = l->ts; i < l->te; i += 1) {
            Token t = T[i];
            u32 to = t.off;
            u32 te2 = t.off + t.len;
            if (te2 <= cs || to >= ce) continue; // fully inside a stripped edge
            if (to < cs) {
                t.len -= cs - to;
                t.off = cs;
            }
            if (te2 > ce) t.len -= te2 - ce;
            if (t.len == 0) continue;
            if (first) {
                t.flags |= (u8)TOKF_AT_LINE_START;
                first = 0;
            }
            gt[gn++] = t;
        }
        prev_bend = l->bend;
    }
    if (graf_zero_copy_ok(d, p->input.len, gt, gn)) {
        g.D = d;
        g.t = gt;
        g.n = gn;
        graf_trim(&g);
        BSTAT(graf_zc, 1);
        return g;
    }
    gn = 0;
    // Tokens do not tile a line (marker tokens consume separator whitespace),
    // and the '\n' seams have no token at all — both get synthesized TEXT
    // tokens below so the resolver sees the same contiguous graf production's
    // re-lex would produce. Capacity: one filler per token + one seam per line.
    gt = arena_alloc_nozero(p->arena, (ntoks * 2 + nlines) * (isize)sizeof(Token));
    u8 *buf = arena_alloc_nozero(p->arena, total); // upper bound (strips shrink it)
    if (!buf || !gt) return g;
    isize bn = 0;
    for (GrafLine *l = head; l; l = l->next) {
        u32 cs = l->boff;
        u32 ce = l->bend;
        while (cs < ce && (d[cs] == ' ' || d[cs] == '\t')) cs += 1; // leading strip
        if (l != head) {
            gt[gn++] = (Token){(u32)bn, 1, (u8)TOK_TEXT, 0, {0}}; // the seam '\n'
            buf[bn++] = '\n';
        }
        isize base = bn;
        for (u32 b = cs; b < ce; b += 1) buf[bn++] = d[b];
        isize prev = base; // graf-coord end of the previous token on this line
        for (isize i = l->ts; i < l->te; i += 1) {
            Token t = T[i];
            u32 to = t.off;
            u32 te2 = t.off + t.len;
            if (te2 <= cs || to >= ce) continue; // fully inside a stripped edge
            if (to < cs) {
                t.len -= cs - to;
                to = cs;
            }
            if (te2 > ce) t.len -= te2 - ce;
            if (t.len == 0) continue;
            t.off = (u32)((isize)to - (isize)cs + base);
            t.flags = (u8)(t.flags & ~(u8)TOKF_AT_LINE_START);
            if ((isize)t.off > prev && buf[prev] != '\\') {
                // Fill the gap (marker-consumed whitespace) as literal text;
                // a backslash gap is an escape's dropped byte and stays out.
                gt[gn++] = (Token){(u32)prev, (u32)((isize)t.off - prev), (u8)TOK_TEXT, 0, {0}};
            }
            prev = (isize)(t.off + t.len);
            gt[gn++] = t;
        }
    }
    g.D = buf;
    g.t = gt;
    g.n = gn;
    graf_trim(&g);
    BSTAT(graf_multi, 1);
    BSTAT(graf_copy_bytes, bn);
    BSTAT(graf_toks_out, gn);
    return g;
}

// -----------------------------------------------------------------------------
// Token-driven inline resolver (ported from parser.c resolve_inline; consumes
// the graf's lex tokens instead of re-lexing the graf text).
// -----------------------------------------------------------------------------

// Build a link/image from a slice starting at '[' or '!['. Sets *consumed to the
// bytes used and returns the node, or NULL when there is no closing ']'.
// (Ported verbatim from parser.c parse_link_slice.)
static Node *parse_link_slice(Parser *p, String text, int *consumed) {
    int i = 0;
    int is_image = 0;
    if (text.len > 0 && text.data[0] == '!') {
        is_image = 1; i += 1;
    }
    i += 1; // consume '['
    int text_start = i;
    while (i < text.len && text.data[i] != ']') i += 1;
    if (i >= text.len || text.data[i] != ']') return NULL;
    String link_text = str_slice(text, text_start, i - text_start);
    i += 1; // consume ']'

    int after = i;
    while (after < text.len && text.data[after] == ' ') after += 1;

    if (after < text.len && text.data[after] == '[') {
        int j = after + 1;
        int id_start = j;
        while (j < text.len && text.data[j] != ']') j += 1;
        if (j < text.len && text.data[j] == ']') {
            String ref_id = str_slice(text, id_start, j - id_start);
            int collapsed = ref_id.len == 0;
            if (collapsed) ref_id = link_text;
            Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
            LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
            if (link && ld) {
                if (is_image) {
                    link->raw_text = link_text;
                } else {
                    Node *t = node_create_text(p->arena, link_text);
                    Node *lt = NULL;
                    if (t) node_link_child(link, &lt, t);
                }
                link->level = collapsed ? REF_COLLAPSED : REF_FULL;
                ld->label = ref_id;
                *consumed = j + 1;
                return link;
            }
        }
        return NULL; // "[text][..." without a closing inner ']': '[' is literal
    }

    if (i < text.len && text.data[i] == '(') {
        int k = i + 1;
        int url_start = k;
        while (k < text.len && text.data[k] != ')') k += 1;
        if (k < text.len && text.data[k] == ')') {
            String inside = str_slice(text, url_start, k - url_start);
            String url = inside;
            String title = {0};
            isize sp = 0;
            while (sp < inside.len && inside.data[sp] != ' ' && inside.data[sp] != '\t') sp += 1;
            if (sp < inside.len) {
                String r = str_trim((String){inside.data + sp, inside.len - sp});
                u8 q = r.len >= 2 ? r.data[0] : 0;
                if ((q == '"' || q == '\'') && r.data[r.len - 1] == q) {
                    url = (String){inside.data, sp};
                    title = (String){r.data + 1, r.len - 2};
                }
            }
            Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
            LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
            if (link && ld) {
                if (is_image) {
                    link->raw_text = link_text;
                } else {
                    Node *t = node_create_text(p->arena, link_text);
                    Node *lt = NULL;
                    if (t) node_link_child(link, &lt, t);
                }
                ld->url = url; ld->title = title;
                *consumed = k + 1;
                return link;
            }
        }
        return NULL; // "[text](..." without a closing ')': '[' is literal
    }

    // Shortcut reference "[text]": always emitted; the renderer resolves it.
    Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
    LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
    if (link && ld) {
        if (is_image) {
            link->raw_text = link_text;
        } else {
            Node *t = node_create_text(p->arena, link_text);
            Node *lt = NULL;
            if (t) node_link_child(link, &lt, t);
        }
        link->level = REF_SHORTCUT;
        ld->label = link_text;
        *consumed = i;
        return link;
    }
    return NULL;
}

// Build the node for a resolved angle span: NODE_LINK for an autolink (email
// urls get a mailto: prefix), NODE_HTML for inline HTML. (From parser.c
// resolve_inline's TOK_AUTOLINK / TOK_HTML_INLINE cases.)
static Node *angle_node(Parser *p, const u8 *D, u32 off, u32 len, u8 kind) {
    if (kind == (u8)TOK_HTML_INLINE) {
        Node *raw = node_create(p->arena, NODE_HTML);
        if (raw) raw->raw_text = (String){(u8 *)D + off, len};
        return raw;
    }
    String inside = {(u8 *)D + off + 1, (isize)(len - 2)};
    int is_email = str_find_char(inside, '@') >= 0 && str_find_char(inside, ':') < 0;
    Node *link = node_create(p->arena, NODE_LINK);
    LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
    if (!link || !ld) return NULL;
    if (is_email) {
        isize m = 7 + inside.len;
        u8 *url = arena_alloc(p->arena, m);
        if (url) {
            mem_copy(url, "mailto:", 7);
            mem_copy(url + 7, inside.data, inside.len);
            ld->url = (String){url, m};
        }
    } else {
        ld->url = inside;
    }
    Node *tn = node_create_text(p->arena, inside);
    Node *lt = NULL;
    if (tn) node_link_child(link, &lt, tn);
    return link;
}

static Node *resolve_tokens(Parser *p, Graf g) {
    Node *root = node_create(p->arena, NODE_SPAN);
    if (!root || g.n == 0) return root;
    const u8 *D = g.D;
    const Token *tk = g.t;
    isize n = g.n;

    enum { EMPH_MAX = 32 };
    // `slot` is the pointer that links `node` into the tree (a sibling's
    // next_sibling or a parent's first_child); `off` is the opener's delimiter
    // bytes. An opener still on this stack at graf end never found its closer
    // (a later closer was consumed by a nested pair): unwrap it via `slot` into
    // literal delimiter text + promoted children, matching CommonMark.
    struct { Node *node; Node *tail; u8 ch; int count; Node **slot; u32 off; } open[EMPH_MAX];
    int depth = 0;
    int no_close[2] = {0, 0}; // '*' / '_': a scan proved no closer to graf end
    Node *parent = root;
    Node *root_tail = NULL;
    Node **tailp = &root_tail;

    // Pending text run [ro, re). lex tokens do NOT tile the graf: a gap is
    // either an escape's dropped backslash (the byte is omitted: flush) or
    // whitespace a marker token consumed / a line seam '\n' (the bytes are
    // literal content of a graf that swallowed a marker-looking line: extend
    // the run across them).
    isize ro = -1;
    isize re = 0;
#define FLUSH() do { if (ro >= 0 && re > ro) node_link_child(parent, tailp, node_create_text(p->arena, (String){(u8 *)D + ro, re - ro})); ro = -1; } while (0)
#define ADD(O, L) do { isize _o = (O); \
    if (ro >= 0 && _o > re && D[re] == '\\') FLUSH(); \
    if (ro < 0) ro = _o; re = _o + (L); } while (0)

    for (isize i = 0; i < n;) {
        Token t = tk[i];
        // Zero-copy graf: a line-initial token that doesn't touch the pending
        // run means the bytes in between are the next line's container prefix
        // or stripped indent, not content — close the run at the seam.
        if ((t.flags & TOKF_AT_LINE_START) && ro >= 0 && (isize)t.off > re) FLUSH();
        switch (t.kind) {
        case TOK_CODE: {
            isize j = i + 1;
            while (j < n && !(tk[j].kind == (u8)TOK_CODE && tk[j].len == t.len)) j += 1;
            if (j < n) {
                FLUSH();
                isize cs = (isize)(t.off + t.len);
                isize ce = (isize)tk[j].off;
                String span = {(u8 *)D + cs, ce - cs};
                // A hard wrap inside a code span is presentation, not content:
                // the graf seam '\n' becomes a single space (CommonMark).
                // Copy-on-seam keeps single-line spans zero-copy.
                if (str_find_char(span, '\n') >= 0) {
                    u8 *cp = arena_alloc_nozero(p->arena, span.len);
                    if (cp) {
                        for (isize b = 0; b < span.len; b += 1) {
                            cp[b] = span.data[b] == '\n' ? ' ' : span.data[b];
                        }
                        span.data = cp;
                    }
                }
                if (span.len >= 2 && span.data[0] == ' ' && span.data[span.len - 1] == ' ') {
                    span = str_slice(span, 1, span.len - 2);
                }
                Node *cspan = node_create(p->arena, NODE_CODE_SPAN);
                if (cspan) {
                    cspan->raw_text = span;
                    node_link_child(parent, tailp, cspan);
                }
                i = j + 1;
            } else {
                ADD(t.off, t.len);
                i += 1;
            }
            break;
        }
        case TOK_AUTOLINK: {
            FLUSH();
            node_link_child(parent, tailp, angle_node(p, D, t.off, t.len, (u8)TOK_AUTOLINK));
            i += 1;
            break;
        }
        case TOK_HTML_INLINE: {
            FLUSH();
            node_link_child(parent, tailp, angle_node(p, D, t.off, t.len, (u8)TOK_HTML_INLINE));
            i += 1;
            break;
        }
        case TOK_ANGLE_OPEN: {
            // A '<' lex could not close within its line: retry the scan over
            // the whole graf (the joined lines), where a multi-line tag or
            // autolink can complete — same view production's graf re-lex had.
            u8 akind = 0;
            isize alen = lex_angle(D, t.off, g.end, &akind);
            if (alen) {
                FLUSH();
                node_link_child(parent, tailp, angle_node(p, D, t.off, (u32)alen, akind));
                u32 endoff = t.off + (u32)alen;
                i += 1;
                while (i < n && tk[i].off + tk[i].len <= endoff) i += 1;
                if (i < n && tk[i].off < endoff) {
                    ADD(endoff, tk[i].off + tk[i].len - endoff);
                    i += 1;
                }
            } else {
                ADD(t.off, t.len);
                i += 1;
            }
            break;
        }
        case TOK_BANG:
        case TOK_LINK_OPEN: {
            // In a zero-copy graf the link must resolve within its line (the
            // pre-scan guaranteed completion); cap the slice at the next seam
            // so the byte scan cannot walk into the next line's prefix.
            // Copied grafs carry no seam tokens: the cap stays g.end.
            isize lend = g.end;
            for (isize s = i + 1; s < n; s += 1) {
                if (tk[s].flags & TOKF_SEAM) {
                    lend = (isize)tk[s].off;
                    break;
                }
            }
            String sub = {(u8 *)D + t.off, lend - t.off};
            int consumed = 0;
            Node *link = parse_link_slice(p, sub, &consumed);
            if (link) {
                FLUSH();
                node_link_child(parent, tailp, link);
                u32 endoff = t.off + (u32)consumed;
                i += 1;
                // Skip tokens fully inside the link span; a token straddling the
                // end (the TEXT run holding "(url) tail") keeps its tail as text.
                while (i < n && tk[i].off + tk[i].len <= endoff) i += 1;
                if (i < n && tk[i].off < endoff) {
                    ADD(endoff, tk[i].off + tk[i].len - endoff);
                    i += 1;
                }
            } else {
                ADD(t.off, 1);
                i += 1;
            }
            break;
        }
        case TOK_EMPH:
        case TOK_STRONG: {
            u8 c = D[t.off];
            int count = (int)t.len;
            int cclose = (
                (t.flags & TOKF_CAN_CLOSE) && depth > 0 &&
                 open[depth - 1].ch == c && open[depth - 1].count <= count
             );
            // A word-internal closer (followed by a word char) may only close an
            // opener within the same word: whitespace between the opener and
            // this run means they're in different words, so it isn't a valid
            // close (symmetric to the WORD_OPEN bound). It falls through to the
            // opener path, where its own WORD_OPEN bound applies.
            if (cclose && (t.flags & TOKF_WORD_CLOSE)) {
                for (isize k = (isize)open[depth - 1].off; k < (isize)t.off; k += 1) {
                    if (char_is_space(D[k])) {
                        cclose = 0;
                        break;
                    }
                }
            }
            int copen = (t.flags & TOKF_CAN_OPEN) != 0;
            if (copen && !cclose) {
                // Lookahead before opening (mirrors TOK_CODE): a same-char
                // CAN_CLOSE token must exist ahead, else the run is literal.
                // A failed scan reached the graf end, so no later opener of
                // this char can find one either: latch no_close. A found
                // closer may still be consumed by a code span / link, leaving
                // the node open to graf end (accepted residue).
                int wm = c == '_';
                if (no_close[wm]) {
                    copen = 0;
                } else {
                    // A word-internal opener (TOKF_WORD_OPEN: emphasis begun
                    // mid-word) may only close within that same word: bound the
                    // search at the next whitespace byte. A boundary opener
                    // scans to graf end and latches no_close on failure (no
                    // later opener of this char can find a closer either); the
                    // word-internal bound is per-word, so its failure must not
                    // latch.
                    int internal = (t.flags & TOKF_WORD_OPEN) != 0;
                    isize wend = g.end;
                    if (internal) {
                        isize k = (isize)(t.off + t.len);
                        while (k < g.end && !char_is_space(D[k])) k += 1;
                        wend = k;
                    }
                    int found = 0;
                    for (isize j = i + 1; j < n && tk[j].off < (u32)wend; j += 1) {
                        if (
                            (tk[j].kind == (u8)TOK_EMPH || tk[j].kind == (u8)TOK_STRONG) &&
                            (tk[j].flags & TOKF_CAN_CLOSE) && D[tk[j].off] == c
                        ) {
                            found = 1;
                            break;
                        }
                    }
                    if (!found) {
                        copen = 0;
                        if (!internal) no_close[wm] = 1;
                    }
                }
            }
            if (cclose) {
                FLUSH();
                int remaining = count;
                while (remaining > 0 && depth > 0 && open[depth - 1].ch == c && open[depth - 1].count <= remaining) {
                    remaining -= open[depth - 1].count;
                    depth -= 1;
                }
                parent = depth > 0 ? open[depth - 1].node : root;
                tailp = depth > 0 ? &open[depth - 1].tail : &root_tail;
                if (remaining > 0) ADD(t.off + (u32)(count - remaining), remaining);
                i += 1;
            } else if (copen && count <= 3 && depth + 2 <= EMPH_MAX) {
                FLUSH();
                if (count >= 2) {
                    Node *st = node_create(p->arena, NODE_STRONG);
                    if (st) {
                        st->level = c;
                        Node **slot = *tailp ? &(*tailp)->next_sibling : &parent->first_child;
                        node_link_child(parent, tailp, st);
                        open[depth].node = st;
                        open[depth].tail = NULL;
                        open[depth].ch = c;
                        open[depth].count = 2;
                        open[depth].slot = slot;
                        open[depth].off = t.off;
                        tailp = &open[depth].tail;
                        depth += 1;
                        parent = st;
                    }
                }
                if (count != 2) {
                    Node *em = node_create(p->arena, NODE_EMPH);
                    if (em) {
                        em->level = c;
                        Node **slot = *tailp ? &(*tailp)->next_sibling : &parent->first_child;
                        node_link_child(parent, tailp, em);
                        open[depth].node = em;
                        open[depth].tail = NULL;
                        open[depth].ch = c;
                        open[depth].count = 1;
                        open[depth].slot = slot;
                        open[depth].off = t.off;
                        tailp = &open[depth].tail;
                        depth += 1;
                        parent = em;
                    }
                }
                i += 1;
            } else {
                ADD(t.off, t.len);
                i += 1;
            }
            break;
        }
        default: ADD(t.off, t.len); i += 1; break; // text, ')('}{', ']', swallowed markers
        }
    }
    FLUSH();
    // Unwrap openers that never closed (innermost first, so each slot still
    // points into an intact parent). An open node is the last child of its
    // parent (nothing followed it while it stayed open), so its children's
    // chain already ends at NULL: replacing the node with its delimiter text
    // followed by that chain is the whole splice.
    while (depth > 0) {
        depth -= 1;
        Node *em = open[depth].node;
        if (!em) continue;
        Node *delim = node_create_text(p->arena, (String){(u8 *)D + open[depth].off, open[depth].count});
        if (!delim) continue;
        delim->next_sibling = em->first_child;
        *open[depth].slot = delim;
    }
#undef FLUSH
#undef ADD
    return root;
}

// Markdown.pl's _DoHardBreaks runs after emphasis, over the whole graf:
// " {2,}\n" -> " <br />\n". The graf was parsed with the spaces in place, so
// split the text nodes after the fact. (Ported from parser.c para_break_pass.)
static void para_break_pass(Arena *a, Node *node) {
    for (Node *child = node->first_child; child; child = child->next_sibling) {
        if (child->type == NODE_CODE_SPAN) continue;
        if (child->type != NODE_TEXT) {
            para_break_pass(a, child);
            continue;
        }
        String t = child->raw_text;
        for (isize i = 1; i < t.len; i += 1) {
            if (t.data[i] != '\n') continue;
            isize sp = 0;
            while (sp < i && t.data[i - 1 - sp] == ' ') sp += 1;
            if (sp < 2) continue;
            // Keep one space, insert <br />, resume from the '\n'.
            Node *br = node_create(a, NODE_LINE_BREAK);
            Node *tail = node_create_text(a, str_slice(t, i, t.len - i));
            if (!br || !tail) return;
            child->raw_text = str_slice(t, 0, i - sp + 1);
            tail->next_sibling = child->next_sibling;
            br->next_sibling = tail;
            child->next_sibling = br;
            child = br; // the for-loop step lands on `tail`
            break;
        }
    }
}

static void para_flush(Parser *p, Para *para) {
    if (!para->node) return;
    Node *pn = para->node;
    GrafLine *head = para->head;
    isize ntoks = para->ntoks;
    int hard_break = para->hard_break;
    *para = (Para){0};
    if (!head) return;
    Graf g = graf_build(p, head, ntoks);
    Node *t = resolve_tokens(p, g);
    if (t) {
        // Splice the inline children straight into the (empty) paragraph,
        // dropping the SPAN wrapper.
        pn->first_child = t->first_child;
        if (hard_break) para_break_pass(p->arena, pn);
    }
}

// Single-line inline content (headers): assemble tokens [ts, te) as a trimmed
// zero-copy graf and resolve. Splices the children into `parent`.
static void emit_line_inline(Parser *p, Node *parent, isize ts, isize te, int atx_tail) {
    if (ts >= te) return;
    GrafLine gl = {ts, te, 0, 0, NULL};
    Graf g = graf_build(p, &gl, te - ts);
    if (atx_tail) {
        // Trim the closing '#' run (plus surrounding ws) off the last TEXT.
        while (g.n > 0 && g.t[g.n - 1].kind == (u8)TOK_TEXT) {
            Token *tl = &g.t[g.n - 1];
            isize o = (isize)tl->off;
            isize e = o + (isize)tl->len;
            while (e > o && (g.D[e - 1] == ' ' || g.D[e - 1] == '\t')) e -= 1;
            while (e > o && g.D[e - 1] == '#') e -= 1;
            while (e > o && (g.D[e - 1] == ' ' || g.D[e - 1] == '\t')) e -= 1;
            tl->len = (u32)(e - o);
            if (tl->len) break;
            g.n -= 1;
        }
        g.end = g.n ? (isize)(g.t[g.n - 1].off + g.t[g.n - 1].len) : 0;
    }
    Node *t = resolve_tokens(p, g);
    if (t) parent->first_child = t->first_child;
}

// -----------------------------------------------------------------------------
// Container stack (blockquotes, lists, list items) — copied from parser.c.
// -----------------------------------------------------------------------------
enum { C_QUOTE, C_LIST, C_ITEM };
enum { CONT_MAX = 96 };

typedef struct {
    u8 kind;
    u8 blank_pending;
    Node *node;
    Node *tail;
} Container;

static int scan_indent_unit(String s, int off) {
    int i = off;
    int sp = 0;
    while (sp < 4 && i < s.len && s.data[i] == ' ') {
        i += 1;
        sp += 1;
    }
    if (sp == 4) return i - off;
    if (i < s.len && s.data[i] == '\t') return i + 1 - off;
    return 0;
}

static int scan_quote(String s, int off) {
    int i = off;
    int sp = 0;
    while (sp < 3 && i < s.len && s.data[i] == ' ') {
        i += 1;
        sp += 1;
    }
    if (i >= s.len || s.data[i] != '>') return 0;
    i += 1;
    int qsp = 0;
    while (qsp < 3 && i < s.len && s.data[i] == ' ') {
        i += 1;
        qsp += 1;
    }
    return i - off;
}

// Raw prefix match — used only by the refdef bridge's next-line lookahead
// (the token walk uses match_prefix_tok below).
static int match_prefix(const Container *stk, int depth, String raw, isize *off) {
    isize o = 0;
    int m = 0;
    for (; m < depth; m += 1) {
        if (stk[m].kind == C_LIST) continue;
        int n = (
            stk[m].kind == C_QUOTE
            ? scan_quote(raw, (int)o)
            : scan_indent_unit(raw, (int)o)
        );
        if (n == 0) break;
        o += n;
    }
    *off = o;
    return m;
}

static void cont_pop(Container *stk, int *depth) {
    Container *c = &stk[--*depth];
    if (c->kind == C_LIST) {
        int loose = c->node->list_meta.loose;
        for (Node *it = c->node->first_child; it; it = it->next_sibling) {
            it->list_meta.loose = loose;
        }
    }
}

// Match a line's prefix tokens [ls, be) against the open containers: C_QUOTE
// wants a TOK_QUOTE, C_ITEM a TOK_ITEM_CONT, C_LIST nothing. Returns how many
// matched; *pbi is the token index where unconsumed content starts. (Token
// port of parser.c match_prefix_tok; lex already validated the markers.)
static int match_prefix_tok(const Token *T, isize ls, isize be, const Container *stk,
                               int depth, isize *pbi) {
    isize i = ls;
    int m = 0;
    for (; m < depth; m += 1) {
        if (stk[m].kind == C_LIST) continue;
        u8 want = stk[m].kind == C_QUOTE ? (u8)TOK_QUOTE : (u8)TOK_ITEM_CONT;
        if (i < be && T[i].kind == want) {
            i += 1;
            continue;
        }
        break;
    }
    *pbi = i;
    return m;
}

// Can this body token interrupt a lazy paragraph continuation?
static int tok_is_block_starter(u8 k) {
    return (
        k == (u8)TOK_ATX || k == (u8)TOK_HR || k == (u8)TOK_QUOTE ||
        k == (u8)TOK_BULLET || k == (u8)TOK_ORDERED || k == (u8)TOK_FENCE
   );
}

// Does the line [ls, nl) start a list that may interrupt a paragraph?
// CommonMark restricts this: the item must be non-empty, and an ordered list
// must start at 1 (so "The year is\n2. foo" stays one paragraph). A bullet or
// "1." with content qualifies. The empty-item case shows up as a TOK_BLANK
// immediately after the marker (lex emits it for "- " with no content).
static int list_interrupts_para(const Token *T, isize ls, isize nl, const u8 *D) {
    u8 k = T[ls].kind;
    if (k != (u8)TOK_BULLET && k != (u8)TOK_ORDERED) return 0;
    if (ls + 1 >= nl || T[ls + 1].kind == (u8)TOK_BLANK) return 0; // empty item
    // Ordered marker token covers "<digits>."; only "1." interrupts.
    if (k == (u8)TOK_ORDERED && !(T[ls].len == 2 && D[T[ls].off] == '1')) return 0;
    return 1;
}

// -----------------------------------------------------------------------------
// Block parser: walks lex's token stream line by line (TOKF_AT_LINE_START).
// Ported from parser.c parse_blocks_tok onto lex's vocabulary: container
// prefixes arrive pre-matched (TOK_QUOTE / TOK_ITEM_CONT), code and HTML lines
// arrive as mode tokens (TOK_CODE_BLOCK_LINE / TOK_HTML_LINE, indent already
// trimmed), and the fence closer arrives as a second TOK_FENCE. Refdef runs and
// HTML block bodies are raw-natured: they bridge to the raw helpers via p->pos,
// then resync the token cursor past the consumed bytes.
// -----------------------------------------------------------------------------
static void parse_blocks(Parser *p, Node *parent) {
    const Token *T = p->ts.tokens;
    isize NT = p->ts.count;
    const u8 *D = p->input.data;
    isize IN = p->input.len;

    Container stk[CONT_MAX];
    int depth = 0;
    Node *root_tail = NULL;
    Para para = {0};
    Node *code = NULL;
    Node *code_tail = NULL;
    int code_blanks = 0;
    Node *fence = NULL;
    Node *fence_tail = NULL;
    int fence_depth = 0;
    int fence_blanks = 0;

    isize ti = 0;
    while (ti < NT) {
        if (p->arena->oom) break;

        // Delimit the line: tokens [ls, nl). The next line starts at the next
        // AT_LINE_START token (or NT); there is no newline token. A line's end
        // byte is its last token's off+len; a trailing '\n' exists iff that
        // end falls before the input end.
        isize ls = ti;
        isize nl = ls + 1;
        while (nl < NT && !(T[nl].flags & TOKF_AT_LINE_START)) nl += 1;
        isize next = nl;
        u32 line_off = T[ls].off;
        u32 line_end = T[nl - 1].off + T[nl - 1].len;
        int has_nl = line_end < (u32)IN;

        isize bi;
        int matched = depth > 0 ? match_prefix_tok(T, ls, nl, stk, depth, &bi) : (bi = ls, 0);
        u8 bk = bi < nl ? T[bi].kind : (u8)TOK_BLANK; // body kind (empty => blank)

        // ---- open fenced code: content arrives as TOK_CODE_BLOCK_LINE ------
        if (fence) {
            // A zero-length code line is an interior blank (lex emits it even
            // when the container prefix is absent on the blank line).
            if (bk == (u8)TOK_CODE_BLOCK_LINE && T[bi].len == 0) {
                fence_blanks += 1;
                ti = next;
                continue;
            }
            if (matched >= fence_depth) {
                if (bk == (u8)TOK_FENCE) { // the closing fence line
                    fence = NULL;
                    fence_blanks = 0;
                    ti = next;
                    continue;
                }
                if (bk == (u8)TOK_CODE_BLOCK_LINE) {
                    while (fence_blanks > 0) {
                        node_link_child(fence, &fence_tail, node_create_text(p->arena, S("\n")));
                        fence_blanks -= 1;
                    }
                    String chunk = {(u8 *)D + T[bi].off, (isize)T[bi].len};
                    if (has_nl) chunk.len += 1; // adopt the source newline
                    node_link_child(fence, &fence_tail, node_create_text(p->arena, chunk));
                    if (!has_nl) node_link_child(fence, &fence_tail, node_create_text(p->arena, S("\n")));
                    ti = next;
                    continue;
                }
            }
            fence = NULL;
            fence_blanks = 0; // prefix broke: close and reprocess
        }

        // ---- blank line -----------------------------------------------------
        if (bk == (u8)TOK_BLANK) {
            para_flush(p, &para);
            int mq = 0, oq = 0;
            for (int k = 0; k < matched; k += 1) mq += stk[k].kind == C_QUOTE;
            for (int k = 0; k < depth; k += 1) oq += stk[k].kind == C_QUOTE;
            if (mq < oq) {
                int seen = 0;
                int target = 0;
                for (int k = 0; k < depth; k += 1) {
                    if (stk[k].kind == C_QUOTE && ++seen == mq + 1) {
                        target = k;
                        break;
                    }
                }
                while (depth > target) cont_pop(stk, &depth);
                code = NULL; code_blanks = 0;
            } else if (code) {
                code_blanks += 1;
            }
            for (int k = depth - 1; k >= 0; k -= 1) {
                if (stk[k].kind == C_LIST) {
                    stk[k].blank_pending = 1;
                    break;
                }
            }
            ti = next;
            continue;
        }

        // ---- unmatched containers: sibling item / lazy / close --------------
        if (matched < depth) {
            Container *uc = &stk[matched];
            if (uc->kind == C_ITEM && (bk == (u8)TOK_BULLET || bk == (u8)TOK_ORDERED)) {
                while (depth > matched) cont_pop(stk, &depth);
                para_flush(p, &para);
                code = NULL;
                code_blanks = 0;
                Container *lc = &stk[depth - 1];
                if (lc->blank_pending) {
                    lc->node->list_meta.loose = 1;
                    lc->blank_pending = 0;
                }
                Node *item = node_create(p->arena, NODE_LIST_ITEM);
                if (!item) {
                    ti = next;
                    continue;
                }
                node_link_child(lc->node, &lc->tail, item);
                stk[depth++] = (Container){C_ITEM, 0, item, NULL};
                bi += 1; // consume the marker token; remainder re-dispatches
                goto dispatch;
            }
            if (para.node && (uc->kind == C_QUOTE || !tok_is_block_starter(bk))) {
                para_append(p, &para, bi, nl, T[bi].off, line_end);
                ti = next;
                continue;
            }
            while (depth > matched) cont_pop(stk, &depth);
            while (depth > 0 && stk[depth - 1].kind == C_LIST) cont_pop(stk, &depth);
            para_flush(p, &para);
            code = NULL;
            code_blanks = 0;
        }

        // Non-blank content ratifies pending blanks as interior => loose list.
        for (int k = 0; k < depth; k += 1) {
            if (stk[k].kind == C_LIST && stk[k].blank_pending) {
                stk[k].node->list_meta.loose = 1;
                stk[k].blank_pending = 0;
            }
        }

    dispatch:;
        bk = bi < nl ? T[bi].kind : (u8)TOK_BLANK;
        // Open new quote levels.
        while (depth < CONT_MAX && bk == (u8)TOK_QUOTE) {
            para_flush(p, &para);
            code = NULL;
            code_blanks = 0;
            Node *b = node_create(p->arena, NODE_BLOCKQUOTE);
            if (!b) break;
            Node **btp = depth > 0 ? &stk[depth - 1].tail : &root_tail;
            node_link_child(depth > 0 ? stk[depth - 1].node : parent, btp, b);
            stk[depth++] = (Container){C_QUOTE, 0, b, NULL};
            bi += 1;
            bk = bi < nl ? T[bi].kind : (u8)TOK_BLANK;
        }
        // Leftover item-continuation prefix beyond the parser's stack (lexer/
        // parser container-view mismatch): consume silently.
        while (bi < nl && T[bi].kind == (u8)TOK_ITEM_CONT) {
            bi += 1;
            bk = bi < nl ? T[bi].kind : (u8)TOK_BLANK;
        }
        Node *cur = depth > 0 ? stk[depth - 1].node : parent;
        Node **cur_tailp = depth > 0 ? &stk[depth - 1].tail : &root_tail;

        // A prefix-only quoted line ("> ") with nothing after: blank in quote.
        if (bi >= nl || bk == (u8)TOK_BLANK) {
            para_flush(p, &para);
            ti = next;
            continue;
        }

        // Indented code: a code-mode line with no open paragraph (lex already
        // trimmed one indent unit off the token).
        if (bk == (u8)TOK_CODE_BLOCK_LINE && !para.node) {
            if (!code) {
                code = node_create(p->arena, NODE_CODE_BLOCK);
                if (!code) {
                    ti = next;
                    continue;
                }
                code_tail = NULL;
                node_link_child(cur, cur_tailp, code);
                code_blanks = 0;
            }
            while (code_blanks > 0) {
                node_link_child(code, &code_tail, node_create_text(p->arena, S("\n")));
                code_blanks -= 1;
            }
            String chunk = {(u8 *)D + T[bi].off, (isize)T[bi].len};
            if (has_nl) chunk.len += 1;
            node_link_child(code, &code_tail, node_create_text(p->arena, chunk));
            if (!has_nl) node_link_child(code, &code_tail, node_create_text(p->arena, S("\n")));
            ti = next;
            continue;
        }
        code = NULL;
        code_blanks = 0;

        // Fenced code opener. A same-line TOK_CODE_BLOCK_LINE is the info
        // string — discarded (current behavior), skipped with the line.
        if (bk == (u8)TOK_FENCE) {
            para_flush(p, &para);
            fence = node_create(p->arena, NODE_CODE_BLOCK);
            if (fence) {
                fence_tail = NULL;
                node_link_child(cur, cur_tailp, fence);
                fence_depth = depth;
                fence_blanks = 0;
            }
            ti = next;
            continue;
        }

        // Content slice of the remainder (after any consumed markers/prefix).
        String rest = {(u8 *)D + T[bi].off, (isize)(line_end - T[bi].off)};

        // Link reference definitions. Multi-line titles and consecutive-def
        // grouping are raw-natured: bridge to the raw helpers via p->pos and
        // resync the token cursor afterwards. Guarded off code-mode lines
        // (their token content is indent-trimmed, so "    [x]: u" inside a
        // code block would false-match).
        if (bk != (u8)TOK_CODE_BLOCK_LINE) {
            int sp = 0;
            while (sp < rest.len && sp < 4 && rest.data[sp] == ' ') sp += 1;
            if (sp < rest.len && rest.data[sp] == '[') {
                p->pos = (int)line_off;
                read_line(p); // consume the current line; p->pos -> next line
                String id;
                String url;
                String title;
                int used_next;
                if (parse_link_def(rest, peek_line(p), &id, &url, &title, &used_next)) {
                    para_flush(p, &para);
                    p->has_refs = 1;
                    Node *refs = node_create(p->arena, NODE_REF_DEFS);
                    if (refs) {
                        node_link_child(cur, cur_tailp, refs);
                        Node *refs_tail = NULL;
                        for (;;) {
                            if (used_next) read_line(p);
                            Node *def = node_create(p->arena, NODE_REF_DEF);
                            if (def) {
                                def->raw_text = id;
                                LinkData *ld = node_link_data(p->arena, def);
                                if (ld) {
                                    ld->url = url;
                                    ld->title = title;
                                }
                                node_link_child(refs, &refs_tail, def);
                            }
                            // Definitions live only in the tree; renderers collect
                            // and resolve them (render.c collect_refs).
                            if (p->pos >= p->input.len) break;
                            String nraw = peek_line(p);
                            isize noff = 0;
                            int nm = depth > 0 ? match_prefix(stk, depth, nraw, &noff) : 0;
                            if (nm < depth) break;
                            String nrest = {nraw.data + noff, nraw.len - noff};
                            if (is_blank(nrest)) break;
                            int nli = 0;
                            while (nli < nrest.len && nli < 4 && nrest.data[nli] == ' ') nli += 1;
                            if (!(nli < nrest.len && nrest.data[nli] == '[')) break;
                            int sv = p->pos;
                            read_line(p);
                            if (parse_link_def(nrest, peek_line(p), &id, &url, &title, &used_next)) continue;
                            p->pos = sv;
                            break;
                        }
                    }
                    while (ti < NT && T[ti].off < (u32)p->pos) ti += 1;
                    continue;
                }
                // Not a definition: fall through with the token cursor unchanged.
            }
        }

        // HTML block: lex made the entry decision (top level, block-tag
        // whitelist); the raw scanner finds where it ends (named tags span
        // interior blanks through their close tag), then the cursor resyncs.
        if (bk == (u8)TOK_HTML_LINE) {
            para_flush(p, &para);
            p->pos = (int)line_off;
            Node *html = parse_html_block(p);
            if (html) node_link_child(cur, cur_tailp, html);
            while (ti < NT && T[ti].off < (u32)p->pos) ti += 1;
            continue;
        }

        // Thematic break.
        if (bk == (u8)TOK_HR) {
            Node *hr = node_create(p->arena, NODE_HR);
            if (hr) {
                para_flush(p, &para);
                node_link_child(cur, cur_tailp, hr);
            }
            ti = next;
            continue;
        }

        // List opener.
        if ((bk == (u8)TOK_BULLET || bk == (u8)TOK_ORDERED) && depth + 2 <= CONT_MAX) {
            para_flush(p, &para);
            Node *list = node_create(p->arena, NODE_LIST);
            Node *item = list ? node_create(p->arena, NODE_LIST_ITEM) : NULL;
            if (!item) {
                ti = next;
                continue;
            }
            list->list_meta.ordered = (bk == (u8)TOK_ORDERED);
            list->level = bk == (u8)TOK_ORDERED ? 0 : D[T[bi].off]; // bullet char
            node_link_child(cur, cur_tailp, list);
            stk[depth] = (Container){C_LIST, 0, list, NULL};
            node_link_child(list, &stk[depth].tail, item);
            depth += 1;
            stk[depth++] = (Container){C_ITEM, 0, item, NULL};
            bi += 1;
            goto dispatch;
        }

        // Setext header: the next line (same prefix) is an underline; the
        // current line becomes the header and both lines are consumed. Checked
        // before ATX (so "# h\n===" is a setext h1) and regardless of an open
        // paragraph (a continuation line whose successor underlines flushes
        // the prior graf).
        if (next < NT) {
            isize nnl = next + 1;
            while (nnl < NT && !(T[nnl].flags & TOKF_AT_LINE_START)) nnl += 1;
            isize nbi;
            int nm = depth > 0 ? match_prefix_tok(T, next, nnl, stk, depth, &nbi) : (nbi = next, 0);
            if (nm == depth && nbi < nnl) {
                u32 ns = T[nbi].off;
                u32 ne = T[nnl - 1].off + T[nnl - 1].len;
                String nrest = {(u8 *)D + ns, (isize)(ne - ns)};
                int lvl = setext_underline(nrest);
                if (lvl > 0) {
                    para_flush(p, &para);
                    Node *header = node_create(p->arena, NODE_HEADER);
                    if (header) {
                        header->level = (u8)lvl;
                        emit_line_inline(p, header, bi, nl, 0);
                        node_link_child(cur, cur_tailp, header);
                    }
                    ti = nnl;
                    continue;
                }
            }
        }

        // ATX header. The '#' run length is the level; the closing '#' run is
        // trimmed inside emit_line_inline.
        if (bk == (u8)TOK_ATX) {
            Node *header = node_create(p->arena, NODE_HEADER);
            if (header) {
                para_flush(p, &para);
                header->level = (u8)T[bi].len;
                emit_line_inline(p, header, bi + 1, nl, 1);
                node_link_child(cur, cur_tailp, header);
            }
            ti = next; continue;
        }

        // Paragraph: open and append. At depth 0 a paragraph is blank-delimited
        // (Markdown.pl): it runs to the next blank line, swallowing glued block
        // starters as literal text. Inside containers, continuation is
        // line-by-line and block starters interrupt (via the main loop).
        if (!para.node) {
            para.node = node_create(p->arena, NODE_PARAGRAPH);
            if (!para.node) {
                ti = next;
                continue;
            }
            node_link_child(cur, cur_tailp, para.node);
        }
        para_append(p, &para, bi, nl, T[bi].off, line_end);
        ti = next;
        if (depth == 0) {
            while (ti < NT) {
                isize ls2 = ti;
                isize nl2 = ti + 1;
                while (nl2 < NT && !(T[nl2].flags & TOKF_AT_LINE_START)) nl2 += 1;
                if (T[ls2].kind == (u8)TOK_BLANK) break;
                if (list_interrupts_para(T, ls2, nl2, D)) break;
                u32 e2 = T[nl2 - 1].off + T[nl2 - 1].len;
                para_append(p, &para, ls2, nl2, T[ls2].off, e2);
                ti = nl2;
            }
        }
    }

    para_flush(p, &para);
    while (depth > 0) cont_pop(stk, &depth);
}

Node *md_parse(String input, void *arena_buf, isize arena_size) {
    Arena *arena = arena_init(arena_buf, arena_size);
    if (!arena) return NULL;

    Parser p = {0};
    p.arena = arena;
    p.input = input;
    p.pos = 0;
    p.ts = lex(input, arena);   // consumed for inline in M2
    if (p.ts.oom) return NULL;

    Node *doc = node_create(arena, NODE_DOC);
    if (!doc) return NULL;
    DocSrc *ds = arena_alloc(arena, sizeof(DocSrc));
    if (!ds) return NULL;
    ds->base = input.data;
    ds->len = input.len;
    ds->esc_bits = NULL;   // escaping is the HTML renderer's concern; it builds this lazily
    ds->has_refs = 0;
    ds->arena = arena;
    doc->src = ds;

    parse_blocks(&p, doc);
    ds->has_refs = p.has_refs;

    if (arena->oom) return NULL;
    return doc;
}

#endif // PARSER_C

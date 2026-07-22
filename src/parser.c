// ============================================================================
// Markdown parser — single-owner, line-driven block pass over a stateless SIMD
// scan substrate, with zero-copy per-leaf inline tokenization. One pass owns
// block structure (no separate block token stream); inline runs per leaf.
//
// Amalgamation unit: #included into a platform root (mausmark.c / test.c /
// bench.c) after base.h + parser.h, forming one TU per binary. render.c is
// included after this; generic SIMD/bit helpers it shares (neon_nonzero_mask,
// bits64) live in base.h.
// ============================================================================
#ifndef PARSER_C
#define PARSER_C

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

// ----------------------------------------------------------------------------
// Scan + inline helpers: token types, char classes, the special-byte table,
// the autolink/inline-HTML span scanner, ws/indent scans, and the
// HTML-block-start classifier. Shared by the inline resolver and the block
// pass below.
// ----------------------------------------------------------------------------

typedef enum {
    // The actual content
    TOK_TEXT = 0,

    // Inline delimiters
    TOK_CODE,      // backtick run (length = number of backticks)
    TOK_EMPH,      // single `*` or `_`
    TOK_STRONG,    // double `**` or `__`
    TOK_LINK_OPEN, // `[`
    TOK_LINK_CLOSE,// `]`
    TOK_PAREN_OPEN,// `(`
    TOK_PAREN_CLOSE,// `)`
    TOK_BANG,      // `!` (emitted only when immediately followed by `[`)
    TOK_AUTOLINK,  // `<...>` autolink span (URL or email), covering < .. >
    TOK_HTML_INLINE,// `<tag ...>` / `</tag>` / `<!-- -->` inline span
    TOK_ANGLE_OPEN,// tag-shaped `<` not self-delimited within its line: the
                   // span may close on a later line — parser retries graf-wide
    TOK_CURLY_OPEN, // `{` braces unused for now; we lex them as
    TOK_CURLY_CLOSE,// `}` delimiters for planned brace extensions


    TOK__COUNT
} TokenKind;
// Emphasis flanking eligibility, computed at emit time from the
// bytes adjacent to the run — the parser’s delimiter-stack algorithm consumes
// these directly instead of re-reading the input. AT_LINE_START marks the
// first token of each source line (incl. prefix markers): the parser walks
// lines by it — there is no newline token.
enum {
    TOKF_CAN_OPEN = 1,
    TOKF_CAN_CLOSE = 2,
    TOKF_AT_LINE_START = 4,

    TOKF_SEAM = 8,          // parser-synthesized: a zero-copy graf’s line seam
    TOKF_WORD_OPEN = 16,    // opener preceded by a word char (intraword start)
    TOKF_WORD_CLOSE = 32
}; // closer followed by a word char (intraword end)

// Token: 16 bytes, power-of-two stride.
typedef struct {
    u32 off;   // byte offset in original input
    u32 len;   // length in bytes
    u8  kind;  // TokenKind
    u8  flags; // TOKF_* (emphasis runs only)
    u8  _pad[2];
    // 4+4+1+1+2 = 12, compiler pads to 16
} Token;

// Inline construct mask: which delimiter classes the tokenizer may emit in a
// given context. A cleared bit means those bytes stay literal text. Top-level
// content enables everything (IM_ALL); nested contexts drop bits (e.g. link
// text clears IM_LINK — a link cannot contain another link, so '[' is a plain
// char there, saving the wasted link-parse attempt).
enum {
    IM_EMPH  = 1,   // * _  emphasis / strong
    IM_CODE  = 2,   // `    code spans
    IM_LINK  = 4,   // [ ] ! ( )  links / images
    IM_ANGLE = 8,   // <    autolink / inline HTML
    IM_CURLY = 16,  // { }  (reserved for brace extensions)
    IM_ALL   = IM_EMPH | IM_CODE | IM_LINK | IM_ANGLE | IM_CURLY,
};

// Escapee set (original Markdown):
// \ ` * _ { } [ ] ( ) # + - . !
// Backslash followed by any of these: skip backslash, include char in text token.
static inline b32 is_escapee(u8 c) {
    switch (c) {
        case '\\': case '`': case '*': case '_': case '{': case '}':
        case '[': case ']': case '(': case ')': case '#': case '+':
        case '-': case '.': case '!':
            return 1;
        default:
            return 0;
    }
}

// ASCII punctuation — flanking neighbour class.
static inline b32 is_ascii_punct(u8 c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') ||
           (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

// Word char for the intraword emphasis rule: an ASCII byte that is neither
// whitespace nor punctuation. Non-ASCII bytes (>= 0x80) are boundaries, so
// Unicode punctuation such as em/en-dashes and curly quotes doesn't glue
// emphasis delimiters into a "word" (their trailing UTF-8 bytes would slip
// past is_ascii_punct otherwise). Non-ASCII letters count as boundaries too.
static inline b32 is_word_char(u8 c) {
    return c != 0 && c < 0x80 && !char_is_space(c) && !is_ascii_punct(c);
}

// Canonical inline-special set (12 bytes): the only bytes the inline tokenizer
// stops on. This 256-byte table is the SCALAR fallback (non-NEON builds and the
// <64-byte tail of each chunk); the hot path is the nibble-pair NEON classifier
// (g_lo_lut/g_hi_lut) in scan_nl_stop / leaf_sp. The two encodings must agree —
// test.c's special_set_consistency asserts they do over all 256 bytes.
// Specials: ! (0x21), ( (0x28), ) (0x29), * (0x2A), < (0x3C), [ (0x5B),
//           \ (0x5C), ] (0x5D), _ (0x5F), ` (0x60), { (0x7B), } (0x7D).
// (Block markers #, +, -, ., > carry no inline meaning and are NOT here: the
// block pass reads content bytes directly and never consults this set.)
static const u8 g_special[256] = {
    ['!'] = 1, ['('] = 1, [')'] = 1, ['*'] = 1, ['<'] = 1, ['['] = 1,
    ['\\'] = 1, [']'] = 1, ['_'] = 1, ['`'] = 1, ['{'] = 1, ['}'] = 1,
};

static inline b32 is_special(u8 c) {
    return g_special[c];
}

// Forward decl: SIMD helper lives with the rest of the scan section below,
// but scan_angle here (and the link-def parsing further down) want it too.
static isize find_any4(const u8 *d, isize i, isize e, u8 c0, u8 c1, u8 c2, u8 c3);

// A '<'-initiated span that is self-delimited within the line (ends before le):
// an autolink (<scheme:...> / <addr@domain>) or inline HTML (<tag ...>, </tag>,
// <tag/>, <!-- ... -->). Returns the byte length of the span (covering '<'..'>'),
// 0 if none. *kind = TOK_AUTOLINK or TOK_HTML_INLINE on success.
static isize scan_angle(const u8 *d, isize i, isize le, u8 *kind) {
    // Autolink first: no whitespace or '<' inside, ends at '>'.
    {
        isize j = find_any4(d, i + 1, le, '>', '<', ' ', '\t');
        b32 has_at = find_any4(d, i + 1, j, '@', '@', '@', '@') < j;
        b32 has_colon = find_any4(d, i + 1, j, ':', ':', ':', ':') < j;
        if (j < le && d[j] == '>' && j > i + 1) {
            isize len = j - (i + 1);
            const u8 *s = d + i + 1;
            b32 is_url = has_colon && (
                (len >= 5 && s[0]=='h' && s[1]=='t' && s[2]=='t' && s[3]=='p' && s[4]==':') ||
                (len >= 6 && s[0]=='h' && s[1]=='t' && s[2]=='t' && s[3]=='p' && s[4]=='s' && s[5]==':') ||
                (len >= 4 && s[0]=='f' && s[1]=='t' && s[2]=='p' && s[3]==':')
            );
            b32 is_email = !is_url && has_at && !has_colon;
            if (is_url || is_email) {
                *kind = (u8)TOK_AUTOLINK;
                return j + 1 - i;
            }
        }
    }

    // Inline HTML: comment, or a tag whose name begins with a letter.
    if (i + 3 < le && d[i + 1] == '!' && d[i + 2] == '-' && d[i + 3] == '-') {
        isize e = i + 4;
        isize bound = le - 2; // e must stay < bound for d[e+1], d[e+2] to be in range
        while (e < bound) {
            e = find_any4(d, e, bound, '-', '-', '-', '-');
            if (e >= bound || (d[e + 1] == '-' && d[e + 2] == '>')) break;
            e += 1;
        }
        if (e + 2 < le) {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 3 - i;
        }
        return 0;
    }
    isize t = i + 1;
    if (t < le && d[t] == '/') t += 1;
    if (t < le && char_is_alpha(d[t])) {
        t += 1;
        while (t < le && char_is_alnum(d[t])) t += 1;
        isize e = t;
        for (;;) {
            e = find_any4(d, e, le, '>', '<', '"', '\'');
            if (e >= le) break;
            u8 q = d[e];
            if (q != '"' && q != '\'') break; // '>' or '<': terminator
            e = find_any4(d, e + 1, le, q, q, q, q); // quoted attribute value may hold '>'
            if (e >= le) return 0;
            e += 1;
        }
        if (e < le && d[e] == '>') {
            *kind = (u8)TOK_HTML_INLINE;
            return e + 1 - i;
        }
    }
    return 0;
}

// Leading-whitespace scan from s: returns the byte position past the ws and
// sets *colp to its width in COLUMNS (tab -> next multiple of 4). Space-only
// fast path (columns == bytes); the per-byte column math runs only when a tab
// is actually present in the leading run -- rare, so the hot per-line prologue
// stays the plain byte scan it was before tabs were handled.
static inline isize scan_ws(const u8 *d, isize n, isize s, isize *colp) {
    isize k = s;
    while (k < n && d[k] == ' ') k += 1;
    isize col = k - s;
    if (k < n && d[k] == '\t') {
        while (k < n && (d[k] == ' ' || d[k] == '\t')) {
            col += d[k] == '\t' ? 4 - (col & 3) : 1;
            k += 1;
        }
    }
    *colp = col;
    return k;
}

// One indent unit at d[pos..]: 4 spaces, or 0-3 spaces followed by a tab
// (input is not detabbed). Returns bytes consumed, 0 if no full unit present.
static inline isize indent_unit(const u8 *d, isize pos, isize e) {
    isize i = pos;
    isize sp = 0;
    while (sp < 4 && i < e && d[i] == ' ') {
        i += 1;
        sp += 1;
    }
    if (sp == 4) return i - pos;
    if (i < e && d[i] == '\t') return i + 1 - pos;
    return 0;
}

static const struct { const char *name; u8 len; } g_block_tags[] = {
    {"p", 1}, {"div", 3}, {"blockquote", 10}, {"pre", 3}, {"table", 5},
    {"dl", 2}, {"ol", 2}, {"ul", 2}, {"address", 7}, {"script", 6},
    {"noscript", 8}, {"form", 4}, {"fieldset", 8}, {"iframe", 6}, {"math", 4},
    {"ins", 3}, {"del", 3}, {"h1", 2}, {"h2", 2}, {"h3", 2}, {"h4", 2},
    {"h5", 2}, {"h6", 2}, {"hr", 2},
};

static b32 is_html_block_start(const u8 *d, isize s, isize e) {
    if (s + 1 >= e || d[s] != '<') return 0;
    isize i = s + 1;
    if (d[i] == '!') return 1; // comment / declaration
    if (d[i] == '/') i += 1;      // closing tag
    isize ts = i;
    while (i < e && char_is_alnum(d[i])) i += 1;
    isize len = i - ts;
    if (len == 0 || len > 10) return 0; // longest block tag: "blockquote"
    for (isize t = 0; t < (isize)(sizeof g_block_tags / sizeof *g_block_tags); t += 1) {
        if ((isize)g_block_tags[t].len != len) continue;
        const char *tag = g_block_tags[t].name;
        isize j = 0;
        while (j < len && ascii_lower(d[ts + j]) == (u8)tag[j]) j += 1;
        if (j == len) return 1;
    }
    return 0;
}


// ----------------------------------------------------------------------------
// AST types, node constructors, inline resolver, container helpers (parser.c).
// ----------------------------------------------------------------------------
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
// REF_AUTOLINK_EMAIL is not a reference style (no label lookup): it flags an
// email autolink (<addr@domain>) so consumers know to prepend "mailto:" at
// output time (see angle_node) while still treating the node as inline (not
// resolved against collect_refs) everywhere a "!= REF_INLINE" check gates
// reference resolution.
enum { REF_INLINE = 0, REF_FULL = 1, REF_COLLAPSED = 2, REF_SHORTCUT = 3, REF_AUTOLINK_EMAIL = 4 };

typedef struct CopyMap CopyMap; // fwd-declared; full def below Seg (parser.c, this file)

typedef struct {
    const u8 *base;         // input extent the AST slices point into
    isize len;
    const u64 *esc_bits;    // escape-candidate bitmap (NULL until a renderer builds it)
    LinkRef *refs;          // resolved ref-def table (NULL until a renderer builds it), cached like esc_bits
    int has_refs;           // >=1 link reference definition present; else skip collect_refs
    Arena *arena;           // parse arena; renderer scratch (esc_bits/refs build)
    CopyMap *copies;        // registry of arena-copied (non-zero-copy) multi-line grafs;
                             // md_flatten_arena (render.c) walks this to translate a
                             // StrSlice that lands inside one of these copies back to
                             // real document offsets. NULL if the doc has none. Additive:
                             // parsing/rendering behavior is unchanged by this field.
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
// AST helpers.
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
// AST-only public API.
// -----------------------------------------------------------------------------
isize md_node_size(void) { return (isize)sizeof(Node); }

isize md_node_count(Node *doc) {
    if (!doc) return 0;
    isize n = 1;
    for (Node *c = doc->first_child; c; c = c->next_sibling) n += md_node_count(c);
    return n;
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
    if (!str_eq(a->raw_text, b->raw_text)) return 0;
    switch (a->type) {
        case NODE_LINK:
        case NODE_IMAGE:
        case NODE_REF_DEF: {
            LinkData *la = a->link, *lb = b->link;
            String ua = la ? la->url : (String){0}, ub = lb ? lb->url : (String){0};
            String ta = la ? la->title : (String){0}, tb = lb ? lb->title : (String){0};
            String na = la ? la->label : (String){0}, nb = lb ? lb->label : (String){0};
            if (!str_eq(ua, ub) || !str_eq(ta, tb) || !str_eq(na, nb)) return 0;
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
// Parser context. The block pass (parse_doc, below) owns block structure in one
// line-driven pass over the scan substrate; inline content is resolved per leaf
// (resolve_segs -> resolve_tokens) over the raw input, zero-copy where possible.
// The inline resolver needs the output arena plus a scratch arena for the
// transient token arrays of any re-tokenized nested spans (link text).
// =============================================================================
typedef struct {
    Arena *arena;
    Arena *scratch;
} Parser;

static int is_blank(String s) {
    for (isize i = 0; i < s.len; i += 1) if (!char_is_space(s.data[i])) return 0;
    return 1;
}

// Setext underline: a line of >= 3 identical '='/'-' and nothing else.
// 1 for h1, 2 for h2, 0 otherwise.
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
// the optional continuation line of a link definition.
static int parse_title_line(String line, String *title) {
    int i = 0;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    if (i >= line.len) return 0;
    u8 q = line.data[i];
    if (q != '"' && q != '\'' && q != '(') return 0;
    u8 close = q == '(' ? ')' : q;
    i += 1;
    int ts = i;
    i = (int)find_any4(line.data, i, line.len, close, close, close, close);
    if (i >= line.len) return 0;
    *title = str_slice(line, ts, i - ts);
    i += 1;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;
    return i >= line.len;
}

// Scan a destination without normalizing it: AST/formatter users need the raw
// source spelling. Parentheses nest in bare destinations; a backslash protects
// Markdown punctuation (including a closing delimiter).
static int scan_destination(String s, int i, int require_close, String *url, String *title, int *end) {
    *title = (String){0};
    if (i >= s.len) return 0;
    if (s.data[i] == '<') {
        int start = ++i;
        for (;;) {
            i = (int)find_any4(s.data, i, s.len, '>', '\\', '>', '\\');
            if (i >= s.len || s.data[i] == '>') break;
            i += (i + 1 < s.len && is_escapee(s.data[i + 1])) ? 2 : 1; // '\' escape, else literal
        }
        if (i >= s.len) return 0;
        *url = str_slice(s, start, i - start);
        i += 1;
    } else {
        int start = i, depth = 0;
        // Fast path: a destination with no '(' or '\' before the first
        // terminator {space, tab, ')'} has no nesting or escapes, so the SIMD
        // terminator scan lands exactly where the byte loop below would. Only
        // fall to the scalar walk when a complex byte actually precedes the
        // terminator (nested parens, escaped delimiter, space inside parens).
        isize term = find_any4(s.data, i, s.len, ' ', '\t', ')', ')');
        isize cplx = find_any4(s.data, i, term, '\\', '(', '\\', '(');
        if (cplx >= term) {
            i = (int)term;
        } else {
            for (i = start; i < s.len; i += 1) {
                u8 c = s.data[i];
                if (c == '\\' && i + 1 < s.len && is_escapee(s.data[i + 1])) { i += 1; continue; }
                if (c == '(') { depth += 1; continue; }
                if (c == ')') {
                    if (depth == 0) break;
                    depth -= 1;
                    continue;
                }
                if ((c == ' ' || c == '\t') && depth == 0) break;
            }
        }
        // An empty destination is valid for an inline link: [text]().
        if ((i == start && !(require_close && i < s.len && s.data[i] == ')')) || depth != 0) return 0;
        *url = str_slice(s, start, i - start);
    }
    while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t')) i += 1;
    if (i < s.len && s.data[i] != ')') {
        u8 q = s.data[i];
        if (q != '"' && q != '\'' && q != '(') return 0;
        u8 close = q == '(' ? ')' : q;
        int start = ++i;
        for (;;) {
            i = (int)find_any4(s.data, i, s.len, close, '\\', close, '\\');
            if (i >= s.len || s.data[i] == close) break;
            i += (i + 1 < s.len && is_escapee(s.data[i + 1])) ? 2 : 1; // '\' escape, else literal
        }
        if (i >= s.len) return 0;
        *title = str_slice(s, start, i - start);
        i += 1;
        while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t')) i += 1;
    }
    if (require_close && (i >= s.len || s.data[i] != ')')) return 0;
    *end = i;
    return 1;
}

// Parse "[id]: url \"title\"" (id up to 3 spaces indent). Returns 1 on match.
// The title may instead sit alone on `next`; *used_next reports that.
static int parse_link_def(String line, String next, String *id, String *url,
                          String *title, int *used_next) {
    *used_next = 0;
    int i = 0;
    while (i < line.len && line.data[i] == ' ') i += 1;
    if (i > 3) return 0; // 4+ spaces is an indented code block, not a definition
    if (i >= line.len || line.data[i] != '[') return 0;
    i += 1;
    int id_start = i;
    i = (int)find_any4(line.data, i, line.len, ']', ']', ']', ']');
    if (i >= line.len) return 0;
    *id = str_slice(line, id_start, i - id_start);
    i += 1; // ]
    if (i >= line.len || line.data[i] != ':') return 0;
    i += 1; // :
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i += 1;

    int end = 0;
    if (!scan_destination(line, i, 0, url, title, &end)) return 0;
    i = end;
    if (i >= line.len) {
        // Bare url: the title may follow alone on the next line.
        if (parse_title_line(next, title)) *used_next = 1;
        return 1;
    }
    return i == line.len;
}

// -----------------------------------------------------------------------------
// HTML block body scan (raw bridge; the ENTRY decision is is_html_block_start,
// called from parse_doc — this only finds where the block ends, spanning
// interior blanks for named tags).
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

// Consume an HTML block starting at `start` (input offset). Walks lines via the
// newline bitmap; sets *pos_out to where parsing resumes and returns the node.
static Node *parse_html_block(Arena *a, String input, const u64 *nl, isize start, isize *pos_out) {
    const u8 *d = input.data;
    isize n = input.len;
    Node *html = node_create(a, NODE_HTML);
    if (!html) { *pos_out = start; return NULL; }
    isize first_end = bits_next(nl, start, n);
    String first = {(u8 *)d + start, first_end - start};
    String name = {0};
    int has_close = 0;
    if (first.len >= 2 && first.data[1] != '!') {
        isize i = 1;
        if (first.data[i] == '/') i += 1;
        isize s = i;
        while (i < first.len && char_is_alnum(first.data[i])) i += 1;
        name = str_slice(first, s, i - s);
        has_close = !str_eq_ci(name, S("hr"));
    }
    isize pos = start;
    isize end = start;
    int found = 0;
    int opening = 1;
    isize blank_end = -1;
    isize blank_pos = -1;
    while (pos < n) {
        isize line_start = pos;
        isize le = bits_next(nl, pos, n);
        String line = {(u8 *)d + pos, le - pos};
        pos = le < n ? le + 1 : n;
        if (is_blank(line)) {
            if (!has_close) {
                pos = line_start;
                break;
            }
            if (blank_end < 0) {
                blank_end = end;
                blank_pos = line_start;
            }
            continue;
        }
        end = line_start + line.len;
        if (has_close && line_has_close_tag(line, name, (int)opening)) {
            found = 1;
            break;
        }
        opening = 0;
    }
    if (has_close && !found && blank_end >= 0) {
        end = blank_end;
        pos = blank_pos;
    }
    html->raw_text = str_slice(input, start, end - start);
    *pos_out = pos;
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


// The assembled graf: token array `t[0..n)` sliced against byte store `D`,
// content ending at byte offset `end` (in D coordinates). `dlen`/`sp` describe
// the whole byte store (length + special bitmap) so a nested span (link text)
// can be re-tokenized in place with a reduced mask.
typedef struct {
    const u8 *D;
    isize end;
    Token *t;
    isize n;
    isize dlen;
    const u64 *sp;
} Graf;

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

// Index of the TOK_CODE that closes the code span opened at tk[i] (the next
// equal-length backtick run), or n if the run never closes. Single source of
// truth for code-span matching, shared by the zero-copy pre-scan below and the
// resolver, so the two agree on where a span ends.
static inline isize code_span_match(const Token *tk, isize n, isize i) {
    isize j = i + 1;
    while (j < n && !(tk[j].kind == (u8)TOK_CODE && tk[j].len == tk[i].len)) j += 1;
    return j;
}

// A zero-copy multi-line graf can't serve constructs that need the joined
// byte view: a code span whose closer sits on a later line (its slice would
// carry the next line's container prefix), a link whose "](...)" completion
// is not on its own line, and a '<' retry (scan_angle scans raw bytes past the
// seam). Detect them on the assembled token array — TOKF_SEAM marks the line
// boundaries — and send those grafs to the copy path. Conservative failures
// only cost the copy, not correctness.
static int graf_zero_copy_ok(const u8 *d, isize dlen, const Token *tk, isize n) {
    for (isize i = 0; i < n;) {
        Token t = tk[i];
        if (t.kind == (u8)TOK_ANGLE_OPEN) return 0;
        if (t.kind == (u8)TOK_CODE) {
            isize j = code_span_match(tk, n, i);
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


// Forward decl: the resolver re-tokenizes link text (defined below).
static isize scan_inline(String input, isize off, isize len, const u64 *sp,
                         Token *t, isize count, int at_line_start, u32 mask);

// -----------------------------------------------------------------------------
// Token-driven inline resolver: consumes the graf's tokens with a delimiter
// stack, building the inline node subtree.
// -----------------------------------------------------------------------------

// Build a link/image from a slice starting at '[' or '!['. Sets *consumed to the
// bytes used and returns the node, or NULL when there is no closing ']'.
// txt_start/txt_end (out, relative to `text`) bound the link-text bytes so the
// caller can inline-resolve them; 0/0 for an image (alt stays literal).
static Node *parse_link_slice(Parser *p, String text, int *consumed, int *txt_start, int *txt_end) {
    int i = 0;
    int is_image = 0;
    *txt_start = 0;
    *txt_end = 0;
    if (text.len > 0 && text.data[0] == '!') {
        is_image = 1; i += 1;
    }
    i += 1; // consume '['
    int text_start = i;
    i = (int)find_any4(text.data, i, text.len, ']', ']', ']', ']');
    if (i >= text.len || text.data[i] != ']') return NULL;
    String link_text = str_slice(text, text_start, i - text_start);
    if (!is_image) { *txt_start = text_start; *txt_end = i; } // [text_start, ']')
    i += 1; // consume ']'

    int after = i;
    while (after < text.len && text.data[after] == ' ') after += 1;

    if (after < text.len && text.data[after] == '[') {
        int j = after + 1;
        int id_start = j;
        j = (int)find_any4(text.data, j, text.len, ']', ']', ']', ']');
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
        String url, title;
        if (scan_destination(text, k, 1, &url, &title, &k)) {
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
// autolinks get REF_AUTOLINK_EMAIL so consumers prepend "mailto:" at output
// time -- see the enum comment), NODE_HTML for inline HTML.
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
    // url is always the bare input slice `inside` -- no arena copy, no
    // "mailto:" prefix built here. Every AST string must be a slice of the
    // caller's document bytes (md_flatten_arena's text_off assumption); a
    // parse-arena-built "mailto:..." string would violate that. Consumers
    // that render this node (html/tgmd/fmt renderers, dom_emit) add the
    // prefix themselves when they see REF_AUTOLINK_EMAIL, so output is
    // unchanged.
    ld->url = inside;
    if (is_email) link->level = REF_AUTOLINK_EMAIL;
    Node *tn = node_create_text(p->arena, inside);
    Node *lt = NULL;
    if (tn) node_link_child(link, &lt, tn);
    return link;
}

static Node *resolve_tokens(Parser *p, Graf g, u32 mask) {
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
    // Cursor for the LINK_OPEN/BANG seam cap below: since `i` only increases
    // across this loop (every path advances it), the next SEAM token after `i`
    // only moves forward too — track it instead of rescanning from i+1 each time.
    isize seam = 0;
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
            isize j = code_span_match(tk, n, i);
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
            isize alen = scan_angle(D, t.off, g.end, &akind);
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
            // `seam` only advances: re-advance past any seam index the cursor
            // already passed relative to a smaller i (seam <= i), then it's
            // either n or the first SEAM token strictly after i.
            while (seam < n && (seam <= i || !(tk[seam].flags & TOKF_SEAM))) seam += 1;
            isize lend = seam < n ? (isize)tk[seam].off : g.end;
            String sub = {(u8 *)D + t.off, lend - t.off};
            int consumed = 0, txt_s = 0, txt_e = 0;
            Node *link = parse_link_slice(p, sub, &consumed, &txt_s, &txt_e);
            if (link) {
                FLUSH();
                // Link text is inline content: resolve it into the link's
                // children (emphasis, code, inline HTML) rather than the flat
                // text node parse_link_slice left. Links can't nest, so re-lex
                // the [...] byte range with IM_LINK cleared — '[' etc. inside
                // become literal text (no wasted link-parse attempt), and the
                // reduced token stream resolves like any other span. (Image alt
                // stays literal: txt_e == txt_s.)
                if (txt_e > txt_s) {
                    isize a_off = (isize)(t.off + (u32)txt_s);
                    isize b_off = (isize)(t.off + (u32)txt_e);
                    u32 child_mask = mask & ~(u32)IM_LINK;
                    // The link-text token array is transient: it feeds this one
                    // resolve and dies. Bracket it with a scratch mark/restore so
                    // a paragraph packed with links reuses one region instead of
                    // piling a per-link array on top of the leaf's token array.
                    Arena *sc = p->scratch;
                    u8 *save = sc->ptr;
                    Token *lt = arena_alloc_nozero(sc, (2 * (b_off - a_off) + 2) * (isize)sizeof(Token));
                    if (lt) {
                        String vv = {(u8 *)D, g.dlen};
                        isize lc = scan_inline(vv, a_off, b_off - a_off, g.sp, lt, 0, 0, child_mask);
                        Graf gt = {D, b_off, lt, lc, g.dlen, g.sp};
                        Node *inner = resolve_tokens(p, gt, child_mask);
                        if (inner) link->first_child = inner->first_child;
                    }
                    sc->ptr = save;
                }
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
// split the text nodes after the fact.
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

// -----------------------------------------------------------------------------
// Container stack (blockquotes, lists, list items).
// -----------------------------------------------------------------------------
enum { C_QUOTE, C_LIST, C_ITEM };
enum { CONT_MAX = 32 };

typedef struct {
    u8 kind;
    u8 blank_pending;
    Node *node;
    Node *tail;
} Container;

static int scan_quote(String s, int off) {
    int i = off;
    int sp = 0;
    while (sp < 3 && i < s.len && s.data[i] == ' ') {
        i += 1;
        sp += 1;
    }
    if (i >= s.len || s.data[i] != '>') return 0;
    i += 1;
    // Original Markdown: the marker is '>' plus one optional space
    // (Markdown.pl strips /^[ ]*>[ ]?/); further spaces are content.
    if (i < s.len && s.data[i] == ' ') i += 1;
    return i - off;
}

// Match the open containers' line prefixes against a raw line; returns how many
// levels matched and sets *off past the consumed prefix bytes.
static int match_prefix(const Container *stk, int depth, String raw, isize *off) {
    isize o = 0;
    int m = 0;
    for (; m < depth; m += 1) {
        if (stk[m].kind == C_LIST) continue;
        isize n = (
            stk[m].kind == C_QUOTE
            ? scan_quote(raw, (int)o)
            : indent_unit(raw.data, o, raw.len)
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

// ----------------------------------------------------------------------------
// SIMD scan substrate + block/inline driver.
// ----------------------------------------------------------------------------
#if defined(__aarch64__) || defined(__wasm_simd128__)
// Nibble-pair special LUTs: byte c is special iff lo_lut[lo(c)] & hi_lut[hi(c)].
// Encodes the 12-byte g_special set above (one bit per high-nibble group:
// hi 0x2->1, 0x3->2, 0x5->4, 0x6->8, 0x7->16). Both the NEON (vqtbl1q_u8) and
// wasm (wasm_i8x16_swizzle) classifiers index these tables; kept in sync with
// the scalar g_special by the consistency test in test.c.
static const u8 g_lo_lut[16] = {
    0x08, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x01, 0x01, 0x14, 0x06, 0x14, 0x00, 0x04,
};
static const u8 g_hi_lut[16] = {
    0x00, 0x00, 0x01, 0x02, 0x00, 0x04, 0x08, 0x10,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
#endif

typedef struct { u32 off, len; } Seg;   // content span, prefix/ws already stripped

// Registry entry for one arena-copied (non-zero-copy) multi-line graf: buf[0..
// buf_len) is the joined-with-'\n' copy resolve_segs built from segs[0..nseg)
// (each a Seg in document coordinates, prefix/whitespace already stripped, in
// join order). md_flatten_arena (render.c) walks segs to translate a StrSlice
// found inside [buf, buf+buf_len) back to real document byte ranges. Pushed
// once per copy (list-push, LIFO) into DocSrc.copies, arena-allocated so it
// outlives parsing exactly like the pseg array it references.
struct CopyMap {
    const u8 *buf;
    isize buf_len;
    const Seg *segs;
    isize nseg;
    CopyMap *next;
};

static b32 is_hr(const u8 *d, isize cs, isize le) {
    u8 f = d[cs];
    if (f != '-' && f != '*' && f != '_') return 0;
    isize cnt = 0;
    for (isize i = cs; i < le; i += 1) {
        if (d[i] == f) {
            cnt += 1;
        } else if (d[i] != ' ' && d[i] != '\t') {
            return 0;
        }
    }
    return cnt >= 3;
}

typedef struct { u64 *nl; u64 *stop; u64 *sp; isize words; } NlStop;

// Stop-bit word for a 64-byte block: for each newline in nlw, set the bit iff
// the next byte does NOT begin a lowercase letter (a run of such lines is
// provably paragraph continuation — the graf fast-path hops over it). Pure
// scalar; shared by the NEON and wasm classify loops so they cannot diverge.
static inline u64 stop_bits(const u8 *d, isize j, isize n, u64 nlw) {
    u64 sw = 0, m = nlw;
    while (m) {
        isize b = __builtin_ctzll(m);
        m &= m - 1;
        isize i = j + b;
        u8 c = (i + 1 < n) ? (u8)(d[i + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) sw |= 1ULL << b;
    }
    return sw;
}

static NlStop scan_nl_stop(String input, Arena *a) {
    NlStop r = {0};
    isize n = input.len;
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    r.nl = arena_alloc_nozero(a, words * (isize)sizeof(u64));
    r.stop = arena_alloc_nozero(a, words * (isize)sizeof(u64));
    r.sp = arena_alloc_nozero(a, words * (isize)sizeof(u64));
    if (!r.nl || !r.stop || !r.sp) { r.nl = NULL; return r; }
    r.words = words;
    const u8 *d = input.data;
#if defined(__aarch64__)
    r.nl[words - 1] = 0;
    r.stop[words - 1] = 0;
    r.sp[words - 1] = 0;
#else
    for (isize w = 0; w < words; w += 1) {
        r.nl[w] = 0;
        r.stop[w] = 0;
        r.sp[w] = 0;
    }
#endif
    isize j = 0;
#if defined(__aarch64__)
    uint8x16_t nlc = vdupq_n_u8('\n');
    uint8x16_t lo_lut = vld1q_u8(g_lo_lut), hi_lut = vld1q_u8(g_hi_lut);
    uint8x16_t nib = vdupq_n_u8(0x0F);
    for (; j + 64 <= n; j += 64) {
        uint8x16_t a0 = vld1q_u8(d + j);
        uint8x16_t a1 = vld1q_u8(d + j + 16);
        uint8x16_t a2 = vld1q_u8(d + j + 32);
        uint8x16_t a3 = vld1q_u8(d + j + 48);
        u64 nlw = bits64(
            vceqq_u8(a0, nlc), vceqq_u8(a1, nlc),
            vceqq_u8(a2, nlc), vceqq_u8(a3, nlc)
        );
        r.nl[j >> 6] = nlw;
        uint8x16_t l0 = vqtbl1q_u8(lo_lut, vandq_u8(a0, nib)), h0 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a0, 4));
        uint8x16_t l1 = vqtbl1q_u8(lo_lut, vandq_u8(a1, nib)), h1 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a1, 4));
        uint8x16_t l2 = vqtbl1q_u8(lo_lut, vandq_u8(a2, nib)), h2 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a2, 4));
        uint8x16_t l3 = vqtbl1q_u8(lo_lut, vandq_u8(a3, nib)), h3 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a3, 4));
        r.sp[j >> 6] = bits64(vtstq_u8(l0, h0), vtstq_u8(l1, h1),
                                  vtstq_u8(l2, h2), vtstq_u8(l3, h3));
        r.stop[j >> 6] = stop_bits(d, j, n, nlw);
    }
#elif defined(__wasm_simd128__)
    v128_t nlc = wasm_i8x16_splat('\n');
    v128_t lo_lut = wasm_v128_load(g_lo_lut), hi_lut = wasm_v128_load(g_hi_lut);
    v128_t nib = wasm_i8x16_splat(0x0F), zero = wasm_i8x16_splat(0);
    for (; j + 64 <= n; j += 64) {
        v128_t a0 = wasm_v128_load(d + j), a1 = wasm_v128_load(d + j + 16);
        v128_t a2 = wasm_v128_load(d + j + 32), a3 = wasm_v128_load(d + j + 48);
        u64 nlw = wasm_bits64(
            wasm_i8x16_eq(a0, nlc), wasm_i8x16_eq(a1, nlc),
            wasm_i8x16_eq(a2, nlc), wasm_i8x16_eq(a3, nlc));
        r.nl[j >> 6] = nlw;
        v128_t l0 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a0, nib)), h0 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a0, 4));
        v128_t l1 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a1, nib)), h1 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a1, 4));
        v128_t l2 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a2, nib)), h2 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a2, 4));
        v128_t l3 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a3, nib)), h3 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a3, 4));
        r.sp[j >> 6] = wasm_bits64(
            wasm_i8x16_ne(wasm_v128_and(l0, h0), zero), wasm_i8x16_ne(wasm_v128_and(l1, h1), zero),
            wasm_i8x16_ne(wasm_v128_and(l2, h2), zero), wasm_i8x16_ne(wasm_v128_and(l3, h3), zero));
        r.stop[j >> 6] = stop_bits(d, j, n, nlw);
    }
#endif
    for (; j < n; j += 1) {
        u8 ch = d[j];
        if (is_special(ch)) r.sp[j >> 6] |= 1ULL << (j & 63);
        if (ch != '\n') continue;
        r.nl[j >> 6] |= 1ULL << (j & 63);
        u8 c = (j + 1 < n) ? (u8)(d[j + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) r.stop[j >> 6] |= 1ULL << (j & 63);
    }
    return r;
}

static void leaf_sp(const u8 *d, isize nn, u64 *sp) {
    isize words = (nn + 63) >> 6;
    if (words == 0) words = 1;
    sp[words - 1] = 0;
    isize j = 0;
#if defined(__aarch64__)
    uint8x16_t lo_lut = vld1q_u8(g_lo_lut), hi_lut = vld1q_u8(g_hi_lut);
    uint8x16_t nib = vdupq_n_u8(0x0F);
    for (; j + 64 <= nn; j += 64) {
        uint8x16_t a0 = vld1q_u8(d + j), a1 = vld1q_u8(d + j + 16);
        uint8x16_t a2 = vld1q_u8(d + j + 32), a3 = vld1q_u8(d + j + 48);
        uint8x16_t l0 = vqtbl1q_u8(lo_lut, vandq_u8(a0, nib)), h0 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a0, 4));
        uint8x16_t l1 = vqtbl1q_u8(lo_lut, vandq_u8(a1, nib)), h1 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a1, 4));
        uint8x16_t l2 = vqtbl1q_u8(lo_lut, vandq_u8(a2, nib)), h2 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a2, 4));
        uint8x16_t l3 = vqtbl1q_u8(lo_lut, vandq_u8(a3, nib)), h3 = vqtbl1q_u8(hi_lut, vshrq_n_u8(a3, 4));
        sp[j >> 6] = bits64(vtstq_u8(l0, h0), vtstq_u8(l1, h1), vtstq_u8(l2, h2), vtstq_u8(l3, h3));
    }
#elif defined(__wasm_simd128__)
    v128_t lo_lut = wasm_v128_load(g_lo_lut), hi_lut = wasm_v128_load(g_hi_lut);
    v128_t nib = wasm_i8x16_splat(0x0F), zero = wasm_i8x16_splat(0);
    for (; j + 64 <= nn; j += 64) {
        v128_t a0 = wasm_v128_load(d + j), a1 = wasm_v128_load(d + j + 16);
        v128_t a2 = wasm_v128_load(d + j + 32), a3 = wasm_v128_load(d + j + 48);
        v128_t l0 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a0, nib)), h0 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a0, 4));
        v128_t l1 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a1, nib)), h1 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a1, 4));
        v128_t l2 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a2, nib)), h2 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a2, 4));
        v128_t l3 = wasm_i8x16_swizzle(lo_lut, wasm_v128_and(a3, nib)), h3 = wasm_i8x16_swizzle(hi_lut, wasm_u8x16_shr(a3, 4));
        sp[j >> 6] = wasm_bits64(
            wasm_i8x16_ne(wasm_v128_and(l0, h0), zero), wasm_i8x16_ne(wasm_v128_and(l1, h1), zero),
            wasm_i8x16_ne(wasm_v128_and(l2, h2), zero), wasm_i8x16_ne(wasm_v128_and(l3, h3), zero));
    }
#endif
    for (; j < nn; j += 1) sp[j >> 6] = (sp[j >> 6] & ~(1ULL << (j & 63)))
                                        | ((u64)(is_special(d[j]) ? 1 : 0) << (j & 63));
}

// Index of the first byte in d[i..e) equal to any of c0..c3, or e. Unlike
// scan_nl_stop/leaf_sp (whole-input, 64B-aligned), this serves arbitrary
// [i, e) sub-spans handed in by per-line scans, so it must never read past
// e: 16B chunks only while a full chunk fits, scalar for the rest (short
// spans fall straight through to the scalar loop). A single-byte search
// passes that byte four times, e.g. find_any4(d, i, e, '\n', '\n', '\n', '\n').
static isize find_any4(const u8 *d, isize i, isize e, u8 c0, u8 c1, u8 c2, u8 c3) {
#if defined(__aarch64__)
    uint8x16_t v0 = vdupq_n_u8(c0), v1 = vdupq_n_u8(c1);
    uint8x16_t v2 = vdupq_n_u8(c2), v3 = vdupq_n_u8(c3);
    for (; i + 16 <= e; i += 16) {
        uint8x16_t x = vld1q_u8(d + i);
        uint8x16_t m = vorrq_u8(vorrq_u8(vceqq_u8(x, v0), vceqq_u8(x, v1)),
                                vorrq_u8(vceqq_u8(x, v2), vceqq_u8(x, v3)));
        u64 bm = neon_nonzero_mask(m);
        if (bm) return i + (__builtin_ctzll(bm) >> 2);
    }
#elif defined(__wasm_simd128__)
    v128_t v0 = wasm_i8x16_splat(c0), v1 = wasm_i8x16_splat(c1);
    v128_t v2 = wasm_i8x16_splat(c2), v3 = wasm_i8x16_splat(c3);
    for (; i + 16 <= e; i += 16) {
        v128_t x = wasm_v128_load(d + i);
        v128_t m = wasm_v128_or(wasm_v128_or(wasm_i8x16_eq(x, v0), wasm_i8x16_eq(x, v1)),
                                wasm_v128_or(wasm_i8x16_eq(x, v2), wasm_i8x16_eq(x, v3)));
        u32 bm = (u32)(u16)wasm_i8x16_bitmask(m);
        if (bm) return i + __builtin_ctz(bm);
    }
#endif
    for (; i < e; i += 1) {
        u8 c = d[i];
        if (c == c0 || c == c1 || c == c2 || c == c3) return i;
    }
    return e;
}

// Inline tokenizer over one segment's input range [off, off+len), appending to
// t[count..] (input-absolute offsets) and returning the new count. Jumps between
// specials via the shared doc bitmap `sp` — no per-leaf classify, no copy. The
// first token emitted is flagged TOKF_AT_LINE_START when `at_line_start` (the
// resolver flushes its text run there, so the dead container-prefix / leading-ws
// bytes in the gap before this segment never enter a node). Emphasis-run
// flanking (prev/next byte) is computed against the whole input, not the segment.

static isize scan_inline(String input, isize off, isize len, const u64 *sp,
                           Token *t, isize count, int at_line_start, u32 mask) {
    const u8 *d = input.data;
    isize n = input.len;
    isize hi = off + len;
    isize text_start = off, inert_until = off;
    isize line_end = -1;   // cached '\n'/hi boundary for the '<' autolink scan
    int first = at_line_start;
#define NLR_PUSH(TK) do { Token _t = (TK); \
    if (first) { _t.flags |= (u8)TOKF_AT_LINE_START; first = 0; } t[count++] = _t; } while (0)
#define NLR_FLUSH() do { if (p > text_start) \
    NLR_PUSH(((Token){(u32)text_start, (u32)(p - text_start), (u8)TOK_TEXT, 0, {0}})); } while (0)
    for (isize p = bits_next(sp, off, hi); p < hi; p = bits_next(sp, p + 1, hi)) {
        if (p < text_start || p < inert_until) continue;
        u8 ch = d[p];
        switch (ch) {
        case '\\':
            if (p + 1 < hi && is_escapee(d[p + 1])) {
                NLR_FLUSH();
                text_start = p + 1;
                inert_until = p + 2;
            }
            break;
        case '`': {
            if (!(mask & IM_CODE)) break;
            isize j = p + 1;
            while (j < hi && d[j] == '`') j += 1;
            NLR_FLUSH();
            NLR_PUSH(((Token){(u32)p, (u32)(j - p), (u8)TOK_CODE, 0, {0}}));
            text_start = j;
            break;
        }
        case '*': case '_': {
            if (!(mask & IM_EMPH)) break;
            isize j = p + 1;
            while (j < hi && d[j] == ch) j += 1;
            u8 prev = p > 0 ? d[p - 1] : 0;   // absolute: sees the real predecessor
            u8 next = j < n ? d[j] : 0;        // (dead prefix / seam '\n'), as the
            b32 can_open = next != 0 && !char_is_space(next);   // original lex did
            b32 can_close = prev != 0 && !char_is_space(prev);
            b32 word_open = can_open && is_word_char(prev);
            b32 word_close = can_close && is_word_char(next);
            if (can_open || can_close) {
                NLR_FLUSH();
                u8 fl = (u8)((can_open ? TOKF_CAN_OPEN : 0) | (can_close ? TOKF_CAN_CLOSE : 0)
                           | (word_open ? TOKF_WORD_OPEN : 0) | (word_close ? TOKF_WORD_CLOSE : 0));
                u8 kind = ((j - p) % 2 == 0) ? (u8)TOK_STRONG : (u8)TOK_EMPH;
                NLR_PUSH(((Token){(u32)p, (u32)(j - p), kind, fl, {0}}));
                text_start = j;
            } else {
                inert_until = j;
            }
            break;
        }
        case '!':
            if ((mask & IM_LINK) && p + 1 < hi && d[p + 1] == '[') {
                NLR_FLUSH();
                NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_BANG, 0, {0}}));
                text_start = p + 1;
            }
            break;
        case '<': {
            if (!(mask & IM_ANGLE)) break;
            // Line end is stable between consecutive '<' on the same line; p only
            // advances, so recompute only when it crosses the cached boundary.
            if (p >= line_end) {
                line_end = find_any4(d, p + 1, hi, '\n', '\n', '\n', '\n');
            }
            isize le = line_end;
            u8 akind = 0;
            isize alen = scan_angle(d, p, le, &akind);
            if (alen) {
                NLR_FLUSH();
                NLR_PUSH(((Token){(u32)p, (u32)alen, akind, 0, {0}}));
                text_start = p + alen;
            } else if (p + 1 < hi && d[p + 1] != ' ' && d[p + 1] != '\t' && d[p + 1] != '\n') {
                NLR_FLUSH();
                NLR_PUSH(((Token){(u32)p, 1, (u8)TOK_ANGLE_OPEN, 0, {0}}));
                text_start = p + 1;
            }
            break;
        }
        case '[': case ']': case '(': case ')': case '{': case '}': {
            int is_curly = ch == '{' || ch == '}';
            if (!(mask & (is_curly ? IM_CURLY : IM_LINK))) break;
            static const u8 one[128] = {
                ['['] = TOK_LINK_OPEN,  [']'] = TOK_LINK_CLOSE,
                ['('] = TOK_PAREN_OPEN, [')'] = TOK_PAREN_CLOSE,
                ['{'] = TOK_CURLY_OPEN, ['}'] = TOK_CURLY_CLOSE,
            };
            NLR_FLUSH();
            NLR_PUSH(((Token){(u32)p, 1, one[ch], 0, {0}}));
            text_start = p + 1;
            break;
        }
        default:
            break; // not reached: the special set only stops on the cases above
        }
    }
    if (text_start < hi)
        NLR_PUSH(((Token){(u32)text_start, (u32)(hi - text_start), (u8)TOK_TEXT, 0, {0}}));
#undef NLR_FLUSH
#undef NLR_PUSH
    return count;
}

static void resolve_segs(Node *node, String input, const Seg *segs, isize s0, isize nseg,
                             int allow_break, Arena *a, Arena *scratch,
                             const u64 *doc_sp, const u64 *nl, DocSrc *ds) {
    if (nseg <= 0) return;
    isize sum = 0;
    for (isize s = 0; s < nseg; s += 1) sum += segs[s0 + s].len;
    Arena *sa = scratch ? scratch : a;
    Token *t = arena_alloc_nozero(sa, (2 * sum + 2 * nseg + 2) * (isize)sizeof(Token));
    if (!t) return;

    isize count = 0;
    for (isize s = 0; s < nseg; s += 1) {
        const Seg *sg = &segs[s0 + s];
        if (s) {
            const Seg *pr = &segs[s0 + s - 1];
            isize nlpos = pr->off + pr->len; // the '\n' that ended the prior line
            t[count++] = (Token){(u32)nlpos, 1, (u8)TOK_TEXT, (u8)TOKF_SEAM, {0}};
        }
        count = scan_inline(input, sg->off, sg->len, doc_sp, t, count, s > 0, IM_ALL);
    }
    Graf g = {input.data, 0, t, count, input.len, doc_sp};

    if (nseg > 1 && !graf_zero_copy_ok(input.data, input.len, t, count)) {
        isize total = nseg - 1;
        for (isize s = 0; s < nseg; s += 1) total += segs[s0 + s].len;
        u8 *buf = arena_alloc_nozero(a, total > 0 ? total : 1);
        u64 *lsp = arena_alloc_nozero(sa, (((total > 0 ? total : 1) + 63) >> 6) * (isize)sizeof(u64));
        if (buf && lsp) {
            isize bn = 0;
            for (isize s = 0; s < nseg; s += 1) {
                if (s) buf[bn++] = '\n';
                const Seg *sg = &segs[s0 + s];
                __builtin_memcpy(buf + bn, input.data + sg->off, sg->len);
                bn += sg->len;
            }
            leaf_sp(buf, bn, lsp);
            String cb = {buf, bn};
            isize c2 = scan_inline(cb, 0, bn, lsp, t, 0, 0, IM_ALL);
            g = (Graf){buf, 0, t, c2, bn, lsp};

            // Registry push (additive, see CopyMap above): record this copy so
            // md_flatten_arena can translate any AST StrSlice landing inside it
            // back to real document offsets. segs+s0/nseg is the exact sub-array
            // this copy was joined from (in document coordinates); pseg (the
            // caller's backing array) is parse-arena allocated and outlives
            // parsing, so pointing into it here is safe.
            if (ds) {
                CopyMap *cm = arena_alloc(a, sizeof(CopyMap));
                if (cm) {
                    cm->buf = buf;
                    cm->buf_len = bn;
                    cm->segs = segs + s0;
                    cm->nseg = nseg;
                    cm->next = ds->copies;
                    ds->copies = cm;
                }
            }
        }
    }

    graf_trim(&g);
    Parser pp = {0};
    pp.arena = a;
    pp.scratch = sa;
    Node *r = resolve_tokens(&pp, g, IM_ALL);
    if (r) node->first_child = r->first_child;

    if (allow_break && nl) {
        const u8 *d = input.data;
        isize lo = segs[s0].off, hi = segs[s0 + nseg - 1].off + segs[s0 + nseg - 1].len;
        for (isize p = bits_next(nl, lo, hi); p < hi; p = bits_next(nl, p + 1, hi)) {
            if (p >= 2 && d[p - 1] == ' ' && d[p - 2] == ' ') { para_break_pass(a, node); break; }
        }
    }
}

static int atx(String rest, int *level, isize *hs, isize *he) {
    isize i = 0;
    while (i < rest.len && i < 3 && rest.data[i] == ' ') i += 1; // <=3 lead spaces
    isize h = i;
    while (h < rest.len && rest.data[h] == '#') h += 1;
    isize run = h - i;
    if (run < 1 || run > 6) return 0;
    if (h < rest.len && rest.data[h] != ' ' && rest.data[h] != '\t') return 0;
    isize cs = h;
    while (cs < rest.len && (rest.data[cs] == ' ' || rest.data[cs] == '\t')) cs += 1;
    isize ce = rest.len;
    while (ce > cs && (rest.data[ce - 1] == ' ' || rest.data[ce - 1] == '\t')) ce -= 1;
    while (ce > cs && rest.data[ce - 1] == '#') ce -= 1;
    while (ce > cs && (rest.data[ce - 1] == ' ' || rest.data[ce - 1] == '\t')) ce -= 1;
    *level = (int)run;
    *hs = cs;
    *he = ce;
    return 1;
}

static isize list_marker(String content, int *ordered, u8 *bullet_ch, int *is_one) {
    if (content.len >= 2 &&
        (content.data[0] == '-' || content.data[0] == '*' || content.data[0] == '+') &&
        (content.data[1] == ' ' || content.data[1] == '\t')) {
        *ordered = 0;
        *bullet_ch = content.data[0];
        *is_one = 0;
        return 2;
    }
    isize i = 0;
    while (i < content.len && char_is_digit(content.data[i])) i += 1;
    if (i > 0 && i + 1 < content.len && content.data[i] == '.' &&
        (content.data[i + 1] == ' ' || content.data[i + 1] == '\t')) {
        *ordered = 1;
        *bullet_ch = 0;
        *is_one = (i == 1 && content.data[0] == '1');
        return i + 2;
    }
    return 0;
}

static int block_starter(String content, isize rcs, const u8 *d, isize abs_cs, isize le) {
    if (content.len == 0 || rcs >= 4) return 0;
    u8 f = content.data[0];
    if (f == '>') return 1;                              // TOK_QUOTE
    if ((f == '-' || f == '*' || f == '_') && is_hr(d, abs_cs, le)) return 1; // TOK_HR
    { int lvl; isize hs, he; if (f == '#' && atx(content, &lvl, &hs, &he)) return 1; } // TOK_ATX
    { int o, one; u8 bc; if (list_marker(content, &o, &bc, &one)) return 1; } // BULLET/ORDERED
    if (f == '`' && rcs == 0) {                          // TOK_FENCE: 3+ ticks, none after
        isize i = 0;
        while (i < content.len && content.data[i] == '`') i += 1;
        if (i >= 3) {
            isize j = i;
            while (j < content.len && content.data[j] != '`') j += 1;
            if (j >= content.len) return 1;
        }
    }
    return 0;
}

static int list_interrupts(String content) {
    int o = 0, one = 0; u8 bc = 0;
    isize m = list_marker(content, &o, &bc, &one);
    if (!m) return 0;
    isize i = m;
    while (i < content.len && (content.data[i] == ' ' || content.data[i] == '\t')) i += 1;
    if (i >= content.len) return 0; // empty item does not interrupt
    if (o && !one) return 0;        // only "1." interrupts
    return 1;
}

static Node *parse_doc(String input, const u64 *nl, const u64 *stop,
                           const u64 *doc_sp, Arena *a, Arena *scratch) {
    const u8 *d = input.data;
    isize n = input.len;
    Node *doc = node_create(a, NODE_DOC);
    if (!doc) return NULL;
    DocSrc *ds = arena_alloc(a, sizeof *ds);
    if (!ds) return NULL;
    ds->base = d; ds->len = n; ds->esc_bits = NULL; ds->refs = NULL; ds->has_refs = 0; ds->arena = a;
    doc->src = ds;

    isize words = (n + 63) >> 6; if (words == 0) words = 1;
    isize lines = 1;
    for (isize w = 0; w < words; w += 1) lines += __builtin_popcountll(nl[w]);
    Seg *pseg = arena_alloc_nozero(a, (lines + 1) * (isize)sizeof(Seg));
    if (!pseg) return doc;
    isize np = 0;

    Container stk[CONT_MAX];
    int depth = 0;
    Node *root_tail = NULL;
    Node *para = NULL;
    isize para_s0 = 0;
    Node *code = NULL, *code_tail = NULL;   // open indented code block
    int code_blanks = 0;                    // pending interior blanks
    Node *fence = NULL, *fence_tail = NULL; // open fenced code block
    int fence_depth = 0, fence_blanks = 0, fence_count = 0;
    void *sb = scratch->ptr;

#define CUR      (depth > 0 ? stk[depth - 1].node : doc)
#define CUR_TAIL (depth > 0 ? &stk[depth - 1].tail : &root_tail)
#define FLUSH_PARA() do { \
    if (para) { scratch->ptr = sb; \
        resolve_segs(para, input, pseg, para_s0, np - para_s0, 1, a, scratch, doc_sp, nl, ds); \
        para = NULL; } } while (0)

    isize pos = 0;
    while (pos < n) {
        if (a->oom) break;
        isize le = bits_next(nl, pos, n);
        String line = {(u8 *)d + pos, le - pos};
        isize adv = le < n ? le + 1 : n; // next line start

        isize off = 0;
        int matched = depth > 0 ? match_prefix(stk, depth, line, &off) : 0;
        String rest = {line.data + off, line.len - off};

        // ---- open fenced code block: raw content until the closing fence ------
        if (fence) {
            if (matched >= fence_depth) {
                isize k = 0;
                while (k < rest.len && rest.data[k] == ' ') k += 1;
                isize i = k;
                while (i < rest.len && rest.data[i] == '`') i += 1;
                b32 closing = (i - k) >= fence_count;
                for (isize j = i; closing && j < rest.len; j += 1)
                    if (rest.data[j] != ' ' && rest.data[j] != '\t') closing = 0;
                if (closing) { fence = NULL; fence_blanks = 0; pos = adv; continue; }
                if (rest.len == 0) { fence_blanks += 1; pos = adv; continue; }
                while (fence_blanks > 0) {
                    node_link_child(fence, &fence_tail, node_create_text(a, S("\n")));
                    fence_blanks -= 1;
                }
                String chunk = {rest.data, rest.len};
                if (le < n) chunk.len += 1; // adopt the source '\n'
                node_link_child(fence, &fence_tail, node_create_text(a, chunk));
                if (le >= n) node_link_child(fence, &fence_tail, node_create_text(a, S("\n")));
                pos = adv;
                continue;
            }
            // Under-matched prefix: a blank is an interior blank (fence spans
            // it); a non-blank under-match means the prefix broke — close and
            // reprocess the line below.
            if (is_blank(rest)) { fence_blanks += 1; pos = adv; continue; }
            fence = NULL;
            fence_blanks = 0;
        }

        // ---- blank line: flush; close blockquotes we no longer match ----------
        if (is_blank(rest)) {
            FLUSH_PARA();
            int mq = 0, oq = 0;
            for (int k = 0; k < matched; k += 1) mq += stk[k].kind == C_QUOTE;
            for (int k = 0; k < depth; k += 1) oq += stk[k].kind == C_QUOTE;
            if (mq < oq) {
                int seen = 0, target = 0;
                for (int k = 0; k < depth; k += 1)
                    if (stk[k].kind == C_QUOTE && ++seen == mq + 1) { target = k; break; }
                while (depth > target) cont_pop(stk, &depth);
                code = NULL;
                code_blanks = 0;
            } else if (code) {
                code_blanks += 1; // indented code suspends across blanks
            }
            // Remember the blank for the innermost list: ratified as interior
            // (=> loose) if more content follows, dropped at close otherwise.
            for (int k = depth - 1; k >= 0; k -= 1) {
                if (stk[k].kind == C_LIST) { stk[k].blank_pending = 1; break; }
            }
            pos = adv;
            continue;
        }

        // ---- unmatched containers: sibling item / lazy continuation / close ---
        if (matched < depth) {
            Container *uc = &stk[matched];
            isize cs0 = 0;
            while (cs0 < rest.len && (rest.data[cs0] == ' ' || rest.data[cs0] == '\t')) cs0 += 1;
            String c0 = {rest.data + cs0, rest.len - cs0};
            int mo = 0, mone = 0; u8 mbc = 0;
            isize mlen = c0.len ? list_marker(c0, &mo, &mbc, &mone) : 0;
            if (uc->kind == C_ITEM && mlen && !is_hr(d, (isize)(c0.data - d), le)) {
                // Sibling item: any marker continues the same list (Markdown.pl).
                // HR guard: `* * *` / `- - -` parse as a marker + content but are
                // thematic breaks (HR wins over bullet), not sibling items.
                while (depth > matched) cont_pop(stk, &depth);
                FLUSH_PARA();
                code = NULL;
                code_blanks = 0;
                Container *lc = &stk[depth - 1]; // the C_LIST under the popped item
                if (lc->blank_pending) { lc->node->list_meta.loose = 1; lc->blank_pending = 0; }
                Node *item = node_create(a, NODE_LIST_ITEM);
                if (!item) { pos = adv; continue; }
                node_link_child(lc->node, &lc->tail, item);
                stk[depth++] = (Container){C_ITEM, 0, item, NULL};
                rest = (String){c0.data + mlen, c0.len - mlen};
                goto redispatch;
            }
            if (para && (uc->kind == C_QUOTE ||
                         !block_starter(c0, cs0, d, (isize)(c0.data - d), le))) {
                // Lazy continuation into the open paragraph.
                isize s0 = (isize)(c0.data - d);
                pseg[np++] = (Seg){(u32)s0, (u32)(le - s0)};
                pos = adv;
                continue;
            }
            while (depth > matched) cont_pop(stk, &depth);
            while (depth > 0 && stk[depth - 1].kind == C_LIST) cont_pop(stk, &depth);
            FLUSH_PARA();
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

    redispatch:;
        // ---- open new blockquote levels ---------------------------------------
        for (;;) {
            int q = scan_quote(rest, 0);
            if (q == 0) break;
            FLUSH_PARA();
            code = NULL;
            code_blanks = 0;
            if (depth >= CONT_MAX) break;
            Node *bq = node_create(a, NODE_BLOCKQUOTE);
            if (!bq) break;
            node_link_child(CUR, CUR_TAIL, bq);
            stk[depth++] = (Container){C_QUOTE, 0, bq, NULL};
            rest = (String){rest.data + q, rest.len - q};
        }

        Node *cur = CUR;
        Node **cur_tail = CUR_TAIL;

        // prefix-only quote line ("> " with nothing after)
        {
            isize b0 = 0;
            while (b0 < rest.len && (rest.data[b0] == ' ' || rest.data[b0] == '\t')) b0 += 1;
            if (b0 >= rest.len) { FLUSH_PARA(); pos = adv; continue; }
        }

        // rest's absolute content start (leading ws stripped) for seg building.
        // rbase is rest's absolute offset — rest.data was advanced past any new
        // blockquote markers, so offsets must derive from it, not pos+off.
        isize rbase = (isize)(rest.data - d);
        isize rcs = 0;
        while (rcs < rest.len && (rest.data[rcs] == ' ' || rest.data[rcs] == '\t')) rcs += 1;
        isize abs_cs = rbase + rcs;                     // content start in input
        String content = {rest.data + rcs, rest.len - rcs};

        // ---- indented code: >= 4 columns (tab-aware) with no open paragraph ---
        if (rcs > 0 && !para) { // first-byte gate: only ws-led lines can qualify
            isize col;
            scan_ws(d, n, rbase, &col);
            if (col >= 4) {
                if (!code) {
                    code = node_create(a, NODE_CODE_BLOCK);
                    if (!code) { pos = adv; continue; }
                    code_tail = NULL;
                    node_link_child(cur, cur_tail, code);
                    code_blanks = 0;
                }
                while (code_blanks > 0) {
                    node_link_child(code, &code_tail, node_create_text(a, S("\n")));
                    code_blanks -= 1;
                }
                isize j = rbase + indent_unit(d, rbase, n); // trim one unit
                String chunk = {(u8 *)d + j, le - j};
                if (le < n) chunk.len += 1; // adopt the source '\n'
                node_link_child(code, &code_tail, node_create_text(a, chunk));
                if (le >= n) node_link_child(code, &code_tail, node_create_text(a, S("\n")));
                pos = adv;
                continue;
            }
        }
        code = NULL;
        code_blanks = 0;

        // ---- fence opener: 3+ backticks at content indent 0, none after -------
        // (info string is discarded — current behavior)
        if (rcs == 0 && content.data[0] == '`') {
            isize i = 0;
            while (i < content.len && content.data[i] == '`') i += 1;
            if (i >= 3) {
                b32 valid = 1;
                for (isize j = i; j < content.len; j += 1)
                    if (content.data[j] == '`') { valid = 0; break; }
                if (valid) {
                    FLUSH_PARA();
                    fence = node_create(a, NODE_CODE_BLOCK);
                    if (fence) {
                        fence_tail = NULL;
                        node_link_child(cur, cur_tail, fence);
                        fence_depth = depth;
                        fence_blanks = 0;
                        fence_count = (int)i;
                    }
                    pos = adv;
                    continue;
                }
            }
        }

        // ---- HTML block: top level only, block-tag whitelist / '<!' -----------
        // (Inside containers, or for inline-level tags, the line is a paragraph
        // and its tags resolve as inline HTML spans.)
        if (depth == 0 && rcs <= 3 && content.data[0] == '<' &&
            is_html_block_start(d, abs_cs, n)) {
            FLUSH_PARA();
            isize hpos = abs_cs;
            Node *html = parse_html_block(a, input, nl, abs_cs, &hpos);
            if (html) node_link_child(cur, cur_tail, html);
            pos = hpos;
            continue;
        }

        // ---- link reference definitions ---------------------------------------
        // Content starts with '[' (<=3 lead spaces). parse_link_def handles the
        // bare-url-title-on-next-line case (used_next) and rejects >=4-space
        // indent (indented code). Consecutive defs group into one NODE_REF_DEFS.
        {
            String defline = {(u8 *)d + rbase, le - rbase};
            isize lead = 0;
            while (lead < defline.len && lead < 4 && defline.data[lead] == ' ') lead += 1;
            // Pre-reject: parse_link_def (and the next-line lookahead below) needs
            // a `]` immediately followed by `:` on this line; without one it always
            // fails. Reference-style link lines (`[text][id]`) start with `[` and
            // hit this path in prose — skip the lookahead+parse when no `]:`.
            int has_colon = 0;
            if (lead < defline.len && defline.data[lead] == '[') {
                isize qend = defline.len - 1; // last q with q+1 still in range
                isize q = lead + 1;
                while (q < qend) {
                    q = find_any4(defline.data, q, qend, ']', ']', ']', ']');
                    if (q >= qend) break;
                    if (defline.data[q + 1] == ':') { has_colon = 1; break; }
                    q += 1;
                }
            }
            if (has_colon) {
                String id, url, title; int used_next = 0;
                String nx = {0};
                isize a2 = le < n ? le + 1 : n;
                if (a2 < n) {
                    isize e2 = bits_next(nl, a2, n);
                    String l2 = {(u8 *)d + a2, e2 - a2};
                    isize o2 = 0; int m2 = depth > 0 ? match_prefix(stk, depth, l2, &o2) : 0;
                    if (m2 == depth) nx = (String){l2.data + o2, l2.len - o2};
                }
                if (parse_link_def(defline, nx, &id, &url, &title, &used_next)) {
                    FLUSH_PARA();
                    ds->has_refs = 1;
                    Node *refs = node_create(a, NODE_REF_DEFS);
                    Node *refs_tail = NULL;
                    if (refs) node_link_child(cur, cur_tail, refs);
                    isize p2 = pos;
                    for (;;) {
                        if (refs) {
                            Node *def = node_create(a, NODE_REF_DEF);
                            if (def) {
                                def->raw_text = id;
                                LinkData *ld = node_link_data(a, def);
                                if (ld) { ld->url = url; ld->title = title; }
                                node_link_child(refs, &refs_tail, def);
                            }
                        }
                        { isize e = bits_next(nl, p2, n); p2 = e < n ? e + 1 : n; }
                        if (used_next) { isize e = bits_next(nl, p2, n); p2 = e < n ? e + 1 : n; }
                        if (p2 >= n) break;
                        isize e4 = bits_next(nl, p2, n);
                        String ll = {(u8 *)d + p2, e4 - p2};
                        isize oo = 0; int mm = depth > 0 ? match_prefix(stk, depth, ll, &oo) : 0;
                        if (mm < depth) break;
                        String rr = {ll.data + oo, ll.len - oo};
                        if (is_blank(rr)) break;
                        isize s2 = 0;
                        while (s2 < rr.len && s2 < 4 && rr.data[s2] == ' ') s2 += 1;
                        if (!(s2 < rr.len && rr.data[s2] == '[')) break;
                        String nn2 = {0};
                        isize a3 = e4 < n ? e4 + 1 : n;
                        if (a3 < n) {
                            isize e3 = bits_next(nl, a3, n);
                            String l3 = {(u8 *)d + a3, e3 - a3};
                            isize o3 = 0; int m3 = depth > 0 ? match_prefix(stk, depth, l3, &o3) : 0;
                            if (m3 == depth) nn2 = (String){l3.data + o3, l3.len - o3};
                        }
                        if (!parse_link_def(rr, nn2, &id, &url, &title, &used_next)) break;
                    }
                    pos = p2;
                    continue;
                }
            }
        }

        // ---- thematic break ----------------------------------------------------
        u8 f0 = content.data[0];
        if ((f0 == '*' || f0 == '_' || (f0 == '-' && !para)) &&
            is_hr(d, abs_cs, le)) {
            FLUSH_PARA();
            Node *hr = node_create(a, NODE_HR);
            if (hr) node_link_child(cur, cur_tail, hr);
            pos = adv;
            continue;
        }

        // ---- list opener: marker at content start => NODE_LIST + first item ----
        {
            int lo = 0, lone = 0; u8 lbc = 0;
            isize lm = list_marker(content, &lo, &lbc, &lone);
            if (lm && depth + 2 <= CONT_MAX) {
                FLUSH_PARA();
                Node *list = node_create(a, NODE_LIST);
                Node *item = list ? node_create(a, NODE_LIST_ITEM) : NULL;
                if (!item) { pos = adv; continue; }
                list->list_meta.ordered = lo;
                list->level = lo ? 0 : lbc; // bullet char for the formatter
                node_link_child(cur, cur_tail, list);
                stk[depth] = (Container){C_LIST, 0, list, NULL};
                node_link_child(list, &stk[depth].tail, item);
                depth += 1;
                stk[depth++] = (Container){C_ITEM, 0, item, NULL};
                rest = (String){content.data + lm, content.len - lm};
                goto redispatch;
            }
        }

        // ---- setext underline: current line becomes a header (matches the
        //      current parser: any open paragraph is flushed separately first) --
        // First-byte gate: an underline line can only start with '=', '-', ws
        // (indent/prefix), or '>' (quoted). Anything else skips the lookahead.
        if (adv < n && (d[adv] == '=' || d[adv] == '-' || d[adv] == ' ' ||
                        d[adv] == '\t' || d[adv] == '>')) {
            isize le2 = bits_next(nl, adv, n);
            String l2 = {(u8 *)d + adv, le2 - adv};
            isize off2 = 0;
            int m2 = depth > 0 ? match_prefix(stk, depth, l2, &off2) : 0;
            if (m2 == depth) {
                String r2 = {l2.data + off2, l2.len - off2};
                isize c2 = 0;
                while (c2 < r2.len && (r2.data[c2] == ' ' || r2.data[c2] == '\t')) c2 += 1;
                String u2 = {r2.data + c2, r2.len - c2};
                while (u2.len > 0 && (u2.data[u2.len - 1] == ' ' || u2.data[u2.len - 1] == '\t')) u2.len -= 1;
                int lvl = setext_underline(u2);
                if (lvl > 0) {
                    FLUSH_PARA();
                    Node *h = node_create(a, NODE_HEADER);
                    if (h) {
                        h->level = (u8)lvl;
                        isize he = le;
                        while (he > abs_cs && (d[he - 1] == ' ' || d[he - 1] == '\t')) he -= 1;
                        Seg s = {(u32)abs_cs, (u32)(he - abs_cs)};
                        scratch->ptr = sb;
                        resolve_segs(h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, ds);
                        node_link_child(cur, cur_tail, h);
                    }
                    pos = le2 < n ? le2 + 1 : n; // consume both lines
                    continue;
                }
            }
        }

        // ---- ATX header --------------------------------------------------------
        if (f0 == '#') {
            int lvl; isize hs, he;
            if (atx(rest, &lvl, &hs, &he)) {
                FLUSH_PARA();
                Node *h = node_create(a, NODE_HEADER);
                if (h) {
                    h->level = (u8)lvl;
                    Seg s = {(u32)(rbase + hs), (u32)(he - hs)};
                    scratch->ptr = sb;
                    resolve_segs(h, input, &s, 0, 1, 0, a, scratch, doc_sp, nl, ds);
                    node_link_child(cur, cur_tail, h);
                }
                pos = adv;
                continue;
            }
        }

        // ---- paragraph: open (linked now) + append this line's content seg ----
        if (!para) {
            para = node_create(a, NODE_PARAGRAPH);
            if (!para) { pos = adv; continue; }
            node_link_child(cur, cur_tail, para);
            para_s0 = np;
        }
        pseg[np++] = (Seg){(u32)abs_cs, (u32)(le - abs_cs)};
        pos = adv;

        // At depth 0 a paragraph is blank-delimited (Markdown.pl): swallow every
        // following non-blank line as content — glued block starters (#, >, ---,
        // [id]:, ...) become literal text; only a blank line or an interrupting
        // list marker ends it. (Setext is already handled above, on the FRESH
        // line before it becomes a paragraph.) Inside containers, continuation is
        // line-by-line via the main loop, so block starters interrupt there.
        //
        // Stop-map jump: a letter-start line can never be blank, a marker, or an
        // underline — a run of them is provably all continuation, so swallow the
        // whole run in one bits_next hop (extending the open seg keeps the '\n's
        // as soft-break content). Sound under-approximation: stop bits mark every
        // newline whose next byte is NOT [A-Za-z].
        if (depth == 0) {
            if (stop) {
                isize S = bits_next(stop, le, n);
                if (S > le) { pseg[np - 1].len = (u32)(S - pseg[np - 1].off); pos = S < n ? S + 1 : n; }
            }
            while (pos < n) {
                isize le2 = bits_next(nl, pos, n);
                String l2 = {(u8 *)d + pos, le2 - pos};
                if (is_blank(l2)) break;
                isize cs = 0;
                while (cs < l2.len && (l2.data[cs] == ' ' || l2.data[cs] == '\t')) cs += 1;
                isize s0 = pos + cs;
                String c2 = {(u8 *)d + s0, le2 - s0};
                if (list_interrupts(c2)) break; // bullet / "1." with content
                pseg[np++] = (Seg){(u32)s0, (u32)(le2 - s0)};
                if (stop) {
                    isize S = bits_next(stop, le2, n);
                    if (S > le2) { pseg[np - 1].len = (u32)(S - pseg[np - 1].off); le2 = S; }
                }
                pos = le2 < n ? le2 + 1 : n;
            }
        }
    }
    FLUSH_PARA();
    while (depth > 0) cont_pop(stk, &depth); // propagate loose on open lists
#undef CUR
#undef CUR_TAIL
#undef FLUSH_PARA
    return doc;
}

// ----------------------------------------------------------------------------
// Public entry: scan substrate + block pass. Scratch (transient per-leaf token
// arrays) is carved from the tail of the caller's arena buffer; parse output
// (the Node tree + substrate bitmaps) uses the head. The split is 1/4 tail for
// scratch — scratch peak is one leaf's token array, dwarfed by the tree.
// ----------------------------------------------------------------------------
Node *md_parse(String input, void *arena_buf, isize arena_size) {
    isize scratch_size = arena_size / 4;
    isize main_size = arena_size - scratch_size;
    Arena *arena = arena_init(arena_buf, main_size);
    Arena *scratch = arena_init((char *)arena_buf + main_size, scratch_size);
    if (!arena || !scratch) return NULL;
    NlStop ns = scan_nl_stop(input, arena);
    if (!ns.nl) return NULL;
    Node *doc = parse_doc(input, ns.nl, ns.stop, ns.sp, arena, scratch);
    if (arena->oom || scratch->oom) return NULL;
    return doc;
}

#endif // PARSER_C

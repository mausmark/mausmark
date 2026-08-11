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
    TOK_CURLY_OPEN, // `{` a matched pair becomes NODE_CUSTOM, holding the bytes
    TOK_CURLY_CLOSE,// `}` between them verbatim (see custom_span_at)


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
    IM_CURLY = 16,  // { }  custom spans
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

// List-item prefix: indent_unit plus the item's guarded 1-3-space fallback,
// sharing one scan so partial continuations do not walk their spaces twice.
static inline isize item_indent(const u8 *d, isize pos, isize e, u8 partial) {
    isize i = pos;
    while (i - pos < 4 && i < e && d[i] == ' ') i += 1;
    isize sp = i - pos;
    if (sp == 4) return sp;
    if (i < e && d[i] == '\t') return sp + 1;
    return partial < 4 && sp >= partial ? sp : 0;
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

// NodeType, REF_*, JOIN_* and AUX_* live in parser.h: they are the vocabulary a
// consumer needs to interpret MdNode's `type`, `level` and `aux`, and the flat
// array is useless without them.

typedef struct {
    String url;
    String title;
    String label;           // reference id for a full reference link; else empty
} LinkData;                 // NODE_LINK, NODE_IMAGE, NODE_REF_DEF

// Longest run one node can address (text_len is 16-bit). Content past it is
// emitted as several chunks, sound only for split-eligible types -- and those
// are the only ones that can produce a run this long.
enum { CHUNK_MAX = 65535 };

// The parser emits MdNode records straight into the arena head, in preorder.
// There are no child or sibling pointers: a node appended while another is open
// IS its child, and node_close records where each subtree ended. `Node` is a
// local alias so this file reads as it always has.
typedef MdNode Node;

// Everything the parse accumulates that is not a node.
typedef struct {
    Arena *a;
    isize n;                // nodes emitted so far == the next node's index
    const u8 *doc;          // document base; every text field is an offset into it
    isize doc_len;
    int has_refs;           // >=1 link reference definition present
} Emit;

// -----------------------------------------------------------------------------
// AST helpers.
// -----------------------------------------------------------------------------
// Index of a node in the arena-head array, and the count emitted so far.
static inline isize node_index(const Arena *a, const Node *n) {
    return (isize)(n - (const Node *)a->base);
}
// The running node count. Kept as a counter rather than re-derived from the
// arena pointers: it is read on every create and every subtree close, which on
// container-dense input is a few thousand times per document.
static inline isize node_total(const Emit *e) { return e->n; }

// A record is 16 bytes: build it whole and store it once rather than filling
// seven fields over pre-zeroed memory.
static inline Node *node_create(Emit *e, NodeType type) {
    Node *n = arena_alloc_nozero(e->a, sizeof(Node));
    if (!n) return NULL;
    e->n += 1;
    *n = (MdNode){.type = (u8)type, .skip = (i32)e->n}; // a leaf
    return n;
}

// The node's subtree is complete: everything emitted since it was created is a
// descendant, so one past the last of them is one past its subtree.
static inline void node_close(Emit *e, Node *n) {
    if (n) n->skip = (i32)e->n;
}

// Record a document slice on a node. Every string reaching here is already in
// document coordinates (the parser translates its copy buffer at emit time).
static inline void node_set_text(Emit *e, Node *n, String s) {
    if (!n) return;
    if (!s.data || s.len <= 0) { n->text_off = 0; n->text_len = 0; return; }
    n->text_off = (u32)(s.data - e->doc);
    n->text_len = (u16)(s.len > CHUNK_MAX ? CHUNK_MAX : s.len);
}

static Node *node_create_text(Emit *e, String text) {
    Node *n = node_create(e, NODE_TEXT);
    node_set_text(e, n, text);
    return n;
}

// A TEXT node carrying a join code (see above).
static Node *node_create_join(Emit *e, String text, u8 join) {
    Node *n = node_create_text(e, text);
    if (n) n->level = join;
    return n;
}

// Nodes are appended in preorder, so a node created while its parent is open is
// already that parent's child -- there is nothing to link. This makes the
// former linking call sites read as what they now are: create-and-place.
#define NODE_APPEND(expr) ((void)(expr))

// Emit one of a link's parts as a child of the currently-open LINK / IMAGE /
// REF_DEF. Empty is not emitted at all, so the absence of a NODE_TITLE child and
// an empty title are the same thing -- which is what the renderers already test
// for. These must be emitted before any content child (link text, image alt), so
// that a walk skipping the leading field run finds all of them; see
// link_fields_end in render.c.
static void emit_link_field(Emit *e, NodeType type, String s) {
    if (!s.data || s.len <= 0) return;
    Node *n = node_create(e, type);
    node_set_text(e, n, s);
}

// A link's parts, in the fixed order NODE_URL, NODE_TITLE, NODE_LABEL. Callers
// pass an empty String for whichever the source did not have.
static void emit_link_fields(Emit *e, String url, String title, String label) {
    emit_link_field(e, NODE_URL, url);
    emit_link_field(e, NODE_TITLE, title);
    emit_link_field(e, NODE_LABEL, label);
}

// Slice of a node's text, for the few places that read it back.
static inline String emit_node_text(const Emit *e, const Node *n) {
    return (String){(u8 *)e->doc + n->text_off, n->text_len};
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
#ifndef MAUSMARK_AST_ONLY
static LinkRef *lookup_ref(LinkRef *head, String id) {
    for (LinkRef *r = head; r; r = r->next) {
        if (str_eq_ci(r->id, id)) return r;
    }
    return NULL;
}
#endif

// -----------------------------------------------------------------------------
// AST-only public API.
// -----------------------------------------------------------------------------
isize md_node_size(void) { return (isize)sizeof(MdNode); }

isize md_node_count(MdDoc *doc) { return doc ? doc->node_count : 0; }

void md_free(MdDoc *doc) {
    (void)doc; // arena-allocated; the caller owns the buffer
}

// -----------------------------------------------------------------------------
// Structural equality (round-trip verification for the `format` renderer).
//
// Node boundaries inside a run of consecutive same-type chunks are NOT
// significant: the parser splits a run at a soft-wrap seam or a 65535-byte
// boundary, and re-parsing the formatter's output may split it differently. So
// runs of TEXT compare as concatenated *logical* bytes, where a chunk's logical
// bytes are its join byte (JOIN_*) followed by its slice -- "code" plus a
// JOIN_NL chunk must equal a single "code\n".
// -----------------------------------------------------------------------------
static inline isize md_join_len(const MdNode *n) { return n->level == JOIN_NONE ? 0 : 1; }

static inline u8 md_byte_at(const MdDoc *d, const MdNode *n, isize i) {
    isize j = md_join_len(n);
    if (i < j) return n->level == JOIN_SPACE ? (u8)' ' : (u8)'\n';
    return d->base[n->text_off + (i - j)];
}

static inline isize md_logical_len(const MdNode *n) { return md_join_len(n) + n->text_len; }

// Compare the maximal TEXT runs starting at *ia / *ib within their parents,
// advancing each past its run. Returns 0 on mismatch.
static int md_text_run_eq(MdDoc *da, isize *ia, isize ea, MdDoc *db, isize *ib, isize eb) {
    isize a = *ia, b = *ib, oa = 0, ob = 0;
    for (;;) {
        while (a < ea && da->nodes[a].type == NODE_TEXT && oa >= md_logical_len(&da->nodes[a])) { a += 1; oa = 0; }
        while (b < eb && db->nodes[b].type == NODE_TEXT && ob >= md_logical_len(&db->nodes[b])) { b += 1; ob = 0; }
        int ina = a < ea && da->nodes[a].type == NODE_TEXT;
        int inb = b < eb && db->nodes[b].type == NODE_TEXT;
        if (!ina && !inb) break;
        if (!ina || !inb) { *ia = a; *ib = b; return 0; }
        if (md_byte_at(da, &da->nodes[a], oa) != md_byte_at(db, &db->nodes[b], ob)) {
            *ia = a; *ib = b; return 0;
        }
        oa += 1; ob += 1;
    }
    *ia = a; *ib = b;
    return 1;
}

static int md_node_eq(MdDoc *da, isize ia, MdDoc *db, isize ib);

static int md_children_eq(MdDoc *da, isize pa, MdDoc *db, isize pb) {
    isize ea = da->nodes[pa].skip, eb = db->nodes[pb].skip;
    isize a = pa + 1, b = pb + 1;
    for (;;) {
        int ha = a < ea, hb = b < eb;
        if (!ha && !hb) return 1;
        if (!ha || !hb) return 0;
        if (da->nodes[a].type == NODE_TEXT && db->nodes[b].type == NODE_TEXT) {
            if (!md_text_run_eq(da, &a, ea, db, &b, eb)) return 0;
            continue;
        }
        if (!md_node_eq(da, a, db, b)) return 0;
        a = da->nodes[a].skip;
        b = db->nodes[b].skip;
    }
}

static int md_node_eq(MdDoc *da, isize ia, MdDoc *db, isize ib) {
    MdNode *a = &da->nodes[ia], *b = &db->nodes[ib];
    if (a->type != b->type || a->level != b->level) return 0;
    if (!str_eq(ast_get_string(da->base, da->len, (StrSlice){a->text_off, a->text_len}),
                ast_get_string(db->base, db->len, (StrSlice){b->text_off, b->text_len}))) return 0;
    if (a->type == NODE_LIST || a->type == NODE_LIST_ITEM) {
        if ((a->aux & 3) != (b->aux & 3)) return 0;
    }
    // A link's url/title/label need no case of their own: they are children now,
    // so md_children_eq compares them structurally like anything else.
    return md_children_eq(da, ia, db, ib);
}

int md_ast_equal(MdDoc *a, MdDoc *b) {
    if (a == b) return 1;
    if (!a || !b || a->node_count == 0 || b->node_count == 0) return 0;
    return md_node_eq(a, 0, b, 0);
}

// =============================================================================
// Parser context. The block pass (parse_doc, below) owns block structure in one
// line-driven pass over the scan substrate; inline content is resolved per leaf
// (resolve_segs -> resolve_tokens) over the raw input, zero-copy where possible.
// The inline resolver needs the output arena plus a scratch arena for the
// transient token arrays of any re-tokenized nested spans (link text).
// =============================================================================
// One line's content span in document coordinates, prefix and leading
// whitespace already stripped. A graf is a run of these.
typedef struct { u32 off, len; } Seg;   // content span, prefix/ws already stripped

typedef struct {
    Emit *e;              // node/link output
    Arena *arena;
    Arena *scratch;
    int allow_break;  // emit hard breaks in text runs (see emit_text_run)
    // Byte-store mapping. `gd` is the graf's store, which is either the document
    // itself (zero-copy, the common case) or the joined multi-line copy
    // resolve_segs builds so the inline scanner sees contiguous bytes. Every
    // string the resolver emits is translated back to `doc` coordinates here, at
    // emit time, using `segs` -- so the AST never points into the copy and no
    // registry has to reverse-map it afterwards.
    const u8 *doc;        // the document's bytes
    const u8 *gd;         // the graf's byte store (== doc when segs is NULL)
    const Seg *segs;      // segments the copy was joined from; NULL if zero-copy
    isize nseg;
} Parser;

static int is_blank(String s) {
    for (isize i = 0; i < s.len; i += 1) if (!char_is_space(s.data[i])) return 0;
    return 1;
}

// Setext underline: a line of one or more identical '='/'-' and nothing else.
// 1 for h1, 2 for h2, 0 otherwise.
//
// Any length, including a single character. Original Markdown's _DoHeaders is
// `\n=+[ \t]*\n+` / `\n-+[ \t]*\n+` -- one or more -- and its ATX rule right below
// is `\#{1,6}`, so the underline was left unbounded on purpose. An earlier `>= 3`
// here came from the documentation's examples (`=============`), not its prose or
// its code; same mistake as the 4-space list-nesting figure. Do not re-derive 3.
static int setext_underline(String line) {
    if (line.len < 1) return 0;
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
// Append `s` to parent as one or more `type` chunks, none over CHUNK_MAX. `join`
// belongs to the first chunk only: the split is how the run is spelled, not
// extra content. Capping here rather than during the flat conversion is what
// keeps that conversion 1:1, and a 1:1 conversion is what lets skip survive it
// unchanged -- inserting a node would shift every index after it.
// The whole of an ordinary text node, in one store.
static inline void emit_one(Emit *e, String s, u8 type, u8 join) {
    Node *n = arena_alloc_nozero(e->a, sizeof(Node));
    if (!n) return;
    u32 off = 0; u16 len = 0;
    if (s.data && s.len > 0) {
        off = (u32)(s.data - e->doc);
        len = (u16)(s.len > CHUNK_MAX ? CHUNK_MAX : s.len);
    }
    e->n += 1;
    *n = (MdNode){.type = type, .level = join, .skip = (i32)e->n,
                  .text_off = off, .text_len = len};
}

static void emit_capped(Emit *e, String s, u8 type, u8 join) {
    if (s.len <= CHUNK_MAX) { emit_one(e, s, type, join); return; } // the common case
    isize off = 0;
    do {
        isize take = s.len - off;
        if (take > CHUNK_MAX) take = CHUNK_MAX;
        Node *n = node_create(e, type);
        if (!n) return;
        n->level = off == 0 ? join : (u8)JOIN_NONE;
        node_set_text(e, n, (String){s.data + off, take});
        off += take;
    } while (off < s.len);
}

static Node *parse_html_block(Emit *e, String input, const u64 *nl, isize start, isize *pos_out) {
    const u8 *d = input.data;
    isize n = input.len;
    Node *html = node_create(e, NODE_HTML);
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
    // An HTML block longer than one flat-AST node can address becomes chunk
    // children; the renderers already read NODE_HTML either way (own slice, or
    // the concatenation of its children).
    String body = str_slice(input, start, end - start);
    if (body.len > CHUNK_MAX) {
        emit_capped(e, body, (u8)NODE_TEXT, (u8)JOIN_NONE);
        node_close(e, html);
    } else {
        node_set_text(e, html, body);
    }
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

// Index of the TOK_LINK_CLOSE that closes the bracket opened by token `i`, or n
// if there is none before `end_off`. Two things a plain byte scan for the first
// ']' cannot do:
//
//   - Depth-count nested brackets, so `[link [foo [bar]]](/uri)` matches the
//     outer ']' and takes the whole text, instead of stopping at the first inner
//     one. It also means a '[' with no ']' of its own stays literal rather than
//     stealing a nested link's: `[link [bar](/uri)`.
//   - Skip whole code spans, because a code span binds tighter than a bracket
//     (CommonMark). That is what makes "[foo`](/uri)`" a code span holding
//     "](/uri)" rather than a link. Autolinks and inline HTML need no such
//     handling: each is already a single token, so a ']' inside one is never
//     lexed as TOK_LINK_CLOSE.
//
// `i` may be the TOK_BANG of an image, whose '[' is the next token: start past
// it, or the scan would count the image's own bracket as a nested one.
static isize link_close_match(const Token *tk, isize n, isize i, isize end_off) {
    isize j = (tk[i].kind == (u8)TOK_BANG) ? i + 2 : i + 1;
    int depth = 0;
    for (; j < n && (isize)tk[j].off < end_off; j += 1) {
        if (tk[j].kind == (u8)TOK_CODE) {
            isize c = code_span_match(tk, n, j);
            if (c < n) j = c; // unmatched run: leave j, the backticks are literal
        } else if (tk[j].kind == (u8)TOK_LINK_OPEN) {
            depth += 1;
        } else if (tk[j].kind == (u8)TOK_LINK_CLOSE) {
            if (depth == 0) return j;
            depth -= 1;
        }
    }
    return n;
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
// -----------------------------------------------------------------------------
// Copy-coordinate translation.
//
// On the copy path the graf's store is segs[0] bytes, a '\n' seam, segs[1]
// bytes, a seam, ... Each seam byte IS the real document newline at
// segs[i].off + segs[i].len, so it merges onto the end of the preceding
// segment's run. What is *absent* from the copy is the gap between segments --
// the next line's stripped indent or blockquote marker -- so a run never spans
// one: a copy range that straddles a seam maps to several disjoint document
// ranges, and one that stays inside a segment maps to exactly one.
// -----------------------------------------------------------------------------
typedef void (*SegRunFn)(void *ctx, u32 off, u32 len);

static void seg_visit_runs(const Seg *segs, isize nseg, isize cs, isize ce,
                           SegRunFn fn, void *ctx) {
    isize pos = 0;
    u32 pend_off = 0, pend_len = 0;
    int have_pend = 0;
    for (isize i = 0; i < nseg && pos < ce; i += 1) {
        Seg sg = segs[i];
        isize seg_cs = pos, seg_ce = pos + sg.len;
        isize a = seg_cs > cs ? seg_cs : cs;
        isize b = seg_ce < ce ? seg_ce : ce;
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
        if (i + 1 < nseg) { // the seam '\n' between this segment and the next
            isize sa = pos > cs ? pos : cs;
            isize sb = (pos + 1) < ce ? (pos + 1) : ce;
            if (sb > sa) {
                u32 doc_off = sg.off + sg.len; // the real newline, see above
                if (have_pend && pend_off + pend_len == doc_off) {
                    pend_len += 1;
                } else {
                    if (have_pend) fn(ctx, pend_off, pend_len);
                    pend_off = doc_off; pend_len = 1; have_pend = 1;
                }
            }
            pos += 1;
        }
    }
    if (have_pend) fn(ctx, pend_off, pend_len);
}

// Translate a String that slices the graf's store into the document slice it
// came from. Identity on the zero-copy path. For an *atomic* field (a link's
// url/title/label, a ref-def id) a value that straddles a seam has no single
// document range, and comes back empty -- which is why a multi-line
// reference-def label simply fails its lookup (see STR_SLICE_UNREPRESENTABLE in
// parser.h). Those fields are child nodes now, so they *could* carry such a value
// as several chunks the way link text does; see the README TODO.
typedef struct { u32 off; u32 len; int n; } OneRun;
static void one_run_cb(void *ctx_, u32 off, u32 len) {
    OneRun *r = ctx_;
    if (r->n == 0) { r->off = off; r->len = len; }
    r->n += 1;
}

static String p_doc(const Parser *p, String s) {
    if (!p->segs || !s.data) return s;
    OneRun r = {0, 0, 0};
    seg_visit_runs(p->segs, p->nseg, s.data - p->gd, s.data - p->gd + s.len, one_run_cb, &r);
    if (r.n != 1) return (String){0};
    return (String){(u8 *)p->doc + r.off, r.len};
}

// Emit [ro, re) of the graf's store as TEXT chunk children of `parent`, each one
// a verbatim document slice. On the copy path a range spanning a seam becomes
// several chunks; `join` applies to the first only, since the split is just how
// the range is spelled, not extra content.
typedef struct { Parser *p; u8 type; u8 join; } ChunkCtx;
static void emit_chunk_cb(void *ctx_, u32 off, u32 len) {
    ChunkCtx *e = ctx_;
    emit_capped(e->p->e, (String){(u8 *)e->p->doc + off, len}, e->type, e->join);
    e->join = JOIN_NONE;
}

// Emit [ro, re) of the graf's store as `type` nodes appended to `parent`, each a
// verbatim document slice. Only split-eligible types belong here -- ones whose
// content reconstructs by concatenating the pieces, so a seam-crossing range can
// become several nodes without changing meaning.
// Out of line: only the copy path reaches it, and keeping it out lets the
// zero-copy path below stay a couple of stores.
static void emit_slice_runs(Parser *p, isize ro, isize re, u8 type, u8 join) {
    ChunkCtx e = {p, type, join};
    seg_visit_runs(p->segs, p->nseg, ro, re, emit_chunk_cb, &e);
}

static inline void emit_slice_as(Parser *p, isize ro, isize re, u8 type, u8 join) {
    if (re <= ro) return;
    if (!p->segs) { // zero-copy: graf coordinates are already document offsets
        String s = {(u8 *)p->gd + ro, re - ro};
        if (s.len <= CHUNK_MAX) emit_one(p->e, s, type, join);
        else emit_capped(p->e, s, type, join);
        return;
    }
    emit_slice_runs(p, ro, re, type, join);
}

static inline void emit_slice(Parser *p, isize ro, isize re, u8 join) {
    emit_slice_as(p, ro, re, (u8)NODE_TEXT, join);
}

// An image's alt text is held by TEXT children, the same shape as a code span's
// content: one slice cannot represent alt text whose source wrapped across a
// line seam, which the flat AST expresses as one chunk per document run. The
// chunks are appended while the image node is open, so they are its children.
// Empty alt keeps no child, so `![](u)` still renders alt="".
static void set_image_alt(Parser *p, String alt) {
    if (alt.len == 0 || !alt.data) return;
    isize off = alt.data - p->gd;
    emit_slice(p, off, off + alt.len, JOIN_NONE);
}

// txt_start/txt_end (out, relative to `text`) bound the link-text bytes so the
// caller can inline-resolve them; 0/0 for an image (alt stays literal).
static Node *parse_link_slice(Parser *p, String text, int *consumed, int *txt_start, int *txt_end,
                              int close_rel) {
    int i = 0;
    int is_image = 0;
    *txt_start = 0;
    *txt_end = 0;
    if (text.len > 0 && text.data[0] == '!') {
        is_image = 1; i += 1;
    }
    i += 1; // consume '['
    int text_start = i;
    // The caller found the closing bracket on the token stream (link_close_match),
    // which is the only place nesting and code-span precedence are visible; -1
    // means there is none, so the '[' is literal.
    if (close_rel < text_start || close_rel >= text.len) return NULL;
    i = close_rel;
    if (text.data[i] != ']') return NULL;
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
            Node *link = node_create(p->e, is_image ? NODE_IMAGE : NODE_LINK);
            if (link) {
                // A link's text is resolved into children by the caller
                // (resolve_tokens), so no placeholder node is made here -- the
                // old flat TEXT child was overwritten on every link with
                // non-empty text. An image's alt becomes TEXT children instead.
                // The field children go first, before any of that content.
                link->level = collapsed ? REF_COLLAPSED : REF_FULL;
                emit_link_fields(p->e, (String){0}, (String){0}, p_doc(p, ref_id));
                if (is_image) set_image_alt(p, link_text);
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
            Node *link = node_create(p->e, is_image ? NODE_IMAGE : NODE_LINK);
            if (link) {
                // See the note in the reference branch above: field children
                // first, then the content children the caller resolves.
                emit_link_fields(p->e, p_doc(p, url), p_doc(p, title), (String){0});
                if (is_image) set_image_alt(p, link_text);
                *consumed = k + 1;
                return link;
            }
        }
        return NULL; // "[text](..." without a closing ')': '[' is literal
    }

    // Shortcut reference "[text]": always emitted; the renderer resolves it.
    Node *link = node_create(p->e, is_image ? NODE_IMAGE : NODE_LINK);
    if (link) {
        link->level = REF_SHORTCUT;
        emit_link_fields(p->e, (String){0}, (String){0}, p_doc(p, link_text));
        if (is_image) set_image_alt(p, link_text); // see the note above
        *consumed = i;
        return link;
    }
    return NULL;
}

// Build the node for a resolved autolink: NODE_LINK, with REF_AUTOLINK_EMAIL on
// an email address so consumers prepend "mailto:" at output time (see the enum
// comment). Inline HTML does not come through here -- it is split-eligible, so
// the caller emits it as chunks via emit_slice_as.
static Node *angle_node(Parser *p, const u8 *D, u32 off, u32 len) {

    String inside = {(u8 *)D + off + 1, (isize)(len - 2)};
    int is_email = str_find_char(inside, '@') >= 0 && str_find_char(inside, ':') < 0;
    Node *link = node_create(p->e, NODE_LINK);
    if (!link) return NULL;
    // url is always the bare input slice `inside` -- no arena copy, no
    // "mailto:" prefix built here. Every AST string must be a slice of the
    // caller's document bytes; a parse-arena-built "mailto:..." string would
    // violate that. Consumers that render this node (the html and fmt
    // renderers) add the prefix themselves when they see REF_AUTOLINK_EMAIL, so
    // output is unchanged.
    String doc_inside = p_doc(p, inside);
    if (is_email) link->level = REF_AUTOLINK_EMAIL;
    // The url child precedes the text child: field children lead.
    emit_link_fields(p->e, doc_inside, (String){0}, (String){0});
    Node *tn = node_create_text(p->e, doc_inside);
    if (tn) NODE_APPEND(tn);
    node_close(p->e, link); // close: the autolink's url and text children
    return link;
}


// Markdown.pl's _DoHardBreaks (" {2,}\n" -> one retained space, <br />, then the
// rest starting at the '\n'), applied as a text run is emitted rather than as a
// post-pass over the finished paragraph. Emitting it here keeps node output
// strictly append-only — a post-pass has to splice two nodes into the middle of a
// finished sibling chain, which is cheap for pointers and expensive for an array.
// Gated by Parser.allow_break, which resolve_segs sets only when the paragraph's
// source range actually holds a "  \n", so the byte scan below never runs for an
// ordinary line.
static void emit_text_run(Parser *p, const u8 *D, isize ro, isize re) {
    isize start = ro;
    if (p->allow_break) {
        for (isize i = start + 1; i < re; i += 1) {
            if (D[i] != '\n') continue;
            isize sp = 0;
            while (start + sp < i && D[i - 1 - sp] == ' ') sp += 1;
            if (sp < 2) continue;
            // Emit the head *before* allocating the break: nodes are appended
            // in preorder, so allocating br first would place it at a lower
            // index than the text it follows.
            emit_slice(p, start, i - sp + 1, JOIN_NONE);
            Node *br = node_create(p->e, NODE_LINE_BREAK);
            if (!br) break;
            NODE_APPEND(br);
            start = i;  // the tail begins at the '\n' itself
            i = start;  // the loop's step resumes at start + 1
        }
    }
    emit_slice(p, start, re, JOIN_NONE);
}

// A custom span `{...}` opened by token `i`. Braces are mausmark's own extension
// point -- original Markdown reserved them -- so a matched pair becomes a CUSTOM
// node holding the bytes between them, and nothing inside is parsed as Markdown.
// First '}' closes and there is no nesting: an inner '{' is content.
//
// Returns 1 with *close_tok (the '}' token) and *inner (the span's bytes, in
// document coordinates) set, or 0 to leave the '{' literal. The node is a leaf
// carrying ONE slice, so a span lives on one line and an unclosed one stays
// literal. Three ways it stays literal: the closer sits past the graf's next
// line seam (a zero-copy slice would swallow the next line's container prefix);
// on the copy path p_doc reports a range covering several document runs by
// returning nothing; and a '\n' inside the span, which the first two do not
// catch for a plain paragraph whose lines happen to be contiguous document bytes
// -- representable there, but then the same source would mean different things
// inside a blockquote and out of one. Over CHUNK_MAX stays literal too, since
// node_set_text would silently truncate it.
//
// Out of line, like emit_slice_runs: folded into resolve_tokens' switch this
// costs a few percent of AST throughput on brace-free prose, which is nearly all
// input. It stops there, though -- also moving the caller's text-run flush in
// here, so the switch case is one call, measured WORSE (mobydick-hard AST -3.6%,
// 2/10): the flush needs `ro`/`re` by pointer, and taking the address of two
// locals the hot loop carries in registers costs more than the case size saves.
// `seam` is the caller's monotonic seam cursor, advanced in place.
static int custom_span_at(Parser *p, const u8 *D, const Token *tk, isize n, isize i,
                          isize gend, isize *seam, isize *close_tok, String *inner) {
    isize s = *seam;
    while (s < n && (s <= i || !(tk[s].flags & TOKF_SEAM))) s += 1;
    *seam = s;
    isize lend = s < n ? (isize)tk[s].off : gend;

    isize j = i + 1;
    while (j < n && (isize)tk[j].off < lend && tk[j].kind != (u8)TOK_CURLY_CLOSE) j += 1;
    // Exiting with a token still before the cap means it is the closer.
    if (j >= n || (isize)tk[j].off >= lend) return 0;

    isize istart = (isize)tk[i].off + 1;   // the '{' token is 1 byte wide
    isize ilen = (isize)tk[j].off - istart;
    if (ilen > CHUNK_MAX) return 0;
    if (find_any4(D, istart, istart + ilen, '\n', '\n', '\n', '\n') < istart + ilen) return 0;

    String s_doc = p_doc(p, (String){(u8 *)D + istart, ilen});
    if (s_doc.len != ilen) return 0;       // empty span: both 0, still a node
    *close_tok = j;
    *inner = s_doc;
    return 1;
}

// Resolve a graf's token stream into inline children appended to `out`. `out` is
// the already-created block (paragraph, header, link) the children belong to, so
// nothing intermediate is allocated: the caller used to pass nothing and get back
// a throwaway NODE_SPAN root whose children it immediately re-parented, which
// left one dead node per paragraph, header and link in the arena.
static void resolve_tokens(Parser *p, Node *out, Graf g, u32 mask) {
    if (!out || g.n == 0) return;
    const u8 *D = g.D;
    const Token *tk = g.t;
    isize n = g.n;

    enum { EMPH_MAX = 32 };
    // `off` is the opener's delimiter bytes. An opener still on this stack at
    // graf end never found its closer (a later closer was consumed by a nested
    // pair): rewrite it into literal delimiter text with its children promoted
    // to siblings, matching CommonMark. See the unwind loop below.
    // `count` is the width this entry consumes (1 em / 2 strong); `runlen` is the
    // length of the whole delimiter run it came from and `both` whether that run
    // could open *and* close -- the two inputs the rule-of-3 pairing test needs,
    // which is not derivable from `count` once a run of 3 has been split in two.
    struct { Node *node; u8 ch; int count; u8 runlen; u8 both; u32 off; } open[EMPH_MAX];
    int depth = 0;
    int no_close[2] = {0, 0}; // '*' / '_': a scan proved no closer to graf end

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
#define FLUSH() do { if (ro >= 0 && re > ro) emit_text_run(p, D, ro, re); ro = -1; } while (0)
    // Turn open[k] back into the literal delimiter text it was written as. The
    // node already sits at the right preorder position and its children already
    // follow it there, so rewriting it to a TEXT leaf and shortening skip to one
    // is the whole splice: the former children become its following siblings,
    // since sibling-stepping is `j = skip[j]`. One node touched, nothing shifted.
    // Used both when a match discards the openers above it and at graf end.
#define EMPH_TO_LITERAL(k) do { \
        Node *em_ = open[k].node; \
        if (em_) { \
            em_->type = NODE_TEXT; \
            em_->level = JOIN_NONE; \
            node_set_text(p->e, em_, p_doc(p, (String){(u8 *)D + open[k].off, open[k].count})); \
            em_->skip = (i32)(node_index(p->arena, em_) + 1); \
        } \
    } while (0)
#define ADD(O, L) do { \
        isize _o = (O); \
        if (ro >= 0 && _o > re && D[re] == '\\') FLUSH(); \
        if (ro < 0) ro = _o; \
        re = _o + (L); \
    } while (0)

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
                // each seam '\n' renders as a single space (CommonMark). That is
                // carried by JOIN_SPACE on the following chunk instead of by
                // rewriting the bytes into a scratch buffer, so every chunk stays
                // a verbatim slice and needs no copy to point at.
                //
                // The strip rule ("one leading and one trailing space go, if
                // both are present") is defined on the normalized text, but a
                // '\n' normalizes to ' ', so testing either byte here gives the
                // same answer without materializing the normalized string.
                int sp0 = span.len >= 2 && (span.data[0] == ' ' || span.data[0] == '\n');
                int sp1 = span.len >= 2 && (span.data[span.len - 1] == ' ' ||
                                            span.data[span.len - 1] == '\n');
                if (sp0 && sp1) span = str_slice(span, 1, span.len - 2);
                Node *cspan = node_create(p->e, NODE_CODE_SPAN);
                if (cspan) {
                    NODE_APPEND(cspan);
                    // Content lives in TEXT children, same shape as
                    // NODE_CODE_BLOCK. Split at every seam: each chunk then lies
                    // strictly inside one source line, so even on the graf-copy
                    // path it maps back to exactly one document range. An empty
                    // span keeps no child, still rendering as <code></code>.
                    isize sbase = span.data - (const u8 *)D;
                    isize chunk_start = 0;
                    u8 join = JOIN_NONE;
                    for (isize b = 0; b <= span.len; b += 1) {
                        if (b < span.len && span.data[b] != '\n') continue;
                        if (b > chunk_start) {
                            emit_slice(p, sbase + chunk_start, sbase + b, join);
                        } else if (join != JOIN_NONE) {
                            // Empty piece between two seams: the join is the content.
                            NODE_APPEND(node_create_join(p->e, (String){0}, join));
                        }
                        chunk_start = b + 1;
                        join = JOIN_SPACE;
                    }
                    node_close(p->e, cspan); // close: chunk children done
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
            NODE_APPEND(angle_node(p, D, t.off, t.len));
            i += 1;
            break;
        }
        case TOK_HTML_INLINE: {
            FLUSH();
            emit_slice_as(p, t.off, t.off + t.len, (u8)NODE_HTML, JOIN_NONE);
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
                // Inline HTML is split-eligible (sibling chunks); an autolink is
                // a single node built by angle_node.
                if (akind == (u8)TOK_HTML_INLINE) {
                    emit_slice_as(p, t.off, t.off + alen, (u8)NODE_HTML, JOIN_NONE);
                } else {
                    NODE_APPEND(angle_node(p, D, t.off, (u32)alen));
                }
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
            // Flush before parsing, not after: parse_link_slice allocates the
            // link node up front, so a pending text run flushed afterwards would
            // land at a HIGHER index than the link it precedes as a sibling --
            // fine for pointers, but it breaks the preorder the node array (and
            // therefore skip) depends on. Flushing here costs an extra TEXT node
            // only when the link parse then fails, and adjacent TEXT nodes are
            // concatenation-equivalent everywhere.
            FLUSH();
            isize close_tok = link_close_match(tk, n, i, lend);
            int close_rel = close_tok < n ? (int)(tk[close_tok].off - t.off) : -1;
            Node *link = parse_link_slice(p, sub, &consumed, &txt_s, &txt_e, close_rel);
            if (link) {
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
                        resolve_tokens(p, link, gt, child_mask);
                    }
                    sc->ptr = save;
                }
                node_close(p->e, link); // close: link text resolved
                NODE_APPEND(link);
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
            int both = (t.flags & TOKF_CAN_OPEN) && (t.flags & TOKF_CAN_CLOSE);
            // Search down for the opener to pair with, rather than testing only
            // the top of the stack. Two reasons, both of them bugs the top-only
            // test caused (and both independent of the flanking model at the lex
            // site, so neither disturbs the intraword/punctuation dialect):
            //
            //   - A closer may reach *past* an opener of a different delimiter,
            //     which is then discarded: once a pair matches, delimiters between
            //     them can never match. Top-only left the inner opener live, so
            //     `*foo _bar* baz_` paired the '_'s across the '*' span instead of
            //     leaving them literal.
            //   - Rule of 3: when either run can both open and close, runs whose
            //     combined length divides by 3 do not pair unless both do. This is
            //     what stops the `**` in `*foo**bar**baz*` from closing the outer
            //     `*` (1 + 2 == 3) instead of opening a strong. A rejected opener
            //     is skipped, not fatal -- the search continues further down.
            int match = -1;
            if (t.flags & TOKF_CAN_CLOSE) {
                for (int k = depth - 1; k >= 0; k -= 1) {
                    if (open[k].ch != c || open[k].count > count) continue;
                    if ((both || open[k].both) &&
                        (open[k].runlen + count) % 3 == 0 &&
                        !(open[k].runlen % 3 == 0 && count % 3 == 0)) continue;
                    match = k;
                    break;
                }
            }
            int cclose = match >= 0;
            // A word-internal closer (followed by a word char) may only close an
            // opener within the same word: whitespace between the opener and
            // this run means they're in different words, so it isn't a valid
            // close (symmetric to the WORD_OPEN bound). It falls through to the
            // opener path, where its own WORD_OPEN bound applies.
            if (cclose && (t.flags & TOKF_WORD_CLOSE)) {
                for (isize k = (isize)open[match].off; k < (isize)t.off; k += 1) {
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
                // Openers above the match are now unmatchable: rewrite each into
                // its literal delimiter text. Innermost first, the same order and
                // the same splice as the graf-end unwind below.
                while (depth - 1 > match) {
                    depth -= 1;
                    EMPH_TO_LITERAL(depth);
                }
                int remaining = count;
                int was_depth = depth;
                while (remaining > 0 && depth > 0 && open[depth - 1].ch == c && open[depth - 1].count <= remaining) {
                    remaining -= open[depth - 1].count;
                    depth -= 1;
                }
                while (was_depth > depth) { // close: matched closer
                    was_depth -= 1;
                    node_close(p->e, open[was_depth].node);
                }
                if (remaining > 0) ADD(t.off + (u32)(count - remaining), remaining);
                i += 1;
            } else if (copen && count <= 3 && depth + 2 <= EMPH_MAX) {
                FLUSH();
                // Both entries of a split run carry the *run's* length, not their
                // own width: the rule-of-3 test above is defined on runs.
                if (count >= 2) {
                    Node *st = node_create(p->e, NODE_STRONG);
                    if (st) {
                        st->level = c;
                        NODE_APPEND(st);
                        open[depth].node = st;
                        open[depth].ch = c;
                        open[depth].count = 2;
                        open[depth].runlen = (u8)count;
                        open[depth].both = (u8)both;
                        open[depth].off = t.off;
                        depth += 1;
                    }
                }
                if (count != 2) {
                    Node *em = node_create(p->e, NODE_EMPH);
                    if (em) {
                        em->level = c;
                        NODE_APPEND(em);
                        open[depth].node = em;
                        open[depth].ch = c;
                        open[depth].count = 1;
                        open[depth].runlen = (u8)count;
                        open[depth].both = (u8)both;
                        open[depth].off = t.off;
                        depth += 1;
                    }
                }
                i += 1;
            } else {
                ADD(t.off, t.len);
                i += 1;
            }
            break;
        }
        case TOK_CURLY_OPEN: {
            isize j = 0;
            String inner = {0};
            if (custom_span_at(p, D, tk, n, i, g.end, &seam, &j, &inner)) {
                FLUSH();
                node_set_text(p->e, node_create(p->e, NODE_CUSTOM), inner);
                i = j + 1;
            } else {
                ADD(t.off, t.len);   // opened nothing: the '{' is text
                i += 1;
            }
            break;
        }
        default: ADD(t.off, t.len); i += 1; break; // text, ')(', '}', ']', swallowed markers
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
        EMPH_TO_LITERAL(depth);
    }
#undef EMPH_TO_LITERAL
#undef FLUSH
#undef ADD
}


// -----------------------------------------------------------------------------
// Container stack (blockquotes, lists, list items).
// -----------------------------------------------------------------------------
enum { C_QUOTE, C_LIST, C_ITEM };
enum { CONT_MAX = 32 };

typedef struct {
    u8 kind;
    u8 blank_pending;
    u8 partial_indent; // C_ITEM: minimum 1-3-space continuation; 4 disables it
    Node *node;   // no tail cursor: children land by preorder append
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
            : item_indent(raw.data, o, raw.len, stk[m].partial_indent)
        );
        if (n == 0) break;
        o += n;
    }
    *off = o;
    return m;
}


static void cont_pop(Emit *e, Container *stk, int *depth) {
    Arena *a = e->a;
    Container *c = &stk[--*depth];
    node_close(e, c->node); // close: container's block children done
    if (c->kind == C_LIST) {
        // Denormalize the list's looseness onto its items. Every item has been
        // popped by now, so their skips are final and stepping by skip walks
        // exactly the item list.
        Node *base = (Node *)a->base;
        isize li = node_index(a, c->node);
        i16 loose = (i16)(c->node->aux & AUX_LOOSE);
        for (isize it = li + 1; it < c->node->skip; it = base[it].skip) {
            base[it].aux = (i16)((base[it].aux & ~AUX_LOOSE) | loose);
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

typedef struct { u64 *nl; u64 *stop; u64 *sp; u64 *brk; isize words; } NlStop;

// Two per-newline bits for a 64-byte block, both derived from the same ctz walk
// over nlw because each wants the bytes around a newline and the block is in L1
// exactly once:
//
//   stop — the next byte does NOT begin a lowercase letter, so a run of such
//          lines is provably paragraph continuation and the graf fast-path hops
//          over it.
//   brk  — the newline is preceded by two spaces, i.e. a Markdown.pl hard break.
//          Sparse to the point of absent in most documents, which is the point:
//          resolve_segs then answers "does this paragraph contain one?" with a
//          single bits_next over a near-empty bitmap instead of walking every
//          newline in the range and loading two bytes at each.
//
// Pure scalar; shared by the NEON and wasm classify loops so they cannot diverge.
static inline u64 stop_bits(const u8 *d, isize j, isize n, u64 nlw, u64 *brkw) {
    u64 sw = 0, bw = 0, m = nlw;
    while (m) {
        isize b = __builtin_ctzll(m);
        m &= m - 1;
        isize i = j + b;
        u8 c = (i + 1 < n) ? (u8)(d[i + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) sw |= 1ULL << b;
        if (i >= 2 && d[i - 1] == ' ' && d[i - 2] == ' ') bw |= 1ULL << b;
    }
    *brkw = bw;
    return sw;
}

static NlStop scan_nl_stop(String input, Arena *a) {
    NlStop r = {0};
    isize n = input.len;
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    r.nl = arena_alloc_tail_nozero(a, words * (isize)sizeof(u64));
    r.stop = arena_alloc_tail_nozero(a, words * (isize)sizeof(u64));
    r.sp = arena_alloc_tail_nozero(a, words * (isize)sizeof(u64));
    r.brk = arena_alloc_tail_nozero(a, words * (isize)sizeof(u64));
    if (!r.nl || !r.stop || !r.sp || !r.brk) { r.nl = NULL; return r; }
    r.words = words;
    const u8 *d = input.data;
#if defined(__aarch64__)
    r.nl[words - 1] = 0;
    r.stop[words - 1] = 0;
    r.sp[words - 1] = 0;
    r.brk[words - 1] = 0;
#else
    for (isize w = 0; w < words; w += 1) {
        r.nl[w] = 0;
        r.stop[w] = 0;
        r.sp[w] = 0;
        r.brk[w] = 0;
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
        r.stop[j >> 6] = stop_bits(d, j, n, nlw, &r.brk[j >> 6]);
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
        r.stop[j >> 6] = stop_bits(d, j, n, nlw, &r.brk[j >> 6]);
    }
#endif
    for (; j < n; j += 1) {
        u8 ch = d[j];
        if (is_special(ch)) r.sp[j >> 6] |= 1ULL << (j & 63);
        if (ch != '\n') continue;
        r.nl[j >> 6] |= 1ULL << (j & 63);
        u8 c = (j + 1 < n) ? (u8)(d[j + 1] | 0x20) : 0;
        if (!(c >= 'a' && c <= 'z')) r.stop[j >> 6] |= 1ULL << (j & 63);
        if (j >= 2 && d[j - 1] == ' ' && d[j - 2] == ' ') r.brk[j >> 6] |= 1ULL << (j & 63);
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

static void resolve_segs(Emit *e, Node *node, String input, const Seg *segs, isize s0, isize nseg,
                             int allow_break, Arena *a, Arena *scratch,
                             const u64 *doc_sp, const u64 *brk) {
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

    // Which of the three graf shapes this leaf took, and what the token array
    // actually held against the (2*sum + 2*nseg + 2) worst case reserved above.
    // The copy path is the expensive one -- a memcpy, a second special-bitmap
    // build and a second scan_inline over the same content -- so its frequency is
    // the thing worth knowing before touching this code.
    BSTAT(graf_single, nseg == 1);
    BSTAT(graf_toks_out, count);

    int copied = 0;
    if (nseg > 1 && !graf_zero_copy_ok(input.data, input.len, t, count)) {
        isize total = nseg - 1;
        for (isize s = 0; s < nseg; s += 1) total += segs[s0 + s].len;
        u8 *buf = arena_alloc_tail_nozero(a, total > 0 ? total : 1);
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
            copied = 1;
            BSTAT(graf_multi, 1);
            BSTAT(graf_copy_bytes, bn);
        }
    }
    BSTAT(graf_zc, nseg > 1 && !copied);

    // Hard-break gate: emit_text_run's per-byte scan only pays off when the
    // paragraph's source range actually holds a "  \n", so establish that up
    // front off the hard-break bitmap scan_nl_stop built (see stop_bits). One
    // query answers it, because the bitmap already encodes the two-space test
    // per newline -- walking the range's newlines here and loading d[q-1]/d[q-2]
    // at each cost 10% of parse on hard-wrapped prose, where paragraphs are many
    // short lines and the answer is almost always "no".
    //
    // A '\n' at hi (the range's own terminator) is excluded, so a break on the
    // paragraph's last line does not count -- same bound as when this ran as a
    // post-pass. The copy path preserves each seg's trailing spaces and puts a
    // real '\n' at the seam, so a break present in the copy is always present in
    // the document range too: no missed hit.
    int hard_break = 0;
    if (allow_break && brk) {
        isize lo = segs[s0].off, hi = segs[s0 + nseg - 1].off + segs[s0 + nseg - 1].len;
        hard_break = bits_next(brk, lo, hi) < hi;
    }

    graf_trim(&g);
    Parser pp = {0};
    pp.e = e;
    pp.arena = a;
    pp.scratch = sa;
    pp.allow_break = hard_break;
    pp.doc = input.data;
    pp.gd = g.D;
    // Only the copy path needs translation; zero-copy grafs slice the document
    // already, and a NULL segs makes p_doc/emit_slice the identity.
    pp.segs = copied ? segs + s0 : NULL;
    pp.nseg = copied ? nseg : 0;
    resolve_tokens(&pp, node, g, IM_ALL);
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

// First-byte reject up front: this runs on every line through three call sites
// (the list opener, block_starter, list_interrupts), and no marker can begin with
// anything but a bullet char or a digit. Without it a letter-start line -- 64-80%
// of prose lines -- pays the bullet compares, the digit loop and its exit test to
// reach the same answer.
static isize list_marker(String content, int *ordered, u8 *bullet_ch, int *is_one) {
    if (content.len < 2) return 0;  // shortest marker is "- "; "1. " needs 3
    u8 f = content.data[0];
    if (f == '-' || f == '*' || f == '+') {
        if (content.data[1] != ' ' && content.data[1] != '\t') return 0;
        *ordered = 0;
        *bullet_ch = f;
        *is_one = 0;
        return 2;
    }
    if (!char_is_digit(f)) return 0;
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

// Minimum short prefix that may continue this item. Four-space/tab prefixes keep
// using indent_unit; this only admits a visible 1-3-space alignment. Marker-only
// lines use one post-marker space rather than counting trailing whitespace.
// lead_tab reports a tab in the line's leading run: the caller has already
// walked those bytes, so it answers rather than the run being re-scanned here.
static u8 list_partial_indent(String line, isize marker_start, isize marker_len, b32 lead_tab) {
    if (lead_tab) return 4;
    isize i = marker_start + marker_len; // >= 2: the shortest marker is "- "
    if (line.data[i - 1] == '\t') return 4;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) {
        if (line.data[i] == '\t') return 4;
        i += 1;
    }
    if (i == line.len) i = marker_start + marker_len;
    return (u8)(i < 4 ? i : 4);
}

// A fence opener: 3+ backticks with no further backtick after the run (the info
// string may not contain one). Shared by block_starter and quote_breakout.
static int fence_opener(String content, isize rcs) {
    if (content.len == 0 || content.data[0] != '`' || rcs != 0) return 0;
    isize i = 0;
    while (i < content.len && content.data[i] == '`') i += 1;
    if (i < 3) return 0;
    isize j = i;
    while (j < content.len && content.data[j] != '`') j += 1;
    return j >= content.len;
}

// Lines that end a lazily-continued paragraph whose blockquote prefix is gone.
// Deliberately narrower than block_starter: only a line that CANNOT be prose. A
// thematic break and a fence opener qualify -- cmark and Markdown.pl agree on
// `> a\n***`, and mausmark alone leaks the marker into the paragraph as text.
//
// Excluded on purpose, each verified three ways (cmark / Markdown.pl / mausmark):
//   - list markers: `> a\n- b` keeps the literal `- b`, which is what .pl does
//     (its _DoLists needs a blank line before a list, so the stripped `a\n- b` is
//     one paragraph). Matching .pl here is the point.
//   - ATX: `> a\n# h` stays literal. cmark ejects the heading, .pl keeps it inside
//     the quote, mausmark does neither -- open, recorded in cmark-todo.md.
//   - setext underlines: `> Foo\n===` is a lazy continuation in cmark and mausmark
//     already agrees. Only .pl breaks out, via _DoHeaders running before
//     _DoBlockQuotes, which underlines the raw `> Foo` line -- marker included.
//     Adding an arm here would import that bug.
static int quote_breakout(String content, isize rcs, const u8 *d, isize abs_cs, isize le) {
    if (content.len == 0 || rcs >= 4) return 0;
    u8 f = content.data[0];
    if ((f == '-' || f == '*' || f == '_') && is_hr(d, abs_cs, le)) return 1;
    return fence_opener(content, rcs);
}

static int block_starter(String content, isize rcs, const u8 *d, isize abs_cs, isize le) {
    if (content.len == 0 || rcs >= 4) return 0;
    u8 f = content.data[0];
    if (f == '>') return 1;                              // TOK_QUOTE
    if ((f == '-' || f == '*' || f == '_') && is_hr(d, abs_cs, le)) return 1; // TOK_HR
    { int lvl; isize hs, he; if (f == '#' && atx(content, &lvl, &hs, &he)) return 1; } // TOK_ATX
    { int o, one; u8 bc; if (list_marker(content, &o, &bc, &one)) return 1; } // BULLET/ORDERED
    return fence_opener(content, rcs);                   // TOK_FENCE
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

static Node *parse_doc(Emit *e, String input, const u64 *nl, const u64 *stop,
                           const u64 *doc_sp, const u64 *brk, Arena *a, Arena *scratch) {
    const u8 *d = input.data;
    isize n = input.len;
    Node *doc = node_create(e, NODE_DOC);
    if (!doc) return NULL;

    isize words = (n + 63) >> 6; if (words == 0) words = 1;
    isize lines = 1;
    for (isize w = 0; w < words; w += 1) lines += __builtin_popcountll(nl[w]);
    Seg *pseg = arena_alloc_tail_nozero(a, (lines + 1) * (isize)sizeof(Seg));
    if (!pseg) return doc;
    isize np = 0;

    Container stk[CONT_MAX];
    int depth = 0;
    Node *para = NULL;
    isize para_s0 = 0;
    Node *code = NULL;                      // open indented code block
    int code_blanks = 0;                    // pending interior blanks
    // Open fenced block: a backtick code fence, or a custom block (a lone '{'
    // line, closed by a lone '}' line). Both are the same shape -- opener line,
    // raw content lines, closer line -- so they share one slot and one per-line
    // check. fence_count is the opener's tick count, or 0 for a custom block.
    Node *fence = NULL;
    int fence_depth = 0, fence_blanks = 0, fence_count = 0;
    void *sb = scratch->ptr;

#define CUR      (depth > 0 ? stk[depth - 1].node : doc)
#define FLUSH_PARA() do { \
    if (para) { scratch->ptr = sb; \
        resolve_segs(e, para, input, pseg, para_s0, np - para_s0, 1, a, scratch, doc_sp, brk); \
        node_close(e, para); /* close: inline children resolved */ \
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

        // ---- open fenced block: raw content until the closing fence -----------
        if (fence) {
            if (matched >= fence_depth) {
                isize k = 0;
                while (k < rest.len && rest.data[k] == ' ') k += 1;
                isize i = k;
                b32 closing;
                if (fence_count) {              // backtick fence: >= opener's ticks
                    while (i < rest.len && rest.data[i] == '`') i += 1;
                    closing = (i - k) >= fence_count;
                } else {                        // custom block: a lone '}'
                    closing = i < rest.len && rest.data[i] == '}';
                    i += 1;
                }
                for (isize j = i; closing && j < rest.len; j += 1)
                    if (rest.data[j] != ' ' && rest.data[j] != '\t') closing = 0;
                if (closing) { node_close(e, fence); fence = NULL; fence_blanks = 0; pos = adv; continue; }
                if (rest.len == 0) { fence_blanks += 1; pos = adv; continue; }
                while (fence_blanks > 0) {
                    NODE_APPEND(node_create_join(e, (String){0}, JOIN_NL));
                    fence_blanks -= 1;
                }
                String chunk = {rest.data, rest.len};
                if (le < n) chunk.len += 1; // adopt the source '\n'
                emit_capped(e, chunk, (u8)NODE_TEXT, (u8)JOIN_NONE);
                if (le >= n) NODE_APPEND(node_create_join(e, (String){0}, JOIN_NL));
                pos = adv;
                continue;
            }
            // Under-matched prefix: a blank is an interior blank (fence spans
            // it); a non-blank under-match means the prefix broke — close and
            // reprocess the line below.
            if (is_blank(rest)) { fence_blanks += 1; pos = adv; continue; }
            node_close(e, fence); // close: fenced block done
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
                while (depth > target) cont_pop(e, stk, &depth);
                node_close(e, code); // close: code block done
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
            b32 cs0_tab = 0;
            while (cs0 < rest.len && (rest.data[cs0] == ' ' || rest.data[cs0] == '\t')) {
                cs0_tab |= rest.data[cs0] == '\t';
                cs0 += 1;
            }
            String c0 = {rest.data + cs0, rest.len - cs0};
            int mo = 0, mone = 0; u8 mbc = 0;
            isize mlen = c0.len ? list_marker(c0, &mo, &mbc, &mone) : 0;
            if (uc->kind == C_ITEM && mlen && !is_hr(d, (isize)(c0.data - d), le)) {
                u8 partial_indent = list_partial_indent(rest, cs0, mlen, cs0_tab);
                // Sibling item: any marker continues the same list (Markdown.pl).
                // HR guard: `* * *` / `- - -` parse as a marker + content but are
                // thematic breaks (HR wins over bullet), not sibling items.
                // Flush before popping: the paragraph's inline children belong
                // inside the container being closed, so they must be emitted
                // while it is still open (see the matching order at the two
                // other close sites).
                FLUSH_PARA();
                while (depth > matched) cont_pop(e, stk, &depth);
                node_close(e, code); // close: code block done
                code = NULL;
                code_blanks = 0;
                Container *lc = &stk[depth - 1]; // the C_LIST under the popped item
                if (lc->blank_pending) { lc->node->aux |= AUX_LOOSE; lc->blank_pending = 0; }
                Node *item = node_create(e, NODE_LIST_ITEM);
                if (!item) { pos = adv; continue; }
                NODE_APPEND(item);
                stk[depth++] = (Container){C_ITEM, 0, partial_indent, item};
                rest = (String){c0.data + mlen, c0.len - mlen};
                goto redispatch;
            }
            // Does this prefix-less line end the open paragraph? A dropped
            // blockquote marker is more forgiving than a dropped item indent: only
            // a line that cannot be prose breaks out (quote_breakout), where an
            // under-indented item takes the full block_starter set.
            isize c0_abs = (isize)(c0.data - d);
            int ends_para = uc->kind == C_QUOTE
                ? quote_breakout(c0, cs0, d, c0_abs, le)
                : block_starter(c0, cs0, d, c0_abs, le);
            if (para && !ends_para) {
                // Lazy continuation into the open paragraph.
                isize s0 = (isize)(c0.data - d);
                pseg[np++] = (Seg){(u32)s0, (u32)(le - s0)};
                pos = adv;
                continue;
            }
            FLUSH_PARA(); // before the pops -- see the sibling-item path above
            while (depth > matched) cont_pop(e, stk, &depth);
            while (depth > 0 && stk[depth - 1].kind == C_LIST) cont_pop(e, stk, &depth);
            node_close(e, code); // close: code block done
            code = NULL;
            code_blanks = 0;
        }

        // Non-blank content ratifies pending blanks as interior => loose list.
        for (int k = 0; k < depth; k += 1) {
            if (stk[k].kind == C_LIST && stk[k].blank_pending) {
                stk[k].node->aux |= AUX_LOOSE;
                stk[k].blank_pending = 0;
            }
        }

    redispatch:;
        // ---- open new blockquote levels ---------------------------------------
        for (;;) {
            int q = scan_quote(rest, 0);
            if (q == 0) break;
            FLUSH_PARA();
            node_close(e, code); // close: code block done
            code = NULL;
            code_blanks = 0;
            if (depth >= CONT_MAX) break;
            Node *bq = node_create(e, NODE_BLOCKQUOTE);
            if (!bq) break;
            NODE_APPEND(bq);
            stk[depth++] = (Container){C_QUOTE, 0, 0, bq};
            rest = (String){rest.data + q, rest.len - q};
        }


        // rest's leading whitespace, walked once: byte length (rcs, the content
        // start for seg building), width in COLUMNS (rcol, tab -> next multiple
        // of 4, which is what indented code tests) and whether the run held a
        // tab at all (rcs_tab, which a list opener's content column needs).
        // Four things wanted this run -- the prefix-only-quote test, the content
        // start, the column count and the tab test -- and each used to walk it
        // again. rcol != rcs does not answer the tab test: a tab landing on a
        // stop advances the column by one, same as a space.
        //
        // Space-only fast path (columns == bytes): the per-byte column math runs
        // only when a tab is actually present in the leading run, so the hot
        // per-line prologue stays the plain byte scan it was before tabs were
        // handled.
        //
        // rbase is rest's absolute offset — rest.data was advanced past any new
        // blockquote markers, so offsets must derive from it, not pos+off.
        isize rbase = (isize)(rest.data - d);
        isize rcs = 0;
        while (rcs < rest.len && rest.data[rcs] == ' ') rcs += 1;
        isize rcol = rcs;
        b32 rcs_tab = 0;
        if (rcs < rest.len && rest.data[rcs] == '\t') {
            rcs_tab = 1;
            while (rcs < rest.len && (rest.data[rcs] == ' ' || rest.data[rcs] == '\t')) {
                rcol += rest.data[rcs] == '\t' ? 4 - (rcol & 3) : 1;
                rcs += 1;
            }
        }
        // Prefix-only quote line ("> " with nothing after). Stays ahead of the
        // unguarded content.data[0] reads further down, which rely on it.
        if (rcs >= rest.len) { FLUSH_PARA(); pos = adv; continue; }
        isize abs_cs = rbase + rcs;                     // content start in input
        String content = {rest.data + rcs, rest.len - rcs};

        // ---- indented code: >= 4 columns (tab-aware) with no open paragraph ---
        if (rcs > 0 && !para) { // first-byte gate: only ws-led lines can qualify
            if (rcol >= 4) {
                if (!code) {
                    code = node_create(e, NODE_CODE_BLOCK);
                    if (!code) { pos = adv; continue; }
                    NODE_APPEND(code);
                    code_blanks = 0;
                }
                while (code_blanks > 0) {
                    NODE_APPEND(node_create_join(e, (String){0}, JOIN_NL));
                    code_blanks -= 1;
                }
                isize j = rbase + indent_unit(d, rbase, n); // trim one unit
                String chunk = {(u8 *)d + j, le - j};
                if (le < n) chunk.len += 1; // adopt the source '\n'
                emit_capped(e, chunk, (u8)NODE_TEXT, (u8)JOIN_NONE);
                if (le >= n) NODE_APPEND(node_create_join(e, (String){0}, JOIN_NL));
                pos = adv;
                continue;
            }
        }
        node_close(e, code); // close: code block done
        code = NULL;
        code_blanks = 0;

        // ---- fenced block opener at content indent 0 --------------------------
        // 3+ backticks with no more after (info string is discarded — current
        // behavior), or a lone '{'. The inline `{...}` form needs its closer on
        // the same line, so a line that is nothing but '{' can only be a block
        // opener, and an unclosed one runs to EOF like an unclosed code fence.
        // Both are block starters like any other, so a depth-0 paragraph still
        // swallows them as literal text and only a container's line-by-line
        // continuation lets them interrupt (see the blank-delimited rule below).
        //
        // One test, not two: a second `rcs == 0 && content.data[0] == ...` block
        // for braces measured -3.2% AST on brace-free prose (0/10 layouts won).
        if (rcs == 0 && (content.data[0] == '`' || content.data[0] == '{')) {
            b32 tick = content.data[0] == '`';
            isize count = 0;
            b32 valid;
            if (tick) {
                while (count < content.len && content.data[count] == '`') count += 1;
                valid = count >= 3;
                for (isize j = count; valid && j < content.len; j += 1)
                    if (content.data[j] == '`') valid = 0;
            } else {
                valid = 1;
                for (isize j = 1; valid && j < content.len; j += 1)
                    if (content.data[j] != ' ' && content.data[j] != '\t') valid = 0;
            }
            if (valid) {
                FLUSH_PARA();
                fence = node_create(e, tick ? NODE_CODE_BLOCK : NODE_CUSTOM);
                if (fence) {
                    NODE_APPEND(fence);
                    fence_depth = depth;
                    fence_blanks = 0;
                    fence_count = tick ? (int)count : 0; // 0: closes on a lone '}'
                }
                pos = adv;
                continue;
            }
        }

        // ---- HTML block: top level only, block-tag whitelist / '<!' -----------
        // (Inside containers, or for inline-level tags, the line is a paragraph
        // and its tags resolve as inline HTML spans.)
        if (depth == 0 && rcs <= 3 && content.data[0] == '<' &&
            is_html_block_start(d, abs_cs, n)) {
            FLUSH_PARA();
            isize hpos = abs_cs;
            Node *html = parse_html_block(e, input, nl, abs_cs, &hpos);
            node_close(e, html); // close: html block's line children done
            if (html) NODE_APPEND(html);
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
                    e->has_refs = 1;
                    Node *refs = node_create(e, NODE_REF_DEFS);
                    if (refs) NODE_APPEND(refs);
                    isize p2 = pos;
                    for (;;) {
                        if (refs) {
                            Node *def = node_create(e, NODE_REF_DEF);
                            if (def) {
                                // A definition is nothing but its three parts,
                                // so they are its only children and its own text
                                // field stays unused -- same shape as a LINK.
                                emit_link_fields(e, url, title, id);
                                node_close(e, def); // close: the def's field children
                                NODE_APPEND(def);
                            }
                        }
                        { isize ee = bits_next(nl, p2, n); p2 = ee < n ? ee + 1 : n; }
                        if (used_next) { isize ee = bits_next(nl, p2, n); p2 = ee < n ? ee + 1 : n; }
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
                    node_close(e, refs); // close: ref-def group done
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
            Node *hr = node_create(e, NODE_HR);
            if (hr) NODE_APPEND(hr);
            pos = adv;
            continue;
        }

        // ---- list opener: marker at content start => NODE_LIST + first item ----
        {
            int lo = 0, lone = 0; u8 lbc = 0;
            isize lm = list_marker(content, &lo, &lbc, &lone);
            if (lm && depth + 2 <= CONT_MAX) {
                u8 partial_indent = list_partial_indent(rest, rcs, lm, rcs_tab);
                FLUSH_PARA();
                Node *list = node_create(e, NODE_LIST);
                Node *item = list ? node_create(e, NODE_LIST_ITEM) : NULL;
                if (!item) { pos = adv; continue; }
                list->aux = (i16)(lo ? AUX_ORDERED : 0);
                list->level = lo ? 0 : lbc; // bullet char for the formatter
                NODE_APPEND(list);
                stk[depth] = (Container){C_LIST, 0, 0, list};
                depth += 1;
                stk[depth++] = (Container){C_ITEM, 0, partial_indent, item};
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
                // An underline may be indented 0-3 columns; at 4 it is indented
                // code / paragraph text, not an underline (cmark and Markdown.pl
                // agree that `Foo\n    ---` stays a paragraph). Columns, not bytes:
                // one tab also reaches 4. Same arithmetic as the indented-code path.
                isize c2 = 0, col2 = 0;
                while (c2 < r2.len && (r2.data[c2] == ' ' || r2.data[c2] == '\t')) {
                    col2 += r2.data[c2] == '\t' ? 4 - (col2 & 3) : 1;
                    c2 += 1;
                }
                String u2 = {r2.data + c2, r2.len - c2};
                while (u2.len > 0 && (u2.data[u2.len - 1] == ' ' || u2.data[u2.len - 1] == '\t')) u2.len -= 1;
                int lvl = col2 >= 4 ? 0 : setext_underline(u2);
                if (lvl > 0) {
                    FLUSH_PARA();
                    Node *h = node_create(e, NODE_HEADER);
                    if (h) {
                        h->level = (u8)lvl;
                        isize he = le;
                        while (he > abs_cs && (d[he - 1] == ' ' || d[he - 1] == '\t')) he -= 1;
                        Seg s = {(u32)abs_cs, (u32)(he - abs_cs)};
                        scratch->ptr = sb;
                        resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, brk);
                        node_close(e, h); // close: header inline children done
                        NODE_APPEND(h);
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
                Node *h = node_create(e, NODE_HEADER);
                if (h) {
                    h->level = (u8)lvl;
                    Seg s = {(u32)(rbase + hs), (u32)(he - hs)};
                    scratch->ptr = sb;
                    resolve_segs(e, h, input, &s, 0, 1, 0, a, scratch, doc_sp, brk);
                    node_close(e, h); // close: header inline children done
                    NODE_APPEND(h);
                }
                pos = adv;
                continue;
            }
        }

        // ---- paragraph: open (linked now) + append this line's content seg ----
        if (!para) {
            para = node_create(e, NODE_PARAGRAPH);
            if (!para) { pos = adv; continue; }
            NODE_APPEND(para);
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
        // Counters: how often a hop is attempted, how often it actually advances,
        // and how many source lines it swallowed. The hop is the soft-wrap fast
        // path -- when it fires, the lines it covers skip the per-line loop below
        // entirely -- so hit rate and run length say whether the loop below is on
        // the hot path at all for a given document shape.
        if (depth == 0) {
            if (stop) {
                isize S = bits_next(stop, le, n);
                BSTAT(hop_tries, 1);
                if (S > le) {
                    BSTAT(hop_hits, 1);
                    BSTAT(hop_lines, bits_count(nl, le, S));
                    pseg[np - 1].len = (u32)(S - pseg[np - 1].off); pos = S < n ? S + 1 : n;
                }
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
                BSTAT(hop_loop_lines, 1);
                if (stop) {
                    isize S = bits_next(stop, le2, n);
                    BSTAT(hop_tries, 1);
                    if (S > le2) {
                        BSTAT(hop_hits, 1);
                        BSTAT(hop_lines, bits_count(nl, le2, S));
                        pseg[np - 1].len = (u32)(S - pseg[np - 1].off); le2 = S;
                    }
                }
                pos = le2 < n ? le2 + 1 : n;
            }
        }
    }
    FLUSH_PARA();
    while (depth > 0) cont_pop(e, stk, &depth); // propagate loose on open lists
    node_close(e, code);  // close: an code/fence block still open at EOF
    node_close(e, fence);
    node_close(e, doc);   // close: the root spans every node emitted
#undef CUR
#undef FLUSH_PARA
    return doc;
}

// ----------------------------------------------------------------------------
// Public entry: scan substrate + block pass.
//
// Two arenas out of the caller's one buffer, split 3/4 : 1/4:
//
//   main     head -> nodes, and nothing else. Kept exclusive so the nodes form
//                    one unbroken run, which is what lets the flat AST hand
//                    back a single contiguous array.
//            tail -> everything else that outlives the parse: the nl/stop/sp/brk
//                    bitmaps, link data, the pseg array, multi-line graf copies
//                    and their segment maps. Also the renderer's cached
//                    escape bitmap and ref table (see md_render_html).
//   scratch  transient per-leaf token arrays, rewound per leaf. Still its own
//            arena rather than main's tail: a leaf's token array is live while
//            resolve_segs makes *permanent* tail allocations, so one rewinding
//            bump region could not hold both.
//
// Only the main arena's internal head/tail division is dynamic; the 3/4 : 1/4
// figure is the fixed part, and scratch peak is one leaf's tokens.
// ----------------------------------------------------------------------------
MdDoc *md_parse(String input, void *arena_buf, isize arena_size) {
    isize scratch_size = arena_size / 4;
    isize main_size = arena_size - scratch_size;
    Arena *arena = arena_init(arena_buf, main_size);
    Arena *scratch = arena_init((char *)arena_buf + main_size, scratch_size);
    if (!arena || !scratch) return NULL;
    NlStop ns = scan_nl_stop(input, arena);
    if (!ns.nl) return NULL;

    Emit em = {0};
    em.a = arena;
    em.doc = input.data;
    em.doc_len = input.len;
    Node *root = parse_doc(&em, input, ns.nl, ns.stop, ns.sp, ns.brk, arena, scratch);
    if (!root || arena->oom || scratch->oom) return NULL;

    // The nodes ARE the result: they were written straight into the arena head,
    // in preorder, with skip maintained. Nothing is converted or copied -- the
    // header just points at them.
    MdDoc *doc = arena_alloc_tail(arena, (isize)sizeof(MdDoc));
    if (!doc || arena->oom) return NULL;
    doc->nodes = (MdNode *)arena->base;
    doc->node_count = em.n;
    doc->base = input.data;
    doc->len = input.len;
    doc->arena = arena;
    doc->esc_bits = NULL;
    doc->refs = NULL;
    doc->has_refs = em.has_refs;
    return doc;
}

#endif // PARSER_C

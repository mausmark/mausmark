// =============================================================================
// Markdown Parser — feature layer.
// Depends only on base.h. Pure: takes an arena, returns/renders an AST.
// Platform/IO (buffer provisioning, md_to_html) lives in os.c.
//
// This is an amalgamation unit: it is #included into a platform root (os.c,
// wasm.c) to form one translation unit per binary. The guard makes a double
// include within a TU a no-op rather than a duplicate-definition error.
// =============================================================================
#ifndef MARKDOWN_C
#define MARKDOWN_C

#include "markdown.h"

// NEON 16-byte scanning on arm64 (compiler header, freestanding-safe); other
// targets use the portable SWAR path (base.h).
#if defined(__aarch64__)
#include <arm_neon.h>
// Nibble mask of v: 0xF nibble per nonzero byte; ctz(m) >> 2 is the byte index.
static inline u64 neon_nonzero_mask(uint8x16_t v) {
    uint8x16_t t = vtstq_u8(v, v);
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(t), 4)), 0);
}
// 1-bit-per-byte mask over a full 64-byte block: v0..v3 are the four 16-byte
// lanes (bytes 0-15, 16-31, 32-47, 48-63); result bit j is set iff lane byte j
// is nonzero. Matches the scalar 1ULL<<(i&63) layout, so bits_next is unchanged.
// A vpaddq tree reduces all four vectors with a single SIMD->GPR extract, vs the
// per-lane vaddv+fmov this replaces. vtstq normalizes class lanes (the sp/esc
// tables yield single-bit masks, not 0xFF) before applying the bit weights.
static inline u64 neon_movemask64(uint8x16_t v0, uint8x16_t v1,
                                  uint8x16_t v2, uint8x16_t v3) {
    static const u8 bitsel[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    uint8x16_t bm = vld1q_u8(bitsel);
    uint8x16_t t0 = vandq_u8(vtstq_u8(v0, v0), bm);
    uint8x16_t t1 = vandq_u8(vtstq_u8(v1, v1), bm);
    uint8x16_t t2 = vandq_u8(vtstq_u8(v2, v2), bm);
    uint8x16_t t3 = vandq_u8(vtstq_u8(v3, v3), bm);
    uint8x16_t s0 = vpaddq_u8(t0, t1); // pairwise add: [sums(t0) | sums(t1)]
    uint8x16_t s1 = vpaddq_u8(t2, t3);
    s0 = vpaddq_u8(s0, s1);
    s0 = vpaddq_u8(s0, s0);
    return vgetq_lane_u64(vreinterpretq_u64_u8(s0), 0);
}
#endif

// =============================================================================
// Parser Input and Helper Functions
// =============================================================================

// Link reference definitions ([id]: url "title"), collected document-wide.
typedef struct LinkRef {
    String id;
    String url;
    String title;
    struct LinkRef *next;
} LinkRef;

// Parser type needs to be defined before forward declarations
typedef struct Parser {
    Arena *arena;
    String input;
    int pos;
    int line;
    int line_start;
    LinkRef *refs;   // head of collected link reference definitions

    // Position bitmaps from the classify pre-pass: 1 bit per input byte, one
    // u64 per 64 bytes (bit i of word w is set iff input byte w*64+i is in the
    // class). Scanning jumps via ctz instead of re-reading bytes.
    const u64 *nl_bits;   // '\n'
    const u64 *sp_bits;   // inline specials (kept in sync with inline_special)
    const u64 *esc_bits;  // & < > " (html escape candidates)
} Parser;

// First position >= pos whose bitmap nibble is set, or limit if none.
static isize bits_next(const u64 *bm, isize pos, isize limit) {
    if (pos >= limit) return limit;
    isize w = pos >> 6;
    u64 m = bm[w] & (~0ULL << (pos & 63));
    isize wlimit = (limit + 63) >> 6;
    while (!m) {
        if (++w >= wlimit) return limit;
        m = bm[w];
    }
    isize r = (w << 6) + __builtin_ctzll(m);
    return r < limit ? r : limit;
}

// Forward declarations for node functions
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
} NodeType;

// Boxed payloads kept off the Node so the common nodes (TEXT/EMPH/PARAGRAPH/…)
// stay small: only LINK/IMAGE and the single NODE_DOC pay the extra allocation.
typedef struct {
    String url;
    String title;
} LinkData;                 // NODE_LINK, NODE_IMAGE

typedef struct {
    const u8 *base;         // input extent the AST slices point into
    isize len;
    const u64 *esc_bits;    // escape-candidate bitmap (see Parser)
} DocSrc;                   // NODE_DOC: render fast-path context

struct Node {
    NodeType type;
    int level;              // header level (NODE_HEADER)
    String raw_text;        // TEXT, CODE_SPAN, IMAGE alt, NODE_HTML slice, CUSTOM

    // Children
    struct Node *first_child;
    struct Node *last_child;
    struct Node *next_sibling;

    // Type-specific data (8 bytes: boxed pointers or the inline list flags)
    union {
        LinkData *link;     // NODE_LINK, NODE_IMAGE
        DocSrc   *src;      // NODE_DOC
        struct {
            int ordered;
            int loose;      // blank-separated items: <p>-wrap item content
        } list_meta;        // NODE_LIST, NODE_LIST_ITEM
    };
};

static Node *node_create(Arena *a, NodeType type);
static void node_append_child(Node *parent, Node *child);
static Node *node_create_text(Arena *a, String text);

static String parser_peek_line(Parser *p);
static String parser_read_line(Parser *p);
static int parser_is_blank(String line);
static int parser_is_setext_underline(String line);
static int parser_is_hr(String line);
static int parser_is_html_block(String line);
static Node *parse_html_block(Parser *p);
static Node *parse_atx_header(Parser *p, String line);
static Node *parse_setext_header(Parser *p, String line, int level);
static Node *parse_inline(Parser *p, String text);
static void parse_blocks(Parser *p, Node *parent);
static int classify_input(Parser *p);

static String parser_peek_line(Parser *p) {
    int start = p->pos;
    int end = (int)bits_next(p->nl_bits, start, p->input.len);
    return (String){p->input.data + start, end - start};
}

static String parser_read_line(Parser *p) {
    int start = p->pos;
    p->pos = (int)bits_next(p->nl_bits, start, p->input.len);
    int len = p->pos - start;
    if (p->pos < p->input.len) {
        p->pos++; // consume newline
        p->line++;
        p->line_start = p->pos;
    }
    return (String){p->input.data + start, len};
}

static int parser_is_blank(String line) {
    for (int i = 0; i < line.len; i++) {
        if (!char_is_space(line.data[i])) return 0;
    }
    return 1;
}

static int parser_is_setext_underline(String line) {
    if (line.len < 3) return 0;
    u8 c = line.data[0];
    if (c != '=' && c != '-') return 0;
    for (int i = 1; i < line.len; i++) {
        if (line.data[i] != c) return 0;
    }
    return c == '=' ? 1 : 2; // 1 for h1 (=), 2 for h2 (-)
}

static int parser_is_hr(String line) {
    if (line.len < 3) return 0;
    u8 c = line.data[0];
    if (c != '-' && c != '*' && c != '_') return 0;
    for (int i = 1; i < line.len; i++) {
        if (line.data[i] != c && !char_is_space(line.data[i])) return 0;
    }
    return 1;
}

// Line-prefix scanners for the container stack. Original Markdown uses a
// fixed indent unit: 4 spaces or 1 tab (1-3 spaces before a tab also count
// as one unit; input is not detabbed).
static int scan_indent_unit(String s, int off) {
    int i = off, sp = 0;
    while (sp < 4 && i < s.len && s.data[i] == ' ') { i++; sp++; }
    if (sp == 4) return i - off;
    if (i < s.len && s.data[i] == '\t') return i + 1 - off;
    return 0;
}

// Blockquote marker: up to 3 leading spaces, '>', one optional space (only
// one — '>     code' keeps 4 spaces and stays a code block in the quote).
static int scan_quote_marker(String s, int off) {
    int i = off, sp = 0;
    while (sp < 3 && i < s.len && s.data[i] == ' ') { i++; sp++; }
    if (i >= s.len || s.data[i] != '>') return 0;
    i++;
    if (i < s.len && s.data[i] == ' ') i++;
    return i - off;
}

// List marker: up to 3 leading spaces, then "* "/"+ "/"- " or "12. ".
// Returns the content offset (post-marker whitespace swallowed), 0 if none.
static int scan_list_marker(String s, int off, int *ordered) {
    int i = off, sp = 0;
    while (sp < 3 && i < s.len && s.data[i] == ' ') { i++; sp++; }
    if (i >= s.len) return 0;
    u8 c = s.data[i];
    int ord = 0;
    if (c == '*' || c == '+' || c == '-') {
        i++;
    } else if (char_is_digit(c)) {
        while (i < s.len && char_is_digit(s.data[i])) i++;
        if (i >= s.len || s.data[i] != '.') return 0;
        i++;
        ord = 1;
    } else {
        return 0;
    }
    if (i >= s.len || (s.data[i] != ' ' && s.data[i] != '\t')) return 0;
    while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t')) i++;
    if (ordered) *ordered = ord;
    return i - off;
}

// Markdown.pl's block-level tag set ($g_block_tags). A line that opens with one
// of these (or a closing form) starts an HTML block; a line led by any other tag
// (inline-level: <a>, <b>, <sup>, <img>, ...) is a normal paragraph whose tags
// pass through via the inline parser. Compared case-insensitively.
static int str_eq_ci(String a, String b);
static int ascii_lower(u8 c);
static int is_block_html_tag(String name) {
    static const String tags[] = {
        S("p"), S("div"), S("blockquote"), S("pre"), S("table"), S("dl"),
        S("ol"), S("ul"), S("address"), S("script"), S("noscript"), S("form"),
        S("fieldset"), S("iframe"), S("math"), S("ins"), S("del"),
        S("h1"), S("h2"), S("h3"), S("h4"), S("h5"), S("h6"), S("hr"),
    };
    for (isize k = 0; k < (isize)(sizeof(tags) / sizeof(tags[0])); k++) {
        if (str_eq_ci(name, tags[k])) return 1;
    }
    return 0;
}

// Block-level HTML: a line at the left margin opening with '<' + a block-level
// tag name (or '<!' comment/declaration). Such a block passes through verbatim
// (no escaping, no <p> wrap, no inline processing). A named block element runs
// through its matching </tag> (spanning interior blank lines); a comment or a
// closeless tag (e.g. <hr>) terminates at the next blank line.
static int parser_is_html_block(String line) {
    if (line.len < 2 || line.data[0] != '<') return 0;
    int i = 1;
    if (line.data[i] == '!') return 1; // comment / declaration
    if (line.data[i] == '/') i++;      // closing tag
    int s = i;
    while (i < line.len && char_is_alnum(line.data[i])) i++;
    if (i == s) return 0;
    return is_block_html_tag(str_slice(line, s, i - s));
}

// Match a closing tag "</name>" (case-insensitive) at position i.
static int close_tag_at(String line, int i, String name) {
    if (i + 2 + (int)name.len >= line.len + 1) return 0;
    if (line.data[i] != '<' || line.data[i + 1] != '/') return 0;
    int j = i + 2, k = 0;
    while (j < line.len && k < name.len &&
           ascii_lower(line.data[j]) == ascii_lower(name.data[k])) { j++; k++; }
    return k == name.len && j < line.len && line.data[j] == '>';
}

// Find a closing "</name>". On the opening line the closer may sit anywhere
// (e.g. <h2 id=...>x</h2>); on later lines it sits at the start (after optional
// indent), as in Markdown.pl's nested-block pass — which lets us skip scanning
// long content lines for a closer they don't carry.
static int line_has_close_tag(String line, String name, int anywhere) {
    if (!anywhere) {
        int i = 0;
        while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i++;
        return close_tag_at(line, i, name);
    }
    for (int i = 0; i + 2 + (int)name.len < line.len + 1; i++) {
        if (close_tag_at(line, i, name)) return 1;
    }
    return 0;
}

static Node *parse_html_block(Parser *p) {
    Node *html = node_create(p->arena, NODE_HTML);
    if (!html) return NULL;

    int start = p->pos;

    // Opening tag name (the first line is already validated). A named element
    // spans interior blank lines until its </tag> closer (Markdown.pl's
    // _HashHTMLBlocks liberal pass); a comment ('<!') or a closeless tag (<hr>)
    // has no closer, so it terminates at the next blank line.
    String first = parser_peek_line(p);
    String name = {0};
    int has_close = 0;
    if (first.len >= 2 && first.data[1] != '!') {
        int i = 1;
        if (first.data[i] == '/') i++;
        int s = i;
        while (i < first.len && char_is_alnum(first.data[i])) i++;
        name = str_slice(first, s, i - s);
        has_close = !str_eq_ci(name, S("hr"));
    }

    int end = start;
    int found = 0;
    int opening = 1;
    int blank_end = -1, blank_pos = -1; // first-blank fallback when no closer
    while (p->pos < p->input.len) {
        int line_start = p->pos;
        String line = parser_read_line(p);
        if (parser_is_blank(line)) {
            if (!has_close) { p->pos = line_start; break; }
            if (blank_end < 0) { blank_end = end; blank_pos = line_start; }
            continue; // interior blank: keep scanning for the closer
        }
        end = line_start + (int)line.len; // content end, excluding trailing newline
        if (has_close && line_has_close_tag(line, name, opening)) { found = 1; break; }
        opening = 0;
    }
    // Closer never appeared: fall back to blank-line termination rather than
    // swallowing the rest of the document.
    if (has_close && !found && blank_end >= 0) {
        end = blank_end;
        p->pos = blank_pos;
    }

    html->raw_text = str_slice(p->input, start, end - start);
    return html;
}

// =============================================================================
// AST Node Types
// =============================================================================

// Node creation and manipulation. Arena memory is zeroed (zero-is-init), so a
// fresh node already has empty String fields and NULL children — set only type.
static Node *node_create(Arena *a, NodeType type) {
    Node *n = arena_alloc(a, sizeof(Node));
    if (!n) return NULL;
    n->type = type;
    return n;
}

static void node_append_child(Node *parent, Node *child) {
    if (!parent || !child) return;
    if (!parent->first_child) {
        parent->first_child = child;
        parent->last_child = child;
    } else {
        parent->last_child->next_sibling = child;
        parent->last_child = child;
    }
}

static Node *node_create_text(Arena *a, String text) {
    Node *n = node_create(a, NODE_TEXT);
    if (n) n->raw_text = text;
    return n;
}

// Attach a boxed LinkData to a LINK/IMAGE node. Returns it (zeroed), or NULL on
// arena exhaustion — the node then renders with an empty href/src.
static LinkData *node_link_data(Arena *a, Node *n) {
    LinkData *ld = arena_alloc(a, sizeof(LinkData));
    n->link = ld;
    return ld;
}

// =============================================================================
// Parser
// =============================================================================

static Parser *parser_create(Arena *arena, String input) {
    Parser *p = arena_alloc(arena, sizeof(Parser));
    if (!p) return NULL;
    p->arena = arena;
    p->input = input;
    p->pos = 0;
    p->line = 1;
    p->line_start = 0;
    p->refs = NULL;
    if (!classify_input(p)) return NULL; // bitmaps did not fit the arena
    return p;
}

static Node *parse_atx_header(Parser *p, String line) {
    if (line.len == 0 || line.data[0] != '#') return NULL;

    int level = 0;
    while (level < 6 && level < line.len && line.data[level] == '#') {
        level++;
    }

    // Skip extra leading hashes (7+ caps at h6)
    int i = level;
    while (i < line.len && line.data[i] == '#') i++;

    // Skip whitespace
    while (i < line.len && char_is_space(line.data[i])) i++;

    Node *header = node_create(p->arena, NODE_HEADER);
    if (!header) return NULL;
    header->level = level;

    // Drop the optional closing hash run: "## T ##" -> "T".
    String text = str_trim_right(str_slice(line, i, line.len - i));
    while (text.len > 0 && text.data[text.len - 1] == '#') text.len--;
    text = str_trim_right(text);

    if (text.len > 0) {
        Node *content = parse_inline(p, text);
        if (content) node_append_child(header, content);
    }

    return header;
}

static Node *parse_setext_header(Parser *p, String line, int level) {
    // line is the text line, level is 1 (===) or 2 (---)
    Node *header = node_create(p->arena, NODE_HEADER);
    if (!header) return NULL;
    header->level = level;

    String text = str_trim(line);
    if (text.len > 0) {
        Node *content = parse_inline(p, text);
        if (content) node_append_child(header, content);
    }

    // Consume the underline line
    parser_read_line(p);

    return header;
}

// =============================================================================
// Link reference definitions
// =============================================================================

static int ascii_lower(u8 c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int str_eq_ci(String a, String b) {
    if (a.len != b.len) return 0;
    for (isize i = 0; i < a.len; i++) {
        if (ascii_lower(a.data[i]) != ascii_lower(b.data[i])) return 0;
    }
    return 1;
}

// A line that is nothing but a closed quoted/paren title (any leading ws):
// the optional continuation line of a link definition.
static int parse_title_line(String line, String *title) {
    int i = 0;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i++;
    if (i >= line.len) return 0;
    u8 q = line.data[i];
    if (q != '"' && q != '\'' && q != '(') return 0;
    u8 close = q == '(' ? ')' : q;
    i++;
    int ts = i;
    while (i < line.len && line.data[i] != close) i++;
    if (i >= line.len) return 0;
    *title = str_slice(line, ts, i - ts);
    i++;
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i++;
    return i >= line.len;
}

// Parse "[id]: url \"title\"" (id up to 3 spaces indent). Returns 1 on match.
// The title may instead sit alone on `next`; *used_next reports that.
static int parse_link_def(String line, String next, String *id, String *url,
                          String *title, int *used_next) {
    *used_next = 0;
    int i = 0;
    while (i < line.len && line.data[i] == ' ') i++;
    if (i > 3) return 0; // 4+ spaces is an indented code block, not a definition
    if (i >= line.len || line.data[i] != '[') return 0;
    i++;
    int id_start = i;
    while (i < line.len && line.data[i] != ']') i++;
    if (i >= line.len) return 0;
    *id = str_slice(line, id_start, i - id_start);
    i++; // ]
    if (i >= line.len || line.data[i] != ':') return 0;
    i++; // :
    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i++;

    int url_start, url_end;
    if (i < line.len && line.data[i] == '<') {
        i++;
        url_start = i;
        while (i < line.len && line.data[i] != '>') i++;
        url_end = i;
        if (i < line.len) i++;
    } else {
        url_start = i;
        while (i < line.len && line.data[i] != ' ' && line.data[i] != '\t') i++;
        url_end = i;
    }
    if (url_end == url_start) return 0; // empty url => not a definition
    *url = str_slice(line, url_start, url_end - url_start);

    while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i++;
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
        i++;
        int ts = i;
        while (i < line.len && line.data[i] != close) i++;
        if (i >= line.len) return 0; // unterminated title
        *title = str_slice(line, ts, i - ts);
        i++;
        while (i < line.len && (line.data[i] == ' ' || line.data[i] == '\t')) i++;
        if (i < line.len) return 0; // trailing garbage
    }
    return 1;
}

// Returns 0 for no match, 1 for a one-line definition, 2 if the next line
// holds the title (caller must consume it too).
static int parser_is_link_def(String line, String next) {
    String id, url, title;
    int used_next;
    if (!parse_link_def(line, next, &id, &url, &title, &used_next)) return 0;
    return used_next ? 2 : 1;
}

static LinkRef *lookup_ref(Parser *p, String id) {
    for (LinkRef *r = p->refs; r; r = r->next) {
        if (str_eq_ci(r->id, id)) return r;
    }
    return NULL;
}

// Pre-pass: scan the whole input and record every block-level link definition,
// so references can resolve regardless of definition order.
static void collect_link_defs(Parser *p) {
    // A definition must open with '[' at a line start (<=3 leading spaces).
    // Jump '['-to-'[' via the inline-special bitmap rather than walking every
    // line: prose is ~1 special per few hundred bytes vs one bits_next per
    // line, and almost every hit here is a non-'[' special or a mid-line '['
    // that the line-start gate rejects in a couple of byte loads.
    u8 *d = p->input.data;
    isize len = p->input.len;
    isize i = 0;
    while ((i = bits_next(p->sp_bits, i, len)) < len) {
        if (d[i] != '[') { i++; continue; }
        // Line-start gate: only spaces between '[' and the preceding newline/BOL.
        isize bs = i;
        while (bs > 0 && d[bs - 1] == ' ') bs--;
        if (bs != 0 && d[bs - 1] != '\n') { i = bits_next(p->nl_bits, i, len) + 1; continue; }

        isize le = bits_next(p->nl_bits, i, len);
        String line = {d + bs, le - bs};
        isize ns = le < len ? le + 1 : le;
        isize ne = bits_next(p->nl_bits, ns, len);
        String next = {d + ns, ne - ns};

        String id, url, title;
        int used_next;
        if (parse_link_def(line, next, &id, &url, &title, &used_next)) {
            LinkRef *r = arena_alloc(p->arena, sizeof(LinkRef));
            if (r) {
                r->id = id;
                r->url = url;
                r->title = title;
                r->next = p->refs;
                p->refs = r;
            }
            i = used_next ? (ne < len ? ne + 1 : ne) : (le < len ? le + 1 : le);
        } else {
            i = le < len ? le + 1 : le; // no other line-start '[' on this line
        }
    }
}

// First bytes that can start a non-paragraph block (or need per-line work):
// blank, indent, ATX, quote, HTML, link def, list markers / hr / setext chars.
static const u8 block_starter[256] = {
    ['\n'] = 1, [' '] = 1, ['\t'] = 1, ['#'] = 1, ['>'] = 1, ['<'] = 1,
    ['['] = 1, ['*'] = 1, ['+'] = 1, ['-'] = 1, ['='] = 1, ['_'] = 1,
    ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1,
    ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
};

// First-byte gate for the per-line block cascade (link def / hr / HTML block /
// list marker / ATX). A line whose first post-prefix byte is not here cannot
// fire any of them (leading-space forms still begin with ' '); it is a
// paragraph and skips the cascade with one load. Decider-bytes still run the
// scalar scanners that read the follow-on bytes. NOT here on purpose: '\t'
// (only indented code, checked separately), '=' / '>' (consumed before the
// cascade), '\n' (blank, handled earlier).
static const u8 line_dispatch[256] = {
    [' '] = 1, ['['] = 1, ['#'] = 1, ['<'] = 1,
    ['*'] = 1, ['+'] = 1, ['-'] = 1, ['_'] = 1,
    ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1,
    ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
};

// The unified container stack: blockquotes, lists and list items in one
// structure. A C_LIST consumes no line prefix and is always immediately
// followed by its open C_ITEM; per line, each C_QUOTE wants a '>' marker and
// each C_ITEM wants one indent unit.
enum { C_QUOTE, C_LIST, C_ITEM };
enum { CONT_MAX = 96 }; // deeper nesting degrades to literal content

typedef struct {
    u8 kind;
    u8 blank_pending; // C_LIST: blank seen since the last content (loose?)
    Node *node;
} Container;

// Match a raw line's prefix against the open containers. Returns how many
// matched; *off is where the unconsumed content starts.
static int match_prefix(const Container *stk, int depth, String raw, isize *off) {
    isize o = 0;
    int m = 0;
    for (; m < depth; m++) {
        if (stk[m].kind == C_LIST) continue;
        int n = stk[m].kind == C_QUOTE ? scan_quote_marker(raw, (int)o)
                                       : scan_indent_unit(raw, (int)o);
        if (n == 0) break;
        o += n;
    }
    *off = o;
    return m;
}

// Pop the innermost container. Closing a list stamps its loose/tight verdict
// onto the items (the renderer wraps loose item content in <p>).
static void cont_pop(Container *stk, int *depth) {
    Container *c = &stk[--*depth];
    if (c->kind == C_LIST) {
        int loose = c->node->list_meta.loose;
        for (Node *it = c->node->first_child; it; it = it->next_sibling) {
            it->list_meta.loose = loose;
        }
    }
}

// Open-paragraph accumulator. Lines are collected as source slices and the
// whole graf is inline-parsed once at close (Markdown.pl whole-graf
// semantics: emphasis/code spans/links match across wrapped lines). Adjacent
// source lines merge into one slice, so plain paragraphs stay zero-copy and
// keep the bitmap fast paths; only prefix-stripped grafs (quotes, items) get
// concatenated into the arena at close.
typedef struct ParaSeg {
    String s;
    struct ParaSeg *next;
} ParaSeg;

typedef struct {
    Node *node;          // the NODE_PARAGRAPH, already in the tree
    ParaSeg *head, *tail;
    int hard_break;      // some line ends with 2+ spaces: run the br pass
} Para;

static void para_append(Parser *p, Para *para, String line) {
    if (line.len >= 2 && line.data[line.len - 1] == ' ' && line.data[line.len - 2] == ' ') {
        para->hard_break = 1;
    }
    // The byte between adjacent source lines is exactly the '\n' the graf
    // join would synthesize: extend the previous slice across it.
    if (para->tail && para->tail->s.data + para->tail->s.len + 1 == line.data) {
        para->tail->s.len += 1 + line.len;
        return;
    }
    ParaSeg *seg = arena_alloc(p->arena, sizeof(ParaSeg));
    if (!seg) return;
    seg->s = line;
    if (para->tail) para->tail->next = seg;
    else para->head = seg;
    para->tail = seg;
}

// Markdown.pl's _DoHardBreaks runs after emphasis, over the whole graf:
// " {2,}\n" -> " <br />\n". The graf was parsed with the spaces in place, so
// split the text nodes after the fact. Recursion is bounded by the inline
// nesting caps (same shape as render_node).
static void para_break_pass(Arena *a, Node *node) {
    for (Node *child = node->first_child; child; child = child->next_sibling) {
        if (child->type == NODE_CODE_SPAN) continue;
        if (child->type != NODE_TEXT) {
            para_break_pass(a, child);
            continue;
        }
        String t = child->raw_text;
        for (isize i = 1; i < t.len; i++) {
            if (t.data[i] != '\n') continue;
            isize sp = 0;
            while (sp < i && t.data[i - 1 - sp] == ' ') sp++;
            if (sp < 2) continue;
            // Keep one space, insert <br />, resume from the '\n'.
            Node *br = node_create(a, NODE_LINE_BREAK);
            Node *tail = node_create_text(a, str_slice(t, i, t.len - i));
            if (!br || !tail) return;
            child->raw_text = str_slice(t, 0, i - sp + 1);
            tail->next_sibling = child->next_sibling;
            br->next_sibling = tail;
            child->next_sibling = br;
            if (node->last_child == child) node->last_child = tail;
            child = br; // the for-loop step lands on `tail`
            break;
        }
    }
}

// Close the open paragraph: join segments, inline-parse once, place breaks.
static void para_flush(Parser *p, Para *para) {
    if (!para->node) return;
    Node *pn = para->node;
    ParaSeg *head = para->head;
    int hard_break = para->hard_break;
    *para = (Para){0};
    if (!head) return;

    // Graf-level trim (Markdown.pl trims the graf, not interior lines).
    head->s = str_trim_left(head->s);
    ParaSeg *last = head;
    while (last->next) last = last->next;
    last->s = str_trim_right(last->s);

    String graf;
    if (!head->next) {
        graf = head->s; // common case: one slice, zero-copy
    } else {
        isize total = -1;
        for (ParaSeg *seg = head; seg; seg = seg->next) total += seg->s.len + 1;
        u8 *buf = arena_alloc(p->arena, total);
        if (!buf) return;
        isize n = 0;
        for (ParaSeg *seg = head; seg; seg = seg->next) {
            if (n > 0) buf[n++] = '\n';
            mem_copy(buf + n, seg->s.data, seg->s.len);
            n += seg->s.len;
        }
        graf = (String){buf, total};
    }

    Node *t = parse_inline(p, graf);
    if (t) {
        node_append_child(pn, t);
        // Walk from the paragraph: parse_inline may return a bare text node.
        if (hard_break) para_break_pass(p->arena, pn);
    }
}

// Parse the block sequence of p->input into `parent`'s children. One pass,
// one line at a time, no recursion and no content recopy: each line's prefix
// (quote markers, item indent) is matched against the container stack where
// it lies, and only the remainder is dispatched. Indented code and HTML
// blocks accumulate as child slices of the input (the renderer concatenates).
static void parse_blocks(Parser *p, Node *parent) {
    Container stk[CONT_MAX];
    int depth = 0;
    Para para = {0};       // open paragraph accumulator, if any
    Node *code = NULL;     // open indented code block, if any
    int code_blanks = 0;   // blanks held until more code confirms continuation
    Node *htmlb = NULL;    // open per-line HTML block (inside containers)

    while (p->pos < p->input.len) {
        // Arena exhausted: sub-parsers may return NULL without consuming input,
        // which would loop here forever. Bail instead.
        if (p->arena->oom) break;

        int line_start = p->pos;
        String raw = parser_read_line(p);

        isize off = 0;
        int matched = depth > 0 ? match_prefix(stk, depth, raw, &off) : 0;
        String rest = {raw.data + off, raw.len - off};

        // Blank line: closes the paragraph and any unmatched quotes; lists
        // survive blanks (the blank only marks them potentially loose).
        if (parser_is_blank(rest)) {
            para_flush(p, &para);
            htmlb = NULL;
            int mq = 0, oq = 0;
            for (int k = 0; k < matched; k++) mq += stk[k].kind == C_QUOTE;
            for (int k = 0; k < depth; k++) oq += stk[k].kind == C_QUOTE;
            if (mq < oq) {
                // Pop the first unmatched quote and everything above it.
                int seen = 0, target = 0;
                for (int k = 0; k < depth; k++) {
                    if (stk[k].kind == C_QUOTE && ++seen == mq + 1) { target = k; break; }
                }
                while (depth > target) cont_pop(stk, &depth);
                code = NULL;
                code_blanks = 0;
            } else if (code) {
                code_blanks++; // interior (kept) or trailing (dropped) blank
            }
            for (int k = depth - 1; k >= 0; k--) {
                if (stk[k].kind == C_LIST) { stk[k].blank_pending = 1; break; }
            }
            continue;
        }

        if (matched < depth) {
            Container *uc = &stk[matched]; // first unmatched container
            int ord = 0;
            int mlen = uc->kind == C_ITEM ? scan_list_marker(rest, 0, &ord) : 0;
            if (mlen) {
                // A marker line at an open list's level: new sibling item.
                while (depth > matched) cont_pop(stk, &depth);
                para_flush(p, &para);
                code = NULL; code_blanks = 0;
                Container *lc = &stk[depth - 1];
                if (lc->blank_pending) {
                    lc->node->list_meta.loose = 1;
                    lc->blank_pending = 0;
                }
                Node *item = node_create(p->arena, NODE_LIST_ITEM);
                if (!item) continue;
                node_append_child(lc->node, item);
                stk[depth++] = (Container){C_ITEM, 0, item};
                rest = (String){rest.data + mlen, rest.len - mlen};
                goto dispatch;
            }
            // Lazy continuation: quotes accept any non-blank line into the
            // open paragraph; items only lines that don't start another block.
            if (para.node && (uc->kind == C_QUOTE ||
                         (rest.data[0] != '#' && !parser_is_hr(rest) &&
                          !scan_quote_marker(rest, 0) && !scan_list_marker(rest, 0, &ord)))) {
                para_append(p, &para, rest);
                continue;
            }
            // Close unmatched containers (a bare list can't take content).
            while (depth > matched) cont_pop(stk, &depth);
            while (depth > 0 && stk[depth - 1].kind == C_LIST) cont_pop(stk, &depth);
            para_flush(p, &para);
            code = NULL; code_blanks = 0;
        }

        // Non-blank content inside an open list ratifies earlier blanks as
        // interior: the list is loose (<p>-wrapped items).
        for (int k = 0; k < depth; k++) {
            if (stk[k].kind == C_LIST && stk[k].blank_pending) {
                stk[k].node->list_meta.loose = 1;
                stk[k].blank_pending = 0;
            }
        }

dispatch:;
        // Open new quote levels appearing after the matched prefix.
        {
            int n;
            while (depth < CONT_MAX && (n = scan_quote_marker(rest, 0)) > 0) {
                para_flush(p, &para);
                code = NULL; code_blanks = 0; htmlb = NULL;
                Node *b = node_create(p->arena, NODE_BLOCKQUOTE);
                if (!b) break;
                node_append_child(depth > 0 ? stk[depth - 1].node : parent, b);
                stk[depth++] = (Container){C_QUOTE, 0, b};
                rest = (String){rest.data + n, rest.len - n};
            }
        }
        Node *cur = depth > 0 ? stk[depth - 1].node : parent;

        // HTML block continuation (containers only; top level slices raw input).
        if (htmlb) {
            String chunk = rest;
            if (rest.data + rest.len < p->input.data + p->input.len) chunk.len++;
            node_append_child(htmlb, node_create_text(p->arena, chunk));
            continue;
        }

        // Indented code: starts only with no paragraph open (Markdown.pl
        // requires a preceding blank line; an indented line mid-paragraph is
        // a wrapped continuation, e.g. a hanging indent).
        int u = scan_indent_unit(rest, 0);
        if (u && !para.node) {
            if (!code) {
                code = node_create(p->arena, NODE_CODE_BLOCK);
                if (!code) continue;
                node_append_child(cur, code);
                code_blanks = 0;
            }
            // Interior blanks are part of the block: flush as empty lines.
            while (code_blanks > 0) {
                node_append_child(code, node_create_text(p->arena, S("\n")));
                code_blanks--;
            }
            // The trailing newline can come straight from the source bytes
            // (parser_read_line stops only at '\n'); the last line may lack it.
            String chunk = {rest.data + u, rest.len - u};
            if (rest.data + rest.len < p->input.data + p->input.len) {
                chunk.len++;
                node_append_child(code, node_create_text(p->arena, chunk));
            } else {
                node_append_child(code, node_create_text(p->arena, chunk));
                node_append_child(code, node_create_text(p->arena, S("\n")));
            }
            continue;
        }
        code = NULL; // any other content ends an open code block
        code_blanks = 0;

        // First-byte gate: only decider bytes can open a link def / hr / HTML
        // block / list (a prose line opening with anything else skips the whole
        // cascade). Setext + ATX stay outside — setext keys on the next line, so
        // it must run for every first byte; ATX self-gates on '#'.
        if (line_dispatch[(u8)rest.data[0]]) {

        // Link reference definitions produce no output (collected in the pre-pass).
        // '[' pre-filter avoids the next-line peek on ordinary lines.
        {
            int li = 0;
            while (li < rest.len && li < 4 && rest.data[li] == ' ') li++;
            if (li < rest.len && rest.data[li] == '[') {
                int ld = parser_is_link_def(rest, parser_peek_line(p));
                if (ld) {
                    if (ld == 2) parser_read_line(p); // next-line title
                    para_flush(p, &para);
                    continue;
                }
            }
        }

        if (parser_is_hr(rest)) {
            Node *hr = node_create(p->arena, NODE_HR);
            if (hr) {
                para_flush(p, &para);
                node_append_child(cur, hr);
            }
            continue;
        }

        // Block-level HTML (passed through verbatim, terminated by a blank).
        if (parser_is_html_block(rest)) {
            para_flush(p, &para);
            if (depth == 0) {
                // Top level: one zero-copy slice of the raw input.
                p->pos = line_start;
                Node *html = parse_html_block(p);
                if (html) node_append_child(cur, html);
            } else {
                // Inside containers the prefix differs per line: accumulate
                // the stripped lines as child slices.
                htmlb = node_create(p->arena, NODE_HTML);
                if (htmlb) {
                    node_append_child(cur, htmlb);
                    String chunk = rest;
                    if (rest.data + rest.len < p->input.data + p->input.len) chunk.len++;
                    node_append_child(htmlb, node_create_text(p->arena, chunk));
                }
            }
            continue;
        }

        // List opener: a marker line starts a list (and its first item) under
        // the current container; the marker's remainder re-dispatches so item
        // content can itself open blocks ("* > q").
        {
            int ord = 0;
            int mlen = scan_list_marker(rest, 0, &ord);
            if (mlen && depth + 2 <= CONT_MAX) {
                para_flush(p, &para);
                Node *list = node_create(p->arena, NODE_LIST);
                Node *item = list ? node_create(p->arena, NODE_LIST_ITEM) : NULL;
                if (!item) continue;
                list->list_meta.ordered = ord;
                node_append_child(cur, list);
                node_append_child(list, item);
                stk[depth++] = (Container){C_LIST, 0, list};
                stk[depth++] = (Container){C_ITEM, 0, item};
                rest = (String){rest.data + mlen, rest.len - mlen};
                goto dispatch;
            }
        }

        } // end first-byte cascade gate

        // Setext header: an underline on the next line (same containers)
        // promotes this would-be paragraph line. The check sits after the
        // block checks so '---' after e.g. a list line stays an hr. First-byte
        // gate: the next line starts at p->pos; an underline can only begin
        // with the marker itself or, inside containers, a prefix byte.
        u8 nb = p->pos < p->input.len ? p->input.data[p->pos] : 0;
        if (nb == '=' || nb == '-' ||
            (depth > 0 && (nb == ' ' || nb == '\t' || nb == '>'))) {
            String nraw = parser_peek_line(p);
            u8 lb = nraw.len > 0 ? nraw.data[nraw.len - 1] : 0;
            isize noff = 0;
            if ((lb == '=' || lb == '-') &&
                (depth == 0 || match_prefix(stk, depth, nraw, &noff) == depth)) {
                String nrest = {nraw.data + noff, nraw.len - noff};
                int setext_level = parser_is_setext_underline(nrest);
                if (setext_level > 0) {
                    Node *header = parse_setext_header(p, rest, setext_level);
                    if (header) {
                        para_flush(p, &para);
                        node_append_child(cur, header);
                    }
                    continue;
                }
            }
        }

        // ATX header
        if (rest.data[0] == '#') {
            Node *header = parse_atx_header(p, rest);
            if (header) {
                para_flush(p, &para);
                node_append_child(cur, header);
            }
            continue;
        }

        // Paragraph: open or continue the accumulator; the graf is parsed
        // as a whole at close (leading/trailing trim happens there too).
        if (!para.node) {
            para.node = node_create(p->arena, NODE_PARAGRAPH);
            if (!para.node) continue;
            node_append_child(cur, para.node);
        }
        para_append(p, &para, rest);

        // Bulk paragraph run (top level): a paragraph runs to the next blank
        // line. Original Markdown is blank-line-delimited, so a glued block
        // starter (e.g. "text\n# h") does NOT interrupt — it is paragraph text.
        // Block-leading headers/lists still parse: they are the first line of a
        // block and are handled above before the paragraph opens. A setext
        // underline only promotes a single first line (the check above), so it
        // is absorbed as text here too. The whole run extends the graf in one
        // step instead of one block decision per line.
        if (depth == 0 && p->pos < p->input.len) {
            u8 *d = p->input.data;
            isize len = p->input.len;
            const u64 *nl = p->nl_bits;
            isize wlimit = (len + 63) >> 6;
            isize run_start = p->pos, e_last = -1, ls = p->pos;
            // Maintain the newline-bitmap scan state across lines so each line
            // boundary is a ctz/pop, not a fresh bits_next call.
            isize w = p->pos >> 6;
            u64 m = nl[w] & (~0ULL << (p->pos & 63));
            while (ls < len) {
                u8 fc = d[ls];
                if (fc == '\n') break;                 // empty blank line ends the paragraph
                if (fc == ' ' || fc == '\t') {         // whitespace-only line also ends it
                    isize j = ls;
                    while (j < len && (d[j] == ' ' || d[j] == '\t')) j++;
                    if (j >= len || d[j] == '\n') break;
                }
                while (m == 0 && ++w < wlimit) m = nl[w];
                if (m == 0) { e_last = len; break; }    // no more newlines: run to EOF
                isize e = (w << 6) + (isize)__builtin_ctzll(m);
                m &= m - 1;
                if (e - ls >= 2 && d[e - 1] == ' ' && d[e - 2] == ' ') para.hard_break = 1;
                e_last = e;
                ls = e + 1;
            }
            if (e_last >= 0) {
                p->pos = (int)(e_last < len ? e_last + 1 : e_last);
                String run = {d + run_start, e_last - run_start};
                para_append(p, &para, run);
            }
        }
    }

    para_flush(p, &para);
    while (depth > 0) cont_pop(stk, &depth); // stamp loose on still-open lists
}

static Node *parser_parse(Parser *p) {
    Node *doc = node_create(p->arena, NODE_DOC);
    if (!doc) return NULL;
    DocSrc *ds = arena_alloc(p->arena, sizeof(DocSrc));
    if (!ds) return NULL;
    ds->base = p->input.data;
    ds->len = p->input.len;
    ds->esc_bits = p->esc_bits;
    doc->src = ds;

    collect_link_defs(p); // populate p->refs before inline parsing
    parse_blocks(p, doc);

    if (p->arena->oom) return NULL; // input did not fit the arena
    return doc;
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

// =============================================================================
// Stage-1 SoA prototype (measurement scaffolding).
// Preorder flatten of the pointer tree into struct-of-arrays, plus an
// index-walking renderer, to isolate the render-side cost of pointer-chasing
// fat nodes. The flat render must produce byte-identical output. Removed once
// the Stage-2 direct-build conversion lands.
// =============================================================================

isize md_node_size(void) { return (isize)sizeof(Node); }

isize md_node_count(Node *doc) {
    if (!doc) return 0;
    isize n = 1;
    for (Node *c = doc->first_child; c; c = c->next_sibling) n += md_node_count(c);
    return n;
}

// The flat SoA render path below is measurement scaffolding only (compiled in
// with -DMD_FLAT_PROTO). The SoA layout did not speed up render — see the
// Stage-1 ceiling measurement — so it stays gated out of normal builds.
#ifdef MD_FLAT_PROTO
struct MdFlat {
    isize       n;
    u8         *type;   // NodeType, 1 byte
    i32        *skip;   // one past subtree end; first_child = i+1 iff skip[i] > i+1
    i32        *aux;    // header level, or (list ordered?2:0)|(loose?1:0)
    String     *text;   // raw_text slice
    LinkData  **link;   // LINK/IMAGE payload, else NULL
    RenderSrc   src;
};

static void flat_emit(struct MdFlat *f, isize *cur, Node *node) {
    isize idx = (*cur)++;
    f->type[idx] = (u8)node->type;
    f->text[idx] = node->raw_text;
    i32 aux = 0;
    if (node->type == NODE_HEADER) {
        aux = node->level;
    } else if (node->type == NODE_LIST || node->type == NODE_LIST_ITEM) {
        aux = (node->list_meta.ordered ? 2 : 0) | (node->list_meta.loose ? 1 : 0);
    }
    f->aux[idx] = aux;
    f->link[idx] = (node->type == NODE_LINK || node->type == NODE_IMAGE) ? node->link : NULL;
    for (Node *c = node->first_child; c; c = c->next_sibling) flat_emit(f, cur, c);
    f->skip[idx] = (i32)*cur;
}

MdFlat *md_flatten(Node *doc, void *scratch, isize scratch_size) {
    Arena *a = arena_init(scratch, scratch_size);
    if (!a || !doc) return NULL;
    isize n = md_node_count(doc);
    struct MdFlat *f = arena_alloc(a, (isize)sizeof(struct MdFlat));
    if (!f) return NULL;
    f->n    = n;
    f->type = arena_alloc(a, n * (isize)sizeof(u8));
    f->skip = arena_alloc(a, n * (isize)sizeof(i32));
    f->aux  = arena_alloc(a, n * (isize)sizeof(i32));
    f->text = arena_alloc(a, n * (isize)sizeof(String));
    f->link = arena_alloc(a, n * (isize)sizeof(LinkData *));
    if (a->oom) return NULL;
    f->src = (RenderSrc){0};
    if (doc->type == NODE_DOC && doc->src) {
        f->src.base = doc->src->base;
        f->src.len  = doc->src->len;
        f->src.esc  = doc->src->esc_bits;
    }
    isize cur = 0;
    flat_emit(f, &cur, doc);
    return f;
}

static int flat_has_children(const struct MdFlat *f, i32 i) { return f->skip[i] > i + 1; }

static void rflat_node(const struct MdFlat *f, i32 i, Buf *hb, MdHtmlMode mode, const RenderSrc *src);

static void rflat_children(const struct MdFlat *f, i32 i, Buf *hb, MdHtmlMode mode, const RenderSrc *src) {
    for (i32 j = i + 1; j < f->skip[i]; j = f->skip[j]) rflat_node(f, j, hb, mode, src);
}

static void rflat_node(const struct MdFlat *f, i32 i, Buf *hb, MdHtmlMode mode, const RenderSrc *src) {
    switch (f->type[i]) {
        case NODE_DOC: {
            if (mode == MD_HTML_FULL) buf_write(hb, S("<html><body>"));
            int first = 1;
            for (i32 j = i + 1; j < f->skip[i]; j = f->skip[j]) {
                if (!first) buf_write(hb, S("\n\n"));
                first = 0;
                rflat_node(f, j, hb, mode, src);
            }
            if (mode == MD_HTML_FULL) buf_write(hb, S("</body></html>"));
            break;
        }
        case NODE_PARAGRAPH:
            buf_write(hb, S("<p>"));
            rflat_children(f, i, hb, mode, src);
            buf_write(hb, S("</p>"));
            break;
        case NODE_HEADER:
            buf_byte(hb, '<'); buf_byte(hb, 'h'); buf_byte(hb, (u8)('0' + f->aux[i])); buf_byte(hb, '>');
            rflat_children(f, i, hb, mode, src);
            buf_byte(hb, '<'); buf_byte(hb, '/'); buf_byte(hb, 'h'); buf_byte(hb, (u8)('0' + f->aux[i])); buf_byte(hb, '>');
            break;
        case NODE_TEXT:
            html_escape(hb, f->text[i], src, 0, 1);
            break;
        case NODE_EMPH:
            buf_write(hb, S("<em>"));
            rflat_children(f, i, hb, mode, src);
            buf_write(hb, S("</em>"));
            break;
        case NODE_STRONG:
            buf_write(hb, S("<strong>"));
            rflat_children(f, i, hb, mode, src);
            buf_write(hb, S("</strong>"));
            break;
        case NODE_CODE_SPAN:
            buf_write(hb, S("<code>"));
            html_escape(hb, f->text[i], src, 0, 0);
            buf_write(hb, S("</code>"));
            break;
        case NODE_LINK: {
            LinkData ld = f->link[i] ? *f->link[i] : (LinkData){0};
            buf_write(hb, S("<a href=\""));
            html_escape(hb, ld.url, src, 1, 1);
            buf_byte(hb, '"');
            if (ld.title.len > 0) {
                buf_write(hb, S(" title=\""));
                html_escape(hb, ld.title, src, 1, 1);
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            rflat_children(f, i, hb, mode, src);
            buf_write(hb, S("</a>"));
            break;
        }
        case NODE_IMAGE: {
            LinkData ld = f->link[i] ? *f->link[i] : (LinkData){0};
            buf_write(hb, S("<img src=\""));
            html_escape(hb, ld.url, src, 1, 1);
            buf_write(hb, S("\" alt=\""));
            html_escape(hb, f->text[i], src, 1, 1);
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
            buf_write(hb, S("<pre><code>"));
            if (flat_has_children(f, i)) {
                for (i32 j = i + 1; j < f->skip[i]; j = f->skip[j]) html_escape(hb, f->text[j], src, 0, 0);
            } else {
                html_escape(hb, f->text[i], src, 0, 0);
            }
            buf_write(hb, S("</code></pre>"));
            break;
        case NODE_BLOCKQUOTE:
            buf_write(hb, S("<blockquote>"));
            rflat_children(f, i, hb, mode, src);
            buf_write(hb, S("</blockquote>"));
            break;
        case NODE_LIST:
            buf_write(hb, (f->aux[i] & 2) ? S("<ol>") : S("<ul>"));
            rflat_children(f, i, hb, mode, src);
            buf_write(hb, (f->aux[i] & 2) ? S("</ol>") : S("</ul>"));
            break;
        case NODE_LIST_ITEM:
            buf_write(hb, S("<li>"));
            if (f->aux[i] & 1) {
                rflat_children(f, i, hb, mode, src);
            } else {
                for (i32 j = i + 1; j < f->skip[i]; j = f->skip[j]) {
                    if (f->type[j] == NODE_PARAGRAPH) rflat_children(f, j, hb, mode, src);
                    else rflat_node(f, j, hb, mode, src);
                }
            }
            buf_write(hb, S("</li>"));
            break;
        case NODE_HTML:
            if (flat_has_children(f, i)) {
                for (i32 j = i + 1; j < f->skip[i]; j = f->skip[j]) buf_write(hb, f->text[j]);
            } else {
                buf_write(hb, f->text[i]);
            }
            break;
        case NODE_LINE_BREAK:
            buf_write(hb, S("<br />"));
            break;
        case NODE_SPAN:
            rflat_children(f, i, hb, mode, src);
            break;
        case NODE_CUSTOM:
            if (f->text[i].len > 0) buf_write(hb, f->text[i]);
            break;
    }
}

void md_render_flat(MdFlat *f, char *output, int output_len, MdHtmlMode mode) {
    Buf hb = buf_make(output, output_len);
    if (f && f->n > 0) rflat_node(f, 0, &hb, mode, &f->src);
    if (hb.len < hb.cap) output[hb.len] = '\0';
}
#endif // MD_FLAT_PROTO

// =============================================================================
// Inline Parser
// =============================================================================

static int char_is_punct(u8 c);

// Bytes that open an inline construct; every other byte is plain text. Kept in
// sync with the branch ladder below so the fast path can skip plain runs.
static const u8 inline_special[256] = {
    ['\\'] = 1, ['`'] = 1, ['['] = 1, ['!'] = 1, ['*'] = 1, ['_'] = 1, ['<'] = 1,
};

#if defined(__aarch64__)
// The 7 specials split exactly by nibble pair: hi 2 -> {! *}, hi 3 -> {<},
// hi 5 -> {[ \ _}, hi 6 -> {`}; bit per hi-nibble group, AND of the two table
// lookups is nonzero iff the byte is special. '<' (0x3C) uses bit 8 in both
// lo[12] and hi[3] — the only byte carrying bit 8 in both, so still exact.
static const u8 inline_lo_nib[16] = {4, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 10, 0, 0, 2};
static const u8 inline_hi_nib[16] = {0, 0, 1, 8, 0, 2, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0};
// Escape candidates & < > " split by nibble pair: hi 2 -> {" &} (lo 2,6),
// hi 3 -> {< >} (lo C,E); bit per hi-nibble group, AND of the two lookups is
// nonzero iff the byte is one of the four. Same trick as inline_*_nib, so the
// classify pass derives esc with 2 table lookups + AND instead of 4 compares.
static const u8 esc_lo_nib[16] = {0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 2, 0, 2, 0};
static const u8 esc_hi_nib[16] = {0, 0, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
#endif

// Classify pre-pass: one streaming pass over the whole input fills the three
// position bitmaps (see Parser). Returns 0 on arena exhaustion.
static int classify_input(Parser *p) {
    isize n = p->input.len;
    isize words = (n + 63) >> 6;
    if (words == 0) words = 1;
    // No zero-init: every word is written below before it is read. The NEON
    // path writes full words with '='; only the words the '|=' tail loop touches
    // are zeroed (see below). The scalar path zeroes all words up front.
    u64 *nl  = arena_alloc_nozero(p->arena, words * (isize)sizeof(u64));
    u64 *sp  = arena_alloc_nozero(p->arena, words * (isize)sizeof(u64));
    u64 *esc = arena_alloc_nozero(p->arena, words * (isize)sizeof(u64));
    if (!nl || !sp || !esc) return 0;
    const u8 *d = p->input.data;

    isize i = 0;
#if defined(__aarch64__)
    uint8x16_t lo_tbl = vld1q_u8(inline_lo_nib);
    uint8x16_t hi_tbl = vld1q_u8(inline_hi_nib);
    uint8x16_t elo_tbl = vld1q_u8(esc_lo_nib);
    uint8x16_t ehi_tbl = vld1q_u8(esc_hi_nib);
    // 64 bytes per word: classify four 16-byte lanes, then one bulk movemask
    // per bitmap turns all four into a u64 with a single SIMD->GPR extract.
    uint8x16_t nlc = vdupq_n_u8('\n');
    for (; i + 64 <= n; i += 64) {
        uint8x16_t nlv[4], spv[4], escv[4];
        for (int k = 0; k < 4; k++) {
            uint8x16_t x = vld1q_u8(d + i + (k << 4));
            uint8x16_t lon = vandq_u8(x, vdupq_n_u8(0x0F));
            uint8x16_t hin = vshrq_n_u8(x, 4);
            nlv[k]  = vceqq_u8(x, nlc);
            spv[k]  = vandq_u8(vqtbl1q_u8(lo_tbl, lon), vqtbl1q_u8(hi_tbl, hin));
            escv[k] = vandq_u8(vqtbl1q_u8(elo_tbl, lon), vqtbl1q_u8(ehi_tbl, hin));
        }
        nl[i >> 6]  = neon_movemask64(nlv[0], nlv[1], nlv[2], nlv[3]);
        sp[i >> 6]  = neon_movemask64(spv[0], spv[1], spv[2], spv[3]);
        esc[i >> 6] = neon_movemask64(escv[0], escv[1], escv[2], escv[3]);
    }
    // SIMD wrote every full word with '='; the '|=' tail loop only touches words
    // from (i>>6) on (one partial word, or word 0 when n==0). Zero just those.
    for (isize w = i >> 6; w < words; w++) { nl[w] = 0; sp[w] = 0; esc[w] = 0; }
#else
    // Scalar path runs the whole input through the '|=' tail loop; zero all words.
    mem_zero(nl,  words * (isize)sizeof(u64));
    mem_zero(sp,  words * (isize)sizeof(u64));
    mem_zero(esc, words * (isize)sizeof(u64));
#endif
    // Tail (and the whole input on non-NEON targets), one bit per byte.
    for (; i < n; i++) {
        u64 bit = 1ULL << (i & 63);
        u8 c = d[i];
        if (c == '\n') nl[i >> 6] |= bit;
        if (inline_special[c]) sp[i >> 6] |= bit;
        if (c == '&' || c == '<' || c == '>' || c == '"') esc[i >> 6] |= bit;
    }

    p->nl_bits = nl;
    p->sp_bits = sp;
    p->esc_bits = esc;
    return 1;
}

static Node *parse_inline(Parser *p, String text) {
    Node *root = node_create(p->arena, NODE_SPAN);
    if (!root) return NULL;

    // Open emphasis containers: an explicit stack instead of recursion, so
    // nesting depth is bounded by EMPH_MAX, not the C stack. Entries still open
    // at the end of the block close implicitly (AGENTS.md inline rule). A run of
    // 3 pushes <strong><em>; deeper runs stay literal.
    enum { EMPH_MAX = 32 };
    struct { Node *node; u8 ch; int count; } open[EMPH_MAX];
    int depth = 0;
    Node *parent = root;

    // text is normally a slice of the input, so the pre-pass special bitmap
    // applies (jump delimiter-to-delimiter); anything else falls back to the
    // per-byte table skip.
    isize base = text.data - p->input.data;
    int use_bits = text.data >= p->input.data &&
                   text.data + text.len <= p->input.data + p->input.len;

    int i = 0;
    int start = 0;

    while (i < text.len) {
        u8 c = text.data[i];

        // Fast path: skip a run of plain text. The pending run (from `start`)
        // is flushed by whichever construct comes next, exactly as the
        // per-byte fall-through did.
        if (!inline_special[c]) {
            i++;
            if (use_bits) {
                i = (int)(bits_next(p->sp_bits, base + i, base + text.len) - base);
            } else {
                while (i < text.len && !inline_special[text.data[i]]) i++;
            }
            continue;
        }

        // Handle escape sequences
        if (c == '\\') {
            if (i + 1 < text.len) {
                // Add text before escape; the escaped char becomes literal text.
                if (i > start) {
                    node_append_child(parent, node_create_text(p->arena, str_slice(text, start, i - start)));
                }
                i++;
                start = i;
                i++;
            } else {
                i++; // trailing backslash: literal, stays in the pending run
            }
            continue;
        }

        // Handle code spans
        if (c == '`') {
            // Add text before code span
            if (i > start) {
                node_append_child(parent, node_create_text(p->arena, str_slice(text, start, i - start)));
            }

            // Parse code span
            int backtick_count = 0;
            while (i < text.len && text.data[i] == '`') {
                backtick_count++;
                i++;
            }

            // Find closing backticks
            int close_pos = i;
            while (close_pos < text.len) {
                if (text.data[close_pos] == '`') {
                    int close_count = 0;
                    int j = close_pos;
                    while (j < text.len && text.data[j] == '`') {
                        close_count++;
                        j++;
                    }
                    if (close_count == backtick_count) {
                        break;
                    }
                }
                close_pos++;
            }

            if (close_pos < text.len) {
                // Found closing backticks
                Node *code_span = node_create(p->arena, NODE_CODE_SPAN);
                if (code_span) {
                    String span = str_slice(text, i, close_pos - i);
                    // One padding space each side is delimiter, not content:
                    // `` ` `` -> <code>`</code>
                    if (span.len >= 2 && span.data[0] == ' ' && span.data[span.len - 1] == ' ') {
                        span = str_slice(span, 1, span.len - 2);
                    }
                    code_span->raw_text = span;
                    node_append_child(parent, code_span);
                }
                i = close_pos + backtick_count;
                start = i;
            } else {
                // No closing backticks, treat as text
                start = i - backtick_count;
            }
            continue;
        }

        // Autolinks: <scheme:...> (http/https/ftp) and <addr@domain>. The span
        // may not contain whitespace or '<'; an email gets a "mailto:" href and
        // its literal text as the visible label. A non-matching '<' stays literal
        // (the renderer escapes it to &lt;).
        if (c == '<') {
            int j = i + 1;
            int has_at = 0, has_colon = 0;
            while (j < text.len) {
                u8 b = text.data[j];
                if (b == '>' || b == '<' || b == ' ' || b == '\t' || b == '\n') break;
                if (b == '@') has_at = 1;
                if (b == ':') has_colon = 1;
                j++;
            }
            if (j < text.len && text.data[j] == '>' && j > i + 1) {
                String inside = str_slice(text, i + 1, j - (i + 1));
                int is_url = has_colon &&
                             (str_starts_with(inside, S("http:")) ||
                              str_starts_with(inside, S("https:")) ||
                              str_starts_with(inside, S("ftp:")));
                int is_email = !is_url && has_at && !has_colon;
                if (is_url || is_email) {
                    if (i > start) {
                        node_append_child(parent, node_create_text(p->arena, str_slice(text, start, i - start)));
                    }
                    Node *link = node_create(p->arena, NODE_LINK);
                    LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
                    if (link && ld) {
                        if (is_email) {
                            isize n = 7 + inside.len;
                            u8 *url = arena_alloc(p->arena, n);
                            if (url) {
                                mem_copy(url, "mailto:", 7);
                                mem_copy(url + 7, inside.data, inside.len);
                                ld->url = (String){url, n};
                            }
                        } else {
                            ld->url = inside;
                        }
                        Node *t = node_create_text(p->arena, inside);
                        if (t) node_append_child(link, t);
                        node_append_child(parent, link);
                        i = j + 1;
                        start = i;
                        continue;
                    }
                }
            }
            // Inline HTML passthrough: <tag ...>, </tag>, <tag/>, or <!-- ... -->.
            // Markdown.pl protects the tag itself verbatim; content between an
            // open and close tag is still parsed (so we emit just the tag span).
            int k = -1;
            if (i + 3 < text.len && text.data[i + 1] == '!' &&
                text.data[i + 2] == '-' && text.data[i + 3] == '-') {
                int e = i + 4;
                while (e + 2 < text.len &&
                       !(text.data[e] == '-' && text.data[e + 1] == '-' && text.data[e + 2] == '>')) e++;
                if (e + 2 < text.len) k = e + 3; // past "-->"
            } else {
                int t = i + 1;
                if (t < text.len && text.data[t] == '/') t++;
                if (t < text.len && char_is_alpha(text.data[t])) {
                    t++;
                    while (t < text.len && char_is_alnum(text.data[t])) t++;
                    int e = t;
                    while (e < text.len && text.data[e] != '>' && text.data[e] != '<') {
                        u8 q = text.data[e];
                        if (q == '"' || q == '\'') { // quoted attr value: '>'/'<' inside is content
                            e++;
                            while (e < text.len && text.data[e] != q) e++;
                            if (e >= text.len) break; // unclosed quote: not a tag
                        }
                        e++;
                    }
                    if (e < text.len && text.data[e] == '>') k = e + 1; // past '>'
                }
            }
            if (k > 0) {
                if (i > start) {
                    node_append_child(parent, node_create_text(p->arena, str_slice(text, start, i - start)));
                }
                Node *raw = node_create(p->arena, NODE_HTML);
                if (raw) {
                    raw->raw_text = str_slice(text, i, k - i);
                    node_append_child(parent, raw);
                    i = k;
                    start = i;
                    continue;
                }
            }

            // Not an autolink or tag: leave '<' in the pending run, advance one byte.
            i++;
            continue;
        }

        // Handle links and images: [text](url) and ![alt](url)
        if (c == '[' || (c == '!' && i + 1 < text.len && text.data[i + 1] == '[')) {
            int saved_pos = i;
            int is_image = 0;
            if (c == '!') {
                is_image = 1;
                i++; // consume !
            }
            i++; // consume [

            // Parse link text
            int text_start = i;
            while (i < text.len && text.data[i] != ']') {
                i++;
            }

            if (i >= text.len || text.data[i] != ']') {
                // No closing ], treat '[' as literal text and advance past it.
                i = saved_pos + 1;
                continue;
            }

            String link_text = str_slice(text, text_start, i - text_start);
            i++; // consume ]

            // Check for reference link or inline link. A reference allows an
            // optional space between the bracket sets ("[text] [id]"); an inline
            // link requires '(' immediately after the closing ']'.
            int after_bracket = i;
            while (after_bracket < text.len && text.data[after_bracket] == ' ') after_bracket++;
            if (after_bracket < text.len && text.data[after_bracket] == '[') {
                // Reference link: [text][id] / [text] [id]  (empty id => use the text)
                i = after_bracket + 1; // consume optional spaces and the second '['
                int id_start = i;
                while (i < text.len && text.data[i] != ']') i++;
                if (i < text.len && text.data[i] == ']') {
                    String ref_id = str_slice(text, id_start, i - id_start);
                    if (ref_id.len == 0) ref_id = link_text;
                    i++; // consume ]
                    LinkRef *r = lookup_ref(p, ref_id);
                    if (r) {
                        if (saved_pos > start) {
                            node_append_child(parent, node_create_text(p->arena, str_slice(text, start, saved_pos - start)));
                        }
                        Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
                        LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
                        if (link && ld) {
                            if (is_image) {
                                link->raw_text = link_text;
                            } else {
                                Node *t = node_create_text(p->arena, link_text);
                                if (t) node_append_child(link, t);
                            }
                            ld->url = r->url;
                            ld->title = r->title;
                            node_append_child(parent, link);
                            start = i;
                            continue;
                        }
                    }
                }
            } else if (i < text.len && text.data[i] == '(') {
                // Inline link: [text](url) or [text](url "title")
                i++; // consume (
                int url_start = i;
                while (i < text.len && text.data[i] != ')') {
                    i++;
                }
                if (i < text.len && text.data[i] == ')') {
                    String inside = str_slice(text, url_start, i - url_start);
                    i++; // consume )

                    // Split an optional quoted title off the url.
                    String url = inside;
                    String title = {0};
                    isize sp = 0;
                    while (sp < inside.len && inside.data[sp] != ' ' && inside.data[sp] != '\t') sp++;
                    if (sp < inside.len) {
                        String rest = str_trim((String){inside.data + sp, inside.len - sp});
                        u8 q = rest.len >= 2 ? rest.data[0] : 0;
                        if ((q == '"' || q == '\'') && rest.data[rest.len - 1] == q) {
                            url = (String){inside.data, sp};
                            title = (String){rest.data + 1, rest.len - 2};
                        }
                    }

                    if (saved_pos > start) {
                        node_append_child(parent, node_create_text(p->arena, str_slice(text, start, saved_pos - start)));
                    }
                    Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
                    LinkData *ld = link ? node_link_data(p->arena, link) : NULL;
                    if (link && ld) {
                        if (is_image) {
                            link->raw_text = link_text; // alt text for images
                        } else {
                            // Add link text as child
                            Node *text_node = node_create_text(p->arena, link_text);
                            if (text_node) node_append_child(link, text_node);
                        }
                        ld->url = url;
                        ld->title = title;
                        node_append_child(parent, link);
                        start = i;
                        continue;
                    }
                }
            }

            // No valid link, treat '[' as literal text and advance past it.
            i = saved_pos + 1;
            continue;
        }

        // Handle emphasis and strong: delimiter runs of one char ('*' or '_',
        // never mixed). A run closes the innermost matching open container, or
        // opens a new one; otherwise it stays literal inside the pending text.
        if (c == '*' || c == '_') {
            int run_start = i;
            int count = 0;
            while (i < text.len && text.data[i] == c) {
                count++;
                i++;
            }

            u8 prev = run_start > 0 ? text.data[run_start - 1] : 0;
            u8 next = i < text.len ? text.data[i] : 0;
            int can_close = depth > 0 && open[depth - 1].ch == c &&
                open[depth - 1].count <= count &&
                run_start > 0 && !char_is_space(prev) &&
                (i >= text.len || char_is_space(next) || char_is_punct(next));
            int can_open = (run_start == 0 || char_is_space(prev) || char_is_punct(prev)) &&
                i < text.len && !char_is_space(next);

            if (can_close) {
                if (run_start > start) {
                    node_append_child(parent, node_create_text(p->arena, str_slice(text, start, run_start - start)));
                }
                int remaining = count;
                while (remaining > 0 && depth > 0 && open[depth - 1].ch == c &&
                       open[depth - 1].count <= remaining) {
                    remaining -= open[depth - 1].count;
                    depth--;
                }
                parent = depth > 0 ? open[depth - 1].node : root;
                start = i - remaining; // unmatched leftover delimiters stay literal
            } else if (can_open && count <= 3 && depth + 2 <= EMPH_MAX) {
                if (run_start > start) {
                    node_append_child(parent, node_create_text(p->arena, str_slice(text, start, run_start - start)));
                }
                if (count >= 2) {
                    Node *strong = node_create(p->arena, NODE_STRONG);
                    if (strong) {
                        node_append_child(parent, strong);
                        open[depth].node = strong; open[depth].ch = c; open[depth].count = 2;
                        depth++;
                        parent = strong;
                    }
                }
                if (count != 2) {
                    Node *em = node_create(p->arena, NODE_EMPH);
                    if (em) {
                        node_append_child(parent, em);
                        open[depth].node = em; open[depth].ch = c; open[depth].count = 1;
                        depth++;
                        parent = em;
                    }
                }
                start = i;
            }
            // else: not a delimiter here — the run stays in the pending text
            continue;
        }

        i++;
    }

    // Add remaining text; containers still open close implicitly here.
    if (start < text.len) {
        node_append_child(parent, node_create_text(p->arena, str_slice(text, start, text.len - start)));
    }

    // If root has only one child which is TEXT, return that child
    if (root->first_child && !root->first_child->next_sibling && root->first_child->type == NODE_TEXT) {
        Node *child = root->first_child;
        root->first_child = NULL;
        // Can't free root here, just return child
        return child;
    }

    return root;
}

static int char_is_punct(u8 c) {
    return c == '!' || c == '"' || c == '#' || c == '$' || c == '%' ||
           c == '&' || c == '\'' || c == '(' || c == ')' || c == '*' ||
           c == '+' || c == ',' || c == '-' || c == '.' || c == '/' ||
           c == ':' || c == ';' || c == '<' || c == '=' || c == '>' ||
           c == '?' || c == '@' || c == '[' || c == '\\' || c == ']' ||
           c == '^' || c == '_' || c == '`' || c == '{' || c == '|' || c == '}' || c == '~';
}

// =============================================================================
// Public API: parse + render (pure; buffer provisioning lives in os.c)
// =============================================================================

Node *md_parse(String input, void *arena_buf, isize arena_size) {
    Arena *arena = arena_init(arena_buf, arena_size);
    if (!arena) return NULL;

    Parser *p = parser_create(arena, input);
    if (!p) return NULL;

    Node *doc = parser_parse(p);
    return doc;
}

// Bench helper: run only the classify pre-pass, to isolate its cost from the
// rest of parse. parser_create's other work is a single small arena_alloc.
int md_classify_only(String input, void *arena_buf, isize arena_size) {
    Arena *arena = arena_init(arena_buf, arena_size);
    if (!arena) return 0;
    return parser_create(arena, input) != NULL;
}

void md_free(Node *doc) {
    // Arena-allocated: nothing to free. Kept for API stability.
    (void)doc;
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

#endif // MARKDOWN_C

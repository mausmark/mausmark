// =============================================================================
// Markdown Parser — feature layer.
// Depends only on base.h. Pure: takes an arena, returns/renders an AST.
// Platform/IO (buffer provisioning, md_to_html) lives in os.c.
// =============================================================================

#include "markdown.h"

// =============================================================================
// Parser Input and Helper Functions
// =============================================================================

typedef struct ParserInput {
    String input;
    int pos;
    int line;
    int line_start;
} ParserInput;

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
    // Inline state (reset at block boundaries)
    int in_emph;
    int in_strong;
    int in_code_span;
} Parser;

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

struct Node {
    NodeType type;
    int level;              // header level, list nesting depth
    String raw_text;       // for TEXT, CODE_SPAN, etc.

    // Children
    struct Node *first_child;
    struct Node *last_child;
    struct Node *next_sibling;

    // Type-specific data
    union {
        struct {
            String url;
            String title;
        } link;             // NODE_LINK, NODE_IMAGE

        String ref_id;      // NODE_LINK, NODE_IMAGE (reference style)
        String html;        // NODE_HTML
        struct {
            String id;
            String url;
            String title;
        } ref_def;          // For reference definitions (internal use)
    };
};

Node *node_create(Arena *a, NodeType type);
void node_append_child(Node *parent, Node *child);
Node *node_create_text(Arena *a, String text);

static String parser_peek_line(Parser *p);
static String parser_read_line(Parser *p);
static int parser_is_blank(String line);
static int parser_is_setext_underline(String line);
static int parser_is_hr(String line);
static int parser_is_blockquote(String line);
static int parser_is_list_marker(String line);
static int parser_is_code_block(String line);
static int parser_is_html_block(String line);
static Node *parse_hr(Parser *p);
static Node *parse_blockquote(Parser *p);
static Node *parse_list(Parser *p);
static Node *parse_code_block(Parser *p);
static Node *parse_html_block(Parser *p);
static Node *parse_atx_header(Parser *p, String line);
static Node *parse_setext_header(Parser *p, String line, int level);
static Node *parse_inline(Parser *p, String text);
static void parse_blocks(Parser *p, Node *parent);

// String Builder for inline parsing
#define SB_CHUNK_SIZE 64

typedef struct SbChunk {
    char data[SB_CHUNK_SIZE];
    struct SbChunk *next;
    int len;
} SbChunk;

typedef struct {
    SbChunk *head;
    SbChunk *tail;
    int total_len;
} StringBuilder;

String parser_peek_line(Parser *p) {
    int start = p->pos;
    int saved_pos = p->pos;
    int saved_line = p->line;
    int saved_line_start = p->line_start;

    while (p->pos < p->input.len && p->input.data[p->pos] != '\n') {
        p->pos++;
    }
    int len = p->pos - start;

    // Restore state
    p->pos = saved_pos;
    p->line = saved_line;
    p->line_start = saved_line_start;

    return (String){p->input.data + start, len};
}

String parser_read_line(Parser *p) {
    int start = p->pos;
    while (p->pos < p->input.len && p->input.data[p->pos] != '\n') {
        p->pos++;
    }
    int len = p->pos - start;
    if (p->pos < p->input.len && p->input.data[p->pos] == '\n') {
        p->pos++; // consume newline
        p->line++;
        p->line_start = p->pos;
        // Reset inline state at block boundaries
        p->in_emph = 0;
        p->in_strong = 0;
        p->in_code_span = 0;
    }
    return (String){p->input.data + start, len};
}

int parser_is_blank(String line) {
    for (int i = 0; i < line.len; i++) {
        if (!char_is_space(line.data[i])) return 0;
    }
    return 1;
}

int parser_is_setext_underline(String line) {
    if (line.len < 3) return 0;
    u8 c = line.data[0];
    if (c != '=' && c != '-') return 0;
    for (int i = 1; i < line.len; i++) {
        if (line.data[i] != c) return 0;
    }
    return c == '=' ? 1 : 2; // 1 for h1 (=), 2 for h2 (-)
}

int parser_is_hr(String line) {
    if (line.len < 3) return 0;
    u8 c = line.data[0];
    if (c != '-' && c != '*' && c != '_') return 0;
    for (int i = 1; i < line.len; i++) {
        if (line.data[i] != c && !char_is_space(line.data[i])) return 0;
    }
    return 1;
}

Node *parse_hr(Parser *p) {
    Node *hr = node_create(p->arena, NODE_HR);
    if (!hr) return NULL;
    return hr;
}

static int parser_is_blockquote(String line) {
    // A blockquote marker '>' may be indented up to 3 spaces; 4+ is a code block.
    int i = 0;
    while (i < 3 && i < line.len && line.data[i] == ' ') i++;
    return i < line.len && line.data[i] == '>';
}

static Node *parse_blockquote(Parser *p) {
    Node *blockquote = node_create(p->arena, NODE_BLOCKQUOTE);
    if (!blockquote) return NULL;

    // Collect the quoted lines, stripping one '>' marker (and an optional space)
    // per line; non-'>' non-blank lines are lazy continuations. A blank line
    // ends the blockquote. The stripped content is parsed as Markdown blocks.
    isize cap = p->input.len - p->pos;
    u8 *buf = arena_alloc(p->arena, cap);
    isize len = 0;

    while (p->pos < p->input.len) {
        int line_start = p->pos;
        String line = parser_read_line(p);

        if (parser_is_blank(line)) {
            p->pos = line_start; // blank line ends the blockquote; leave it
            break;
        }

        int s = 0;
        while (s < 3 && s < line.len && line.data[s] == ' ') s++;
        if (s < line.len && line.data[s] == '>') {
            s++;
            if (s < line.len && line.data[s] == ' ') s++;
        } else {
            s = 0; // lazy continuation: keep the whole line
        }

        if (buf) {
            for (isize k = s; k < line.len; k++) buf[len++] = line.data[k];
            buf[len++] = '\n';
        }
    }

    if (buf) {
        p->arena->ptr = buf + len; // reclaim unused tail (buf was the last alloc)
        Parser sub = *p;           // share arena + collected refs
        sub.input = (String){buf, len};
        sub.pos = 0;
        sub.line = 1;
        sub.line_start = 0;
        parse_blocks(&sub, blockquote);
    }

    return blockquote;
}

static int parser_is_list_marker(String line) {
    if (line.len == 0) return 0;

    // Check for unordered list markers: *, +, -
    int i = 0;
    while (i < line.len && char_is_space(line.data[i])) i++;
    if (i < line.len) {
        u8 c = line.data[i];
        if (c == '*' || c == '+' || c == '-') {
            // Must be followed by space or tab
            if (i + 1 < line.len && char_is_space(line.data[i+1])) {
                return 1;
            }
        }
    }

    // Check for ordered list markers: 1., 2., etc.
    i = 0;
    while (i < line.len && char_is_space(line.data[i])) i++;
    if (i < line.len && char_is_digit(line.data[i])) {
        while (i < line.len && char_is_digit(line.data[i])) i++;
        if (i < line.len && line.data[i] == '.' && i + 1 < line.len && char_is_space(line.data[i+1])) {
            return 1;
        }
    }

    return 0;
}

static int line_indent(String line) {
    int i = 0;
    while (i < line.len && line.data[i] == ' ') i++;
    return i;
}

// Parse a list whose markers sit at `indent` spaces. Lines indented more begin a
// nested list under the current item; less-indented lines end this list.
static Node *parse_list_at(Parser *p, int indent) {
    Node *list = node_create(p->arena, NODE_LIST);
    if (!list) return NULL;

    while (p->pos < p->input.len) {
        // Arena exhausted: the nested-list branch below resets pos and recurses
        // without consuming input on failure, which would loop forever. Bail.
        if (p->arena->oom) break;

        int line_start = p->pos;
        String line = parser_read_line(p);

        if (parser_is_blank(line) || !parser_is_list_marker(line)) {
            // Not a list line: leave it for the caller / dispatcher.
            p->pos = line_start;
            break;
        }

        int ind = line_indent(line);
        if (ind < indent) {
            // Dedent: this line belongs to an ancestor list.
            p->pos = line_start;
            break;
        }
        if (ind > indent) {
            // Deeper marker: nested list under the most recent item.
            p->pos = line_start;
            Node *sub = parse_list_at(p, ind);
            if (list->last_child) node_append_child(list->last_child, sub);
            else node_append_child(list, sub);
            continue;
        }

        // Same level: a sibling item. Extract content after the marker.
        Node *item = node_create(p->arena, NODE_LIST_ITEM);
        if (!item) continue;

        int start = ind;
        if (start < line.len && (line.data[start] == '*' || line.data[start] == '+' || line.data[start] == '-')) {
            start++;
        } else if (start < line.len && char_is_digit(line.data[start])) {
            while (start < line.len && char_is_digit(line.data[start])) start++;
            if (start < line.len && line.data[start] == '.') start++;
        }
        while (start < line.len && char_is_space(line.data[start])) start++;

        if (start < line.len) {
            String text = str_slice(line, start, line.len - start);
            Node *content = parse_inline(p, text);
            if (content) node_append_child(item, content);
        }

        node_append_child(list, item);
    }

    return list;
}

static Node *parse_list(Parser *p) {
    String first = parser_peek_line(p);
    return parse_list_at(p, line_indent(first));
}

static int parser_is_code_block(String line) {
    if (line.len < 4) return 0;
    // Check if line starts with 4 spaces or a tab
    for (int i = 0; i < 4; i++) {
        if (i >= line.len) return 0;
        if (line.data[i] != ' ' && line.data[i] != '\t') return 0;
    }
    return 1;
}

static Node *parse_code_block(Parser *p) {
    Node *code_block = node_create(p->arena, NODE_CODE_BLOCK);
    if (!code_block) return NULL;

    // Accumulate dedented lines (incl. interior blanks) into one buffer.
    // Upper bound: the remaining input; the unused tail is reclaimed below.
    isize cap = p->input.len - p->pos;
    u8 *buf = arena_alloc(p->arena, cap);
    isize len = 0;
    int pending_blanks = 0; // blanks held until more code confirms continuation

    while (p->pos < p->input.len) {
        int line_start = p->pos;
        String line = parser_read_line(p);

        if (parser_is_blank(line)) {
            pending_blanks++; // may be interior (kept) or trailing (dropped)
            continue;
        }
        if (!parser_is_code_block(line)) {
            // Non-code line ends the block; leave it for the dispatcher. Held
            // blank lines were trailing -> dropped (block separation).
            p->pos = line_start;
            break;
        }

        // Interior blanks are part of the block: flush as empty lines.
        while (pending_blanks > 0 && buf) { buf[len++] = '\n'; pending_blanks--; }
        pending_blanks = 0;

        // Strip one indentation level: a tab, or up to 4 spaces.
        int s = 0;
        if (line.len > 0 && line.data[0] == '\t') s = 1;
        else while (s < 4 && s < line.len && line.data[s] == ' ') s++;

        if (buf) {
            for (isize k = s; k < line.len; k++) buf[len++] = line.data[k];
            buf[len++] = '\n';
        }
    }

    if (buf) {
        p->arena->ptr = buf + len; // reclaim the unused tail (buf was the last alloc)
        code_block->raw_text = (String){buf, len};
    }
    return code_block;
}

// Block-level HTML: a line beginning at the left margin with '<' followed by a
// tag-ish character. Original Markdown passes such a block through verbatim
// (no escaping, no <p> wrap, no inline processing) until the next blank line.
static int parser_is_html_block(String line) {
    if (line.len < 2 || line.data[0] != '<') return 0;
    u8 c = line.data[1];
    return char_is_alpha(c) || c == '/' || c == '!';
}

static Node *parse_html_block(Parser *p) {
    Node *html = node_create(p->arena, NODE_HTML);
    if (!html) return NULL;

    int start = p->pos;
    int end = start;
    while (p->pos < p->input.len) {
        int line_start = p->pos;
        String line = parser_read_line(p);
        if (parser_is_blank(line)) {
            // Blank line ends the block: leave it for the dispatcher.
            p->pos = line_start;
            break;
        }
        end = line_start + (int)line.len; // content end, excluding trailing newline
    }

    html->html = str_slice(p->input, start, end - start);
    return html;
}

// =============================================================================
// AST Node Types
// =============================================================================

// Node creation and manipulation. Arena memory is zeroed (zero-is-init), so a
// fresh node already has empty String fields and NULL children — set only type.
Node *node_create(Arena *a, NodeType type) {
    Node *n = arena_alloc(a, sizeof(Node));
    if (!n) return NULL;
    n->type = type;
    return n;
}

void node_append_child(Node *parent, Node *child) {
    if (!parent || !child) return;
    if (!parent->first_child) {
        parent->first_child = child;
        parent->last_child = child;
    } else {
        parent->last_child->next_sibling = child;
        parent->last_child = child;
    }
}

Node *node_create_text(Arena *a, String text) {
    Node *n = node_create(a, NODE_TEXT);
    if (n) n->raw_text = text;
    return n;
}

// =============================================================================
// Parser
// =============================================================================

Parser *parser_create(Arena *arena, String input) {
    Parser *p = arena_alloc(arena, sizeof(Parser));
    if (!p) return NULL;
    p->arena = arena;
    p->input = input;
    p->pos = 0;
    p->line = 1;
    p->line_start = 0;
    p->refs = NULL;
    p->in_emph = 0;
    p->in_strong = 0;
    p->in_code_span = 0;
    return p;
}

static Node *parse_atx_header(Parser *p, String line);
static Node *parse_setext_header(Parser *p, String line, int level);

Node *parse_atx_header(Parser *p, String line) {
    if (line.len == 0 || line.data[0] != '#') return NULL;

    int level = 0;
    while (level < 6 && level < line.len && line.data[level] == '#') {
        level++;
    }

    // Skip closing hashes
    int i = level;
    while (i < line.len && line.data[i] == '#') i++;

    // Skip whitespace
    while (i < line.len && char_is_space(line.data[i])) i++;

    Node *header = node_create(p->arena, NODE_HEADER);
    if (!header) return NULL;
    header->level = level;

    // Parse inline content
    if (i < line.len) {
        String text = str_slice(line, i, line.len - i);
        Node *text_node = node_create_text(p->arena, text);
        if (text_node) node_append_child(header, text_node);
    }

    return header;
}

Node *parse_setext_header(Parser *p, String line, int level) {
    // line is the text line, level is 1 (===) or 2 (---)
    Node *header = node_create(p->arena, NODE_HEADER);
    if (!header) return NULL;
    header->level = level;

    // Parse inline content from line
    if (line.len > 0) {
        Node *text_node = node_create_text(p->arena, line);
        if (text_node) node_append_child(header, text_node);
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

// Parse "[id]: url \"title\"" (id up to 3 spaces indent). Returns 1 on match.
static int parse_link_def(String line, String *id, String *url, String *title) {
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
    if (i < line.len) {
        u8 q = line.data[i];
        if (q == '"' || q == '\'' || q == '(') {
            u8 close = q == '(' ? ')' : q;
            i++;
            int ts = i;
            while (i < line.len && line.data[i] != close) i++;
            *title = str_slice(line, ts, i - ts);
        }
    }
    return 1;
}

static int parser_is_link_def(String line) {
    String id, url, title;
    return parse_link_def(line, &id, &url, &title);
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
    int pos = 0;
    while (pos < p->input.len) {
        int start = pos;
        while (pos < p->input.len && p->input.data[pos] != '\n') pos++;
        String line = {p->input.data + start, pos - start};
        if (pos < p->input.len) pos++; // skip newline

        String id, url, title;
        if (parse_link_def(line, &id, &url, &title)) {
            LinkRef *r = arena_alloc(p->arena, sizeof(LinkRef));
            if (r) {
                r->id = id;
                r->url = url;
                r->title = title;
                r->next = p->refs;
                p->refs = r;
            }
        }
    }
}

// Parse the block sequence of p->input into `parent`'s children. Used for the
// document body and recursively for blockquote contents (sharing arena + refs).
static void parse_blocks(Parser *p, Node *parent) {
    Node *current_para = NULL;

    while (p->pos < p->input.len) {
        // Arena exhausted: a block sub-parser may return NULL without consuming
        // input, which would loop here forever. Bail instead.
        if (p->arena->oom) break;

        int line_start = p->pos;
        String line = parser_read_line(p);

        if (parser_is_blank(line)) {
            // Blank line - end current paragraph
            current_para = NULL;
            continue;
        }

        // Link reference definitions produce no output (collected in the pre-pass).
        if (parser_is_link_def(line)) {
            current_para = NULL;
            continue;
        }

        // Check for horizontal rule
        if (parser_is_hr(line)) {
            Node *hr = parse_hr(p);
            if (hr) {
                current_para = NULL;
                node_append_child(parent, hr);
            }
            continue;
        }

        // Check for Setext header: peek at next line
        String next_line = parser_peek_line(p);
        int setext_level = parser_is_setext_underline(next_line);
        if (setext_level > 0) {
            Node *header = parse_setext_header(p, line, setext_level);
            if (header) {
                current_para = NULL;
                node_append_child(parent, header);
            }
            continue;
        }

        // Check for block-level HTML (passed through verbatim)
        if (parser_is_html_block(line)) {
            p->pos = line_start;
            Node *html = parse_html_block(p);
            if (html) {
                current_para = NULL;
                node_append_child(parent, html);
            }
            continue;
        }

        // Check for blockquote
        if (parser_is_blockquote(line)) {
            p->pos = line_start; // parse_blockquote re-reads from the matched line
            Node *blockquote = parse_blockquote(p);
            if (blockquote) {
                current_para = NULL;
                node_append_child(parent, blockquote);
            }
            continue;
        }

        // Check for list
        if (parser_is_list_marker(line)) {
            p->pos = line_start; // parse_list re-reads from the matched line
            Node *list = parse_list(p);
            if (list) {
                current_para = NULL;
                node_append_child(parent, list);
            }
            continue;
        }

        // Check for code block
        if (parser_is_code_block(line)) {
            p->pos = line_start; // parse_code_block re-reads from the matched line
            Node *code_block = parse_code_block(p);
            if (code_block) {
                current_para = NULL;
                node_append_child(parent, code_block);
            }
            continue;
        }

        // Check for ATX header
        if (line.len > 0 && line.data[0] == '#') {
            Node *header = parse_atx_header(p, line);
            if (header) {
                // End current paragraph if any
                current_para = NULL;
                node_append_child(parent, header);
            }
            continue;
        }

        // Default: paragraph (accumulate lines until blank line)
        int continuation = (current_para != NULL);
        if (!current_para) {
            current_para = node_create(p->arena, NODE_PARAGRAPH);
            if (!current_para) continue;
            node_append_child(parent, current_para);
        }

        // Wrapped source lines join with a newline (renders as whitespace).
        if (continuation) {
            node_append_child(current_para, node_create_text(p->arena, S("\n")));
        }

        // Append line to current paragraph
        Node *text_node = parse_inline(p, line);
        if (text_node) {
            node_append_child(current_para, text_node);
        }
    }
}

Node *parser_parse(Parser *p) {
    Node *doc = node_create(p->arena, NODE_DOC);
    if (!doc) return NULL;

    collect_link_defs(p); // populate p->refs before inline parsing
    parse_blocks(p, doc);

    if (p->arena->oom) return NULL; // input did not fit the arena
    return doc;
}

// =============================================================================
// HTML Renderer
// =============================================================================

// Escape body text: only &, <, > (a literal " is fine in text content).
static void html_escape_text(Buf *hb, String s) {
    for (int i = 0; i < s.len; i++) {
        u8 c = s.data[i];
        switch (c) {
            case '&': buf_write(hb, S("&amp;")); break;
            case '<': buf_write(hb, S("&lt;"));  break;
            case '>': buf_write(hb, S("&gt;"));  break;
            default:  buf_byte(hb, c);           break;
        }
    }
}

// Escape an attribute value: like text, plus " (would otherwise close the attr).
static void html_escape_attr(Buf *hb, String s) {
    for (int i = 0; i < s.len; i++) {
        u8 c = s.data[i];
        switch (c) {
            case '&': buf_write(hb, S("&amp;"));  break;
            case '<': buf_write(hb, S("&lt;"));   break;
            case '>': buf_write(hb, S("&gt;"));   break;
            case '"': buf_write(hb, S("&quot;")); break;
            default:  buf_byte(hb, c);            break;
        }
    }
}

static void render_node(Node *node, Buf *hb, MdHtmlMode mode);

static void render_children(Node *node, Buf *hb, MdHtmlMode mode) {
    for (Node *child = node->first_child; child; child = child->next_sibling) {
        render_node(child, hb, mode);
    }
}

static void render_node(Node *node, Buf *hb, MdHtmlMode mode) {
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
                render_node(child, hb, mode);
            }
            if (mode == MD_HTML_FULL) {
                buf_write(hb, S("</body></html>"));
            }
            break;
        }

        case NODE_PARAGRAPH:
            buf_write(hb, S("<p>"));
            render_children(node, hb, mode);
            buf_write(hb, S("</p>"));
            break;

        case NODE_HEADER:
            buf_byte(hb, '<');
            buf_byte(hb, 'h');
            buf_byte(hb, (u8)('0' + node->level));
            buf_byte(hb, '>');
            render_children(node, hb, mode);
            buf_byte(hb, '<');
            buf_byte(hb, '/');
            buf_byte(hb, 'h');
            buf_byte(hb, (u8)('0' + node->level));
            buf_byte(hb, '>');
            break;

        case NODE_TEXT:
            html_escape_text(hb, node->raw_text);
            break;

        case NODE_EMPH:
            buf_write(hb, S("<em>"));
            render_children(node, hb, mode);
            buf_write(hb, S("</em>"));
            break;

        case NODE_STRONG:
            buf_write(hb, S("<strong>"));
            render_children(node, hb, mode);
            buf_write(hb, S("</strong>"));
            break;

        case NODE_CODE_SPAN:
            buf_write(hb, S("<code>"));
            html_escape_text(hb, node->raw_text);
            buf_write(hb, S("</code>"));
            break;

        case NODE_LINK:
            buf_write(hb, S("<a href=\""));
            html_escape_attr(hb, node->link.url);
            buf_byte(hb, '"');
            if (node->link.title.len > 0) {
                buf_write(hb, S(" title=\""));
                html_escape_attr(hb, node->link.title);
                buf_byte(hb, '"');
            }
            buf_byte(hb, '>');
            render_children(node, hb, mode);
            buf_write(hb, S("</a>"));
            break;

        case NODE_IMAGE:
            buf_write(hb, S("<img src=\""));
            html_escape_attr(hb, node->link.url);
            buf_write(hb, S("\" alt=\""));
            html_escape_attr(hb, node->raw_text);
            if (node->link.title.len > 0) {
                buf_write(hb, S("\" title=\""));
                html_escape_attr(hb, node->link.title);
            }
            buf_write(hb, S("\" />"));
            break;

        case NODE_HR:
            buf_write(hb, S("<hr />"));
            break;

        case NODE_CODE_BLOCK:
            buf_write(hb, S("<pre><code>"));
            html_escape_text(hb, node->raw_text);
            buf_write(hb, S("</code></pre>"));
            break;

        case NODE_BLOCKQUOTE:
            buf_write(hb, S("<blockquote>"));
            render_children(node, hb, mode);
            buf_write(hb, S("</blockquote>"));
            break;

        case NODE_LIST:
            // TODO: ordered vs unordered
            buf_write(hb, S("<ul>"));
            render_children(node, hb, mode);
            buf_write(hb, S("</ul>"));
            break;

        case NODE_LIST_ITEM:
            buf_write(hb, S("<li>"));
            render_children(node, hb, mode);
            buf_write(hb, S("</li>"));
            break;

        case NODE_HTML:
            buf_write(hb, node->html);
            break;

        case NODE_LINE_BREAK:
            buf_write(hb, S("<br />"));
            break;

        case NODE_SPAN:
            render_children(node, hb, mode);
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
// Inline Parser
// =============================================================================

static int char_is_punct(u8 c);

// Bytes that open an inline construct; every other byte is plain text. Kept in
// sync with the branch ladder below so the fast path can skip plain runs.
static const u8 inline_special[256] = {
    ['\\'] = 1, ['`'] = 1, ['['] = 1, ['*'] = 1, ['_'] = 1,
};

static Node *parse_inline(Parser *p, String text) {
    Node *root = node_create(p->arena, NODE_SPAN);
    if (!root) return NULL;

    int i = 0;
    int start = 0;

    while (i < text.len) {
        u8 c = text.data[i];

        // Fast path: skip a run of plain text in one tight loop. The pending run
        // (from `start`) is flushed by whichever construct comes next, exactly as
        // the per-byte fall-through did.
        if (!inline_special[c]) {
            do { i++; } while (i < text.len && !inline_special[text.data[i]]);
            continue;
        }

        // Handle escape sequences
        if (c == '\\') {
            // Add text before escape
            if (i > start) {
                node_append_child(root, node_create_text(p->arena, str_slice(text, start, i - start)));
            }
            i++;
            if (i < text.len) {
                // Add escaped character as text
                start = i;
                i++;
            }
            continue;
        }

        // Handle code spans
        if (c == '`') {
            // Add text before code span
            if (i > start) {
                node_append_child(root, node_create_text(p->arena, str_slice(text, start, i - start)));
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
                    code_span->raw_text = str_slice(text, i, close_pos - i);
                    node_append_child(root, code_span);
                }
                i = close_pos + backtick_count;
                start = i;
            } else {
                // No closing backticks, treat as text
                start = i - backtick_count;
            }
            continue;
        }

        // Handle links and images
        if (c == '[') {
            // Check for link or image
            int saved_pos = i;
            i++; // consume [

            // Check for image
            int is_image = 0;
            if (i < text.len && text.data[i] == '!') {
                is_image = 1;
                i++; // consume !
            }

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
                            node_append_child(root, node_create_text(p->arena, str_slice(text, start, saved_pos - start)));
                        }
                        Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
                        if (link) {
                            if (is_image) {
                                link->raw_text = link_text;
                            } else {
                                Node *t = node_create_text(p->arena, link_text);
                                if (t) node_append_child(link, t);
                            }
                            link->link.url = r->url;
                            link->link.title = r->title;
                            node_append_child(root, link);
                            start = i;
                            continue;
                        }
                    }
                }
            } else if (i < text.len && text.data[i] == '(') {
                // Inline link: [text](url)
                i++; // consume (
                int url_start = i;
                while (i < text.len && text.data[i] != ')') {
                    i++;
                }
                if (i < text.len && text.data[i] == ')') {
                    String url = str_slice(text, url_start, i - url_start);
                    i++; // consume )

                    if (saved_pos > start) {
                        node_append_child(root, node_create_text(p->arena, str_slice(text, start, saved_pos - start)));
                    }
                    Node *link = node_create(p->arena, is_image ? NODE_IMAGE : NODE_LINK);
                    if (link) {
                        if (is_image) {
                            link->raw_text = link_text; // alt text for images
                        } else {
                            // Add link text as child
                            Node *text_node = node_create_text(p->arena, link_text);
                            if (text_node) node_append_child(link, text_node);
                        }
                        link->link.url = url;
                        node_append_child(root, link);
                        start = i;
                        continue;
                    }
                }
            }

            // No valid link, treat '[' as literal text and advance past it.
            i = saved_pos + 1;
            continue;
        }

        // Handle emphasis and strong
        if (c == '*' || c == '_') {
            // Count consecutive delimiters
            int count = 0;
            while (i < text.len && (text.data[i] == '*' || text.data[i] == '_')) {
                count++;
                i++;
            }

            // Check if it's a left-flanking delimiter
            // (preceded by whitespace or punctuation, or at start)
            int is_left_flanking = (start == 0) ||
                char_is_space(text.data[start - 1]) ||
                char_is_punct(text.data[start - 1]);

            if (is_left_flanking && count <= 2) {
                // Add text before emphasis
                if (start < i - count) {
                    node_append_child(root, node_create_text(p->arena, str_slice(text, start, i - count - start)));
                }

                // Parse emphasis/strong content
                Node *container = node_create(p->arena, count == 1 ? NODE_EMPH : NODE_STRONG);
                if (container) {
                    // Find closing delimiter
                    int close_pos = i;
                    while (close_pos < text.len) {
                        if (text.data[close_pos] == c) {
                            int close_count = 0;
                            int j = close_pos;
                            while (j < text.len && text.data[j] == c) {
                                close_count++;
                                j++;
                            }
                            if (close_count == count) {
                                // Check if it's right-flanking
                                int is_right_flanking = (j >= text.len) ||
                                    char_is_space(text.data[j]) ||
                                    char_is_punct(text.data[j]);
                                if (is_right_flanking) {
                                    break;
                                }
                            }
                        }
                        close_pos++;
                    }

                    if (close_pos < text.len) {
                        // Found closing delimiter
                        // Parse content between delimiters
                        Node *content = parse_inline(p, str_slice(text, i, close_pos - i));
                        if (content) node_append_child(container, content);
                        node_append_child(root, container);
                        i = close_pos + count;
                        start = i;
                        continue;
                    }
                }
                // No closing delimiter found, treat as text
                i = start + count;
                start = i;
            } else {
                // Not a left-flanking delimiter, treat as text
                start = i;
            }
            continue;
        }

        i++;
    }

    // Add remaining text
    if (start < text.len) {
        node_append_child(root, node_create_text(p->arena, str_slice(text, start, text.len - start)));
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
           c == '^' || c == '`' || c == '{' || c == '|' || c == '}' || c == '~';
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

void md_free(Node *doc) {
    // Arena-allocated: nothing to free. Kept for API stability.
    (void)doc;
}

void md_render_html(Node *doc, char *output, int output_len, MdHtmlMode mode) {
    Buf hb = buf_make(output, output_len);
    render_node(doc, &hb, mode);
    if (hb.len < hb.cap) {
        output[hb.len] = '\0';
    }
}

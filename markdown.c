// =============================================================================
// Markdown Parser in C (no stdlib)
// =============================================================================

#include "markdown.h"

// =============================================================================
// No stdlib: Define basic types and functions
// =============================================================================

typedef unsigned long size_t;
#define NULL ((void*)0)

void *mem_copy(void *dest, const void *src, size_t n) {
    char *d = dest;
    const char *s = src;
    while (n--) *d++ = *s++;
    return dest;
}

// =============================================================================
// Arena Allocator
// =============================================================================

typedef struct Arena {
    char *base;
    char *ptr;
    size_t size;
} Arena;

Arena *arena_init(void *buf, size_t size) {
    Arena *a = buf;
    a->base = (char *)buf + sizeof(Arena);
    a->ptr = a->base;
    a->size = size - sizeof(Arena);
    return a;
}

void *arena_alloc(Arena *a, size_t n) {
    if (a->ptr + n > a->base + a->size) {
        return NULL; // Out of memory
    }
    void *p = a->ptr;
    a->ptr += n;
    return p;
}

void arena_reset(Arena *a) {
    a->ptr = a->base;
}

// =============================================================================
// String Utilities
// =============================================================================

int str_eq(String a, String b) {
    if (a.len != b.len) return 0;
    for (int i = 0; i < a.len; i++) {
        if (a.data[i] != b.data[i]) return 0;
    }
    return 1;
}

int str_ncmp(String a, String b, int n) {
    if (a.len < n || b.len < n) return a.len - b.len;
    for (int i = 0; i < n; i++) {
        if (a.data[i] != b.data[i]) {
            return (unsigned char)a.data[i] - (unsigned char)b.data[i];
        }
    }
    return 0;
}

int str_starts_with(String s, String prefix) {
    if (s.len < prefix.len) return 0;
    return str_ncmp(s, prefix, prefix.len) == 0;
}

int str_ends_with(String s, String suffix) {
    if (s.len < suffix.len) return 0;
    return str_ncmp(
        (String){s.data + s.len - suffix.len, suffix.len},
        suffix,
        suffix.len
    ) == 0;
}

int str_find_char(String s, char c) {
    for (int i = 0; i < s.len; i++) {
        if (s.data[i] == c) return i;
    }
    return -1;
}

String str_slice(String s, int start, int len) {
    if (start >= s.len) return (String){0};
    if (start + len > s.len) len = s.len - start;
    return (String){s.data + start, len};
}

String str_trim_left(String s) {
    int i = 0;
    while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t')) i++;
    return (String){s.data + i, s.len - i};
}

String str_trim_right(String s) {
    int i = s.len;
    while (i > 0 && (s.data[i-1] == ' ' || s.data[i-1] == '\t')) i--;
    return (String){s.data, i};
}

String str_trim(String s) {
    return str_trim_right(str_trim_left(s));
}

int char_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

int char_is_digit(char c) {
    return c >= '0' && c <= '9';
}

int char_is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

int char_is_alnum(char c) {
    return char_is_alpha(c) || char_is_digit(c);
}

// =============================================================================
// Parser Input and Helper Functions
// =============================================================================

typedef struct ParserInput {
    String input;
    int pos;
    int line;
    int line_start;
} ParserInput;

// Parser type needs to be defined before forward declarations
typedef struct Parser {
    Arena *arena;
    String input;
    int pos;
    int line;
    int line_start;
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
    NODE_CUSTOM,
} NodeType;

struct Node;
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
static Node *parse_hr(Parser *p);
static Node *parse_blockquote(Parser *p);
static Node *parse_list(Parser *p);
static Node *parse_code_block(Parser *p);
static Node *parse_atx_header(Parser *p, String line);
static Node *parse_setext_header(Parser *p, String line, int level);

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
    char c = line.data[0];
    if (c != '=' && c != '-') return 0;
    for (int i = 1; i < line.len; i++) {
        if (line.data[i] != c) return 0;
    }
    return c == '=' ? 1 : 2; // 1 for h1 (=), 2 for h2 (-)
}

int parser_is_hr(String line) {
    if (line.len < 3) return 0;
    char c = line.data[0];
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
    if (line.len == 0) return 0;
    // Check if line starts with > (possibly with leading spaces)
    int i = 0;
    while (i < line.len && char_is_space(line.data[i])) i++;
    if (i >= line.len) return 0;
    return line.data[i] == '>';
}

static Node *parse_blockquote(Parser *p) {
    Node *blockquote = node_create(p->arena, NODE_BLOCKQUOTE);
    if (!blockquote) return NULL;
    
    // TODO: Parse blockquote content (can contain multiple blocks)
    // For now, just parse the current line as text
    String line = parser_read_line(p);
    int start = 0;
    // Skip leading > and spaces
    while (start < line.len && char_is_space(line.data[start])) start++;
    if (start < line.len && line.data[start] == '>') start++;
    while (start < line.len && char_is_space(line.data[start])) start++;
    
    if (start < line.len) {
        String text = str_slice(line, start, line.len - start);
        Node *text_node = node_create_text(p->arena, text);
        if (text_node) node_append_child(blockquote, text_node);
    }
    
    return blockquote;
}

static int parser_is_list_marker(String line) {
    if (line.len == 0) return 0;
    
    // Check for unordered list markers: *, +, -
    int i = 0;
    while (i < line.len && char_is_space(line.data[i])) i++;
    if (i < line.len) {
        char c = line.data[i];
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

static Node *parse_list(Parser *p) {
    Node *list = node_create(p->arena, NODE_LIST);
    if (!list) return NULL;
    
    // Parse list items
    while (p->pos < p->input.len) {
        String line = parser_read_line(p);
        
        if (parser_is_blank(line)) {
            // Blank line ends the list
            break;
        }
        
        if (!parser_is_list_marker(line)) {
            // Non-list line ends the list
            // Push the line back (need to handle this properly)
            break;
        }
        
        // Parse list item
        Node *item = node_create(p->arena, NODE_LIST_ITEM);
        if (!item) continue;
        
        // Extract text from line (skip marker)
        int start = 0;
        while (start < line.len && char_is_space(line.data[start])) start++;
        if (start < line.len && (line.data[start] == '*' || line.data[start] == '+' || line.data[start] == '-')) {
            start++;
        } else if (start < line.len && char_is_digit(line.data[start])) {
            while (start < line.len && char_is_digit(line.data[start])) start++;
            if (start < line.len && line.data[start] == '.') start++;
        }
        while (start < line.len && char_is_space(line.data[start])) start++;
        
        if (start < line.len) {
            String text = str_slice(line, start, line.len - start);
            Node *text_node = node_create_text(p->arena, text);
            if (text_node) node_append_child(item, text_node);
        }
        
        node_append_child(list, item);
    }
    
    return list;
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
    
    // Collect all consecutive lines that are code blocks
    while (p->pos < p->input.len) {
        String line = parser_read_line(p);
        
        if (!parser_is_code_block(line)) {
            // Non-code line ends the code block
            // Push the line back (need to handle this properly)
            break;
        }
        
        // Remove leading whitespace (4 spaces or tab)
        int start = 0;
        while (start < line.len && (line.data[start] == ' ' || line.data[start] == '\t')) {
            start++;
        }
        
        // For now, just use the first line
        if (code_block->raw_text.len == 0) {
            code_block->raw_text = str_slice(line, start, line.len - start);
        }
        // TODO: Append subsequent lines
    }
    
    return code_block;
}

// =============================================================================
// AST Node Types
// =============================================================================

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

// Node creation and manipulation
Node *node_create(Arena *a, NodeType type) {
    Node *n = arena_alloc(a, sizeof(Node));
    if (!n) return NULL;
    n->type = type;
    n->level = 0;
    n->raw_text = (String){0};
    n->first_child = NULL;
    n->last_child = NULL;
    n->next_sibling = NULL;
    n->link.url = (String){0};
    n->link.title = (String){0};
    n->ref_id = (String){0};
    n->html = (String){0};
    n->ref_def.id = (String){0};
    n->ref_def.url = (String){0};
    n->ref_def.title = (String){0};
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

Node *parser_parse(Parser *p) {
    Node *doc = node_create(p->arena, NODE_DOC);
    if (!doc) return NULL;
    
    Node *current_para = NULL;
    
    while (p->pos < p->input.len) {
        String line = parser_read_line(p);
        
        if (parser_is_blank(line)) {
            // Blank line - end current paragraph
            current_para = NULL;
            continue;
        }
        
        // Check for horizontal rule
        if (parser_is_hr(line)) {
            Node *hr = parse_hr(p);
            if (hr) {
                current_para = NULL;
                node_append_child(doc, hr);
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
                node_append_child(doc, header);
            }
            continue;
        }
        
        // Check for blockquote
        if (parser_is_blockquote(line)) {
            Node *blockquote = parse_blockquote(p);
            if (blockquote) {
                current_para = NULL;
                node_append_child(doc, blockquote);
            }
            continue;
        }
        
        // Check for list
        if (parser_is_list_marker(line)) {
            Node *list = parse_list(p);
            if (list) {
                current_para = NULL;
                node_append_child(doc, list);
            }
            continue;
        }
        
        // Check for ATX header
        if (line.len > 0 && line.data[0] == '#') {
            Node *header = parse_atx_header(p, line);
            if (header) {
                // End current paragraph if any
                current_para = NULL;
                node_append_child(doc, header);
            }
            continue;
        }
        
        // Default: paragraph (accumulate lines until blank line)
        if (!current_para) {
            current_para = node_create(p->arena, NODE_PARAGRAPH);
            if (!current_para) continue;
            node_append_child(doc, current_para);
        }
        
        // Append line to current paragraph
        Node *text_node = node_create_text(p->arena, line);
        if (text_node) {
            node_append_child(current_para, text_node);
        }
    }
    
    return doc;
}

// =============================================================================
// HTML Renderer
// =============================================================================

typedef struct {
    char *buf;
    int len;
    int cap;
} HtmlBuffer;

static HtmlBuffer html_buffer_create(char *buf, int cap) {
    HtmlBuffer hb;
    hb.buf = buf;
    hb.len = 0;
    hb.cap = cap;
    return hb;
}

static int html_buffer_write(HtmlBuffer *hb, String s) {
    if (hb->len + s.len > hb->cap) {
        // Not enough space
        return 0;
    }
    mem_copy(hb->buf + hb->len, s.data, (size_t)s.len);
    hb->len += s.len;
    return 1;
}

static int html_buffer_write_char(HtmlBuffer *hb, char c) {
    if (hb->len + 1 > hb->cap) {
        return 0;
    }
    hb->buf[hb->len++] = c;
    return 1;
}

static void html_escape(HtmlBuffer *hb, String s) {
    for (int i = 0; i < s.len; i++) {
        char c = s.data[i];
        switch (c) {
            case '&':
                html_buffer_write(hb, (String){(const char *)"&amp;", 5});
                break;
            case '<':
                html_buffer_write(hb, (String){(const char *)"&lt;", 4});
                break;
            case '>':
                html_buffer_write(hb, (String){(const char *)"&gt;", 4});
                break;
            case '"':
                html_buffer_write(hb, (String){(const char *)"&quot;", 6});
                break;
            default:
                html_buffer_write_char(hb, c);
                break;
        }
    }
}

static void render_node(Node *node, HtmlBuffer *hb, MdHtmlMode mode);

static void render_children(Node *node, HtmlBuffer *hb, MdHtmlMode mode) {
    for (Node *child = node->first_child; child; child = child->next_sibling) {
        render_node(child, hb, mode);
    }
}

static void render_node(Node *node, HtmlBuffer *hb, MdHtmlMode mode) {
    if (!node) return;
    
    switch (node->type) {
        case NODE_DOC:
            if (mode == MD_HTML_FULL) {
                html_buffer_write(hb, (String){(const char *)"<html><body>", 11});
            }
            render_children(node, hb, mode);
            if (mode == MD_HTML_FULL) {
                html_buffer_write(hb, (String){(const char *)"</body></html>", 12});
            }
            break;
            
        case NODE_PARAGRAPH:
            html_buffer_write(hb, (String){(const char *)"<p>", 3});
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</p>", 4});
            break;
            
        case NODE_HEADER:
            html_buffer_write_char(hb, '<');
            html_buffer_write_char(hb, 'h');
            html_buffer_write_char(hb, (char)('0' + node->level));
            html_buffer_write_char(hb, '>');
            render_children(node, hb, mode);
            html_buffer_write_char(hb, '<');
            html_buffer_write_char(hb, '/');
            html_buffer_write_char(hb, 'h');
            html_buffer_write_char(hb, (char)('0' + node->level));
            html_buffer_write_char(hb, '>');
            break;
            
        case NODE_TEXT:
            html_escape(hb, node->raw_text);
            break;
            
        case NODE_EMPH:
            html_buffer_write(hb, (String){(const char *)"<em>", 4});
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</em>", 5});
            break;
            
        case NODE_STRONG:
            html_buffer_write(hb, (String){(const char *)"<strong>", 8});
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</strong>", 9});
            break;
            
        case NODE_CODE_SPAN:
            html_buffer_write(hb, (String){(const char *)"<code>", 6});
            html_escape(hb, node->raw_text);
            html_buffer_write(hb, (String){(const char *)"</code>", 7});
            break;
            
        case NODE_LINK:
            html_buffer_write(hb, (String){(const char *)"<a href=\"", 9});
            html_escape(hb, node->link.url);
            if (node->link.title.len > 0) {
                html_buffer_write(hb, (String){(const char *)"\" title=\"", 10});
                html_escape(hb, node->link.title);
            }
            html_buffer_write_char(hb, '>');
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</a>", 4});
            break;
            
        case NODE_IMAGE:
            html_buffer_write(hb, (String){(const char *)"<img src=\"", 10});
            html_escape(hb, node->link.url);
            html_buffer_write(hb, (String){(const char *)"\" alt=\"", 7});
            html_escape(hb, node->raw_text);
            if (node->link.title.len > 0) {
                html_buffer_write(hb, (String){(const char *)"\" title=\"", 10});
                html_escape(hb, node->link.title);
            }
            html_buffer_write(hb, (String){(const char *)"\" />", 4});
            break;
            
        case NODE_HR:
            html_buffer_write(hb, (String){(const char *)"<hr />", 6});
            break;
            
        case NODE_CODE_BLOCK:
            html_buffer_write(hb, (String){(const char *)"<pre><code>", 10});
            html_escape(hb, node->raw_text);
            html_buffer_write(hb, (String){(const char *)"</code></pre>", 11});
            break;
            
        case NODE_BLOCKQUOTE:
            html_buffer_write(hb, (String){(const char *)"<blockquote>", 12});
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</blockquote>", 13});
            break;
            
        case NODE_LIST:
            // TODO: ordered vs unordered
            html_buffer_write(hb, (String){(const char *)"<ul>", 4});
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</ul>", 5});
            break;
            
        case NODE_LIST_ITEM:
            html_buffer_write(hb, (String){(const char *)"<li>", 4});
            render_children(node, hb, mode);
            html_buffer_write(hb, (String){(const char *)"</li>", 5});
            break;
            
        case NODE_HTML:
            html_buffer_write(hb, node->html);
            break;
            
        case NODE_LINE_BREAK:
            html_buffer_write(hb, (String){(const char *)"<br />", 6});
            break;
            
        case NODE_CUSTOM:
            // Custom nodes: for now, just output raw text
            if (node->raw_text.len > 0) {
                html_buffer_write(hb, node->raw_text);
            }
            break;
    }
}

// =============================================================================
// Public API Implementation
// =============================================================================

Node *md_parse(String input, void *arena_buf, size_t arena_size) {
    Arena *arena = arena_init(arena_buf, arena_size);
    if (!arena) return NULL;
    
    Parser *p = parser_create(arena, input);
    if (!p) return NULL;
    
    Node *doc = parser_parse(p);
    return doc;
}

void md_free(Node *doc) {
    // For now, just reset the arena by not doing anything
    // In a real implementation, we'd need to track allocations
    (void)doc;
}

void md_render_html(Node *doc, char *output, int output_len, MdHtmlMode mode) {
    HtmlBuffer hb = html_buffer_create(output, output_len);
    render_node(doc, &hb, mode);
    if (hb.len < output_len) {
        output[hb.len] = '\0';
    }
}

int md_to_html(String input, char *output, int output_len, MdHtmlMode mode) {
    char arena_buf[16384]; // 16KB arena for parsing
    Node *doc = md_parse(input, arena_buf, sizeof(arena_buf));
    if (!doc) return -1;
    
    md_render_html(doc, output, output_len, mode);
    
    // Find the length of the rendered output
    int len = 0;
    while (len < output_len && output[len] != '\0') len++;
    
    return len;
}

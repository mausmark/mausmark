#ifndef MARKDOWN_H
#define MARKDOWN_H

// =============================================================================
// HTML Output Mode
// =============================================================================

typedef enum {
    MD_HTML_FULL = 0,     // minimal valid HTML5 document (doctype, charset,
                          // <title> from the first header)
    MD_HTML_FRAGMENT = 1  // Just the parsed content
} MdHtmlMode;

// =============================================================================
// Node Type (Opaque)
// =============================================================================

typedef struct Node Node;

// =============================================================================
// Public API
// =============================================================================

// Parse markdown to HTML.
// input: the markdown string (not null-terminated)
// output: pre-allocated output buffer
// output_len: size of output buffer
// mode: MD_HTML_FULL or MD_HTML_FRAGMENT
// Returns: number of bytes written to output, or -1 on error / truncation.
isize md_to_html(String input, char *output, isize output_len, MdHtmlMode mode);

// Parse markdown to AST.
// input: the markdown string
// arena_buf: pre-allocated memory for parsing
// arena_size: size of arena_buf
// Returns: AST root node, or NULL on error.
Node *md_parse(String input, void *arena_buf, isize arena_size);

// Render AST to a caller buffer. Each returns the number of bytes written, or
// -1 if the output did not fit (output_len too small). Output is NOT
// NUL-terminated — callers use the returned length.
isize md_render_html(Node *doc, char *output, isize output_len, MdHtmlMode mode);

// Render AST to Telegram rich-message Markdown (the string sent verbatim in
// sendRichMessage's rich_message.markdown). Canonicalizes the source syntax.
isize md_render_tgmd(Node *doc, char *output, isize output_len);

// Render AST to canonical Markdown (the `format` command): blocks separated by
// a blank line, marker blocks padded so content starts at column 4, continuation
// lines indented 4 spaces. Re-parsing the output yields an identical AST.
isize md_render_fmt(Node *doc, char *output, isize output_len);

// Strict structural+content equality of two ASTs (round-trip verification).
int md_ast_equal(Node *a, Node *b);

// Free AST (no-op for arena allocation; kept for API stability).
void md_free(Node *doc);

// Node count (DFS) and sizeof(Node).
isize md_node_count(Node *doc);
isize md_node_size(void);

// =============================================================================
// SoA flatten for the JS-DOM boundary (WASM mm_parse_dom export).
// Preorder columns; skip[i] is one past node i's subtree end, so the tree is
// walkable without sibling pointers: first_child = i+1 iff skip[i] > i+1, and
// the sibling step is j = skip[j]. text/url/title hold slice-start pointers into
// linear memory (NULL when absent); on wasm32 each is a 4-byte offset JS reads
// directly as an Int32 index into memory.buffer. JS walks these typed-array
// columns to build the DOM — no per-node struct layout crosses the boundary.
// =============================================================================
typedef struct MdDom {
    isize n;                     // node count
    u8 *type;                    // u8[n]   NodeType
    i32 *skip;                   // i32[n]  one past subtree end
    i32 *aux;                    // i32[n]  header level, or (ordered<<1)|loose
    const u8 **text;  i32 *text_len;   // raw_text slice (TEXT/CODE/HTML/img alt)
    const u8 **url;   i32 *url_len;     // LINK/IMAGE url
    const u8 **title; i32 *title_len;   // LINK/IMAGE title
} MdDom;

// Flatten doc into SoA columns carved from scratch. NULL if scratch too small.
MdDom *md_flatten_dom(Node *doc, void *scratch, isize scratch_size);

#endif // MARKDOWN_H

#ifndef MARKDOWN_H
#define MARKDOWN_H

// Base layer owns types, String, Arena, and the output sink.
#include "base.h"

// =============================================================================
// HTML Output Mode
// =============================================================================

typedef enum {
    MD_HTML_FULL = 0,     // <html><body>...</body></html>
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
// Returns: number of bytes written to output, or -1 on error.
int md_to_html(String input, char *output, int output_len, MdHtmlMode mode);

// Parse markdown to AST.
// input: the markdown string
// arena_buf: pre-allocated memory for parsing
// arena_size: size of arena_buf
// Returns: AST root node, or NULL on error.
Node *md_parse(String input, void *arena_buf, isize arena_size);

// Render AST to HTML.
void md_render_html(Node *doc, char *output, int output_len, MdHtmlMode mode);

// Free AST (no-op for arena allocation; kept for API stability).
void md_free(Node *doc);

#endif // MARKDOWN_H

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

// Render AST to Telegram rich-message Markdown (the string sent verbatim in
// sendRichMessage's rich_message.markdown). Canonicalizes the source syntax.
void md_render_tgmd(Node *doc, char *output, int output_len);

// Free AST (no-op for arena allocation; kept for API stability).
void md_free(Node *doc);

// =============================================================================
// Stage-1 SoA prototype (measurement scaffolding; removed when Stage 2 lands).
// Flattens the pointer tree into preorder arrays so the render-side win of a
// struct-of-arrays layout can be measured in isolation before the direct-build
// conversion is committed.
// =============================================================================
// Node count (DFS) and sizeof(Node), for the AoS-vs-SoA memory model.
isize md_node_count(Node *doc);
isize md_node_size(void);

// Bench helper: run only the classify pre-pass (cost isolation).
int md_classify_only(String input, void *arena_buf, isize arena_size);

// Flat SoA render path: measurement scaffolding, gated out of normal builds.
// The layout did not speed up render (Stage-1 ceiling result); kept behind the
// flag for reproducibility. Enable with -DMD_FLAT_PROTO.
#ifdef MD_FLAT_PROTO
typedef struct MdFlat MdFlat;

// Flatten doc into SoA arrays carved from scratch. NULL if scratch too small.
MdFlat *md_flatten(Node *doc, void *scratch, isize scratch_size);

// Render from the flat arrays. Output must match md_render_html byte-for-byte.
void md_render_flat(MdFlat *f, char *output, int output_len, MdHtmlMode mode);
#endif

#endif // MARKDOWN_H

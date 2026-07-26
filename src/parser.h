#ifndef MARKDOWN_H
#define MARKDOWN_H

// =============================================================================
// HTML Output Mode
// =============================================================================

// Bit field: bit 0 picks document vs fragment, bit 1 picks the newline
// convention, so the two axes compose (MD_HTML_FULL | MD_HTML_CM is valid).
typedef enum {
    MD_HTML_FULL = 0,      // minimal valid HTML5 document (doctype, charset,
                           // <title> from the first header)
    MD_HTML_FRAGMENT = 1,  // Just the parsed content
    MD_HTML_CM = 2         // OR with either: CommonMark's newline convention
                           // (every block self-terminates with '\n', no blank
                           // line between blocks) instead of the default
                           // Markdown.pl blank-line separation.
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
    i32 *aux;                    // i32[n]  header/list metadata; unresolved refs
                                 // use bit 8 plus REF_* in the upper bits
    const u8 **text;  i32 *text_len;   // raw_text slice (TEXT/CODE/HTML/img alt)
    const u8 **url;   i32 *url_len;     // LINK/IMAGE url
    const u8 **title; i32 *title_len;   // LINK/IMAGE title
} MdDom;

// Flatten doc into SoA columns carved from scratch. NULL if scratch too small.
MdDom *md_flatten_dom(Node *doc, void *scratch, isize scratch_size);

// =============================================================================
// Index-based AST for a document-store system (see the plan for full
// rationale). Unlike MdDom, this is lossless: NODE_REF_DEFS/NODE_REF_DEF
// subtrees are preserved and link data is stored raw/unresolved. It owns no
// string bytes at all — every text-bearing field is a StrSlice, an offset
// into the *caller's own* document buffer (the same bytes md_parse saw), not
// a copy. This makes a DocArena cheap to keep per-document at corpus scale:
// reparse, reflatten, swap in the new array — no relinking against a string
// pool because there isn't one.
// =============================================================================

typedef struct {
    u32 off;   // offset into the *document's own* byte buffer (not a copy)
    u16 len;   // max 65535 bytes; longer runs are split across sibling nodes (Phase 2)
} StrSlice;

// Sentinel StrSlice.off: the field's content exists in the AST but is not
// representable as a verbatim slice of the document's own bytes (e.g. a
// code span whose hard-wrap seam was normalized to a space, or an atomic
// field whose copy-registry translation spans more than one document range
// -- see render.c's translate_atomic / md_flatten_arena). Any real document
// is far smaller than 4GB, so this offset alone always fails
// ast_get_string's bounds check and yields an empty String -- callers that
// need this content must go back to the parser (reparse), not the DocArena.
#define STR_SLICE_UNREPRESENTABLE 0xFFFFFFFFu

// A run of consecutive same-type Node16 siblings whose text_off/text_len
// are byte-contiguous in the document (text_off[i+1] == text_off[i] +
// text_len[i]) is a single split long-text run (Phase 2): two independently-
// parsed blocks are never emitted at exactly touching offsets. The converse
// does not hold for NODE_TEXT: copy-registry translation (Phase 3.5) emits a
// seam-crossing text node as NON-contiguous sibling chunks (the stripped
// continuation prefix sits in the gap), indistinguishable from distinct
// siblings -- harmless, since consecutive TEXT is concatenation-equivalent
// everywhere (rendering, md_ast_equal).
typedef struct {
    u8  type;      // offset 0  - NodeType
    u8  level;     // offset 1  - header level / delim char / REF_* / list bullet
    i16 aux;       // offset 2  - link_data index (LINK/IMAGE/REF_DEF, -1 if none),
                   //             or packed list flags (LIST/LIST_ITEM: bit0=ordered, bit1=loose)
    i32 skip;      // offset 4  - one past this node's subtree end (preorder; MdDom convention)
    u32 text_off;  // offset 8  - offset into the document's bytes
    u16 text_len;  // offset 12
    u16 _pad;      // offset 14
} Node16;

// Compile-time layout check without relying on _Static_assert (no existing
// convention in this codebase for one): a negative array size fails the build.
typedef char Node16_must_be_16_bytes[(sizeof(Node16) == 16) ? 1 : -1];

typedef struct {
    StrSlice url;
    StrSlice title;
    StrSlice label;  // reference id, for reference-style links/defs
} LinkData16;         // 24 bytes (StrSlice pads to 8); raw/unresolved, same as parser.c's LinkData

typedef struct {
    Node16     *nodes;      isize node_count;
    LinkData16 *link_data;  isize link_data_count;
} DocArena;

// Resolve a StrSlice against the document bytes it was carved from (doc_base/
// doc_len: the same buffer md_parse saw when producing the tree this DocArena
// was flattened from). DocArena owns no bytes, so every text read goes
// through this — returns an empty String if the slice runs past doc_len
// (this includes STR_SLICE_UNREPRESENTABLE, whose off alone already exceeds
// any real doc_len -- see that constant's comment).
static inline String ast_get_string(const u8 *doc_base, isize doc_len, StrSlice s) {
    if ((isize)s.off + s.len > doc_len) return (String){0};
    return (String){(u8 *)doc_base + s.off, s.len};
}

// Flatten doc into a DocArena carved from scratch. NULL if scratch too small.
// doc_base/doc_len are the same document bytes doc's raw_text/link slices
// point into (doc_len is needed, on top of doc_base, to tell a direct slice
// of the document from an arena copy some other parser path made -- see
// render.c's CopyMap-based translation); text_off fields are computed
// relative to doc_base. Lossless: unlike md_flatten_dom, this keeps
// NODE_REF_DEFS/NODE_REF_DEF and does not resolve reference links.
DocArena *md_flatten_arena(Node *doc, const u8 *doc_base, isize doc_len, void *scratch, isize scratch_size);

#endif // MARKDOWN_H

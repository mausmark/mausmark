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
// Document (opaque handle; layout below)
// =============================================================================

typedef struct MdDoc MdDoc;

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

// Parse markdown to the flat AST.
// input: the markdown string. The document keeps no copy of these bytes and
//        every text field is an offset into them, so `input` must outlive it.
// arena_buf/arena_size: all memory the parse and any later render will use.
// Returns: the document, or NULL on error.
MdDoc *md_parse(String input, void *arena_buf, isize arena_size);

// Render to a caller buffer. Each returns the number of bytes written, or -1 if
// the output did not fit (output_len too small). Output is NOT NUL-terminated —
// callers use the returned length.
isize md_render_html(MdDoc *doc, char *output, isize output_len, MdHtmlMode mode);

// Render to canonical Markdown (the `format` command): blocks separated by a
// blank line, marker blocks padded so content starts at column 4, continuation
// lines indented 4 spaces. Re-parsing the output yields an identical AST.
isize md_render_fmt(MdDoc *doc, char *output, isize output_len);

// Strict structural+content equality of two documents (round-trip verification).
int md_ast_equal(MdDoc *a, MdDoc *b);

// Free (no-op for arena allocation; kept for API stability).
void md_free(MdDoc *doc);

// Node count, and the size of one node record.
isize md_node_count(MdDoc *doc);
isize md_node_size(void);

// =============================================================================
// The document: one flat preorder array of fixed-size nodes, and nothing else.
// Lossless -- NODE_REF_DEFS/NODE_REF_DEF subtrees are preserved and link data is
// stored raw and unresolved, so a renderer decides what a reference means. It
// owns no string bytes at all: every text-bearing field is a StrSlice, an offset
// into the *caller's own* document buffer (the bytes md_parse was given), never a
// copy. That makes a document cheap to keep at corpus scale -- reparse and swap
// in the new array, with no string pool to relink against.
//
// A link's url, title and label are the *leading children* of its LINK / IMAGE /
// REF_DEF node (NODE_URL / NODE_TITLE / NODE_LABEL, in that order, each present
// only when the source had it), the same shape an image's alt text and a code
// span's content already use. They were a side array indexed from the node until
// that array proved to be both the one piece of the document living outside the
// tree and, with an i16 index, unaddressable past 32767 entries. Now the array
// alone reproduces the source.
// =============================================================================

typedef struct {
    u32 off;   // offset into the *document's own* byte buffer (not a copy)
    u16 len;   // max 65535 bytes; the parser splits a longer run into chunks
} StrSlice;

// Sentinel StrSlice.off: the field is not a slice of the document at all. Any
// real document is far smaller than 4GB, so this offset alone always fails
// ast_get_string's bounds check and yields an empty String.
//
// Parser output never sets it: every string the parser emits is a verbatim
// document slice, because it translates its multi-line copy buffer back through
// the segment map at emit time. Content that renders a byte the document does
// not contain -- a code span's hard-wrap space, a code block's blank interior
// line or missing final newline -- is carried by the join code in MdNode.level
// (JOIN_* in parser.c) over chunks that each stay verbatim; content that spans a
// seam becomes several chunks. An atomic field (a link url/title/label) that has
// no single document range is emitted empty instead, so a multi-line
// reference-def label simply fails its lookup and the link renders as its
// literal source text. Measured over the CommonMark 0.31.2 suite and the repo
// fixtures: zero sentinels. (Now that these fields are child nodes they *could*
// carry a seam-crossing value as several chunks, which would close that gap --
// the README TODO. The empty-on-seam outcome is kept deliberately for now.)
//
// It remains as the defensive answer for a string that points somewhere other
// than the document, which the conversion cannot express as an offset.
#define STR_SLICE_UNREPRESENTABLE 0xFFFFFFFFu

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
    NODE_REF_DEF,  // one "[id]: url \"title\"" definition
    // A link's parts, as the leading children of a LINK / IMAGE / REF_DEF, in
    // this order, each present only when the source had it. Never appear anywhere
    // else, so a walk that wants a node's *content* children (its link text, an
    // image's alt) skips the leading run of them.
    NODE_URL,
    NODE_TITLE,
    NODE_LABEL,    // reference id, for reference-style links and definitions
} NodeType;

// Reference style of a LINK/IMAGE, in the node's `level`. Anything other than
// REF_INLINE means the destination is not on the node: resolve `level`'s label
// child against the document's NODE_REF_DEF nodes. Resolution policy is the
// consumer's -- this parser deliberately ships no reference index (see the
// lossless note above), and the bundled HTML renderer's own choice
// (first-definition-wins, ASCII-case-insensitive) is not privileged.
//
// REF_AUTOLINK_EMAIL is not a reference style and takes no label lookup: it flags
// an email autolink (<addr@domain>) so a consumer knows to prepend "mailto:" at
// output time, while every "!= REF_INLINE" reference-resolution gate still skips
// it.
enum { REF_INLINE = 0, REF_FULL = 1, REF_COLLAPSED = 2, REF_SHORTCUT = 3, REF_AUTOLINK_EMAIL = 4 };

// Join code, in a NODE_TEXT chunk's otherwise-unused `level`: what a consumer
// must emit *before* this chunk when concatenating a run of sibling chunks (a
// code span's content, a code block's lines).
//
// This is what keeps every chunk a verbatim slice of the document. The two places
// a run's rendered text contains a byte the source does not — a code span whose
// hard wrap becomes a space, and a code block's blank interior line or missing
// final newline — are expressed by the join rather than by copying bytes into the
// arena and pointing at those. JOIN_NL chunks are typically zero-length: the join
// *is* the content.
enum { JOIN_NONE = 0, JOIN_SPACE = 1, JOIN_NL = 2 };

// LIST / LIST_ITEM `aux` bits. Looseness is denormalized onto every item, so an
// item can be rendered without consulting its list.
enum { AUX_ORDERED = 1, AUX_LOOSE = 2 };

// Consecutive same-type sibling chunks concatenate back to one logical run, and
// a consumer should treat them that way rather than as distinct content. They
// arise two ways: a run longer than text_len's 16 bits, split into byte-
// contiguous pieces; and a run crossing a soft-wrap seam, whose pieces are NOT
// contiguous (the stripped continuation prefix sits in the gap). So contiguity
// identifies the first kind but its absence does not rule out a run -- which is
// harmless, since consecutive same-type chunks are concatenation-equivalent
// everywhere (rendering, md_ast_equal), modulo each chunk's JOIN_* code.
typedef struct {
    u8  type;      // offset 0  - NodeType
    u8  level;     // offset 1  - header level / delim char / REF_* / list bullet,
                   //             or, on a NODE_TEXT chunk, its JOIN_* code: the
                   //             byte to emit before this chunk when concatenating
                   //             a run. Only the first piece of a further-split
                   //             chunk carries it.
    i16 aux;       // offset 2  - packed list flags (AUX_* : LIST/LIST_ITEM only);
                   //             unused on every other type
    i32 skip;      // offset 4  - one past this node's subtree end (preorder)
    u32 text_off;  // offset 8  - offset into the document's bytes
    u16 text_len;  // offset 12
    u16 _pad;      // offset 14
} MdNode;

// Compile-time layout check without relying on _Static_assert (no existing
// convention in this codebase for one): a negative array size fails the build.
typedef char MdNode_must_be_16_bytes[(sizeof(MdNode) == 16) ? 1 : -1];

// The first two fields are the wire format the wasm boundary hands to JS (two
// i32 on wasm32); everything after is private bookkeeping that JS never reads.
struct MdDoc {
    MdNode *nodes;      isize node_count;

    const u8 *base;     isize len;   // the document bytes the offsets index
    Arena *arena;                    // parse arena, reused for render scratch
    const u64 *esc_bits;             // HTML escape-candidate bitmap; built lazily
    struct LinkRef *refs;            // reference table; built lazily, cached here
    int has_refs;                    // >=1 reference definition present
};

// Resolve a StrSlice against the document bytes it was carved from. The document
// owns no bytes, so every text read goes through this — it returns an empty
// String if the slice runs past doc_len, which includes
// STR_SLICE_UNREPRESENTABLE (whose off alone exceeds any real doc_len).
static inline String ast_get_string(const u8 *doc_base, isize doc_len, StrSlice s) {
    if ((isize)s.off + s.len > doc_len) return (String){0};
    return (String){(u8 *)doc_base + s.off, s.len};
}

#endif // MARKDOWN_H

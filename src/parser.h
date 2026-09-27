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
    MD_HTML_CM = 2         // OR with either: CommonMark HTML serialization
                           // (block newlines, text/entity normalization and
                           // reference matching) instead of the default
                           // Markdown.pl-compatible conventions.
} MdHtmlMode;

// =============================================================================
// Input Dialect
// =============================================================================

// Two peer dialects, not a base plus a conformance mode. Each is parsed at full
// speed and judged against its own reference: MARKDOWN against Markdown.pl
// 1.0.2b7, COMMONMARK against the CommonMark 0.31.2 spec suite. A falling
// CommonMark score for the Markdown dialect can be the correct outcome.
//
// mausmark's own `{...}` custom spans and blocks exist only in MARKDOWN; they
// use the extension point original Markdown reserved. CommonMark treats the
// braces as ordinary text.
//
// An enum rather than a bit field: GFM will be a third value on the CommonMark
// side, not an independent axis.
typedef enum {
    MD_DIALECT_MARKDOWN = 0,  // original Markdown: 4-space indented code only
    MD_DIALECT_COMMONMARK,    // CommonMark 0.31.2: fenced code, info strings
} MdDialect;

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
// mode: MD_HTML_FULL or MD_HTML_FRAGMENT, optionally | MD_HTML_CM
// dialect: which input language `input` is written in
// Returns: number of bytes written to output, or -1 on error / truncation.
isize md_to_html(String input, char *output, isize output_len, MdHtmlMode mode, MdDialect dialect);

// Parse markdown to the flat AST.
// input: the markdown string. The document keeps no copy of these bytes and
//        every text field is an offset into them, so `input` must outlive it.
// arena_buf/arena_size: all memory the parse and any later render will use.
// dialect: which of the two input languages `input` is written in.
// Returns: the document, or NULL on error.
MdDoc *md_parse(String input, void *arena_buf, isize arena_size, MdDialect dialect);

// Render to a caller buffer. Each returns the number of bytes written, or -1 if
// the output did not fit (output_len too small). Output is NOT NUL-terminated —
// callers use the returned length.
isize md_render_html(MdDoc *doc, char *output, isize output_len, MdHtmlMode mode);

// Render to canonical Markdown (the `format` command): blocks separated by a
// blank line, marker blocks padded so content starts at column 4, continuation
// lines indented 4 spaces.
//
// The output is always the MARKDOWN dialect, whichever dialect the input was.
// `source` says which that was, and therefore what this can promise:
//
//   MD_DIALECT_MARKDOWN   -- lossless. Re-parsing the output as MARKDOWN yields
//                            an identical AST, which md_ast_equal asserts.
//   MD_DIALECT_COMMONMARK -- conversion, and lossy where Markdown has no way to
//                            say it: a fenced block becomes 4-space indented
//                            code and its info string is dropped. Re-parsing
//                            will NOT give an identical AST, by construction.
isize md_render_fmt(MdDoc *doc, char *output, isize output_len, MdDialect source);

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
// seam becomes several chunks. A reference-definition url/title/label that
// spans logical lines uses the same shape: its NODE_URL / NODE_TITLE / NODE_LABEL
// field has NODE_TEXT children whose JOIN_NL codes retain semantic newlines
// without including intervening list or quote prefixes. Single-slice fields
// remain leaves. An absent field has no node; a deliberately empty title is a
// zero-length NODE_TITLE leaf, so `[a](b "")` differs from `[a](b)`.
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
    NODE_HTML_SPAN, // raw HTML inside a paragraph's inline run: `a <b>c</b> d`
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

    // Raw HTML occupying whole lines, its extent decided by the block pass and
    // its content never inline-parsed. Distinct from NODE_HTML_SPAN because the
    // two render differently -- a block takes no <p> wrap and its own newline
    // convention -- and because a consumer cannot recover the difference: it
    // used to be inferred from parentage, which works for a direct child of the
    // document and fails inside a container.
    //
    // Out of block-group order, at the end, on purpose. These values are a
    // tested wire contract (test/npm-package.test.mjs pins LABEL == 22, and
    // js/core.ts, web/index.html and test/dom_equiv.mjs each carry a copy of the
    // table), so a new kind is appended rather than inserted. Read the groups
    // from the comments, not from the numbering.
    NODE_HTML_BLOCK,
    // CommonMark's escaped '&' is literal text, not an entity introducer.
    // Kept separate from TEXT so renderers cannot merge it with the following
    // source bytes and decode e.g. `\&ouml;` as an entity (#14).
    NODE_TEXT_RAW,
} NodeType;

// Highest NodeType value for consumers validating a node's type.
#define NODE_TYPE_MAX NODE_TEXT_RAW

// Reference style of a LINK/IMAGE, in the node's `level`. Anything other than
// REF_INLINE means the destination is not on the node: resolve `level`'s label
// child against the document's NODE_REF_DEF nodes. Resolution policy is the
// consumer's -- this parser deliberately ships no reference index (see the
// lossless note above), and the bundled HTML renderer's own choice
// (first-definition-wins, ASCII-case-insensitive) is not privileged.
//
// The two REF_AUTOLINK_* values are not reference styles and take no label
// lookup. They record how the source *spelled* the link, which `<url>` and
// `[url](url)` otherwise lose -- the AST is meant to represent the input closely
// enough to re-render it, and a formatter that rewrote one spelling into the
// other would not be doing that. EMAIL additionally tells a consumer to prepend
// "mailto:" at output time, since the url slice is the bare address.
enum {
    REF_INLINE = 0, REF_FULL = 1, REF_COLLAPSED = 2, REF_SHORTCUT = 3,
    REF_AUTOLINK_EMAIL = 4,   // <addr@domain>
    REF_AUTOLINK_URI = 5,     // <scheme:...>
};

// Does this link's destination have to be resolved by matching its label child
// against the document's NODE_REF_DEFs? A plain `level != REF_INLINE` test was
// right when REF_AUTOLINK_EMAIL was the only exception and silently wrong the
// moment a second spelling was added, so the question gets a name.
static inline int ref_needs_lookup(int level) {
    return level != REF_INLINE && level != REF_AUTOLINK_EMAIL && level != REF_AUTOLINK_URI;
}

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
//
// A soft line break is JOIN_NL on the chunk after it, so a consumer reads the
// line structure off the tree instead of rescanning each slice for '\n'. That is
// the shape's reason to exist: the node array carries it with no side table.
//
// TODO (direction, not a task): a chunk is still not purely content. The
// whitespace a source line carries before its break is inside the slice, and
// every CommonMark consumer has to strip it — this renderer does, in
// render_child_range. The end state is that all Markdown meaning lives in the
// tree and a chunk's bytes are content and nothing else, which means the parser
// trims that whitespace off the slice. What blocks it today is that the default
// (Markdown.pl) dialect *keeps* those bytes in its output, so trimming at parse
// time changes what a correct renderer emits. Untangling that is a dialect
// question, not a representation one, and it is the last thing standing between
// this tree and "content is content".
enum { JOIN_NONE = 0, JOIN_SPACE = 1, JOIN_NL = 2 };

// NODE_TEXT `aux` bit: no line end inside this leaf carries whitespace before
// it, so CommonMark's soft-break strip has nothing to remove anywhere in the run
// this chunk belongs to.
//
// This is not a line-finding aid -- the tree gives line ends as JOIN_NL, and no
// consumer needs to scan for them. It answers a different question: may these
// chunks be *merged* back into one slice? A soft break's '\n' really is the
// document byte between two chunks, so a run is source-contiguous across it and
// could be escaped in one call; the only thing that forbids it is the strip,
// which has to happen per line. With nothing to strip the '\n' is an ordinary
// byte and the whole run escapes at once -- 34% fewer html_escape calls over the
// same output bytes on the curl corpus, where every one of 82,738 line ends is
// clean.
//
// Absent (0) means "unknown, go and look", which is what an untaught path leaves
// behind: the consumer then escapes line by line, which is correct and is what
// it did before this bit existed.
enum { TEXT_NO_WS_NL = 1 };

// LIST / LIST_ITEM `aux` bits. Looseness is denormalized onto every item, so an
// item can be rendered without consulting its list.
enum { AUX_ORDERED = 1, AUX_LOOSE = 2 };

// A NODE_LIST also carries, in fields that would otherwise be unused on it:
//
//   level     the marker character -- a bullet list's '-', '*' or '+', or an
//             ordered list's '.' or ')'. CommonMark distinguishes the two
//             ordered delimiters; original Markdown has only '.'.
//   text      the start number, as the digit slice of the opening marker, or
//             empty. A slice and not a parsed integer, because every text field
//             in this array is an offset into the document and because `003`
//             versus `3` versus `0` is the consumer's call. Present only for an
//             ordered list parsed as CommonMark: original Markdown gives the
//             number no meaning at all (Gruber: "the actual numbers you use to
//             mark the list have no effect on the HTML output"), so the Markdown
//             dialect leaves it empty rather than recording something a
//             consumer might act on.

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

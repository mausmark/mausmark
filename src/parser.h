#ifndef MM_PARSER_H
#define MM_PARSER_H

// Shared document/API contract, using base.h types supplied by the unity root.
// Implementations live in parser.c, document.c and independent consumers;
// declarations here do not require including all of those implementations.

#include "abi.h"

// =============================================================================
// HTML Output Mode
// =============================================================================

// Bit field: bit 0 picks document vs fragment, bit 1 picks the newline
// convention, so the two axes compose (MM_HTML_FRAGMENT | MM_HTML_COMMONMARK is valid).
// FULL and FRAGMENT choose document shape; COMMONMARK selects the HTML
// serialization rules independently of the input dialect.
typedef enum {
#define MM_HTML_ENTRY(name, value) MM_HTML_##name = value,
    MM_HTML_MODES(MM_HTML_ENTRY)
#undef MM_HTML_ENTRY
} MmHtmlMode;

// =============================================================================
// Input Dialect
// =============================================================================

// Two peer dialects, not a base plus a conformance mode. Each is parsed at full
// speed and judged against its own reference: MARKDOWN against Markdown.pl
// 1.0.2b7, COMMONMARK against the CommonMark 0.31.2 spec suite. A falling
// CommonMark score for the Markdown dialect can be the correct outcome.
//
// `{...}` constructs exist only in MARKDOWN. Both dialects support pipe
// tables by default; OR in MM_PARSE_NO_TABLE to disable recognition.
//
// MM_PARSE_WIKILINK adds `[[target|display]]` and `![[embed]]` to either
// dialect. They end at the first `]]` on the line and win over links and
// emphasis; against a code span the leftmost opener wins.
//
// MM_PARSE_MATH adds `$x$`, and `$$x$$` for display math, with the same
// precedence. Both may span lines of a paragraph. The next unescaped `$` ends
// `$x$`, or leaves it text: no blank may touch either `$` from inside, though a
// line break may, and no digit may follow. `\$` is an escape in both dialects.
// A line starting with `$$` opens a block, blank lines included, if the next `$$`
// ends its line within the same container. Such a block can interrupt a paragraph
// unless `$$` is already open there or both are on one line.
typedef u32 MmParseMode;
enum {
#define MM_PARSE_ENTRY(name, value) MM_PARSE_##name = value,
    MM_PARSE_FLAGS(MM_PARSE_ENTRY)
#undef MM_PARSE_ENTRY
#define MM_DIALECT_ENTRY(name, value) MM_DIALECT_##name = MM_PARSE_##name,
    MM_DIALECTS(MM_DIALECT_ENTRY)
#undef MM_DIALECT_ENTRY
};

// =============================================================================
// Document (opaque handle; layout below)
// =============================================================================

typedef struct MmDoc MmDoc;

// =============================================================================
// Public API
// =============================================================================

// Parse markdown to the flat AST.
// input: the markdown string. The document keeps no copy of these bytes and
//        every text field is an offset into them, so `input` must outlive it.
//        Length must be 0..INT32_MAX-64; a NULL source is valid only at length 0.
// arena_buf/arena_size: all memory the parse and any later render will use.
// parse_mode: input dialect and optional MM_PARSE_* flags.
// Returns: the document, or NULL on error.
MmDoc *mm_parse(String input, void *arena_buf, isize arena_size, MmParseMode parse_mode);

// Render to a caller buffer. Returns the number of bytes written, or -1 if
// the output did not fit or required arena allocations failed. Output is NOT
// NUL-terminated — callers use the returned length. HTML rendering lazily caches
// required references before its optional escape bitmap. Failed cache builds
// roll back; successful caches survive output failure. Temporary field scratch
// is reclaimed after each render. Rendering mutates document cache state.
isize mm_render_html(MmDoc *doc, char *output, isize output_len, MmHtmlMode mode);

// Render to canonical Markdown (the `format` command): one spelling per element
// whatever the source wrote, defined per node kind in formatter.c.
//
// The output is always the MARKDOWN dialect, whichever dialect the input was.
// Thus what survives depends on the input dialect:
//
//   MM_DIALECT_MARKDOWN   -- meant to preserve meaning: re-parsing the output
//                            as MARKDOWN should yield the same mm_ast_dump, and
//                            formatting that again the same bytes. Not checked
//                            at runtime; `fmt-check` holds it over the spec
//                            examples, test/cases and the corpora. Known gaps:
//                            adversarial generated documents (counted by
//                            GEN_KNOWN_FORMAT in test/test.c), and an undefined
//                            label switching between `[x]` and `[x][]`, which
//                            mm_ast_dump cannot see (TODO in formatter.c).
//   MM_DIALECT_COMMONMARK -- conversion, and lossy where Markdown has no way to
//                            say it: a fenced block becomes 4-space indented
//                            code and its info string is dropped.
// Formatter scratch is reclaimed on success and failure. Output overflow or
// scratch exhaustion returns -1; an arena error predating the call is preserved.
isize mm_render_fmt(MmDoc *doc, char *output, isize output_len);

// Strict node-for-node equality of two documents, spelling included.
int mm_ast_equal(MmDoc *a, MmDoc *b);

// Write what a document means, ignoring how it was spelled (see document.c).
// Two documents mean the same iff their dumps are byte-equal. Returns the
// number of bytes written, or -1 if output or scratch space did not fit.
// Dump scratch is reclaimed; an arena error predating the call is preserved.
isize mm_ast_dump(MmDoc *doc, char *output, isize output_len);

// =============================================================================
// The document's tree is one flat preorder array of fixed-size nodes.
// Lossless -- MM_NODE_REF_DEFS/MM_NODE_REF_DEF subtrees are preserved and link data is
// stored raw and unresolved, so a renderer decides what a reference means. It
// owns no string bytes at all: every text-bearing field is a MmSlice, an offset
// into the *caller's own* document buffer (the bytes mm_parse was given), never a
// copy. That makes a document cheap to keep at corpus scale -- reparse and swap
// in the new array, with no string pool to relink against.
//
// A link's url, title and label are the *leading children* of its LINK / IMAGE /
// MM_NODE_REF_DEF node (MM_NODE_URL / MM_NODE_TITLE / MM_NODE_LABEL, in that
// order, each present only when the source had it). Content children follow.
// =============================================================================

typedef struct {
    u32 off;   // offset into the *document's own* byte buffer (not a copy)
    u32 len;
} MmSlice;

// Every slice emitted by the parser points into the caller's document bytes.
// Synthetic spaces/newlines are encoded as MM_JOIN_* on chunk children. This
// also covers reference-definition fields spanning container-prefixed lines.
// Contiguous fields have their own slice regardless of length.
// An absent field has no node; an empty title is a zero-length MM_NODE_TITLE
// leaf, distinguishing `[a](b "")` from `[a](b)`.

// The original block kinds precede inline kinds, followed by content leaves and
// leading metadata fields; table kinds are appended for ABI compatibility.
// HTML_BLOCK is distinct from HTML_INLINE even in containers;
// LITERAL_TEXT is source-backed text which must not be entity-decoded.
// CUSTOM is a raw block with chunk children. BRACE_SPAN is a single-line inline
// container: its own slice is the exact interior (excluding braces), overlapping
// its parsed inline descendants. Interiors over 65535 bytes stay literal.
// WIKILINK's own slice is likewise its exact interior; `level` is 1 for an
// embed. A leading URL field holds the raw target. The display text follows:
// parsed inlines after `|`, or the target as one LITERAL_TEXT without it.
// `[[target|]]` has no display children; show the target instead.
// MATH holds its source as TEXT chunks, untouched, one per line; `level` is 1
// for display math. MATH_BLOCK holds its lines the same way, without a blank rest
// of either `$$` line.
typedef enum {
#define MM_NODE_ENTRY(name, value) MM_NODE_##name = value,
    MM_NODE_KINDS(MM_NODE_ENTRY)
#undef MM_NODE_ENTRY
} MmNodeType;

// Highest MmNodeType value for consumers validating a node's type.
#define MM_NODE_TYPE_MAX MM_NODE_MATH_BLOCK

// TABLE children are TABLE_ROW nodes, with the header row first. Each row's
// TABLE_CELL children contain inline nodes; an empty cell has none.
// Header cells carry column
// alignment in level, using MM_TABLE_ALIGN_*.
// Body rows may omit trailing cells or retain cells beyond the header width.
enum {
#define MM_TABLE_ALIGN_ENTRY(name, value) MM_TABLE_ALIGN_##name = value,
    MM_TABLE_ALIGNMENTS(MM_TABLE_ALIGN_ENTRY)
#undef MM_TABLE_ALIGN_ENTRY
};

// Reference style of a LINK/IMAGE, in the node's `level`. FULL, COLLAPSED and
// SHORTCUT require matching the label child against the document's
// MM_NODE_REF_DEF nodes. The parser keeps definitions raw and ships no index;
// consumers choose their own resolution policy.
//
// The two MM_REF_AUTOLINK_* values are not reference styles and take no label
// lookup. They record how the source *spelled* the link, which `<url>` and
// `[url](url)` otherwise lose -- the AST is meant to represent the input closely
// enough to re-render it, and a formatter that rewrote one spelling into the
// other would not be doing that. EMAIL additionally tells a consumer to prepend
// "mailto:" at output time, since the url slice is the bare address.
enum {
#define MM_REF_ENTRY(name, value) MM_REF_##name = value,
    MM_REFERENCE_STYLES(MM_REF_ENTRY)
#undef MM_REF_ENTRY
};

// Markdown allows blanks between the brackets of a FULL or COLLAPSED reference.
// The node's `aux` counts them: an undefined label makes `[a] [b]` ordinary
// text again, and a consumer restoring it must put them back.

// Inline links and both autolink spellings carry their own destination.
static inline int mm_ref_needs_lookup(int level) {
    return level != MM_REF_INLINE && level != MM_REF_AUTOLINK_EMAIL && level != MM_REF_AUTOLINK_URI;
}

// Join code, in a MM_NODE_TEXT chunk's otherwise-unused `level`: what a consumer
// must emit *before* this chunk when concatenating a run of sibling chunks (a
// code span's content, a code block's lines).
//
// This is what keeps every chunk a verbatim slice of the document. The two places
// a run's rendered text contains a byte the source does not — a code span whose
// hard wrap becomes a space, and a code block's blank interior line or missing
// final newline — are expressed by the join rather than by copying bytes into the
// arena and pointing at those. MM_JOIN_NL chunks are typically zero-length: the join
// *is* the content.
//
// A soft line break is MM_JOIN_NL on the chunk after it, so a consumer reads the
// line structure off the tree instead of rescanning each slice for '\n'. That is
// the shape's reason to exist: the node array carries it with no side table.
//
// A chunk still includes source whitespace before a soft break. CommonMark
// output strips it; original Markdown preserves it, so the parser cannot trim
// it from both dialects' slices.
enum {
#define MM_JOIN_ENTRY(name, value) MM_JOIN_##name = value,
    MM_JOINS(MM_JOIN_ENTRY)
#undef MM_JOIN_ENTRY
};

// MM_NODE_TEXT `aux` bit: no line end inside this leaf carries whitespace before
// it, so CommonMark's soft-break strip has nothing to remove anywhere in the run
// this chunk belongs to.
//
// The renderer may merge source-contiguous text chunks across clean breaks
// instead of escaping each line separately. Zero means unknown: check each
// break before merging.
enum { MM_TEXT_NO_WS_NL = 1 };

// LIST / LIST_ITEM `aux` bits. Looseness is denormalized onto every item, so an
// item can be rendered without consulting its list.
enum {
#define MM_LIST_ENTRY(name, value) MM_AUX_##name = value,
    MM_LIST_FLAGS(MM_LIST_ENTRY)
#undef MM_LIST_ENTRY
};

// A MM_NODE_LIST also carries, in fields that would otherwise be unused on it:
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

// IMAGE content children, after its leading URL/TITLE/LABEL fields, are its alt
// text as chunks, not formatting wrappers. Markdown: the literal
// description as TEXT chunks. CommonMark: the text between the markup, as TEXT
// plus LITERAL_TEXT for code span and inline HTML bytes. Reference LINK/IMAGE
// nodes retain their fields and flattened content so consumers can resolve them
// or restore their literal brackets. A description nested
// deeper than NEST_DEPTH_MAX stays literal.
//
// Consecutive same-type sibling chunks concatenate back to one logical run, and
// a consumer should treat them that way rather than as distinct content. They
// may cross source lines with stripped continuation prefixes.
typedef struct {
    u8  type;      // offset 0  - MmNodeType
    u8  level;     // offset 1  - heading level / delim char / REF_* / list bullet /
                   //             1 on a WIKILINK embed or display MATH,
                   //             or, on a MM_NODE_TEXT chunk, its JOIN_* code: the
                   //             byte to emit before this chunk when concatenating
                   //             a run. Only the first piece of a further-split
                   //             chunk carries it.
    i16 aux;       // offset 2  - MM_AUX_* for lists/items; MM_TEXT_NO_WS_NL for TEXT;
                   //             blanks between the brackets for LINK/IMAGE
    i32 skip;      // offset 4  - one past this node's subtree end (preorder)
    u32 text_off;  // offset 8  - offset into the document's bytes
    union {
        u32 text_len; // offset 12 on payload-bearing nodes
        u32 block_end; // exclusive syntax end on kinds accepted by mm_has_block_range
    };
} MmNode;

static inline int mm_has_block_range(u8 type) {
    return (type >= MM_NODE_PARAGRAPH && type <= MM_NODE_REF_DEF) || type == MM_NODE_CUSTOM || type == MM_NODE_MATH_BLOCK ||
           type == MM_NODE_TABLE || type == MM_NODE_TABLE_ROW || type == MM_NODE_TABLE_CELL;
}

// CommonMark ordered-list digits start at the marker itself. The upper aux
// bits store their count; a zero count preserves the absent payload at (0,0).
static inline MmSlice mm_node_payload(const MmNode *n) {
    if (n->type == MM_NODE_LIST) {
        u16 digits = (u16)((u16)n->aux >> 2);
        return (MmSlice){digits ? n->text_off : 0, digits};
    }
    // HTML leaves: aux (0-3) is the Markdown indentation the payload skips;
    // the payload ends where the syntax does. Negative aux marks container
    // HTML with its payload in TEXT children.
    if (n->type == MM_NODE_HTML_BLOCK && n->aux >= 0) {
        u32 off = n->text_off + (u32)n->aux;
        return (MmSlice){off, n->block_end - off};
    }
    if (mm_has_block_range(n->type)) return (MmSlice){0};
    return (MmSlice){n->text_off, n->text_len};
}

_Static_assert(sizeof(MmNode) == 16, "MmNode is a 16-byte wire record");

// The first two fields are the wire format the wasm boundary hands to JS (two
// i32 on wasm32); everything after is private bookkeeping that JS never reads.
struct MmDoc {
    MmNode *nodes;      isize node_count;

    const u8 *base;     isize len;   // the document bytes the offsets index
    Arena *arena;                    // parse arena, reused for render scratch
    const u64 *esc_bits;             // HTML escape-candidate bitmap; built lazily
    struct LinkRef *refs;            // reference table; built lazily, cached here
    int ref_def_count;               // includes nested and duplicate definitions
    MmParseMode mode;                // the syntax the renderers must escape
};

// Resolve a MmSlice against the document bytes it was carved from. The document
// owns no bytes, so every text read goes through this. An out-of-range slice
// returns an empty String.
static inline String mm_slice_text(const u8 *doc_base, isize doc_len, MmSlice s) {
    if ((u64)s.off + s.len > (u64)doc_len) return (String){0};
    return (String){(u8 *)doc_base + s.off, s.len};
}

#endif // MM_PARSER_H

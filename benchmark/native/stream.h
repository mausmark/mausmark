#ifndef MAUSMARK_BENCH_STREAM_H
#define MAUSMARK_BENCH_STREAM_H

#include <stddef.h>
#include <stdint.h>

// A flat, retained, byte-comparable encoding of a parsed document: enough
// structure to render it in any form, and text already decoded, so no consumer
// needs to know Markdown. It is the deliverable; each parser's own
// representation -- cmark's linked nodes, Mausmark's packed array, MD4C's
// callbacks, pulldown's events -- is scratch that produces it.
//
// Preorder records with an explicit CLOSE, rather than a subtree-skip field:
// skip would mirror Mausmark's packed layout, while enter/exit is what
// cmark_iter, MD4C's callbacks and pulldown's events all hand over natively.
//
//   record := kind:u8 fields...
//   str    := len:u32le bytes        (entities resolved, backslash escapes
//                                     stripped, references resolved)
//
// No padding and no pointers, so two buffers are equal exactly when the
// documents they describe are.
typedef enum {
  STREAM_CLOSE,           // ends the innermost container
  STREAM_DOCUMENT,        // container
  STREAM_PARAGRAPH,       // container
  STREAM_HEADING,         // container, level:u8
  STREAM_BLOCK_QUOTE,     // container
  STREAM_LIST,            // container, flags:u8, start:u32le
  STREAM_ITEM,            // container
  STREAM_CODE_BLOCK,      // leaf, info:str literal:str
  STREAM_HTML_BLOCK,      // leaf, literal:str
  STREAM_THEMATIC_BREAK,  // leaf
  STREAM_TEXT,            // leaf, str
  STREAM_SOFTBREAK,       // leaf
  STREAM_LINEBREAK,       // leaf
  STREAM_CODE,            // leaf, str
  STREAM_HTML_INLINE,     // leaf, str
  STREAM_EMPH,            // container
  STREAM_STRONG,          // container
  STREAM_LINK,            // container, flags:u8 url:str title:str
  STREAM_IMAGE,           // container, flags:u8 url:str title:str
  STREAM_KINDS,
} StreamKind;

enum {
  STREAM_LIST_ORDERED = 1 << 0,
  STREAM_LIST_TIGHT = 1 << 1,
  STREAM_LIST_PAREN = 1 << 2,
};

// An absent title is not an empty one: cmark renders title="" for [a](b "")
// and no attribute at all for [a](b). A length alone cannot carry that.
enum {
  STREAM_LINK_HAS_URL = 1 << 0,
  STREAM_LINK_HAS_TITLE = 1 << 1,
};

typedef struct {
  unsigned char *data;
  size_t len;
  size_t reserved;
  int overflow;  // grew past the reservation; still correct, just not preallocated
  size_t text_at;   // start of the trailing text record, for stream_text_append
  size_t text_end;
} Stream;

// Every implementation reserves by the same formula from input length, so no
// one pays growth reallocation and no one is sized by what its own
// representation happens to know early.
size_t stream_reserve_for(size_t input_len);
int stream_init(Stream *stream, size_t input_len);
void stream_free(Stream *stream);

// Writers. Each returns 0 on allocation failure, after which the stream is
// unusable and the adapter must fail rather than emit a short buffer.
int stream_open(Stream *stream, StreamKind kind);
int stream_close(Stream *stream);
int stream_leaf(Stream *stream, StreamKind kind);
int stream_text(Stream *stream, StreamKind kind, const unsigned char *data, size_t len);
int stream_heading(Stream *stream, int level);
int stream_list(Stream *stream, unsigned flags, uint32_t start);
int stream_code_block(Stream *stream, const unsigned char *info, size_t info_len,
                      const unsigned char *literal, size_t literal_len);
int stream_link(Stream *stream, StreamKind kind, unsigned flags, const unsigned char *url, size_t url_len,
                const unsigned char *title, size_t title_len);

// Appends to the last record when it is a text leaf of the same kind, so a
// parser that hands over text in fragments does not have to buffer them.
int stream_text_append(Stream *stream, const unsigned char *data, size_t len);

// Writing into a text record in place, for a producer whose text needs a
// transforming pass. `reserve` hands back room for up to `len` bytes at the end
// of the trailing text record (opening one when the stream does not end in a
// text record); `commit` fixes the record's length to what was actually written,
// which may be less. Committing 0 into a record that reserve just opened removes
// it again, so a pass that produces nothing leaves no empty record. The
// alternative is staging the transform in the producer's own buffer and copying
// it in, which costs a second pass over text that is almost never altered.
unsigned char *stream_text_reserve(Stream *stream, size_t len);
int stream_text_commit(Stream *stream, size_t len);

// Drops one trailing space from the trailing text record. A hard break is
// spelled with the spaces that mark it, and they are not content: a producer
// that has already written the text discovers the break only at the next
// record. No-op unless the stream ends with a text record ending in a space.
void stream_text_trim_trailing_space(Stream *stream);

// =============================================================================
// Reading. The consumer API: one record at a time, fields already located, no
// copies. Everything that reads a buffer goes through this -- there is no second
// decoder to keep in step with the writers above.
// =============================================================================

typedef struct {
  StreamKind kind;
  int level;                  // HEADING
  unsigned flags;             // LIST / LINK / IMAGE
  uint32_t start;             // LIST
  const unsigned char *text;  // TEXT, CODE, HTML_INLINE, HTML_BLOCK, CODE_BLOCK literal
  size_t text_len;
  const unsigned char *info;  // CODE_BLOCK
  size_t info_len;
  const unsigned char *url;   // LINK / IMAGE
  size_t url_len;
  const unsigned char *title;
  size_t title_len;
} StreamRecord;

typedef struct {
  const unsigned char *data;
  size_t len;
  size_t at;
} StreamIter;

void stream_iter_init(StreamIter *iter, const Stream *stream);
// 1 = record produced, 0 = end of buffer, -1 = malformed.
int stream_iter_next(StreamIter *iter, StreamRecord *record);
// Whether this kind opens a container that a later CLOSE ends.
int stream_kind_is_container(StreamKind kind);

// One pass over the records: what a consumer reading the buffer pays, separate
// from what a producer paid to write it.
int stream_traverse(const Stream *stream, uint64_t *checksum, uint64_t *records);
// Structural validation: balanced containers, in-bounds lengths, legal nesting.
int stream_validate(const Stream *stream);
// Proof that the format carries enough to render: HTML matching cmark's, from
// the buffer alone.
int stream_render_html(const Stream *stream, unsigned char **html, size_t *len);
void stream_render_free(unsigned char *html);

#endif

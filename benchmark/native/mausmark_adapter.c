#include "adapters.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef MM_BENCH_ARENA
static void observe_arena(void);
#define MM_ARENA_OBSERVE observe_arena
#endif
#include "../../src/base.h"
#include "../../src/parser.h"
#include "../../src/document.c"
#include "../../src/parser.c"
#include "../../src/formatter.c"
#include "../../src/render.c"
#include "../../src/os.h"
#include "../../src/os.c"

typedef struct {
  unsigned char *data;
  size_t len;
  size_t cap;
} Bytes;

static void *maus_arena;
static isize maus_arena_size;
static Bytes maus_html;
static Bytes maus_ref_offsets;  // per-document reference offsets, reused
static Bytes maus_scratch[4];   // url, title, info, literal: stream-conversion scratch

#ifdef MM_BENCH_ARENA
size_t mausmark_peak_bytes;

// mm_parse initializes both regions before the first allocation. The main
// region ends at the aligned scratch header in our page-aligned reservation.
static void observe_arena(void) {
  const Arena *main = maus_arena;
  const Arena *scratch = (const Arena *)(main->base + main->size);
  size_t used = (size_t)maus_arena_size - (size_t)(main->end - main->ptr) - (size_t)(scratch->end - scratch->ptr);
  if (used > mausmark_peak_bytes) mausmark_peak_bytes = used;
}
#endif

static double monotonic_seconds(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
}

static int bytes_reserve(Bytes *bytes, size_t extra) {
  if (extra > SIZE_MAX - bytes->len) return 0;
  size_t need = bytes->len + extra;
  if (need <= bytes->cap) return 1;
  size_t cap = bytes->cap ? bytes->cap : 64;
  while (cap < need) {
    if (cap > SIZE_MAX / 2) { cap = need; break; }
    cap *= 2;
  }
  unsigned char *data = realloc(bytes->data, cap);
  if (!data) return 0;
  bytes->data = data;
  bytes->cap = cap;
  return 1;
}

static int bytes_write(Bytes *bytes, const void *data, size_t len) {
  if (!bytes_reserve(bytes, len)) return 0;
  if (len) memcpy(bytes->data + bytes->len, data, len);
  bytes->len += len;
  return 1;
}

static int bytes_byte(Bytes *bytes, unsigned char byte) { return bytes_write(bytes, &byte, 1); }

static int ast_valid_node(MmDoc *doc, isize index, isize parent_end, uint64_t *checksum) {
  if (index < 0 || index >= doc->node_count) return 0;
  MmNode node = doc->nodes[index];
  if (node.type > MM_NODE_TYPE_MAX || node.skip <= index || node.skip > parent_end) return 0;
  MmSlice payload = mm_node_payload(&node);
  if ((isize)payload.off + payload.len > doc->len) return 0;
  if (mm_has_block_range(node.type) && (node.block_end > doc->len || node.text_off > node.block_end ||
      (node.text_off == node.block_end && node.type != MM_NODE_TABLE_CELL))) return 0;
  if (checksum) *checksum = *checksum * UINT64_C(1099511628211) ^ (uint64_t)node.type;
  for (isize child = index + 1; child < node.skip; child = doc->nodes[child].skip) {
    if (!ast_valid_node(doc, child, node.skip, checksum)) return 0;
  }
  return 1;
}

static int ast_valid(MmDoc *doc, uint64_t *checksum) {
  if (!doc || doc->node_count <= 0 || doc->nodes[0].type != MM_NODE_DOC || doc->nodes[0].skip != doc->node_count) return 0;
  if (checksum) *checksum = (uint64_t)doc->node_count;
  return ast_valid_node(doc, 0, doc->node_count, checksum);
}

// `raw` keeps backslashes: an autolink's destination decodes entities but takes
// no escapes (CommonMark 6.5, #20 / #603), the same split render.c makes.
static int semantic_text_write(String input, unsigned char *output, size_t *written, int raw) {
  size_t write = 0;
  for (isize at = 0; at < input.len;) {
    isize special = find_any4(input.data, at, input.len, '&', raw ? '&' : '\\', 0, 0);
    if (special > at) {
      size_t run = (size_t)(special - at);
      memcpy(output + write, input.data + at, run);
      write += run;
      at = special;
    }
    if (at == input.len) break;
    if (!input.data[at]) return 0;
    if (input.data[at] == '&') {
      String replacement = {0};
      u8 numeric[4];
      isize consumed = cm_entity_decode(input, at, &replacement, numeric);
      if (consumed) {
        memcpy(output + write, replacement.data, (size_t)replacement.len);
        write += (size_t)replacement.len;
        at += consumed;
        continue;
      }
    } else if (at + 1 < input.len && cm_is_escapee(input.data[at + 1])) {
      output[write++] = input.data[at + 1];
      at += 2;
      continue;
    }
    output[write++] = input.data[at++];
  }
  *written = write;
  return 1;
}

int adapter_mausmark_prepare(size_t largest_input) {
  if (largest_input > (size_t)(INTPTR_MAX / 128 - 65536)) return 0;
  isize need = (isize)largest_input * 128 + 65536;
  if (need < 64 * 1024 * 1024) need = 64 * 1024 * 1024;
  // The HTML output buffer, like the arena, is reserved once outside timing;
  // the CLI's policy of doubling on overflow still applies if a document needs
  // more.
  if (!bytes_reserve(&maus_html, largest_input * 4 + 4096)) return 0;
  if (maus_arena_size >= need) return 1;
  if (maus_arena) os_free(maus_arena, maus_arena_size);
  maus_arena = os_alloc(need);
  maus_arena_size = maus_arena ? need : 0;
  return maus_arena != NULL;
}

void adapter_mausmark_release(void) {
  if (maus_arena) os_free(maus_arena, maus_arena_size);
  maus_arena = NULL;
  maus_arena_size = 0;
  free(maus_html.data);
  maus_html = (Bytes){0};
  free(maus_ref_offsets.data);
  maus_ref_offsets = (Bytes){0};
  for (int i = 0; i < 4; i++) { free(maus_scratch[i].data); maus_scratch[i] = (Bytes){0}; }
}

void adapter_mausmark_decommit(void) {
  os_decommit(maus_arena, maus_arena_size);
}

// =============================================================================
// Stream producer: packed AST straight to stream.h records. It reuses the
// semantic layer the parser's answer needs -- semantic_text_write (entity
// decoding and escape stripping), the JOIN_* chunk join, lookup_ref_cm --
// because that work is Mausmark's, not a representation choice.
//
// =============================================================================

typedef struct {
  Stream *stream;
  MmDoc *doc;
  LinkRef *refs;
  // Scratch for the two fields that cannot be written in place: a link's url
  // and title go into one record together, and a multi-chunk literal has to be
  // joined first. Reused for the whole process, so only the first of each
  // allocates -- cmark and pulldown hand these fields over as pointers into
  // storage they already own, and a per-link malloc here would be this
  // adapter's artifact rather than the parser's cost.
  Bytes url, title, info, literal;
  // Entity decoding is the consumer's job, not the parser's: Mausmark's chunks
  // stay verbatim source slices, and only a consumer that wants CommonMark text
  // pays for references, in the way that suits its inputs. This consumer finds
  // the valid references once per document (`refs_at`, ascending source
  // offsets, almost always empty) and decodes only inside a paragraph or
  // heading whose span holds one. Anywhere else a chunk is copied verbatim.
  const u32 *refs_at;
  isize ref_count;
  int decode;  // the current text block holds a reference
  int failed;
} StreamConvert;

static int maus_stream_clean_into(StreamConvert *convert, Bytes *out, String input,
                                  const unsigned char *prefix, size_t prefix_len, int raw) {
  out->len = 0;
  if (input.len < 0) return convert->failed = 1, 0;
  if (!bytes_reserve(out, prefix_len + (size_t)input.len)) return convert->failed = 1, 0;
  if (prefix_len) memcpy(out->data, prefix, prefix_len);
  size_t written = 0;
  if (input.len && !semantic_text_write(input, out->data + prefix_len, &written, raw)) return convert->failed = 1, 0;
  out->len = prefix_len + written;
  return 1;
}

// Text content, written straight into the trailing text record: the semantic
// pass never lengthens its input, so reserving the source length is enough, and
// a run split across chunks and seams still lands as one record the way cmark
// coalesces. Staging it in a buffer first would copy every text byte twice on a
// path where almost none of them change -- across the curl corpus, 172 bytes in
// 2.4 MB are the ones this pass rewrites.
static int maus_stream_clean(StreamConvert *convert, const unsigned char *data, size_t len) {
  if (!len) return 1;
  unsigned char *tail = stream_text_reserve(convert->stream, len);
  if (!tail) return convert->failed = 1, 0;
  size_t written = 0;
  if (!semantic_text_write((String){(u8 *)data, (isize)len}, tail, &written, 0)) return convert->failed = 1, 0;
  if (!stream_text_commit(convert->stream, written)) return convert->failed = 1, 0;
  return 1;
}

// A code span / code block / raw HTML literal: the JOIN_* join with no semantic
// cleanup, since those bytes are verbatim.
// `first` is where the content children start: node_link's content_out, so a
// fenced block's leading MM_NODE_LABEL info string is not joined into its body.
static int maus_stream_logical(StreamConvert *convert, isize parent, isize first, Bytes *out) {
  MmDoc *doc = convert->doc;
  MmNode parent_node = doc->nodes[parent];
  out->len = 0;
  if (parent_node.skip == parent + 1) {
    String text = node_text(doc, parent);
    return bytes_write(out, text.data, (size_t)text.len) ? 1 : (convert->failed = 1, 0);
  }
  for (isize child = first; child < parent_node.skip; child = doc->nodes[child].skip) {
    MmNode node = doc->nodes[child];
    if (node.type != MM_NODE_TEXT) return convert->failed = 1, 0;
    if (node.level == MM_JOIN_SPACE && !bytes_byte(out, ' ')) return convert->failed = 1, 0;
    if (node.level == MM_JOIN_NL && !bytes_byte(out, '\n')) return convert->failed = 1, 0;
    String text = node_text(doc, child);
    if (!bytes_write(out, text.data, (size_t)text.len)) return convert->failed = 1, 0;
  }
  return 1;
}

static int maus_stream_walk(StreamConvert *convert, isize first, isize end, int block_context);
static int maus_stream_one(StreamConvert *convert, isize index, int block_context);

// One text run, start to finish, in one function per tree shape. No helper
// calls, no lookahead helpers, nothing shared between the two shapes: written
// flat on purpose, so a throughput difference between them is the shape and not
// the layering. The only calls left are the stream record primitives every
// implementation in this harness writes through, memcpy, and the two scan
// routines from the parser (find_any4, cm_entity_decode).
//
// What a text run has to become, either way: one TEXT record per source line,
// a SOFTBREAK record between them, entities decoded, and the whitespace that
// hugged a newline dropped. `consume_nl` carries in a hard break's newline,
// already spelled as a LINEBREAK record by the caller.
//
// Backslash escapes are deliberately NOT handled here: the parser resolved them
// already, by starting a new chunk at the escaped character, so a '\\' still
// present in a text chunk is a literal backslash the author wrote as `\\`.

// Per-line tree: each chunk is one source line and the break between them is
// structure. No '\n' search, and no line state -- the record shape the stream
// wants is the shape the tree already has.
static int maus_stream_text_run(StreamConvert *convert, isize *at, isize end, int *consume_nl) {
  MmDoc *doc = convert->doc;
  Stream *stream = convert->stream;
  const unsigned char *base = doc->base;
  isize i = *at;
  while (i < end) {
    MmNode node = doc->nodes[i];
    if (node.skip != i + 1) break;
    if (node.type != MM_NODE_TEXT) break;

    if (node.level == MM_JOIN_SPACE) {
      if (!stream_text_append(stream, (const unsigned char *)" ", 1)) return convert->failed = 1, 0;
    } else if (node.level == MM_JOIN_NL) {
      // A hard break already carries its newline as a LINEBREAK record, so the
      // break the parser left after it is not a second one.
      if (*consume_nl) *consume_nl = 0;
      else if (!stream_leaf(stream, STREAM_SOFTBREAK)) return convert->failed = 1, 0;
    }

    // Bounds-checked the same way maus_text is: an invalid slice is skipped.
    if ((isize)node.text_off + node.text_len > doc->len) { i = node.skip; continue; }
    const unsigned char *data = base + node.text_off;
    size_t len = node.text_len;
    // Whitespace hugging a soft break is not content. Trimmed on the source
    // slice before writing, which costs a peek at the next node: the record is
    // committed by the time the break itself is reached, so there is nothing
    // left to rewind. That peek is inherent to carrying the break as structure.
    if (node.skip < end) {
      MmNode after = doc->nodes[node.skip];
      if (after.skip == node.skip + 1
          && after.type == MM_NODE_TEXT && after.level == MM_JOIN_NL)
        while (len && (data[len - 1] == ' ' || (data[len - 1] >= '\t' && data[len - 1] <= '\r'))) len -= 1;
    }

    if (len && !convert->decode) {
      if (!stream_text_append(stream, data, len)) return convert->failed = 1, 0;
    } else if (len) {
      String whole = {(u8 *)data, (isize)len};
      unsigned char *out = stream_text_reserve(stream, len);
      if (!out) return convert->failed = 1, 0;
      size_t written = 0, a = 0;
      while (a < len) {
        isize hit = find_any4(data, (isize)a, (isize)len, '&', '&', '&', '&');
        size_t run = (size_t)hit - a;
        if (run) { memcpy(out + written, data + a, run); written += run; a += run; }
        if (a >= len) break;
        String replacement = {0};
        u8 numeric[4];
        isize used = cm_entity_decode(whole, (isize)a, &replacement, numeric);
        if (used) {
          memcpy(out + written, replacement.data, (size_t)replacement.len);
          written += (size_t)replacement.len;
          a += (size_t)used;
          continue;
        }
        out[written++] = data[a++];
      }
      if (!stream_text_commit(stream, written)) return convert->failed = 1, 0;
    }
    i = node.skip;
  }
  *at = i;
  return 1;
}

static int maus_stream_literal_ref(StreamConvert *convert, isize index, LinkData fields, isize content) {
  MmNode node = convert->doc->nodes[index];
  int image = node.type == MM_NODE_IMAGE;
  if (!stream_text_append(convert->stream, (const unsigned char *)(image ? "![" : "["), image ? 2 : 1)) {
    return convert->failed = 1, 0;
  }
  if (!maus_stream_walk(convert, content, node.skip, 0)) return 0;
  if (!stream_text_append(convert->stream, (const unsigned char *)"]", 1)) return convert->failed = 1, 0;
  if (node.level == MM_REF_FULL) {
    if (!stream_text_append(convert->stream, (const unsigned char *)"[", 1) ||
        !maus_stream_clean(convert, fields.label.data, (size_t)fields.label.len) ||
        !stream_text_append(convert->stream, (const unsigned char *)"]", 1)) return convert->failed = 1, 0;
  } else if (node.level == MM_REF_COLLAPSED) {
    if (!stream_text_append(convert->stream, (const unsigned char *)"[]", 2)) return convert->failed = 1, 0;
  }
  return 1;
}

static int maus_stream_link(StreamConvert *convert, isize index) {
  MmNode source = convert->doc->nodes[index];
  isize content = 0;
  LinkData fields = node_link(convert->doc, index, &content);
  if (mm_ref_needs_lookup(source.level)) {
    LinkRef *reference = lookup_ref_cm(convert->refs, fields.label);
    if (!reference) return maus_stream_literal_ref(convert, index, fields, content);
    fields.url = reference->url;
    fields.title = reference->title;
  }
  Bytes *url = &convert->url, *title = &convert->title;
  int autolink = source.level == MM_REF_AUTOLINK_URI || source.level == MM_REF_AUTOLINK_EMAIL;
  int ok = source.level == MM_REF_AUTOLINK_EMAIL
               ? maus_stream_clean_into(convert, url, fields.url, (const unsigned char *)"mailto:", 7, 1)
               : maus_stream_clean_into(convert, url, fields.url, NULL, 0, autolink);
  // Presence, not length. node_link leaves `title.data` NULL when the node is
  // absent and pointing into the document when it is there but zero-length, so
  // `[a](b "")` reports HAS_TITLE with no bytes and `[a](b)` reports neither --
  // the distinction the packed AST used not to carry.
  int has_title = fields.title.data != NULL;
  if (ok) ok = maus_stream_clean_into(convert, title, fields.title, NULL, 0, 0);
  if (ok) {
    unsigned flags = STREAM_LINK_HAS_URL | (has_title ? STREAM_LINK_HAS_TITLE : 0u);
    static const unsigned char empty[] = "";
    ok = stream_link(convert->stream, source.type == MM_NODE_IMAGE ? STREAM_IMAGE : STREAM_LINK, flags,
                     url->data ? url->data : empty, url->len, title->data ? title->data : empty, title->len);
  }
  if (!ok) return convert->failed = 1, 0;
  if (!maus_stream_walk(convert, content, source.skip, 0)) return 0;
  return stream_close(convert->stream) ? 1 : (convert->failed = 1, 0);
}

static int maus_stream_leaf_literal(StreamConvert *convert, isize index, StreamKind kind) {
  static const unsigned char empty[] = "";
  MmNode node = convert->doc->nodes[index];
  // A fenced block's info string is a leading MM_NODE_LABEL child. node_link reads
  // it and reports where the body starts, the same way link fields work.
  isize content = index + 1;
  const unsigned char *info_data = empty;
  size_t info_len = 0;
  if (kind == STREAM_CODE_BLOCK) {
    LinkData fields = node_link(convert->doc, index, &content);
    // An info string is stored raw, like a link's url and title, so it takes the
    // same semantic pass -- `c &amp; x` is the info `c & x`.
    if (fields.label.len > 0) {
      if (!maus_stream_clean_into(convert, &convert->info, fields.label, NULL, 0, 0)) return 0;
      info_data = convert->info.data;
      info_len = convert->info.len;
    }
  }
  // A code span (or raw inline HTML) whose content is one chunk with no join is
  // contiguous in the document: write it from the source slice. Mausmark gives
  // every code span such a child, so this is the common case, not an edge.
  MmNode *only = node.skip == content + 1 ? &convert->doc->nodes[content] : NULL;
  if (kind != STREAM_CODE_BLOCK && kind != STREAM_HTML_BLOCK && only && only->type == MM_NODE_TEXT &&
      only->skip == content + 1 && only->level == MM_JOIN_NONE) {
    String text = node_text(convert->doc, content);
    const unsigned char *data = text.len > 0 ? text.data : empty;
    return stream_text(convert->stream, kind, data, text.len > 0 ? (size_t)text.len : 0) ? 1 : (convert->failed = 1, 0);
  }
  if (node.skip == content && kind != STREAM_HTML_BLOCK) {
    // No content children: the node's own slice, or nothing.
    String text = node.skip == index + 1 ? node_text(convert->doc, index) : (String){0};
    const unsigned char *data = text.len > 0 ? text.data : empty;
    size_t len = text.len > 0 ? (size_t)text.len : 0;
    int ok = kind == STREAM_CODE_BLOCK
                 ? stream_code_block(convert->stream, info_data, info_len, data, len)
                 : stream_text(convert->stream, kind, data, len);
    return ok ? 1 : (convert->failed = 1, 0);
  }
  Bytes *literal = &convert->literal;
  int ok = maus_stream_logical(convert, index, content, literal);
  // Code chunks omit the final line ending. A trailing join represents a
  // blank last line, which still needs its own terminator.
  if (ok && (kind == STREAM_CODE_BLOCK ||
             (kind == STREAM_HTML_BLOCK && (literal->len == 0 || literal->data[literal->len - 1] != '\n')))) {
    ok = bytes_byte(literal, '\n');
  }
  const unsigned char *data = literal->data ? literal->data : empty;
  if (ok) {
    ok = kind == STREAM_CODE_BLOCK
             ? stream_code_block(convert->stream, info_data, info_len, data, literal->len)
             : stream_text(convert->stream, kind, data, literal->len);
  }
  return ok ? 1 : (convert->failed = 1, 0);
}

// Whether a reference offset falls inside [start, end): a lower bound over the
// document's list, which is almost always empty.
static int maus_refs_within(const StreamConvert *convert, u32 start, u32 end) {
  isize lo = 0, hi = convert->ref_count;
  while (lo < hi) {
    isize mid = lo + (hi - lo) / 2;
    if (convert->refs_at[mid] < start) lo = mid + 1;
    else hi = mid;
  }
  return lo < convert->ref_count && convert->refs_at[lo] < end;
}

static int maus_stream_one(StreamConvert *convert, isize index, int block_context) {
  MmNode source = convert->doc->nodes[index];
  int children_block = 0;
  switch (source.type) {
  case MM_NODE_PARAGRAPH:
  case MM_NODE_HEADING: {
    // Text only occurs in these two leaf blocks here (tight items keep their
    // paragraphs; tables are off), so the decision is made once per block.
    int ok = source.type == MM_NODE_PARAGRAPH ? stream_open(convert->stream, STREAM_PARAGRAPH)
                                              : stream_heading(convert->stream, source.level);
    if (!ok) return convert->failed = 1, 0;
    int outer = convert->decode;
    convert->decode = maus_refs_within(convert, source.text_off, source.block_end);
    ok = maus_stream_walk(convert, index + 1, source.skip, 0);
    convert->decode = outer;
    if (!ok) return 0;
    return stream_close(convert->stream) ? 1 : (convert->failed = 1, 0);
  }
  case MM_NODE_BLOCKQUOTE:
    if (!stream_open(convert->stream, STREAM_BLOCK_QUOTE)) return convert->failed = 1, 0;
    children_block = 1;
    break;
  case MM_NODE_LIST: {
    int ordered = (source.aux & MM_AUX_ORDERED) != 0;
    unsigned flags = ordered ? STREAM_LIST_ORDERED : 0u;
    if (!(source.aux & MM_AUX_LOOSE)) flags |= STREAM_LIST_TIGHT;
    // Both were "not retained by the packed AST" until the start number moved
    // onto MM_NODE_LIST's own text field and the delimiter onto its level. The
    // digits are a document slice, so parsing them is the consumer's job --
    // which is the point of storing a slice.
    unsigned start = ordered ? 1u : 0u;
    if (ordered) {
      String digits = node_text(convert->doc, index);
      if (digits.len > 0) {
        start = 0;
        for (isize k = 0; k < digits.len; k += 1) start = start * 10u + (unsigned)(digits.data[k] - '0');
      }
      if ((u8)source.level == ')') flags |= STREAM_LIST_PAREN;
    }
    if (!stream_list(convert->stream, flags, start)) return convert->failed = 1, 0;
    children_block = 1;
    break;
  }
  case MM_NODE_LIST_ITEM:
    if (!stream_open(convert->stream, STREAM_ITEM)) return convert->failed = 1, 0;
    children_block = 1;
    break;
  case MM_NODE_THEMATIC_BREAK:
    return stream_leaf(convert->stream, STREAM_THEMATIC_BREAK) ? 1 : (convert->failed = 1, 0);
  case MM_NODE_EMPH:
    if (!stream_open(convert->stream, STREAM_EMPH)) return convert->failed = 1, 0;
    break;
  case MM_NODE_STRONG:
    if (!stream_open(convert->stream, STREAM_STRONG)) return convert->failed = 1, 0;
    break;
  case MM_NODE_CODE_SPAN: return maus_stream_leaf_literal(convert, index, STREAM_CODE);
  case MM_NODE_CODE_BLOCK: return maus_stream_leaf_literal(convert, index, STREAM_CODE_BLOCK);
  case MM_NODE_LINK:
  case MM_NODE_IMAGE: return maus_stream_link(convert, index);
  // The node kind decides this now. It used to be `block_context`, which is
  // parentage: right for a direct child of the document, wrong for a block
  // inside a container.
  case MM_NODE_HTML_BLOCK: return maus_stream_leaf_literal(convert, index, STREAM_HTML_BLOCK);
  case MM_NODE_HTML_INLINE: return maus_stream_leaf_literal(convert, index, STREAM_HTML_INLINE);
  // Raw custom blocks have no dedicated stream record.
  case MM_NODE_CUSTOM:
    return maus_stream_leaf_literal(convert, index, block_context ? STREAM_HTML_BLOCK : STREAM_HTML_INLINE);
  case MM_NODE_HARD_BREAK:
    return stream_leaf(convert->stream, STREAM_LINEBREAK) ? 1 : (convert->failed = 1, 0);
  // An escaped '&' under CommonMark (spec #14): text that must not be decoded as
  // an entity together with the chunk after it, so it bypasses the text run's
  // decoder and joins the surrounding text record as it is.
  case MM_NODE_LITERAL_TEXT: {
    // Flattened image alt retains the join of the original code-span chunk.
    if (source.level == MM_JOIN_SPACE && !stream_text_append(convert->stream, (const unsigned char *)" ", 1))
      return convert->failed = 1, 0;
    if (source.level == MM_JOIN_NL && !stream_leaf(convert->stream, STREAM_SOFTBREAK))
      return convert->failed = 1, 0;
    String text = node_text(convert->doc, index);
    return stream_text_append(convert->stream, text.data, (size_t)text.len) ? 1 : (convert->failed = 1, 0);
  }
  case MM_NODE_SPAN: return maus_stream_walk(convert, index + 1, source.skip, block_context);
  case MM_NODE_BRACE_SPAN:
    if (!stream_text_append(convert->stream, (const unsigned char *)"{", 1)) return convert->failed = 1, 0;
    if (!maus_stream_walk(convert, index + 1, source.skip, 0)) return 0;
    return stream_text_append(convert->stream, (const unsigned char *)"}", 1) ? 1 : (convert->failed = 1, 0);
  // MM_NODE_WIKILINK, MM_NODE_MATH and MM_NODE_MATH_BLOCK need parse flags, which no comparison with cmark sets.
  case MM_NODE_REF_DEFS:
  case MM_NODE_REF_DEF: return 1;
  default: convert->failed = 1; return 0;
  }
  if (!maus_stream_walk(convert, index + 1, source.skip, children_block)) return 0;
  return stream_close(convert->stream) ? 1 : (convert->failed = 1, 0);
}

static int maus_stream_walk(StreamConvert *convert, isize first, isize end, int block_context) {
  int consume_nl = 0;
  for (isize index = first; index < end;) {
    MmNode source = convert->doc->nodes[index];
    if (source.type == MM_NODE_TEXT) {
      if (!maus_stream_text_run(convert, &index, end, &consume_nl)) return 0;
      continue;
    }
    // Split tags use sibling leaves. Keep one stream record per tag, as cmark does.
    if (source.type == MM_NODE_HTML_INLINE) {
      MmNode *nodes = convert->doc->nodes;
      isize next = source.skip;
      while (next < end && nodes[next].type == MM_NODE_HTML_INLINE && nodes[next].level == MM_JOIN_NL)
        next = nodes[next].skip;
      if (next != source.skip) {
        Bytes *literal = &convert->literal;
        literal->len = 0;
        for (isize i = index; i < next; i = nodes[i].skip) {
          String text = node_text(convert->doc, i);
          if (i != index && !bytes_byte(literal, '\n')) return convert->failed = 1, 0;
          if (!bytes_write(literal, text.data, (size_t)text.len)) return convert->failed = 1, 0;
        }
        if (!stream_text(convert->stream, STREAM_HTML_INLINE, literal->data, literal->len))
          return convert->failed = 1, 0;
        index = next;
        continue;
      }
    }
    if (source.type == MM_NODE_HARD_BREAK) {
      stream_text_trim_trailing_space(convert->stream);
      if (!stream_leaf(convert->stream, STREAM_LINEBREAK)) return convert->failed = 1, 0;
      consume_nl = 1;
    } else if (!maus_stream_one(convert, index, block_context)) {
      return 0;
    }
    index = source.skip;
  }
  return 1;
}

static StreamResult mausmark_stream_build(const unsigned char *source, size_t len, StreamPhases *phases) {
  StreamResult result = {0};
  if (!maus_arena || len > (size_t)INTPTR_MAX || !stream_init(&result.stream, len)) {
    result.error = 1;
    return result;
  }
  double parse_start = phases ? monotonic_seconds() : 0;
  // CommonMark: this adapter is compared against cmark, so it must read the
  // same language. Parsing curl's fences as prose would measure a different
  // document and inflate the record count.
  MmDoc *doc = mm_parse((String){(u8 *)source, (isize)len}, maus_arena, maus_arena_size,
                        MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE);
  if (phases) {
    phases->native_seconds += monotonic_seconds() - parse_start;
    phases->native_capacity_bytes = (size_t)maus_arena_size;
  }
  if (!doc || doc->arena->oom) {
    result.error = 1;
    return result;
  }
  if (phases) {
    phases->native_records += (uint64_t)doc->node_count;
    uint64_t checksum = 0;
    if (!ast_valid(doc, &checksum)) {
      result.error = 1;
      return result;
    }
    phases->native_checksum ^= checksum + UINT64_C(0x9e3779b97f4a7c15) +
                               (phases->native_checksum << 6) + (phases->native_checksum >> 2);
    Arena *arena = doc->arena;
    size_t payload = (size_t)(arena->size - (arena->end - arena->ptr));
    if (payload > phases->native_payload_bytes) phases->native_payload_bytes = payload;
  }
  double convert_start = phases ? monotonic_seconds() : 0;
  // The scratch buffers live for the process, like a consumer's would, instead
  // of being allocated again for every document's first link or code span.
  StreamConvert convert = {.stream = &result.stream, .doc = doc, .refs = collect_refs(doc, doc->arena),
                           .url = maus_scratch[0], .title = maus_scratch[1], .info = maus_scratch[2], .literal = maus_scratch[3]};
  // One pass over the source for valid references, inside the conversion
  // timing. Chunks are verbatim slices, so a reference valid within a chunk is
  // valid here too: a block with none in its span needs no decoding.
  {
    String whole = {(u8 *)source, (isize)len};
    maus_ref_offsets.len = 0;
    for (isize at = find_any4(source, 0, (isize)len, '&', '&', '&', '&'); at < (isize)len;
         at = find_any4(source, at + 1, (isize)len, '&', '&', '&', '&')) {
      String replacement = {0};
      u8 numeric[4];
      if (!cm_entity_decode(whole, at, &replacement, numeric)) continue;
      u32 offset = (u32)at;
      if (!bytes_write(&maus_ref_offsets, &offset, sizeof offset)) { result.error = 1; return result; }
    }
    convert.refs_at = (const u32 *)maus_ref_offsets.data;
    convert.ref_count = (isize)(maus_ref_offsets.len / sizeof(u32));
    convert.decode = convert.ref_count > 0;
  }
  if (!stream_open(&result.stream, STREAM_DOCUMENT) ||
      !maus_stream_walk(&convert, 1, doc->nodes[0].skip, 1) || !stream_close(&result.stream) || convert.failed || doc->arena->oom) {
    result.error = 1;
  }
  if (phases) phases->conversion_seconds += monotonic_seconds() - convert_start;
  maus_scratch[0] = convert.url, maus_scratch[1] = convert.title;
  maus_scratch[2] = convert.info, maus_scratch[3] = convert.literal;
  return result;
}

StreamResult stream_from_mausmark(const unsigned char *source, size_t len) {
  return mausmark_stream_build(source, len, NULL);
}

StreamResult stream_from_mausmark_diagnostic(const unsigned char *source, size_t len, StreamPhases *phases) {
  return mausmark_stream_build(source, len, phases);
}

NativeResult adapter_mausmark_native(const unsigned char *source, size_t len) {
  NativeResult result = {0};
  if (!maus_arena || len > (size_t)INTPTR_MAX) { result.error = 1; return result; }
  double started = monotonic_seconds();
  MmDoc *doc = mm_parse((String){(u8 *)source, (isize)len}, maus_arena, maus_arena_size,
                        MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE);
  result.seconds = monotonic_seconds() - started;
  if (!ast_valid(doc, NULL)) { result.error = 1; return result; }
  result.checksum = UINT64_C(1469598103934665603);
  result.records = (uint64_t)doc->node_count;
  for (isize i = 0; i < doc->node_count; i++) {
    const unsigned char *bytes = (const unsigned char *)&doc->nodes[i];
    for (size_t j = 0; j < sizeof(MmNode); j++) result.checksum = result.checksum * UINT64_C(1099511628211) ^ bytes[j];
  }
  Arena *arena = doc->arena;
  result.payload_bytes = (size_t)(arena->ptr - arena->base) + (size_t)((arena->base + arena->size) - arena->end);
  return result;
}

// Mausmark's own renderer in CommonMark serialization, into one output buffer
// reused across documents. mm_render_html reports overflow rather than
// growing, so the buffer doubles and the same document renders again, as the
// CLI does.
HtmlView adapter_mausmark_html(const unsigned char *source, size_t len) {
  if (!maus_arena || len > (size_t)INTPTR_MAX) return (HtmlView){NULL, 0, 1};
  MmDoc *doc = mm_parse((String){(u8 *)source, (isize)len}, maus_arena, maus_arena_size,
                        MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE);
  if (!doc || doc->arena->oom) return (HtmlView){NULL, 0, 1};
  for (;;) {
    isize written = mm_render_html(doc, (char *)maus_html.data, (isize)maus_html.cap,
                                   (MmHtmlMode)(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK));
    if (written >= 0) return (HtmlView){maus_html.data, (size_t)written, 0};
    // -1 also reports a failed arena allocation; stop at the CLI's 64x ratio.
    if (maus_html.cap > len * 64 + 65536 || !bytes_reserve(&maus_html, maus_html.cap * 2)) return (HtmlView){NULL, 0, 1};
  }
}

#include "adapters.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define md_parse md4c_parse
#define md_html md4c_html
#include "md4c.h"
#include "md4c-html.h"
#undef md_html
#undef md_parse

#define CMARK_NO_SHORT_NAMES
#include "buffer.h"
#include "cmark.h"
#include "houdini.h"

typedef struct {
  unsigned char *data;
  size_t len;
  size_t cap;
} Md4cBytes;

static int md4c_bytes_write(Md4cBytes *bytes, const void *data, size_t len) {
  if (len > SIZE_MAX - bytes->len) return 0;
  size_t need = bytes->len + len;
  if (need > bytes->cap) {
    size_t cap = bytes->cap ? bytes->cap : 64;
    while (cap < need) {
      if (cap > SIZE_MAX / 2) { cap = need; break; }
      cap *= 2;
    }
    unsigned char *next = realloc(bytes->data, cap);
    if (!next) return 0;
    bytes->data = next;
    bytes->cap = cap;
  }
  if (len) memcpy(bytes->data + bytes->len, data, len);
  bytes->len += len;
  return 1;
}

static int md4c_decode_entity(Md4cBytes *output, const unsigned char *data, size_t len) {
  if (len > INT32_MAX) return 0;
  cmark_strbuf buffer = CMARK_BUF_INIT(cmark_get_default_mem_allocator());
  houdini_unescape_html_f(&buffer, data, (bufsize_t)len);
  int ok = md4c_bytes_write(output, buffer.ptr, (size_t)buffer.size);
  cmark_strbuf_free(&buffer);
  return ok;
}

// MD4C hands an attribute over as substrings tagged by type, so entities and
// null characters are resolved here rather than by the record consumer.
static int md4c_attribute(Md4cBytes *output, const MD_ATTRIBUTE *attribute) {
  if (!attribute || !attribute->size) return 1;
  if (!attribute->substr_offsets || !attribute->substr_types) return md4c_bytes_write(output, attribute->text, attribute->size);
  for (size_t index = 0; attribute->substr_offsets[index] < attribute->size; index++) {
    MD_OFFSET start = attribute->substr_offsets[index], end = attribute->substr_offsets[index + 1];
    if (end < start || end > attribute->size) return 0;
    if (attribute->substr_types[index] == MD_TEXT_ENTITY) {
      if (!md4c_decode_entity(output, (const unsigned char *)attribute->text + start, end - start)) return 0;
    } else if (attribute->substr_types[index] == MD_TEXT_NULLCHAR) {
      static const unsigned char replacement[] = {0xef, 0xbf, 0xbd};
      if (!md4c_bytes_write(output, replacement, sizeof(replacement))) return 0;
    } else if (!md4c_bytes_write(output, attribute->text + start, end - start)) {
      return 0;
    }
  }
  return 1;
}

// =============================================================================
// Stream producer. The same callbacks, writing stream.h records instead of
// building a cmark tree: MD4C's enter/leave pairs are already the stream's
// shape, so the frame stack carries only what streaming cannot do inline --
// buffering the parts of a record that must be written in one piece (a code
// block's info and literal), and opening the paragraph cmark keeps inside a
// tight list item, which MD4C omits.
// =============================================================================

typedef struct {
  int source_type;
  int is_item;          // inline content landing here needs a paragraph first
  int buffers;          // code block / html block / inline code: text accrues
  int paragraph_open;   // this item has a synthetic paragraph open
  StreamKind leaf;      // record to emit at leave, for a buffering frame
  Md4cBytes literal;
  Md4cBytes info;
} StreamFrame;

typedef struct {
  Stream *stream;
  StreamFrame frames[256];
  int depth;
  // A link's url and title go into one record together, so they cannot be
  // written in place. Reused for the whole document: cmark and pulldown hand
  // these over as pointers into storage they already own, and a per-link malloc
  // here would be this adapter's artifact rather than MD4C's cost.
  Md4cBytes url, title;
  int failed;
} Md4cStreamState;

// cmark wraps an item's inline content in a paragraph even when the list is
// tight; MD4C signals tightness by omitting MD_BLOCK_P instead. Opened lazily
// on the first inline record so an item holding only blocks gets none.
static int stream_item_paragraph(Md4cStreamState *state) {
  if (state->depth <= 0) return 1;
  StreamFrame *top = &state->frames[state->depth - 1];
  if (!top->is_item || top->paragraph_open) return 1;
  if (!stream_open(state->stream, STREAM_PARAGRAPH)) return 0;
  top->paragraph_open = 1;
  return 1;
}

static int stream_item_paragraph_end(Md4cStreamState *state) {
  if (state->depth <= 0) return 1;
  StreamFrame *top = &state->frames[state->depth - 1];
  if (!top->paragraph_open) return 1;
  top->paragraph_open = 0;
  return stream_close(state->stream);
}

static StreamFrame *stream_push(Md4cStreamState *state, int source_type) {
  if (state->depth >= (int)(sizeof(state->frames) / sizeof(state->frames[0]))) {
    state->failed = 1;
    return NULL;
  }
  StreamFrame *frame = &state->frames[state->depth++];
  memset(frame, 0, sizeof(*frame));
  frame->source_type = source_type;
  return frame;
}

static int stream_enter_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
  Md4cStreamState *state = userdata;
  if (state->failed) return 1;
  if (type == MD_BLOCK_DOC) {
    if (!stream_open(state->stream, STREAM_DOCUMENT)) return 1;
    return stream_push(state, type) ? 0 : 1;
  }
  if (!stream_item_paragraph_end(state)) return 1;
  int opened = 1, buffers = 0, is_item = 0;
  StreamKind leaf = STREAM_CLOSE;
  Md4cBytes info = {0};
  switch (type) {
  case MD_BLOCK_QUOTE: opened = stream_open(state->stream, STREAM_BLOCK_QUOTE); break;
  case MD_BLOCK_UL: {
    MD_BLOCK_UL_DETAIL *value = detail;
    opened = stream_list(state->stream, value->is_tight ? STREAM_LIST_TIGHT : 0u, 0);
    break;
  }
  case MD_BLOCK_OL: {
    MD_BLOCK_OL_DETAIL *value = detail;
    unsigned flags = STREAM_LIST_ORDERED;
    if (value->is_tight) flags |= STREAM_LIST_TIGHT;
    if (value->mark_delimiter == ')') flags |= STREAM_LIST_PAREN;
    opened = stream_list(state->stream, flags, (uint32_t)value->start);
    break;
  }
  case MD_BLOCK_LI: opened = stream_open(state->stream, STREAM_ITEM); is_item = 1; break;
  case MD_BLOCK_HR: opened = stream_leaf(state->stream, STREAM_THEMATIC_BREAK); break;
  case MD_BLOCK_H: opened = stream_heading(state->stream, (int)((MD_BLOCK_H_DETAIL *)detail)->level); break;
  case MD_BLOCK_CODE:
    // Written at leave: info and literal are one record, and the literal
    // arrives in fragments.
    opened = md4c_attribute(&info, &((MD_BLOCK_CODE_DETAIL *)detail)->info);
    buffers = 1;
    leaf = STREAM_CODE_BLOCK;
    break;
  case MD_BLOCK_HTML: buffers = 1; leaf = STREAM_HTML_BLOCK; break;
  case MD_BLOCK_P: opened = stream_open(state->stream, STREAM_PARAGRAPH); break;
  default: state->failed = 1; return 1;
  }
  if (!opened) { free(info.data); state->failed = 1; return 1; }
  StreamFrame *frame = stream_push(state, type);
  if (!frame) { free(info.data); return 1; }
  frame->is_item = is_item;
  frame->buffers = buffers;
  frame->leaf = leaf;
  frame->info = info;
  return 0;
}

static int stream_leave_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
  (void)detail;
  Md4cStreamState *state = userdata;
  if (state->depth <= 0) return 1;
  StreamFrame *frame = &state->frames[state->depth - 1];
  if (frame->source_type != type) return 1;
  if (!stream_item_paragraph_end(state)) state->failed = 1;
  if (!state->failed) {
    static const unsigned char empty[] = "";
    const unsigned char *literal = frame->literal.data ? frame->literal.data : empty;
    const unsigned char *info = frame->info.data ? frame->info.data : empty;
    int ok;
    if (frame->leaf == STREAM_CODE_BLOCK) {
      ok = stream_code_block(state->stream, info, frame->info.len, literal, frame->literal.len);
    } else if (frame->buffers) {
      ok = stream_text(state->stream, frame->leaf, literal, frame->literal.len);
    } else if (type == MD_BLOCK_HR) {
      ok = 1;  // leaf record already written at enter; no CLOSE follows it
    } else {
      ok = stream_close(state->stream);
    }
    if (!ok) state->failed = 1;
  }
  free(frame->literal.data);
  free(frame->info.data);
  state->depth--;
  return state->failed ? 1 : 0;
}

static int stream_enter_span(MD_SPANTYPE type, void *detail, void *userdata) {
  Md4cStreamState *state = userdata;
  if (state->failed) return 1;
  if (!stream_item_paragraph(state)) { state->failed = 1; return 1; }
  int opened = 1, buffers = 0;
  StreamKind leaf = STREAM_CLOSE;
  switch (type) {
  case MD_SPAN_EM: opened = stream_open(state->stream, STREAM_EMPH); break;
  case MD_SPAN_STRONG: opened = stream_open(state->stream, STREAM_STRONG); break;
  case MD_SPAN_CODE: buffers = 1; leaf = STREAM_CODE; break;
  case MD_SPAN_A:
  case MD_SPAN_IMG: {
    const MD_ATTRIBUTE *url, *title;
    if (type == MD_SPAN_A) {
      MD_SPAN_A_DETAIL *value = detail;
      url = &value->href;
      title = &value->title;
    } else {
      MD_SPAN_IMG_DETAIL *value = detail;
      url = &value->src;
      title = &value->title;
    }
    state->url.len = 0;
    state->title.len = 0;
    // MD4C reports an absent title as a zero-size attribute with a NULL text
    // pointer, which is how cmark's absent-vs-empty distinction survives here.
    unsigned flags = STREAM_LINK_HAS_URL | (title->text ? STREAM_LINK_HAS_TITLE : 0u);
    opened = md4c_attribute(&state->url, url) && md4c_attribute(&state->title, title) &&
             stream_link(state->stream, type == MD_SPAN_A ? STREAM_LINK : STREAM_IMAGE, flags,
                         state->url.data ? state->url.data : (const unsigned char *)"", state->url.len,
                         state->title.data ? state->title.data : (const unsigned char *)"", state->title.len);
    break;
  }
  default: state->failed = 1; return 1;
  }
  if (!opened) { state->failed = 1; return 1; }
  StreamFrame *frame = stream_push(state, type);
  if (!frame) return 1;
  frame->buffers = buffers;
  frame->leaf = leaf;
  return 0;
}

static int stream_leave_span(MD_SPANTYPE type, void *detail, void *userdata) {
  (void)detail;
  Md4cStreamState *state = userdata;
  if (state->depth <= 0) return 1;
  StreamFrame *frame = &state->frames[state->depth - 1];
  if (frame->source_type != type) return 1;
  if (frame->buffers) {
    if (!stream_text(state->stream, frame->leaf, frame->literal.data ? frame->literal.data : (const unsigned char *)"",
                     frame->literal.len)) state->failed = 1;
  } else if (!stream_close(state->stream)) {
    state->failed = 1;
  }
  free(frame->literal.data);
  state->depth--;
  return state->failed ? 1 : 0;
}

static int stream_text_cb(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata) {
  Md4cStreamState *state = userdata;
  if (state->failed || state->depth <= 0) return 1;
  StreamFrame *top = &state->frames[state->depth - 1];
  if (top->buffers) {
    if (!md4c_bytes_write(&top->literal, text, size)) state->failed = 1;
    return state->failed ? 1 : 0;
  }
  if (!stream_item_paragraph(state)) { state->failed = 1; return 1; }
  int ok = 1;
  if (type == MD_TEXT_BR) ok = stream_leaf(state->stream, STREAM_LINEBREAK);
  else if (type == MD_TEXT_SOFTBR) ok = stream_leaf(state->stream, STREAM_SOFTBREAK);
  else if (type == MD_TEXT_HTML) ok = stream_text(state->stream, STREAM_HTML_INLINE, (const unsigned char *)text, size);
  else if (type == MD_TEXT_NULLCHAR) {
    static const unsigned char replacement[] = {0xef, 0xbf, 0xbd};
    ok = stream_text_append(state->stream, replacement, sizeof(replacement));
  } else if (type == MD_TEXT_ENTITY) {
    cmark_strbuf decoded = CMARK_BUF_INIT(cmark_get_default_mem_allocator());
    houdini_unescape_html_f(&decoded, (const unsigned char *)text, (bufsize_t)size);
    ok = stream_text_append(state->stream, decoded.ptr, (size_t)decoded.size);
    cmark_strbuf_free(&decoded);
  } else {
    ok = stream_text_append(state->stream, (const unsigned char *)text, size);
  }
  if (!ok) state->failed = 1;
  return state->failed ? 1 : 0;
}

StreamResult stream_from_md4c(const unsigned char *source, size_t len) {
  StreamResult result = {0};
  if (len > UINT_MAX || !stream_init(&result.stream, len)) { result.error = 1; return result; }
  Md4cStreamState state = {.stream = &result.stream};
  MD_PARSER parser = {
    .abi_version = 0,
    .flags = MD_DIALECT_COMMONMARK,
    .enter_block = stream_enter_block,
    .leave_block = stream_leave_block,
    .enter_span = stream_enter_span,
    .leave_span = stream_leave_span,
    .text = stream_text_cb,
  };
  int status = md4c_parse((const MD_CHAR *)source, (MD_SIZE)len, &parser, &state);
  if (status || state.failed || state.depth) result.error = 1;
  free(state.url.data);
  free(state.title.data);
  return result;
}

typedef struct {
  uint64_t checksum;
  uint64_t records;
  int depth;
} EventFloor;

static int event_block_enter(MD_BLOCKTYPE type, void *detail, void *userdata) {
  (void)detail;
  EventFloor *floor = userdata;
  floor->depth++;
  floor->records++;
  floor->checksum = floor->checksum * UINT64_C(1099511628211) ^ (uint64_t)type;
  return 0;
}

static int event_block_leave(MD_BLOCKTYPE type, void *detail, void *userdata) {
  (void)detail;
  EventFloor *floor = userdata;
  floor->depth--;
  floor->records++;
  floor->checksum = floor->checksum * UINT64_C(1099511628211) ^ ((uint64_t)type << 16);
  return floor->depth < 0;
}

static int event_span_enter(MD_SPANTYPE type, void *detail, void *userdata) {
  return event_block_enter((MD_BLOCKTYPE)type, detail, userdata);
}

static int event_span_leave(MD_SPANTYPE type, void *detail, void *userdata) {
  return event_block_leave((MD_BLOCKTYPE)type, detail, userdata);
}

// Consumes the event without reading its bytes: the floor is MD4C's cost to
// deliver events, and every other native row keeps hashing out of its timer.
static int event_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata) {
  (void)text;
  EventFloor *floor = userdata;
  floor->records++;
  floor->checksum = floor->checksum * UINT64_C(1099511628211) ^ (uint64_t)type ^ size;
  return 0;
}

NativeResult adapter_md4c_native(const unsigned char *source, size_t len) {
  NativeResult result = {0};
  if (len > UINT_MAX) { result.error = 1; return result; }
  EventFloor floor = {.checksum = UINT64_C(1469598103934665603)};
  MD_PARSER parser = {
    .abi_version = 0, .flags = MD_DIALECT_COMMONMARK,
    .enter_block = event_block_enter, .leave_block = event_block_leave,
    .enter_span = event_span_enter, .leave_span = event_span_leave, .text = event_text,
  };
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  double started = (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
  int status = md4c_parse((const MD_CHAR *)source, (MD_SIZE)len, &parser, &floor);
  clock_gettime(CLOCK_MONOTONIC, &time);
  result.seconds = (double)time.tv_sec + (double)time.tv_nsec * 1e-9 - started;
  result.checksum = floor.checksum;
  result.records = floor.records;
  result.error = status != 0 || floor.depth != 0;
  return result;
}

// MD4C's own HTML renderer (md4c-html.c), XHTML serialization as CommonMark's
// expected output uses. Its output callback appends to one buffer reused across
// documents.
static Md4cBytes md4c_html_output;

static void md4c_html_append(const MD_CHAR *text, MD_SIZE size, void *userdata) {
  if (!md4c_bytes_write(&md4c_html_output, text, size)) *(int *)userdata = 1;
}

HtmlView adapter_md4c_html(const unsigned char *source, size_t len) {
  if (len > UINT_MAX) return (HtmlView){NULL, 0, 1};
  md4c_html_output.len = 0;
  int failed = 0;
  int status = md4c_html((const MD_CHAR *)source, (MD_SIZE)len, md4c_html_append, &failed,
                         MD_DIALECT_COMMONMARK, MD_HTML_FLAG_XHTML);
  return (HtmlView){md4c_html_output.data, md4c_html_output.len, status != 0 || failed};
}

void adapter_md4c_html_release(void) {
  free(md4c_html_output.data);
  md4c_html_output = (Md4cBytes){0};
}

#include "stream.h"

#include <stdlib.h>
#include <string.h>

#define CMARK_NO_SHORT_NAMES
#include "buffer.h"
#include "cmark.h"
#include "houdini.h"

// Headers cost 1 byte for most kinds and text is copied once, so output runs
// close to input size -- 1.12x on curl, 1.26x on tldr. Four times input covers
// the worst shape a document can take, where per-record headers rather than
// text dominate: "[a](b)" is 6 bytes in and 19 out. The floor is small because
// a corpus of thousands of tiny pages pays it once per page.
size_t stream_reserve_for(size_t input_len) {
  if (input_len > (SIZE_MAX - 256) / 4) return SIZE_MAX;
  return input_len * 4 + 256;
}

int stream_init(Stream *stream, size_t input_len) {
  size_t reserved = stream_reserve_for(input_len);
  stream->data = malloc(reserved);
  stream->len = 0;
  stream->reserved = reserved;
  stream->overflow = 0;
  stream->text_at = 0;
  stream->text_end = 0;
  return stream->data != NULL;
}

void stream_free(Stream *stream) {
  free(stream->data);
  stream->data = NULL;
  stream->len = 0;
  stream->reserved = 0;
}

static int stream_room(Stream *stream, size_t extra) {
  if (extra > SIZE_MAX - stream->len) return 0;
  size_t need = stream->len + extra;
  if (need <= stream->reserved) return 1;
  size_t reserved = stream->reserved ? stream->reserved : 4096;
  while (reserved < need) {
    if (reserved > SIZE_MAX / 2) { reserved = need; break; }
    reserved *= 2;
  }
  unsigned char *data = realloc(stream->data, reserved);
  if (!data) return 0;
  stream->data = data;
  stream->reserved = reserved;
  stream->overflow = 1;
  return 1;
}

static void put_u8(Stream *stream, unsigned char value) { stream->data[stream->len++] = value; }

static void put_u32(Stream *stream, uint32_t value) {
  stream->data[stream->len++] = (unsigned char)value;
  stream->data[stream->len++] = (unsigned char)(value >> 8);
  stream->data[stream->len++] = (unsigned char)(value >> 16);
  stream->data[stream->len++] = (unsigned char)(value >> 24);
}

static int put_str(Stream *stream, const unsigned char *data, size_t len) {
  if (len > UINT32_MAX) return 0;
  put_u32(stream, (uint32_t)len);
  if (len) memcpy(stream->data + stream->len, data, len);
  stream->len += len;
  return 1;
}

int stream_open(Stream *stream, StreamKind kind) {
  if (!stream_room(stream, 1)) return 0;
  put_u8(stream, (unsigned char)kind);
  return 1;
}

int stream_close(Stream *stream) { return stream_open(stream, STREAM_CLOSE); }
int stream_leaf(Stream *stream, StreamKind kind) { return stream_open(stream, kind); }

int stream_text(Stream *stream, StreamKind kind, const unsigned char *data, size_t len) {
  if (!stream_room(stream, 5 + len)) return 0;
  put_u8(stream, (unsigned char)kind);
  return put_str(stream, data, len);
}

int stream_heading(Stream *stream, int level) {
  if (!stream_room(stream, 2)) return 0;
  put_u8(stream, STREAM_HEADING);
  put_u8(stream, (unsigned char)level);
  return 1;
}

int stream_list(Stream *stream, unsigned flags, uint32_t start) {
  if (!stream_room(stream, 6)) return 0;
  put_u8(stream, STREAM_LIST);
  put_u8(stream, (unsigned char)flags);
  put_u32(stream, start);
  return 1;
}

int stream_code_block(Stream *stream, const unsigned char *info, size_t info_len,
                      const unsigned char *literal, size_t literal_len) {
  if (!stream_room(stream, 9 + info_len + literal_len)) return 0;
  put_u8(stream, STREAM_CODE_BLOCK);
  return put_str(stream, info, info_len) && put_str(stream, literal, literal_len);
}

int stream_link(Stream *stream, StreamKind kind, unsigned flags, const unsigned char *url, size_t url_len,
                const unsigned char *title, size_t title_len) {
  if (!stream_room(stream, 10 + url_len + title_len)) return 0;
  put_u8(stream, (unsigned char)kind);
  put_u8(stream, (unsigned char)flags);
  return put_str(stream, url, url_len) && put_str(stream, title, title_len);
}

// Grows the trailing text record when nothing has been written after it, so a
// parser handing text over in fragments does not have to buffer them first.
int stream_text_append(Stream *stream, const unsigned char *data, size_t len) {
  if (!len) return 1;
  if (stream->text_end == stream->len && stream->text_end > stream->text_at) {
    uint32_t old;
    memcpy(&old, stream->data + stream->text_at + 1, 4);
    if ((size_t)old + len > UINT32_MAX || !stream_room(stream, len)) return 0;
    memcpy(stream->data + stream->len, data, len);
    stream->len += len;
    uint32_t grown = old + (uint32_t)len;
    memcpy(stream->data + stream->text_at + 1, &grown, 4);
    stream->text_end = stream->len;
    return 1;
  }
  size_t at = stream->len;
  if (!stream_text(stream, STREAM_TEXT, data, len)) return 0;
  stream->text_at = at;
  stream->text_end = stream->len;
  return 1;
}

unsigned char *stream_text_reserve(Stream *stream, size_t len) {
  if (stream->text_end == stream->len && stream->text_end > stream->text_at) {
    if (!stream_room(stream, len)) return NULL;
    return stream->data + stream->len;
  }
  if (!stream_room(stream, 5 + len)) return NULL;
  size_t at = stream->len;
  put_u8(stream, STREAM_TEXT);
  put_u32(stream, 0);
  stream->text_at = at;
  stream->text_end = stream->len;
  return stream->data + stream->len;
}

int stream_text_commit(Stream *stream, size_t len) {
  if (stream->text_end != stream->len || stream->text_end <= stream->text_at) return 0;
  uint32_t old;
  memcpy(&old, stream->data + stream->text_at + 1, 4);
  if (!old && !len) {
    // The record was opened by reserve and nothing went into it. Only a record
    // reserve just opened can be empty, since this branch removes every other.
    stream->len = stream->text_at;
    stream->text_at = 0;
    stream->text_end = 0;
    return 1;
  }
  if ((size_t)old + len > UINT32_MAX) return 0;
  uint32_t grown = old + (uint32_t)len;
  memcpy(stream->data + stream->text_at + 1, &grown, 4);
  stream->len += len;
  stream->text_end = stream->len;
  return 1;
}

void stream_text_trim_trailing_space(Stream *stream) {
  if (stream->text_end != stream->len || stream->text_end <= stream->text_at) return;
  if (stream->data[stream->text_at] != STREAM_TEXT) return;
  uint32_t len;
  memcpy(&len, stream->data + stream->text_at + 1, 4);
  if (!len || stream->data[stream->len - 1] != ' ') return;
  len -= 1;
  memcpy(stream->data + stream->text_at + 1, &len, 4);
  stream->len -= 1;
  stream->text_end = stream->len;
}

typedef struct {
  const unsigned char *data;
  size_t len;
  size_t at;
} Reader;

static int read_u8(Reader *reader, unsigned *value) {
  if (reader->at >= reader->len) return 0;
  *value = reader->data[reader->at++];
  return 1;
}

static int read_u32(Reader *reader, uint32_t *value) {
  if (reader->len - reader->at < 4) return 0;
  *value = (uint32_t)reader->data[reader->at] | ((uint32_t)reader->data[reader->at + 1] << 8) |
           ((uint32_t)reader->data[reader->at + 2] << 16) | ((uint32_t)reader->data[reader->at + 3] << 24);
  reader->at += 4;
  return 1;
}

static int read_str(Reader *reader, const unsigned char **data, size_t *len) {
  uint32_t size;
  if (!read_u32(reader, &size) || reader->len - reader->at < size) return 0;
  *data = reader->data + reader->at;
  *len = size;
  reader->at += size;
  return 1;
}

void stream_iter_init(StreamIter *iter, const Stream *stream) {
  iter->data = stream->data;
  iter->len = stream->len;
  iter->at = 0;
}

int stream_kind_is_container(StreamKind kind) {
  switch (kind) {
  case STREAM_DOCUMENT:
  case STREAM_PARAGRAPH:
  case STREAM_HEADING:
  case STREAM_BLOCK_QUOTE:
  case STREAM_LIST:
  case STREAM_ITEM:
  case STREAM_EMPH:
  case STREAM_STRONG:
  case STREAM_LINK:
  case STREAM_IMAGE:
    return 1;
  default:
    return 0;
  }
}

int stream_iter_next(StreamIter *iter, StreamRecord *record) {
  Reader reader = {iter->data, iter->len, iter->at};
  if (reader.at >= reader.len) return 0;
  unsigned kind;
  if (!read_u8(&reader, &kind) || kind >= STREAM_KINDS) return -1;
  StreamRecord out = {0};
  out.kind = (StreamKind)kind;
  unsigned byte;
  switch (kind) {
  case STREAM_HEADING:
    if (!read_u8(&reader, &byte) || byte < 1 || byte > 6) return -1;
    out.level = (int)byte;
    break;
  case STREAM_LIST:
    if (!read_u8(&reader, &byte) || !read_u32(&reader, &out.start)) return -1;
    out.flags = byte;
    break;
  case STREAM_CODE_BLOCK:
    if (!read_str(&reader, &out.info, &out.info_len) || !read_str(&reader, &out.text, &out.text_len)) return -1;
    break;
  case STREAM_LINK:
  case STREAM_IMAGE:
    if (!read_u8(&reader, &byte) || !read_str(&reader, &out.url, &out.url_len) ||
        !read_str(&reader, &out.title, &out.title_len)) return -1;
    out.flags = byte;
    break;
  case STREAM_TEXT:
  case STREAM_CODE:
  case STREAM_HTML_INLINE:
  case STREAM_HTML_BLOCK:
    if (!read_str(&reader, &out.text, &out.text_len)) return -1;
    break;
  default:
    break;
  }
  iter->at = reader.at;
  *record = out;
  return 1;
}

int stream_traverse(const Stream *stream, uint64_t *checksum, uint64_t *records) {
  StreamIter iter;
  StreamRecord record;
  uint64_t hash = UINT64_C(1469598103934665603), count = 0;
  int step;
  stream_iter_init(&iter, stream);
  while ((step = stream_iter_next(&iter, &record)) == 1) {
    count += 1;
    hash = hash * UINT64_C(1099511628211) ^ (uint64_t)record.kind;
    hash = hash * UINT64_C(1099511628211) ^ (uint64_t)record.text_len;
  }
  if (step < 0) return 0;
  *checksum = hash;
  *records = count;
  return 1;
}

int stream_validate(const Stream *stream) {
  StreamIter iter;
  StreamRecord record;
  long depth = 0;
  int step;
  stream_iter_init(&iter, stream);
  if ((step = stream_iter_next(&iter, &record)) != 1 || record.kind != STREAM_DOCUMENT) return 0;
  depth = 1;
  while ((step = stream_iter_next(&iter, &record)) == 1) {
    if (record.kind == STREAM_CLOSE) {
      if (--depth < 0) return 0;
      if (!depth && iter.at != stream->len) return 0;
      continue;
    }
    if (stream_kind_is_container(record.kind)) depth++;
  }
  return step == 0 && depth == 0;
}

// Mirrors cmark's html.c from the buffer alone: the proof that the format
// carries enough to render a document into an arbitrary form.
typedef struct {
  cmark_strbuf out;
  int list_tight;  // tightness of the list whose items are being rendered
  int plain;       // inside an image's alt text
} Render;

static void escape(Render *render, const unsigned char *data, size_t len) {
  houdini_escape_html(&render->out, data, (bufsize_t)len, 0);
}

static void cr(Render *render) {
  if (render->out.size && render->out.ptr[render->out.size - 1] != '\n') cmark_strbuf_putc(&render->out, '\n');
}

static int render_records(Render *render, StreamIter *iter, int tight_item);

int stream_render_html(const Stream *stream, unsigned char **html, size_t *len) {
  StreamIter iter;
  StreamRecord record;
  stream_iter_init(&iter, stream);
  if (stream_iter_next(&iter, &record) != 1 || record.kind != STREAM_DOCUMENT) return 0;
  Render render = {CMARK_BUF_INIT(cmark_get_default_mem_allocator()), 0, 0};
  if (!render_records(&render, &iter, 0)) {
    cmark_strbuf_free(&render.out);
    return 0;
  }
  *len = (size_t)render.out.size;
  *html = cmark_strbuf_detach(&render.out);
  return 1;
}

void stream_render_free(unsigned char *html) { cmark_get_default_mem_allocator()->free(html); }

// In plain mode cmark emits only escaped literals and turns breaks into spaces,
// but still walks children, so containers recurse either way.
static int render_records(Render *render, StreamIter *iter, int tight_item) {
  StreamRecord record;
  int step;
  while ((step = stream_iter_next(iter, &record)) == 1) {
    if (record.kind == STREAM_CLOSE) return 1;
    switch (record.kind) {
    case STREAM_PARAGRAPH:
      if (!tight_item && !render->plain) { cr(render); cmark_strbuf_puts(&render->out, "<p>"); }
      if (!render_records(render, iter, 0)) return 0;
      if (!tight_item && !render->plain) cmark_strbuf_puts(&render->out, "</p>\n");
      break;
    case STREAM_HEADING: {
      char open[5] = {'<', 'h', (char)('0' + record.level), '>', 0};
      char close[7] = {'<', '/', 'h', (char)('0' + record.level), '>', '\n', 0};
      if (!render->plain) { cr(render); cmark_strbuf_puts(&render->out, open); }
      if (!render_records(render, iter, 0)) return 0;
      if (!render->plain) cmark_strbuf_puts(&render->out, close);
      break;
    }
    case STREAM_BLOCK_QUOTE:
      if (!render->plain) { cr(render); cmark_strbuf_puts(&render->out, "<blockquote>\n"); }
      if (!render_records(render, iter, 0)) return 0;
      if (!render->plain) { cr(render); cmark_strbuf_puts(&render->out, "</blockquote>\n"); }
      break;
    case STREAM_LIST: {
      unsigned flags = record.flags;
      uint32_t start = record.start;
      int ordered = (flags & STREAM_LIST_ORDERED) != 0;
      if (!render->plain) {
        cr(render);
        if (!ordered) {
          cmark_strbuf_puts(&render->out, "<ul>\n");
        } else if (start == 1) {
          cmark_strbuf_puts(&render->out, "<ol>\n");
        } else {
          char digits[16];
          int n = 0;
          uint32_t value = start;
          do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
          cmark_strbuf_puts(&render->out, "<ol start=\"");
          while (n) cmark_strbuf_putc(&render->out, (unsigned char)digits[--n]);
          cmark_strbuf_puts(&render->out, "\">\n");
        }
      }
      int outer = render->list_tight;
      render->list_tight = (flags & STREAM_LIST_TIGHT) != 0;
      int ok = render_records(render, iter, 0);
      render->list_tight = outer;
      if (!ok) return 0;
      if (!render->plain) cmark_strbuf_puts(&render->out, ordered ? "</ol>\n" : "</ul>\n");
      break;
    }
    case STREAM_ITEM:
      if (!render->plain) { cr(render); cmark_strbuf_puts(&render->out, "<li>"); }
      if (!render_records(render, iter, render->list_tight)) return 0;
      if (!render->plain) cmark_strbuf_puts(&render->out, "</li>\n");
      break;
    case STREAM_CODE_BLOCK: {
      const unsigned char *info = record.info, *literal = record.text;
      size_t info_len = record.info_len, literal_len = record.text_len;
      if (render->plain) break;
      cr(render);
      if (!info_len) {
        cmark_strbuf_puts(&render->out, "<pre><code>");
      } else {
        size_t word = 0;
        while (word < info_len && info[word] != ' ' && info[word] != '\t' && info[word] != '\n') word++;
        cmark_strbuf_puts(&render->out, "<pre><code class=\"");
        if (info_len < 9 || memcmp(info, "language-", 9) != 0) cmark_strbuf_puts(&render->out, "language-");
        escape(render, info, word);
        cmark_strbuf_puts(&render->out, "\">");
      }
      escape(render, literal, literal_len);
      cmark_strbuf_puts(&render->out, "</code></pre>\n");
      break;
    }
    case STREAM_HTML_BLOCK: {
      const unsigned char *literal = record.text;
      size_t literal_len = record.text_len;
      if (render->plain) break;
      cr(render);
      cmark_strbuf_put(&render->out, literal, (bufsize_t)literal_len);
      cr(render);
      break;
    }
    case STREAM_THEMATIC_BREAK:
      if (render->plain) break;
      cr(render);
      cmark_strbuf_puts(&render->out, "<hr />\n");
      break;
    case STREAM_TEXT:
      escape(render, record.text, record.text_len);
      break;
    case STREAM_SOFTBREAK:
      cmark_strbuf_putc(&render->out, render->plain ? ' ' : '\n');
      break;
    case STREAM_LINEBREAK:
      if (render->plain) cmark_strbuf_putc(&render->out, ' ');
      else cmark_strbuf_puts(&render->out, "<br />\n");
      break;
    case STREAM_CODE:
      if (!render->plain) cmark_strbuf_puts(&render->out, "<code>");
      escape(render, record.text, record.text_len);
      if (!render->plain) cmark_strbuf_puts(&render->out, "</code>");
      break;
    case STREAM_HTML_INLINE:
      if (render->plain) escape(render, record.text, record.text_len);
      else cmark_strbuf_put(&render->out, record.text, (bufsize_t)record.text_len);
      break;
    case STREAM_EMPH:
      if (!render->plain) cmark_strbuf_puts(&render->out, "<em>");
      if (!render_records(render, iter, 0)) return 0;
      if (!render->plain) cmark_strbuf_puts(&render->out, "</em>");
      break;
    case STREAM_STRONG:
      if (!render->plain) cmark_strbuf_puts(&render->out, "<strong>");
      if (!render_records(render, iter, 0)) return 0;
      if (!render->plain) cmark_strbuf_puts(&render->out, "</strong>");
      break;
    case STREAM_LINK: {
      unsigned flags = record.flags;
      const unsigned char *url = record.url, *title = record.title;
      size_t url_len = record.url_len, title_len = record.title_len;
      if (!render->plain) {
        cmark_strbuf_puts(&render->out, "<a href=\"");
        if (flags & STREAM_LINK_HAS_URL) houdini_escape_href(&render->out, url, (bufsize_t)url_len);
        if (flags & STREAM_LINK_HAS_TITLE) {
          cmark_strbuf_puts(&render->out, "\" title=\"");
          escape(render, title, title_len);
        }
        cmark_strbuf_puts(&render->out, "\">");
      }
      if (!render_records(render, iter, 0)) return 0;
      if (!render->plain) cmark_strbuf_puts(&render->out, "</a>");
      break;
    }
    case STREAM_IMAGE: {
      unsigned flags = record.flags;
      const unsigned char *url = record.url, *title = record.title;
      size_t url_len = record.url_len, title_len = record.title_len;
      int outer = render->plain;
      if (!outer) {
        cmark_strbuf_puts(&render->out, "<img src=\"");
        if (flags & STREAM_LINK_HAS_URL) houdini_escape_href(&render->out, url, (bufsize_t)url_len);
        cmark_strbuf_puts(&render->out, "\" alt=\"");
      }
      render->plain = 1;
      int ok = render_records(render, iter, 0);
      render->plain = outer;
      if (!ok) return 0;
      if (!outer) {
        if (flags & STREAM_LINK_HAS_TITLE) {
          cmark_strbuf_puts(&render->out, "\" title=\"");
          escape(render, title, title_len);
        }
        cmark_strbuf_puts(&render->out, "\" />");
      }
      break;
    }
    default:
      return 0;
    }
  }
  return step == 0;
}

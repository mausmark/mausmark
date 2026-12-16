#include "adapters.h"
#include "stream.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CMARK_NO_SHORT_NAMES
#include "cmark.h"
#include "node.h"

static int emit_children(Stream *stream, cmark_node *parent);

static int emit_node(Stream *stream, cmark_node *node) {
  const unsigned char *literal = node->data ? node->data : (const unsigned char *)"";
  size_t literal_len = node->len > 0 ? (size_t)node->len : 0;
  switch (node->type) {
  case CMARK_NODE_PARAGRAPH:
    return stream_open(stream, STREAM_PARAGRAPH) && emit_children(stream, node) && stream_close(stream);
  case CMARK_NODE_HEADING:
    return stream_heading(stream, node->as.heading.level) && emit_children(stream, node) && stream_close(stream);
  case CMARK_NODE_BLOCK_QUOTE:
    return stream_open(stream, STREAM_BLOCK_QUOTE) && emit_children(stream, node) && stream_close(stream);
  case CMARK_NODE_LIST: {
    unsigned flags = 0;
    if (node->as.list.list_type == CMARK_ORDERED_LIST) flags |= STREAM_LIST_ORDERED;
    if (node->as.list.tight) flags |= STREAM_LIST_TIGHT;
    if (node->as.list.delimiter == CMARK_PAREN_DELIM) flags |= STREAM_LIST_PAREN;
    uint32_t start = node->as.list.list_type == CMARK_ORDERED_LIST ? (uint32_t)node->as.list.start : 0;
    return stream_list(stream, flags, start) && emit_children(stream, node) && stream_close(stream);
  }
  case CMARK_NODE_ITEM:
    return stream_open(stream, STREAM_ITEM) && emit_children(stream, node) && stream_close(stream);
  case CMARK_NODE_CODE_BLOCK: {
    const unsigned char *info = node->as.code.info;
    return stream_code_block(stream, info ? info : (const unsigned char *)"", info ? strlen((const char *)info) : 0,
                             literal, literal_len);
  }
  case CMARK_NODE_HTML_BLOCK:
    return stream_text(stream, STREAM_HTML_BLOCK, literal, literal_len);
  case CMARK_NODE_THEMATIC_BREAK:
    return stream_leaf(stream, STREAM_THEMATIC_BREAK);
  case CMARK_NODE_TEXT:
    return stream_text(stream, STREAM_TEXT, literal, literal_len);
  case CMARK_NODE_SOFTBREAK:
    return stream_leaf(stream, STREAM_SOFTBREAK);
  case CMARK_NODE_LINEBREAK:
    return stream_leaf(stream, STREAM_LINEBREAK);
  case CMARK_NODE_CODE:
    return stream_text(stream, STREAM_CODE, literal, literal_len);
  case CMARK_NODE_HTML_INLINE:
    return stream_text(stream, STREAM_HTML_INLINE, literal, literal_len);
  case CMARK_NODE_EMPH:
    return stream_open(stream, STREAM_EMPH) && emit_children(stream, node) && stream_close(stream);
  case CMARK_NODE_STRONG:
    return stream_open(stream, STREAM_STRONG) && emit_children(stream, node) && stream_close(stream);
  case CMARK_NODE_LINK:
  case CMARK_NODE_IMAGE: {
    const unsigned char *url = node->as.link.url, *title = node->as.link.title;
    StreamKind kind = node->type == CMARK_NODE_LINK ? STREAM_LINK : STREAM_IMAGE;
    unsigned flags = (url ? STREAM_LINK_HAS_URL : 0) | (title ? STREAM_LINK_HAS_TITLE : 0);
    return stream_link(stream, kind, flags, url ? url : (const unsigned char *)"", url ? strlen((const char *)url) : 0,
                       title ? title : (const unsigned char *)"", title ? strlen((const char *)title) : 0) &&
           emit_children(stream, node) && stream_close(stream);
  }
  default:
    return 0;
  }
}

static int emit_children(Stream *stream, cmark_node *parent) {
  for (cmark_node *child = parent->first_child; child; child = child->next) {
    if (!emit_node(stream, child)) return 0;
  }
  return 1;
}

static double cmark_now(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
}

static StreamResult cmark_stream_build(const unsigned char *source, size_t len, StreamPhases *phases) {
  StreamResult result = {0};
  if (!stream_init(&result.stream, len)) { result.error = 1; return result; }
  // cmark's own allocator: at this boundary its tree is scratch, not the
  // deliverable, so nothing is gained by routing it through a shared slab.
  double parse_start = phases ? cmark_now() : 0;
  cmark_node *root = cmark_parse_document((const char *)source, len, CMARK_OPT_DEFAULT);
  if (phases) phases->native_seconds += cmark_now() - parse_start;
  double convert_start = phases ? cmark_now() : 0;
  if (!root || !stream_open(&result.stream, STREAM_DOCUMENT) || !emit_children(&result.stream, root) ||
      !stream_close(&result.stream)) {
    result.error = 1;
  }
  if (phases) phases->conversion_seconds += cmark_now() - convert_start;
  // Freeing the scratch tree is inside the timed build, because a caller that
  // wants only the stream has to pay it. Mausmark's counterpart is an arena
  // reset, which costs nothing; the split reports both so the asymmetry is
  // visible rather than folded into one number.
  double free_start = phases ? cmark_now() : 0;
  if (root) cmark_node_free(root);
  if (phases) phases->teardown_seconds += cmark_now() - free_start;
  return result;
}

StreamResult stream_from_cmark(const unsigned char *source, size_t len) {
  return cmark_stream_build(source, len, NULL);
}

StreamResult stream_from_cmark_diagnostic(const unsigned char *source, size_t len, StreamPhases *phases) {
  return cmark_stream_build(source, len, phases);
}

// cmark's own one-shot API: parse, render, free the tree. It returns a buffer it
// allocated, so the previous document's is freed on the next call.
static char *cmark_html_previous;

HtmlView adapter_cmark_html(const unsigned char *source, size_t len) {
  free(cmark_html_previous);
  cmark_html_previous = cmark_markdown_to_html((const char *)source, len, CMARK_OPT_UNSAFE);
  if (!cmark_html_previous) return (HtmlView){NULL, 0, 1};
  return (HtmlView){(const unsigned char *)cmark_html_previous, strlen(cmark_html_previous), 0};
}

void adapter_cmark_html_release(void) {
  free(cmark_html_previous);
  cmark_html_previous = NULL;
}

// The one place a cmark tree is still built, and deliberately so: cmark's
// native representation IS that tree, so the native-floor row has nothing else
// to measure. It is a diagnostic, never part of the headline.
static void cmark_tree_walk(cmark_node *node, uint64_t *checksum, uint64_t *records) {
  for (cmark_node *child = node->first_child; child; child = child->next) {
    *records += 1;
    *checksum = *checksum * UINT64_C(1099511628211) ^ (uint64_t)child->type;
    if (child->len > 0) {
      *checksum = *checksum * UINT64_C(1099511628211) ^ (uint64_t)child->len;
    }
    cmark_tree_walk(child, checksum, records);
  }
}

NativeResult adapter_cmark_native(const unsigned char *source, size_t len) {
  NativeResult result = {0};
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  double started = (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
  cmark_node *root = cmark_parse_document((const char *)source, len, CMARK_OPT_DEFAULT);
  clock_gettime(CLOCK_MONOTONIC, &time);
  result.seconds = (double)time.tv_sec + (double)time.tv_nsec * 1e-9 - started;
  if (!root) { result.error = 1; return result; }
  result.checksum = UINT64_C(1469598103934665603);
  cmark_tree_walk(root, &result.checksum, &result.records);
  cmark_node_free(root);
  return result;
}

#include "adapters.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
  char *path;
  unsigned char *data;
  size_t len;
} Document;

typedef struct {
  double build;
  double instrumented;
  double native;
  double conversion;
  double cleanup;
  double traversal;
  double destruction;
  size_t retained;
  size_t capacity;
  size_t peak;
  size_t blocks;
  uint64_t allocations;
  uint64_t overflowed;
  uint64_t nodes;
  uint64_t strings;
  uint64_t checksum;
  uint64_t stream_checksum;
  uint64_t native_records;
  uint64_t native_checksum;
  size_t native_payload;
  size_t native_capacity;
  double teardown;
  int failed;
} Cycle;

typedef NativeResult (*NativeAdapter)(const unsigned char *, size_t);

static volatile uint64_t result_sink;
static int mausmark_selected;

static double now_seconds(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
}

static unsigned char *read_file(const char *path, size_t *len) {
  FILE *file = fopen(path, "rb");
  if (!file) return NULL;
  if (fseek(file, 0, SEEK_END) || ftell(file) < 0) { fclose(file); return NULL; }
  long end = ftell(file);
  rewind(file);
  unsigned char *data = malloc((size_t)end + 1);
  if (!data) { fclose(file); return NULL; }
  size_t got = fread(data, 1, (size_t)end, file);
  fclose(file);
  if (got != (size_t)end) { free(data); return NULL; }
  data[got] = 0;
  *len = got;
  return data;
}

static Document *load_documents(const char *list_path, size_t *count, size_t *total, size_t *largest) {
  size_t list_len = 0;
  unsigned char *list = read_file(list_path, &list_len);
  if (!list) return NULL;
  size_t paths = 0;
  for (size_t i = 0; i < list_len; i++) if (list[i] == '\n') paths++;
  Document *documents = calloc(paths ? paths : 1, sizeof(*documents));
  if (!documents) { free(list); return NULL; }
  size_t at = 0;
  for (size_t begin = 0; begin < list_len;) {
    size_t end = begin;
    while (end < list_len && list[end] != '\n') end++;
    if (end > begin && list[end - 1] == '\r') end--;
    if (end > begin) {
      documents[at].path = malloc(end - begin + 1);
      if (!documents[at].path) goto fail;
      memcpy(documents[at].path, list + begin, end - begin);
      documents[at].path[end - begin] = 0;
      documents[at].data = read_file(documents[at].path, &documents[at].len);
      if (!documents[at].data) goto fail;
      *total += documents[at].len;
      if (documents[at].len > *largest) *largest = documents[at].len;
      at++;
    }
    begin = end < list_len ? end + 1 : list_len;
  }
  free(list);
  *count = at;
  return documents;
fail:
  free(list);
  for (size_t i = 0; i <= at; i++) { free(documents[i].path); free(documents[i].data); }
  free(documents);
  return NULL;
}

static void free_documents(Document *documents, size_t count) {
  for (size_t i = 0; i < count; i++) { free(documents[i].path); free(documents[i].data); }
  free(documents);
}

typedef StreamResult (*StreamDiagnosticAdapter)(const unsigned char *, size_t, StreamPhases *);

// `diagnostic` is the same producer with per-phase timers; it replaces `adapter`
// rather than wrapping it, so the timed loop makes exactly one call either way.
static Cycle run_cycle(StreamAdapter adapter, StreamDiagnosticAdapter diagnostic, Document *documents,
                       size_t count, StreamPhases *phases) {
  Cycle cycle = {0};
  Stream *streams = calloc(count ? count : 1, sizeof(*streams));
  if (!streams) { cycle.failed = 1; return cycle; }
  // Every document's stream is held at once, then released together: the
  // deliverable is retained, so the footprint being reported is the real one and
  // not one document's buffer recycled `count` times.
  double started = now_seconds();
  for (size_t i = 0; i < count; i++) {
    StreamResult result = diagnostic ? diagnostic(documents[i].data, documents[i].len, phases)
                                     : adapter(documents[i].data, documents[i].len);
    if (result.error) { cycle.failed = 1; stream_free(&result.stream); break; }
    streams[i] = result.stream;
  }
  cycle.build = now_seconds() - started;
  if (phases) {
    cycle.native = phases->native_seconds;
    cycle.conversion = phases->conversion_seconds;
    cycle.native_records = phases->native_records;
    cycle.native_checksum = phases->native_checksum;
    cycle.native_payload = phases->native_payload_bytes;
    cycle.native_capacity = phases->native_capacity_bytes;
    cycle.teardown = phases->teardown_seconds;
  }
  for (size_t i = 0; i < count; i++) {
    cycle.retained += streams[i].len;
    cycle.capacity += streams[i].reserved;
    cycle.allocations += streams[i].data ? 1u : 0u;
    cycle.overflowed += (uint64_t)streams[i].overflow;
  }
  cycle.blocks = cycle.capacity;
  cycle.peak = cycle.capacity;

  // Traversal: stepping the records through the iterator, which is what a
  // consumer of this format actually pays. No HTML anywhere near the timed
  // loop -- rendering was the tree era's correctness proof, it costs more than
  // the build does, and the correctness mode already does it once.
  started = now_seconds();
  if (!cycle.failed) {
    for (size_t i = 0; i < count; i++) {
      uint64_t records = 0, checksum = 0;
      if (!stream_traverse(&streams[i], &checksum, &records)) { cycle.failed = 1; break; }
      cycle.nodes += records;
      cycle.strings += streams[i].len;
      cycle.checksum ^= checksum + UINT64_C(0x9e3779b97f4a7c15) + (cycle.checksum << 6) + (cycle.checksum >> 2);
    }
  }
  cycle.traversal = now_seconds() - started;

  // Buffer identity, for the cross-implementation agreement marker. The format
  // is byte-comparable by construction, so this is the whole question; it needs
  // no renderer and no reference tree.
  if (!cycle.failed) {
    for (size_t i = 0; i < count; i++) {
      uint64_t hash = UINT64_C(1469598103934665603);
      for (size_t at = 0; at < streams[i].len; at++) hash = hash * UINT64_C(1099511628211) ^ streams[i].data[at];
      cycle.stream_checksum ^= hash + streams[i].len + UINT64_C(0x9e3779b97f4a7c15) +
                               (cycle.stream_checksum << 6) + (cycle.stream_checksum >> 2);
    }
  }

  started = now_seconds();
  for (size_t i = 0; i < count; i++) stream_free(&streams[i]);
  cycle.destruction = now_seconds() - started;
  free(streams);
  result_sink ^= cycle.checksum ^ cycle.stream_checksum ^ cycle.native_checksum;
  return cycle;
}

// Preflight: the buffer must validate and must be reproducible byte for byte.
static int check_documents(StreamAdapter adapter, Document *documents, size_t count) {
  for (size_t i = 0; i < count; i++) {
    StreamResult first = adapter(documents[i].data, documents[i].len);
    if (mausmark_selected) adapter_mausmark_decommit();
    if (first.error || !stream_validate(&first.stream)) {
      fprintf(stderr, "adapter failed: %s (error=%d)\n", documents[i].path, first.error);
      stream_free(&first.stream);
      return 0;
    }
    StreamResult again = adapter(documents[i].data, documents[i].len);
    if (mausmark_selected) adapter_mausmark_decommit();
    int same = !again.error && again.stream.len == first.stream.len &&
               !memcmp(again.stream.data, first.stream.data, first.stream.len);
    stream_free(&again.stream);
    stream_free(&first.stream);
    if (!same) {
      fprintf(stderr, "nondeterministic stream: %s\n", documents[i].path);
      return 0;
    }
  }
  return 1;
}

// HTML rendered from this implementation's own buffer against the reference,
// plus whether the buffer itself is byte-identical to cmark's. A row can render
// correct HTML and still disagree on representation, and only the second number
// makes a stream-boundary timing row like-for-like.
static int correctness(StreamAdapter adapter, Document *markdown, Document *expected, size_t count,
                       uint64_t *passed, uint64_t *invalid, uint64_t *identical) {
  for (size_t i = 0; i < count; i++) {
    StreamResult result = adapter(markdown[i].data, markdown[i].len);
    if (mausmark_selected) adapter_mausmark_decommit();
    unsigned char *html = NULL;
    size_t html_len = 0;
    if (result.error || !stream_validate(&result.stream)) { *invalid += 1; stream_free(&result.stream); continue; }
    if (!stream_render_html(&result.stream, &html, &html_len)) { *invalid += 1; stream_free(&result.stream); continue; }
    int matches = html_len == expected[i].len && !memcmp(html, expected[i].data, html_len);
    *passed += (uint64_t)matches;
    if (!matches && getenv("MAUSMARK_BENCH_FAILURES")) {
      fprintf(stderr, "mismatch: %s\n  want: %.*s\n  got:  %.*s\n", markdown[i].path,
              (int)(expected[i].len > 200 ? 200 : expected[i].len), expected[i].data,
              (int)(html_len > 200 ? 200 : html_len), html);
    }
    stream_render_free(html);
    if (adapter == stream_from_cmark) {
      *identical += 1;
    } else {
      StreamResult reference = stream_from_cmark(markdown[i].data, markdown[i].len);
      if (!reference.error && reference.stream.len == result.stream.len &&
          !memcmp(reference.stream.data, result.stream.data, result.stream.len)) *identical += 1;
      stream_free(&reference.stream);
    }
    stream_free(&result.stream);
  }
  return 1;
}

static int native_sample(NativeAdapter adapter, Document *documents, size_t count, double target, const char *implementation) {
  long iterations = 1;
  double seconds = 0;
  uint64_t checksum = 0, records = 0;
  size_t payload = 0;
  do {
    seconds = 0;
    for (size_t i = 0; i < count; i++) {
      NativeResult result = adapter(documents[i].data, documents[i].len);
      if (result.error) return 0;
      seconds += result.seconds;
      checksum ^= result.checksum + UINT64_C(0x9e3779b97f4a7c15) + (checksum << 6) + (checksum >> 2);
      records += result.records;
      if (result.payload_bytes > payload) payload = result.payload_bytes;
    }
    if (seconds < 0.05) iterations *= 2;
  } while (seconds < 0.05 && iterations < (1L << 20));
  iterations = seconds > 0 ? (long)(target / seconds) + 1 : 1;
  if (iterations < 1) iterations = 1;
  seconds = 0; checksum = 0; records = 0; payload = 0;
  for (long iteration = 0; iteration < iterations; iteration++) {
    for (size_t i = 0; i < count; i++) {
      NativeResult result = adapter(documents[i].data, documents[i].len);
      if (result.error) return 0;
      seconds += result.seconds;
      checksum ^= result.checksum + UINT64_C(0x9e3779b97f4a7c15) + (checksum << 6) + (checksum >> 2);
      records += result.records;
      if (result.payload_bytes > payload) payload = result.payload_bytes;
    }
  }
  double input = 0;
  for (size_t i = 0; i < count; i++) input += (double)documents[i].len;
  input *= (double)iterations;
  printf("{\"implementation\":\"%s\",\"documents\":%zu,\"bytes\":%.0f,\"iterations\":%ld,", implementation, count, input / iterations, iterations);
  printf("\"seconds\":%.9f,\"mibPerSecond\":%.3f,\"documentsPerSecond\":%.3f,", seconds, input / 1048576.0 / seconds, (double)count * iterations / seconds);
  printf("\"nativeRecords\":%" PRIu64 ",\"nativeChecksum\":\"%016" PRIx64 "\",\"nativePayloadBytes\":%zu}\n", records / (uint64_t)iterations, checksum, payload);
  return 1;
}

int main(int argc, char **argv) {
  if (argc < 4) {
    fprintf(stderr, "usage: %s <cmark|md4c|mausmark> <check|correctness|sample|components|native|dump> <files.txt> [expected-files.txt|target-ms]\n", argv[0]);
    return 2;
  }
  StreamAdapter stream_adapter = NULL;
  int has_phases = 0;
  StreamDiagnosticAdapter stream_diagnostic = NULL;
  if (!strcmp(argv[1], "cmark")) { stream_adapter = stream_from_cmark; stream_diagnostic = stream_from_cmark_diagnostic; has_phases = 1; }
  else if (!strcmp(argv[1], "md4c")) stream_adapter = stream_from_md4c;
  else if (!strcmp(argv[1], "mausmark")) { stream_adapter = stream_from_mausmark; stream_diagnostic = stream_from_mausmark_diagnostic; has_phases = 1; mausmark_selected = 1; }
  else { fprintf(stderr, "unknown implementation: %s\n", argv[1]); return 2; }

  size_t count = 0, bytes = 0, largest = 0;
  Document *documents = load_documents(argv[3], &count, &bytes, &largest);
  if (!documents || !count) { fprintf(stderr, "cannot load corpus list: %s\n", argv[3]); return 1; }
  if (mausmark_selected && !adapter_mausmark_prepare(largest)) {
    fprintf(stderr, "cannot reserve Mausmark arena\n");
    return 1;
  }

  int status = 0;
  if (!strcmp(argv[2], "native")) {
    // cmark is the deliberate exception here: its native representation is a
    // cmark tree, so this row is the only place one is still built.
    NativeAdapter native = mausmark_selected ? adapter_mausmark_native
                         : !strcmp(argv[1], "md4c") ? adapter_md4c_native
                         : adapter_cmark_native;
    double target = argc > 4 ? strtod(argv[4], NULL) / 1000.0 : 0.25;
    if (!native_sample(native, documents, count, target, argv[1])) status = 1;
  } else if (!strcmp(argv[2], "dump")) {
    for (size_t i = 0; i < count; i++) {
      StreamResult result = stream_adapter(documents[i].data, documents[i].len);
      unsigned char *html = NULL;
      size_t html_len = 0;
      if (result.error || !stream_render_html(&result.stream, &html, &html_len)) {
        stream_free(&result.stream);
        status = 1;
        break;
      }
      printf("--- %s ---\n%.*s", documents[i].path, (int)html_len, html);
      stream_render_free(html);
      stream_free(&result.stream);
    }
  } else if (!strcmp(argv[2], "correctness")) {
    if (argc < 5) { status = 2; }
    else {
      size_t expected_count = 0, expected_bytes = 0, expected_largest = 0;
      Document *expected = load_documents(argv[4], &expected_count, &expected_bytes, &expected_largest);
      uint64_t passed = 0, invalid = 0, identical = 0;
      if (!expected || expected_count != count ||
          !correctness(stream_adapter, documents, expected, count, &passed, &invalid, &identical)) status = 1;
      else printf("{\"implementation\":\"%s\",\"passed\":%" PRIu64 ",\"total\":%zu,\"invalid\":%" PRIu64
                  ",\"identical\":%" PRIu64 "}\n", argv[1], passed, count, invalid, identical);
      if (expected) free_documents(expected, expected_count);
    }
  } else if (!strcmp(argv[2], "check")) {
    if (!check_documents(stream_adapter, documents, count)) status = 1;
    else printf("{\"implementation\":\"%s\",\"documents\":%zu,\"bytes\":%zu,\"ok\":true}\n", argv[1], count, bytes);
  } else if (!strcmp(argv[2], "components")) {
    // Its own process invocation, like "native": per-document phase timers and
    // packed-AST validation must not run in the same process as the headline,
    // or the implementations that have a component split would do twice the
    // work per sample and sit in a different thermal envelope than those without.
    double target = argc > 4 ? strtod(argv[4], NULL) / 1000.0 : 0.25;
    Cycle sum = {0};
    long iterations = 0;
    if (has_phases) {
      Cycle warmup;
      StreamPhases phases = {0};
      iterations = 1;
      do {
        phases = (StreamPhases){0};
        warmup = run_cycle(NULL, stream_diagnostic, documents, count, &phases);
        if (warmup.failed) { status = 1; break; }
        if (warmup.build < 0.05) iterations *= 2;
      } while (warmup.build < 0.05 && iterations < (1L << 20));
      if (!status && warmup.build > 0) {
        iterations = (long)(target / warmup.build) + 1;
        if (iterations < 1) iterations = 1;
        for (long iteration = 0; iteration < iterations; iteration++) {
          phases = (StreamPhases){0};
          Cycle cycle = run_cycle(NULL, stream_diagnostic, documents, count, &phases);
          if (cycle.failed) { status = 1; break; }
          sum.instrumented += cycle.build;
          sum.native += cycle.native;
          sum.conversion += cycle.conversion;
          sum.native_records = cycle.native_records;
          sum.native_checksum = cycle.native_checksum;
          sum.native_payload = cycle.native_payload;
          sum.teardown += cycle.teardown;
        }
      }
    }
    if (!status) {
      printf("{\"implementation\":\"%s\",\"iterations\":%ld,\"instrumentedSeconds\":%.9f,", argv[1], iterations, sum.instrumented);
      printf("\"nativeSeconds\":%.9f,\"conversionSeconds\":%.9f,\"nativeRecords\":%" PRIu64 ",", sum.native, sum.conversion, sum.native_records);
      printf("\"nativeChecksum\":\"%016" PRIx64 "\",\"nativePayloadBytes\":%zu,", sum.native_checksum, sum.native_payload);
      printf("\"teardownSeconds\":%.9f}\n", sum.teardown);
    }
  } else if (!strcmp(argv[2], "sample")) {
    double target = argc > 4 ? strtod(argv[4], NULL) / 1000.0 : 0.25;
    long iterations = 1;
    Cycle warmup;
    do {
      warmup = run_cycle(stream_adapter, NULL, documents, count, NULL);
      if (warmup.failed) { status = 1; break; }
      if (warmup.build < 0.05) iterations *= 2;
    } while (warmup.build < 0.05 && iterations < (1L << 20));
    if (!status && warmup.build > 0) {
      iterations = (long)(target / warmup.build) + 1;
      if (iterations < 1) iterations = 1;
      Cycle sum = {0};
      for (long iteration = 0; iteration < iterations; iteration++) {
        Cycle cycle = run_cycle(stream_adapter, NULL, documents, count, NULL);
        if (cycle.failed) { status = 1; break; }
        sum.build += cycle.build;
        sum.cleanup += cycle.cleanup;
        sum.traversal += cycle.traversal;
        sum.destruction += cycle.destruction;
        sum.retained = cycle.retained;
        sum.capacity = cycle.capacity;
        sum.blocks = cycle.blocks;
        if (cycle.peak > sum.peak) sum.peak = cycle.peak;
        sum.allocations = cycle.allocations;
        sum.nodes = cycle.nodes;
        sum.strings = cycle.strings;
        sum.checksum = cycle.checksum;
        sum.stream_checksum = cycle.stream_checksum;
        sum.native_records = cycle.native_records;
        sum.native_checksum = cycle.native_checksum;
        sum.native_payload = cycle.native_payload;
        sum.native_capacity = cycle.native_capacity;
      }
      if (!status && mausmark_selected) {
        double cleanup_started = now_seconds();
        adapter_mausmark_decommit();
        sum.cleanup = now_seconds() - cleanup_started;
      }
      if (!status) {
        double input = (double)bytes * (double)iterations;
        printf("{\"implementation\":\"%s\",\"documents\":%zu,\"bytes\":%zu,\"iterations\":%ld,", argv[1], count, bytes, iterations);
        printf("\"seconds\":%.9f,\"cleanupSeconds\":%.9f,", sum.build, sum.cleanup);
        printf("\"traversalSeconds\":%.9f,\"destructionSeconds\":%.9f,", sum.traversal, sum.destruction);
        printf("\"mibPerSecond\":%.3f,\"documentsPerSecond\":%.3f,", input / 1048576.0 / sum.build, (double)count * iterations / sum.build);
        printf("\"retainedBytes\":%zu,\"capacityBytes\":%zu,\"peakBytes\":%zu,\"blockBytes\":%zu,\"allocations\":%" PRIu64 ",", sum.retained, sum.capacity, sum.peak, sum.blocks, sum.allocations);
        printf("\"nodes\":%" PRIu64 ",\"stringBytes\":%" PRIu64 ",\"checksum\":\"%016" PRIx64 "\",", sum.nodes, sum.strings, sum.checksum);
        printf("\"streamChecksum\":\"%016" PRIx64 "\",\"nativeCapacityBytes\":%zu}\n", sum.stream_checksum, sum.native_capacity);
      }
    }
  } else {
    fprintf(stderr, "unknown mode: %s\n", argv[2]);
    status = 2;
  }
  adapter_mausmark_release();
  free_documents(documents, count);
  return status;
}

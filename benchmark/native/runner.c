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

static void print_misses(const char *key, const size_t *cases, size_t count) {
  printf(",\"%s\":[", key);
  for (size_t i = 0; i < count; i++) printf("%s%zu", i ? "," : "", cases[i]);
  printf("]");
}

// A row can render correct HTML and still disagree on representation.
static int correctness(StreamAdapter adapter, Document *markdown, Document *expected, size_t count,
                       const char *implementation) {
  size_t *html_misses = calloc(count, sizeof(size_t));
  size_t *stream_misses = calloc(count, sizeof(size_t));
  if (!html_misses || !stream_misses) { free(html_misses); free(stream_misses); return 0; }
  size_t html_count = 0, stream_count = 0, invalid = 0;
  for (size_t i = 0; i < count; i++) {
    StreamResult result = adapter(markdown[i].data, markdown[i].len);
    if (mausmark_selected) adapter_mausmark_decommit();
    unsigned char *html = NULL;
    size_t html_len = 0;
    if (result.error || !stream_validate(&result.stream)) { invalid++; stream_free(&result.stream); continue; }
    if (!stream_render_html(&result.stream, &html, &html_len)) { invalid++; stream_free(&result.stream); continue; }
    int matches = html_len == expected[i].len && !memcmp(html, expected[i].data, html_len);
    if (!matches) html_misses[html_count++] = i + 1;
    if (!matches && getenv("MAUSMARK_BENCH_FAILURES")) {
      fprintf(stderr, "mismatch: %s\n  want: %.*s\n  got:  %.*s\n", markdown[i].path,
              (int)(expected[i].len > 200 ? 200 : expected[i].len), expected[i].data,
              (int)(html_len > 200 ? 200 : html_len), html);
    }
    stream_render_free(html);
    if (adapter != stream_from_cmark) {
      StreamResult reference = stream_from_cmark(markdown[i].data, markdown[i].len);
      if (reference.error) {
        fprintf(stderr, "cmark reference failed: %s\n", markdown[i].path);
        stream_free(&reference.stream);
        stream_free(&result.stream);
        free(html_misses);
        free(stream_misses);
        return 0;
      }
      if (reference.stream.len != result.stream.len ||
          memcmp(reference.stream.data, result.stream.data, result.stream.len)) stream_misses[stream_count++] = i + 1;
      stream_free(&reference.stream);
    }
    stream_free(&result.stream);
  }
  printf("{\"implementation\":\"%s\",\"passed\":%zu,\"total\":%zu,\"invalid\":%zu,\"identical\":%zu",
         implementation, count - invalid - html_count, count, invalid, count - invalid - stream_count);
  print_misses("htmlMisses", html_misses, html_count);
  print_misses("streamMisses", stream_misses, stream_count);
  puts("}");
  free(html_misses);
  free(stream_misses);
  return 1;
}

// Warm-up runs whole passes until at least this much timed work, so the CPU
// cluster has ramped to its sustained clock and caches and predictors are warm
// before calibration. One pass of a small corpus takes well under 1 ms.
#define WARM_SECONDS 0.05

static long calibrated_iterations(double warm_seconds, long warm_passes, double target) {
  double per_pass = warm_passes > 0 ? warm_seconds / (double)warm_passes : 0;
  long iterations = per_pass > 0 ? (long)(target / per_pass) + 1 : 1;
  return iterations < 1 ? 1 : iterations;
}

typedef struct { double p10, median, p90, sum; } PassStats;

static int compare_seconds(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

// A process's throughput comes from its median pass, which a one-off
// interruption inside the process cannot move; the mean stays alongside it.
// Sorts `passes` in place.
static PassStats pass_stats(double *passes, long count) {
  PassStats stats = {0};
  for (long i = 0; i < count; i++) stats.sum += passes[i];
  qsort(passes, (size_t)count, sizeof(double), compare_seconds);
  stats.p10 = passes[(long)((double)(count - 1) * 0.1 + 0.5)];
  stats.median = passes[(long)((double)(count - 1) * 0.5 + 0.5)];
  stats.p90 = passes[(long)((double)(count - 1) * 0.9 + 0.5)];
  return stats;
}

static void print_throughput(PassStats stats, double bytes, size_t count, long iterations) {
  printf("\"seconds\":%.9f,\"mibPerSecond\":%.3f,\"meanMiBPerSecond\":%.3f,\"documentsPerSecond\":%.3f,", stats.sum,
         bytes / 1048576.0 / stats.median, bytes * (double)iterations / 1048576.0 / stats.sum, (double)count / stats.median);
  printf("\"passSeconds\":{\"p10\":%.9f,\"median\":%.9f,\"p90\":%.9f},", stats.p10, stats.median, stats.p90);
}

static int native_pass(NativeAdapter adapter, Document *documents, size_t count, double *seconds, uint64_t *checksum,
                       uint64_t *records, size_t *payload) {
  for (size_t i = 0; i < count; i++) {
    NativeResult result = adapter(documents[i].data, documents[i].len);
    if (result.error) return 0;
    *seconds += result.seconds;
    *checksum ^= result.checksum + UINT64_C(0x9e3779b97f4a7c15) + (*checksum << 6) + (*checksum >> 2);
    *records += result.records;
    if (result.payload_bytes > *payload) *payload = result.payload_bytes;
  }
  return 1;
}

static int native_sample(NativeAdapter adapter, Document *documents, size_t count, double target, const char *implementation) {
  uint64_t checksum = 0, records = 0;
  size_t payload = 0;
  double warm = 0;
  long warm_passes = 0;
  while (warm_passes == 0 || warm < WARM_SECONDS) {
    if (!native_pass(adapter, documents, count, &warm, &checksum, &records, &payload)) return 0;
    warm_passes++;
  }
  long iterations = calibrated_iterations(warm, warm_passes, target);
  double *passes = calloc((size_t)iterations, sizeof(double));
  if (!passes) return 0;
  checksum = 0, records = 0, payload = 0;
  for (long iteration = 0; iteration < iterations; iteration++) {
    if (!native_pass(adapter, documents, count, &passes[iteration], &checksum, &records, &payload)) { free(passes); return 0; }
  }
  PassStats stats = pass_stats(passes, iterations);
  free(passes);
  double bytes = 0;
  for (size_t i = 0; i < count; i++) bytes += (double)documents[i].len;
  printf("{\"implementation\":\"%s\",\"documents\":%zu,\"bytes\":%.0f,\"iterations\":%ld,", implementation, count, bytes, iterations);
  print_throughput(stats, bytes, count, iterations);
  printf("\"nativeRecords\":%" PRIu64 ",\"nativeChecksum\":\"%016" PRIx64 "\",\"nativePayloadBytes\":%zu}\n", records / (uint64_t)iterations, checksum, payload);
  return 1;
}

typedef HtmlView (*HtmlAdapter)(const unsigned char *, size_t);

// One timer around the whole batch: per-document clock reads would cost about
// 40 ns each, several percent of a small-document corpus. Each document's HTML
// is consumed by its length, as a writer would hand it on.
static int html_pass(HtmlAdapter adapter, Document *documents, size_t count, double *seconds, uint64_t *output_bytes) {
  double started = now_seconds();
  for (size_t i = 0; i < count; i++) {
    HtmlView view = adapter(documents[i].data, documents[i].len);
    if (view.error) return 0;
    *output_bytes += view.len;
  }
  *seconds += now_seconds() - started;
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
  HtmlAdapter html_adapter = NULL;
  if (!strcmp(argv[1], "cmark")) { stream_adapter = stream_from_cmark; stream_diagnostic = stream_from_cmark_diagnostic; has_phases = 1; html_adapter = adapter_cmark_html; }
  else if (!strcmp(argv[1], "md4c")) { stream_adapter = stream_from_md4c; html_adapter = adapter_md4c_html; }
  else if (!strcmp(argv[1], "mausmark")) { stream_adapter = stream_from_mausmark; stream_diagnostic = stream_from_mausmark_diagnostic; has_phases = 1; mausmark_selected = 1; html_adapter = adapter_mausmark_html; }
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
  } else if (!strcmp(argv[2], "html")) {
    double target = argc > 4 ? strtod(argv[4], NULL) / 1000.0 : 0.25;
    uint64_t output_bytes = 0;
    double warm = 0;
    long warm_passes = 0;
    while (!status && (warm_passes == 0 || warm < WARM_SECONDS)) {
      if (!html_pass(html_adapter, documents, count, &warm, &output_bytes)) status = 1;
      warm_passes++;
    }
    long iterations = calibrated_iterations(warm, warm_passes, target);
    double *passes = status ? NULL : calloc((size_t)iterations, sizeof(double));
    if (!status && !passes) status = 1;
    for (long iteration = 0; !status && iteration < iterations; iteration++) {
      output_bytes = 0;
      if (!html_pass(html_adapter, documents, count, &passes[iteration], &output_bytes)) status = 1;
    }
    if (!status) {
      PassStats stats = pass_stats(passes, iterations);
      printf("{\"implementation\":\"%s\",\"documents\":%zu,\"bytes\":%zu,\"iterations\":%ld,", argv[1], count, bytes, iterations);
      print_throughput(stats, (double)bytes, count, iterations);
      printf("\"htmlBytes\":%" PRIu64 "}\n", output_bytes);
    }
    free(passes);
  } else if (!strcmp(argv[2], "html-dump")) {
    // Length-prefixed records (decimal length, newline, bytes) for the
    // orchestrator's correctness and agreement checks.
    for (size_t i = 0; i < count && !status; i++) {
      HtmlView view = html_adapter(documents[i].data, documents[i].len);
      if (view.error) { fprintf(stderr, "html failed: %s\n", documents[i].path); status = 1; break; }
      printf("%zu\n", view.len);
      fwrite(view.data, 1, view.len, stdout);
    }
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
      if (!expected || expected_count != count ||
          !correctness(stream_adapter, documents, expected, count, argv[1])) status = 1;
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
      StreamPhases phases = {0};
      double warm = 0;
      long warm_passes = 0;
      while (!status && (warm_passes == 0 || warm < WARM_SECONDS)) {
        phases = (StreamPhases){0};
        Cycle warmup = run_cycle(NULL, stream_diagnostic, documents, count, &phases);
        if (warmup.failed) status = 1;
        warm += warmup.build;
        warm_passes++;
      }
      if (!status) {
        iterations = calibrated_iterations(warm, warm_passes, target);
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
    double warm = 0;
    long warm_passes = 0;
    while (!status && (warm_passes == 0 || warm < WARM_SECONDS)) {
      Cycle warmup = run_cycle(stream_adapter, NULL, documents, count, NULL);
      if (warmup.failed) status = 1;
      warm += warmup.build;
      warm_passes++;
    }
    long iterations = calibrated_iterations(warm, warm_passes, target);
    double *passes = status ? NULL : calloc((size_t)iterations, sizeof(double));
    if (!status && !passes) status = 1;
    Cycle sum = {0};
    for (long iteration = 0; !status && iteration < iterations; iteration++) {
      Cycle cycle = run_cycle(stream_adapter, NULL, documents, count, NULL);
      if (cycle.failed) { status = 1; break; }
      passes[iteration] = cycle.build;
      sum.build += cycle.build;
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
      sum.native_capacity = cycle.native_capacity;
    }
    if (!status && mausmark_selected) {
      double cleanup_started = now_seconds();
      adapter_mausmark_decommit();
      sum.cleanup = now_seconds() - cleanup_started;
    }
    if (!status) {
      PassStats stats = pass_stats(passes, iterations);
      printf("{\"implementation\":\"%s\",\"documents\":%zu,\"bytes\":%zu,\"iterations\":%ld,", argv[1], count, bytes, iterations);
      print_throughput(stats, (double)bytes, count, iterations);
      printf("\"cleanupSeconds\":%.9f,\"traversalSeconds\":%.9f,\"destructionSeconds\":%.9f,", sum.cleanup, sum.traversal, sum.destruction);
      printf("\"retainedBytes\":%zu,\"capacityBytes\":%zu,\"peakBytes\":%zu,\"blockBytes\":%zu,\"allocations\":%" PRIu64 ",", sum.retained, sum.capacity, sum.peak, sum.blocks, sum.allocations);
      printf("\"nodes\":%" PRIu64 ",\"stringBytes\":%" PRIu64 ",\"checksum\":\"%016" PRIx64 "\",", sum.nodes, sum.strings, sum.checksum);
      printf("\"streamChecksum\":\"%016" PRIx64 "\",\"nativeCapacityBytes\":%zu}\n", sum.stream_checksum, sum.native_capacity);
    }
    free(passes);
  } else {
    fprintf(stderr, "unknown mode: %s\n", argv[2]);
    status = 2;
  }
  adapter_mausmark_release();
  adapter_cmark_html_release();
  adapter_md4c_html_release();
  free_documents(documents, count);
  return status;
}

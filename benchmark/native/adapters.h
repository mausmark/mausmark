#ifndef MAUSMARK_BENCH_ADAPTERS_H
#define MAUSMARK_BENCH_ADAPTERS_H

#include <stddef.h>
#include <stdint.h>
#include "stream.h"

// The product boundary is the retained flat render stream (stream.h). Every
// parser's own representation -- cmark's linked nodes, Mausmark's packed array,
// MD4C's callbacks, pulldown's events -- is scratch that produces it, and no
// implementation builds a cmark node tree on the way.
typedef struct {
  Stream stream;
  int error;
} StreamResult;

// Layout is mirrored by pulldown/src/main.rs, which calls these writers over
// FFI so the encoding has one implementation. Do not reorder.
typedef StreamResult (*StreamAdapter)(const unsigned char *source, size_t len);

StreamResult stream_from_cmark(const unsigned char *source, size_t len);
StreamResult stream_from_md4c(const unsigned char *source, size_t len);
StreamResult stream_from_mausmark(const unsigned char *source, size_t len);

// Per-phase split for the implementations that have one. Filled by the
// diagnostic producer only: the timers cost real time, so the headline sample
// runs without them and the split comes from its own pass.
typedef struct {
  double native_seconds;      // source -> the parser's own representation
  double conversion_seconds;  // that representation -> stream records
  double teardown_seconds;    // releasing that representation, inside the build
  uint64_t native_records;
  uint64_t native_checksum;
  size_t native_payload_bytes;
  size_t native_capacity_bytes;
} StreamPhases;

StreamResult stream_from_mausmark_diagnostic(const unsigned char *source, size_t len, StreamPhases *phases);
// cmark's split exists to expose one asymmetry: freeing its scratch tree is
// inside its timed build, while Mausmark's counterpart is an arena reset that
// costs nothing. `teardown_seconds` reports it rather than letting the headline
// hide it.
StreamResult stream_from_cmark_diagnostic(const unsigned char *source, size_t len, StreamPhases *phases);

// Native-representation floor: what each parser costs before anything is
// converted. Not a cross-parser ranking -- the representations are not the same
// deliverable. cmark is the deliberate exception: its native representation IS
// a cmark tree, so its row is the only place one is still built.
typedef struct {
  double seconds;
  uint64_t checksum;
  uint64_t records;
  size_t payload_bytes;
  int error;
} NativeResult;

NativeResult adapter_cmark_native(const unsigned char *source, size_t len);
NativeResult adapter_md4c_native(const unsigned char *source, size_t len);
NativeResult adapter_mausmark_native(const unsigned char *source, size_t len);

int adapter_mausmark_prepare(size_t largest_input);
void adapter_mausmark_decommit(void);
void adapter_mausmark_release(void);

#endif

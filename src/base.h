// =============================================================================
// Base Layer: types, memory (arena), sized strings, output sink.
// Header-only; helpers are internal (normally static inline), safe to include
// from multiple unity roots without duplicate symbols or unused-function noise.
// Freestanding-safe: standard integer/size headers and compiler SIMD intrinsics.
// No document, grammar, renderer, or OS dependencies.
// =============================================================================
#ifndef MM_BASE_H
#define MM_BASE_H

#include <stdint.h>
#include <stddef.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

// -----------------------------------------------------------------------------
// Types
// -----------------------------------------------------------------------------
typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   i8;
typedef int16_t  i16;
typedef int32_t  i32;
typedef int64_t  i64;
typedef int32_t  b32;
typedef ptrdiff_t isize;   // signed size: the project's canonical size type
typedef size_t    usize;   // unsigned size: only at libc/sizeof boundaries

// -----------------------------------------------------------------------------
// Macros
// -----------------------------------------------------------------------------
#define countof(a) ((isize)(sizeof(a) / sizeof((a)[0])))
// S("literal") -> String with the literal's compile-time length (no off-by-one).
#define S(s)       ((String){(u8 *)(s), (isize)(sizeof(s) - 1)})

// -----------------------------------------------------------------------------
// Memory
// -----------------------------------------------------------------------------
// Unaligned word load for SWAR scanning: compiles to a single ldur on arm64.
typedef u64 __attribute__((aligned(1), may_alias)) u64u;
static inline u64 load8(const u8 *p) { return *(const u64u *)p; }

// SWAR byte-match: HASZERO(x ^ BCAST(c)) has bit 7 set in every byte of x
// equal to c, and nowhere else (the & ~v term makes it exact for bytes >= 0x80).
#define BCAST(c)   (0x0101010101010101ULL * (u64)(c))
#define HASZERO(v) (((v) - 0x0101010101010101ULL) & ~(v) & 0x8080808080808080ULL)

// Copy/zero via the compiler builtins: one definition, three lowerings —
// inlined stores where the size is provably small, libc's tuned memcpy/memset
// on hosted native builds, and the wasm memory.copy/memory.fill instructions
// under -mbulk-memory (no libc symbol needed there). Callers never overlap
// (arena/input/output are disjoint). memcpy is UB on a NULL source even with
// n == 0 (an empty String carries data == NULL), so guard the zero case.
// (Measured 2026-07-02 vs hand-rolled word loops and inline-short hybrids:
// the plain builtin is flat on dense end-to-end and best on prose.)
static inline void *mem_copy(void *dest, const void *src, isize n) {
    if (n > 0) __builtin_memcpy(dest, src, (usize)n);
    return dest;
}

static inline void mem_zero(void *dest, isize n) {
    if (n > 0) __builtin_memset(dest, 0, (usize)n);
}

// First position >= pos whose bit is set in the 1-bit-per-byte bitmap, or limit
// if none. One ctz per set bit; the block/inline scan fills the maps.
//
// always_inline here and on the parser's small per-line helpers: parse_doc is
// far past clang's inlining budget, so at -O2 these stay calls from it. A PGO
// build inlines them at the hot call sites; forcing the same without a profile
// is the part of PGO's gain a source change can reproduce (2026-09-28).
#if defined(__wasm__) && defined(MAUSMARK_AST_ONLY)
// Share the bitmap loop across the AST module's block and inline scanners.
static __attribute__((noinline))
#else
static inline __attribute__((always_inline))
#endif
isize bits_next(const u64 *bm, isize pos, isize limit) {
    if (pos >= limit) return limit;
    isize start = pos & ~(isize)63;
    u64 m = bm[start >> 6] & (~0ULL << (pos & 63));
    while (!m) {
        start += 64;
        if (start >= limit) return limit;
        m = bm[start >> 6];
    }
    isize r = start + __builtin_ctzll(m);
    return r < limit ? r : limit;
}

// Set bits in [pos, limit), word-at-a-time. On the hot path: emit_text_lines
// sizes a text run's node block with it before cutting the run at each line end
// (and BENCH_STATS counts hopped lines with it too).
static inline isize bits_count(const u64 *bm, isize pos, isize limit) {
    if (pos >= limit) return 0;
    isize w = pos >> 6, lw = (limit - 1) >> 6, c = 0;
    u64 m = bm[w] & (~0ULL << (pos & 63));
    while (w < lw) {
        c += __builtin_popcountll(m);
        m = bm[++w];
    }
    u64 hi = (limit & 63) ? (~0ULL >> (64 - (limit & 63))) : ~0ULL;
    return c + __builtin_popcountll(m & hi);
}

#if defined(__aarch64__)
// 1 bit per byte of v, set iff the byte is nonzero: pack a 16-lane compare
// result to a u64 (low 16 bits used). Shared by the escape and inline scans.
static inline u64 neon_nonzero_mask(uint8x16_t v) {
    uint8x16_t t = vtstq_u8(v, v);
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(t), 4)), 0);
}

// Pack four 16-lane compare results into one 64-byte bitmap word (1 bit per
// byte, lane 0 = bit 0), matching bits_next's layout.
static inline u64 bits64(uint8x16_t v0, uint8x16_t v1, uint8x16_t v2, uint8x16_t v3) {
    static const u8 bitsel[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
    uint8x16_t bm = vld1q_u8(bitsel);
    uint8x16_t t0 = vandq_u8(v0, bm), t1 = vandq_u8(v1, bm);
    uint8x16_t t2 = vandq_u8(v2, bm), t3 = vandq_u8(v3, bm);
    uint8x16_t s0 = vpaddq_u8(t0, t1), s1 = vpaddq_u8(t2, t3);
    s0 = vpaddq_u8(s0, s1);
    s0 = vpaddq_u8(s0, s0);
    return vgetq_lane_u64(vreinterpretq_u64_u8(s0), 0);
}
#elif defined(__wasm_simd128__)
// Pack four 16-lane compare results (0x00/0xFF per byte) into one 64-byte bitmap
// word, 1 bit per byte, lane 0 = bit 0 — identical layout to the NEON bits64
// above, so bits_next consumes either without knowing the platform.
// wasm_i8x16_bitmask extracts the high bit of each lane; the compares produce
// 0xFF/0x00, so the high bit is exactly "matched".
static inline u64 wasm_bits64(v128_t a, v128_t b, v128_t c, v128_t d) {
    // Plain text often has no matches in 64 bytes. Avoid four lane extractions.
    if (!wasm_v128_any_true(wasm_v128_or(wasm_v128_or(a, b), wasm_v128_or(c, d)))) return 0;
    u64 ma = (u16)wasm_i8x16_bitmask(a), mb = (u16)wasm_i8x16_bitmask(b);
    u64 mc = (u16)wasm_i8x16_bitmask(c), md = (u16)wasm_i8x16_bitmask(d);
    return ma | (mb << 16) | (mc << 32) | (md << 48);
}
#endif

// -----------------------------------------------------------------------------
// Sized String
// -----------------------------------------------------------------------------
typedef struct {
    u8 *data;
    isize len;
} String;

static inline b32 str_eq(String a, String b) {
    if (a.len != b.len) return 0;
    for (isize i = 0; i < a.len; i++) {
        if (a.data[i] != b.data[i]) return 0;
    }
    return 1;
}

static inline b32 str_starts_with(String s, String prefix) {
    if (s.len < prefix.len) return 0;
    for (isize i = 0; i < prefix.len; i++) {
        if (s.data[i] != prefix.data[i]) return 0;
    }
    return 1;
}

static inline b32 str_ends_with(String s, String suffix) {
    if (s.len < suffix.len) return 0;
    u8 *tail = s.data + s.len - suffix.len;
    for (isize i = 0; i < suffix.len; i++) {
        if (tail[i] != suffix.data[i]) return 0;
    }
    return 1;
}

static inline isize str_find_char(String s, u8 c) {
    for (isize i = 0; i < s.len; i++) {
        if (s.data[i] == c) return i;
    }
    return -1;
}

static inline String str_slice(String s, isize start, isize len) {
    if (start < 0 || start >= s.len) return (String){0};
    if (len < 0) len = 0;
    if (start + len > s.len) len = s.len - start;
    return (String){s.data + start, len};
}

static inline String str_trim_left(String s) {
    isize i = 0;
    while (i < s.len && (s.data[i] == ' ' || s.data[i] == '\t')) i++;
    return (String){s.data + i, s.len - i};
}

static inline String str_trim_right(String s) {
    isize i = s.len;
    while (i > 0 && (s.data[i-1] == ' ' || s.data[i-1] == '\t')) i--;
    return (String){s.data, i};
}

static inline String str_trim(String s) {
    return str_trim_right(str_trim_left(s));
}

// For the OS boundary only (argv); everything past it carries String.
static inline String str_from_cstr(const char *s) {
    isize n = 0;
    while (s[n]) n++;
    return (String){(u8 *)s, n};
}

// Decimal formatting into caller storage; buf must hold >= 21 bytes
// (sign + 20 digits covers the i64 range). Returns a String over buf.
static inline String str_from_i64(u8 *buf, i64 v) {
    u8 tmp[20];
    isize i = countof(tmp);
    b32 neg = v < 0;
    u64 u = neg ? (u64)-(v + 1) + 1 : (u64)v; // two-step negate: no overflow at i64 min
    do { tmp[--i] = (u8)('0' + u % 10); u /= 10; } while (u);
    isize n = countof(tmp) - i;
    isize off = 0;
    if (neg) buf[off++] = '-';
    mem_copy(buf + off, tmp + i, n);
    return (String){buf, off + n};
}

// -----------------------------------------------------------------------------
// Character classification
// -----------------------------------------------------------------------------
static inline b32 char_is_space(u8 c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}
static inline b32 char_is_digit(u8 c) { return c >= '0' && c <= '9'; }
static inline b32 char_is_alpha(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static inline b32 char_is_alnum(u8 c) { return char_is_alpha(c) || char_is_digit(c); }
static inline u8 ascii_lower(u8 c) { return (c >= 'A' && c <= 'Z') ? (u8)(c + 32) : c; }

static inline b32 str_eq_ascii_ci(String a, String b) {
    if (a.len != b.len) return 0;
    for (isize i = 0; i < a.len; i += 1)
        if (ascii_lower(a.data[i]) != ascii_lower(b.data[i])) return 0;
    return 1;
}

// -----------------------------------------------------------------------------
// Bounded byte search shared by producers and consumers. Return e if absent.
// Callers supply 0 <= i <= e; no reads outside [i, e).
// -----------------------------------------------------------------------------
// Keep ordinary static inlining heuristics; an inline hint grows the WASM parser.
// Some unity roots use base.h without a byte scanner.
static __attribute__((unused)) isize find_any4(const u8 *d, isize i, isize e, u8 c0, u8 c1, u8 c2, u8 c3) {
#if defined(__aarch64__)
    uint8x16_t v0 = vdupq_n_u8(c0), v1 = vdupq_n_u8(c1);
    uint8x16_t v2 = vdupq_n_u8(c2), v3 = vdupq_n_u8(c3);
    for (; i + 16 <= e; i += 16) {
        uint8x16_t x = vld1q_u8(d + i);
        uint8x16_t m = vorrq_u8(vorrq_u8(vceqq_u8(x, v0), vceqq_u8(x, v1)),
                                vorrq_u8(vceqq_u8(x, v2), vceqq_u8(x, v3)));
        u64 bm = neon_nonzero_mask(m);
        if (bm) return i + (__builtin_ctzll(bm) >> 2);
    }
#elif defined(__wasm_simd128__)
    v128_t v0 = wasm_i8x16_splat(c0), v1 = wasm_i8x16_splat(c1);
    v128_t v2 = wasm_i8x16_splat(c2), v3 = wasm_i8x16_splat(c3);
    for (; i + 16 <= e; i += 16) {
        v128_t x = wasm_v128_load(d + i);
        v128_t m = wasm_v128_or(wasm_v128_or(wasm_i8x16_eq(x, v0), wasm_i8x16_eq(x, v1)),
                                wasm_v128_or(wasm_i8x16_eq(x, v2), wasm_i8x16_eq(x, v3)));
        u32 bm = (u32)(u16)wasm_i8x16_bitmask(m);
        if (bm) return i + __builtin_ctz(bm);
    }
#endif
    for (; i < e; i += 1) {
        u8 c = d[i];
        if (c == c0 || c == c1 || c == c2 || c == c3) return i;
    }
    return e;
}

// -----------------------------------------------------------------------------
// Arena (double-ended bump allocator, zero-is-initialization)
// arena_alloc returns zeroed memory, so a zeroed struct is always a valid value.
//
// Two regions grow toward each other out of one caller buffer and meet at
// exhaustion: [base, ptr) from the head via arena_alloc, and [end, base + size)
// from the tail via arena_alloc_tail. Neither side needs its share fixed in
// advance, which is the point — a fixed split has to guess the ratio, and
// guessing wrong wastes real memory on wasm, where linear memory is grown rather
// than reserved. Use the head for the one allocation that must come back as a
// single contiguous array, and the tail for everything else.
// -----------------------------------------------------------------------------
typedef struct Arena {
    u8 *base;
    u8 *ptr;   // head bump: [base, ptr) is allocated
    u8 *end;   // tail bump: [end, base + size) is allocated
    isize size;
    int oom; // sticky: set once any allocation fails, so callers can bail
} Arena;

// Returns NULL if buf cannot hold an aligned Arena header plus any payload.
static inline Arena *arena_init(void *buf, isize size) {
    enum { ARENA_ALIGN = 16 };
    if (!buf || size <= 0) return NULL;
    uintptr_t raw = (uintptr_t)buf;
    isize pad = (isize)(-raw & (uintptr_t)(ARENA_ALIGN - 1));
    // Round the header's size up so base is itself ARENA_ALIGN-aligned: both
    // bump ends align to that boundary, and a tail allocation rounds *down*, so
    // an unaligned base would make the two regions unable to meet exactly.
    isize hdr = ((isize)sizeof(Arena) + (ARENA_ALIGN - 1)) & ~(isize)(ARENA_ALIGN - 1);
    if (size < pad + hdr + ARENA_ALIGN) return NULL;
    Arena *a = (Arena *)((u8 *)buf + pad);
    a->base = (u8 *)a + hdr;
    a->ptr  = a->base;
    a->size = size - pad - hdr;
    a->end  = a->base + a->size;
    a->oom  = 0;
    return a;
}

// Bump without zeroing. The caller must fully initialize the returned bytes
// before any read — the arena reuses dirty memory across resets, so the
// contents are whatever the previous parse left. Use arena_alloc unless you
// overwrite every byte (e.g. a buffer written in full before it is read).
static inline void *arena_alloc_nozero(Arena *a, isize n) {
    if (n < 0) { a->oom = 1; return NULL; }
    // Align the bump pointer so every allocation satisfies max alignment.
    enum { ALIGN = 16 };
    uintptr_t cur = (uintptr_t)a->ptr;
    isize pad = (isize)(-cur & (uintptr_t)(ALIGN - 1));
    isize room = a->end - a->ptr;
    // Check sizes before forming a pointer: even an unused out-of-buffer
    // pointer is undefined behavior, and a huge request can wrap its address.
    if (pad > room || n > room - pad) { a->oom = 1; return NULL; }
    a->ptr += pad;
    void *p = a->ptr;
    a->ptr += n;
#ifdef MM_ARENA_OBSERVE
    MM_ARENA_OBSERVE();
#endif
    return p;
}

static inline void *arena_alloc(Arena *a, isize n) {
    void *p = arena_alloc_nozero(a, n);
    if (p) mem_zero(p, n);
    return p;
}

// Bump down from the tail. Same contract as arena_alloc_nozero otherwise: the
// caller must fully initialize the bytes before any read. Alignment rounds the
// base of the block down, so the returned pointer is 16-byte aligned like the
// head allocator's.
static inline void *arena_alloc_tail_nozero(Arena *a, isize n) {
    if (n < 0) { a->oom = 1; return NULL; }
    enum { ALIGN = 16 };
    if (n > a->end - a->ptr) { a->oom = 1; return NULL; } // no room before the head
    uintptr_t aligned = ((uintptr_t)a->end - (uintptr_t)n) & ~(uintptr_t)(ALIGN - 1);
    if ((u8 *)aligned < a->ptr) { a->oom = 1; return NULL; }
    a->end = (u8 *)aligned;
#ifdef MM_ARENA_OBSERVE
    MM_ARENA_OBSERVE();
#endif
    return a->end;
}

static inline void *arena_alloc_tail(Arena *a, isize n) {
    void *p = arena_alloc_tail_nozero(a, n);
    if (p) mem_zero(p, n);
    return p;
}

// Return a sentinel negative size on overflow; the byte allocators reject it
// and set sticky OOM without moving either bump pointer.
static inline isize arena_size_sum(isize left, isize right) {
    if (left < 0 || right < 0 || left > PTRDIFF_MAX - right) return -1;
    return left + right;
}

static inline isize arena_array_size(isize count, isize item_size) {
    if (count < 0 || item_size < 0 || (item_size && count > PTRDIFF_MAX / item_size)) return -1;
    return count * item_size;
}

static inline void *arena_alloc_array_nozero(Arena *a, isize count, isize item_size) {
    return arena_alloc_nozero(a, arena_array_size(count, item_size));
}

static inline void *arena_alloc_tail_array_nozero(Arena *a, isize count, isize item_size) {
    return arena_alloc_tail_nozero(a, arena_array_size(count, item_size));
}

// -----------------------------------------------------------------------------
// Bench-only event counters (-DBENCH_STATS, set by build.sh bench --stats): plain
// u64 adds at a few hot sites, compiled out otherwise. Read/reset by bench.c.
// -----------------------------------------------------------------------------
#ifdef BENCH_STATS
static struct {
    u64 inline_single, inline_zero_copy, inline_copied; // single segment / multi-segment zero-copy / arena copy
    u64 inline_copied_bytes, inline_tokens;   // bytes copied / tokens emitted
    u64 code_spans, code_inner_tokens;
    u64 inline_plain, inline_plain_bytes;     // token-free leaves / source bytes
    u64 text_runs, text_single, text_no_cut, text_one_cut, text_many_cuts;
    u64 text_cuts, text_cut_bytes, text_first_repeat; // batched zero-copy text runs
    u64 link_labels, link_plain, link_plain_bytes; // labels visited / one-token labels / bytes
    u64 hop_tries, hop_hits, hop_lines;   // stop-map hop: attempts / advances / lines swallowed
    u64 hop_loop_lines;                   // paragraph lines the per-line loop handled instead
    u64 quote_hop_lines;                  // quoted continuation lines taken without dispatch
    u64 esc_calls, esc_bitmap, esc_short, esc_bytes; // html_escape: total / bitmap path / len<16 / bytes in
    u64 esc_cand, esc_real, esc_fp_quote, esc_fp_entity; // candidates examined / escaped / '"' in text / kept entity
    u64 buf_writes, buf_bytes;          // buf_write calls / bytes appended
    u64 entity_checks;                  // entity_len calls
} g_bstat;
#define BSTAT(f, v) ((void)(g_bstat.f += (u64)(v)))
#else
#define BSTAT(f, v) ((void)0)
#endif

// -----------------------------------------------------------------------------
// Output sink: append-only byte buffer over caller-provided storage.
// Writes past capacity are dropped and reported (b32 return).
// -----------------------------------------------------------------------------
typedef struct {
    u8 *data;
    isize len;
    isize cap;
    b32 overflow; // sticky: set once any write is dropped (buffer too small)
} Buf;

static inline Buf buf_make(void *storage, isize cap) {
    return (Buf){(u8 *)storage, 0, cap, 0};
}

static inline b32 buf_write(Buf *b, String s) {
    BSTAT(buf_writes, 1); BSTAT(buf_bytes, s.len);
    if (b->len + s.len > b->cap) { b->overflow = 1; return 0; }
    mem_copy(b->data + b->len, s.data, s.len);
    b->len += s.len;
    return 1;
}

static inline b32 buf_byte(Buf *b, u8 c) {
    BSTAT(buf_writes, 1); BSTAT(buf_bytes, 1); // same accounting as buf_write
    if (b->len + 1 > b->cap) { b->overflow = 1; return 0; }
    b->data[b->len++] = c;
    return 1;
}

#endif // MM_BASE_H

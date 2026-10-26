// Diagnostic replay, NOT a parser throughput benchmark. Buffers contain local
// source excerpts; never redistribute traces. Barriers prevent repeated-batch
// hoisting; there is no per-operation indirect call or timer.
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#if !defined(__wasm__)
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#endif
typedef struct {
    u32 before, after, span, marker, align, cm, length, doc;
    u8 bytes[96];
} Replay;
_Static_assert(sizeof(Replay) == 128, "trace wire stride");
static Replay replay[65536] __attribute__((aligned(32)));
static __attribute__((always_inline)) inline u32 op_class(const Replay *e, int variant) {
    u32 p = e->before, n = e->after;
    b32 ps, ns, pp, np;
    if (!variant) {
        ns = n == 0 || cm_flank_space(n); ps = p == 0 || cm_flank_space(p);
        np = !ns && cm_flank_punct(n); pp = !ps && cm_flank_punct(p);
    } else if (variant <= 3) {
#define BITS(C) (variant == 1 ? exp_range((u8)(C)) : variant == 2 ? exp_bitset((u8)(C)) : exp_lut[C])
        ns = n < 128 ? (BITS(n) & 2) != 0 : cm_flank_space(n);
        ps = p < 128 ? (BITS(p) & 2) != 0 : cm_flank_space(p);
        np = !ns && (n < 128 ? (BITS(n) & 4) != 0 : cm_flank_punct(n));
        pp = !ps && (p < 128 ? (BITS(p) & 4) != 0 : cm_flank_punct(p));
#undef BITS
    } else {
        u8 pb = p < 128 ? (variant == 4 ? exp_range((u8)p) : variant == 5 ? exp_bitset((u8)p) : exp_lut[p]) : 0;
        u8 nb = n < 128 ? (variant == 4 ? exp_range((u8)n) : variant == 5 ? exp_bitset((u8)n) : exp_lut[n]) : 0;
        ps = p < 128 ? (pb & 2) != 0 : cm_flank_space(p);
        ns = n < 128 ? (nb & 2) != 0 : cm_flank_space(n);
        pp = !ps && (p < 128 ? (pb & 4) != 0 : cm_flank_punct(p));
        np = !ns && (n < 128 ? (nb & 4) != 0 : cm_flank_punct(n));
    }
    return (u32)(ps | (ns << 1) | (pp << 2) | (np << 3));
}
static inline isize op_run_peel1(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p + 1;
    if (j == hi || d[j] != c) return j;
    ++j;
    while (j < hi && d[j] == c) ++j;
    return j;
}
static __attribute__((noinline)) isize op_run_cold(const u8 *d, isize p, isize hi, u8 c) {
    return exp_run_wide(d,p,hi,c);
}
static inline isize op_run_hybrid_cold(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p+1;
    if (j == hi || d[j] != c) return j;
    ++j;
    if (j == hi || d[j] != c) return j;
    return op_run_cold(d,j,hi,c);
}
static __attribute__((always_inline)) inline u32 op_flank(const Replay *e, int variant) {
    u32 bits = e->bytes[95];
    b32 ps = (bits & 1) != 0, ns = (bits & 2) != 0;
    b32 pp = (bits & 4) != 0, np = (bits & 8) != 0;
    if (variant) {
        u32 pc = variant == 1 ? (ps ? 1u : pp ? 2u : 0u) : (u32)(ps + pp * 2);
        u32 nc = variant == 1 ? (ns ? 1u : np ? 2u : 0u) : (u32)(ns + np * 2);
        return exp_pair[(e->marker == '_' ? 9 : 0) + pc * 3 + nc];
    }
    b32 left = !ns && (!np || ps || pp), right = !ps && (!pp || ns || np);
    b32 op = left, cl = right;
    if (e->marker == '_') { op = left && (!right || pp); cl = right && (!left || np); }
    return (u32)(op | (cl << 1));
}
static __attribute__((always_inline)) inline u32 op_legacy(const Replay *e, int variant) {
    u8 p = (u8)e->before, n = (u8)e->after;
    b32 op, cl, wo, wc;
    if (!variant) {
        op = n != 0 && !char_is_space(n); cl = p != 0 && !char_is_space(p);
        wo = op && is_word_char(p); wc = cl && is_word_char(n);
    } else {
        u8 pb = exp_lut[p], nb = exp_lut[n];
        op = !(nb & 1); cl = !(pb & 1);
        wo = variant == 1 ? op && (pb & 8) : op & (pb >> 3);
        wc = variant == 1 ? cl && (nb & 8) : cl & (nb >> 3);
    }
    return (u32)(op | (cl << 1) | (wo << 4) | (wc << 5));
}
#define LOOP(EXPR) do { for (u32 r = 0; r < repetitions; ++r) { \
    __asm__ __volatile__("" ::: "memory"); \
    for (u32 i = 0; i < count; ++i) { const Replay *e = replay + i; sum += (u32)(EXPR); } \
    } } while (0)
#define RUN(FN) (FN(e->bytes, e->align, e->align + e->span, (u8)e->marker) - e->align)
__attribute__((noinline, used)) u32 ops_kernel(u32 which, u32 count, u32 repetitions) {
    u32 sum = 0;
    switch (which) {
        case 0: LOOP(e->marker); break;
        case 1: LOOP(op_class(e, 0)); break;
        case 2: LOOP(op_class(e, 1)); break;
        case 3: LOOP(op_class(e, 2)); break;
        case 4: LOOP(op_class(e, 3)); break;
        case 5: LOOP(op_flank(e, 0)); break;
        case 6: LOOP(op_flank(e, 1)); break;
        case 7: LOOP(op_flank(e, 2)); break;
        case 8: LOOP(op_legacy(e, 0)); break;
        case 9: LOOP(op_legacy(e, 1)); break;
        case 10: LOOP(op_legacy(e, 2)); break;
        case 11: LOOP(RUN(exp_run_scalar)); break;
        case 12: LOOP(RUN(exp_run_short)); break;
        case 13: LOOP(RUN(exp_run_wide)); break;
        case 14: LOOP(RUN(exp_run_hybrid)); break;
        case 15: LOOP(RUN(op_run_peel1)); break;
        case 16: LOOP(op_class(e, 4)); break;
        case 17: LOOP(op_class(e, 5)); break;
        case 18: LOOP(op_class(e, 6)); break;
        case 19: LOOP(RUN(op_run_hybrid_cold)); break;
        default: __builtin_trap();
    }
    return sum;
}
__attribute__((used)) u32 ops_verify(u32 count) {
    assert(count <= countof(replay));
    for (u32 i = 0; i < count; ++i) {
        Replay *e = replay + i;
        assert(e->align < 32 && e->span <= 64 && e->span > 0);
        e->bytes[95] = (u8)op_class(e, 0);
        for (int v = 1; v <= 6; ++v) assert(op_class(e, v) == op_class(e, 0));
        assert(op_flank(e, 1) == op_flank(e, 0));
        assert(op_flank(e, 2) == op_flank(e, 0));
        if (!e->cm) { assert(op_legacy(e, 1) == op_legacy(e, 0)); assert(op_legacy(e, 2) == op_legacy(e, 0)); }
        assert((u32)RUN(exp_run_scalar) == e->length);
        assert(RUN(exp_run_short) == RUN(exp_run_scalar));
        assert(RUN(exp_run_wide) == RUN(exp_run_scalar));
        assert(RUN(exp_run_hybrid) == RUN(exp_run_scalar));
        assert(RUN(op_run_peel1) == RUN(exp_run_scalar));
        assert(RUN(op_run_hybrid_cold) == RUN(exp_run_scalar));
    }
    return count;
}
__attribute__((used)) usize ops_buffer(void) { return (usize)replay; }
#if !defined(__wasm__)
static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}
static volatile u32 sink;
int main(int argc, char **argv) {
    if (argc != 5) return 2;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 3;
    size_t n = fread(replay, sizeof(Replay), countof(replay), f);
    assert(!ferror(f) && fgetc(f) == EOF && n > 0); fclose(f);
    ops_verify((u32)n);
    u32 which = (u32)atoi(argv[2]), repetitions = (u32)atoi(argv[3]);
    int samples = atoi(argv[4]);
    sink = ops_kernel(which, (u32)n, repetitions);
    printf("{\"count\":%zu,\"samples\":[", n);
    for (int s = 0; s < samples; ++s) {
        double start = now_ns(); sink = ops_kernel(which, (u32)n, repetitions);
        double elapsed = now_ns() - start;
        printf("%s%.8f", s ? "," : "", elapsed / ((double)n * repetitions));
    }
    printf("],\"sink\":%u}\n", sink); return 0;
}
#endif

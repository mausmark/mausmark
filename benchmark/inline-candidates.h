// Experiment-only helpers. Not included by shipping sources.
static inline u8 exp_range(u8 c) {
    b32 punct = (u32)c - 33 <= 14 || (u32)c - 58 <= 6 ||
                (u32)c - 91 <= 5 || (u32)c - 123 <= 3;
    b32 mdsp = c == 0 || c == 32 || (u32)c - 9 <= 4;
    b32 cmsp = c == 0 || c == 32 || c == 9 || c == 10 || c == 12 || c == 13;
    return (u8)(mdsp | (cmsp << 1) | (punct << 2) |
                ((c != 0 && c < 128 && !mdsp && !punct) << 3));
}

static inline u8 exp_bitset(u8 c) {
    // Shifts are masked even on rejected high bytes: no shift-width UB.
    u64 low = 0x0000000100003e01ULL;
    b32 mdsp = c < 64 && ((low >> (c & 63)) & 1);
    b32 cmsp = c < 64 && (((low & ~(1ULL << 11)) >> (c & 63)) & 1);
    u64 p0 = 0xfc00fffe00000000ULL, p1 = 0x78000001f8000001ULL;
    b32 punct = c < 128 && (((c < 64 ? p0 : p1) >> (c & 63)) & 1);
    return (u8)(mdsp | (cmsp << 1) | (punct << 2) |
                ((c != 0 && c < 128 && !mdsp && !punct) << 3));
}

static inline isize exp_run_scalar(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p + 1;
    while (j < hi && d[j] == c) ++j;
    return j;
}
static inline isize exp_run_short(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p + 1;
    if (j == hi || d[j] != c) return j;
    ++j;
    if (j == hi || d[j] != c) return j;
    ++j;
    while (j < hi && d[j] == c) ++j;
    return j;
}
static inline isize exp_run_wide(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p + 1;
    u64 repeated = BCAST(c);
    while (hi - j >= 8) {
        u64 v;
        mem_copy(&v, d + j, 8);
        if (v != repeated) break;
        j += 8;
    }
    while (j < hi && d[j] == c) ++j;
    return j;
}
static inline isize exp_run_hybrid(const u8 *d, isize p, isize hi, u8 c) {
    isize j = p + 1;
    if (j == hi || d[j] != c) return j;
    ++j;
    if (j == hi || d[j] != c) return j;
    // Only runs already known to be >=3 bytes pay a word-load setup.
    return exp_run_wide(d, j, hi, c);
}

// HASZERO is an existence predicate, not an exact all-lane mask: subtraction
// borrows into adjacent 0x01 bytes. This additive form gives exact zero lanes.
// Kept for adversarial verification, not needed by the equal-whole-word loop.
static inline u64 exp_exact_zero(u64 v) {
    return ~(((v & 0x7f7f7f7f7f7f7f7fULL) + 0x7f7f7f7f7f7f7f7fULL) |
             v | 0x7f7f7f7f7f7f7f7fULL) & 0x8080808080808080ULL;
}

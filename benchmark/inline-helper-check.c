// Compile against the generated 'helpers' snapshot; ASan/UBSan and guard pages.
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"

static void check_run(const u8 *d, isize p, isize hi, u8 c) {
    isize want = exp_run_scalar(d, p, hi, c);
    assert(exp_run_short(d, p, hi, c) == want);
    assert(exp_run_wide(d, p, hi, c) == want);
    assert(exp_run_hybrid(d, p, hi, c) == want);
#ifdef EXP_HAS_PEEL1
    assert(exp_run_peel1(d, p, hi, c) == want);
#endif
}
static void check_mask(u64 v) {
    u64 want = 0;
    for (int k = 0; k < 8; ++k) if (((v >> (k * 8)) & 255) == 0) want |= 0x80ULL << (k * 8);
    assert(exp_exact_zero(v) == want);
    assert((HASZERO(v) != 0) == (want != 0)); // existence only, not lane equality
}
int main(void) {
    for (int c = 0; c < 256; ++c) {
        u8 b = (u8)c;
        u8 want = (u8)((c == 0 || char_is_space(b)) |
            ((c == 0 || (c < 128 && cm_flank_space((u32)c))) << 1) |
            (is_ascii_punct(b) << 2) | (is_word_char(b) << 3));
        assert(exp_range(b) == want);
        assert(exp_bitset(b) == want);
        assert(exp_lut[c] == want);
    }
    for (int underscore = 0; underscore < 2; ++underscore)
        for (int p = 0; p < 128; ++p) for (int n = 0; n < 128; ++n) {
            int ps = p == 0 || cm_flank_space((u32)p), ns = n == 0 || cm_flank_space((u32)n);
            int pp = !ps && cm_flank_punct((u32)p), np = !ns && cm_flank_punct((u32)n);
            int left = !ns && (!np || ps || pp), right = !ps && (!pp || ns || np);
            int op = left && (!underscore || !right || pp), cl = right && (!underscore || !left || np);
            int pc = ps ? 1 : pp ? 2 : 0, nc = ns ? 1 : np ? 2 : 0;
            assert(exp_pair[underscore * 9 + pc * 3 + nc] == (op | (cl << 1)));
            // Legacy's shared-bit alternative must keep distinct word semantics.
            assert(!(exp_lut[n] & 1) == (n != 0 && !char_is_space((u8)n)));
            assert(!!(exp_lut[p] & 8) == !!is_word_char((u8)p));
            for (int cm = 0; cm < 2; ++cm) {
                u8 bytes[] = {(u8)p, underscore ? '_' : '*', (u8)n};
                Token tokens[4] = {0};
                u64 sp[] = {2};
                isize count = scan_inline((String){bytes, 3}, 1, 1, sp, tokens, 0, 0,
                                          IM_EMPH, cm ? &g_cm_rules : &g_md_rules, 0);
                int mo = n != 0 && !char_is_space((u8)n), mc = p != 0 && !char_is_space((u8)p);
                int eo = cm ? op : mo, ec = cm ? cl : mc;
                int flags = (eo ? TOKF_CAN_OPEN : 0) | (ec ? TOKF_CAN_CLOSE : 0) |
                    (!cm && mo && is_word_char((u8)p) ? TOKF_WORD_OPEN : 0) |
                    (!cm && mc && is_word_char((u8)n) ? TOKF_WORD_CLOSE : 0);
                assert(count == 1);
                assert(tokens[0].kind == (eo || ec ? TOK_EMPH : TOK_TEXT));
                assert(tokens[0].flags == (eo || ec ? flags : 0));
            }
        }
    const u8 markers[] = {'*', '_', '`'};
    for (int m = 0; m < 3; ++m) for (isize align = 0; align < 32; ++align)
        for (isize len = 1; len <= 128; ++len) {
            // Exact malloc bounds make speculative loads past hi visible to ASan.
            u8 *d = malloc((size_t)(align + len));
            assert(d);
            for (isize run = 1; run <= len; ++run) {
                for (isize i = 0; i < len; ++i) d[align+i] = i < run ? markers[m] : (u8)(i & 255);
                if (run < len) d[align+run] = (u8)(markers[m] ^ 1);
                check_run(d, align, align + len, markers[m]);
            }
            free(d);
        }
    long page = sysconf(_SC_PAGESIZE);
    u8 *map = mmap(NULL, (size_t)page * 3, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(map != MAP_FAILED);
    assert(mprotect(map + page, (size_t)page, PROT_READ | PROT_WRITE) == 0);
    for (int m = 0; m < 3; ++m) for (isize n = 1; n <= 256; ++n) {
        u8 *ends[] = {map + page, map + page * 2 - n};
        for (int side = 0; side < 2; ++side) {
            u8 *d = ends[side];
            for (isize k = 1; k <= n; ++k) {
                for (isize i = 0; i < n; ++i) d[i] = i < k ? markers[m] : (u8)0xff;
                check_run(d, 0, n, markers[m]);
            }
        }
    }
    assert(munmap(map, (size_t)page * 3) == 0);
    // All adjacent byte pairs at every lane: includes 00/01 borrow chains and
    // 7f/80/ff carry/high-bit cases. Plus deterministic mixed 64-bit words.
    for (int lane = 0; lane < 7; ++lane) for (u64 pair = 0; pair < 65536; ++pair)
        check_mask((0x0101010101010101ULL & ~(0xffffULL << (lane * 8))) | (pair << (lane * 8)));
    assert(HASZERO(0x0101010101010100ULL) != exp_exact_zero(0x0101010101010100ULL));
    u64 random = 1;
    for (int i = 0; i < 100000; ++i) { random ^= random << 13; random ^= random >> 7; random ^= random << 17; check_mask(random); }
    puts("256 byte classifiers, ASCII flank pairs, run bounds/alignment/guard pages, exact/existence masks: PASS");
    return 0;
}

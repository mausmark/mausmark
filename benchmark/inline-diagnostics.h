// Diagnostic snapshot only: counters are forbidden in timing artifacts.
#include <stdio.h>
#include <stdlib.h>
static unsigned long long exp_runs[3][65][5][5];
static unsigned long long exp_run_bytes[3], exp_run_max[3];
static unsigned long long exp_angles[2][4][65][3];
static unsigned long long exp_rejects[2][512][65];
static unsigned long long exp_scans[2][65][3];
static unsigned long long exp_scan_bytes[2], exp_scan_prefix8[2], exp_scan_prefix16[2];
static isize exp_diag_find(const u8 *d, isize i, isize e, u8 c0, u8 c1, u8 c2, u8 c3, int cm) {
    isize result = find_any4(d, i, e, c0, c1, c2, c3);
    isize distance = result - i;
    int eligibility = e - i >= 16 ? 2 : e - i >= 8 ? 1 : 0;
    exp_scans[cm][distance < 64 ? distance : 64][eligibility]++;
    exp_scan_bytes[cm] += (unsigned long long)(distance + (result < e));
    exp_scan_prefix8[cm] += distance >= 8;
    exp_scan_prefix16[cm] += distance >= 16;
    return result;
}
static int exp_neighbor(u8 c) {
    if (!c) return 0; // NUL and missing neighbor retain baseline equivalence
    if (c >= 128) return 4;
    if (char_is_space(c)) return 1;
    if ((c >= 33 && c <= 47) || (c >= 58 && c <= 64) ||
        (c >= 91 && c <= 96) || (c >= 123 && c <= 126)) return 2;
    return 3;
}
static void exp_diag_run(u8 ch, isize length, u8 before, u8 after) {
    int m = ch == '*' ? 0 : ch == '_' ? 1 : 2;
    exp_runs[m][length < 64 ? length : 64][exp_neighbor(before)][exp_neighbor(after)]++;
    exp_run_bytes[m] += (unsigned long long)length;
    if ((unsigned long long)length > exp_run_max[m]) exp_run_max[m] = (unsigned long long)length;
}
static isize exp_diag_angle(isize result, isize start, isize limit,
                            isize position, int site, int cm, u8 kind) {
    // Success length is consumed bytes; rejection position is the grammar's
    // rejecting cursor, NOT the speculative autolink pre-scan's read volume.
    isize length = result > 0 ? result : position - start;
    if (length < 0) length = 0;
    int outcome = result > 0 ? (kind == TOK_AUTOLINK ? 0 : 1) : result == 0 ? 2 : 3;
    int eligibility = limit - start >= 16 ? 2 : limit - start >= 8 ? 1 : 0;
    exp_angles[cm][outcome][length < 64 ? length : 64][eligibility]++;
    if (result <= 0) exp_rejects[cm][site % 512][length < 64 ? length : 64]++;
    return result;
}
static void exp_diag_dump(void) {
    for (int m = 0; m < 3; ++m) {
        fprintf(stderr, "total,%d,%llu,%llu\n", m, exp_run_bytes[m], exp_run_max[m]);
        for (int n = 0; n <= 64; ++n) for (int p = 0; p < 5; ++p) for (int q = 0; q < 5; ++q)
            if (exp_runs[m][n][p][q]) fprintf(stderr, "run,%d,%d,%d,%d,%llu\n", m,n,p,q,exp_runs[m][n][p][q]);
    }
    for (int cm = 0; cm < 2; ++cm) for (int o = 0; o < 4; ++o)
        for (int n = 0; n <= 64; ++n) for (int e = 0; e < 3; ++e)
            if (exp_angles[cm][o][n][e]) fprintf(stderr, "angle,%d,%d,%d,%d,%llu\n", cm,o,n,e,exp_angles[cm][o][n][e]);
    for (int cm = 0; cm < 2; ++cm) for (int s = 0; s < 512; ++s) for (int n = 0; n <= 64; ++n)
        if (exp_rejects[cm][s][n]) fprintf(stderr, "reject-site,%d,%d,%d,%llu\n",cm,s,n,exp_rejects[cm][s][n]);
    for (int cm = 0; cm < 2; ++cm) {
        fprintf(stderr, "scan-total,%d,%llu,%llu,%llu\n", cm, exp_scan_bytes[cm], exp_scan_prefix8[cm], exp_scan_prefix16[cm]);
        for (int n = 0; n <= 64; ++n) for (int e = 0; e < 3; ++e)
            if (exp_scans[cm][n][e]) fprintf(stderr, "scan,%d,%d,%d,%llu\n",cm,n,e,exp_scans[cm][n][e]);
    }
}

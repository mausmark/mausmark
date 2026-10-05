// Hosted test probe; production classification stays freestanding.
#include <stdio.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int b32;
static inline b32 is_ascii_punct(u8 c) {
    return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) ||
           (c >= 91 && c <= 96) || (c >= 123 && c <= 126);
}
#ifndef MM_UNICODE_HEADER
#define MM_UNICODE_HEADER "unicode_classification.inc"
#endif
#include MM_UNICODE_HEADER

int main(void) {
    if (cm_flank_space(0x110000) || cm_flank_punct(0x110000) ||
        cm_flank_space(UINT32_MAX) || cm_flank_punct(UINT32_MAX)) return 1;
    for (u32 cp = 0; cp < 0x110000; cp++) {
        if (putchar(cm_flank_space(cp) ? 1 : cm_flank_punct(cp) ? 2 : 0) == EOF) return 1;
    }
    return fflush(stdout) == 0 ? 0 : 1;
}

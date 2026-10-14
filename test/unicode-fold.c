#include <stdint.h>
#include <stdio.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;
typedef intptr_t isize;
#include "../src/unicode_fold.inc"

int main(void) {
    // Fixed-width records: scalar result followed by expansion bytes (or zero).
    for (u32 cp = 0; cp <= 0x10FFFF; cp += 1) {
        u32 scalar = unicode_fold_scalar(cp);
        isize len = 0;
        const u8 *expansion = unicode_fold_expansion(cp, &len);
        u8 record[12] = {(u8)scalar, (u8)(scalar >> 8), (u8)(scalar >> 16), (u8)len};
        if (len > 8) return 1;
        for (isize i = 0; i < len; i += 1) record[4 + i] = expansion[i];
        if (fwrite(record, sizeof(record), 1, stdout) != 1) return 1;
    }
    return 0;
}

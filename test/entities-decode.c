#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#include "render.c"
#include <stdio.h>
#include <string.h>

int main(void) {
    char line[128];
    while (fgets(line, sizeof(line), stdin)) {
        isize len = (isize)strlen(line);
        if (len && line[len - 1] == '\n') len -= 1;
        String replacement = {0};
        u8 numeric[4], record[16] = {0};
        isize consumed = cm_entity_decode((String){(u8 *)line, len}, 0, &replacement, numeric);
        if (replacement.len > 8 || consumed > 255) return 1;
        record[0] = (u8)consumed;
        record[1] = (u8)replacement.len;
        for (isize i = 0; i < replacement.len; i += 1) record[2 + i] = replacement.data[i];
        if (fwrite(record, sizeof(record), 1, stdout) != 1) return 1;
    }
    return ferror(stdin) ? 1 : 0;
}

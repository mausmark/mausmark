#include <assert.h>
#include <string.h>
#include "mausmark_bridge.h"

int main(void) {
    const uint8_t input[] = "# Heading\n\nA &amp; B\n\n3. list\n\n<hr>\n";
    MB_Document *doc = mb_create(input, sizeof(input) - 1);
    assert(doc);
    int seen = 0;
    for (size_t i = 0; i < mb_count(doc); i++) {
        int type = mb_type(doc, i);
        if (type != MB_PARAGRAPH && type != MB_LIST && type != MB_HTML_BLOCK &&
            type != MB_HEADING && type != MB_TEXT) continue;
        size_t next = 0;
        char *one = mb_text(doc, i, 0, 1);
        char *run = mb_text_run(doc, i, mb_count(doc), 1, 1, MB_LINES_LITERAL, &next);
        assert(one && run && !strcmp(one, run) && next == i + 1);
        seen |= 1 << type;
        mb_free(one);
        mb_free(run);
    }
    assert(seen == ((1 << MB_HEADING) | (1 << MB_PARAGRAPH) | (1 << MB_LIST) |
                    (1 << MB_HTML_BLOCK) | (1 << MB_TEXT)));
    mb_destroy(doc);
    return 0;
}

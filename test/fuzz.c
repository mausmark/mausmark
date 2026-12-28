// Build one libFuzzer entry point at a time; see DEVELOPING.md.
#define assert(c) do { if (!(c)) __builtin_trap(); } while (0)
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"
#if defined(FUZZ_HTML)
#include "render.c"
#elif defined(FUZZ_FMT)
#include "formatter.c"
#elif !defined(FUZZ_DUMP) && !defined(FUZZ_PARSE)
#error "Select FUZZ_PARSE, FUZZ_HTML, FUZZ_FMT or FUZZ_DUMP"
#endif

static u64 arena[1 << 20];
#if !defined(FUZZ_PARSE)
static char output[1 << 20];
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536) return -1;
    String input = {(u8 *)data, (isize)size};
    for (unsigned mode = 0; mode < 16; ++mode) {
        MmDoc *doc = mm_parse(input, arena, sizeof arena, (MmParseMode)mode);
        if (!doc) continue; // Fixed arena may be exhausted.
#if defined(FUZZ_PARSE)
        assert(doc->node_count > 0 && doc->nodes[0].type == MM_NODE_DOC);
        assert(doc->nodes[0].skip == doc->node_count);
        for (isize i = 0; i < doc->node_count; ++i) {
            const MmNode *node = &doc->nodes[i];
            assert(node->type <= MM_NODE_TYPE_MAX);
            assert(node->skip > i && node->skip <= doc->node_count);
            if (mm_has_block_range(node->type))
                assert(node->text_off <= node->block_end && node->block_end <= size);
            MmSlice s = mm_node_payload(node);
            assert(s.off <= size && s.len <= size - s.off);
        }
#elif defined(FUZZ_HTML)
        for (unsigned html = 0; html < 4; ++html) {
            isize n = mm_render_html(doc, output, sizeof output, (MmHtmlMode)html);
            assert(n >= -1 && n <= countof(output));
        }
#elif defined(FUZZ_FMT)
        isize n = mm_render_fmt(doc, output, sizeof output);
        assert(n >= -1 && n <= countof(output));
#elif defined(FUZZ_DUMP)
        isize n = mm_ast_dump(doc, output, sizeof output);
        assert(n >= -1 && n <= countof(output));
#endif
    }
    return 0;
}

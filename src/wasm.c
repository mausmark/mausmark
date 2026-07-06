// =============================================================================
// WASM os-layer — unity build root for the browser, sibling to os.c.
//
// Like os.c, this includes the feature layer (lexer/parser/render) and is the only place
// allowed to make platform decisions. There is no mmap here: linear memory IS
// the heap. Memory layout is owned by the JS caller, which reads __heap_base to
// find the end of static data, grows the WebAssembly.Memory as needed, and lays
// out input / output / arena buffers above it. The core stays freestanding;
// this layer only carves buffers and calls md_parse + md_render_html.
// =============================================================================

#include "base.h"

#include "lexer.c"
#include "parser.h"
#include "parser.c"
#include "render.c"

// Parse markdown and flatten it to SoA columns for the JS DOM builder. This is
// the only export: the browser renders from the columns in JS, so the wasm-side
// renderers (md_render_html / md_render_tgmd) are unreferenced and wasm-ld
// garbage-collects them out of the module. Parse
// and flatten each re-init their arena, so they take separate regions: the tree
// lives in p_arena, the columns (and the MdDom header) in f_arena. The columns
// hold slice pointers into in / p_arena, both of which stay live. Returns the
// MdDom header's offset in linear memory (JS reads n + column base offsets from
// it), or -1 on parse / flatten failure.
__attribute__((export_name("mm_parse_dom")))
int mm_parse_dom(char *in, int in_len, void *p_arena, int p_size,
                 void *f_arena, int f_size) {
    String input = {(u8 *)in, (isize)in_len};
    Node *doc = md_parse(input, p_arena, (isize)p_size);
    if (!doc) return -1;
    MdDom *d = md_flatten_dom(doc, f_arena, (isize)f_size);
    if (!d) return -1;
    return (int)(isize)d; // wasm32: pointer == offset into linear memory
}

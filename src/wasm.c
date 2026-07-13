// =============================================================================
// WASM os-layer — unity build root for the browser, sibling to os.c.
//
// Like os.c, this includes the feature layer (parser/render) and is the only
// place allowed to make platform decisions. There is no mmap here: linear memory IS
// the heap. Memory layout is owned by the JS caller, which reads __heap_base to
// find the end of static data, grows the WebAssembly.Memory as needed, and lays
// out input / output / arena buffers above it. The core stays freestanding;
// this layer only carves buffers and calls md_parse + md_render_html.
// =============================================================================

#include "base.h"

#include "parser.h"
#include "parser.c"
#include "render.c"

// Parse markdown and flatten it to SoA columns for the JS DOM builder. The
// browser demo uses this: it renders from the columns in JS. Parse and flatten
// each re-init their arena, so they take separate regions: the tree lives in
// p_arena, the columns (and the MdDom header) in f_arena. The columns hold
// slice pointers into in / p_arena, both of which stay live. Returns the MdDom
// header's offset in linear memory (JS reads n + column base offsets from it),
// or -1 on parse / flatten failure.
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

// Parse markdown straight to an HTML string in a caller-provided output
// buffer (no DOM columns, no JS-side rendering) — mirrors the CLI's
// md_to_html, but with a caller arena instead of os_alloc, since this layer
// is freestanding. Returns bytes written, or -1 on parse failure / output
// buffer too small.
__attribute__((export_name("mm_to_html")))
int mm_to_html(char *in, int in_len, void *p_arena, int p_size,
               char *out, int out_len, int mode) {
    String input = {(u8 *)in, (isize)in_len};
    Node *doc = md_parse(input, p_arena, (isize)p_size);
    if (!doc) return -1;
    return (int)md_render_html(doc, out, (isize)out_len, (MdHtmlMode)mode);
}

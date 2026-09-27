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
#ifndef MAUSMARK_AST_ONLY
#include "render.c"
#endif

// Increment when the exported functions or packed document layout consumed by
// JavaScript changes incompatibly.
__attribute__((export_name("mm_abi_version")))
int mm_abi_version(void) {
    return 3; // 3: TEXT_RAW joins the packed node-kind vocabulary
}

// Parse markdown and hand JS the flat index AST, which md_parse produces
// directly out of p_arena. There is no second arena: the node array IS the parse
// result, so nothing is flattened into a separate buffer.
//
// The array is a pure structural index over `in`: every text field is a (offset,
// length) pair into the input buffer, not a pointer, so JS resolves content
// against the same bytes it uploaded. It is also lossless -- reference
// definitions are present and links are left unresolved -- so the JS side owns
// label lookup, "mailto:" for email autolinks, and destination unescaping. In
// exchange it gets `level` (the REF_* style), which the old SoA columns could
// not express at all.
//
// Returns the MdDoc header's offset in linear memory: two i32 on wasm32 -- nodes
// pointer and node count. Or -1 on failure. There is no second array to read: a
// link's url/title/label are the leading children of its node (NODE_URL /
// NODE_TITLE / NODE_LABEL), so the node array alone carries the whole document.
__attribute__((export_name("mm_parse_dom")))
int mm_parse_dom(char *in, int in_len, void *p_arena, int p_size, int dialect) {
    String input = {(u8 *)in, (isize)in_len};
    MdDoc *doc = md_parse(input, p_arena, (isize)p_size, (MdDialect)dialect);
    if (!doc) return -1;
    return (int)(isize)doc; // wasm32: pointer == offset into linear memory
}

#ifndef MAUSMARK_AST_ONLY
// Parse markdown straight to an HTML string in a caller-provided output
// buffer (no DOM columns, no JS-side rendering) — mirrors the CLI's
// md_to_html, but with a caller arena instead of os_alloc, since this layer
// is freestanding. Returns bytes written, or -1 on parse failure / output
// buffer too small.
__attribute__((export_name("mm_to_html")))
int mm_to_html(char *in, int in_len, void *p_arena, int p_size,
               char *out, int out_len, int mode, int dialect) {
    String input = {(u8 *)in, (isize)in_len};
    MdDoc *doc = md_parse(input, p_arena, (isize)p_size, (MdDialect)dialect);
    if (!doc) return -1;
    return (int)md_render_html(doc, out, (isize)out_len, (MdHtmlMode)mode);
}
#endif

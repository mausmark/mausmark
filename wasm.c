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

// Convert markdown (in[0..in_len]) to HTML in out (cap out_cap), using arena as
// scratch. All three buffers are placed by JS in linear memory. Returns the
// number of HTML bytes written, or -1 on parse failure / arena exhaustion.
//
// NOTE: no URL sanitization (javascript: passes through). Trusted input only;
// sanitize the output (e.g. DOMPurify) before innerHTML on untrusted markdown.
__attribute__((export_name("mm_convert")))
int mm_convert(char *in, int in_len, char *out, int out_cap,
               void *arena, int arena_size, int mode) {
    String input = {(u8 *)in, (isize)in_len};
    Node *doc = md_parse(input, arena, (isize)arena_size);
    if (!doc) return -1;
    md_render_html(doc, out, out_cap, (MdHtmlMode)mode);

    // Length of the NUL-terminated rendered output (matches os.c convention).
    int len = 0;
    while (len < out_cap && out[len] != '\0') len++;
    return len;
}

// Parse markdown and re-emit it as Telegram rich-message Markdown into out.
// Same buffer-placement contract as mm_convert. Returns bytes written, or -1.
__attribute__((export_name("mm_to_tgmd")))
int mm_to_tgmd(char *in, int in_len, char *out, int out_cap,
               void *arena, int arena_size) {
    String input = {(u8 *)in, (isize)in_len};
    Node *doc = md_parse(input, arena, (isize)arena_size);
    if (!doc) return -1;
    md_render_tgmd(doc, out, out_cap);

    int len = 0;
    while (len < out_cap && out[len] != '\0') len++;
    return len;
}

// Parse markdown and flatten it to SoA columns for the JS DOM builder. Parse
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

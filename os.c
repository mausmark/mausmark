// =============================================================================
// OS / Platform Layer — unity build root.
//
// This is the single translation unit for the core: it includes the feature
// layer (markdown.c), which in turn includes the base layer (base.h). The OS
// layer is the only place allowed to touch libc / syscalls / allocation policy.
// Today it only provisions the arena for the md_to_html convenience entry; file
// IO and a CLI main would live here when added. The benchmark is a separate
// hosted harness (test/bench.c), like the test runner.
// =============================================================================

#include "markdown.h"
#include "markdown.c"

#include <stdlib.h>

// Convenience entry: provision an arena, parse, render. Buffer-size policy is an
// OS-layer decision (this is the libc/allocation boundary; the core stays
// freestanding). The AST runs several times the source size, so a fixed stack
// arena would either overflow the stack on large inputs or fail on small ones;
// instead size a heap arena from the input. Callers wanting a fixed/no-malloc
// buffer can use md_parse + md_render_html with their own arena directly.
int md_to_html(String input, char *output, int output_len, MdHtmlMode mode) {
    // 8x the input covers the observed ~5.4x AST blowup with margin; the 64KB
    // floor covers per-parse fixed overhead for small inputs.
    isize arena_size = (isize)input.len * 8 + (64 * 1024);
    void *arena_buf = malloc((size_t)arena_size);
    if (!arena_buf) return -1;

    Node *doc = md_parse(input, arena_buf, arena_size);
    if (!doc) { free(arena_buf); return -1; }

    md_render_html(doc, output, output_len, mode);

    // Length of the NUL-terminated rendered output.
    int len = 0;
    while (len < output_len && output[len] != '\0') len++;

    free(arena_buf);
    return len;
}

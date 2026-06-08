// =============================================================================
// OS / Platform Layer — unity build root.
//
// This is the single translation unit for the core: it includes the feature
// layer (markdown.c), which in turn includes the base layer (base.h). The OS
// layer is the only place allowed to touch libc / syscalls / allocation policy.
// Today it only provisions the arena for the md_to_html convenience entry; file
// IO, a CLI main, and md_benchmark timing would live here when added.
// =============================================================================

#include "markdown.h"
#include "markdown.c"

// Convenience entry: provision an arena, parse, render. The buffer-size policy
// (currently a fixed stack arena) is an OS-layer decision, kept out of the core.
int md_to_html(String input, char *output, int output_len, MdHtmlMode mode) {
    char arena_buf[16384]; // 16KB arena for parsing
    Node *doc = md_parse(input, arena_buf, (isize)sizeof(arena_buf));
    if (!doc) return -1;

    md_render_html(doc, output, output_len, mode);

    // Length of the NUL-terminated rendered output.
    int len = 0;
    while (len < output_len && output[len] != '\0') len++;

    return len;
}

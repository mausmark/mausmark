// =============================================================================
// OS / Platform Layer — unity build root.
//
// This is the single translation unit for the core: it includes the feature
// layer (markdown.c), which in turn includes the base layer (base.h). The OS
// layer is the only place allowed to touch libc / syscalls / allocation policy.
// Today it only provisions the arena for the md_to_html convenience entry; file
// IO and a CLI main would live here when added. The benchmark is a separate
// hosted harness (test/bench.c), like the test runner.
//
// Amalgamation unit: the hosted consumers (cli.c, test/test.c, test/bench.c)
// each #include this to form a single translation unit, so calls into the core
// (md_to_html, md_parse, ...) inline into the consumer instead of crossing an
// object-file boundary. The guard keeps a double include within a TU a no-op.
// =============================================================================
#ifndef OS_C
#define OS_C

#include "markdown.h"
#include "markdown.c"

#include <sys/mman.h>

// Convenience entry: provision an arena, parse, render. Buffer-size policy is an
// OS-layer decision (this is the syscall boundary; the core stays freestanding).
// The arena is an anonymous mmap reservation sized for the worst-case AST
// blowup: pages commit lazily on first touch, so physical memory tracks what
// the parse actually allocates, not the reservation. Callers wanting a
// fixed/no-syscall buffer can use md_parse + md_render_html with their own
// arena directly.
int md_to_html(String input, char *output, int output_len, MdHtmlMode mode) {
    // Worst case is node-dense input (one ~3-node line per few bytes), well
    // above the ~5.4x blowup of prose; 128x covers it. Address space is cheap.
    isize floor_size = (isize)64 * 1024 * 1024;
    isize arena_size = input.len * 128 + (64 * 1024);
    if (arena_size < floor_size) arena_size = floor_size;

    void *arena_buf = mmap(NULL, (size_t)arena_size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (arena_buf == MAP_FAILED) return -1;

    Node *doc = md_parse(input, arena_buf, arena_size);
    if (!doc) { munmap(arena_buf, (size_t)arena_size); return -1; }

    md_render_html(doc, output, output_len, mode);

    // Length of the NUL-terminated rendered output.
    int len = 0;
    while (len < output_len && output[len] != '\0') len++;

    munmap(arena_buf, (size_t)arena_size);
    return len;
}

#endif // OS_C

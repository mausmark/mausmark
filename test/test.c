#include "base.h"

#include "parser.h"
#include "document.c"
#include "parser.c"
#include "formatter.c"
#include "render.c"

#include "os.h"
#include "os.c"

#include "test.h"

static void print(String s)  { os_write(OS_STDOUT, s); }
static void eprint(String s) { os_write(OS_STDERR, s); }
static void eprint_cstr(const char *s) { eprint(str_from_cstr(s)); }

// Compare rendered output by its returned length, never by a NUL terminator:
// the core renderer does not write one, so an exact-fill buffer (len == cap)
// is compared without an out-of-bounds read.
static b32 out_eq(const char *out, isize len, const char *expected) {
    return len >= 0 && str_eq((String){(u8 *)out, len}, str_from_cstr(expected));
}

// Test driver: parse + render. The core renderer returns a length and does NOT
// terminate; a NUL is written here (scaffolding) only so the failure-path
// diagnostics can print the buffer with eprint_cstr. Comparisons use out_eq.
isize mm_to_html(String input, char *output, isize output_len, MmHtmlMode mode, MmParseMode dialect) {
    isize floor_size = (isize)64 * 1024 * 1024;
    isize arena_size = input.len * 128 + (64 * 1024);
    if (arena_size < floor_size) arena_size = floor_size;

    void *arena_buf = os_alloc(arena_size);
    if (!arena_buf) return -1;

    MmDoc *doc = mm_parse(input, arena_buf, arena_size, dialect);
    if (!doc) { os_free(arena_buf, arena_size); return -1; }

    isize len = mm_render_html(doc, output, output_len, mode);
    if (len >= 0 && len < output_len) output[len] = '\0';

    os_free(arena_buf, arena_size);
    return len;
}

// Assert `input` renders to `expected` (fragment). String-input variant of
// check_html. Returns 0 on success, 1 on mismatch.
static int check_both(String input, const char *expected) {
    char out[8192];
    isize l = mm_to_html(input, out, (int)sizeof out, MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    if (!out_eq(out, l, expected)) {
        eprint_cstr("  exp <<"); eprint_cstr(expected);
        eprint_cstr(">> got <<"); eprint(str_from_cstr(out)); eprint_cstr(">>\n");
        return 1;
    }
    return 0;
}

// =============================================================================
// Test: String Utilities
// =============================================================================

TEST(string_eq) {
    String a = {(u8 *)"hello", 5};
    String b = {(u8 *)"hello", 5};
    String c = {(u8 *)"world", 5};
    String d = {(u8 *)"hello!", 6};
    
    ASSERT(str_eq(a, b) == 1);
    ASSERT(str_eq(a, c) == 0);
    ASSERT(str_eq(a, d) == 0);
    return 0;
}

TEST(string_slice) {
    String s = {(u8 *)"hello world", 11};
    String slice1 = str_slice(s, 0, 5);
    String slice2 = str_slice(s, 6, 5);
    
    ASSERT(str_eq(slice1, (String){(u8 *)"hello", 5}) == 1);
    ASSERT(str_eq(slice2, (String){(u8 *)"world", 5}) == 1);
    return 0;
}

TEST(string_trim) {
    String s1 = {(u8 *)"  hello  ", 9};
    String s2 = {(u8 *)"		hello		", 9};
    
    String t1 = str_trim(s1);
    String t2 = str_trim(s2);
    
    ASSERT(t1.len == 5);
    ASSERT(str_eq(t1, (String){(u8 *)"hello", 5}) == 1);
    ASSERT(t2.len == 5);
    ASSERT(str_eq(t2, (String){(u8 *)"hello", 5}) == 1);
    return 0;
}

TEST(string_starts_with) {
    String s = {(u8 *)"hello world", 11};
    
    ASSERT(str_starts_with(s, (String){(u8 *)"hello", 5}) == 1);
    ASSERT(str_starts_with(s, (String){(u8 *)"world", 5}) == 0);
    ASSERT(str_starts_with(s, (String){(u8 *)"hell", 4}) == 1);
    return 0;
}

TEST(string_ends_with) {
    String s = {(u8 *)"hello world", 11};
    
    ASSERT(str_ends_with(s, (String){(u8 *)"world", 5}) == 1);
    ASSERT(str_ends_with(s, (String){(u8 *)"hello", 5}) == 0);
    ASSERT(str_ends_with(s, (String){(u8 *)"orld", 4}) == 1);
    return 0;
}

TEST(string_find_char) {
    String s = {(u8 *)"hello", 5};
    
    ASSERT(str_find_char(s, 'h') == 0);
    ASSERT(str_find_char(s, 'e') == 1);
    ASSERT(str_find_char(s, 'l') == 2);
    ASSERT(str_find_char(s, 'o') == 4);
    ASSERT(str_find_char(s, 'x') == -1);
    return 0;
}

TEST(char_classification) {
    ASSERT(char_is_space(' ') == 1);
    ASSERT(char_is_space('\t') == 1);
    ASSERT(char_is_space('a') == 0);
    
    ASSERT(char_is_digit('0') == 1);
    ASSERT(char_is_digit('9') == 1);
    ASSERT(char_is_digit('a') == 0);
    
    ASSERT(char_is_alpha('a') == 1);
    ASSERT(char_is_alpha('Z') == 1);
    ASSERT(char_is_alpha('0') == 0);
    
    ASSERT(char_is_alnum('a') == 1);
    ASSERT(char_is_alnum('5') == 1);
    ASSERT(char_is_alnum(' ') == 0);
    return 0;
}

// Double-ended arena: the head and tail regions grow toward each other out of
// one buffer, never overlap, and both trip the same sticky oom when they meet.
TEST(arena_double_ended) {
    char buf[1024];
    Arena *a = arena_init(buf, (isize)sizeof(buf));
    ASSERT(a != NULL);
    ASSERT(a->end == a->base + a->size);

    u8 *h1 = arena_alloc(a, 32);
    u8 *t1 = arena_alloc_tail(a, 32);
    ASSERT(h1 && t1);
    ASSERT(h1 == a->base);                       // head starts at base
    ASSERT(t1 + 32 <= a->base + a->size);        // tail block stays in the buffer
    ASSERT(h1 + 32 <= t1);                       // regions disjoint
    ASSERT(((uintptr_t)t1 & 15) == 0);           // tail is 16-byte aligned too

    // Writing both regions in full must not disturb the other.
    mem_zero(h1, 32);
    for (isize i = 0; i < 32; i += 1) t1[i] = (u8)(i + 1);
    for (isize i = 0; i < 32; i += 1) ASSERT(h1[i] == 0);
    for (isize i = 0; i < 32; i += 1) ASSERT(t1[i] == (u8)(i + 1));

    u8 *t2 = arena_alloc_tail(a, 16);
    ASSERT(t2 && t2 + 16 <= t1);                 // second tail block sits below the first
    return 0;
}

TEST(arena_double_ended_exhaustion) {
    char buf[512];
    Arena *a = arena_init(buf, (isize)sizeof(buf));
    ASSERT(a != NULL);
    isize room = a->end - a->ptr;

    // A tail request larger than the gap fails and sets oom, without moving end.
    u8 *saved_end = a->end;
    ASSERT(arena_alloc_tail(a, room + 1) == NULL);
    ASSERT(a->oom == 1 && a->end == saved_end);

    a->oom = 0;
    ASSERT(arena_alloc_tail(a, room) != NULL);   // exactly the gap fits
    ASSERT(a->end == a->ptr);
    ASSERT(arena_alloc(a, 1) == NULL);           // head now has nowhere to go
    ASSERT(a->oom == 1);
    return 0;
}

TEST(arena_invalid_requests_preserve_bounds) {
    u8 buf[512];
    Arena *arena = arena_init(buf, sizeof(buf));
    ASSERT(arena != NULL && arena_alloc_nozero(arena, 1) != NULL);
    u8 *head = arena->ptr, *tail = arena->end;
    const isize requests[] = {-1, PTRDIFF_MIN, PTRDIFF_MAX, tail - head + 1};
    for (isize i = 0; i < countof(requests); i += 1) {
        arena->oom = 0;
        ASSERT(arena_alloc(arena, requests[i]) == NULL);
        ASSERT(arena->oom && arena->ptr == head && arena->end == tail);
        arena->oom = 0;
        ASSERT(arena_alloc_tail(arena, requests[i]) == NULL);
        ASSERT(arena->oom && arena->ptr == head && arena->end == tail);
    }
    // Alignment padding counts against remaining capacity, even for a zero-size
    // request. Failed alignment must not advance either bump pointer.
    arena->oom = 0;
    arena->end = head + 14;
    ASSERT(arena_alloc_nozero(arena, 0) == NULL && arena->oom);
    ASSERT(arena->ptr == head && arena->end == head + 14);
    arena->oom = 0;
    arena->end = head + 16;
    ASSERT(arena_alloc_nozero(arena, 2) == NULL && arena->oom);
    ASSERT(arena->ptr == head && arena->end == head + 16);
    arena->oom = 0;
    u8 *exact = arena_alloc_nozero(arena, 1);
    ASSERT(exact == head + 15 && arena->ptr == arena->end && !arena->oom);
    return 0;
}

TEST(arena_checked_array_sizes) {
    ASSERT(arena_size_sum(PTRDIFF_MAX, 0) == PTRDIFF_MAX);
    ASSERT(arena_size_sum(PTRDIFF_MAX - 1, 1) == PTRDIFF_MAX);
    ASSERT(arena_size_sum(PTRDIFF_MAX, 1) == -1);
    ASSERT(arena_size_sum(-1, 1) == -1 && arena_size_sum(1, -1) == -1);
    ASSERT(arena_array_size(PTRDIFF_MAX, 1) == PTRDIFF_MAX);
    ASSERT(arena_array_size(0, PTRDIFF_MAX) == 0);
    ASSERT(arena_array_size(PTRDIFF_MAX, 0) == 0);
    ASSERT(arena_array_size(PTRDIFF_MAX, 2) == -1);
    ASSERT(arena_array_size(-1, 1) == -1 && arena_array_size(1, -1) == -1);
    ASSERT(arena_array_size(PTRDIFF_MAX / 8, 8) == PTRDIFF_MAX / 8 * 8);
    ASSERT(arena_array_size(PTRDIFF_MAX / 8 + 1, 8) == -1);
    u8 buf[512];
    Arena *arena = arena_init(buf, sizeof(buf));
    ASSERT(arena != NULL);
    u8 *head = arena->ptr, *tail = arena->end;
    ASSERT(arena_alloc_array_nozero(arena, PTRDIFF_MAX, 2) == NULL);
    ASSERT(arena->oom && arena->ptr == head && arena->end == tail);
    arena->oom = 0;
    ASSERT(arena_alloc_tail_array_nozero(arena, PTRDIFF_MAX, 2) == NULL);
    ASSERT(arena->oom && arena->ptr == head && arena->end == tail);
    arena->oom = 0;
    ASSERT(arena_alloc_array_nozero(arena, 3, 7) == head && !arena->oom);
    ASSERT(arena->ptr == head + 21);
    ASSERT(arena_alloc_tail_array_nozero(arena, 3, 7) != NULL && !arena->oom);
    return 0;
}

TEST(node_count_representation_limit) {
    // The main arena is capped at INT32_MAX node records, so node counts and
    // skip values stay representable without a per-allocation check.
    i64 limit = (i64)INT32_MAX * (i64)sizeof(MmNode);
    ASSERT(main_arena_cap(4096) == 4096);
    if (sizeof(isize) > 4) {
        ASSERT((i64)main_arena_cap((isize)limit) == limit);
        ASSERT((i64)main_arena_cap((isize)limit + 4096) == limit);
        ASSERT((i64)main_arena_cap((isize)(limit * 4)) == limit);
    }
    // An allocation that does not fit fails without moving the arena.
    u8 buf[512];
    Arena *arena = arena_init(buf, sizeof(buf));
    ASSERT(arena != NULL);
    Emit emit = {.a = arena};
    u8 *head = arena->ptr, *tail = arena->end;
    ASSERT(reserve_nodes(&emit, 64) == NULL && arena->oom);
    ASSERT(emit.n == 0 && arena->ptr == head && arena->end == tail);
    arena->oom = 0;
    ASSERT(reserve_nodes(&emit, -1) == NULL && arena->oom);
    return 0;
}

TEST(arena_init_alignment_and_small_buffers) {
    u8 buf[256];
    ASSERT(arena_init(NULL, 4096) == NULL);
    ASSERT(arena_init(buf, -1) == NULL);
    for (isize offset = 0; offset < 16; offset += 1) {
        for (isize size = 0; size <= 112; size += 1) {
            for (isize i = 0; i < (isize)sizeof(buf); i += 1) buf[i] = 0xA5;
            Arena *arena = arena_init(buf + offset, size);
            for (isize i = 0; i < offset; i += 1) ASSERT(buf[i] == 0xA5);
            for (isize i = offset + size; i < (isize)sizeof(buf); i += 1) ASSERT(buf[i] == 0xA5);
            if (!arena) continue;
            ASSERT(((uintptr_t)arena & 15) == 0 && ((uintptr_t)arena->base & 15) == 0);
            ASSERT(arena->ptr == arena->base && arena->end == buf + offset + size);
            ASSERT(arena->size >= 16 && !arena->oom);
        }
    }
    return 0;
}

TEST(parse_invalid_arena_arguments) {
    u8 arena[4096];
    ASSERT(mm_parse(S("text"), NULL, sizeof(arena), MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse(S("text"), arena, 0, MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse(S("text"), arena, -1, MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse(S("text"), arena, PTRDIFF_MIN, MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse(S("text"), arena, 1, MM_DIALECT_MARKDOWN) == NULL);
    return 0;
}

TEST(parse_invalid_source_arguments) {
    u8 arena[4096];
    ASSERT(mm_parse((String){NULL, 1}, arena, sizeof(arena), MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse((String){(u8 *)"x", -1}, arena, sizeof(arena), MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse((String){(u8 *)"x", INT32_MAX - 63}, arena, sizeof(arena), MM_DIALECT_MARKDOWN) == NULL);
    ASSERT(mm_parse((String){(u8 *)"x", PTRDIFF_MAX}, arena, sizeof(arena), MM_DIALECT_MARKDOWN) == NULL);
    MmDoc *empty = mm_parse((String){0}, arena, sizeof(arena), MM_DIALECT_MARKDOWN);
    ASSERT(empty != NULL && empty->node_count == 1 && empty->len == 0);
    return 0;
}

// The parse arena's head holds the working node array and nothing else: every
// other allocation goes to the tail. That is what lets the conversion to MmDoc
// be a contiguous 1:1 pass, so assert it directly rather than trusting the call
// sites. sizeof(Node) is a multiple of the 16-byte arena alignment, so
// consecutive nodes are exactly adjacent and head usage divides evenly by it.
TEST(arena_head_is_nodes_only) {
    static char arena_buf[1 << 22];
    String input = S(
        "# h\r\n\n"
        "para with *emph* and `code` and [a](/u \"t\") and ![alt](/i)\n\n"
        "> quote\n> - item one\n>   - nested\n\n"
        "    indented code\n\n"
        "```\nfenced\n```\n\n"
        "wrapped `span\nacross` a seam, and a  \nhard break\n\n"
        "[ref]: /target \"ti\"\n");
    MmDoc *doc = mm_parse(input, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);

    Arena *a = (Arena *)(((uintptr_t)arena_buf + 15) & ~(uintptr_t)15);
    isize head = a->ptr - a->base;
    ASSERT(head > 0);
    ASSERT(head % (isize)sizeof(MmNode) == 0);
    // 1:1 conversion, so the head's node count is exactly the document's.
    ASSERT(head / (isize)sizeof(MmNode) == doc->node_count);
    // The normalized input, EOL map, scan bitmaps and segments are dead.
    // Only the header and the tail allocator's alignment padding remain.
    isize tail = a->base + a->size - a->end;
    ASSERT(tail >= (isize)sizeof(MmDoc) && tail < (isize)sizeof(MmDoc) + 16);
    return 0;
}

// The core invariant the whole representation rests on: a node's children tile
// [i+1, skip) exactly, in index order. That makes the array preorder, gap-free,
// and walkable by skip alone. Checking it on the public structure also covers
// the conversion, not just the parser's bookkeeping.
static int skip_check(MmDoc *d, isize i) {
    isize expect = i + 1; // where the next child must start
    for (isize j = i + 1; j < d->nodes[i].skip; j = d->nodes[j].skip) {
        if (j != expect) return 0;              // gap, or out of order
        if (d->nodes[j].skip <= j) return 0;    // a subtree must advance
        if (d->nodes[j].skip > d->nodes[i].skip) return 0; // and stay inside its parent
        if (!skip_check(d, j)) return 0;
        expect = d->nodes[j].skip;
    }
    return expect == d->nodes[i].skip;
}

TEST(node_skip_is_well_formed) {
    static char arena_buf[1 << 22];
    static const char *cases[] = {
        "# h\n\npara *em* `code` [a](/u) ![alt](/i)\n",
        "> q\n> - one\n>   - nested\n>\n>     code\n",
        "1. a\n\n2. b\n\n   more\n",
        "```\nfenced\n\nblank interior\n```\n",
        "    indented\n\n    code\n",
        "wrapped `span\nacross` seam and [link\ntext](/u) here\n",
        "a  \nhard break\n\n[ref]: /t \"ti\"\n\nuse [ref] and [missing][no]\n",
        "*unclosed **nested\n",
        "<div>\nblock html\n</div>\n",
        "x <b>inline\nhtml</b> y\n",
        "",
    };
    for (isize k = 0; k < (isize)countof(cases); k += 1) {
        String in = str_from_cstr(cases[k]);
        MmDoc *doc = mm_parse(in, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_MARKDOWN);
        ASSERT(doc != NULL);
        if (!skip_check(doc, 0)) { eprint(S("skip malformed for case ")); eprint_cstr(cases[k]); eprint(S("\n")); }
        ASSERT(skip_check(doc, 0));
        ASSERT(doc->nodes[0].skip == (i32)doc->node_count); // the root spans all
    }
    return 0;
}

TEST(parser_basic) {
    char arena_buf[4096];
    String input = S("# Hello\n\nWorld");
    
    MmDoc *doc = mm_parse(input, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    
    ASSERT(doc->nodes[0].type == MM_NODE_DOC);
    return 0;
}

TEST(html_rendering) {
    char output[1024];
    String input = S("# Hello");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    
    // Check that output contains <h1>
    // Simple check: first 4 chars should be <h1>
    ASSERT(len >= 4);
    ASSERT(output[0] == '<');
    ASSERT(output[1] == 'h');
    ASSERT(output[2] == '1');
    ASSERT(output[3] == '>');
    
    return 0;
}

TEST(html_full_document) {
    char output[1024];
    String input = S("# Hello");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FULL, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    String out = {(u8 *)output, len};
    ASSERT(str_starts_with(out, S("<!doctype html>\n<html>\n"
                                  "<head><meta charset=\"utf-8\"><title>Hello</title></head>\n"
                                  "<body>\n")));
    ASSERT(str_ends_with(out, S("\n</body>\n</html>")));

    // No header: title falls back to "Document".
    len = mm_to_html(S("just text"), output, sizeof(output), MM_HTML_FULL, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    out = (String){(u8 *)output, len};
    ASSERT(str_starts_with(out, S("<!doctype html>\n<html>\n"
                                  "<head><meta charset=\"utf-8\"><title>Document</title>")));

    // Same input as a fragment carries no wrapper.
    len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    out = (String){(u8 *)output, len};
    ASSERT(str_starts_with(out, S("<h1>")));

    return 0;
}

TEST(multiline_paragraph) {
    char output[1024];
    String input = S("Hello\nWorld");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    
    // Output should be <p>HelloWorld</p> (no newline handling yet)
    // Just check it doesn't crash and produces output
    ASSERT(len > 0);
    
    return 0;
}

TEST(setext_header) {
    char output[1024];
    String input = S("Hello\n=====\nWorld");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    
    // Should contain <h1>Hello</h1><p>World</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(horizontal_rule) {
    char output[1024];
    String input = S("---\nWorld");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    
    // Should contain <hr /><p>World</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(blockquote) {
    char output[1024];
    String input = S("> Hello\n\nWorld");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // Quoted content is parsed as blocks (wrapped in <p>); a blank line ends it.
    ASSERT(str_eq(str_from_cstr(output), S("<blockquote>\n  <p>Hello</p>\n</blockquote>\n\n<p>World</p>")));

    return 0;
}

TEST(blockquote_multiparagraph) {
    char output[1024];
    String input = S("> a\n> b\n>\n> c");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // Lazy line join within a quoted paragraph; ">" alone separates paragraphs.
    ASSERT(str_eq(str_from_cstr(output), S("<blockquote>\n  <p>a\nb</p>\n  <p>c</p>\n</blockquote>")));

    return 0;
}

TEST(blockquote_with_code) {
    char output[1024];
    // The quote marker is '>' + one optional space (original Markdown), so
    // indented code inside a quote is '>' + 1 + 4 spaces.
    String input = S("> text\n>\n>     code");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // Quoted content parses as blocks: a paragraph then an indented code block.
    ASSERT(str_eq(str_from_cstr(output), S("<blockquote>\n  <p>text</p>\n  <pre><code>code\n</code></pre>\n</blockquote>")));

    return 0;
}

TEST(list) {
    char output[1024];
    String input = S("* Item 1\n* Item 2");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    ASSERT(str_eq(str_from_cstr(output), S("<ul>\n  <li>Item 1</li>\n  <li>Item 2</li>\n</ul>")));

    return 0;
}

TEST(code_block) {
    char output[1024];
    String input = S("    code\ntext");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    ASSERT(str_eq(str_from_cstr(output), S("<pre><code>code\n</code></pre>\n\n<p>text</p>")));

    return 0;
}

TEST(emphasis) {
    char output[1024];
    String input = S("*hello* world");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    ASSERT(str_eq(str_from_cstr(output), S("<p><em>hello</em> world</p>")));

    return 0;
}

TEST(code_span) {
    char output[1024];
    String input = S("`code` text");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    ASSERT(str_eq(str_from_cstr(output), S("<p><code>code</code> text</p>")));

    return 0;
}

// An opening backtick with no matching run before the block ends is a literal
// tick; the content after it resolves normally (decision 2026-07-02).
TEST(code_span_unmatched_tick) {
    char output[1024];
    String input = S("a `b then\nmore");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>a `b then\nmore</p>")));
    return 0;
}

// DECISION (2026-07-02): a hard wrap inside a code span is presentation, not
// content — the line ending becomes a single space (CommonMark), never a raw
// '\n' and never the container prefix bytes. Demonstrating actual multi-line
// code is the code block's job. Matching is a token scan within the block:
// delimiter tokens in between revert to their raw text.
TEST(code_span_wrap_is_space) {
    char output[1024];
    String input = S("wrap `a\nb` end");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>wrap <code>a b</code> end</p>")));
    return 0;
}

// Code-span content and image alt are held by TEXT children, not raw_text, so
// content that crosses a soft-wrap seam still renders as one <code> / one alt
// attribute rather than one element per chunk.
TEST(code_span_wrap_single_element) {
    char output[1024];
    String input = S("a `one\ntwo\nthree` b");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>a <code>one two three</code> b</p>")));
    return 0;
}

TEST(image_alt_wrap) {
    char output[1024];
    String input = S("x ![alt\ntext](/u) y");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output),
                  S("<p>x <img src=\"/u\" alt=\"alt\ntext\" /> y</p>")));
    return 0;
}

TEST(image_alt_empty) {
    char output[1024];
    String input = S("![](/u)");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><img src=\"/u\" alt=\"\" /></p>")));
    return 0;
}

TEST(strong_emphasis) {
    char output[1024];
    String input = S("**bold** text");
    
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    ASSERT(str_eq(str_from_cstr(output), S("<p><strong>bold</strong> text</p>")));

    return 0;
}

TEST(html_block) {
    char output[1024];
    String input = S("<div>\n  hi\n</div>\n\ntext");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // Block-level HTML passes through verbatim (not escaped, not wrapped); the
    // following paragraph is a separate block.
    ASSERT(str_eq(str_from_cstr(output), S("<div>\n  hi\n</div>\n\n<p>text</p>")));

    return 0;
}

TEST(html_block_interior_blank) {
    char output[1024];
    // A named block element spans interior blank lines through its </tag>
    // (Markdown.pl _HashHTMLBlocks); it must not be split into <p>-wrapped
    // re-parsed fragments at the first blank line.
    String input = S("<div>\n<ol>\n\n<li>a</li>\n\n</ol>\n</div>\n\ntext");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<div>\n<ol>\n\n<li>a</li>\n\n</ol>\n</div>\n\n<p>text</p>")));

    return 0;
}

TEST(html_comment_blank_terminated) {
    char output[1024];
    // A comment has no closing tag form: it terminates at the next blank line
    // (not swallowing the rest of the document).
    String input = S("para\n\n<!-- c -->\n\nbar");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>para</p>\n\n<!-- c -->\n\n<p>bar</p>")));

    return 0;
}

// Daring Fireball's published article HTML keeps continuation indentation
// inside a paragraph's raw HTML. The leading two spaces on the paragraph's
// first line are Markdown indentation; whitespace on later lines is content.
TEST(html_inline_continuation_indent) {
    static char arena_buf[1 << 16];
    String input = S("  <a href=\"/full\">\n"
                     "  <img\n"
                     "\twidth = 500\n"
                     "  /></a>");
    ASSERT(check_both(input,
                      "<p><a href=\"/full\">\n"
                      "  <img\n"
                      "\twidth = 500\n"
                      "  /></a></p>") == 0);

    MmDoc *doc = mm_parse(input, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    ASSERT(doc->node_count >= 3);
    ASSERT(doc->nodes[1].type == MM_NODE_PARAGRAPH);

    // The tag spans lines: one content-only chunk per line, joined by MM_JOIN_NL.
    static const char *lines[] = {"<img", "\twidth = 500", "  />"};
    int img_spans = 0;
    for (isize i = 2; i < doc->nodes[1].skip; i = doc->nodes[i].skip) {
        if (doc->nodes[i].type != MM_NODE_HTML_INLINE || !str_eq(node_text(doc, i), S("<img"))) continue;
        img_spans += 1;
        for (int k = 0; k < 3; k += 1, i = doc->nodes[i].skip) {
            ASSERT(doc->nodes[i].type == MM_NODE_HTML_INLINE);
            ASSERT(doc->nodes[i].level == (k ? MM_JOIN_NL : MM_JOIN_NONE));
            ASSERT(str_eq(node_text(doc, i), str_from_cstr(lines[k])));
        }
        break;
    }
    ASSERT(img_spans == 1);
    return 0;
}

// Markdown.pl 1.0.1 and the live 1.0.2b7 Dingus both leave a standalone raw
// table unwrapped, with its body untouched.
TEST(html_table_block) {
    static char arena_buf[1 << 16];
    String input = S("<table>\n<tr><td>x</td></tr>\n</table>");
    if (check_both(input, "<table>\n<tr><td>x</td></tr>\n</table>")) return 1;

    MmDoc *doc = mm_parse(input, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    // A multi-line block holds its lines as content-only chunks.
    ASSERT(doc->node_count == 5);
    ASSERT(doc->nodes[1].type == MM_NODE_HTML_BLOCK && doc->nodes[1].skip == 5);
    ASSERT(mm_node_payload(&doc->nodes[1]).len == 0);
    ASSERT(str_eq(node_text(doc, 2), S("<table>")) && doc->nodes[2].level == MM_JOIN_NONE);
    ASSERT(str_eq(node_text(doc, 3), S("<tr><td>x</td></tr>")) && doc->nodes[3].level == MM_JOIN_NL);
    ASSERT(str_eq(node_text(doc, 4), S("</table>")) && doc->nodes[4].level == MM_JOIN_NL);
    if (check_both(S("before\n\n<table>\n<tr><td>x</td></tr>\n</table>\n\nafter"),
                   "<p>before</p>\n\n<table>\n<tr><td>x</td></tr>\n</table>\n\n<p>after</p>")) return 1;
    return 0;
}

TEST(nested_list_links) {
    char output[1024];
    String input = S("* [a](#a)\n    * [b](#b)");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // List items are inline-parsed (links render); deeper indent nests a <ul>.
    ASSERT(str_eq(str_from_cstr(output), S("<ul>\n  <li><a href=\"#a\">a</a>\n    <ul>\n      <li><a href=\"#b\">b</a></li>\n    </ul>\n  </li>\n</ul>")));

    return 0;
}

TEST(multiline_code_block) {
    char output[1024];
    String input = S("    a\n    b\n\ntext");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // Both indented lines belong to one block; the trailing blank ends it.
    ASSERT(str_eq(str_from_cstr(output), S("<pre><code>a\nb\n</code></pre>\n\n<p>text</p>")));

    return 0;
}

TEST(quotes_not_escaped) {
    char output[1024];
    String input = S("say \"hi\"");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // A double quote in body text is not escaped in the default mode (only
    // attributes escape it), matching Markdown.pl's _EncodeAmpsAndAngles. Under
    // MM_HTML_COMMONMARK it does escape -- see cm_quotes_escaped.
    ASSERT(str_eq(str_from_cstr(output), S("<p>say \"hi\"</p>")));

    return 0;
}

TEST(cm_ref_long_destinations) {
    u8 data[160];
    for (isize len = 1; len <= 96; ++len) {
        mem_copy(data, "[x]: ", 5);
        for (isize i = 0; i < len; ++i) data[5 + i] = 'a';
        for (int newline = 0; newline < 2; ++newline) {
            data[5 + len] = '\n';
            String input = {data, 5 + len + newline};
            CmRefDef ref = {0};
            ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
            ASSERT(ref.url.data == data + 5 && ref.url.len == len);
            ASSERT(ref.end == input.len);
        }
    }
    for (isize at = 15; at <= 65; ++at) {
        mem_copy(data, "[x]: ", 5);
        for (isize i = 5; i < 105; ++i) data[i] = 'a';
        data[105] = '\n';
        String input = {data, 106};
        CmRefDef ref = {0};
        data[5 + at] = '('; data[6 + at] = ')';
        ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
        ASSERT(ref.url.len == 100);
        data[5 + at] = '\\'; data[6 + at] = '(';
        ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
        ASSERT(ref.url.len == 100);
        data[5 + at] = '('; data[6 + at] = '\n';
        ASSERT(!scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
    }
    return 0;
}

TEST(cm_ref_destination_boundaries) {
    // The vector loop starts after 16 bytes and needs 16 more: straddle its edges.
    static const int lens[] = {15, 16, 17, 31, 32, 33, 47, 48, 49};
    u8 data[160];
    for (isize k = 0; k < countof(lens); k += 1) for (isize near = -1; near <= 1; near += 1) {
        isize len = lens[k], at = len + near;
        for (int tail = 0; tail <= 24; tail += 24) {
            isize n = at + 2 + tail;
            mem_copy(data, "[x]: ", 5);
            for (isize i = 0; i < n; i += 1) data[5 + i] = 'a';
            data[5 + n] = '\n';
            String input = {data, 6 + n};
            u8 *d = data + 5;
            CmRefDef ref = {0};
            // Balanced and escaped parentheses belong to the destination.
            d[at] = '('; d[at + 1] = ')';
            ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules) && ref.url.len == n);
            d[at] = '\\'; d[at + 1] = '(';
            ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules) && ref.url.len == n);
            // A blank inside parentheses ends an unbalanced destination.
            d[1] = '('; d[at + 1] = ')';
            d[at] = ' ';
            ASSERT(!scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
            d[at] = '\t';
            ASSERT(!scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
            d[at] = 'a';
            ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules) && ref.url.len == n);
            d[1] = 'a'; d[at + 1] = 'a';
            // Unparenthesized, it separates the destination from trailing text.
            d[at] = ' ';
            ASSERT(!scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
            d[at + 1] = ' ';
            if (!tail) ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules) && ref.url.len == at);
            // Angle form: only an unescaped '<' is excluded.
            d[0] = '<'; d[n - 1] = '>'; d[at] = '<';
            if (at + 1 < n - 1) d[at + 1] = 'a';
            ASSERT(!scan_ref_def_cm(input, 0, &ref, &g_cm_rules));
            d[at - 1] = '\\';
            ASSERT(scan_ref_def_cm(input, 0, &ref, &g_cm_rules) && ref.url.len == n - 2);
        }
    }
    return 0;
}

TEST(reference_link) {
    char output[1024];
    String input = S("see [a][1] now\n\n[1]: /u");

    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);

    // [a][1] resolves against the definition; the definition line emits nothing.
    ASSERT(str_eq(str_from_cstr(output), S("<p>see <a href=\"/u\">a</a> now</p>")));

    return 0;
}

// =============================================================================
// Inline and block regressions
// =============================================================================

TEST(image_inline) { // B1: real syntax is ![alt](url), not [!alt](url)
    char output[1024];
    String input = S("![alt](/u)");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><img src=\"/u\" alt=\"alt\" /></p>")));
    return 0;
}

TEST(trailing_backslash) { // B2: must not duplicate the flushed run
    char output[1024];
    String input = S("ab\\");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>ab\\</p>")));
    return 0;
}

TEST(unclosed_emphasis_literal) { // B3: unmatched '*' stays literal
    char output[1024];
    String input = S("a*b");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>a*b</p>")));
    return 0;
}

TEST(triple_emphasis) { // B4: *** must not be silently deleted
    char output[1024];
    String input = S("***bold***");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><strong><em>bold</em></strong></p>")));
    return 0;
}

TEST(mixed_delimiters_nest) { // B5: '*' and '_' are distinct runs
    char output[1024];
    String input = S("_*a*_");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><em><em>a</em></em></p>")));
    return 0;
}

// --- Intraword emphasis (Markdown.pl behaviour, diverges from CommonMark) ----
// Relaxed flanking lets '*' and '_' open/close mid-word, but an opener that
// begins inside a word (TOKF_WORD_OPEN) may only close within that same word.
// A leftover opener with no in-word closer stays literal (resolver backstop).
//
// This is not a house quirk: Markdown.pl's _DoItalicsAndBold has no flanking
// test beyond (?=\S)/(?<=\S), so it emphasises here too and CommonMark is the
// outlier. Verified by running Markdown.pl 1.0.1. These tests are also the guard
// that the delimiter-pairing fixes below did not drift into the flanking model —
// they must keep passing untouched.

TEST(intraword_asterisk) { // foo*bar*baz emphasises within the word
    char output[1024];
    String input = S("foo*bar*baz");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>foo<em>bar</em>baz</p>")));
    return 0;
}

TEST(intraword_underscore) { // '_' behaves the same (no snake_case protection)
    char output[1024];
    String input = S("foo_bar_baz");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>foo<em>bar</em>baz</p>")));
    return 0;
}

TEST(intraword_no_cross_word) { // mid-word opener can't reach a closer past a space
    char output[1024];
    String input = S("foo*bar baz*qux");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>foo*bar baz*qux</p>")));
    return 0;
}

TEST(intraword_two_delim_cross_word) { // stray mid-word '_' + boundary closer: both literal
    char output[1024];
    String input = S("bl_ah blah_ blah");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>bl_ah blah_ blah</p>")));
    return 0;
}

TEST(intraword_stray_before_pair) { // stray mid-word '_' stays literal; the real pair wins
    char output[1024];
    String input = S("bl_ah _blah_ blah");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>bl_ah <em>blah</em> blah</p>")));
    return 0;
}

TEST(intraword_no_cross_word_close) { // boundary opener, mid-word closer across a space: literal
    char output[1024];
    String input = S("*blah bl*ah");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>*blah bl*ah</p>")));
    return 0;
}

TEST(mid_word_close_across_space_literal) { // symmetric to intraword_no_cross_word
    char output[1024];
    String input = S("*a b*c");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>*a b*c</p>")));
    return 0;
}

TEST(punct_flanked_spans_space) { // '(' before '*' is a boundary, not a word char: spans freely
    char output[1024];
    String input = S("(*foo bar*)");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>(<em>foo bar</em>)</p>")));
    return 0;
}

TEST(unicode_punct_flanked_spans_space) { // em-dash before '*', curly quote after: Unicode punct is a boundary
    char output[1024];
    String input = S("blah\xE2\x80\x94*Some Dude*\xE2\x80\x9D");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>blah\xE2\x80\x94<em>Some Dude</em>\xE2\x80\x9D</p>")));
    return 0;
}

TEST(boundary_open_spans_space) { // a word-boundary opener still emphasises across spaces
    char output[1024];
    String input = S("*foo bar*");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><em>foo bar</em></p>")));
    return 0;
}

TEST(dangling_opener_literal) { // leftover opener (closer consumed by inner pair) -> literal
    char output[1024];
    String input = S("_a _b_");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>_a <em>b</em></p>")));
    return 0;
}

TEST(dangling_two_openers_literal) { // two leftover openers both go literal
    char output[1024];
    String input = S("_a _b _c_");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>_a _b <em>c</em></p>")));
    return 0;
}

TEST(space_after_opener_literal) { // space after the run blocks opening
    char output[1024];
    String input = S("foo* bar");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>foo* bar</p>")));
    return 0;
}

TEST(indented_list_marker_is_code) { // B6: 4-space indent wins over list marker
    char output[1024];
    String input = S("    * item");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<pre><code>* item\n</code></pre>")));
    return 0;
}

TEST(setext_only_after_paragraph) { // B7: '---' after a list line is an hr
    char output[1024];
    String input = S("* a\n---");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<ul>\n  <li>a</li>\n</ul>\n\n<hr />")));
    return 0;
}

TEST(link_def_false_positive) { // B8: prose shaped like a def must survive
    char output[1024];
    String input = S("[word]: rest of sentence");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>[word]: rest of sentence</p>")));
    return 0;
}

TEST(inline_link_title) { // B9: title must not leak into href
    char output[1024];
    String input = S("see [a](/u \"t\")");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>see <a href=\"/u\" title=\"t\">a</a></p>")));
    return 0;
}

// Token-parser regression: an inline construct mid-paragraph must not swallow
// the text that follows it. The "(url) trailing" bytes are one TEXT token; the
// resolver consumes only the link span and keeps the straddling token's tail.
TEST(link_trailing_text) {
    char output[1024];
    String input = S("[a](u) trailing text here");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><a href=\"u\">a</a> trailing text here</p>")));
    return 0;
}

TEST(link_surrounded_text) {
    char output[1024];
    String input = S("before [a](u) after");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>before <a href=\"u\">a</a> after</p>")));
    return 0;
}

TEST(image_trailing_text) {
    char output[1024];
    String input = S("![a](u) tail");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><img src=\"u\" alt=\"a\" /> tail</p>")));
    return 0;
}

TEST(link_title_trailing_text) {
    char output[1024];
    String input = S("[a](/u \"t\"), then more");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><a href=\"/u\" title=\"t\">a</a>, then more</p>")));
    return 0;
}

// A blockquote closes on a blank line; the following paragraph is its own block.
// (Regressed when the blank-line token guard was wrong.)
TEST(blockquote_closed_by_blank) {
    char output[1024];
    String input = S("> q\n\nafter");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<blockquote>\n  <p>q</p>\n</blockquote>\n\n<p>after</p>")));
    return 0;
}

TEST(header_inline_content) { // B10: headers parse inline constructs
    char output[1024];
    String input = S("# *T*");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<h1><em>T</em></h1>")));
    return 0;
}

TEST(header_closing_hashes) { // B10: trailing '#' run is stripped
    char output[1024];
    String input = S("## T ##");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<h2>T</h2>")));
    return 0;
}

// Large/adversarial inputs: mm_to_html must provision enough memory (B11, the
// mmap arena) and the parser must not recurse per nesting level (loop rewrite).
static char g_big_in[1 << 20];
static char g_big_out[4 << 20];

TEST(node_dense_input) { // B11: 64KB of tiny list items
    isize n = 0;
    while (n + 4 <= (isize)(64 * 1024)) {
        g_big_in[n++] = '*'; g_big_in[n++] = ' ';
        g_big_in[n++] = 'a'; g_big_in[n++] = '\n';
    }
    String input = {(u8 *)g_big_in, n};
    isize len = mm_to_html(input, g_big_out, sizeof(g_big_out), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_starts_with(str_from_cstr(g_big_out), S("<ul>\n  <li>a</li>\n")));
    return 0;
}

TEST(deep_blockquote_nesting) { // 50k '>' markers: no per-level recursion/recopy
    isize depth = 50 * 1000;
    for (isize k = 0; k < depth; k++) g_big_in[k] = '>';
    g_big_in[depth] = 'x';
    String input = {(u8 *)g_big_in, depth + 1};
    isize len = mm_to_html(input, g_big_out, sizeof(g_big_out), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_starts_with(str_from_cstr(g_big_out), S("<blockquote>")));
    return 0;
}

TEST(container_depth_limit) {
    isize n = 0;
    for (int i = 0; i < 32; i += 1) { g_big_in[n++] = '>'; g_big_in[n++] = ' '; }
    g_big_in[n++] = 'x'; g_big_in[n++] = '\n';
    for (int i = 0; i < 33; i += 1) { g_big_in[n++] = '>'; g_big_in[n++] = ' '; }
    g_big_in[n++] = 'y';
    char arena[32768];
    MmDoc *doc = mm_parse((String){(u8 *)g_big_in, n}, arena, sizeof arena, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    isize out = mm_render_html(doc, g_big_out, sizeof g_big_out, MM_HTML_FRAGMENT);
    ASSERT(out > 0);
    int literal = 0;
    for (isize i = 0; i + 6 <= out; i += 1)
        if (str_eq((String){(u8 *)g_big_out + i, 6}, S("&gt; y"))) literal = 1;
    ASSERT(literal); // excess marker stayed paragraph text
    return 0;
}

TEST(parse_scratch_oom) {
    char input[900], arena[4096];
    for (isize i = 0; i < (isize)sizeof input; i += 1) input[i] = 'a';
    // Plain text needs no token array; a special byte forces the scratch path
    // this test is meant to exhaust.
    ASSERT(mm_parse((String){(u8 *)input, sizeof input}, arena, sizeof arena, MM_DIALECT_MARKDOWN) != NULL);
    input[450] = '*';
    ASSERT(mm_parse((String){(u8 *)input, sizeof input}, arena, sizeof arena, MM_DIALECT_MARKDOWN) == NULL);
    return 0;
}

// Lookahead must stay bounded on bracket, brace and unclosed-HTML-block
// pile-ups. Before the recorded bracket pairs, the brace allowance and the
// close-tag trace these took from seconds to longer than a test run: a hang
// here is the failure.
TEST(lookahead_bounded) {
    static const struct { const char *unit, *tail; int tail_per_unit, units; } cases[] = {
        {"![{", "", 0, 0}, {"{![", "", 0, 0},
        {"![{", "}]}]}]", 0, 0}, {"{![", "}]}]}]", 0, 0},
        {"![{", "]}", 1, 0}, {"[{", "]}", 1, 0},
        {"[", "]", 1, 0}, {"[a ", "", 0, 0}, {"[a [b] ", "", 0, 0}, {"[a {b} ", "]", 0, 0},
        {"*a ", "a*", 0, 0}, {"_a ", "a_", 0, 0},
        {"<div>\n\n", "", 0, 40000}, {"<div>\n\n<p>\n\n", "", 0, 20000},
        {"<div>\nx\n\n", "", 0, 40000},
    };
    static char arena[1 << 23];
    enum { UNITS = 4000 };
    for (isize c = 0; c < countof(cases); c += 1) {
        isize n = 0;
        String unit = str_from_cstr(cases[c].unit), tail = str_from_cstr(cases[c].tail);
        int units = cases[c].units ? cases[c].units : UNITS;
        for (int i = 0; i < units; i += 1) { mem_copy(g_big_in + n, unit.data, unit.len); n += unit.len; }
        for (int i = 0; i < (cases[c].tail_per_unit ? units : 1); i += 1) {
            mem_copy(g_big_in + n, tail.data, tail.len);
            n += tail.len;
        }
        g_big_in[n++] = '\n';
        for (int cm = 0; cm < 2; cm += 1)
            ASSERT(mm_parse((String){(u8 *)g_big_in, n}, arena, sizeof arena,
                            cm ? MM_DIALECT_COMMONMARK : MM_DIALECT_MARKDOWN) != NULL);
    }
    return 0;
}

TEST(repeated_render_refs) {
    char arena[16384], one[1024], two[1024];
    MmDoc *doc = mm_parse(S("[a][x]\n\n[x]: /u"), arena, sizeof arena, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    Arena *a = doc->arena;
    // First render with the arena artificially full: the ref table cannot be
    // built, so the render fails (-1) without caching it or corrupting arena
    // state (a doc with refs renders wrong without the table).
    u8 *saved = a->ptr;
    a->ptr = a->base + a->size - 1;
    ASSERT(mm_render_html(doc, one, sizeof one, MM_HTML_FRAGMENT) == -1);
    ASSERT(a->ptr == a->base + a->size - 1 && !a->oom && doc->refs == NULL);
    a->ptr = saved;
    // With room, render succeeds and caches the ref table on the doc; repeat
    // renders reuse it — identical output, and no further arena allocation.
    isize n1 = mm_render_html(doc, one, sizeof one, MM_HTML_FRAGMENT);
    ASSERT(n1 > 0 && doc->refs != NULL);
    u8 *after = a->ptr;
    isize n2 = mm_render_html(doc, two, sizeof two, MM_HTML_FRAGMENT);
    ASSERT(n2 == n1 && str_eq((String){(u8 *)one, n1}, (String){(u8 *)two, n2}));
    ASSERT(a->ptr == after); // cached: the second render allocated nothing
    return 0;
}

TEST(arena_title_escaping) {
    char arena[16384], out[512];
    MmDoc *doc = mm_parse(S("[r]: /u 'one\ntwo <&\"'\n\n[r] ![r]\n"),
                          arena, sizeof arena, MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL);
    isize len = mm_render_html(doc, out, sizeof out, MM_HTML_FRAGMENT);
    ASSERT(doc->esc_bits != NULL);
    ASSERT(out_eq(out, len, "<p><a href=\"/u\" title=\"one\ntwo &lt;&amp;&quot;\">r</a> "
                            "<img src=\"/u\" alt=\"r\" title=\"one\ntwo &lt;&amp;&quot;\" /></p>"));
    return 0;
}

static char review_arena[1 << 23];

TEST(consecutive_quoted_definitions) {
    String unit = S("> [x]: /u\n");
    enum { DEFS = 16000 };
    for (int i = 0; i < DEFS; i++) mem_copy(g_big_in + i * unit.len, unit.data, unit.len);
    MmDoc *doc = mm_parse((String){(u8 *)g_big_in, DEFS * unit.len}, review_arena, sizeof review_arena,
                          MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL);
    int defs = 0;
    for (isize i = 0; i < doc->node_count; i++) defs += doc->nodes[i].type == MM_NODE_REF_DEF;
    ASSERT(defs == DEFS && doc->ref_def_count == defs);
    return 0;
}

TEST(format_unsafe_wrap_starts) {
    enum { DASHES = 80000 };
    isize n = 0;
    g_big_in[n++] = 'a';
    for (int i = 0; i < DASHES; i++) { g_big_in[n++] = ' '; g_big_in[n++] = '-'; }
    g_big_in[n++] = '\n';
    String input = {(u8 *)g_big_in, n};
    for (int cm = 0; cm < 2; cm++) {
        MmDoc *doc = mm_parse(input, review_arena, sizeof review_arena,
                              cm ? MM_DIALECT_COMMONMARK : MM_DIALECT_MARKDOWN);
        ASSERT(doc != NULL);
        isize len = mm_render_fmt(doc, g_big_out, sizeof g_big_out);
        ASSERT(len == n && str_eq(input, ((String){(u8 *)g_big_out, len})));
    }
    // Back up to the last safe start, keep the quote prefix, and preserve the hard break.
#define TEN_DASHES " - - - - - - - - - -"
#define FIFTY_DASHES TEN_DASHES TEN_DASHES TEN_DASHES TEN_DASHES TEN_DASHES
    MmDoc *doc = mm_parse(S("> before safe" FIFTY_DASHES " end  \n> after\n"),
                          review_arena, sizeof review_arena, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    isize len = mm_render_fmt(doc, g_big_out, sizeof g_big_out);
    ASSERT(out_eq(g_big_out, len, "> before\n> safe" FIFTY_DASHES "\n> end  \n> after\n"));
#undef FIFTY_DASHES
#undef TEN_DASHES
    return 0;
}

TEST(render_required_cache_precedes_optional_bitmap) {
    u8 arena[16384];
    char out[1024];
    MmDoc *doc = mm_parse(S("[x]\n\n[x]: /u\n"), arena, sizeof(arena), MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    Arena *a = doc->arena;
    u8 *head = a->ptr;
    Arena plan = *a;
    ASSERT(arena_alloc_tail_nozero(&plan, sizeof(LinkRef)) != NULL);
    a->ptr = plan.end; // enough for required references only, not both caches
    isize len = mm_render_html(doc, out, sizeof(out), MM_HTML_FRAGMENT);
    ASSERT(out_eq(out, len, "<p><a href=\"/u\">x</a></p>"));
    ASSERT(doc->refs != NULL && doc->esc_bits == NULL && !a->oom && a->end == a->ptr);
    LinkRef *refs = doc->refs;
    u8 *end = a->end;
    ASSERT(mm_render_html(doc, out, sizeof(out), MM_HTML_FRAGMENT) == len);
    ASSERT(a->end == end && doc->refs == refs && doc->esc_bits == NULL && !a->oom);
    a->ptr = head;
    ASSERT(mm_render_html(doc, out, sizeof(out), MM_HTML_FRAGMENT) == len);
    ASSERT(doc->refs == refs && doc->esc_bits != NULL && !a->oom);
    return 0;
}

TEST(render_reference_cache_partial_failure_rollback) {
    const String sources[] = {
        S("[x] [y]\n\n[x]: /u\n[y]: /v\n"),
        S("> [a\n> b]: /u \"t\n> s\"\n>\n> [a b]\n"),
    };
    for (isize c = 0; c < countof(sources); c += 1) {
        u8 arena[32768];
        char one[2048], two[2048];
        MmDoc *doc = mm_parse(sources[c], arena, sizeof(arena), MM_DIALECT_COMMONMARK);
        ASSERT(doc != NULL);
        Arena *a = doc->arena;
        u8 *head = a->ptr, *end = a->end;
        Arena plan = *a;
        ASSERT(arena_alloc_tail_nozero(&plan, sizeof(LinkRef)) != NULL);
        a->ptr = plan.end;
        // One record fits; either the second record or reconstructed fields
        // fail. No partial table or optional bitmap may be published.
        ASSERT(mm_render_html(doc, one, sizeof(one), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK) == -1);
        ASSERT(a->end == end && a->ptr == plan.end && !a->oom);
        ASSERT(doc->refs == NULL && doc->esc_bits == NULL);
        a->ptr = head;
        isize len = mm_render_html(doc, one, sizeof(one), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
        ASSERT(len > 0 && doc->refs != NULL && doc->esc_bits != NULL);
        end = a->end;
        ASSERT(mm_render_html(doc, two, sizeof(two), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK) == len);
        ASSERT(a->end == end && !a->oom);
        ASSERT(str_eq((String){(u8 *)one, len}, (String){(u8 *)two, len}));
        a->oom = 1;
        ASSERT(mm_render_html(doc, two, sizeof(two), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK) == -1);
        ASSERT(a->oom && a->end == end); // do not clear an error predating render
        a->oom = 0;
    }
    return 0;
}

TEST(format_and_dump_failure_scopes_preserve_caches) {
    u8 arena[65536];
    char html[2048], fmt[2048], dump[2048], retry[2048];
    MmDoc *doc = mm_parse(S("> [x](/u \"a\n> b\") [Foo\n> bar]\n>\n> [Foo bar]: /v \"t\n> s\"\n"),
                          arena, sizeof(arena), MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL);
    isize html_len = mm_render_html(doc, html, sizeof(html), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
    isize fmt_len = mm_render_fmt(doc, fmt, sizeof(fmt));
    isize dump_len = mm_ast_dump(doc, dump, sizeof(dump));
    ASSERT(html_len > 0 && fmt_len > 0 && dump_len > 0);
    Arena *a = doc->arena;
    u8 *head = a->ptr, *end = a->end;
    LinkRef *refs = doc->refs;
    const u64 *esc = doc->esc_bits;
    ASSERT(refs != NULL && esc != NULL);
    for (isize room = 0; room <= 32; room += 16) {
        a->ptr = end - room;
        ASSERT(mm_render_fmt(doc, retry, sizeof(retry)) == -1);
        ASSERT(a->end == end && a->ptr == end - room && !a->oom);
        ASSERT(mm_ast_dump(doc, retry, sizeof(retry)) == -1);
        ASSERT(a->end == end && a->ptr == end - room && !a->oom);
        ASSERT(doc->refs == refs && doc->esc_bits == esc);
    }
    a->ptr = head;
    a->oom = 1;
    ASSERT(mm_render_fmt(doc, retry, sizeof(retry)) == -1 && a->oom && a->end == end);
    ASSERT(mm_ast_dump(doc, retry, sizeof(retry)) == -1 && a->oom && a->end == end);
    a->oom = 0;
    ASSERT(mm_render_fmt(doc, retry, 1) == -1 && !a->oom && a->end == end);
    ASSERT(mm_ast_dump(doc, retry, 1) == -1 && !a->oom && a->end == end);
    ASSERT(mm_render_fmt(doc, retry, sizeof(retry)) == fmt_len);
    ASSERT(str_eq((String){(u8 *)fmt, fmt_len}, (String){(u8 *)retry, fmt_len}));
    ASSERT(mm_ast_dump(doc, retry, sizeof(retry)) == dump_len);
    ASSERT(str_eq((String){(u8 *)dump, dump_len}, (String){(u8 *)retry, dump_len}));
    ASSERT(mm_render_html(doc, retry, sizeof(retry), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK) == html_len);
    ASSERT(str_eq((String){(u8 *)html, html_len}, (String){(u8 *)retry, html_len}));
    ASSERT(a->ptr == head && a->end == end && doc->refs == refs && doc->esc_bits == esc);
    return 0;
}

// Every too-small buffer, NULL included, fails cleanly: after an overflow the
// whitespace-hoisting path must not index before the buffer's start.
TEST(dump_too_small_buffer_fails_cleanly) {
    static u8 arena[1 << 16];
    static char full[1024], small[1024];
    const char *inputs[] = {"a *b* [ c](/u) **d**\n", "x _ y_\n"};
    for (isize k = 0; k < 2; k += 1) {
        MmDoc *doc = mm_parse(str_from_cstr(inputs[k]), arena, sizeof(arena), MM_DIALECT_MARKDOWN);
        ASSERT(doc != NULL);
        isize len = mm_ast_dump(doc, full, sizeof(full));
        ASSERT(len > 0);
        ASSERT(mm_ast_dump(doc, NULL, 0) == -1);
        for (isize cap = 0; cap < len; cap += 1) ASSERT(mm_ast_dump(doc, small, cap) == -1);
        ASSERT(mm_ast_dump(doc, small, len) == len);
    }
    return 0;
}

TEST(dump_without_definitions_needs_no_sorting_scratch) {
    u8 arena[4096];
    char one[256], two[256];
    MmDoc *doc = mm_parse(S("plain text\n"), arena, sizeof(arena), MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    isize len = mm_ast_dump(doc, one, sizeof(one));
    ASSERT(len > 0);
    u8 *head = doc->arena->ptr, *end = doc->arena->end;
    doc->arena->ptr = end;
    ASSERT(mm_ast_dump(doc, two, sizeof(two)) == len);
    ASSERT(str_eq((String){(u8 *)one, len}, (String){(u8 *)two, len}));
    ASSERT(doc->arena->end == end && !doc->arena->oom);
    doc->arena->ptr = head;
    return 0;
}

TEST(repeated_render_chunked_ref_fields) {
    char arena[32768], one[1024], two[1024];
    MmDoc *doc = mm_parse(S("[Foo\n  bar]: /url \"a\nb\"\n\n[Foo bar]\n"),
                          arena, sizeof arena, MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL);
    isize n1 = mm_render_html(doc, one, sizeof one, MM_HTML_COMMONMARK);
    ASSERT(n1 > 0 && doc->refs != NULL);
    u8 *end = doc->arena->end;
    isize n2 = mm_render_html(doc, two, sizeof two, MM_HTML_COMMONMARK);
    ASSERT(n1 == n2 && str_eq((String){(u8 *)one, n1}, (String){(u8 *)two, n2}));
    ASSERT(doc->arena->end == end);
    n1 = mm_render_fmt(doc, one, sizeof one);
    n2 = mm_render_fmt(doc, two, sizeof two);
    ASSERT(n1 > 0 && n1 == n2 && doc->arena->end == end);
    return 0;
}

// An arena too small to hold the parse result must fail cleanly rather than
// write past it. The flat array now comes out of the same arena as the parse,
// so this is mm_parse's own failure path.
TEST(parse_arena_too_small_for_result) {
    char input[1024], arena[600];
    isize n = 0;
    for (int i = 0; i < 20; i += 1) {
        input[n++] = '['; input[n++] = 'x'; input[n++] = ']'; input[n++] = ':'; input[n++] = ' ';
        input[n++] = '/'; input[n++] = 'u'; input[n++] = '\n';
    }
    String in = {(u8 *)input, n};
    ASSERT(mm_parse(in, arena, sizeof arena, MM_DIALECT_MARKDOWN) == NULL);
    return 0;
}

TEST(deep_emphasis_nesting) { // "*a"*10k + "*": no per-level recursion
    isize pairs = 10 * 1000;
    isize n = 0;
    for (isize k = 0; k < pairs; k++) { g_big_in[n++] = '*'; g_big_in[n++] = 'a'; }
    g_big_in[n++] = '*';
    String input = {(u8 *)g_big_in, n};
    isize len = mm_to_html(input, g_big_out, sizeof(g_big_out), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    return 0;
}

// =============================================================================
// Dialect-specific rendering helpers and syntax cases
// =============================================================================

// The Markdown dialect, which is what almost every test here pins.
static int check_dialect(const char *in, const char *expected, MmParseMode dialect) {
    char output[4096];
    String input = str_from_cstr(in);
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, dialect);
    if (len < 0) {
        eprint(S("mm_to_html failed for: ")); eprint_cstr(in); eprint(S("\n"));
        return 1;
    }
    if (!out_eq(output, len, expected)) {
        eprint(S("input:    ")); eprint_cstr(in);
        eprint(S("\nexpected: ")); eprint_cstr(expected);
        eprint(S("\nactual:   ")); eprint_cstr(output); eprint(S("\n"));
        return 1;
    }
    return 0;
}

static int check_html(const char *in, const char *expected) {
    return check_dialect(in, expected, MM_DIALECT_MARKDOWN);
}

// The CommonMark dialect. Used where the two dialects genuinely differ, so both
// answers stay pinned rather than one silently replacing the other.
static int check_html_cm(const char *in, const char *expected) {
    return check_dialect(in, expected, MM_DIALECT_COMMONMARK);
}

TEST(html_block_closer_level) {
    int failed = 0;
    // Like a fence: the block ends at its closing tag, indented no more than the opening one.
    failed += check_html("<div>\n    <div>\n    foo\n    </div>\n\n    *bar*\n</div>\n\n*p*",
        "<div>\n    <div>\n    foo\n    </div>\n\n    *bar*\n</div>\n\n<p><em>p</em></p>");
    failed += check_html("<div>\n\t<div>\n\n\t</div>\n  <div>\n\n  </div>\n</div>\n\n*p*",
        "<div>\n\t<div>\n\n\t</div>\n  <div>\n\n  </div>\n</div>\n\n<p><em>p</em></p>");
    failed += check_html("  <div>\n    <div>\n\n    </div>\n  </div>\n\n*p*",
        "<div>\n    <div>\n\n    </div>\n  </div>\n\n<p><em>p</em></p>");
    failed += check_html("  <div>\na\n\nb\n</div>\n\n*p*", "<div>\na\n\nb\n</div>\n\n<p><em>p</em></p>");
    // One line holds a whole block, wherever its closer is.
    failed += check_html("<div>a</div>\n\n*p*", "<div>a</div>\n\n<p><em>p</em></p>");
    // A deeper closer is not the block's: unclosed, it ends at the first blank line.
    failed += check_html("<div>\na\n  </div>\n\n*p*", "<div>\na\n  </div>\n\n<p><em>p</em></p>");
    // Nested tags on one level are not told apart: the first closer ends the block.
    failed += check_html("<div>\n<div>\n</div>\n</div>\n\n*p*",
        "<div>\n<div>\n</div>\n\n</div>\n\n<p><em>p</em></p>");
    // Openers at different depths do not share a remembered closer.
    failed += check_html("<div>\n\n  <div>\n\nx\n\n  </div>\n\n*p*",
        "<div>\n\n<div>\n\nx\n\n  </div>\n\n<p><em>p</em></p>");
    return failed;
}

TEST(cm_destination_boundaries) {
    int failed = 0;
    failed += check_html("[a\\`](/u) `b`", "<p><a href=\"/u\">a`</a> <code>b</code></p>");
    failed += check_html_cm("[a\\`](/u) `b`", "<p><a href=\"/u\">a`</a> <code>b</code></p>");
    failed += check_html_cm("- [\n- [a]: /u\n\n[a]",
        "<ul>\n  <li>[</li>\n  <li></li>\n</ul>\n\n<p><a href=\"/u\">a</a></p>");
    failed += check_html("[a](b( c))", "<p><a href=\"b(%20c)\">a</a></p>");
    failed += check_html("[x](a( [y](b)", "<p>[x](a( <a href=\"b\">y</a></p>");
    failed += check_html_cm("> - [[\n> - [a\\[b]: u\n\n[a\\[b]",
        "<blockquote>\n  <ul>\n    <li>[[</li>\n    <li></li>\n  </ul>\n</blockquote>\n\n<p><a href=\"u\">a[b</a></p>");
    // A missing outer delimiter must leave complete inner constructs intact.
    failed += check_html_cm("[x](a[y](b)", "<p>[x](a<a href=\"b\">y</a></p>");
    failed += check_html_cm("a <!-- x <?ok?>", "<p>a &lt;!-- x <?ok?></p>");
    failed += check_html_cm("a <!-- x\ny --> b", "<p>a <!-- x\ny --> b</p>");
    failed += check_html_cm("![*a* ![b](u)](v) [c](w)",
                            "<p><img src=\"v\" alt=\"a b\" /> <a href=\"w\">c</a></p>");
    // No blank inside a bare destination, even within parentheses.
    failed += check_html_cm("[x](foo(a b))", "<p>[x](foo(a b))</p>");
    failed += check_html_cm("[x](foo(a\tb))", "<p>[x](foo(a\tb))</p>");
    failed += check_html_cm("[x](foo(a(b)c))", "<p><a href=\"foo(a(b)c)\">x</a></p>");
    failed += check_html_cm("[x](a\\(b)", "<p><a href=\"a(b\">x</a></p>");
    // No unescaped '<' inside the angle form.
    failed += check_html_cm("[x](<a<b>)", "<p>[x](&lt;a<b>)</p>");
    // This HTML mode decodes only Markdown's escapes, so the backslash shows in the href.
    failed += check_html_cm("[x](<a\\<b>)", "<p><a href=\"a%5C%3Cb\">x</a></p>");
    // A title needs whitespace before it.
    failed += check_html_cm("[x](<u>\"t\")", "<p>[x](<u>\"t\")</p>");
    failed += check_html_cm("[x](<u>\t\"t\")", "<p><a href=\"u\" title=\"t\">x</a></p>");
    failed += check_html_cm("[x](<u>\n\"t\")", "<p><a href=\"u\" title=\"t\">x</a></p>");
    // A rejected destination still leaves a defined shortcut, and definitions follow the same rules.
    failed += check_html_cm("[x](foo(a b))\n\n[x]: /u", "<p><a href=\"/u\">x</a>(foo(a b))</p>");
    failed += check_html_cm("[x]: /a(b c)", "<p>[x]: /a(b c)</p>");
    failed += check_html_cm("[x]: <a<b>", "<p>[x]: &lt;a<b></p>");
    failed += check_html_cm("> [x]: /a(b c)", "<blockquote>\n  <p>[x]: /a(b c)</p>\n</blockquote>");
    // Markdown keeps its own rules.
    failed += check_html("[x](<u>\"t\")", "<p><a href=\"u\" title=\"t\">x</a></p>");
    return failed;
}

// Match HTML tokens without imposing a particular indentation policy.
static b32 table_test_contains(String haystack, String needle) {
    if (needle.len > haystack.len) return 0;
    for (isize i = 0; i <= haystack.len - needle.len; i += 1)
        if (str_eq(str_slice(haystack, i, needle.len), needle)) return 1;
    return 0;
}

static int table_test_count(String haystack, String needle) {
    int count = 0;
    for (isize i = 0; i <= haystack.len - needle.len; i += 1)
        if (str_eq(str_slice(haystack, i, needle.len), needle)) count += 1;
    return count;
}

TEST(pipe_tables_render_and_round_trip) {
    const String input = S("| Left | Mid | Right | Plain |\n"
                           "| :--- | :---: | ---: | --- |\n"
                           "| **bold** | a\\|b | `c\\|d` | x |\n"
                           "| short | row |\n"
                           "| 1 | 2 | 3 | 4 | discarded |\n"
                           "after table\n");
    u8 arena1[65536], arena2[65536];
    char html1[8192], html2[8192], formatted[8192];
    MmDoc *doc = mm_parse(input, arena1, sizeof arena1, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    isize n1 = mm_render_html(doc, html1, sizeof html1, MM_HTML_FRAGMENT);
    ASSERT(n1 > 0);
    String html = {(u8 *)html1, n1};
    ASSERT(table_test_contains(html, S("<table>")));
    ASSERT(table_test_contains(html, S("<thead>")));
    ASSERT(table_test_contains(html, S("<tbody>")));
    ASSERT(table_test_contains(html, S("align=\"left\"")));
    ASSERT(table_test_contains(html, S("align=\"center\"")));
    ASSERT(table_test_contains(html, S("align=\"right\"")));
    ASSERT(table_test_contains(html, S("<strong>bold</strong>")));
    ASSERT(table_test_contains(html, S("a|b")));
    ASSERT(table_test_contains(html, S("<code>c|d</code>")));
    ASSERT(table_test_count(html, S("<th")) == 5); // thead plus four headers
    ASSERT(table_test_count(html, S("<td")) == 12); // missing padded, excess dropped
    ASSERT(!table_test_contains(html, S("discarded")));
    ASSERT(table_test_contains(html, S("<p>after table</p>")));

    // A short destination must fail without writing beyond it; rendering the
    // same document again must still succeed.
    char small[18];
    mem_zero(small, sizeof small);
    small[16] = 'X';
    small[17] = 'Y';
    ASSERT(mm_render_html(doc, small, 16, MM_HTML_FRAGMENT) == -1);
    ASSERT(small[16] == 'X' && small[17] == 'Y');
    isize retry = mm_render_html(doc, html2, sizeof html2, MM_HTML_FRAGMENT);
    ASSERT(retry == n1 && str_eq(html, ((String){(u8 *)html2, retry})));

    isize nf = mm_render_fmt(doc, formatted, sizeof formatted);
    ASSERT(nf > 0);
    // The tree and formatter retain excess source cells even though HTML
    // renders only the header width.
    ASSERT(table_test_contains(((String){(u8 *)formatted, nf}), S("discarded")));
    MmDoc *again = mm_parse((String){(u8 *)formatted, nf}, arena2, sizeof arena2,
                            MM_DIALECT_MARKDOWN);
    ASSERT(again != NULL);
    isize n2 = mm_render_html(again, html2, sizeof html2, MM_HTML_FRAGMENT);
    ASSERT(n2 == n1 && str_eq(html, ((String){(u8 *)html2, n2})));
    return 0;
}

TEST(pipe_table_escaped_pipe_raw_fields) {
    const String input = S("| Links | Images | HTML |\n"
                           "| --- | --- | --- |\n"
                           "| [a\\|b](u\\|v \"t\\|y\") | ![x\\|y](url) | <i title=\"r\\|s\">raw</i> |\n");
    u8 arena[65536];
    char html[4096];
    MmDoc *doc = mm_parse(input, arena, sizeof arena, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    isize n = mm_render_html(doc, html, sizeof html, MM_HTML_FRAGMENT);
    ASSERT(n > 0);
    String out = {(u8 *)html, n};
    ASSERT(table_test_contains(out, S("href=\"u%7Cv\"")));
    ASSERT(table_test_contains(out, S("title=\"t|y\"")));
    ASSERT(table_test_contains(out, S("alt=\"x|y\"")));
    ASSERT(table_test_contains(out, S("<i title=\"r|s\">raw</i>")));
    char formatted[4096], dump1[4096], dump2[4096];
    isize nf = mm_render_fmt(doc, formatted, sizeof formatted);
    ASSERT(nf > 0);
    ASSERT(table_test_contains(((String){(u8 *)formatted, nf}), S("<i title=\"r\\|s\">raw</i>")));
    u8 arena2[65536];
    MmDoc *again = mm_parse((String){(u8 *)formatted, nf}, arena2, sizeof arena2,
                            MM_DIALECT_MARKDOWN);
    ASSERT(again != NULL);
    isize nd1 = mm_ast_dump(doc, dump1, sizeof dump1);
    isize nd2 = mm_ast_dump(again, dump2, sizeof dump2);
    ASSERT(nd1 > 0 && nd1 == nd2 && str_eq(((String){(u8 *)dump1, nd1}),
                                           ((String){(u8 *)dump2, nd2})));
    return 0;
}

TEST(pipe_tables_recognition_and_dialects) {
    const char *invalid[] = {
        "a | b\n--- | --- | ---\n",
        "a | b\n--- | nope\n",
        "a | b\n---\n",
        "not a table\n:---:\n",
        "# heading | text\n--- | ---\n",
    };
    char out[4096];
    for (isize i = 0; i < countof(invalid); i += 1) {
        isize n = mm_to_html(str_from_cstr(invalid[i]), out, sizeof out,
                             MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
        ASSERT(n > 0 && !table_test_contains(((String){(u8 *)out, n}), S("<table>")));
    }
    const String input = S("a | b\n--- | ---\nx | y\n");
    isize n = mm_to_html(input, out, sizeof out, MM_HTML_FRAGMENT, MM_DIALECT_COMMONMARK);
    ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<table>")));
    for (MmParseMode d = MM_PARSE_MARKDOWN; d <= MM_PARSE_COMMONMARK; d++) {
        n = mm_to_html(input, out, sizeof out, MM_HTML_FRAGMENT, d | MM_PARSE_NO_TABLE);
        ASSERT(n > 0 && !table_test_contains(((String){(u8 *)out, n}), S("<table>")));
    }
    n = mm_to_html(S("- | h |\n  | - |\n  | body |\n  ~~~lang|x\n  code\n  ~~~\n"),
                   out, sizeof out, MM_HTML_FRAGMENT, MM_DIALECT_COMMONMARK);
    ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<td>body</td>")));
    ASSERT(table_test_contains(((String){(u8 *)out, n}), S("<pre><code")));
    // An escaped pipe alone is not a structural pipe: it starts a paragraph.
    n = mm_to_html(S("a | b\n--- | ---\nx\\|y\nnext\n"), out, sizeof out,
                   MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(n > 0);
    ASSERT(table_test_contains(((String){(u8 *)out, n}), S("</table>")));
    ASSERT(table_test_contains(((String){(u8 *)out, n}), S("<p>x\\|y\nnext</p>")));
    n = mm_to_html(S("| a |\n| - |\n# heading | text\n"), out, sizeof out,
                   MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<h1>heading | text</h1>")));
    if (check_html_cm("`a\\|b`", "<p><code>a\\|b</code></p>")) return 1;
    const char *definitions[] = {
        "[r]: /u|x\n--- | ---\n\n[r]",
        "a | b\n--- | ---\n[r]: /u|x\n\n[r]",
    };
    for (isize i = 0; i < countof(definitions); i++) {
        n = mm_to_html(str_from_cstr(definitions[i]), out, sizeof out,
                       MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
        ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<a href=\"/u%7Cx\">r</a>")));
    }
    n = mm_to_html(S("[r]: /u | x\n--- | ---\n"), out, sizeof out,
                   MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<th>[r]: /u</th>")));
    n = mm_to_html(S("a | b\n--- | ---\n```x|y\n{\nraw | content\n}\n"), out, sizeof out,
                   MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<td>```x</td>\n<td>y</td>")));
    ASSERT(table_test_contains(((String){(u8 *)out, n}), S("</table>\n\nraw | content")));
    return 0;
}

TEST(root_plain_dispatch_transitions) {
    // The direct root-text route must close indented code, retain setext
    // lookahead, and never steal content from an active raw block.
    const struct { const char *source; MmNodeType first, second; b32 cm_only; } cases[] = {
        {"    code\nAlpha\n---\n", MM_NODE_CODE_BLOCK, MM_NODE_HEADING, 0},
        {"Alpha\n---\n\nBeta\n", MM_NODE_HEADING, MM_NODE_PARAGRAPH, 0},
        {"```\nAlpha\n```\n\nBeta\n", MM_NODE_CODE_BLOCK, MM_NODE_PARAGRAPH, 1},
        {"<script>\nAlpha\n</script>\n\nBeta\n", MM_NODE_HTML_BLOCK, MM_NODE_PARAGRAPH, 0},
    };
    u8 arena[65536];
    for (int dialect = MM_DIALECT_MARKDOWN; dialect <= MM_DIALECT_COMMONMARK; dialect += 1) {
        for (isize c = 0; c < countof(cases); c += 1) {
            if (cases[c].cm_only && dialect != MM_DIALECT_COMMONMARK) continue;
            MmDoc *doc = mm_parse(str_from_cstr(cases[c].source), arena, sizeof arena, (MmParseMode)dialect);
            ASSERT(doc != NULL);
            ASSERT(doc->node_count > 1);
            ASSERT(doc->nodes[1].type == cases[c].first);
            i32 second = doc->nodes[1].skip;
            ASSERT(second > 1 && second < doc->node_count);
            ASSERT(doc->nodes[second].type == cases[c].second);
            ASSERT(doc->nodes[second].skip == doc->node_count);
        }
    }
    return 0;
}

// Full CommonMark mode: parser dialect and CommonMark HTML serialization together.
static int check_commonmark(const char *in, const char *expected) {
    char output[4096];
    String input = str_from_cstr(in);
    isize len = mm_to_html(input, output, sizeof(output),
                           (MmHtmlMode)(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK), MM_DIALECT_COMMONMARK);
    if (len <= 0) {
        eprint(S("mm_to_html failed for: ")); eprint_cstr(in); eprint(S("\n"));
        return 1;
    }
    if (!out_eq(output, len, expected)) {
        eprint(S("input:    ")); eprint_cstr(in);
        eprint(S("\nexpected: ")); eprint_cstr(expected);
        eprint(S("\nactual:   ")); eprint_cstr(output); eprint(S("\n"));
        return 1;
    }
    return 0;
}

// The slash in \& is discarded, but that ampersand must remain literal even
// when its following bytes spell an entity. A separate source-backed node
// preserves this distinction without a per-TEXT renderer flag check (#14).
TEST(cm_escaped_ampersand_provenance) {
    if (check_commonmark("\\&ouml; &ouml; \\&#35; \\&amp;",
                         "<p>&amp;ouml; ö &amp;#35; &amp;amp;</p>\n")) return 1;
    if (check_commonmark("![\\&ouml;](/u) [\\&amp;](/v)",
        "<p><img src=\"/u\" alt=\"&amp;ouml;\" /> <a href=\"/v\">&amp;amp;</a></p>\n")) return 1;
    if (check_commonmark("`\\&ouml;` \\\\&ouml;",
                         "<p><code>\\&amp;ouml;</code> \\ö</p>\n")) return 1;
    const char *input = "\\&ouml;";
    char arena[65536];
    MmDoc *doc = mm_parse(str_from_cstr(input), arena, sizeof arena, MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL);
    ASSERT(doc->node_count == 4); // DOC, PARAGRAPH, escaped '&', literal suffix
    ASSERT(doc->nodes[2].type == MM_NODE_LITERAL_TEXT);
    ASSERT(doc->nodes[2].text_off == 1 && doc->nodes[2].text_len == 1);
    ASSERT(doc->nodes[3].type == MM_NODE_TEXT);
    doc = mm_parse(str_from_cstr(input), arena, sizeof arena, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    for (isize i = 0; i < doc->node_count; i += 1) ASSERT(doc->nodes[i].type != MM_NODE_LITERAL_TEXT);
    return 0;
}

TEST(cm_indent_cursor) {
    static const u8 tab[] = "\tX";
    for (isize col = 0; col < 4; col += 1) {
        IndentCursor c = {0, col, 0};
        cm_cursor_bytes(&c, tab, 2, 1);
        ASSERT(c.off == 1 && c.column == 4 && c.partial_tab == 0);
    }
    IndentCursor p = {0};
    ASSERT(cm_cursor_columns(&p, tab, 2, 2));
    ASSERT(p.off == 0 && p.column == 2 && p.partial_tab == 2);
    ASSERT(cm_cursor_columns(&p, tab, 2, 1));
    ASSERT(p.off == 0 && p.column == 3 && p.partial_tab == 1);
    ASSERT(cm_cursor_columns(&p, tab, 2, 1));
    ASSERT(p.off == 1 && p.column == 4 && p.partial_tab == 0);

    static const u8 space_tab[] = " \tX";
    IndentCursor s = {0};
    ASSERT(cm_cursor_columns(&s, space_tab, 3, 3));
    ASSERT(s.off == 1 && s.column == 3 && s.partial_tab == 1);
    cm_cursor_bytes(&s, space_tab, 3, 1);
    ASSERT(s.off == 2 && s.column == 4 && s.partial_tab == 0);
    return 0;
}

TEST(cm_quote_tab_columns) {
    static const u8 line[] = "\t>\tX";
    // A root tab puts '>' at column four, too deep; failure preserves the cursor.
    IndentCursor c = {0};
    ASSERT(!scan_quote_cm(&c, line, sizeof(line) - 1));
    ASSERT(c.off == 0 && c.column == 0 && c.partial_tab == 0);

    // In a container only three columns of that same tab may remain.
    c = (IndentCursor){0, 1, 3};
    ASSERT(scan_quote_cm(&c, line, sizeof(line) - 1));
    // Before '>' the entire tab is indent; after '>' only one column is padding.
    ASSERT(c.off == 2 && c.column == 6 && c.partial_tab == 2);
    return 0;
}

TEST(indented_code_blank_keeps_residual_ws) {
    // A whitespace-only line inside indented code keeps what it has past the
    // 4-column strip; the run is still dropped when it ends the block.
    if (check_commonmark("    chunk1\n      \n      chunk2\n",
                         "<pre><code>chunk1\n  \n  chunk2\n</code></pre>\n")) return 1;
    return check_commonmark("    a\n      \n", "<pre><code>a\n</code></pre>\n");
}

TEST(autolink_destination_backslash_cm) {
    // An autolink's destination is the URI as written: '\' is a literal byte to
    // percent-encode, not an escape marker. An inline link still resolves them.
    if (check_commonmark("<https://example.com?find=\\*>\n",
        "<p><a href=\"https://example.com?find=%5C*\">https://example.com?find=\\*</a></p>\n"))
        return 1;
    return check_commonmark("[a](/b\\*c)\n", "<p><a href=\"/b*c\">a</a></p>\n");
}

TEST(atx_closing_sequence_cm) {
    // A closing '#' run must be preceded by whitespace, or be the whole
    // content. Markdown.pl strips any trailing run, which the default keeps.
    if (check_commonmark("# foo#\n", "<h1>foo#</h1>\n")) return 1;
    if (check_html("# foo#", "<h1>foo</h1>")) return 1;
    if (check_commonmark("## foo ##\n", "<h2>foo</h2>\n")) return 1;
    if (check_commonmark("## ##\n", "<h2></h2>\n")) return 1;
    // An escaped '#' leaves the run not whitespace-preceded, so nothing is
    // stripped and the backslash resolves as an ordinary inline escape.
    return check_commonmark("# foo \\#\n", "<h1>foo #</h1>\n");
}

TEST(image_alt_text_cm) {
    static char arena[65536], fmt[256];
    MmDoc *doc = mm_parse(S("![[foo][id]](/u)"), arena, sizeof arena, MM_DIALECT_COMMONMARK);
    ASSERT(doc);
    isize n = mm_render_fmt(doc, fmt, sizeof fmt);
    ASSERT(n >= 0 && str_eq((String){(u8 *)fmt, n}, S("![[foo][id]](/u)\n")));
    if (check_commonmark("![[foo]](/u)\n",
                         "<p><img src=\"/u\" alt=\"[foo]\" /></p>\n")) return 1;
    if (check_commonmark("![[foo][id] ![bar][]](/u)\n",
                         "<p><img src=\"/u\" alt=\"[foo][id] ![bar][]\" /></p>\n")) return 1;
    if (check_commonmark("![[foo][id] ![bar][]](/u)\n\n[id]: /v\n[bar]: /w\n",
                         "<p><img src=\"/u\" alt=\"foo bar\" /></p>\n")) return 1;
    if (check_commonmark("![a ![b [c][id]][img] d](/u)\n\n[img]: /v\n",
                         "<p><img src=\"/u\" alt=\"a b [c][id] d\" /></p>\n")) return 1;
    // A CommonMark description is alt text: the text between the markup.
    if (check_commonmark("![foo *bar*](/u)\n",
                         "<p><img src=\"/u\" alt=\"foo bar\" /></p>\n")) return 1;
    if (check_commonmark("![foo [bar](/url)](/url2)\n",
                         "<p><img src=\"/url2\" alt=\"foo bar\" /></p>\n")) return 1;
    if (check_commonmark("![foo ![bar](/url)](/url2)\n",
                         "<p><img src=\"/url2\" alt=\"foo bar\" /></p>\n")) return 1;
    if (check_commonmark("![a `*b*`](/u)\n",
                         "<p><img src=\"/u\" alt=\"a *b*\" /></p>\n")) return 1;
    if (check_commonmark("![a <b>c</b>](/u)\n",
                         "<p><img src=\"/u\" alt=\"a &lt;b&gt;c&lt;/b&gt;\" /></p>\n")) return 1;
    if (check_commonmark("![&ouml; <http://x>](/u)\n",
                         "<p><img src=\"/u\" alt=\"ö http://x\" /></p>\n")) return 1;
    // A shortcut label cannot hold brackets, so this is no image.
    if (check_commonmark("![[foo]]\n", "<p>![[foo]]</p>\n")) return 1;
    // The Markdown dialect keeps the label literal -- the alt is the source.
    return check_html("![foo *bar*](/u)", "<p><img src=\"/u\" alt=\"foo *bar*\" /></p>");
}

// Descriptions nested past NEST_DEPTH_MAX stay literal: image 33 keeps its
// source as text, and every level above it drops only its own markup.
static int check_nested_image_alt(int levels) {
    static char in[4096], want[4096];
    isize n = 0, w = 0;
    for (int k = 0; k < levels; k += 1) { in[n++] = '!'; in[n++] = '['; }
    in[n++] = 'x';
    for (int k = 0; k < levels; k += 1) { mem_copy(in + n, "](/u)", 5); n += 5; }
    in[n++] = '\n';
    in[n] = 0;
    int literal = levels > NEST_DEPTH_MAX ? levels - NEST_DEPTH_MAX - 1 : 0;
    mem_copy(want, "<p><img src=\"/u\" alt=\"", 22); w = 22;
    for (int k = 0; k < literal; k += 1) { want[w++] = '!'; want[w++] = '['; }
    want[w++] = 'x';
    for (int k = 0; k < literal; k += 1) { mem_copy(want + w, "](/u)", 5); w += 5; }
    mem_copy(want + w, "\" /></p>\n", 9); w += 9;
    want[w] = 0;
    return check_commonmark(in, want);
}

TEST(image_alt_nesting_bound_cm) {
    if (check_nested_image_alt(2)) return 1;
    if (check_nested_image_alt(NEST_DEPTH_MAX + 1)) return 1;
    return check_nested_image_alt(256);
}

TEST(image_alt_flat_chunks_cm) {
    // No structure survives under the image: only its fields and text chunks.
    static char arena[65536];
    MmDoc *doc = mm_parse(S("![a *b* [c](/u) `d` <e>](/i)"), arena, sizeof arena, MM_DIALECT_COMMONMARK);
    ASSERT(doc);
    isize image = 0;
    while (image < doc->node_count && doc->nodes[image].type != MM_NODE_IMAGE) image += 1;
    ASSERT(image < doc->node_count);
    isize j = image + 1;
    ASSERT(doc->nodes[j].type == MM_NODE_URL);
    j = doc->nodes[j].skip;
    const char *want[] = {"a ", "b", " ", "c", " ", "d", " ", "<e>"};
    const u8 types[] = {MM_NODE_TEXT, MM_NODE_TEXT, MM_NODE_TEXT, MM_NODE_TEXT, MM_NODE_TEXT,
                        MM_NODE_LITERAL_TEXT, MM_NODE_TEXT, MM_NODE_LITERAL_TEXT};
    for (isize k = 0; k < 8; k += 1, j += 1) {
        ASSERT(j < doc->nodes[image].skip);
        ASSERT(doc->nodes[j].type == types[k] && doc->nodes[j].skip == j + 1);
        String text = mm_slice_text(doc->base, doc->len,
                                    (MmSlice){doc->nodes[j].text_off, doc->nodes[j].text_len});
        ASSERT(str_eq(text, str_from_cstr(want[k])));
    }
    ASSERT(j == doc->nodes[image].skip);
    return 0;
}

TEST(cm_logical_indent_examples) {
    if (check_commonmark("- foo\n\n\t\tbar\n",
        "<ul>\n<li>\n<p>foo</p>\n<pre><code>  bar\n</code></pre>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark(">\t\tfoo\n",
        "<blockquote>\n<pre><code>  foo\n</code></pre>\n</blockquote>\n")) return 1;
    if (check_commonmark(" - foo\n   - bar\n\t - baz\n",
        "<ul>\n<li>foo\n<ul>\n<li>bar\n<ul>\n<li>baz</li>\n</ul>\n</li>\n</ul>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- Foo\n\n      bar\n\n\n      baz\n",
        "<ul>\n<li>\n<p>Foo</p>\n<pre><code>bar\n\n\nbaz\n</code></pre>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- foo\n\n      bar\n",
        "<ul>\n<li>\n<p>foo</p>\n<pre><code>bar\n</code></pre>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- foo\n  - bar\n    - baz\n      - boo\n",
        "<ul>\n<li>foo\n<ul>\n<li>bar\n<ul>\n<li>baz\n<ul>\n<li>boo</li>\n</ul>\n</li>\n</ul>\n</li>\n</ul>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- foo\n  - bar\n    - baz\n\n\n      bim\n",
        "<ul>\n<li>foo\n<ul>\n<li>bar\n<ul>\n<li>\n<p>baz</p>\n<p>bim</p>\n</li>\n</ul>\n</li>\n</ul>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- a\n  - b\n\n    c\n- d\n",
        "<ul>\n<li>a\n<ul>\n<li>\n<p>b</p>\n<p>c</p>\n</li>\n</ul>\n</li>\n<li>d</li>\n</ul>\n")) return 1;
    // The Markdown dialect deliberately retains its byte-oriented interpretation.
    return check_html("- foo\n\n\t\tbar\n",
                      "<ul>\n  <li>\n    <p>foo</p>\n    <pre><code>bar\n</code></pre>\n  </li>\n</ul>");
}

TEST(cm_partial_tab_code_ast) {
    static const char source[] = "- foo\n\n\t\tbar\n";
    char arena[65536];
    MmDoc *doc = mm_parse(str_from_cstr(source), arena, sizeof arena, MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL);
    isize code = 0;
    while (code < doc->node_count && doc->nodes[code].type != MM_NODE_CODE_BLOCK) code += 1;
    ASSERT(code + 3 < doc->node_count);
    ASSERT(doc->nodes[code + 1].type == MM_NODE_TEXT && doc->nodes[code + 1].text_len == 0);
    ASSERT(doc->nodes[code + 1].level == MM_JOIN_SPACE);
    ASSERT(doc->nodes[code + 2].type == MM_NODE_TEXT && doc->nodes[code + 2].text_len == 0);
    ASSERT(doc->nodes[code + 2].level == MM_JOIN_SPACE);
    ASSERT(doc->nodes[code + 3].type == MM_NODE_TEXT && doc->nodes[code + 3].text_len > 0);
    ASSERT(doc->base + doc->nodes[code + 3].text_off == (const u8 *)source + 9);
    return 0;
}

TEST(list_hanging_indent) {
    return check_html("* a\n    b", "<ul>\n  <li>a\nb</li>\n</ul>");
}

TEST(list_lazy_continuation) {
    return check_html("* a\nb", "<ul>\n  <li>a\nb</li>\n</ul>");
}

TEST(list_blank_separated_one_list) {
    return check_html("* a\n\n* b",
                      "<ul>\n  <li>\n    <p>a</p>\n  </li>\n  <li>\n    <p>b</p>\n  </li>\n</ul>");
}

TEST(list_multi_paragraph_item) {
    return check_html("* a\n\n    b",
                      "<ul>\n  <li>\n    <p>a</p>\n    <p>b</p>\n  </li>\n</ul>");
}

TEST(code_in_list_item) {
    return check_html("* a\n\n        c",
                      "<ul>\n  <li>\n    <p>a</p>\n    <pre><code>c\n</code></pre>\n  </li>\n</ul>");
}

TEST(quote_in_list_item) {
    return check_html("* a\n    > q",
                      "<ul>\n  <li>a\n    <blockquote>\n      <p>q</p>\n    </blockquote>\n  </li>\n</ul>");
}

TEST(list_in_blockquote) {
    return check_html("> * a\n> * b",
                      "<blockquote>\n  <ul>\n    <li>a</li>\n    <li>b</li>\n  </ul>\n</blockquote>");
}

TEST(setext_in_blockquote) {
    return check_html("> T\n> ---", "<blockquote>\n  <h2>T</h2>\n</blockquote>");
}

// An underline is any number of '='/'-', including one: original Markdown's
// _DoHeaders is `=+`/`-+` while its ATX rule is `\#{1,6}`, so the underline was
// left unbounded deliberately. cmark and Markdown.pl both give <h1> for "Foo\n=".
TEST(setext_underline_single_char) {
    if (check_html("Foo\n=", "<h1>Foo</h1>")) return 1;
    return check_html("Foo\n-", "<h2>Foo</h2>");
}

// 0-3 columns of indent is an underline, 4 is not (both dialects keep it a
// paragraph). Columns, not bytes -- the tab case is the one the CommonMark suite
// cannot catch, since both of its examples use four literal spaces.
TEST(setext_underline_indent_cap) {
    if (check_html("Foo\n   ---", "<h2>Foo</h2>")) return 1;       // 3 cols: still an underline
    if (check_html("Foo\n    ---", "<p>Foo\n    ---</p>")) return 1; // 4 spaces
    return check_html("Foo\n\t---", "<p>Foo\n\t---</p>");          // 4 cols from one tab
}

TEST(cm_setext_multiline_paragraph) {
    if (check_commonmark("Foo *bar\nbaz*\n====\n",
        "<h1>Foo <em>bar\nbaz</em></h1>\n")) return 1;
    if (check_commonmark("  Foo *bar\nbaz*\t\n====\n",
        "<h1>Foo <em>bar\nbaz</em></h1>\n")) return 1;
    if (check_commonmark("Foo\nBar\n---\n", "<h2>Foo\nBar</h2>\n")) return 1;
    if (check_commonmark("Foo  \nBar\n---\n", "<h2>Foo<br />\nBar</h2>\n")) return 1;
    if (check_commonmark("Foo\\\nBar\n---\n", "<h2>Foo<br />\nBar</h2>\n")) return 1;
    if (check_commonmark("> Foo\n> Bar\n> ---\n",
        "<blockquote>\n<h2>Foo\nBar</h2>\n</blockquote>\n")) return 1;
    if (check_commonmark("- Foo\n  Bar\n  ---\n",
        "<ul>\n<li>\n<h2>Foo\nBar</h2>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("> Foo\nBar\n---\n",
        "<blockquote>\n<p>Foo\nBar</p>\n</blockquote>\n<hr />\n")) return 1;
    return check_commonmark("Foo\n\t---\n", "<p>Foo\n---</p>\n");
}

TEST(cm_spaced_hr_and_quote_breakout) {
    if (check_commonmark("Foo\n= =\n\nFoo\n--- -\n",
        "<p>Foo\n= =</p>\n<p>Foo</p>\n<hr />\n")) return 1;
    if (check_commonmark("Foo\n- - -\n", "<p>Foo</p>\n<hr />\n")) return 1;
    if (check_commonmark("> - foo\n- bar\n",
        "<blockquote>\n<ul>\n<li>foo</li>\n</ul>\n</blockquote>\n<ul>\n<li>bar</li>\n</ul>\n")) return 1;
    if (check_commonmark("> foo\n-\n",
        "<blockquote>\n<p>foo</p>\n</blockquote>\n<ul>\n<li></li>\n</ul>\n")) return 1;
    if (check_commonmark("> foo\n# heading\n",
        "<blockquote>\n<p>foo</p>\n</blockquote>\n<h1>heading</h1>\n")) return 1;
    return check_commonmark("> Foo\n===\n", "<blockquote>\n<p>Foo\n===</p>\n</blockquote>\n");
}

// A dropped '>' ends the paragraph only for a line that cannot be prose. cmark and
// Markdown.pl agree on '***' and '___'; for '---' only cmark is sane (.pl's
// _DoHeaders runs first and emits "<h2>&gt; Foo</h2>", marker included).
TEST(quote_breakout_hr_and_fence) {
    const char *q = "<blockquote>\n  <p>Foo</p>\n</blockquote>\n\n<hr />";
    if (check_html("> Foo\n---", q)) return 1;
    if (check_html("> Foo\n***", q)) return 1;
    if (check_html("> Foo\n___", q)) return 1;
    // The fence arm is CommonMark-only: Markdown has no fence for a lazily
    // continued paragraph to break out of.
    if (check_html_cm("> a\n```\nc\n```",
        "<blockquote>\n  <p>a</p>\n</blockquote>\n\n<pre><code>c\n</code></pre>")) return 1;
    // CommonMark HTML block types 1-6 interrupt a lazy paragraph when its
    // container prefix is missing, just as they interrupt a root paragraph.
    const char *html[] = {
        "<script>\nb\n</script>", "<!-- comment -->", "<?pi?>",
        "<!DOCTYPE html>", "<![CDATA[x]]>", "<div>\nb",
    };
    for (isize i = 0; i < countof(html); i += 1) {
        char source[128], expected[256];
        Buf s = buf_make(source, sizeof(source) - 1);
        buf_write(&s, S("> a\n"));
        buf_write(&s, str_from_cstr(html[i]));
        buf_byte(&s, '\n');
        source[s.len] = '\0';
        Buf b = buf_make(expected, sizeof(expected) - 1);
        buf_write(&b, S("<blockquote>\n<p>a</p>\n</blockquote>\n"));
        buf_write(&b, str_from_cstr(html[i]));
        buf_byte(&b, '\n');
        expected[b.len] = '\0';
        if (check_commonmark(source, expected)) return 1;
    }
    return 0;
}

// The other half of the rule, and the more fragile half: these must NOT break out.
// Each is a shape mausmark already got right, so they guard against over-reach.
TEST(quote_breakout_excludes) {
    // Type 7 HTML cannot interrupt, nor can a four-column-indented opener.
    if (check_commonmark("> a\n<span>\n", "<blockquote>\n<p>a\n<span></p>\n</blockquote>\n")) return 1;
    if (check_commonmark("> a\n    <div>\nb\n", "<blockquote>\n<p>a\n<div>\nb</p>\n</blockquote>\n")) return 1;
    if (check_commonmark("> a\n\t<div>\nb\n", "<blockquote>\n<p>a\n<div>\nb</p>\n</blockquote>\n")) return 1;
    // Markdown retains its narrower breakout policy.
    if (check_html("> a\n<div>\nb", "<blockquote>\n  <p>a\n<div>\nb</p>\n</blockquote>")) return 1;
    // '===' is a lazy continuation in cmark; only .pl breaks out, via the same
    // marker-leaking bug. An underline arm here would import it.
    if (check_html("> Foo\n===", "<blockquote>\n  <p>Foo\n===</p>\n</blockquote>")) return 1;
    // A list marker could be prose. This is Markdown.pl's answer byte for byte
    // (its _DoLists needs a blank line before a list), and keeping it is the point.
    if (check_html("> a\n- b", "<blockquote>\n  <p>a\n- b</p>\n</blockquote>")) return 1;
    // Markdown.pl keeps the ATX text inside the quote; CommonMark ejects it.
    if (check_html("> a\n# h", "<blockquote>\n  <p>a\n# h</p>\n</blockquote>")) return 1;
    // '~~~' is not a fence here (documented divergence), so it is prose.
    return check_html("> a\n~~~\nc\n~~~",
        "<blockquote>\n  <p>a\n~~~\nc\n~~~</p>\n</blockquote>");
}

// The C_ITEM path keeps the full block_starter set -- an under-indented item is
// stricter than a dropped '>'. If this moves, quote_breakout leaked across.
TEST(item_breakout_unchanged) {
    return check_html("- Foo\n---", "<ul>\n  <li>Foo</li>\n</ul>\n\n<hr />");
}

// -----------------------------------------------------------------------------
// Paragraph interruption at depth 0, the other dialect split on the swallow loop.
// A Markdown paragraph is blank-delimited (Markdown.pl): a glued block starter
// becomes literal text. CommonMark lets most of them interrupt in place.
// -----------------------------------------------------------------------------
TEST(para_interrupt_cm) {
    if (check_html_cm("foo\n# h", "<p>foo</p>\n\n<h1>h</h1>")) return 1;
    if (check_html_cm("foo\n***", "<p>foo</p>\n\n<hr />")) return 1;
    if (check_html_cm("foo\n> q", "<p>foo</p>\n\n<blockquote>\n  <p>q</p>\n</blockquote>")) return 1;
    if (check_html_cm("foo\n```\nc\n```", "<p>foo</p>\n\n<pre><code>c\n</code></pre>")) return 1;
    return check_html_cm("foo\n<div>\nx\n</div>", "<p>foo</p>\n\n<div>\nx\n</div>");
}

// The same five bytes in the Markdown dialect: all literal paragraph content.
TEST(para_interrupt_markdown) {
    // Headings and rules interrupt, as in Markdown.pl.
    if (check_html("foo\n# h\nbar", "<p>foo</p>\n\n<h1>h</h1>\n\n<p>bar</p>")) return 1;
    if (check_html("foo\n   ***\nbar", "<p>foo</p>\n\n<hr />\n\n<p>bar</p>")) return 1;
    if (check_html("foo\n- - -\nbar", "<p>foo</p>\n\n<hr />\n\n<p>bar</p>")) return 1;
    // An underline takes the line above it, not the whole paragraph.
    if (check_html("foo\nbar\nbaz\n===\nqux", "<p>foo\nbar</p>\n\n<h1>baz</h1>\n\n<p>qux</p>")) return 1;
    if (check_html("*foo\n  bar*  \n--- \n", "<p>*foo</p>\n\n<h2>bar*</h2>")) return 1;
    if (check_html("foo\r\nbar\r\n===\r\n", "<p>foo</p>\n\n<h1>bar</h1>")) return 1;
    // Not from an indented marker, a bare or glued `#`, or a rule at code depth.
    if (check_html("foo\n # h", "<p>foo\n # h</p>")) return 1;
    if (check_html("foo\nbar\n ===", "<p>foo\nbar\n ===</p>")) return 1;
    if (check_html("foo\n#\nbar", "<p>foo\n#\nbar</p>")) return 1;
    if (check_html("foo\n#1 bar", "<p>foo\n#1 bar</p>")) return 1;
    if (check_html("foo\n    ***", "<p>foo\n    ***</p>")) return 1;
    // A list needs a blank line before it, unless it nests in another list.
    if (check_html("foo\n- x\nbar", "<p>foo\n- x\nbar</p>")) return 1;
    if (check_html("foo\n+ x", "<p>foo\n+ x</p>")) return 1;
    if (check_html("foo\n* x", "<p>foo\n* x</p>")) return 1;
    if (check_html("foo\n1. x\n2. y", "<p>foo\n1. x\n2. y</p>")) return 1;
    if (check_html("> foo\n> - x", "<blockquote>\n  <p>foo\n- x</p>\n</blockquote>")) return 1;
    if (check_html("> foo\n> 2. x", "<blockquote>\n  <p>foo\n2. x</p>\n</blockquote>")) return 1;
    if (check_html("foo\n    - x", "<p>foo\n    - x</p>")) return 1;
    if (check_html("# foo\n- x", "<h1>foo</h1>\n\n<ul>\n  <li>x</li>\n</ul>")) return 1;
    if (check_html("- foo\n    - x", "<ul>\n  <li>foo\n    <ul>\n      <li>x</li>\n    </ul>\n  </li>\n</ul>")) return 1;
    if (check_html("- a\n\n    > foo\n    > - x",
        "<ul>\n  <li>\n    <p>a</p>\n    <blockquote>\n      <p>foo</p>\n      <ul>\n        <li>x</li>\n      </ul>\n    </blockquote>\n  </li>\n</ul>")) return 1;
    return check_html("foo\n> q", "<p>foo\n&gt; q</p>");
}

// The exclusions, which are the fragile half: CommonMark says these do NOT
// interrupt, so both dialects keep one paragraph. Each guards against over-reach
// in para_interrupts_cm.
TEST(para_interrupt_cm_excludes) {
    // Indented code, and a tab that is 4 columns however few bytes it is.
    if (check_html_cm("foo\n    bar", "<p>foo\nbar</p>")) return 1;
    if (check_html_cm("foo\n\t# h", "<p>foo\n# h</p>")) return 1;
    // List interruption also uses indentation, not just the stripped marker.
    // Up to three spaces may interrupt; four columns (including tabs) may not.
    const char *list_indents[] = {"", " ", "  ", "   ", "    ", "\t", " \t", "  \t", "   \t"};
    const char *markers[] = {"-", "+", "*", "1."};
    for (isize m = 0; m < countof(markers); m += 1) {
        for (isize i = 0; i < countof(list_indents); i += 1) {
            char source[64], expected[128];
            Buf s = buf_make(source, sizeof(source) - 1);
            buf_write(&s, S("foo\n"));
            buf_write(&s, str_from_cstr(list_indents[i]));
            buf_write(&s, str_from_cstr(markers[m]));
            buf_write(&s, S(" x"));
            source[s.len] = '\0';
            if (i < 4) {
                const char *html = m == 3
                    ? "<p>foo</p>\n<ol>\n<li>x</li>\n</ol>\n"
                    : "<p>foo</p>\n<ul>\n<li>x</li>\n</ul>\n";
                if (check_commonmark(source, html)) return 1;
            } else {
                Buf b = buf_make(expected, sizeof(expected) - 1);
                buf_write(&b, S("<p>foo\n"));
                buf_write(&b, str_from_cstr(markers[m]));
                buf_write(&b, S(" x</p>\n"));
                expected[b.len] = '\0';
                if (check_commonmark(source, expected)) return 1;
            }
        }
    }
    // A link reference definition.
    if (check_html_cm("foo\n[id]: /u", "<p>foo\n[id]: /u</p>")) return 1;
    // HTML block type 7 -- any complete tag alone on a line. mausmark has no
    // type 7, which is why is_html_block_start is the right predicate here.
    if (check_html_cm("foo\n<span>", "<p>foo\n<span></p>")) return 1;
    // An empty list item, and an ordered item not starting at 1. Both come from
    // list_interrupts, which applies in both dialects. `+` rather than `-`: a
    // lone `-` is a setext underline, so `foo\n-` is an <h2> and says nothing
    // about list interruption.
    if (check_html_cm("foo\n+", "<p>foo\n+</p>")) return 1;
    return check_html_cm("foo\n2. x", "<p>foo\n2. x</p>");
}

TEST(tab_code_block) {
    if (check_html("    a\n\t# b\n\t\tc\n    d\n\t\n\tend",
                   "<pre><code>a\n# b\n\tc\nd\n\nend\n</code></pre>")) return 1;
    if (check_commonmark("\ta\r\n\t> b\r\n  \tc\r\n\t  \r\n\td\r\n\t \r\nplain",
                         "<pre><code>a\n&gt; b\nc\n  \nd\n</code></pre>\n<p>plain</p>\n")) return 1;
    return check_html("\tcode", "<pre><code>code\n</code></pre>");
}

TEST(short_code_chunks) {
    u8 input[512], arena[16384];
    char expected[1024], out[1024];
    for (isize len = 1; len <= 65; len += 1) {
        Buf b = buf_make(input, sizeof input);
        for (int line = 0; line < 5; line += 1) {
            buf_byte(&b, '\t');
            for (isize j = 0; j < len; j += 1) buf_byte(&b, (u8)('a' + j % 26));
            if (line == 1) input[b.len - 1] = '&';
            if (line == 3) input[b.len - len] = '<';
            buf_byte(&b, '\n');
        }
        MmDoc *doc = mm_parse((String){input, b.len}, arena, sizeof arena, MM_DIALECT_COMMONMARK);
        ASSERT(doc != NULL);
        Arena *a = doc->arena;
        u8 *saved = a->ptr;
        a->ptr = a->end;
        isize n = mm_render_html(doc, expected, sizeof expected, MM_HTML_FRAGMENT);
        ASSERT(n > 0 && !doc->esc_bits);
        a->ptr = saved;
        out[n] = '!';
        ASSERT(mm_render_html(doc, out, n, MM_HTML_FRAGMENT) == n && doc->esc_bits);
        ASSERT(out[n] == '!' && str_eq((String){(u8 *)out, n}, (String){(u8 *)expected, n}));
        isize cap = S("<pre><code>").len + len - 1;
        out[cap] = '!';
        ASSERT(mm_render_html(doc, out, cap, MM_HTML_FRAGMENT) == -1 && out[cap] == '!');
    }
    return 0;
}

TEST(tab_inside_code_block_preserved) {
    return check_html("\t38\t/* comment */", "<pre><code>38\t/* comment */\n</code></pre>");
}

TEST(hr_not_list) {
    return check_html("* * *", "<hr />");
}

TEST(indented_para_continuation) { // no blank line => continuation, not code;
    // Daring Fireball's output keeps continuation indentation as paragraph text.
    return check_html("a\n    b", "<p>a\n    b</p>");
}

// Whole-paragraph inline semantics (Markdown.pl): it is inline-parsed
// as one unit, so emphasis spans wrapped lines; hard breaks are placed after
// emphasis matching, so a break can sit inside an emphasis span.

TEST(emphasis_across_lines) {
    return check_html("p\nx *a\nb* y",
                      "<p>p\nx <em>a\nb</em> y</p>");
}

TEST(emphasis_across_hard_break) {
    return check_html("p\nx *a  \nb* y",
                      "<p>p\nx <em>a <br />\nb</em> y</p>");
}

TEST(quote_para_leading_trim) { // '>   text' == '> text'
    char output[1024];
    String input = S(">   text\n> y");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<blockquote>\n  <p>text\ny</p>\n</blockquote>")));
    return 0;
}

TEST(hard_line_break) { // 2+ trailing spaces -> <br />
    char output[1024];
    String input = S("a  \nb \nc");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    // Markdown.pl: s/ {2,}\n/ <br \/>\n/ — one space kept before the tag;
    // a single trailing space is not a break and stays.
    ASSERT(str_eq(str_from_cstr(output), S("<p>a <br />\nb \nc</p>")));
    return 0;
}

TEST(ordered_list_ol) { // digit markers render <ol>
    char output[1024];
    String input = S("1. a\n2. b");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<ol>\n  <li>a</li>\n  <li>b</li>\n</ol>")));
    return 0;
}

TEST(link_def_next_line_title) { // title may sit alone on the following line
    char output[1024];
    String input = S("see [a][1]\n\n[1]: /u\n    \"t\"");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>see <a href=\"/u\" title=\"t\">a</a></p>")));
    return 0;
}

TEST(link_title_inner_quotes) {
    int failed = 0;
    // An inline title ends at the first delimiter that only blanks separate from `)`.
    failed += check_html("[a](/u \"x \"y\" z\")", "<p><a href=\"/u\" title=\"x &quot;y&quot; z\">a</a></p>");
    failed += check_html("[a](/u 'x 'y' z')", "<p><a href=\"/u\" title=\"x 'y' z\">a</a></p>");
    failed += check_html("![a](/u \"x \"y\" z\" \t)", "<p><img src=\"/u\" alt=\"a\" title=\"x &quot;y&quot; z\" /></p>");
    failed += check_html("[a](/u \"x \"y\" z\") and [b](/v \"q\")",
        "<p><a href=\"/u\" title=\"x &quot;y&quot; z\">a</a> and <a href=\"/v\" title=\"q\">b</a></p>");
    failed += check_html("[a](/u \"x (p) \"y\") z\")", "<p><a href=\"/u\" title=\"x (p) &quot;y\">a</a> z\")</p>");
    failed += check_html("[a](/u \"x \"y\"\nz\")", "<p><a href=\"/u\" title=\"x &quot;y&quot;\nz\">a</a></p>");
    failed += check_html("[a](/u \"open) [b](/v 'x' y)", "<p>[a](/u \"open) [b](/v 'x' y)</p>");
    // An answer remembered for one link must not leak into the next.
    failed += check_html("[a](/u \"p) [b](/v \"q\") [c](/w \"r\")",
        "<p><a href=\"/u\" title=\"p) [b](/v &quot;q\">a</a> <a href=\"/w\" title=\"r\">c</a></p>");
    // A definition title runs to the last delimiter on its line.
    failed += check_html("[a]: /u \"x \"y\" z\"\n\n[a][]", "<p><a href=\"/u\" title=\"x &quot;y&quot; z\">a</a></p>");
    failed += check_html("[a]: /u\n  \"x\" \"z\"  \n\n[a][]", "<p><a href=\"/u\" title=\"x&quot; &quot;z\">a</a></p>");
    failed += check_html("[a]: /u (x (y) z)\n\n[a][]", "<p><a href=\"/u\" title=\"x (y) z\">a</a></p>");
    failed += check_html("[a]: /u \"x\" y", "<p>[a]: /u \"x\" y</p>");
    // CommonMark still needs inner quotes escaped.
    failed += check_html_cm("[a](/u \"x \"y\" z\")", "<p>[a](/u \"x \"y\" z\")</p>");
    return failed;
}

TEST(shortcut_before_unclosed_label) {
    int failed = 0;
    failed += check_html("[x][un\n\n[x]: /u", "<p><a href=\"/u\">x</a>[un</p>");
    failed += check_html("[x] [un\n\n[x]: /u", "<p><a href=\"/u\">x</a> [un</p>");
    failed += check_html("> [x][un\n> more\n\n[x]: /u", "<blockquote>\n  <p><a href=\"/u\">x</a>[un\nmore</p>\n</blockquote>");
    failed += check_html("[q][un", "<p>[q][un</p>");
    failed += check_html("{[x][un} b\n\n[x]: /u", "<p>{<a href=\"/u\">x</a>[un} b</p>");
    failed += check_html("[x][y]\n\n[x]: /u\n[y]: /y", "<p><a href=\"/y\">x</a></p>");
    return failed;
}

TEST(link_blanks_before_destination) {
    int failed = 0;
    failed += check_html("[x]( /u)", "<p><a href=\"/u\">x</a></p>");
    failed += check_html("[x](\t /u \"t\")", "<p><a href=\"/u\" title=\"t\">x</a></p>");
    failed += check_html("![x]( <u> )", "<p><img src=\"u\" alt=\"x\" /></p>");
    failed += check_html("[x]( )", "<p><a href=\"\">x</a></p>");
    failed += check_html("{a [x]( /u \"}\") b}", "<p>{a <a href=\"/u\" title=\"}\">x</a> b}</p>");
    return failed;
}

TEST(link_def_title_continuation) {
    // A titled definition is complete, so the next line stays in the document.
    int failed = check_html("[x]: /u \"first\"\n\"second\"\n\n[x][]",
        "<p>\"second\"</p>\n\n<p><a href=\"/u\" title=\"first\">x</a></p>");
    failed += check_html("[x]: /u \"\"\n\"second\"\n\n[x][]",
        "<p>\"second\"</p>\n\n<p><a href=\"/u\" title=\"\">x</a></p>");
    failed += check_html("> [x]: /u \"first\"\n> 'second'\n\n[x][]",
        "<blockquote>\n  <p>'second'</p>\n</blockquote>\n\n<p><a href=\"/u\" title=\"first\">x</a></p>");
    // A quoted start of a prose line is not a title.
    failed += check_html("[x]: /u\n\"Hello\" she said.\n\n[x][]",
        "<p>\"Hello\" she said.</p>\n\n<p><a href=\"/u\">x</a></p>");
    failed += check_html("[x]: /u\n(aside) more\n\n[x][]",
        "<p>(aside) more</p>\n\n<p><a href=\"/u\">x</a></p>");
    failed += check_html("[x]: /u\n\"open\n\n[x][]",
        "<p>\"open</p>\n\n<p><a href=\"/u\">x</a></p>");
    failed += check_html("[x]: /u\n  \"T\"  \n[y]: /v \"V\"\n[z]: /w\n\n[x][] [y][] [z][]",
        "<p><a href=\"/u\" title=\"T\">x</a> <a href=\"/v\" title=\"V\">y</a> <a href=\"/w\">z</a></p>");
    return failed;
}

TEST(link_destination_parens) {
    return check_html("[x](/a(b)c) [y](/a\\)b)",
                      "<p><a href=\"/a(b)c\">x</a> <a href=\"/a)b\">y</a></p>");
}

TEST(entity_passthrough) { // &copy; / &#169; / &#xA9; stay literal in body text
    char output[1024];
    String input = S("AT&T &copy; &#169; &#xA9; a&b &bogus &;");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>AT&amp;T &copy; &#169; &#xA9; a&amp;b &amp;bogus &amp;;</p>")));
    return 0;
}

TEST(entity_in_code_escaped) { // code contexts always escape '&'
    char output[1024];
    String input = S("`&copy;`");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><code>&amp;copy;</code></p>")));
    return 0;
}

TEST(code_span_space_strip) { // `` ` `` -> <code>`</code>
    char output[1024];
    String input = S("a `` ` `` b");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p>a <code>`</code> b</p>")));
    return 0;
}

TEST(autolink_url) { // <scheme:...> -> link with the url as visible text
    return check_html("see <http://example.com/> now",
                      "<p>see <a href=\"http://example.com/\">http://example.com/</a> now</p>");
}

TEST(autolink_email) { // <addr@domain> -> mailto link, literal label
    return check_html("mail <me@example.com> ok",
                      "<p>mail <a href=\"mailto:me@example.com\">me@example.com</a> ok</p>");
}

TEST(inline_html_passthrough) { // inline tags pass verbatim; content still parsed
    return check_html("a <b>*c*</b> and <sup id=\"x\">1</sup> end",
                      "<p>a <b><em>c</em></b> and <sup id=\"x\">1</sup> end</p>");
}

// Obvious HTML wins before the default dialect's deliberately loose email
// heuristic. In particular, an '@' inside a comment or a closing-tag-shaped
// span must not turn the whole construct into a mailto autolink. Real URI and
// email forms alongside them remain autolinks.
TEST(angle_default_likely_first) {
    return check_html("x <!--a@b--> </foo@bar> <img src=\"x\"> <http://x> <me@x>",
                      "<p>x <!--a@b--> </foo@bar> <img src=\"x\"> "
                      "<a href=\"http://x\">http://x</a> "
                      "<a href=\"mailto:me@x\">me@x</a></p>");
}

TEST(inline_html_lead_in_blockquote) { // #8: inline-led line still gets <p> wrap
    return check_html("> <b>Lead.</b> Then text.",
                      "<blockquote>\n  <p><b>Lead.</b> Then text.</p>\n</blockquote>");
}

TEST(angle_not_tag_escaped) { // '<' not opening a tag stays escaped literal
    return check_html("a < b and 3 < 4",
                      "<p>a &lt; b and 3 &lt; 4</p>");
}

TEST(inline_html_quoted_attr) { // '>' inside a quoted attribute is tag content
    return check_html("x <a title=\"a > b\">link</a> y",
                      "<p>x <a title=\"a > b\">link</a> y</p>");
}

TEST(inline_html_unclosed_quote) { // unterminated attr quote: not a tag, escape
    return check_html("x <a title=\"oops y",
                      "<p>x &lt;a title=\"oops y</p>");
}

// -----------------------------------------------------------------------------
// The `<...>` grammar is dialect-split. CommonMark defines a precise tag and
// autolink production (spec 6.5, 6.6) and everything else stays literal text;
// original Markdown has no such production, so mausmark's Markdown dialect keeps
// passing any tag-shaped `<`..`>` through. Each of these is therefore a pair:
// what the two dialects do with the same bytes.
//
// The corpus weight of the difference is `<curl/curl.h>`-shaped text: an
// attribute must be preceded by whitespace, so a tag name followed by anything
// else is not a tag at all.
// -----------------------------------------------------------------------------
TEST(angle_cm_needs_attr_whitespace) {
    if (check_html_cm("use <curl/curl.h> and <string.h> and <opt=val>",
                      "<p>use &lt;curl/curl.h&gt; and &lt;string.h&gt; and &lt;opt=val&gt;</p>"))
        return 1;
    return check_html("use <curl/curl.h> and <string.h> and <opt=val>",
                      "<p>use <curl/curl.h> and <string.h> and <opt=val></p>");
}

TEST(angle_cm_tag_name_and_attrs) { // the shapes that are still tags
    if (check_html_cm("a <b-c> <d/> <e /> <f  > </g > <h i=j k=\"l\" m='n' o>",
                      "<p>a <b-c> <d/> <e /> <f  > </g > <h i=j k=\"l\" m='n' o></p>"))
        return 1;
    // ...and the shapes that are not: a bad name, a bad attribute name, an empty
    // unquoted value, a stray '/', an attribute on a closing tag.
    return check_html_cm("a <a_b> <1c> <d e*f=g> <h i=> <j/ > </k l>",
                         "<p>a &lt;a_b&gt; &lt;1c&gt; &lt;d e*f=g&gt; &lt;h i=&gt; "
                         "&lt;j/ &gt; &lt;/k l&gt;</p>");
}

TEST(angle_cm_declaration_pi_cdata) { // 0.31.2 relaxed all three
    return check_html_cm("a <!ELEMENT br EMPTY> <?php echo $x; ?> <![CDATA[>&<]]> <!--> <!--x--y-->",
                         "<p>a <!ELEMENT br EMPTY> <?php echo $x; ?> <![CDATA[>&<]]> "
                         "<!--> <!--x--y--></p>");
}

TEST(angle_cm_autolink_scheme) { // any 2-32 byte scheme, not just http/https/ftp
    if (check_html_cm("<irc://f.bar:22/b> and <a+b+c:d>",
                      "<p><a href=\"irc://f.bar:22/b\">irc://f.bar:22/b</a> and "
                      "<a href=\"a+b+c:d\">a+b+c:d</a></p>"))
        return 1;
    // A one-byte scheme, no scheme at all, and a local part the email production
    // rejects are all literal text -- the shapes a docs corpus is full of.
    return check_html_cm("<m:abc> <foo.bar.baz> <{{a@b.com}}>",
                         "<p>&lt;m:abc&gt; &lt;foo.bar.baz&gt; &lt;{{a@b.com}}&gt;</p>");
}

TEST(angle_cm_multiline_tag) { // a tag may cross a soft-wrap seam; a name may not
    if (check_html_cm("x <a href=\"y\"\nrel=z> w",
                      "<p>x <a href=\"y\"\nrel=z> w</p>")) return 1;
    return check_html_cm("x <\na> w", "<p>x &lt;\na&gt; w</p>");
}

// =============================================================================
// Fenced code blocks and info strings
// =============================================================================

// Fenced code is CommonMark's, not original Markdown's. The Markdown dialect has
// 4-space indented code and nothing else, so each of these pins both answers:
// what CommonMark makes of it, and what Markdown makes of it instead.

TEST(fenced_code_basic) {
    if (check_html_cm("```\ncode\n```", "<pre><code>code\n</code></pre>")) return 1;
    // Markdown: the backtick runs are a code span across the wrap.
    return check_html("```\ncode\n```", "<p><code>code</code></p>");
}

TEST(fenced_code_info_string) { // retained as a leading MM_NODE_LABEL, named by the renderer
    if (check_html_cm("```python\nx = 1\n```",
                      "<pre><code class=\"language-python\">x = 1\n</code></pre>")) return 1;
    return check_html_cm("```  ruby  extra words \nx\n```",
                         "<pre><code class=\"language-ruby\">x\n</code></pre>");
}

TEST(fenced_code_info_string_escapes) {
    // The class is an attribute value: backslash escapes resolve and entities
    // decode, the same as a link title. Both are MM_HTML_COMMONMARK serialization, so
    // this needs check_commonmark -- check_html_cm selects the parse dialect
    // only and would leave the renderer on the Markdown convention.
    if (check_commonmark("``` foo\\+bar\nfoo\n```",
                         "<pre><code class=\"language-foo+bar\">foo\n</code></pre>\n")) return 1;
    return check_commonmark("``` f&ouml;&ouml;\nfoo\n```",
                            "<pre><code class=\"language-f\xc3\xb6\xc3\xb6\">foo\n</code></pre>\n");
}

TEST(fenced_code_tilde) {
    if (check_html_cm("~~~\ncode\n~~~", "<pre><code>code\n</code></pre>")) return 1;
    // A tilde fence's info string may contain a backtick; a backtick fence's may not.
    if (check_html_cm("~~~a`b\nx\n~~~", "<pre><code class=\"language-a`b\">x\n</code></pre>")) return 1;
    // Markdown: '~~~' has no meaning at all, so it stays prose.
    return check_html("~~~\ncode\n~~~", "<p>~~~\ncode\n~~~</p>");
}

TEST(fenced_code_closer_must_match_char) { // a '~~~' block is not closed by backticks
    if (check_commonmark("1. ~~~\r\n   ~~~ \t\r\n\nnext",
        "<ol>\n<li>\n<pre><code></code></pre>\n</li>\n</ol>\n<p>next</p>\n")) return 1;
    return check_html_cm("~~~\na\n```\nb\n~~~", "<pre><code>a\n```\nb\n</code></pre>");
}

TEST(fenced_code_indent) {
    if (check_html_cm(" ```\ncode\n ```", "<pre><code>code\n</code></pre>")) return 1;
    // Markdown requires column 0 and has no fence anyway: the indented backticks
    // fall through to the inline parser as a code span, wraps become spaces,
    // then the one-space strip applies. The closing line's own space remains.
    return check_html(" ```\ncode\n ```", "<p><code>code </code></p>");
}

TEST(fenced_code_blank_inside_one_block) { // interior blank stays, single block
    return check_html_cm("```\na\n\nb\n```", "<pre><code>a\n\nb\n</code></pre>");
}

TEST(fenced_code_content_dedent) {
    // An indented opener gives its own indent back to each content line, but
    // only as far as that line goes -- a line indented less keeps nothing, one
    // indented more keeps the excess.
    if (check_html_cm("   ```\n   aaa\n    aaa\n  aaa\n   ```",
                      "<pre><code>aaa\n aaa\naaa\n</code></pre>")) return 1;
    const struct { const char *source, *html; } tabs[] = {
        {"  ```\n\tx\n  ```\n", "<pre><code>  x\n</code></pre>\n"},
        {"   ~~~\n \tx\n   ~~~\n", "<pre><code> x\n</code></pre>\n"},
        {">   ```\n>\tx\n>   ```\n", "<blockquote>\n<pre><code>x\n</code></pre>\n</blockquote>\n"},
        {"-   ```\n\t\tx\n    ```\n", "<ul>\n<li>\n<pre><code>\tx\n</code></pre>\n</li>\n</ul>\n"},
        {"- ```\n\tx\n  ```\n", "<ul>\n<li>\n<pre><code>  x\n</code></pre>\n</li>\n</ul>\n"},
        {"  ```\n\t\tx\n  ```\n", "<pre><code>  \tx\n</code></pre>\n"},
        {"  ```\n\tx", "<pre><code>  x\n</code></pre>\n"},
    };
    for (isize i = 0; i < countof(tabs); i += 1)
        if (check_commonmark(tabs[i].source, tabs[i].html)) return 1;
    return check_html_cm(" ```\n aaa\naaa\n```", "<pre><code>aaa\naaa\n</code></pre>");
}

TEST(fenced_code_closer_indent_cap) {
    // Four spaces makes the line content, not a closer: the block runs to EOF.
    return check_html_cm("```\naaa\n    ```", "<pre><code>aaa\n    ```\n</code></pre>");
}

// =============================================================================
// Rich brace spans: parsed children and an exact raw interior slice. The default
// HTML fallback shows braces around the rendered children.
// =============================================================================

TEST(custom_span) {
    return check_html("a {b} c", "<p>a {b} c</p>");
}

TEST(custom_span_empty) { // still a node, just an empty slice
    return check_html("{}", "<p>{}</p>");
}

TEST(custom_span_nested) {
    return check_html("{a{**b**}c}", "<p>{a{<strong>b</strong>}c}</p>");
}

TEST(custom_span_content_parsed) {
    return check_html("{*x* `y`}", "<p>{<em>x</em> <code>y</code>}</p>");
}

TEST(custom_span_boundaries) {
    if (check_html("hello {my **dudes** and} buy", "<p>hello {my <strong>dudes</strong> and} buy</p>")) return 1;
    if (check_html("**a {b} c**", "<p><strong>a {b} c</strong></p>")) return 1;
    if (check_html("{a **b} c**", "<p>{a **b} c**</p>")) return 1;
    if (check_html("**a {b** c}", "<p>**a {b** c}</p>")) return 1;
    if (check_html("{a {b}", "<p>{a {b}</p>")) return 1;
    return check_html("hello {my **dudes**", "<p>hello {my <strong>dudes</strong></p>");
}

TEST(custom_span_protected_content) {
    if (check_html("{a \\} b}", "<p>{a } b}</p>")) return 1;
    if (check_html("{a `}` b}", "<p>{a <code>}</code> b}</p>")) return 1;
    if (check_html("`{x}`", "<p><code>{x}</code></p>")) return 1;
    if (check_html("{[hello](https://example.com/{id})}", "<p>{<a href=\"https://example.com/%7Bid%7D\">hello</a>}</p>")) return 1;
    if (check_html("{[hello](/u \"}\")}", "<p>{<a href=\"/u\" title=\"}\">hello</a>}</p>")) return 1;
    if (check_html("[hello {my **dudes**}](/u)", "<p><a href=\"/u\">hello {my <strong>dudes</strong>}</a></p>")) return 1;
    if (check_html("{<span title=\"}\">hello</span>}", "<p>{<span title=\"}\">hello</span>}</p>")) return 1;
    if (check_html("[a} b](/u)", "<p><a href=\"/u\">a} b</a></p>")) return 1;
    if (check_html("[a [b}c](u)", "<p>[a <a href=\"u\">b}c</a></p>")) return 1;
    // The line-bounded brace probe cannot reuse a paragraph's code span.
    if (check_html("[{![[[`]]](})\n`}", "<p>[{![[[<code>]]](}) </code>}</p>")) return 1;
    if (check_html("[{![[[`]]](})\n`", "<p>[{![[[<code>]]](}) </code></p>")) return 1;
    if (check_html("{[a} b](/u)", "<p>{[a} b](/u)</p>")) return 1;
    return check_html("{[hello {**world**}](/u)}", "<p>{<a href=\"/u\">hello {<strong>world</strong>}</a>}</p>");
}

TEST(custom_span_unclosed) {
    return check_html("x {unclosed", "<p>x {unclosed</p>");
}

TEST(custom_span_one_line_only) { // one slice per node, so no crossing the seam
    return check_html("a {b\nc} d", "<p>a {b\nc} d</p>");
}

TEST(custom_span_one_line_only_in_quote) { // same answer on the copy path
    return check_html("> a {b\n> c} d", "<blockquote>\n  <p>a {b\nc} d</p>\n</blockquote>");
}

TEST(custom_span_escaped_open) { // "\{" is a literal brace, opens nothing
    return check_html("a \\{b} c", "<p>a {b} c</p>");
}

TEST(custom_span_lone_close) { // '}' alone is ordinary text
    return check_html("lone } here", "<p>lone } here</p>");
}

// Block form: a lone '{' line opens, a lone '}' line closes, content raw. Same
// shape as a fenced code block, and it shares that machinery.
TEST(custom_block) {
    return check_html("{\nraw *x* here\n}", "raw *x* here\n");
}

TEST(custom_block_blank_interior) { // an interior blank does not end it
    return check_html("{\na\n\nb\n}", "a\n\nb\n");
}

TEST(custom_block_unclosed_runs_to_eof) { // same as an unclosed code fence
    return check_html("{\neof", "eof\n");
}

TEST(custom_block_in_quote) {
    return check_html("> {\n> q\n> }", "<blockquote>\nq\n</blockquote>");
}

TEST(custom_block_empty) {
    return check_both(S("{\n}"), "");
}

TEST(custom_block_opener_must_be_bare) { // "{ x" is not an opener
    return check_html("{ x\ny", "<p>{ x\ny</p>");
}

TEST(custom_block_close_alone_is_text) { // a '}' line with nothing open
    return check_html("}\nalone", "<p>}\nalone</p>");
}

TEST(custom_block_not_in_open_paragraph) { // a depth-0 paragraph is blank-
    // delimited and swallows every block starter, this one included
    return check_html("para\n{\nx\n}", "<p>para\n{\nx\n}</p>");
}

// =============================================================================
// Format renderer + strict AST round-trip.
// =============================================================================

static char g_fmt_out[1 << 16];
static char g_fmt_again[1 << 16];
static char g_dump_a[1 << 16];
static char g_dump_b[1 << 16];
static char g_fmt_arena_a[1 << 19];
static char g_fmt_arena_b[1 << 19];

static int check_fmt(const char *in, const char *expected) {
    String input = str_from_cstr(in);
    MmDoc *doc = mm_parse(input, g_fmt_arena_a, (isize)sizeof g_fmt_arena_a, MM_DIALECT_MARKDOWN);
    if (!doc) {
        eprint(S("fmt: parse failed for [")); eprint_cstr(in); eprint(S("]\n"));
        return 1;
    }
    isize fn = mm_render_fmt(doc, g_fmt_out, (isize)sizeof g_fmt_out);
    if (fn >= 0 && fn < (isize)sizeof g_fmt_out) g_fmt_out[fn] = '\0';
    if (!out_eq(g_fmt_out, fn, expected)) {
        eprint(S("FMT mismatch\n  in : [")); eprint_cstr(in);
        eprint(S("]\n  got: [")); eprint_cstr(g_fmt_out);
        eprint(S("]\n  exp: [")); eprint_cstr(expected); eprint(S("]\n"));
        return 1;
    }
    return 0;
}

// Parse, format, re-parse: the meaning must survive (equal mm_ast_dump), and
// formatting the output again must give the same bytes -- run_format's check.
static int check_roundtrip(const char *in) {
    String input = str_from_cstr(in);
    MmDoc *a = mm_parse(input, g_fmt_arena_a, (isize)sizeof g_fmt_arena_a, MM_DIALECT_MARKDOWN);
    if (!a) {
        eprint(S("rt: parse A failed for [")); eprint_cstr(in); eprint(S("]\n"));
        return 1;
    }
    isize fn = mm_render_fmt(a, g_fmt_out, (isize)sizeof g_fmt_out - 1);
    if (fn < 0) {
        eprint(S("rt: format overflow for [")); eprint_cstr(in); eprint(S("]\n"));
        return 1;
    }
    g_fmt_out[fn] = '\0';
    String f = {(u8 *)g_fmt_out, fn};
    MmDoc *b = mm_parse(f, g_fmt_arena_b, (isize)sizeof g_fmt_arena_b, MM_DIALECT_MARKDOWN);
    isize da = mm_ast_dump(a, g_dump_a, (isize)sizeof g_dump_a);
    isize db = b ? mm_ast_dump(b, g_dump_b, (isize)sizeof g_dump_b) : -1;
    if (da < 0 || db < 0 || !str_eq((String){(u8 *)g_dump_a, da}, (String){(u8 *)g_dump_b, db})) {
        eprint(S("ROUNDTRIP meaning changed\n  in : [")); eprint_cstr(in);
        eprint(S("]\n  fmt: [")); eprint_cstr(g_fmt_out); eprint(S("]\n"));
        if (da >= 0 && db >= 0) {
            eprint(S("  dump in:\n")); eprint((String){(u8 *)g_dump_a, da});
            eprint(S("  dump fmt:\n")); eprint((String){(u8 *)g_dump_b, db});
        }
        return 1;
    }
    isize fn2 = mm_render_fmt(b, g_fmt_again, (isize)sizeof g_fmt_again);
    if (fn2 < 0 || !str_eq(f, (String){(u8 *)g_fmt_again, fn2})) {
        eprint(S("ROUNDTRIP not stable\n  in : [")); eprint_cstr(in);
        eprint(S("]\n  fmt: [")); eprint_cstr(g_fmt_out); eprint(S("]\n"));
        return 1;
    }
    return 0;
}

// A period after line-start digits is escaped by what follows it in the output,
// not by where its chunk ends: "1.*" re-parses as chunks "1." and "*".
TEST(fmt_period_after_digits_is_stable) {
    const char *cases[] = {"1.*\n", "1.* x\n", "1.*a*\n", "1.\n", "12.`c`\n", "a\n1.\\*b\n"};
    for (isize i = 0; i < (isize)(sizeof cases / sizeof *cases); i += 1)
        if (check_roundtrip(cases[i])) return 1;
    return check_fmt("1.*\n", "1.\\*\n");
}

TEST(fmt_pipe_table_alignment_and_unicode_width) {
    if (check_fmt("x | y\n---: | ---:\n~287 | ~4.2\n33.6 | 1.66\nn/a | 0.49\n",
                  "|      x |     y |\n"
                  "| -----: | ----: |\n"
                  "| ~287   | ~4.2  |\n"
                  "|   33.6 |  1.66 |\n"
                  "|    n/a |  0.49 |\n")) return 1;
    if (check_fmt("a | b\n---: | :---:\nx | y\n",
                  "|    a |   b   |\n"
                  "| ---: | :---: |\n"
                  "|    x |   y   |\n")) return 1;
    // Display width: the CJK character occupies two columns, the combining
    // mark occupies none. Both fit the minimum three-column divider.
    return check_fmt("界 | e\xCC\x81\n--- | ---\nx | y\n",
                     "| 界  | e\xCC\x81   |\n"
                     "| --- | --- |\n"
                     "| x   | y   |\n");
}

TEST(fmt_pipe_table_semantic_roundtrips) {
    const char *cases[] = {
        "a | xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx | --- | --- |",
        "a | xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx :--- | ---:",
        "a | b\n--- | ---\nshort |\n1 | 2 | retained\n",
        "| a |\n| - |\n|\n",
        "a | b\n--- | ---\n`x\\|y` | a\\|b\n",
        "> a | b\n> --- | ---\n> x | y\n",
        "- a | b\n  --- | ---\n  x | y\n",
        // Formatting removes what kept these rows from being delimiters: a lazy
        // line, or indentation. After a hard break it cannot refill the line either.
        "> p  \n> | a |  \n| - |",
        "p  \n| a |  \n    | - |",
        "p  \na | b  \n    :--- | ---:",
        "a | b  \n    --- | ---  \nc | d",
        "- p  \n  | a |  \n      | - | ",
    };
    for (isize i = 0; i < countof(cases); i += 1)
        if (check_roundtrip(cases[i])) return 1;
    if (check_fmt("p  \n| a |  \n    | - |", "p  \n| a |  \n| \\- |\n")) return 1;
    // A header of dashes right under a paragraph would be taken for its delimiter.
    if (check_fmt("- p\n  | \\- |\n  | - |", "-   p\n    | \\-  |\n    | --- |\n")) return 1;
    // Only a whole delimiter row needs the escape.
    if (check_fmt("p  \n| -- -- |", "p  \n| -- -- |\n")) return 1;
    if (check_fmt("| -- -- |\n| --- |", "| -- -- |\n| ----- |\n")) return 1;
    return check_fmt("p  \n:-) hi  \n| - x", "p  \n:-) hi  \n| - x\n");
}

TEST(pipe_table_containers_and_setext) {
    char out[4096];
    const char *cases[] = {
        "> a | b\n> --- | ---\n> x | y\n",
        "- a | b\n  --- | ---\n  x | y\n",
    };
    for (isize i = 0; i < countof(cases); i += 1) {
        isize n = mm_to_html(str_from_cstr(cases[i]), out, sizeof out,
                             MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
        ASSERT(n > 0 && table_test_contains(((String){(u8 *)out, n}), S("<table>")));
        String html = {(u8 *)out, n};
        ASSERT(table_test_contains(html, i == 0 ? S("\n  <thead>\n  <tr>\n  <th>a</th>")
                                                : S("\n    <thead>\n    <tr>\n    <th>a</th>")));
        ASSERT(table_test_contains(html, i == 0 ? S("\n  </tbody>\n  </table>")
                                                : S("\n    </tbody>\n    </table>")));
    }
    return check_html("original heading\n---\n", "<h2>original heading</h2>");
}

TEST(pipe_table_after_paragraph_line) {
    // A delimiter row takes the paragraph's last line as its header, in both dialects.
    static const struct { const char *in, *html, *md; } cases[] = { // md: where Markdown differs
        {"p\n| a |\n| - |\n| b |\n",
         "<p>p</p>\n<table>\n<thead>\n<tr>\n<th>a</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td>b</td>\n</tr>\n</tbody>\n</table>\n", NULL},
        {"p\nq  \n    a | b\n--- | ---\n",
         "<p>p\nq</p>\n<table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n</table>\n", NULL},
        {"> p\n| a |\n> | - |\n",
         "<blockquote>\n<p>p</p>\n<table>\n<thead>\n<tr>\n<th>a</th>\n</tr>\n</thead>\n</table>\n</blockquote>\n", NULL},
        // Markup does not reach across the split.
        {"*p\n| a* |\n| - |\n",
         "<p>*p</p>\n<table>\n<thead>\n<tr>\n<th>a*</th>\n</tr>\n</thead>\n</table>\n", NULL},
        // Not from a lazy or code-deep delimiter, or with another column count.
        {"> p\n> | a |\n| - |\n", "<blockquote>\n<p>p\n| a |\n| - |</p>\n</blockquote>\n", NULL},
        {"p\n| a |\n    | - |\n", "<p>p\n| a |\n| - |</p>\n", "<p>p\n| a |\n    | - |</p>\n"},
        {"p\n| a | b |\n| - |\n", "<p>p\n| a | b |\n| - |</p>\n", NULL},
        // A delimiter that does not match leaves later ones a chance (Comrak gives up).
        {"p\n| a | b |\n| - |\n| - |\n",
         "<p>p\n| a | b |</p>\n<table>\n<thead>\n<tr>\n<th>-</th>\n</tr>\n</thead>\n</table>\n", NULL},
    };
    static u8 arena[1 << 20];
    char out[2048];
    for (isize i = 0; i < countof(cases); i += 1) for (int cm = 0; cm < 2; cm += 1) {
        MmDoc *doc = mm_parse(str_from_cstr(cases[i].in), arena, sizeof(arena), cm ? MM_DIALECT_COMMONMARK : MM_DIALECT_MARKDOWN);
        ASSERT(doc);
        isize n = mm_render_html(doc, out, sizeof(out), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
        const char *want = !cm && cases[i].md ? cases[i].md : cases[i].html;
        ASSERT(n > 0 && str_eq((String){(u8 *)out, n}, str_from_cstr(want)));
        doc = mm_parse(str_from_cstr(cases[i].in), arena, sizeof(arena),
                       (cm ? MM_DIALECT_COMMONMARK : MM_DIALECT_MARKDOWN) | MM_PARSE_NO_TABLE);
        ASSERT(doc);
        for (isize k = 0; k < doc->node_count; k += 1) ASSERT(doc->nodes[k].type != MM_NODE_TABLE);
    }
    // A bare `---` underlines a heading before it divides a table.
    if (check_html_cm("> p\n> | a |\n> ---", "<blockquote>\n  <h2>p\n| a |</h2>\n</blockquote>")) return 1;
    if (check_html("p\n| a |\n---", "<p>p</p>\n\n<h2>| a |</h2>")) return 1;
    // In CommonMark a list marker comes first; in Markdown it cannot interrupt.
    if (check_html_cm("p\na | b\n- | -", "<p>p\na | b</p>\n\n<ul>\n  <li>| -</li>\n</ul>")) return 1;
    return check_roundtrip("p\na | b\n--- | ---\nc | d\n\n- p\n  | a |\n  | - |\n");
}

TEST(fmt_bullet_padded)   { return check_fmt("- a", "-   a\n"); }
TEST(fmt_bullet_canonical){ return check_fmt("* a", "-   a\n"); }       // one bullet per depth
TEST(fmt_ordered_padded)  { return check_fmt("1. a\n2. b", "1.  a\n2.  b\n"); }
TEST(fmt_quote_padded)    { return check_fmt(">    a", "> a\n"); }
TEST(fmt_emph_underscore) { return check_fmt("a _b_ c", "a *b* c\n"); } // one delimiter
TEST(fmt_emph_star)       { return check_fmt("a *b* c", "a *b* c\n"); }
TEST(fmt_blocks_blank_separated) { return check_fmt("# H\n\np", "# H\n\np\n"); }

TEST(fmt_list_continuation_indent) { // wrapped at 72, continuation indents 4 spaces
    return check_fmt("- one two three four five six seven eight nine ten eleven twelve thirteen fourteen",
                     "-   one two three four five six seven eight nine ten eleven twelve\n"
                     "    thirteen fourteen\n");
}
TEST(fmt_quote_multi_para) { // bare '>' separates the two paragraphs
    return check_fmt("> a\n>\n> b", "> a\n>\n> b\n");
}

// One case per row of the formatter.c definition table.
TEST(fmt_wrap_joins_source_lines) { return check_fmt("a\nb  c\n\td", "a b c d\n"); }
TEST(fmt_wrap_avoids_block_start) { // "--" at a line start could open a list or rule
    return check_fmt("abcde abcde abcde abcde abcde abcde abcde abcde abcde abcde abcde abcde -- tail",
                     "abcde abcde abcde abcde abcde abcde abcde abcde abcde abcde abcde\n"
                     "abcde -- tail\n");
}
TEST(fmt_wrap_runs_long) { // no break inside a code span or a url
    return check_fmt("x `aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb` y",
                     "x\n`aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb`\ny\n");
}
TEST(fmt_wrap_in_quote) {
    return check_fmt("> aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm nnnn oooo",
                     "> aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm nnnn\n"
                     "> oooo\n");
}
TEST(fmt_para_start_escapes) {
    if (check_fmt("\\# a", "\\# a\n")) return 1;
    if (check_fmt("\\- a", "\\- a\n")) return 1;
    return check_fmt("1986\\. a", "1986\\. a\n");
}
TEST(fmt_heading_atx) {
    if (check_fmt("H\n=", "# H\n")) return 1;
    if (check_fmt("H\n---", "## H\n")) return 1;
    return check_fmt("### H ###", "### H\n");
}
TEST(fmt_heading_setext_keeps_hash) { return check_fmt("C #\n=", "C #\n===\n"); }
TEST(fmt_hard_break) { return check_fmt("a     \nb", "a  \nb\n"); }
TEST(fmt_code_block_blank_lines) {
    if (check_fmt("    x\n\n    y", "    x\n\n    y\n")) return 1;
    return check_fmt(">     x\n>\n>     y", ">     x\n>\n>     y\n");
}
TEST(fmt_code_first_in_item) { return check_fmt("-     code\n\n    para", "-     code\n\n    para\n"); }
TEST(fmt_custom_first_in_item) { return check_fmt("- {\n    x\n    }", "- {\n    x\n    }\n"); }
TEST(fmt_quote_lazy_line) { return check_fmt("> a\nb", "> a b\n"); }
TEST(fmt_quote_empty) { return check_fmt(">", ">\n"); }
TEST(fmt_bullets_by_depth) {
    return check_fmt("* a\n    + b\n        * c", "-   a\n    *   b\n        -   c\n");
}
TEST(fmt_ordered_renumbered) {
    return check_fmt("3. a\n3. b\n9. c", "1.  a\n2.  b\n3.  c\n");
}
TEST(fmt_ordered_wide_marker) {
    return check_fmt("1. a\n1. a\n1. a\n1. a\n1. a\n1. a\n1. a\n1. a\n1. a\n1. b",
                     "1.  a\n2.  a\n3.  a\n4.  a\n5.  a\n6.  a\n7.  a\n8.  a\n9.  a\n10. b\n");
}
TEST(fmt_empty_item) { return check_fmt("- a\n- \n- b", "-   a\n- \n-   b\n"); }
TEST(fmt_loose_list) { return check_fmt("- a\n\n- b", "-   a\n\n-   b\n"); }
TEST(fmt_tight_item_after_sublist) { // the blank line ends the sublist, list stays tight
    return check_fmt("- a\n  - b\n\n    c\n- d", "-   a\n    *   b\n\n    c\n-   d\n");
}
TEST(fmt_emphasis) {
    if (check_fmt("__a__ _b_", "**a** *b*\n")) return 1;
    if (check_fmt("**a *b* c**", "**a _b_ c**\n")) return 1;
    if (check_fmt("*a **b** c*", "*a __b__ c*\n")) return 1;
    return check_fmt("**a**_b_", "**a**_b_\n"); // would merge into a run of three
}
TEST(fmt_code_span_padding) {
    if (check_fmt("`a`", "`a`\n")) return 1;
    if (check_fmt("`` a`b ``", "``a`b``\n")) return 1;
    if (check_fmt("`` `a ``", "`` `a ``\n")) return 1;  // touches the fence
    if (check_fmt("`  `", "`  `\n")) return 1;     // empty content
    return check_fmt("`   `", "`   `\n");           // one space of content
}
TEST(fmt_inline_link_url_forms) {
    if (check_fmt("[a](b)", "[a](b)\n")) return 1;
    if (check_fmt("[a](<b c>)", "[a](<b c>)\n")) return 1;
    if (check_fmt("[a](<b)c>)", "[a](<b)c>)\n")) return 1;
    if (check_fmt("[a](<b\\>)", "[a](<b\\>)\n")) return 1;
    return check_fmt("[a](b 'say \"hi\"')", "[a](b 'say \"hi\"')\n");
}
TEST(fmt_link_text_brackets) { return check_fmt("[a \\[b\\]](/u)", "[a \\[b\\]](/u)\n"); }
TEST(fmt_shortcut_verbatim) { // the text is the label: escaping it would change the label
    return check_fmt("(\"[C:\\ONG.W95]\")", "(\"[C:\\ONG.W95]\")\n");
}
TEST(fmt_shortcut_brackets_when_needed) {
    if (check_fmt("[a][](b)\n\n[a]: /u", "[a][](b)\n\n  [a]: /u\n")) return 1;
    if (check_fmt("[foo] \n[]", "[foo][] []\n")) return 1;
    return check_fmt("[a \\[b\\]][]", "[a \\[b\\]][]\n");
}
TEST(fmt_bang_before_link) { return check_fmt("\\![foo]\n\n[foo]: /u", "\\![foo]\n\n  [foo]: /u\n"); }
TEST(fmt_image_alt_verbatim) { return check_fmt("![a *b*](u)", "![a *b*](u)\n"); }
TEST(escaped_greater_than) {
    int failed = check_html("a \\> b", "<p>a &gt; b</p>");
    failed += check_html("\\> q", "<p>&gt; q</p>");
    failed += check_html("`\\>` \\\\> \\<", "<p><code>\\&gt;</code> \\&gt; \\&lt;</p>");
    failed += check_html("[a](<b\\>) [c](d\\>e)", "<p><a href=\"b%5C\">a</a> <a href=\"d%3Ee\">c</a></p>");
    // Formatting drops the escape where it is idle and keeps it from opening a quote.
    failed += check_fmt("a \\> b", "a > b\n");
    failed += check_fmt("\\> q", "\\> q\n");
    failed += check_fmt("a  \n\\> q", "a  \n\\> q\n");
    failed += check_fmt("- \\> q", "-   \\> q\n");
    failed += check_roundtrip("> \\> q\n\n\\\\> \\\\\\>");
    return failed;
}
TEST(fmt_html_block_indent) { // dropping it would leave the closer deeper than its opener
    int failed = check_fmt("  <div>\na\n\nb\n  </div>\n\np", "  <div>\na\n\nb\n  </div>\n\np\n");
    return failed + check_roundtrip("  <div>\na\n\nb\n  </div>\n\np");
}
TEST(fmt_html_block_verbatim) { return check_fmt("<div>\n  x\n</div>", "<div>\n  x\n</div>\n"); }

// Reference definitions: lifted to the top level, after the block holding the
// first reference; unreferenced ones after the block before them.
TEST(fmt_def_after_first_reference) {
    return check_fmt("[1]: /u\n\np\n\nq [a][1]\n\nr [b][1]", "p\n\nq [a][1]\n\n  [1]: /u\n\nr [b][1]\n");
}
TEST(fmt_def_unreferenced_stays) {
    if (check_fmt("p\n\n[x]: /u\n\nq", "p\n\n  [x]: /u\n\nq\n")) return 1;
    return check_fmt("[x]: /u\n\np", "  [x]: /u\n\np\n");
}
TEST(fmt_def_duplicate_after_winner) { // [X] is first, so it wins; [x] must stay behind it
    return check_fmt("[X]: /2\n\np\n\nq [a][x]\n\n[x]: /1", "p\n\nq [a][x]\n\n  [X]: /2\n  [x]: /1\n");
}
TEST(fmt_def_out_of_quote) {
    return check_fmt("> q [a][r]\n>\n> [r]: /u", "> q [a][r]\n\n  [r]: /u\n");
}
TEST(fmt_def_fields) {
    if (check_fmt("[a]: <my url> 'say \"hi\"'\n\n[a]", "[a]\n\n  [a]: <my url> 'say \"hi\"'\n")) return 1;
    return check_fmt("[foo]: <>\n\n[foo]", "[foo]\n\n  [foo]: <>\n");
}

TEST(rt_tight_list)        { return check_roundtrip("- a\n- b\n- c"); }
TEST(rt_loose_list)        { return check_roundtrip("1. a\n\n2. b"); }
TEST(rt_tight_list_sublist){ return check_roundtrip("- a\n    - x\n    - y\n- b"); }
TEST(rt_multi_para_item)   { return check_roundtrip("- a\n\n    b"); }
TEST(rt_quote_multi_para)  { return check_roundtrip("> a\n>\n> b"); }
TEST(rt_code_in_quote)     { return check_roundtrip("> a\n>\n>     code"); }
TEST(rt_quote_in_list)     { return check_roundtrip("- a\n    > q"); }
TEST(rt_list_in_quote)     { return check_roundtrip("> - a\n> - b"); }
TEST(rt_fenced_code)       { return check_roundtrip("```python\nx=1\n\ny=2\n```"); }
TEST(rt_escaped_emphasis)  { return check_roundtrip("a \\*not emph\\* b"); }
TEST(rt_hard_break)        { return check_roundtrip("a  \nb"); }
TEST(rt_wrapped_paragraph) { return check_roundtrip("one two three\nfour five six"); }
TEST(rt_formatted_block_starters) {
    if (check_roundtrip("\\# literal")) return 1;
    if (check_roundtrip("\\* literal")) return 1;
    if (check_roundtrip("\\- literal")) return 1;
    if (check_roundtrip("1986\\. literal")) return 1;
    return check_roundtrip("\\-\\-\\-");
}
TEST(rt_formatted_continuation_starter) { return check_roundtrip("a\n\\# literal"); }
TEST(rt_link_destinations) { return check_roundtrip("[x](/a(b)c) [y](/a\\)b)"); }
TEST(empty_link_destination) { return check_html("[x]()", "<p><a href=\"\">x</a></p>"); }

// Backslash escapes: only the documented set is escapable; a backslash before
// anything else is a literal backslash.
TEST(backslash_escapable) { return check_html("a\\*b", "<p>a*b</p>"); }
TEST(backslash_literal)   { return check_html("a\\b c", "<p>a\\b c</p>"); }
TEST(backslash_before_digit_literal) { return check_html("x\\1y", "<p>x\\1y</p>"); }
TEST(rt_literal_backslash) { return check_roundtrip("a\\b and x\\1y"); }

// Custom spans: fmt re-emits the braces the parser consumed, so the span comes
// back as itself. A '{' that opened nothing goes out escaped instead, or the
// re-parse would find a span the first parse did not.
TEST(fmt_custom_span)         { return check_fmt("a {b} c", "a {b} c\n"); }
TEST(fmt_custom_span_verbatim) {
    const char *in = "before {  my   **dudes** \\} &amp; `}` {nested}  } after";
    if (check_fmt(in, "before {  my   **dudes** \\} &amp; `}` {nested}  } after\n")) return 1;
    if (check_roundtrip(in)) return 1;
    if (check_roundtrip("**before {  my **dudes**  } after**")) return 1;
    if (check_roundtrip("{[a} b](/u)")) return 1;
    if (check_roundtrip("{[hello {**world**}](/u)}")) return 1;
    return check_fmt("{aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa first  **x** second}",
                     "{aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa first  **x** second}\n");
}
TEST(fmt_custom_brace_escaped){ return check_fmt("x {unclosed", "x \\{unclosed\n"); }
TEST(rt_custom_span)          { return check_roundtrip("a {b} c"); }
TEST(rt_custom_span_empty)    { return check_roundtrip("{}"); }
TEST(rt_custom_span_inner_open) { return check_roundtrip("{a{b}c}"); }
TEST(rt_custom_span_markup)   { return check_roundtrip("{*x* `y` [z](/u)}"); }
TEST(rt_custom_span_unclosed) { return check_roundtrip("x {unclosed"); }
TEST(rt_custom_span_cross_line) { return check_roundtrip("a {b\nc} d"); }
TEST(rt_custom_span_escaped)  { return check_roundtrip("a \\{b} c"); }
TEST(rt_custom_span_in_quote) { return check_roundtrip("> a {b} c"); }
TEST(rt_custom_block)           { return check_roundtrip("{\nraw *x*\n}"); }
TEST(rt_custom_block_empty)     { return check_roundtrip("{\n}"); }
TEST(rt_custom_block_blank)     { return check_roundtrip("{\na\n\nb\n}"); }
TEST(rt_custom_block_unclosed)  { return check_roundtrip("{\neof"); }
TEST(rt_custom_block_in_quote)  { return check_roundtrip("> {\n> q\n> }"); }
TEST(rt_custom_block_in_list)   { return check_roundtrip("- a\n\n    {\n    x\n    }"); }
TEST(rt_custom_block_neighbours){ return check_roundtrip("before\n\n{\nx\n}\n\nafter"); }

// Reference links: definitions are kept positionally and the reference style is
// preserved (not flattened to inline), so format round-trips.
TEST(rt_reference_link)       { return check_roundtrip("see [a][1] now\n\n[1]: /u"); }
TEST(rt_reference_link_title) { return check_roundtrip("[a][1]\n\n[1]: /u \"t\""); }
TEST(rt_titled_def_then_quoted_line) { return check_roundtrip("[x]: /u \"first\"\n\"second\"\n\n[x][]"); }
TEST(rt_title_every_delimiter) { // no quote style is free, yet the title must survive formatting
    return check_roundtrip("[a](/u \"it's \"so\" (x) y\")\n\n[b](/u 'it's \"so\") y')\n\n[c][]\n\n[c]: /u \"it's \"so\") y\"");
}
TEST(rt_reference_title_quotes) { return check_roundtrip("[a][id]\n\n[id]: /u 'say \"hi\"'"); }
TEST(rt_reference_image)      { return check_roundtrip("![alt][img]\n\n  [img]: /pic.png"); }
TEST(fmt_undefined_ref_blank) { return check_fmt("[a]  [b] ![c] [d]", "[a] [b] ![c] [d]\n"); }
TEST(fmt_reference_link)      { return check_fmt("[a][1]\n\n[1]: /u", "[a][1]\n\n  [1]: /u\n"); }
TEST(rt_refdefs_grouped)      { return check_roundtrip("[a]: 1\n[b]: 2\n\n[c]: 3"); }
TEST(rt_refdef_positional)    { return check_roundtrip("p\n\n[x]: /u\n\nq uses [a][x]"); }

TEST(ast_equal_ref_vs_inline) { // a reference link must not equal an inline link
    String ia = S("[a][1]\n\n[1]: /u");
    String ib = S("[a](/u)");
    MmDoc *a = mm_parse(ia, g_fmt_arena_a, (isize)sizeof g_fmt_arena_a, MM_DIALECT_MARKDOWN);
    MmDoc *b = mm_parse(ib, g_fmt_arena_b, (isize)sizeof g_fmt_arena_b, MM_DIALECT_MARKDOWN);
    ASSERT(a && b);
    ASSERT(!mm_ast_equal(a, b));
    return 0;
}

TEST(reference_link_html_unchanged) { // HTML of a reference link is unaffected
    return check_html("see [a][1] now\n\n[1]: /u",
                      "<p>see <a href=\"/u\">a</a> now</p>");
}

// Shortcut ("[1]") and collapsed ("[a][]") reference styles round-trip and keep
// their form; a shortcut reference resolves to a link (here, inside a <sup>).
TEST(rt_shortcut_ref)   { return check_roundtrip("see [1] here\n\n[1]: #fn1"); }
TEST(rt_collapsed_ref)  { return check_roundtrip("[a][]\n\n[a]: /u"); }
TEST(rt_shortcut_in_sup){ return check_roundtrip("x<sup id=\"a\">[1]</sup>\n\n[1]: #fn1"); }
TEST(fmt_shortcut_ref)  { return check_fmt("[1]\n\n[1]: /u", "[1]\n\n  [1]: /u\n"); }
TEST(fmt_collapsed_ref) { return check_fmt("[a][]\n\n[a]: /u", "[a]\n\n  [a]: /u\n"); }
TEST(shortcut_ref_html) {
    return check_html("see [1]\n\n[1]: #f", "<p>see <a href=\"#f\">1</a></p>");
}

// A duplicated label resolves to its FIRST definition (CommonMark; Markdown.pl
// overwrites %g_urls as it scans and so takes the last). The policy is the
// renderer's -- collect_refs appends in document order and lookup_ref stops at the
// first match. Second case: definitions in separate MM_NODE_REF_DEFS groups.
TEST(dup_ref_def_first_wins) {
    if (check_html("[foo]\n\n[foo]: first\n[foo]: second",
                   "<p><a href=\"first\">foo</a></p>")) return 1;
    return check_html("[foo]: /url1\n\n[foo]: /url2\n\n[bar][foo]",
                      "<p><a href=\"/url1\">bar</a></p>");
}

// Undefined references: the renderer resolves the label and, finding no
// definition, emits the literal source text per style.
TEST(undef_shortcut_ref_html) { return check_html("see [x] now", "<p>see [x] now</p>"); }
TEST(undef_full_ref_html)     { return check_html("see [a][b] now", "<p>see [a][b] now</p>"); }
TEST(undef_collapsed_ref_html){ return check_html("see [a][] now", "<p>see [a][] now</p>"); }
TEST(ref_blank_count) {
    static u8 arena[1 << 16];
    MmDoc *doc = mm_parse(S("[a]   [b] [c][d] [e] [] [f]"), arena, sizeof(arena), MM_DIALECT_MARKDOWN);
    static const int want[] = {3, 0, 1, 0};
    int seen = 0;
    ASSERT(doc);
    for (isize i = 0; i < doc->node_count; i += 1)
        if (doc->nodes[i].type == MM_NODE_LINK) { ASSERT(seen < 4 && doc->nodes[i].aux == want[seen]); seen += 1; }
    ASSERT(seen == 4);
    return 0;
}

TEST(undef_ref_keeps_blanks) {
    int failed = check_html("run [options] [output] now", "<p>run [options] [output] now</p>");
    failed += check_html("![a]  [b] and [c] []", "<p>![a]  [b] and [c] []</p>");
    failed += check_html("[*a*] [b]", "<p>[<em>a</em>] [b]</p>");
    failed += check_html("[a] [b]\n\n[b]: /u", "<p><a href=\"/u\">a</a></p>");
    return failed;
}

TEST(unresolved_reference_text_and_image_alt_chunks) {
    if (check_commonmark("[*x*][missing\\!]\n", "<p>[<em>x</em>][missing!]</p>\n")) return 1;
    if (check_commonmark("[x][missing&#92;!]\n", "<p>[x][missing!]</p>\n")) return 1;
    // Unresolved, a CommonMark description is still its alt text.
    if (check_commonmark("![*x* &amp; <b>][missing\\!]\n",
        "<p>![x &amp; &lt;b&gt;][missing!]</p>\n")) return 1;
    if (check_commonmark("> [x][mis\n> sing]\n",
        "<blockquote>\n<p>[x][mis\nsing]</p>\n</blockquote>\n")) return 1;
    if (check_commonmark("> ![a\n> *b* &amp;][missing]\n",
        "<blockquote>\n<p>![a\nb &amp;][missing]</p>\n</blockquote>\n")) return 1;
    return check_html("![*x* &amp; <b>][missing]",
        "<p>![*x* &amp;amp; &lt;b&gt;][missing]</p>");
}

// Write `count` label characters: the unit repeated, then 'a' to fill.
static isize label_fill(u8 *out, const char *unit, int unit_chars, int count) {
    isize n = 0;
    for (; count >= unit_chars; count -= unit_chars)
        for (const char *c = unit; *c; c += 1) out[n++] = (u8)*c;
    for (; count > 0; count -= 1) out[n++] = 'a';
    return n;
}

TEST(cm_label_character_limit) {
    // Characters per unit: an escape is two, whatever it renders as.
    static const struct { const char *unit; int chars; } units[] = {
        {"a", 1}, {"\xC3\xA9", 1}, {"\xE4\xB8\x96", 1}, {"\xF0\x9F\x90\xAD", 1}, {"\\]", 2}, {"\xC3\xA9\\[", 3},
    };
    // Each form wraps the label; `%` marks it. A definition elsewhere keeps [x] resolvable.
    static const char *forms[] = {"[%]: /u\n", "> [%]: /u\n", "[%]\n\n[%]: /u\n", "[%][]\n\n[%]: /u\n", "[x][%]\n\n[%]: /u\n\n[x]: /x\n"};
    static u8 src[16384], label[8192];
    static char out[65536];
    for (isize u = 0; u < countof(units); u += 1) for (int count = 998; count <= 1000; count += 1) {
        isize len = label_fill(label, units[u].unit, units[u].chars, count);
        for (isize f = 0; f < countof(forms); f += 1) {
            isize n = 0;
            for (const char *c = forms[f]; *c; c += 1) {
                if (*c == '%') { mem_copy(src + n, label, len); n += len; }
                else src[n++] = (u8)*c;
            }
            static u8 arena[1 << 20];
            MmDoc *doc = mm_parse((String){src, n}, arena, sizeof(arena), MM_DIALECT_COMMONMARK);
            ASSERT(doc);
            isize written = mm_render_html(doc, out, sizeof(out), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
            ASSERT(written >= 0);
            String html = {(u8 *)out, written};
            int defs = 0;
            for (isize i = 0; i < doc->node_count; i += 1) defs += doc->nodes[i].type == MM_NODE_REF_DEF;
            int fits = count <= 999;
            ASSERT(defs == fits + (f == 4));
            if (f < 2) continue;
            ASSERT(table_test_contains(html, S("href=\"/u\"")) == fits);
            // Too long to be a label, the second bracket leaves [x] as a shortcut.
            if (f == 4) ASSERT(table_test_contains(html, S("href=\"/x\"")) == !fits);
        }
    }
    return 0;
}

TEST(cm_shortcut_before_malformed_label) {
    int failed = 0;
    failed += check_html_cm("[x][unfinished\n\n[x]: /u", "<p><a href=\"/u\">x</a>[unfinished</p>");
    failed += check_html_cm("[x][y[z]]\n\n[x]: /u\n[z]: /z",
        "<p><a href=\"/u\">x</a>[y<a href=\"/z\">z</a>]</p>");
    failed += check_html_cm("[x][[y]]\n\n[x]: /u\n[y]: /y",
        "<p><a href=\"/u\">x</a>[<a href=\"/y\">y</a>]</p>");
    failed += check_html_cm("![x][unfinished\n\n[x]: /u", "<p><img src=\"/u\" alt=\"x\" />[unfinished</p>");
    failed += check_html_cm("> [x][a\n> b\n\n[x]: /u",
        "<blockquote>\n  <p><a href=\"/u\">x</a>[a\nb</p>\n</blockquote>");
    // A blank label is malformed; an empty one is the collapsed form.
    failed += check_html_cm("[x][ ]\n\n[x]: /u", "<p><a href=\"/u\">x</a>[ ]</p>");
    failed += check_html_cm("[x][]\n\n[x]: /u", "<p><a href=\"/u\">x</a></p>");
    // Undefined, everything stays text; a well-formed label is still the reference.
    failed += check_html_cm("[q][unfinished", "<p>[q][unfinished</p>");
    failed += check_html_cm("[q][y[z]]\n\n[z]: /z", "<p>[q][y<a href=\"/z\">z</a>]</p>");
    failed += check_html_cm("[x][y][z\n\n[x]: /u\n[y]: /y", "<p><a href=\"/y\">x</a>[z</p>");
    return failed;
}

TEST(cm_inner_link_after_blank) { // whitespace before the destination must not hide an inner link
    int failed = 0;
    failed += check_html_cm("[a [x]( /u) b](/v)", "<p>[a <a href=\"/u\">x</a> b](/v)</p>");
    failed += check_html_cm("[a [x](\t/u) b](/v)", "<p>[a <a href=\"/u\">x</a> b](/v)</p>");
    failed += check_html_cm("> [a [x](\n> /u) b](/v)",
        "<blockquote>\n  <p>[a <a href=\"/u\">x</a> b](/v)</p>\n</blockquote>");
    failed += check_html_cm("[a [x]( ) b](/v)", "<p>[a <a href=\"\">x</a> b](/v)</p>");
    failed += check_html_cm("[a [x]( /u b](/v)", "<p><a href=\"/v\">a [x]( /u b</a></p>");
    return failed;
}

TEST(inner_explicit_ref_precedes_outer_ref) {
    const char *in = "[foo *bar [baz][ref]*][ref]\n\n[ref]: /uri\n";
    const char *html = "<p>[foo <em>bar <a href=\"/uri\">baz</a></em>]<a href=\"/uri\">ref</a></p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    // The precedence is syntactic, not dependent on whether a label has been
    // defined yet. Only the outer label has a definition in this case.
    in = "[foo *bar [baz][inner]*][outer]\n\n[outer]: /out\n";
    html = "<p>[foo <em>bar [baz][inner]</em>]<a href=\"/out\">outer</a></p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    // A real inline destination is stronger than an inner reference candidate.
    in = "[a [b][ref] c](z)\n\n[ref]: /u\n";
    html = "<p><a href=\"z\">a [b][ref] c</a></p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    return 0;
}

TEST(inner_ref_inert_inside_code_html_or_image) {
    const char *in = "[a `[b][ref]` c][outer]\n\n[ref]: /in\n[outer]: /out\n";
    const char *html = "<p><a href=\"/out\">a <code>[b][ref]</code> c</a></p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    in = "[a <span data-x=\"[b][ref]\"> c][outer]\n\n[ref]: /in\n[outer]: /out\n";
    html = "<p><a href=\"/out\">a <span data-x=\"[b][ref]\"> c</a></p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    in = "[a ![b][ref] c][outer]\n\n[ref]: /pic\n[outer]: /out\n";
    html = "<p><a href=\"/out\">a <img src=\"/pic\" alt=\"b\" /> c</a></p>";
    return check_html(in, html) || check_html_cm(in, html);
}

TEST(nested_shortcut_label) {
    const char *in = "[[*foo* bar]]\n\n[*foo* bar]: /url \"title\"\n";
    const char *html = "<p>[<a href=\"/url\" title=\"title\"><em>foo</em> bar</a>]</p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    in = "[[foo]]\n\n[foo]: /in\n";
    html = "<p>[<a href=\"/in\">foo</a>]</p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    in = "[foo]: /in\n\n[[foo]]\n";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    in = "[[foo]]\n";
    if (check_html(in, "<p>[[foo]]</p>") || check_html_cm(in, "<p>[[foo]]</p>")) return 1;
    // Only shortcuts reject nested labels: an inline link may contain brackets.
    in = "[[foo]](/out)\n\n[foo]: /in\n";
    html = "<p><a href=\"/out\">[foo]</a></p>";
    if (check_html(in, html) || check_html_cm(in, html)) return 1;
    return check_html_cm("[\\[foo\\]]\n\n[\\[foo\\]]: /u\n",
                         "<p><a href=\"/u\">[foo]</a></p>");
}

TEST(p7_ref_fields_source_backed) {
    static const char nested[] = "[[*foo* bar]]\n\n[*foo* bar]: /url \"title\"\n";
    static const char explicit_ref[] = "[foo *bar [baz][ref]*][ref]\n\n[ref]: /uri\n";
    char arena[65536];
    for (int dialect = MM_DIALECT_MARKDOWN; dialect <= MM_DIALECT_COMMONMARK; dialect += 1) {
        MmDoc *doc = mm_parse(str_from_cstr(nested), arena, sizeof arena, (MmParseMode)dialect);
        ASSERT(doc != NULL);
        isize link = 0;
        while (link < doc->node_count && doc->nodes[link].type != MM_NODE_LINK) link += 1;
        ASSERT(link + 1 < doc->node_count);
        MmNode *label = &doc->nodes[link + 1];
        ASSERT(label->type == MM_NODE_LABEL);
        ASSERT(doc->base + label->text_off == (const u8 *)nested + 2);
        ASSERT(str_eq((String){(u8 *)doc->base + label->text_off, label->text_len}, S("*foo* bar")));

        doc = mm_parse(str_from_cstr(explicit_ref), arena, sizeof arena, (MmParseMode)dialect);
        ASSERT(doc != NULL);
        link = 0;
        while (link < doc->node_count && doc->nodes[link].type != MM_NODE_LINK) link += 1;
        ASSERT(link + 1 < doc->node_count);
        label = &doc->nodes[link + 1];
        ASSERT(label->type == MM_NODE_LABEL);
        ASSERT(doc->base + label->text_off == (const u8 *)explicit_ref + 16);
        ASSERT(str_eq((String){(u8 *)doc->base + label->text_off, label->text_len}, S("ref")));
    }
    return 0;
}

TEST(ast_equal_shortcut_vs_full) { // shortcut [1] != full [1][1] (different style)
    String ia = S("[1]\n\n[1]: /u");
    String ib = S("[1][1]\n\n[1]: /u");
    MmDoc *a = mm_parse(ia, g_fmt_arena_a, (isize)sizeof g_fmt_arena_a, MM_DIALECT_MARKDOWN);
    MmDoc *b = mm_parse(ib, g_fmt_arena_b, (isize)sizeof g_fmt_arena_b, MM_DIALECT_MARKDOWN);
    ASSERT(a && b);
    ASSERT(!mm_ast_equal(a, b));
    return 0;
}

TEST(fmt_hr_canonical) { return check_fmt("a\n\n- - -\n\nb", "a\n\n___\n\nb\n"); }

// Inputs the node-for-node formatter got wrong or the canonical one first did:
// CommonMark 0.31.2 examples read as Markdown (see NOTICE.md), followed
// by two cases for bracketed paths and escaped angle brackets.
TEST(rt_former_failures) {
    static const char *const in[] = {
        "-\t\tfoo\n", // #7
        "- Foo\n- * * *\n", // #61
        "   ```\n   aaa\n    aaa\n  aaa\n   ```\n", // #133
        "   [foo]: \n      /url  \n           'the title'  \n\n[foo]\n", // #193
        "[Foo bar]:\n<my url>\n'title'\n\n[Foo bar]\n", // #195
        "[foo]: /url '\ntitle\nline1\nline2\n'\n\n[foo]\n", // #196
        "[foo]:\n/url\n\n[foo]\n", // #198
        "[foo]: <>\n\n[foo]\n", // #200
        ">\n", // #239
        ">\n>  \n> \n", // #240
        "   > > 1.  one\n>>\n>>     two\n", // #259
        "1.     indented code\n\n   paragraph\n\n       more code\n", // #273
        "1.      indented code\n\n   paragraph\n\n       more code\n", // #274
        "-\n  foo\n-\n  ```\n  bar\n  ```\n-\n      baz\n", // #278
        "- foo\n-   \n- bar\n", // #282
        "- a\n  - b\n\n    c\n- d\n", // #319
        "* foo\n  * bar\n\n  baz\n", // #325
        "`  ``  `\n", // #331
        "` `\n`  `\n", // #334 with an ASCII space instead of NBSP
        "[link](</my uri>)\n", // #489
        "[a](<b)c>)\n", // #492
        "[link](<foo\\>)\n", // #493
        "[link](<foo(and(bar)>)\n", // #499
        "[link [foo [bar]]](/uri)\n", // #512
        "[foo [bar](/uri)](/uri)\n", // #518
        "[foo *[bar [baz](/uri)](/uri)*](/uri)\n", // #519
        "*foo [bar* baz]\n", // #523
        "[link [foo [bar]]][ref]\n\n[ref]: /uri\n", // #528
        "[foo [bar](/uri)][ref]\n\n[ref]: /uri\n", // #532
        "[foo] \n[]\n\n[foo]: /url \"title\"\n", // #556
        "[foo*]: /url\n\n*[foo*]\n", // #564
        "![foo] \n[]\n\n[foo]: /url \"title\"\n", // #587
        "\\![foo]\n\n[foo]: /url \"title\"\n", // #593
        "Open (\"[D:\\NOTES.TXT]\"), then save",
        "**index [--tag \\<NAME\\>]... [--quiet] [--] \\<FILE\\>...**",
    };
    for (isize i = 0; i < countof(in); i += 1) if (check_roundtrip(in[i])) return 1;
    return 0;
}

// The dump sees meaning, not spelling.
static int check_dump(const char *x, const char *y, int same) {
    MmDoc *a = mm_parse(str_from_cstr(x), g_fmt_arena_a, (isize)sizeof g_fmt_arena_a, MM_DIALECT_MARKDOWN);
    MmDoc *b = mm_parse(str_from_cstr(y), g_fmt_arena_b, (isize)sizeof g_fmt_arena_b, MM_DIALECT_MARKDOWN);
    isize da = a ? mm_ast_dump(a, g_dump_a, (isize)sizeof g_dump_a) : -1;
    isize db = b ? mm_ast_dump(b, g_dump_b, (isize)sizeof g_dump_b) : -1;
    if (da < 0 || db < 0) { eprint(S("dump failed\n")); return 1; }
    if (str_eq((String){(u8 *)g_dump_a, da}, (String){(u8 *)g_dump_b, db}) == same) return 0;
    eprint(same ? S("DUMP differs for [") : S("DUMP equal for ["));
    eprint_cstr(x); eprint(S("] vs [")); eprint_cstr(y); eprint(S("]\n"));
    eprint((String){(u8 *)g_dump_a, da});
    return 1;
}
TEST(dump_ignores_spelling) {
    if (check_dump("*a* __b__", "_a_ **b**", 1)) return 1;
    if (check_dump("* a\n* b", "- a\n+ b", 1)) return 1;
    if (check_dump("H\n=", "# H #", 1)) return 1;
    if (check_dump("a\nb *c\nd*", "a b *c d*", 1)) return 1;
    if (check_dump("a  \nb", "a     \nb", 1)) return 1;
    if (check_dump("[a][]\n\n[a]: /u", "[a]\n\n[a]: /u", 1)) return 1;
    if (check_dump("[r]: /u\n\np [a][r]", "p [a][r]\n\n  [r]: /u", 1)) return 1;
    return check_dump("> a\nb", "> a\n> b", 1);
}
TEST(dump_sees_meaning) {
    if (check_dump("- a\n- b", "- a\n\n- b", 0)) return 1;   // tight vs loose
    if (check_dump("[a](/u)", "[a](/v)", 0)) return 1;
    if (check_dump("# a", "## a", 0)) return 1;
    if (check_dump("    x", "    y", 0)) return 1;
    if (check_dump("*a*", "**a**", 0)) return 1;
    if (check_dump("a\\*b", "a*b*", 0)) return 1;
    if (check_dump("[x]: /1\n[x]: /2", "[x]: /2\n[x]: /1", 0)) return 1; // who wins
    return check_dump("1. a", "- a", 0);
}

TEST(ast_equal_detects_change) { // a corrupted re-parse must be caught
    String ia = S("hello *world*");
    String ib = S("hello world"); // emphasis dropped
    MmDoc *a = mm_parse(ia, g_fmt_arena_a, (isize)sizeof g_fmt_arena_a, MM_DIALECT_MARKDOWN);
    MmDoc *b = mm_parse(ib, g_fmt_arena_b, (isize)sizeof g_fmt_arena_b, MM_DIALECT_MARKDOWN);
    ASSERT(a && b);
    ASSERT(mm_ast_equal(a, a));
    ASSERT(!mm_ast_equal(a, b));
    return 0;
}

// =============================================================================
// Documented-rule gap tests (Gruber Markdown docs)
//
// One test per documented Markdown rule/peculiarity not already covered above.
// Expected output encodes the DESIRED (spec) behavior, so a failure flags a real
// divergence to triage (fix the parser, or accept and adjust/delete the test).
// =============================================================================

// Headers: atx supports levels 1-6; closing hashes are cosmetic and need not
// match the opening count (only the opening run sets the level).
TEST(atx_h6)               { return check_html("###### h", "<h6>h</h6>"); }
TEST(atx_close_mismatch)   { return check_html("### T #", "<h3>T</h3>"); }

// Blockquotes: lazy continuation (only the first line needs '>'); nesting via
// additional '>' levels.
TEST(bq_lazy_continuation) {
    return check_html("> a\nb", "<blockquote>\n  <p>a\nb</p>\n</blockquote>");
}
// CommonMark laziness diverges from Gruber's "Back to the first level" prose:
// the lone '>' on line 3 is consumed by the outer quote and 'c' lazily continues
// the still-open inner paragraph 'b'. A blank '>' line would be needed to return
// to level 1. (Decision 2026-07-05: CommonMark behavior is intended.)
TEST(bq_nested) {
    return check_html("> a\n> > b\n> c",
        "<blockquote>\n  <p>a</p>\n  <blockquote>\n    <p>b\nc</p>\n  </blockquote>\n</blockquote>");
}

// Lists: '*', '+', '-' are interchangeable bullet markers; a marker may be
// indented up to three spaces (four is a code block, see indented_list_marker_is_code).
TEST(bullet_plus)          { return check_html("+ a\n+ b", "<ul>\n  <li>a</li>\n  <li>b</li>\n</ul>"); }
TEST(bullet_dash)          { return check_html("- a\n- b", "<ul>\n  <li>a</li>\n  <li>b</li>\n</ul>"); }
TEST(list_marker_indent_3) { return check_html("   * a", "<ul>\n  <li>a</li>\n</ul>"); }

// Lists: a number-period-space at line start triggers an ordered list by
// accident; backslash-escaping the period avoids it.
TEST(accidental_ol)        { return check_html("1986. text", "<ol>\n  <li>text</li>\n</ol>"); }
TEST(escaped_ol_period)    { return check_html("1986\\. text", "<p>1986. text</p>"); }

// Horizontal rules: three or more '-', '*', or '_' on a line by themselves.
TEST(hr_underscores)       { return check_html("___", "<hr />"); }
TEST(hr_asterisks)         { return check_html("***", "<hr />"); }

// Reference links: optional space between the bracket sets; titles may be in
// single quotes or parentheses; the URL may be wrapped in angle brackets;
// reference names are not case sensitive.
TEST(ref_space_brackets)   { return check_html("see [a] [1] now\n\n[1]: /u",
                                 "<p>see <a href=\"/u\">a</a> now</p>"); }
TEST(ref_title_parens)     { return check_html("[a][1]\n\n[1]: /u (t)",
                                 "<p><a href=\"/u\" title=\"t\">a</a></p>"); }
TEST(ref_title_single_q)   { return check_html("[a][1]\n\n[1]: /u 't'",
                                 "<p><a href=\"/u\" title=\"t\">a</a></p>"); }
TEST(ref_url_angle)        { return check_html("[a][1]\n\n[1]: <http://x/>",
                                 "<p><a href=\"http://x/\">a</a></p>"); }
TEST(ref_case_insensitive) { return check_html("[a][FOO]\n\n[foo]: /u",
                                 "<p><a href=\"/u\">a</a></p>"); }

// Images: inline title attribute.
TEST(image_inline_title)   { return check_html("![a](/u \"t\")",
                                 "<p><img src=\"/u\" alt=\"a\" title=\"t\" /></p>"); }

// Inline HTML: Markdown syntax is not processed within a block-level HTML tag.
TEST(block_html_no_md)     { return check_html("<div>\n*x*\n</div>", "<div>\n*x*\n</div>"); }

// -----------------------------------------------------------------------------
// HTML block extent, the third dialect split on the block pass. CommonMark has
// seven types with three different end conditions; the Markdown dialect keeps
// mausmark's own rule, which seeks the matching close tag across blank lines and
// falls back to the first blank line when none appears.
//
// Every case below is a pair, because the whole point is that the same bytes
// mean different things. The end conditions were pinned against cmark, not read
// off the spec text -- the list mausmark had was wrong in both directions.
// -----------------------------------------------------------------------------
// -----------------------------------------------------------------------------
// Ordered-list markers, the fourth block-pass dialect split. Three CommonMark
// additions, all on `list_cm`: `)` as a delimiter, a 9-digit cap, and a start
// number that means something. Markdown.pl's marker regex is `\d+\.` and Gruber
// is explicit that "the actual numbers you use to mark the list have no effect
// on the HTML output", so the Markdown dialect has none of the three.
// -----------------------------------------------------------------------------
// An empty title is not an absent one. `[a](b "")` renders title="" and
// `[a](b)` renders no attribute at all, so a zero-length MM_NODE_TITLE has to exist
// -- the node's presence is the whole signal. Two guards used to collapse them:
// emit_link_field treated empty as absent, and p_doc mapped a zero-length range
// to a NULL pointer, which is why the wrapped-paragraph case is here too (that
// is the copy path). Unconditional: it is a representation fix, not a rule.
// `<http://x/>` and `[http://x/](http://x/)` render identically, so the AST is
// the only place the difference can live -- and it must, because the AST is meant
// to represent its input closely enough to re-render it. MM_REF_AUTOLINK_URI is the
// spelling; MM_REF_AUTOLINK_EMAIL already did this job for the other form.
//
// Note this is deliberately NOT cmark's behaviour: `cmark --to commonmark`
// normalises `[u](u)` *into* `<u>`, discarding the distinction in the other
// direction. Unconditional, since it is about representing the source rather
// than about either dialect's rules.
TEST(fmt_autolink_spelling_preserved) {
    if (check_fmt("<http://x/>", "<http://x/>\n")) return 1;
    if (check_fmt("<me@ex.com>", "<me@ex.com>\n")) return 1;
    if (check_fmt("[http://x/](http://x/)", "[http://x/](http://x/)\n")) return 1;
    return check_fmt("[t](http://x/)", "[t](http://x/)\n");
}

// A URI autolink carries its own url, so it must not take the label lookup that
// a reference style does -- the gate was `!= MM_REF_INLINE`, which was right only
// while EMAIL was the single exception.
TEST(autolink_uri_takes_no_lookup) {
    return check_html_cm("<http://x/> and [a][r]\n\n[r]: u",
                         "<p><a href=\"http://x/\">http://x/</a> and <a href=\"u\">a</a></p>");
}

TEST(link_title_empty_vs_absent) {
    if (check_html("[a](b \"\")", "<p><a href=\"b\" title=\"\">a</a></p>")) return 1;
    if (check_html("[a](b)", "<p><a href=\"b\">a</a></p>")) return 1;
    if (check_html("![i](b \"\")", "<p><img src=\"b\" alt=\"i\" title=\"\" /></p>")) return 1;
    // The copy path: a link on the second line of a soft-wrapped paragraph.
    if (check_html("wrap\nline [a](b \"\") y",
                   "<p>wrap\nline <a href=\"b\" title=\"\">a</a> y</p>")) return 1;
    // A reference definition carries it the same way, via collect_refs.
    return check_html("[g]: h \"\"\n\n[g]", "<p><a href=\"h\" title=\"\">g</a></p>");
}

// The formatter must keep it, or run_format's check fires on any document with
// an empty title.
TEST(fmt_link_title_empty) {
    return check_fmt("[a](b \"\") and [c](d)", "[a](b \"\") and [c](d)\n");
}

TEST(list_cm_ordered_start) {
    // Omitted for 1, leading zeros stripped, and 0 is a real start value.
    if (check_html_cm("1. a", "<ol>\n  <li>a</li>\n</ol>")) return 1;
    if (check_html_cm("2. a", "<ol start=\"2\">\n  <li>a</li>\n</ol>")) return 1;
    if (check_html_cm("003. a", "<ol start=\"3\">\n  <li>a</li>\n</ol>")) return 1;
    if (check_html_cm("0. a", "<ol start=\"0\">\n  <li>a</li>\n</ol>")) return 1;
    // Markdown records no number at all, so there is nothing to emit.
    return check_html("003. a", "<ol>\n  <li>a</li>\n</ol>");
}

TEST(list_cm_ordered_delim) {
    // `)` is a marker only in CommonMark; in Markdown the line is a paragraph.
    if (check_html_cm("10) a", "<ol start=\"10\">\n  <li>a</li>\n</ol>")) return 1;
    return check_html("10) a", "<p>10) a</p>");
}

TEST(list_cm_digit_cap) {
    // Nine digits is a list, ten is a paragraph. Markdown caps nothing.
    if (check_html_cm("123456789. ok", "<ol start=\"123456789\">\n  <li>ok</li>\n</ol>")) return 1;
    if (check_html_cm("1234567890. no", "<p>1234567890. no</p>")) return 1;
    return check_html("1234567890. no", "<ol>\n  <li>no</li>\n</ol>");
}

TEST(list_cm_marker_change) {
    // A changed bullet char or ordered delimiter starts a new list in
    // CommonMark; Markdown.pl continues the one that is open.
    if (check_html_cm("- a\n+ b", "<ul>\n  <li>a</li>\n</ul>\n\n<ul>\n  <li>b</li>\n</ul>")) return 1;
    if (check_html("- a\n+ b", "<ul>\n  <li>a</li>\n  <li>b</li>\n</ul>")) return 1;
    if (check_html_cm("1. a\n2) b",
        "<ol>\n  <li>a</li>\n</ol>\n\n<ol start=\"2\">\n  <li>b</li>\n</ol>")) return 1;
    // Same char: still one list, in both dialects.
    return check_html_cm("- a\n- b", "<ul>\n  <li>a</li>\n  <li>b</li>\n</ul>");
}

TEST(html_block_cm_type1) { // pre/script/style/textarea: close tag, blanks are content
    if (check_html_cm("<pre>\na\n\nb\n</pre>\nc", "<pre>\na\n\nb\n</pre>\n\n<p>c</p>")) return 1;
    // Any of the four ends it, not the one that opened it.
    if (check_html_cm("<pre>\na\n</style>\nb", "<pre>\na\n</style>\n\n<p>b</p>")) return 1;
    // Markdown seeks `</pre>`, never finds one, and runs to EOF.
    return check_html("<pre>\na\n</style>\nb", "<pre>\na\n</style>\nb");
}

TEST(html_block_cm_type6) { // the 62-name list: first blank line, close tag ignored
    if (check_html_cm("<div>\na\n\nb", "<div>\na\n\n<p>b</p>")) return 1;
    // No blank line, so the block runs to EOF and `b` is inside it -- where
    // Markdown stops at the close tag it was looking for.
    if (check_html_cm("<div>\na\n</div>\nb", "<div>\na\n</div>\nb")) return 1;
    if (check_html("<div>\na\n</div>\nb", "<div>\na\n</div>\n\n<p>b</p>")) return 1;
    // `<details>` is type 6 in CommonMark and absent from Markdown's whitelist.
    // This one costs a curl document of byte-agreement with cmark.
    if (check_html_cm("<details>\na\n</details>", "<details>\na\n</details>")) return 1;
    return check_html("<details>\na\n</details>", "<p><details>\na\n</details></p>");
}

TEST(html_block_cm_type7) { // one complete tag alone on the line
    if (check_html_cm("<a href=\"x\">\n*b*\n</a>", "<a href=\"x\">\n*b*\n</a>")) return 1;
    // Not alone on the line: no block, and the tag is an inline span.
    if (check_html_cm("<a href=\"x\"> t", "<p><a href=\"x\"> t</p>")) return 1;
    // Type 7 alone among the seven cannot interrupt a paragraph.
    if (check_html_cm("para\n<a href=\"x\">", "<p>para\n<a href=\"x\"></p>")) return 1;
    // `del` is type 7, not type 6: a block when alone, a paragraph otherwise.
    // Markdown has it in its whitelist, so it is a block either way.
    if (check_html_cm("<del>\na\n\nb", "<del>\na\n\n<p>b</p>")) return 1;
    if (check_html_cm("<del>x</del>", "<p><del>x</del></p>")) return 1;
    return check_html("<del>x</del>", "<del>x</del>");
}

TEST(html_block_cm_type3) { // `<?`..`?>` is a block start only in CommonMark
    if (check_html_cm("<?php\nx\n?>\ny", "<?php\nx\n?>\n\n<p>y</p>")) return 1;
    return check_html("<?php\nx\n?>\ny", "<p>&lt;?php\nx\n?&gt;\ny</p>");
}

TEST(html_block_cm_paragraph_interrupt) {
    // A type-6 closing </td> interrupts the paragraph after a type-6 block's
    // blank-line end; the old Markdown-only tag list did not contain 'td'.
    return check_commonmark("<table><tr><td>\n<pre>\n**Hello**,\n\n_world_.\n</pre>\n</td></tr></table>\n",
        "<table><tr><td>\n<pre>\n**Hello**,\n<p><em>world</em>.\n</pre></p>\n</td></tr></table>\n");
}

TEST(html_block_cm_in_containers) {
    if (check_commonmark("> <div>\n> foo\n\nbar\n",
        "<blockquote>\n<div>\nfoo\n</blockquote>\n<p>bar</p>\n")) return 1;
    if (check_commonmark("- <div>\n- foo\n",
        "<ul>\n<li>\n<div>\n</li>\n<li>foo</li>\n</ul>\n")) return 1;
    if (check_commonmark("> <!-- x\n> y -->\n> *after*\n",
        "<blockquote>\n<!-- x\ny -->\n<p><em>after</em></p>\n</blockquote>\n")) return 1;
    if (check_commonmark("> <pre>\n> \n> **raw**\n> </pre>\n> *after*\n",
        "<blockquote>\n<pre>\n\n**raw**\n</pre>\n<p><em>after</em></p>\n</blockquote>\n")) return 1;
    if (check_commonmark("- <pre>\n\n  *raw*\n",
        "<ul>\n<li>\n<pre>\n\n*raw*\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("> <pre>\n> \n",
        "<blockquote>\n<pre>\n\n</blockquote>\n")) return 1;
    if (check_commonmark("- <pre>\n  ",
        "<ul>\n<li>\n<pre>\n\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- <!-- x\n\n  *raw*\n",
        "<ul>\n<li>\n<!-- x\n\n*raw*\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("> <span>\n> raw\n>\n> *after*\n",
        "<blockquote>\n<span>\nraw\n<p><em>after</em></p>\n</blockquote>\n")) return 1;
    // The original dialect still treats an HTML-looking tag in a container as
    // inline HTML in a paragraph; no implicit promotion from renderer mode.
    return check_html("> <div>\n> foo", "<blockquote>\n  <p><div>\nfoo</p>\n</blockquote>");
}

TEST(html_block_cm_trailing_raw_blanks) {
    if (check_commonmark("<pre>\n\n", "<pre>\n\n")) return 1;
    if (check_commonmark("<pre>\n \n", "<pre>\n \n")) return 1;
    if (check_commonmark("<!--\n\n", "<!--\n\n")) return 1;
    return check_commonmark("<!--\n \n", "<!--\n \n");
}

TEST(html_block_cm_delimiter_ranges) {
    static char arena[1 << 16];
    String cases[] = {
        S("<!--\n-\n--\n---x---->\na"),
        S("<?\r\n?\r\n?x?" "?>\r\na"),
        S("<![CDATA[\n]x]]]]>\na"),
        S("<!X>\na"),
        S("<!--\n0123456789abcdef--x-"),
    };
    for (isize i = 0; i < countof(cases); i++) {
        String input = cases[i];
        MmDoc *doc = mm_parse(input, arena, sizeof(arena), MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE);
        ASSERT(doc && doc->nodes[1].type == MM_NODE_HTML_BLOCK);
        MmNode html = doc->nodes[1];
        isize end = input.len;
        if (input.data[end - 1] == 'a') {
            end -= 2;
            if (input.data[end - 1] == '\r') end--;
            ASSERT(html.skip < doc->node_count && doc->nodes[html.skip].type == MM_NODE_PARAGRAPH);
        } else {
            ASSERT(html.skip == doc->node_count);
        }
        ASSERT(html.text_off == 0 && html.block_end == end);
    }
    return 0;
}

TEST(html_block_cm_container_source_slices) {
    static char arena_buf[1 << 16];
    String input = S(">   <div>\n> foo\n> </div>\n\nbar");
    MmDoc *doc = mm_parse(input, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_COMMONMARK);
    ASSERT(doc && doc->nodes[1].type == MM_NODE_BLOCKQUOTE);
    ASSERT(doc->nodes[2].type == MM_NODE_HTML_BLOCK && doc->nodes[2].skip == 6);
    ASSERT(mm_node_payload(&doc->nodes[2]).len == 0);
    ASSERT(str_eq(node_text(doc, 3), S("  <div>")) && doc->nodes[3].level == MM_JOIN_NONE);
    ASSERT(str_eq(node_text(doc, 4), S("foo")) && doc->nodes[4].level == MM_JOIN_NL);
    ASSERT(str_eq(node_text(doc, 5), S("</div>")) && doc->nodes[5].level == MM_JOIN_NL);
    return 0;
}

TEST(html_block_cm_container_long_line) {
    static char input[65535 + 128], arena_buf[1 << 20], output[65535 + 128];
    String prefix = S("> <div>\n> ");
    mem_copy(input, prefix.data, prefix.len);
    for (isize i = 0; i < 65535 + 10; i += 1) input[prefix.len + i] = 'x';
    String suffix = S("\n\nend");
    mem_copy(input + prefix.len + 65535 + 10, suffix.data, suffix.len);
    String in = {(u8 *)input, prefix.len + 65535 + 10 + suffix.len};
    MmDoc *doc = mm_parse(in, arena_buf, (isize)sizeof(arena_buf), MM_DIALECT_COMMONMARK);
    ASSERT(doc && doc->nodes[2].type == MM_NODE_HTML_BLOCK);
    ASSERT(doc->nodes[3].type == MM_NODE_TEXT && doc->nodes[3].text_len == 5);
    ASSERT(doc->nodes[4].text_len == 65535 + 10);
    ASSERT(doc->nodes[2].skip == 5);
    isize len = mm_render_html(doc, output, (isize)sizeof(output),
                               (MmHtmlMode)(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK));
    String head = S("<blockquote>\n<div>\n"), tail = S("\n</blockquote>\n<p>end</p>\n");
    ASSERT(len == head.len + 65535 + 10 + tail.len);
    ASSERT(str_eq((String){(u8 *)output, head.len}, head));
    ASSERT(str_eq((String){(u8 *)output + len - tail.len, tail.len}, tail));
    return 0;
}

// Code blocks: '&', '<', '>' are converted to entities inside an indented block.
TEST(code_block_escapes)   { return check_html("    <div>&",
                                 "<pre><code>&lt;div&gt;&amp;\n</code></pre>"); }

// Backslash escapes: the documented set beyond '*' (already covered) produces
// the literal character.
TEST(escape_hash)          { return check_html("\\#h", "<p>#h</p>"); }
TEST(escape_bang)          { return check_html("\\!x", "<p>!x</p>"); }
TEST(escape_brackets)      { return check_html("\\[x\\]", "<p>[x]</p>"); }
TEST(escape_parens)        { return check_html("\\(x\\)", "<p>(x)</p>"); }
TEST(escape_braces)        { return check_html("\\{x\\}", "<p>{x}</p>"); }
TEST(escape_underscore)    { return check_html("a\\_b", "<p>a_b</p>"); }
TEST(escape_backtick)      { return check_html("\\`x", "<p>`x</p>"); }

// =============================================================================
// Link bracket matching
//
// The closing ']' is found on the token stream (link_close_match), not by a byte
// scan for the first one. Both behaviours below were bugs by Markdown.pl *and*
// CommonMark, which agree on every case here.
// =============================================================================

// Nested brackets: the outer ']' closes the link, so the whole text is taken.
TEST(link_nested_brackets) {
    return check_html("[link [foo [bar]]](/uri)",
                      "<p><a href=\"/uri\">link [foo [bar]]</a></p>");
}

TEST(link_nested_brackets_ref) {
    return check_html("[link [foo [bar]]][ref]\n\n[ref]: /uri",
                      "<p><a href=\"/uri\">link [foo [bar]]</a></p>");
}

// A '[' with no ']' of its own stays literal instead of stealing the nested
// link's closing bracket.
TEST(link_unclosed_outer_bracket) {
    return check_html("[link [bar](/uri)",
                      "<p>[link <a href=\"/uri\">bar</a></p>");
}

// A code span binds tighter than a bracket, so the ']' inside one cannot close
// a link — these are code spans, not links.
TEST(link_code_span_wins) {
    return check_html("[foo`](/uri)`", "<p>[foo<code>](/uri)</code></p>");
}

TEST(link_code_span_wins_ref) {
    return check_html("[foo`][ref]`\n\n[ref]: /uri",
                      "<p>[foo<code>][ref]</code></p>");
}

TEST(link_code_span_wins_open) {
    return check_html("[not a `link](/foo`)",
                      "<p>[not a <code>link](/foo</code>)</p>");
}

// An autolink or inline HTML tag is a single token, so a ']' inside one is never
// lexed as a bracket and needs no special handling — this is the check that the
// property holds.
TEST(link_bracket_inside_raw_html) {
    return check_html("[foo <bar attr=\"](baz)\">",
                      "<p>[foo <bar attr=\"](baz)\"></p>");
}

// Guard that ordinary links still take the shortest sensible bracket. (Not
// "[a] [b](/u)": a space between [text] and [ref] is accepted here as a full
// reference — see ref_space_brackets — so that input tests something else.)
TEST(link_plain_still_works) {
    if (check_html("[a](/u)", "<p><a href=\"/u\">a</a></p>")) return 1;
    if (check_html("see [b](/u) now", "<p>see <a href=\"/u\">b</a> now</p>")) return 1;
    if (check_html("[a](/u) and [b](/v)",
                   "<p><a href=\"/u\">a</a> and <a href=\"/v\">b</a></p>")) return 1;
    return check_html("![alt](/u)", "<p><img src=\"/u\" alt=\"alt\" /></p>");
}

TEST(link_cm_inner_inline_deactivation) {
    // A formed inner link deactivates the outer opener, even across emphasis.
    // A link inside an image description counts too; unformable links, code
    // and raw tags do not.
    if (check_commonmark("[a [b](/u) c](z)\n",
        "<p>[a <a href=\"/u\">b</a> c](z)</p>\n")) return 1;
    if (check_commonmark("[![x [a](u)](v)](z)\n",
        "<p>[<img src=\"v\" alt=\"x a\" />](z)</p>\n")) return 1;
    if (check_commonmark("[a [b](bad dest) c](z)\n",
        "<p><a href=\"z\">a [b](bad dest) c</a></p>\n")) return 1;
    if (check_commonmark("[a `<b [c](/u)>` c](z)\n",
        "<p><a href=\"z\">a <code>&lt;b [c](/u)&gt;</code> c</a></p>\n")) return 1;
    if (check_commonmark("[a <b title=\"[c](/u)\"> c](z)\n",
        "<p><a href=\"z\">a <b title=\"[c](/u)\"> c</a></p>\n")) return 1;
    // Markdown.pl permits the outer link; its dialect stays unchanged.
    return check_html("[a [b](/u) c](z)", "<p><a href=\"z\">a [b](/u) c</a></p>");
}

TEST(cm_inner_probe_reuse) {
    if (check_commonmark("[[a `x` [b](/u)] tail](z)\n",
        "<p>[[a <code>x</code> <a href=\"/u\">b</a>] tail](z)</p>\n")) return 1;
    if (check_commonmark("[[a <b title=\"[x](/u)\"> [b](/u)] tail](z)\n",
        "<p>[[a <b title=\"[x](/u)\"> <a href=\"/u\">b</a>] tail](z)</p>\n")) return 1;
    if (check_commonmark("[[a `x` [b][r]][r]][r]\n\n[r]: /u\n",
        "<p>[[a <code>x</code> <a href=\"/u\">b</a>]<a href=\"/u\">r</a>]<a href=\"/u\">r</a></p>\n")) return 1;
    if (check_commonmark("[[a <b title=\"[x][r]\"> [b][r]][r]][r]\n\n[r]: /u\n",
        "<p>[[a <b title=\"[x][r]\"> <a href=\"/u\">b</a>]<a href=\"/u\">r</a>]<a href=\"/u\">r</a></p>\n")) return 1;
    if (check_commonmark("[[a `x [b](/u)`][r]][r]\n\n[r]: /u\n",
        "<p>[<a href=\"/u\">a <code>x [b](/u)</code></a>]<a href=\"/u\">r</a></p>\n")) return 1;
    if (check_commonmark("[[a ![x [b][r]](img)][r]][r]\n\n[r]: /u\n",
        "<p>[[a <img src=\"img\" alt=\"x b\" />]<a href=\"/u\">r</a>]<a href=\"/u\">r</a></p>\n")) return 1;
    // The positive reference witness is outside the later [b] query.
    if (check_commonmark("[[a `x`][r] [b]][r]\n\n[r]: /u\n",
        "<p>[<a href=\"/u\">a <code>x</code></a> [b]]<a href=\"/u\">r</a></p>\n")) return 1;
    return check_commonmark("[[a [b](bad dest)][r]][r]\n\n[r]: /u\n",
        "<p>[<a href=\"/u\">a [b](bad dest)</a>]<a href=\"/u\">r</a></p>\n");
}

TEST(linked_image_in_both_dialects) {
    if (check_commonmark("[a ![b](u) c](z)\n",
        "<p><a href=\"z\">a <img src=\"u\" alt=\"b\" /> c</a></p>\n")) return 1;
    return check_html("[a ![b](u) c](z)",
        "<p><a href=\"z\">a <img src=\"u\" alt=\"b\" /> c</a></p>");
}

TEST(link_cm_reference_label_escapes) {
    // An escaped closing bracket stays in the label in both the use and the
    // definition; an escaped opening bracket does not invalidate either one.
    if (check_commonmark("[foo][ref\\]]\n\n[ref\\]]: /u\n",
        "<p><a href=\"/u\">foo</a></p>\n")) return 1;
    if (check_commonmark("[foo][ref\\[]\n\n[ref\\[]: /u\n",
        "<p><a href=\"/u\">foo</a></p>\n")) return 1;
    return check_commonmark("[foo][ref[]\n\n[ref[]: /u\n",
        "<p>[foo][ref[]</p>\n<p>[ref[]: /u</p>\n");
}

typedef struct {
    u32 offsets[16];
    isize count, runs;
    u32 end;
    int unmerged;
} SegMapCheck;

static void seg_map_check_cb(void *ctx, u32 off, u32 len) {
    SegMapCheck *check = ctx;
    if (check->runs && check->end == off) check->unmerged = 1;
    check->runs += 1;
    check->end = off + len;
    for (u32 i = 0; i < len; i += 1) check->offsets[check->count++] = off + i;
}

TEST(inline_segment_source_mapping) {
    // Exhaust all subranges of four small segments, including empty segments,
    // newline-only ranges, contiguous lazy lines and stripped-prefix gaps.
    for (int layout = 0; layout < 2187; layout += 1) { // 3^7 lengths/gaps
        Seg segs[4];
        u32 expected[16];
        isize total = 0;
        u32 choices = (u32)layout;
        u32 off = 2;
        for (isize i = 0; i < 4; i += 1) {
            u32 len = choices % 3;
            choices /= 3;
            segs[i] = (Seg){off, len};
            for (u32 j = 0; j < len; j += 1) expected[total++] = off + j;
            off += len;
            if (i < 3) {
                expected[total++] = off++;
                off += choices % 3;
                choices /= 3;
            }
        }
        for (isize start = 0; start <= total; start += 1) {
            u8 doc[64], joined[16];
            Parser parser = {0};
            parser.doc = doc;
            parser.gd = joined;
            parser.segs = segs;
            parser.nseg = 4;
            String empty = p_doc(&parser, (String){joined + start, 0});
            u32 point = start < total ? expected[start] : segs[3].off + segs[3].len;
            ASSERT(empty.data == doc + point && empty.len == 0);
            ASSERT(p_doc(&parser, (String){0}).data == NULL);
            for (isize end = start; end <= total; end += 1) {
                SegMapCheck check = {0};
                seg_visit_runs(&parser, start, end, seg_map_check_cb, &check);
                ASSERT(check.count == end - start && !check.unmerged);
                for (isize i = 0; i < check.count; i += 1)
                    ASSERT(check.offsets[i] == expected[start + i]);
                if (end > start) {
                    String field = p_doc(&parser, (String){joined + start, end - start});
                    if (check.runs == 1) {
                        ASSERT(field.data == doc + expected[start] && field.len == end - start);
                    } else {
                        ASSERT(field.data == NULL && field.len == 0);
                    }
                }
            }
        }
    }
    return 0;
}

TEST(copied_inline_empty_field_coordinates) {
    // The cross-line code span forces a joined inline store. Empty link fields
    // must still point inside their own source delimiters, not at document zero.
    u8 arena[65536];
    MmDoc *doc = mm_parse(S("> `a\n> b` [x](<> \"\")\n"), arena, sizeof(arena), MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL && skip_check(doc, 0));
    isize urls = 0, titles = 0;
    for (isize i = 0; i < doc->node_count; i += 1) {
        const MmNode *node = &doc->nodes[i];
        if (node->type == MM_NODE_URL) {
            ASSERT(node->text_len == 0);
            urls += 1;
        }
        if (node->type == MM_NODE_TITLE) {
            ASSERT(node->text_off == 18 && node->text_len == 0);
            titles += 1;
        }
    }
    ASSERT(urls == 0 && titles == 1); // empty URLs have no field node
    return 0;
}

TEST(sparse_inline_tokens_in_small_arena) {
    static u8 source[65536], arena[sizeof(source) * 8];
    String escapes = S("\\&\\&");
    for (isize i = 0; i < (isize)sizeof(source); i++) source[i] = 'x';
    mem_copy(source + sizeof(source) - escapes.len, escapes.data, escapes.len);
    MmDoc *doc = mm_parse((String){source, sizeof(source)}, arena, sizeof(arena), MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL && skip_check(doc, 0));
    ASSERT(doc->node_count == 5 && doc->nodes[2].text_len == sizeof(source) - 4);
    for (int i = 3; i <= 4; i++) {
        ASSERT(doc->nodes[i].type == MM_NODE_LITERAL_TEXT && doc->nodes[i].text_len == 1);
        ASSERT(source[doc->nodes[i].text_off] == '&');
    }
    return 0;
}

TEST(inline_copy_scratch_allocation_failures) {
    String source = S("> `a\n> b`\n");
    Seg segs[] = {{2, 2}, {7, 2}};
    u64 specials[1], newlines[1] = {(1ULL << 4) | (1ULL << 9)}, whitespace[1] = {0};
    leaf_sp(source.data, source.len, specials, 0);
    for (isize stage = 0; stage < 4; stage += 1) {
        u8 main_buf[4096], scratch_buf[4096];
        Arena *main = arena_init(main_buf, sizeof(main_buf));
        Arena *scratch = arena_init(scratch_buf, sizeof(scratch_buf));
        ASSERT(main != NULL && scratch != NULL);
        // Exact capacities: fail tokens, joined bytes, bitmap, or allow all three.
        Arena plan = *scratch;
        u8 *limits[4] = {plan.ptr};
        ASSERT(arena_alloc_nozero(&plan, 7 * (isize)sizeof(Token)) != NULL);
        limits[1] = plan.ptr;
        ASSERT(arena_alloc_nozero(&plan, 5) != NULL);
        limits[2] = plan.ptr;
        ASSERT(arena_alloc_nozero(&plan, (isize)sizeof(u64)) != NULL);
        limits[3] = plan.ptr;
        scratch->end = limits[stage];
        Emit emit = {.a = main, .doc = source.data, .doc_len = source.len};
        MmNode *paragraph = node_create(&emit, MM_NODE_PARAGRAPH);
        u8 *tail = main->end;
        resolve_segs(&emit, paragraph, source, segs, 0, 2, 1, main, scratch,
                     specials, newlines, whitespace, &g_cm_rules);
        ASSERT(main->end == tail && !main->oom);
        ASSERT(scratch->ptr == scratch->base); // success and failure release the run
        if (stage < 3) {
            ASSERT(scratch->oom && emit.n == 1); // no unsafe fallback emission
        } else {
            ASSERT(!scratch->oom && emit.n > 1);
            const MmNode *nodes = (const MmNode *)main->base;
            for (isize i = 0; i < emit.n; i += 1) {
                MmSlice payload = mm_node_payload(&nodes[i]);
                ASSERT((isize)payload.off + payload.len <= source.len);
            }
        }
    }
    return 0;
}

TEST(contained_reference_probe_scratch_scope) {
    const String sources[] = {S("> [a]:\n> /u \"t\"\n>\n"), S("> [a]: <bad\n>\n")};
    Container quote = {.kind = C_QUOTE};
    for (isize s = 0; s < countof(sources); s += 1) {
        u64 newlines[1] = {0};
        for (isize i = 0; i < sources[s].len; i += 1)
            if (sources[s].data[i] == '\n') newlines[0] |= 1ULL << i;
        for (isize stage = 0; stage < 4; stage += 1) {
            u8 buf[1024];
            Arena *scratch = arena_init(buf, sizeof(buf));
            ASSERT(scratch != NULL);
            u8 *live = arena_alloc_nozero(scratch, 16);
            ASSERT(live != NULL);
            for (isize i = 0; i < 16; i += 1) live[i] = 0xA5;
            u8 *mark = scratch->ptr;
            Arena plan = *scratch;
            u8 *limits[3] = {mark};
            isize view_bytes = bits_next(newlines, 0, sources[s].len) + 1;
            if (s == 0) view_bytes = bits_next(newlines, view_bytes, sources[s].len) + 1;
            ASSERT(arena_alloc_nozero(&plan, view_bytes) != NULL);
            limits[1] = plan.ptr;
            ASSERT(arena_alloc_array_nozero(&plan, s == 0 ? 2 : 1, sizeof(CmRefLine)) != NULL);
            limits[2] = plan.ptr;
            scratch->end = limits[stage < 3 ? stage : 2];
            scratch->oom = stage == 3; // an existing error must survive probing
            CmRefLocated result = {0};
            int found = scan_ref_def_located(sources[s], 0, 2, newlines, &quote, 1,
                                             scratch, &g_cm_rules, &result, NULL);
            ASSERT(scratch->ptr == mark);
            ASSERT(scratch->oom == (stage < 2 || stage == 3));
            ASSERT(found == (stage >= 2 && s == 0));
            for (isize i = 0; i < 16; i += 1) ASSERT(live[i] == 0xA5);
            if (found) {
                ASSERT(result.id.start == 3 && result.id.end == 4);
                ASSERT(result.url.start == 9 && result.url.end == 11);
                ASSERT(result.title.start == 13 && result.title.end == 14);
                ASSERT(result.end == 16);
            }
        }
    }
    // A complete single-line definition needs no scratch, even with a title.
    {
        String source = S("> [a]: /u \"t\"\n>\n");
        u64 newlines[1] = {(1ULL << 13) | (1ULL << 15)};
        u8 buf[256];
        Arena *scratch = arena_init(buf, sizeof(buf));
        ASSERT(scratch != NULL);
        u8 *mark = scratch->ptr;
        scratch->end = mark;
        scratch->oom = 1;
        CmRefLocated result = {0};
        ASSERT(scan_ref_def_located(source, 0, 2, newlines, &quote, 1,
                                    scratch, &g_cm_rules, &result, NULL));
        ASSERT(scratch->ptr == mark && scratch->oom);
        ASSERT(result.id.start == 3 && result.id.end == 4);
        ASSERT(result.url.start == 7 && result.url.end == 9);
        ASSERT(result.title.start == 11 && result.title.end == 12);
        ASSERT(result.end == 14);
    }
    // A group can reuse one reconstruction for successive multiline probes.
    {
        String source = S("> [a]:\n> /a\n> [b]:\n> /b\n>\n");
        u64 newlines[1] = {0};
        for (isize i = 0; i < source.len; i += 1)
            if (source.data[i] == '\n') newlines[0] |= 1ULL << i;
        u8 buf[1024];
        Arena *scratch = arena_init(buf, sizeof(buf));
        ASSERT(scratch != NULL);
        CmRefCache cache = {0};
        CmRefLocated result = {0};
        ASSERT(scan_ref_def_located(source, 0, 2, newlines, &quote, 1,
                                             scratch, &g_cm_rules, &result, &cache));
        ASSERT(cache.view && result.end == 12);
        u8 *used = scratch->ptr;
        scratch->end = used;
        ASSERT(scan_ref_def_located(source, result.end, 2, newlines, &quote, 1,
                                             scratch, &g_cm_rules, &result, &cache));
        ASSERT(scratch->ptr == used && !scratch->oom);
        ASSERT(result.id.start == 15 && result.id.end == 16);
        ASSERT(result.url.start == 21 && result.url.end == 23);
        ASSERT(result.end == 24);
    }
    return 0;
}

TEST(inline_scratch_reused_before_reference_probe) {
    char source[8192];
    u8 arena[65536];
    Buf input = buf_make(source, sizeof(source));
    buf_write(&input, S("> `"));
    for (isize i = 0; i < 600; i += 1) buf_byte(&input, 'a');
    buf_write(&input, S("`\n>\n> [x]: /"));
    for (isize i = 0; i < 6000; i += 1) buf_byte(&input, 'b');
    buf_write(&input, S("\n>\n> [x]\n"));
    ASSERT(!input.overflow);
    MmDoc *doc = mm_parse((String){(u8 *)source, input.len}, arena, sizeof(arena), MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL && doc->ref_def_count == 1 && skip_check(doc, 0));
    // Overwrite the scratch quarter: the emitted code/definition/link fields
    // must still be slices of source, not the reclaimed scanner views.
    mem_zero(arena + sizeof(arena) * 3 / 4, sizeof(arena) / 4);
    isize code = 0, def = 0;
    for (isize i = 0; i < doc->node_count; i += 1) {
        if (doc->nodes[i].type == MM_NODE_CODE_SPAN) {
            code += 1;
            String content = node_text(doc, i + 1);
            ASSERT(content.len == 600 && content.data == (u8 *)source + 3);
            for (isize k = 0; k < content.len; k += 1) ASSERT(content.data[k] == 'a');
        }
        if (doc->nodes[i].type != MM_NODE_REF_DEF) continue;
        def += 1;
        LinkData fields = node_refdef(doc, i);
        ASSERT(fields.url.len == 6001 && fields.url.data[0] == '/' && fields.url.data[6000] == 'b');
    }
    ASSERT(code == 1 && def == 1);
    return 0;
}

TEST(nested_inline_scratch_lifetime) {
    String source = S("> [*a\n> b*](/u)\n");
    String view = S("[*a\nb*](/u)");
    Seg segs[] = {{2, 3}, {8, 7}};
    for (isize stage = 0; stage < 3; stage += 1) {
        u8 main_buf[4096], scratch_buf[4096];
        Arena *main = arena_init(main_buf, sizeof(main_buf));
        Arena *scratch = arena_init(scratch_buf, sizeof(scratch_buf));
        ASSERT(main != NULL && scratch != NULL);
        u8 *joined = arena_alloc_nozero(scratch, view.len);
        u64 *specials = arena_alloc_nozero(scratch, (isize)sizeof(u64));
        isize capacity = 2 * view.len + 2;
        Token *outer = arena_alloc_nozero(scratch, capacity * (isize)sizeof(Token));
        ASSERT(joined != NULL && specials != NULL && outer != NULL);
        mem_copy(joined, view.data, view.len);
        leaf_sp(joined, view.len, specials, 0);
        isize count = scan_inline((String){joined, view.len}, 0, view.len, specials,
                                  outer, 0, g_cm_rules.inline_mask, &g_cm_rules, 0, 0);
        Token saved[32];
        ASSERT(count <= countof(saved));
        mem_copy(saved, outer, count * (isize)sizeof(Token));
        u64 saved_specials = *specials;
        u8 *mark = scratch->ptr;
        Emit emit = {.a = main, .doc = source.data, .doc_len = source.len};
        MmNode *link = node_create(&emit, MM_NODE_LINK);
        Parser parser = {0};
        parser.e = &emit;
        parser.arena = main;
        parser.scratch = scratch;
        parser.dl = &g_cm_rules;
        parser.doc = source.data;
        parser.gd = joined;
        parser.segs = segs;
        parser.nseg = 2;
        parser.multiline = 1;
        parser.nest_depth = 3;
        if (stage == 0) scratch->end = mark; // nested token allocation fails
        if (stage == 1) main->end = main->ptr; // child emission fails
        InlineTokens parent = {joined, 0, view.len, outer, count, view.len, specials};
        int ok = resolve_link_label(&parser, link, parent, 1, 6, g_cm_rules.inline_mask, NULL, 0);
        ASSERT(ok == (stage == 2));
        ASSERT(scratch->ptr == mark && parser.no_inner_link == 0 && parser.nest_depth == 3);
        ASSERT(str_eq((String){joined, view.len}, view) && *specials == saved_specials);
        for (isize i = 0; i < count; i += 1) {
            ASSERT(outer[i].off == saved[i].off && outer[i].len == saved[i].len &&
                   outer[i].kind == saved[i].kind && outer[i].flags == saved[i].flags);
        }
        if (stage == 0) ASSERT(scratch->oom && !main->oom && emit.n == 1);
        if (stage == 1) ASSERT(main->oom && !scratch->oom);
        if (stage == 2) {
            node_close(&emit, link);
            // Overwrite the joined view and tokens before consuming the AST.
            mem_zero(scratch->base, scratch->ptr - scratch->base);
            MmDoc doc = {.nodes = (MmNode *)main->base, .node_count = emit.n,
                         .base = source.data, .len = source.len, .arena = main};
            char out[256];
            isize len = mm_render_html(&doc, out, sizeof(out), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
            ASSERT(out_eq(out, len, "<a href=\"\"><em>a\nb</em></a>"));
        }
    }
    return 0;
}

TEST(emphasis_placeholder_promotion) {
    u8 main_buf[4096];
    Arena *arena = arena_init(main_buf, sizeof(main_buf));
    ASSERT(arena != NULL);
    String source = S("> *x\n> y*\n");
    String joined = S("*x\ny*");
    Seg segs[] = {{2, 2}, {7, 2}};
    Emit emit = {.a = arena, .doc = source.data, .doc_len = source.len};
    MmNode *root = node_create(&emit, MM_NODE_DOC);
    MmNode *emphasis = node_create(&emit, MM_NODE_EMPH);
    MmNode *text = emit_one(&emit, str_slice(source, 3, 1), MM_NODE_TEXT, MM_JOIN_NONE);
    node_close(&emit, emphasis);
    node_close(&emit, root);
    ASSERT(root != NULL && emphasis != NULL && text != NULL);
    Parser parser = {0};
    parser.e = &emit;
    parser.arena = arena;
    parser.doc = source.data;
    parser.gd = joined.data;
    parser.segs = segs;
    parser.nseg = 2;
    emphasis_to_text(&parser, emphasis, 0, 1);
    ASSERT(emphasis->type == MM_NODE_TEXT && emphasis->skip == 2);
    ASSERT(emphasis->text_off == 2 && emphasis->text_len == 1);
    ASSERT(root->skip == 3 && text->skip == 3 && text->text_off == 3 && text->text_len == 1);
    // Emptying the consumed outer placeholder is the same promotion, with no
    // delimiter bytes retained. It must not swallow its former child again.
    emphasis->type = MM_NODE_EMPH;
    emphasis->skip = 3;
    emphasis_to_text(&parser, emphasis, 0, 0);
    ASSERT(emphasis->type == MM_NODE_TEXT && emphasis->skip == 2 && emphasis->text_len == 0);
    ASSERT(root->skip == 3 && text->skip == 3 && emit.n == 3);
    return 0;
}

TEST(cm_nested_inline_copied_labels) {
    if (check_commonmark("> [![*a\n> b*](/i)](/u)\n",
        "<blockquote>\n<p><a href=\"/u\"><img src=\"/i\" alt=\"a b\" /></a></p>\n</blockquote>\n")) return 1;
    return check_commonmark("> [*a\n> b*](/u) and [**c**](/v)\n",
        "<blockquote>\n<p><a href=\"/u\"><em>a\nb</em></a> and <a href=\"/v\"><strong>c</strong></a></p>\n</blockquote>\n");
}

TEST(cm_reference_definitions_multiline) {
    // Root and contained scanners must emit identical field ordering, preserve
    // duplicates, and distinguish an empty title from an absent one.
    const char *groups[] = {
        "[a]: /u \"\"\n[b]: /v\n[a]: /ignored\n\n[a] [b]\n",
        "> [a]: /u \"\"\n> [b]: /v\n> [a]: /ignored\n>\n> [a] [b]\n",
        "- [a]: /u \"\"\n  [b]: /v\n  [a]: /ignored\n\n  [a] [b]\n",
        "> - [a]: /u \"\"\n>   [b]: /v\n>   [a]: /ignored\n>\n>   [a] [b]\n",
    };
    for (isize c = 0; c < countof(groups); c += 1) {
        u8 arena[65536];
        MmDoc *doc = mm_parse(str_from_cstr(groups[c]), arena, sizeof(arena), MM_DIALECT_COMMONMARK);
        ASSERT(doc != NULL && doc->ref_def_count == 3);
        ASSERT(skip_check(doc, 0));
        isize group_count = 0, def_count = 0;
        for (isize i = 0; i < doc->node_count; i += 1) {
            if (doc->nodes[i].type == MM_NODE_REF_DEFS) group_count += 1;
            if (doc->nodes[i].type != MM_NODE_REF_DEF) continue;
            LinkData ref = node_refdef(doc, i);
            ASSERT(doc->nodes[i + 1].type == MM_NODE_URL);
            if (def_count == 0) {
                ASSERT(str_eq(ref.url, S("/u")) && str_eq(ref.label, S("a")));
                ASSERT(ref.title.data != NULL && ref.title.len == 0);
                ASSERT(doc->nodes[i + 2].type == MM_NODE_TITLE);
            } else {
                ASSERT(ref.title.data == NULL);
                ASSERT(doc->nodes[i + 2].type == MM_NODE_LABEL);
                ASSERT(str_eq(ref.url, def_count == 1 ? S("/v") : S("/ignored")));
                ASSERT(str_eq(ref.label, def_count == 1 ? S("b") : S("a")));
            }
            def_count += 1;
        }
        ASSERT(group_count == 1 && def_count == 3);
    }
    if (check_commonmark("[foo]:\n/url\n\n[foo]\n",
        "<p><a href=\"/url\">foo</a></p>\n")) return 1;
    if (check_commonmark("[Foo\n  bar]: /url\n\n[Baz][Foo bar]\n",
        "<p><a href=\"/url\">Baz</a></p>\n")) return 1;
    if (check_commonmark("[foo]: /url '\ntitle\nline1\nline2\n'\n\n[foo]\n",
        "<p><a href=\"/url\" title=\"\ntitle\nline1\nline2\n\">foo</a></p>\n")) return 1;
    if (check_commonmark("> [Foo\n>  bar]: /url\n>\n> [foo bar]\n",
        "<blockquote>\n<p><a href=\"/url\">foo bar</a></p>\n</blockquote>\n")) return 1;
    if (check_commonmark("- [foo]:\n  /url\n  \"title\"\n  [foo]\n",
        "<ul>\n<li><a href=\"/url\" title=\"title\">foo</a></li>\n</ul>\n")) return 1;
    return check_commonmark("> [foo]: /url \"a\n> b\"\n>\n> [foo]\n",
        "<blockquote>\n<p><a href=\"/url\" title=\"a\nb\">foo</a></p>\n</blockquote>\n");
}

// A container paragraph ends where a root one would (cmark output).
TEST(cm_container_paragraph_interruption) {
    if (check_commonmark("> a\n> 2. b\n", "<blockquote>\n<p>a\n2. b</p>\n</blockquote>\n")) return 1;
    if (check_commonmark("> a\n> [x]: /u\n", "<blockquote>\n<p>a\n[x]: /u</p>\n</blockquote>\n")) return 1;
    if (check_commonmark("- a\n  [x]: /u\n", "<ul>\n<li>a\n[x]: /u</li>\n</ul>\n")) return 1;
    if (check_commonmark("> a\n> ***\n", "<blockquote>\n<p>a</p>\n<hr />\n</blockquote>\n")) return 1;
    return check_commonmark("> a\n> ===\n", "<blockquote>\n<h1>a</h1>\n</blockquote>\n");
}

// A definition's continuation line must be one its paragraph would take, and a
// lazy line keeps only what follows the prefixes it matched (cmark output).
TEST(cm_definition_continuation_lines) {
    if (check_commonmark("[foo]:\n---\n", "<h2>[foo]:</h2>\n")) return 1;
    if (check_commonmark("[foo]: /u \"t\n# x\"\n", "<p>[foo]: /u &quot;t</p>\n<h1>x&quot;</h1>\n")) return 1;
    if (check_commonmark("[foo]: /u\n\"t\n# x\"\n\n[foo]\n",
                         "<p>&quot;t</p>\n<h1>x&quot;</h1>\n<p><a href=\"/u\">foo</a></p>\n")) return 1;
    if (check_commonmark("> [x]:\n> <div>\n", "<blockquote>\n<p>[x]:</p>\n<div>\n</blockquote>\n")) return 1;
    if (check_commonmark("> - [a]: /u \"t\n> x\"\n>\n> - [a]\n",
                         "<blockquote>\n<ul>\n<li></li>\n<li>\n<p><a href=\"/u\" title=\"t\nx\">a</a></p>\n"
                         "</li>\n</ul>\n</blockquote>\n")) return 1;
    return check_commonmark("- - [a]: /u \"t\n x\"\n\n[a]\n",
                            "<ul>\n<li>\n<ul>\n<li></li>\n</ul>\n</li>\n</ul>\n"
                            "<p><a href=\"/u\" title=\"t\n x\">a</a></p>\n");
}

// A container prefix before a line's content is a line boundary for emphasis
// flanking, not punctuation (cmark; Markdown.pl strips the prefix first).
TEST(emphasis_flanking_at_container_seam) {
    if (check_commonmark("> _a\n>_ b\n", "<blockquote>\n<p>_a\n_ b</p>\n</blockquote>\n")) return 1;
    return check_dialect("> _a\n>_ b\n", "<blockquote>\n  <p>_a\n_ b</p>\n</blockquote>", MM_DIALECT_MARKDOWN);
}

// A ')' before the seam may sit inside a title that wraps into the next
// prefixed line; the zero-copy path must not take the link as line-local.
TEST(link_title_with_paren_wraps_across_seam) {
    if (check_commonmark("> [a](/u \"x) y\n> z\")\n",
                         "<blockquote>\n<p><a href=\"/u\" title=\"x) y\nz\">a</a></p>\n</blockquote>\n")) return 1;
    return check_commonmark("- [a](/u \"x) y\n  z\")\n",
                            "<ul>\n<li><a href=\"/u\" title=\"x) y\nz\">a</a></li>\n</ul>\n");
}

// The part of a tab a container prefix leaves over is indent in columns, so an
// ATX heading or a fence closer after it still starts within 0-3 (cmark).
TEST(cm_partial_tab_before_heading_and_closer) {
    if (check_commonmark("- foo\n\t# bar\n", "<ul>\n<li>foo\n<h1>bar</h1>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- a\n\t    # b\n", "<ul>\n<li>a\n# b</li>\n</ul>\n")) return 1;
    if (check_commonmark("- ```\n  x\n\t```\n", "<ul>\n<li>\n<pre><code>x\n</code></pre>\n</li>\n</ul>\n")) return 1;
    return check_commonmark("- ```\n  x\n \t```\n", "<ul>\n<li>\n<pre><code>x\n</code></pre>\n</li>\n</ul>\n");
}

// Past the quote nesting cap a marker is text. Followed by a tab, the cursor
// used to consume it before the cap stopped the loop, losing the '>'.
TEST(quote_marker_past_nesting_cap_stays_text) {
    static char in[64], out[8192];
    isize n = 0;
    for (int i = 0; i <= CONT_MAX; i += 1) in[n++] = '>';
    in[n++] = '\t'; in[n++] = 'x'; in[n++] = '\n';
    for (int cm = 0; cm < 2; cm += 1) {
        isize len = mm_to_html((String){(u8 *)in, n}, out, sizeof out, MM_HTML_FRAGMENT,
                               cm ? MM_DIALECT_COMMONMARK : MM_DIALECT_MARKDOWN);
        ASSERT(len > 0);
        String want = S("<p>&gt;\tx</p>");
        int found = 0;
        for (isize k = 0; !found && k + want.len <= len; k += 1)
            found = str_eq((String){(u8 *)out + k, want.len}, want);
        ASSERT(found);
    }
    return 0;
}

// Rendered text must say what the source says (cmark output where it has one).
TEST(render_breaks_info_and_title_text) {
    if (check_commonmark("```a&#32;b\nx\n```\n", "<pre><code class=\"language-a\">x\n</code></pre>\n")) return 1;
    if (check_commonmark("a&#32;\\\nb\n", "<p>a <br />\nb</p>\n")) return 1;
    if (check_commonmark("a  \nb\n", "<p>a<br />\nb</p>\n")) return 1;
    if (check_commonmark("![a  \nb](/u)\n", "<p><img src=\"/u\" alt=\"a b\" /></p>\n")) return 1;
    if (check_commonmark("> ![a\n> b](/u)\n", "<blockquote>\n<p><img src=\"/u\" alt=\"a b\" /></p>\n</blockquote>\n")) return 1;
    char out[512];
    isize len = mm_to_html(S("a\nb\n===\n"), out, sizeof out, (MmHtmlMode)(MM_HTML_FULL | MM_HTML_COMMONMARK),
                           MM_DIALECT_COMMONMARK);
    ASSERT(len > 0);
    String want = S("<title>a b</title>");
    int found = 0;
    for (isize k = 0; !found && k + want.len <= len; k += 1) found = str_eq((String){(u8 *)out + k, want.len}, want);
    ASSERT(found);
    return 0;
}

TEST(cm_inline_fields_across_container_seams) {
    if (check_commonmark("> [x](/u \"a\n> b\")\n",
        "<blockquote>\n<p><a href=\"/u\" title=\"a\nb\">x</a></p>\n</blockquote>\n")) return 1;
    if (check_commonmark("- [x](/u \"a\n  b\")\n",
        "<ul>\n<li><a href=\"/u\" title=\"a\nb\">x</a></li>\n</ul>\n")) return 1;
    if (check_commonmark("> [a\n> b]: /u\n>\n> [a\n> b]\n",
        "<blockquote>\n<p><a href=\"/u\">a\nb</a></p>\n</blockquote>\n")) return 1;
    if (check_commonmark("> [x][a\n> b]\n>\n> [a b]: /u\n",
        "<blockquote>\n<p><a href=\"/u\">x</a></p>\n</blockquote>\n")) return 1;
    return check_commonmark("> [a\n> b][]\n>\n> [a b]: /u\n",
        "<blockquote>\n<p><a href=\"/u\">a\nb</a></p>\n</blockquote>\n");
}

TEST(repeated_render_chunked_inline_fields) {
    u8 arena[65536];
    char one[2048], two[2048];
    MmDoc *doc = mm_parse(S("> [x](/u \"a\n> b\") [a\n> b]\n>\n> [a b]: /v\n"),
                          arena, sizeof(arena), MM_DIALECT_COMMONMARK);
    ASSERT(doc != NULL && skip_check(doc, 0));
    isize len = mm_render_html(doc, one, sizeof(one), MM_HTML_COMMONMARK);
    ASSERT(len > 0 && doc->refs != NULL);
    u8 *end = doc->arena->end;
    LinkRef *cached_refs = doc->refs;
    const u64 *cached_esc = doc->esc_bits;
    ASSERT(mm_render_html(doc, two, 1, MM_HTML_COMMONMARK) == -1);
    ASSERT(doc->arena->end == end && !doc->arena->oom);
    ASSERT(doc->refs == cached_refs && doc->esc_bits == cached_esc);
    for (isize i = 0; i < 10; i += 1) {
        isize again = mm_render_html(doc, two, sizeof(two), MM_HTML_COMMONMARK);
        ASSERT(again == len && str_eq((String){(u8 *)one, len}, (String){(u8 *)two, again}));
        ASSERT(doc->arena->end == end && !doc->arena->oom);
    }
    // Cached definitions survive a field-scratch failure; recovery must work.
    doc->arena->end = doc->arena->ptr;
    ASSERT(mm_render_html(doc, two, sizeof(two), MM_HTML_COMMONMARK) == -1);
    ASSERT(doc->arena->end == doc->arena->ptr && !doc->arena->oom && doc->refs != NULL);
    doc->arena->end = end;
    ASSERT(mm_render_html(doc, two, sizeof(two), MM_HTML_COMMONMARK) == len);
    ASSERT(doc->arena->end == end);
    len = mm_render_fmt(doc, one, sizeof(one));
    ASSERT(len > 0 && doc->arena->end == end);
    ASSERT(mm_render_fmt(doc, two, sizeof(two)) == len && doc->arena->end == end);
    ASSERT(str_eq((String){(u8 *)one, len}, (String){(u8 *)two, len}));
    u8 formatted_arena[65536];
    char formatted_source[2048];
    mem_copy(formatted_source, one, len);
    MmDoc *formatted = mm_parse((String){(u8 *)formatted_source, len}, formatted_arena, sizeof(formatted_arena),
                                MM_DIALECT_COMMONMARK);
    ASSERT(formatted != NULL);
    len = mm_render_html(doc, one, sizeof(one), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
    isize formatted_len = mm_render_html(formatted, two, sizeof(two), MM_HTML_FRAGMENT | MM_HTML_COMMONMARK);
    ASSERT(len > 0 && len == formatted_len &&
           str_eq((String){(u8 *)one, len}, (String){(u8 *)two, formatted_len}));
    len = mm_ast_dump(doc, one, sizeof(one));
    ASSERT(len > 0 && doc->arena->end == end);
    ASSERT(mm_ast_dump(doc, two, sizeof(two)) == len && doc->arena->end == end);
    ASSERT(str_eq((String){(u8 *)one, len}, (String){(u8 *)two, len}));
    return 0;
}

TEST(cm_reference_definitions_reject_invalid) {
    if (check_commonmark("[]: /uri\n", "<p>[]: /uri</p>\n")) return 1;
    if (check_commonmark("[ \t ]: /uri\n", "<p>[ \t ]: /uri</p>\n")) return 1;
    if (check_commonmark("[foo\n> bar]: /u\n\n[foo]\n",
        "<p>[foo</p>\n<blockquote>\n<p>bar]: /u</p>\n</blockquote>\n<p>[foo]</p>\n")) return 1;
    if (check_commonmark("[foo]: <bar>(baz)\n\n[foo]\n",
        "<p>[foo]: <bar>(baz)</p>\n<p>[foo]</p>\n")) return 1;
    if (check_commonmark("[foo]: /url\n\"title\" ok\n",
        "<p>&quot;title&quot; ok</p>\n")) return 1;
    return check_commonmark("[foo]: /url 'title\n\nwith blank line'\n\n[foo]\n",
        "<p>[foo]: /url 'title</p>\n<p>with blank line'</p>\n<p>[foo]</p>\n");
}

TEST(cm_reference_definitions_do_not_loosen_empty_item) {
    return check_commonmark("- [foo]: /u\n  \n  [foo]\n",
        "<ul>\n<li><a href=\"/u\">foo</a></li>\n</ul>\n");
}

TEST(link_cm_destination_line_end) {
    if (check_commonmark("[x](foo\nbar)\n", "<p>[x](foo\nbar)</p>\n")) return 1;
    // Invalid destinations return to ordinary inline parsing; valid HTML tags
    // remain raw HTML, including a tag whose attributes wrap across lines.
    if (check_commonmark("[x](<foo\nbar>)\n", "<p>[x](<foo\nbar>)</p>\n")) return 1;
    if (check_commonmark("[x](  /u\n \"t\"  )\n",
        "<p><a href=\"/u\" title=\"t\">x</a></p>\n")) return 1;
    return check_commonmark("[x](foo\n)\n", "<p><a href=\"foo\">x</a></p>\n");
}

TEST(cm_parenthesized_link_title) {
    if (check_commonmark("[x](url ((a)))\n", "<p>[x](url ((a)))</p>\n")) return 1;
    if (check_commonmark("[x](url (\\(a\\)))\n",
        "<p><a href=\"url\" title=\"(a)\">x</a></p>\n")) return 1;
    if (check_commonmark("[x](url \"(a)\")\n",
        "<p><a href=\"url\" title=\"(a)\">x</a></p>\n")) return 1;
    if (check_commonmark("[x]: url ((a)\n\n[x]\n",
        "<p>[x]: url ((a)</p>\n<p>[x]</p>\n")) return 1;
    return check_commonmark("[x]: url\n((a)\n\n[x]\n",
        "<p>((a)</p>\n<p><a href=\"url\">x</a></p>\n");
}

// =============================================================================
// Delimiter pairing: rule of 3, and reaching past a mismatched opener
//
// Both were cases where mausmark disagreed with Markdown.pl *and* CommonMark —
// verified against Markdown.pl 1.0.1, which produces the CommonMark answer for
// every input here. Neither fix touches the flanking model, so the intraword and
// punctuation-adjacent dialect above is unchanged.
// =============================================================================

// Rule of 3: with either run able to open and close, runs whose combined length
// divides by 3 do not pair unless both do. Without it the '**' closes the outer
// '*' (1 + 2 == 3) instead of opening a strong.
TEST(emph_rule_of_3_strong_inside_em) {
    return check_html("*foo**bar**baz*",
                      "<p><em>foo<strong>bar</strong>baz</em></p>");
}

TEST(long_delimiter_run_remainders_and_literal_excess) {
    const isize lengths[] = {31, 32, 33, 254, 255, 256, 257, 258, 511, 512, 513};
    const u8 markers[] = {'*', '_'};
    for (isize m = 0; m < countof(markers); m += 1) {
        for (isize r = 0; r < countof(lengths); r += 1) {
            for (isize close = 1; close <= 2; close += 1) {
                char source[2048], expected[2048], out[2048];
                Buf input = buf_make(source, sizeof(source));
                buf_write(&input, S("a."));
                for (isize i = 0; i < lengths[r]; i += 1) buf_byte(&input, markers[m]);
                buf_write(&input, S(".b."));
                for (isize i = 0; i < close; i += 1) buf_byte(&input, markers[m]);
                buf_write(&input, S(".c\n"));
                // Punctuation on both sides makes either marker's runs both
                // opening and closing, so the original run's modulo matters.
                int blocked = (lengths[r] + close) % 3 == 0 &&
                              !(lengths[r] % 3 == 0 && close % 3 == 0);
                for (int dialect = MM_DIALECT_MARKDOWN; dialect <= MM_DIALECT_COMMONMARK; dialect += 1) {
                    int paired = dialect == MM_DIALECT_COMMONMARK && !blocked;
                    Buf want = buf_make(expected, sizeof(expected));
                    buf_write(&want, S("<p>a."));
                    for (isize i = 0; i < lengths[r] - (paired ? close : 0); i += 1)
                        buf_byte(&want, markers[m]);
                    if (paired) buf_write(&want, close == 1 ? S("<em>") : S("<strong>"));
                    buf_write(&want, S(".b."));
                    if (paired) buf_write(&want, close == 1 ? S("</em>") : S("</strong>"));
                    else for (isize i = 0; i < close; i += 1) buf_byte(&want, markers[m]);
                    buf_write(&want, S(".c</p>\n"));
                    isize len = mm_to_html((String){(u8 *)source, input.len}, out, sizeof(out),
                        MM_HTML_FRAGMENT | MM_HTML_COMMONMARK, (MmParseMode)dialect);
                    ASSERT(!input.overflow && !want.overflow);
                    ASSERT(len == want.len && str_eq((String){(u8 *)out, len}, (String){(u8 *)expected, want.len}));
                }
            }
        }
    }
    return 0;
}

TEST(cm_unicode_flanking) {
    // U+00A0 and U+2003 are Unicode spaces; U+00A3, U+20AC and U+1F600
    // are symbols. A non-ASCII letter still behaves as a word character.
    if (check_commonmark("*\xC2\xA0" "a\xC2\xA0*", "<p>*\xC2\xA0" "a\xC2\xA0*</p>\n")) return 1;
    if (check_commonmark("_\xE2\x80\x83" "a\xE2\x80\x83_",
                         "<p>_\xE2\x80\x83" "a\xE2\x80\x83_</p>\n")) return 1;
    if (check_commonmark("*\xC2\xA3*bravo.", "<p>*\xC2\xA3*bravo.</p>\n")) return 1;
    if (check_commonmark("*\xE2\x82\xAC*bravo.", "<p>*\xE2\x82\xAC*bravo.</p>\n")) return 1;
    if (check_commonmark("*\xF0\x9F\x98\x80*bravo.", "<p>*\xF0\x9F\x98\x80*bravo.</p>\n")) return 1;
    if (check_commonmark("a_\xE2\x82\xAC_b", "<p>a_\xE2\x82\xAC_b</p>\n")) return 1;
    if (check_commonmark("a*\xC3\xA9*b", "<p>a<em>\xC3\xA9</em>b</p>\n")) return 1;
    // The Unicode version affects flanking: U+1FAE8 is So in 15.0, while
    // U+1FAE9 was still unassigned and therefore is not punctuation.
    if (check_commonmark("*\xF0\x9F\xAB\xA8*bravo.",
                         "<p>*\xF0\x9F\xAB\xA8*bravo.</p>\n")) return 1;
    if (check_commonmark("*\xF0\x9F\xAB\xA9*bravo.",
                         "<p><em>\xF0\x9F\xAB\xA9</em>bravo.</p>\n")) return 1;
    // The original Markdown flanking branch remains byte-wise.
    if (check_html("*\xC2\xA0" "a\xC2\xA0*", "<p><em>\xC2\xA0" "a\xC2\xA0</em></p>")) return 1;
    return check_html("*\xC2\xA3*bravo.", "<p><em>\xC2\xA3</em>bravo.</p>");
}

TEST(cm_unicode_flanking_boundaries) {
    ASSERT(cm_flank_space(0xA0) && cm_flank_space(0x202F));
    ASSERT(!cm_flank_space(0x0B)); // VT is not CommonMark Unicode whitespace
    ASSERT(!cm_flank_space(0x85) && !cm_flank_space(0x2028) && !cm_flank_space(0x2029));
    ASSERT(cm_flank_punct(0xA3) && cm_flank_punct(0x20AC) && cm_flank_punct(0x1F600));
    ASSERT(!cm_flank_punct(0xE9));
    ASSERT(cm_flank_before(S("\xF0\x9F\x98\x80*"), 4) == 0x1F600);
    ASSERT(cm_flank_after(S("*\xF0\x9F\x98\x80"), 1) == 0x1F600);
    ASSERT(cm_flank_before(S("\xC2*"), 1) == 0xFFFD); // truncated lead
    ASSERT(cm_flank_after(S("*\xC2"), 1) == 0xFFFD);
    ASSERT(cm_flank_before(S("\x80*"), 1) == 0xFFFD); // stray continuation
    ASSERT(cm_flank_after(S("*\x80"), 1) == 0xFFFD);
    ASSERT(cm_flank_after(S("*\xC0\xAF"), 1) == 0xFFFD); // overlong
    ASSERT(cm_flank_after(S("*\xED\xA0\x80"), 1) == 0xFFFD); // surrogate
    ASSERT(cm_flank_after(S("*\xF4\x90\x80\x80"), 1) == 0xFFFD); // past Unicode
    ASSERT(cm_flank_after(S("*\xF0\x9F\x98"), 1) == 0xFFFD); // truncated four-byte
    ASSERT(cm_flank_punct(0x1FAE8)); // Unicode 15 shaking face
    ASSERT(!cm_flank_punct(0x1FAE9)); // unassigned in the pinned version
    ASSERT(!cm_flank_punct(0xD800) && !cm_flank_punct(0x10FFFF));
    ASSERT(!cm_flank_punct(0x110000) && !cm_flank_punct(UINT32_MAX));
    // Reference-label folding's byte-preserving decoder must not read past an
    // invalid lead byte either (the sanitizer caught this during P8).
    u32 cp = 0;
    ASSERT(utf8_next(S("\x80"), 0, &cp) == 1 && cp == 0x80);
    return 0;
}

TEST(emph_rule_of_3_parens) {
    return check_html("*(**foo**)*", "<p><em>(<strong>foo</strong>)</em></p>");
}

TEST(html_block_keeps_own_indent_cm) {
    // An HTML block's own 0-3 space indent is content. Only the first line of
    // each block was losing it -- later lines are walked raw.
    if (check_commonmark("  <div>\n\n    <div>\n",
        "  <div>\n<pre><code>&lt;div&gt;\n</code></pre>\n")) return 1;
    return check_html("  <div>\n", "<div>");
}

TEST(code_span_all_spaces_cm) {
    // The strip rule's exception: content that is nothing but spaces keeps them
    // all. Markdown.pl trims both ends unconditionally, so the default empties it.
    if (check_commonmark("` `\n`  `\n",
                         "<p><code> </code>\n<code>  </code></p>\n")) return 1;
    if (check_commonmark("` a `\n", "<p><code>a</code></p>\n")) return 1;
    return check_html("`  `", "<p><code></code></p>");
}

TEST(code_span_whole_leaf) {
    // Whole-leaf shortcuts must leave inner Markdown literal and use the same
    // whitespace, backslash and soft-wrap rules as an embedded code span.
    if (check_html("`{{arg}} [x](/u) *em* <b>`",
                   "<p><code>{{arg}} [x](/u) *em* &lt;b&gt;</code></p>")) return 1;
    if (check_commonmark("`{{arg}} [x](/u) *em* <b>`",
                         "<p><code>{{arg}} [x](/u) *em* &lt;b&gt;</code></p>\n")) return 1;
    if (check_html("`a\\`", "<p><code>a\\</code></p>")) return 1;
    if (check_commonmark("`a\\`", "<p><code>a\\</code></p>\n")) return 1;
    if (check_html("`a\nb`", "<p><code>a b</code></p>")) return 1;
    if (check_commonmark("`a\nb`", "<p><code>a b</code></p>\n")) return 1;
    if (check_html("`a` *b* `c`", "<p><code>a</code> <em>b</em> <code>c</code></p>")) return 1;
    return check_commonmark("``a`b``", "<p><code>a`b</code></p>\n");
}

TEST(emph_runs_cm) {
    // CommonMark takes two delimiters at a time from the inner ends of a run,
    // so a run of 3 is strong inside em and a run of 4 is two strongs. The
    // default dialect splits a run into at most a strong plus an em and caps it
    // at 3, so long runs stay literal there.
    if (check_commonmark("***foo***\n", "<p><em><strong>foo</strong></em></p>\n")) return 1;
    if (check_html("***foo***", "<p><strong><em>foo</em></strong></p>")) return 1;
    if (check_commonmark("****foo****\n",
                         "<p><strong><strong>foo</strong></strong></p>\n")) return 1;
    if (check_commonmark("_____foo_____\n",
        "<p><em><strong><strong>foo</strong></strong></em></p>\n")) return 1;
    if (check_html("****foo****", "<p>****foo****</p>")) return 1;
    // A run gives up only as much as the closer asks for; what is left keeps
    // its own offset, so the literal delimiters land outside the emphasis.
    if (check_commonmark("**foo*\n", "<p>*<em>foo</em></p>\n")) return 1;
    if (check_commonmark("****foo*\n", "<p>***<em>foo</em></p>\n")) return 1;
    if (check_commonmark("***foo**\n", "<p>*<strong>foo</strong></p>\n")) return 1;
    // A closer that outlasts the stack spills the rest as text.
    if (check_commonmark("foo******bar*********baz\n",
        "<p>foo<strong><strong><strong>bar</strong></strong></strong>***baz</p>\n")) return 1;
    // Pairing is within one run, then it searches again -- pairing across two
    // runs would make the first a strong and invert the second.
    if (check_commonmark("*foo *bar**\n", "<p><em>foo <em>bar</em></em></p>\n")) return 1;
    return check_commonmark("**foo *bar***\n",
                            "<p><strong>foo <em>bar</em></strong></p>\n");
}

TEST(emph_rule_of_3_underscore) {
    return check_html("_(__foo__)_", "<p><em>(<strong>foo</strong>)</em></p>");
}

// A blocked pairing leaves the run as literal content, it does not strand the
// opener: the '**' here can neither close the '*' nor find its own closer.
TEST(emph_rule_of_3_unpaired_stays_literal) {
    return check_html("*foo**bar*", "<p><em>foo**bar</em></p>");
}

TEST(emph_rule_of_3_closing_run_of_3) {
    return check_html("*foo**bar***", "<p><em>foo<strong>bar</strong></em></p>");
}

// A closer reaches past an opener of a different delimiter, which is discarded:
// once a pair matches, delimiters between them can never match. Previously the
// '_'s paired across the '*' span.
TEST(emph_closer_reaches_past_mismatch) {
    return check_html("*foo _bar* baz_", "<p><em>foo _bar</em> baz_</p>");
}

TEST(emph_closer_reaches_past_strong) {
    return check_html("*foo __bar *baz bim__ bam*",
                      "<p><em>foo <strong>bar *baz bim</strong> bam</em></p>");
}

// Guards that the rule-of-3 test did not become over-eager: these pair normally
// because neither run can both open and close, so the rule does not apply.
TEST(emph_rule_of_3_not_over_eager) {
    if (check_html("**foo**", "<p><strong>foo</strong></p>")) return 1;
    if (check_html("*foo*", "<p><em>foo</em></p>")) return 1;
    return check_html("***foo***", "<p><strong><em>foo</em></strong></p>");
}

// =============================================================================
// MM_HTML_COMMONMARK: CommonMark HTML serialization
//
// Opt-in bit on top of FULL/FRAGMENT. Besides CommonMark's block newline
// convention, this selects its text/entity and reference-label normalization.
// The default modes are unchanged — every other test in this file asserts that.
// =============================================================================

static int check_cm(const char *in, const char *expected) {
    char output[4096];
    String input = str_from_cstr(in);
    isize len = mm_to_html(input, output, sizeof(output),
                           (MmHtmlMode)(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK), MM_DIALECT_MARKDOWN);
    if (len <= 0) {
        eprint(S("mm_to_html failed for: ")); eprint_cstr(in); eprint(S("\n"));
        return 1;
    }
    if (!out_eq(output, len, expected)) {
        eprint(S("input:    ")); eprint_cstr(in);
        eprint(S("\nexpected: ")); eprint_cstr(expected);
        eprint(S("\nactual:   ")); eprint_cstr(output); eprint(S("\n"));
        return 1;
    }
    return 0;
}

TEST(cm_blocks_self_terminate) {
    return check_cm("# h\n\npara\n\n***\n\nx",
                    "<h1>h</h1>\n<p>para</p>\n<hr />\n<p>x</p>\n");
}

// Tight item: the paragraph writes no tags, so its text lands right after <li>
// and no cr is inserted before </li>.
TEST(cm_list_tight) {
    return check_cm("- a\n- b", "<ul>\n<li>a</li>\n<li>b</li>\n</ul>\n");
}

// Loose item: the child <p>'s own leading cr is what turns "<li>" into "<li>\n".
TEST(cm_list_loose) {
    return check_cm("- a\n\n- b",
                    "<ul>\n<li>\n<p>a</p>\n</li>\n<li>\n<p>b</p>\n</li>\n</ul>\n");
}

// A block child of a tight item: the blockquote's own leading cr is what breaks
// the line after "<li>", and </li> still gets no cr of its own.
TEST(cm_list_item_block_child) {
    return check_cm("- > q",
                    "<ul>\n<li>\n<blockquote>\n<p>q</p>\n</blockquote>\n</li>\n</ul>\n");
}

TEST(cm_list_partial_indent) {
    if (check_cm("- one\n\n  two\n",
        "<ul>\n<li>\n<p>one</p>\n<p>two</p>\n</li>\n</ul>\n")) return 1;
    if (check_cm("- foo\n\n\n  bar\n",
        "<ul>\n<li>\n<p>foo</p>\n<p>bar</p>\n</li>\n</ul>\n")) return 1;
    if (check_cm("-  foo\n\n   bar\n",
        "<ul>\n<li>\n<p>foo</p>\n<p>bar</p>\n</li>\n</ul>\n")) return 1;
    if (check_cm("-   \n  foo\n", "<ul>\n<li>foo</li>\n</ul>\n")) return 1;
    return check_cm("- a\n  - b\n",
        "<ul>\n<li>a\n<ul>\n<li>b</li>\n</ul>\n</li>\n</ul>\n");
}

TEST(cm_list_partial_indent_controls) {
    if (check_cm("- one\n\n two\n", "<ul>\n<li>one</li>\n</ul>\n<p>two</p>\n")) return 1;
    if (check_cm(" -    one\n\n     two\n",
        "<ul>\n<li>\n<p>one</p>\n<p>two</p>\n</li>\n</ul>\n")) return 1;
    if (check_cm("- Foo\n\n      bar\n\n\n      baz\n",
        "<ul>\n<li>\n<p>Foo</p>\n<p>bar</p>\n<p>baz</p>\n</li>\n</ul>\n")) return 1;
    if (check_cm("- foo\n\n      bar\n",
        "<ul>\n<li>\n<p>foo</p>\n<p>bar</p>\n</li>\n</ul>\n")) return 1;
    if (check_cm("-    foo\n\n  bar\n", "<ul>\n<li>foo</li>\n</ul>\n<p>bar</p>\n")) return 1;
    if (check_cm("- foo\n - bar\n  - baz\n   - boo\n",
        "<ul>\n<li>foo</li>\n<li>bar</li>\n<li>baz</li>\n<li>boo</li>\n</ul>\n")) return 1;
    if (check_cm("1. a\n\n  2. b\n\n   3. c\n",
        "<ol>\n<li>\n<p>a</p>\n</li>\n<li>\n<p>b</p>\n</li>\n<li>\n<p>c</p>\n</li>\n</ol>\n")) return 1;
    return check_cm("  1.  A paragraph\nwith two lines.\n\n          indented code\n\n      > A block quote.\n",
        "<ol>\n<li>\n<p>A paragraph\nwith two lines.</p>\n<pre><code>  indented code\n</code></pre>\n"
        "<blockquote>\n<p>A block quote.</p>\n</blockquote>\n</li>\n</ol>\n");
}

TEST(cm_list_partial_indent_tabs) {
    if (check_cm("- a\n\tb\n", "<ul>\n<li>a\nb</li>\n</ul>\n")) return 1;
    if (check_cm("- a\n\t- b\n",
        "<ul>\n<li>a\n<ul>\n<li>b</li>\n</ul>\n</li>\n</ul>\n")) return 1;
    return check_cm("- a\n \t- b\n",
        "<ul>\n<li>a\n<ul>\n<li>b</li>\n</ul>\n</li>\n</ul>\n");
}

TEST(cm_list_content_column_and_tabs) {
    if (check_commonmark("-\t\tfoo\n",
        "<ul>\n<li>\n<pre><code>  foo\n</code></pre>\n</li>\n</ul>\n")) return 1;
    if (check_commonmark("- \tfoo\n", "<ul>\n<li>foo</li>\n</ul>\n")) return 1;
    // An under-indented tabbed marker-looking line is lazy paragraph content,
    // not an indented code block or a new list.
    return check_commonmark("- a\n\t*\n  b\n", "<ul>\n<li>a\n*\nb</li>\n</ul>\n");
}

TEST(cm_list_empty_item_blank_prefix) {
    if (check_commonmark("003.\r\n\r\n", "<ol start=\"3\">\n<li></li>\n</ol>\n")) return 1;
    if (check_commonmark("+\r\n+ \t\r\n", "<ul>\n<li></li>\n<li></li>\n</ul>\n")) return 1;
    if (check_commonmark("> 003)\r\n", "<blockquote>\n<ol start=\"3\">\n<li></li>\n</ol>\n</blockquote>\n")) return 1;
    if (check_commonmark("-\n\n  foo\n",
        "<ul>\n<li></li>\n</ul>\n<p>foo</p>\n")) return 1;
    if (check_commonmark("-\n  \n  foo\n", "<ul>\n<li>foo</li>\n</ul>\n")) return 1;
    if (check_commonmark("-\n\n  - foo\n",
        "<ul>\n<li></li>\n<li>\n<p>foo</p>\n</li>\n</ul>\n")) return 1;
    // Gruber's published syntax requires whitespace following a marker.
    return check_html("*", "<p>*</p>");
}

TEST(cm_list_blank_ownership) {
    if (check_commonmark("* a\n  > b\n  >\n* c\n",
        "<ul>\n<li>a\n<blockquote>\n<p>b</p>\n</blockquote>\n</li>\n<li>c</li>\n</ul>\n")) return 1;
    if (check_commonmark("* foo\n  * bar\n\n  baz\n",
        "<ul>\n<li>\n<p>foo</p>\n<ul>\n<li>bar</li>\n</ul>\n<p>baz</p>\n</li>\n</ul>\n")) return 1;
    return check_commonmark("- a\n  - b\n\n    c\n- d\n",
        "<ul>\n<li>a\n<ul>\n<li>\n<p>b</p>\n<p>c</p>\n</li>\n</ul>\n</li>\n<li>d</li>\n</ul>\n");
}


TEST(cm_blockquote) {
    return check_cm("> q", "<blockquote>\n<p>q</p>\n</blockquote>\n");
}

TEST(cm_code_block) {
    return check_cm("    x", "<pre><code>x\n</code></pre>\n");
}

// The CM bit composes with FULL: <body>\n already ends in a newline, so the
// first block's cr is a no-op, and </body> gets one cr and no more.
TEST(cm_full_document) {
    char output[1024];
    isize len = mm_to_html(S("# T\n\npara"), output, sizeof(output),
                           (MmHtmlMode)(MM_HTML_FULL | MM_HTML_COMMONMARK), MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(out_eq(output, len,
                  "<!doctype html>\n<html>\n"
                  "<head><meta charset=\"utf-8\"><title>T</title></head>\n<body>\n"
                  "<h1>T</h1>\n<p>para</p>\n</body>\n</html>"));
    return 0;
}

// The default modes must be byte-identical to what they were before the bit
// existed: blank line between blocks, no trailing newline.
TEST(cm_default_unchanged) {
    return check_html("# h\n\npara", "<h1>h</h1>\n\n<p>para</p>");
}

// Body-text " -> &quot;, the CM half of quotes_not_escaped. cmark escapes it from
// the same table its attribute path uses; Markdown.pl (and so our default mode)
// leaves it literal. The tell that it is an escaper artifact and not a rule: cmark
// leaves ' alone, and no spec example contains &#39;.
TEST(cm_quotes_escaped) {
    if (check_cm("say \"hi\"\n", "<p>say &quot;hi&quot;</p>\n")) return 1;
    return check_cm("it's \"x\"\n", "<p>it's &quot;x&quot;</p>\n"); // ' stays literal
}

// Code content escapes it too -- one escaper, every non-attribute context. The
// indented-code case is spec 211's shape, which is what makes the chunk_run path
// load-bearing rather than incidental.
TEST(cm_quotes_escaped_in_code) {
    if (check_cm("    [foo]: /url \"title\"\n",
                 "<pre><code>[foo]: /url &quot;title&quot;\n</code></pre>\n")) return 1;
    return check_cm("`a \"b\"`\n", "<p><code>a &quot;b&quot;</code></p>\n");
}

// Raw HTML is passed through verbatim in every mode: neither raw-HTML node reaches
// html_escape, so a quoted attribute inside it must survive untouched. `<a>` is
// not a block tag here, so this is the inline path (paragraph-wrapped); the block
// path is the second case.
TEST(cm_quotes_raw_html_verbatim) {
    if (check_cm("<a title=\"t\">x</a>\n", "<p><a title=\"t\">x</a></p>\n")) return 1;
    return check_cm("<div title=\"t\">x</div>\n", "<div title=\"t\">x</div>\n");
}

TEST(cm_entities) {
    if (check_cm("&copy; &#35; &#0; &MadeUpEntity;\n",
                 "<p>\xC2\xA9 # \xEF\xBF\xBD &amp;MadeUpEntity;</p>\n")) return 1;
    return check_cm("&HilbertSpace; &ngE;\n",
                    "<p>\xE2\x84\x8B \xE2\x89\xA7\xCC\xB8</p>\n");
}

TEST(cm_entities_in_link_fields) {
    if (check_cm("[x](/f&ouml; \"t&ouml;\")\n",
                 "<p><a href=\"/f%C3%B6\" title=\"t\xC3\xB6\">x</a></p>\n")) return 1;
    if (check_cm("[x](\\&amp; \"\\&amp;\")\n",
                 "<p><a href=\"&amp;\" title=\"&amp;\">x</a></p>\n")) return 1;
    if (check_cm("[x](&#92;*)\n", "<p><a href=\"*\">x</a></p>\n")) return 1;
    if (check_cm("[]()\n", "<p><a href=\"\"></a></p>\n")) return 1;
    return check_cm("[x](a'b \"t't\")\n",
                    "<p><a href=\"a&#x27;b\" title=\"t't\">x</a></p>\n");
}

TEST(cm_entity_crosses_text_chunk) {
    static char input[65535 + 16];
    for (isize i = 0; i < 65535 - 1; i += 1) input[i] = 'a';
    String entity = S("&copy;\n");
    for (isize i = 0; i < entity.len; i += 1) input[65535 - 1 + i] = (char)entity.data[i];
    isize len = mm_to_html((String){(u8 *)input, 65535 - 1 + entity.len},
                           g_big_out, sizeof(g_big_out),
                           (MmHtmlMode)(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK), MM_DIALECT_MARKDOWN);
    ASSERT(len == 65535 + 9);
    ASSERT(g_big_out[65535 + 2] == (char)0xC2);
    ASSERT(g_big_out[65535 + 3] == (char)0xA9);
    ASSERT(str_eq((String){(u8 *)g_big_out + 65535 + 4, 5}, S("</p>\n")));
    return 0;
}

TEST(cm_entity_crosses_alt_chunk) {
    static char input[65535 + 32];
    isize n = 0;
    input[n++] = '!'; input[n++] = '[';
    for (isize i = 0; i < 65535 - 1; i += 1) input[n++] = 'a';
    String tail = S("&copy;](/u)\n");
    for (isize i = 0; i < tail.len; i += 1) input[n++] = (char)tail.data[i];
    isize len = mm_to_html((String){(u8 *)input, n}, g_big_out, sizeof(g_big_out),
                           (MmHtmlMode)(MM_HTML_FRAGMENT | MM_HTML_COMMONMARK), MM_DIALECT_COMMONMARK);
    String prefix = S("<p><img src=\"/u\" alt=\"");
    String suffix = S("\" /></p>\n");
    ASSERT(len == prefix.len + 65535 - 1 + 2 + suffix.len);
    ASSERT(str_eq((String){(u8 *)g_big_out, prefix.len}, prefix));
    ASSERT(str_eq((String){(u8 *)g_big_out + prefix.len + 65535 - 1, 2}, S("\xC2\xA9")));
    ASSERT(str_eq((String){(u8 *)g_big_out + len - suffix.len, suffix.len}, suffix));
    return 0;
}

TEST(cm_trailing_whitespace) {
    if (check_cm("foo       \nbaz\n", "<p>foo<br />\nbaz</p>\n")) return 1;
    if (check_cm("foo&#32;  \nbar\n", "<p>foo <br />\nbar</p>\n")) return 1;
    if (check_cm("foo \n baz\n", "<p>foo\n baz</p>\n")) return 1;
    return check_cm("foo\f\nbar\n", "<p>foo\nbar</p>\n");
}

// A paragraph whose every line ends in exactly one space and none of which is a
// break. This was the shape of test/cases/mobydick-hard.md until its trailing
// spaces were stripped -- 2,296 of them and not one real hard break, left behind
// by whatever wrapped the file. It is kept here because the wsnl bitmap fires on
// every one of these line ends, so it is what keeps range_has_hard_break honest:
// gating emit_text_run's byte scan on that bitmap alone, without the precise
// two-space test, cost 47% of parse on a megabyte of exactly this.
TEST(single_trailing_space_is_not_a_break) {
    // Markdown.pl keeps the byte; CommonMark strips it at the soft break.
    if (check_both(S("alpha \nbeta \ngamma \ndelta"),
                   "<p>alpha \nbeta \ngamma \ndelta</p>")) return 1;
    if (check_cm("alpha \nbeta \ngamma \ndelta\n",
                 "<p>alpha\nbeta\ngamma\ndelta</p>\n")) return 1;
    // A tab is line whitespace too, and is no more a break than one space is.
    if (check_both(S("alpha\t\nbeta"), "<p>alpha\t\nbeta</p>")) return 1;
    if (check_cm("alpha\t\nbeta\n", "<p>alpha\nbeta</p>\n")) return 1;
    return 0;
}

// The other half of that gate: a real break sitting among lines that only look
// like one. Stopping at the first whitespace line end would drop it.
TEST(hard_break_among_single_space_lines) {
    if (check_both(S("alpha \nbeta  \ngamma"),
                   "<p>alpha \nbeta <br />\ngamma</p>")) return 1;
    if (check_cm("alpha \nbeta  \ngamma\n",
                 "<p>alpha\nbeta<br />\ngamma</p>\n")) return 1;
    return 0;
}

TEST(cm_link_field_backslash_unescape) {
    if (check_cm("[foo](/bar\\* \"ti\\*tle\")\n",
                 "<p><a href=\"/bar*\" title=\"ti*tle\">foo</a></p>\n")) return 1;
    return check_cm("[link](foo\\)\\:)\n",
                    "<p><a href=\"foo):\">link</a></p>\n");
}

TEST(cm_ascii_reference_case_fold) {
    for (u32 cp = 0; cp < 128; ++cp) {
        u8 raw = (u8)cp;
        FoldIter it = {0};
        fold_piece(&it, cp, &raw, 1);
        u8 expected = cp >= 'A' && cp <= 'Z' ? (u8)(cp + 'a' - 'A') : raw;
        ASSERT(it.piece_len == 1 && it.piece_pos == 0);
        ASSERT(it.piece[0] == expected);
    }
    // Bypassing Unicode lookup is sound for every ASCII byte.
    for (u32 cp = 0; cp < 128; ++cp) {
        u32 expected = cp >= 'A' && cp <= 'Z' ? cp + 'a' - 'A' : cp;
        isize len = 0;
        ASSERT(unicode_fold_scalar(cp) == expected);
        ASSERT(unicode_fold_expansion(cp, &len) == NULL);
    }
    // These distinct labels collide under the folded 32-bit FNV-1a hash.
    if (check_cm("[xcdcgeux]: /one\n[rghhdprx]: /two\n\n[RGHHDPRX]\n",
                 "<p><a href=\"/two\">RGHHDPRX</a></p>\n")) return 1;
    return check_cm("[Ab_09-!]: /first\n[aB_09-!]: /second\n\n[ab_09-!]\n",
                    "<p><a href=\"/first\">ab_09-!</a></p>\n");
}

TEST(cm_unicode_reference_case_fold) {
    if (check_cm("[\xCE\x91\xCE\x93\xCE\xA9]: /u\n\n[\xCE\xB1\xCE\xB3\xCF\x89]\n",
                 "<p><a href=\"/u\">\xCE\xB1\xCE\xB3\xCF\x89</a></p>\n")) return 1;
    if (check_cm("[SS]: /u\n\n[\xE1\xBA\x9E]\n",
                 "<p><a href=\"/u\">\xE1\xBA\x9E</a></p>\n")) return 1;
    return check_cm("[ ]: /space\n\n[]\n", "<p>[]</p>\n");
}

// =============================================================================
// Destination percent-encoding
//
// Unconditional, in every mode: producing a valid href is part of rendering to
// an HTML string, the same job as the HTML escaping it wraps. Renderers with a
// different target (a DOM consumer reading the flat AST) hand out the raw slice.
// =============================================================================

// A URL of entirely href-safe bytes must come through untouched — this is also
// the path href_first_unsafe short-circuits, so it is the one that must not
// disturb the existing escaping.
TEST(href_safe_untouched) {
    return check_html("[a](/u?x=1&y=2#f)", "<p><a href=\"/u?x=1&amp;y=2#f\">a</a></p>");
}

TEST(href_encodes_non_ascii) {
    return check_html("[a](/f\xc3\xb6\xc3\xb6)", "<p><a href=\"/f%C3%B6%C3%B6\">a</a></p>");
}

// '"' reaches the URL as %22, not &quot; — percent-encoding runs before the
// HTML escape, not after.
TEST(href_encodes_quote) {
    return check_html("[a](\"t\")", "<p><a href=\"%22t%22\">a</a></p>");
}

// A backslash that is not a markdown escape stays in the URL, then encodes.
TEST(href_encodes_backslash) {
    return check_html("[a](foo\\bar)", "<p><a href=\"foo%5Cbar\">a</a></p>");
}

TEST(href_encodes_brackets) {
    return check_html("[a](/x[y])", "<p><a href=\"/x%5By%5D\">a</a></p>");
}

TEST(img_src_encoded) {
    return check_html("![a](/f\xc3\xb6\xc3\xb6)", "<p><img src=\"/f%C3%B6%C3%B6\" alt=\"a\" /></p>");
}

// An unsafe byte past the first SIMD chunk: exercises the tail of
// href_first_unsafe, not just its early-exit.
TEST(href_encodes_late_unsafe) {
    return check_html("[a](/aaaaaaaaaaaaaaaaaaaaaaaa\"b)",
                      "<p><a href=\"/aaaaaaaaaaaaaaaaaaaaaaaa%22b\">a</a></p>");
}

// href_is_safe must match the documented set, and the SIMD nibble LUTs must
// match href_is_safe, over all 256 bytes.
TEST(href_safe_set) {
    const char *safe = "!#$%&'()*+,-./:;=?@_~";
    u8 buf[256];
    for (int c = 0; c < 256; c += 1) {
        int want = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        for (const char *p = safe; *p; p += 1) if (*p == (char)c) want = 1;
        ASSERT(href_is_safe((u8)c) == (b32)want);
        buf[c] = (u8)c;
    }
    // Every byte, scanned vectorized: the first unsafe one is 0x00.
    ASSERT(href_first_unsafe(buf, 256) == 0);
    // A run of safe bytes followed by one unsafe byte, at every alignment the
    // 16-byte loop can land on.
    for (isize pad = 0; pad < 40; pad += 1) {
        u8 t[64];
        for (isize i = 0; i < pad; i += 1) t[i] = 'a';
        t[pad] = ' ';
        ASSERT(href_first_unsafe(t, pad + 1) == pad);
        ASSERT(href_first_unsafe(t, pad) == pad);
    }
    return 0;
}

// =============================================================================
// Conformance check (informational, north-star)
//
// Optional local comparisons only. No external page snapshots are bundled.
// =============================================================================

static char g_md_input[1 << 16];     // 64 KB  (source is ~28 KB)
static char g_md_expected[1 << 17];  // 128 KB (golden is ~32 KB)
static char g_md_output[1 << 19];    // 512 KB render target (avoid silent truncation)
static char g_md_arena[4 << 20];     // 4 MB parse arena
static char g_norm_a[1 << 19];       // normalized actual
static char g_norm_e[1 << 17];       // normalized expected

static isize read_file(String path, char *buf, isize cap) {
    File f = os_open_read(path);
    if (!file_valid(f)) return -1;
    isize n = 0;
    while (n < cap) {
        isize got = os_read(f, (u8 *)buf + n, cap - n);
        if (got <= 0) break;
        n += got;
    }
    os_close(f);
    return n;
}

// Write a normalized HTML buffer one token per line (newline before each '<'
// and after each '>') so `git diff --no-index` aligns on real content changes.
static char g_pretty[1 << 20]; // 2x the largest normalized buffer (every byte can gain a newline)
static void write_pretty(String path, const char *s, isize n) {
    File f = os_create(path);
    if (!file_valid(f)) return;
    Buf b = buf_make(g_pretty, countof(g_pretty));
    for (isize k = 0; k < n; k++) {
        u8 c = (u8)s[k];
        if (c == '<' && k > 0) buf_byte(&b, '\n');
        buf_byte(&b, c);
        if (c == '>') buf_byte(&b, '\n');
    }
    os_write(f, (String){(u8 *)b.data, b.len});
    os_close(f);
}

// Tag-boundary normalization: drop whitespace adjacent to a tag boundary
// (between '>' and '<'), collapse other whitespace runs to a single space, trim
// ends. This compares HTML for functional equivalence, ignoring the formatting
// whitespace Markdown.pl emits between/inside elements.
static isize normalize_html(const char *src, isize n, char *dst, isize cap) {
    isize o = 0;
    int pending_ws = 0;
    for (isize i = 0; i < n; i++) {
        u8 c = (u8)src[i];
        if (char_is_space(c)) { pending_ws = 1; continue; }
        if (pending_ws) {
            pending_ws = 0;
            char prev = o > 0 ? dst[o-1] : 0;
            if (o > 0 && prev != '>' && c != '<' && o < cap) dst[o++] = ' ';
        }
        if (o < cap) dst[o++] = (char)c;
    }
    return o;
}

// Render one fixture and compare (tag-boundary normalized) against its golden.
// Writes /tmp/mm_<name>_{expected,actual}.txt for `git diff --no-index`.
static void conformance_status(String name, String status) {
    print(S("CONFORMANCE[")); print(name); print(S("]: ")); print(status);
}

static void run_conformance(String name, String text_path, String expected_path) {
    isize in_len  = read_file(text_path, g_md_input, countof(g_md_input));
    isize exp_len = read_file(expected_path, g_md_expected, countof(g_md_expected));
    if (in_len < 0 || exp_len < 0) {
        conformance_status(name, S("SKIP (fixtures not found; run from repo root)\n"));
        return;
    }

    String input = {(u8 *)g_md_input, in_len};
    MmDoc *doc = mm_parse(input, g_md_arena, (isize)sizeof g_md_arena, MM_DIALECT_MARKDOWN);
    if (!doc) {
        conformance_status(name, S("FAIL (mm_parse returned NULL)\n"));
        return;
    }
    isize out_len = mm_render_html(doc, g_md_output, (isize)sizeof g_md_output, MM_HTML_FRAGMENT);
    if (out_len < 0) {
        conformance_status(name, S("FAIL (output overflow)\n"));
        return;
    }

    isize na = normalize_html(g_md_output,   out_len, g_norm_a, countof(g_norm_a));
    isize ne = normalize_html(g_md_expected, exp_len, g_norm_e, countof(g_norm_e));

    u8 exp_store[64], act_store[64], nb[21];
    Buf eb = buf_make(exp_store, countof(exp_store));
    buf_write(&eb, S("/tmp/mm_")); buf_write(&eb, name); buf_write(&eb, S("_expected.txt"));
    Buf ab = buf_make(act_store, countof(act_store));
    buf_write(&ab, S("/tmp/mm_")); buf_write(&ab, name); buf_write(&ab, S("_actual.txt"));
    String exp_file = {eb.data, eb.len};
    String act_file = {ab.data, ab.len};
    write_pretty(exp_file, g_norm_e, ne);
    write_pretty(act_file, g_norm_a, na);

    if (na == ne) {
        isize i = 0;
        while (i < na && g_norm_a[i] == g_norm_e[i]) i++;
        if (i == na) {
            conformance_status(name, S("PASS ("));
            print(str_from_i64(nb, na)); print(S(" normalized bytes)\n"));
            return;
        }
    }

    conformance_status(name, S("FAIL (normalized: expected "));
    print(str_from_i64(nb, ne)); print(S(" bytes, actual "));
    print(str_from_i64(nb, na)); print(S("). Diff:\n"));
    print(S("  git diff --no-index ")); print(exp_file);
    print(S(" ")); print(act_file); print(S("\n"));
}

static void conformance_check(void) {
    // Harness retained: run_conformance(name, text_path, expected_path).
    (void)run_conformance;
}

// Link text is inline content: emphasis, code, and inline HTML inside [...] must
// be resolved, not emitted literally (regression: link text was a flat TEXT node,
// so `*` stayed literal and inline HTML was escaped). Found via real-world corpus
// testing against reference HTML.
TEST(link_text_emphasis) {
    char output[1024];
    String input = S("[*hi* there](/u)");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><a href=\"/u\"><em>hi</em> there</a></p>")));
    return 0;
}

TEST(link_text_inline_html) {
    char output[1024];
    String input = S("[a<s>b</s>c](/u)");
    isize len = mm_to_html(input, output, sizeof(output), MM_HTML_FRAGMENT, MM_DIALECT_MARKDOWN);
    ASSERT(len > 0);
    ASSERT(str_eq(str_from_cstr(output), S("<p><a href=\"/u\">a<s>b</s>c</a></p>")));
    return 0;
}

// Block-level constructs the inline cases don't stress: setext levels,
// blockquote grouping across blanks, nesting, lazy continuation, HR-vs-list
// precedence.
TEST(block_setext_levels) {
    return check_both(S("H1 Title\n========\n\nSub\n---\n\npara text."),
        "<h1>H1 Title</h1>\n\n<h2>Sub</h2>\n\n<p>para text.</p>");
}
TEST(block_blockquote_split) { // blank line without '>' ends the quote: two quotes
    return check_both(S("> a\n\n> b"),
        "<blockquote>\n  <p>a</p>\n</blockquote>\n\n<blockquote>\n  <p>b</p>\n</blockquote>");
}
TEST(block_blockquote_joined) { // interior blank line ('>'): one quote, two paras
    return check_both(S("> a\n>\n> b"),
        "<blockquote>\n  <p>a</p>\n  <p>b</p>\n</blockquote>");
}
TEST(block_blockquote_nested) {
    return check_both(S("> > deep\n> back"),
        "<blockquote>\n  <blockquote>\n    <p>deep\nback</p>\n  </blockquote>\n</blockquote>");
}
TEST(block_lazy_continuation) {
    return check_both(S("> quote start\nlazy continuation line"),
        "<blockquote>\n  <p>quote start\nlazy continuation line</p>\n</blockquote>");
}

// Default-convention indentation: a block's open tag carries its nesting indent,
// nothing else does. Four levels here (quote 0, ul 1, li 2, ul 3, li 4) pin the
// depth arithmetic; the whole point of indenting at the open tag is that this
// composes without any caller tracking position.
TEST(indent_nested_depth) {
    return check_html("> - x\n>   - y\n",
        "<blockquote>\n  <ul>\n    <li>x\n      <ul>\n        <li>y</li>\n      </ul>\n"
        "    </li>\n  </ul>\n</blockquote>");
}

// The two places indentation must NOT reach, because both would change the text:
// a code block's body is verbatim (so </code></pre> stays at column 0, wherever
// the content's last newline left it), and a paragraph's interior newline is a
// soft break, i.e. content.
TEST(indent_never_inside_verbatim) {
    // CommonMark dialect: fenced code is where a verbatim body inside a
    // container is easiest to get wrong. Markdown has no fence, so the shape
    // only exists there.
    if (check_html_cm("> ```\n> code\n> ```\n",
        "<blockquote>\n  <pre><code>code\n</code></pre>\n</blockquote>")) return 1;
    return check_html("> a\n> b\n", "<blockquote>\n  <p>a\nb</p>\n</blockquote>");
}

// A child that emits nothing must leave no trace: no indent, and no line for the
// closing tag to land on. A nested MM_NODE_REF_DEFS is a real child (the parser
// appends it to whichever container is open), so an item holding only one stays
// <li></li> rather than gaining a break.
TEST(indent_invisible_child) {
    if (check_html("> [a]: /u\n>\n> t [a]\n",
        "<blockquote>\n  <p>t <a href=\"/u\">a</a></p>\n</blockquote>")) return 1;
    return check_html("- [a]: /u\n\n- t [a]\n",
        "<ul>\n  <li></li>\n  <li>\n    <p>t <a href=\"/u\">a</a></p>\n  </li>\n</ul>");
}
// HR after a list: `* * *` / `- - -` parse as marker+content but are thematic
// breaks — must not become a sibling item (HR wins over bullet).
TEST(block_hr_after_list_star) {
    return check_both(S("- a\n\n* * *\n"), "<ul>\n  <li>a</li>\n</ul>\n\n<hr />");
}
TEST(block_hr_after_list_dash) {
    return check_both(S("- a\n\n- - -\n"), "<ul>\n  <li>a</li>\n</ul>\n\n<hr />");
}
TEST(block_hr_after_list_glued) {
    return check_both(S("- a\n- - -\n"), "<ul>\n  <li>a</li>\n</ul>\n\n<hr />");
}
TEST(block_hr_after_list_multi) {
    return check_both(S("- nest\n  - inner\n\n* * *\n"),
        "<ul>\n  <li>nest\n    <ul>\n      <li>inner</li>\n    </ul>\n  </li>\n</ul>\n\n<hr />");
}

TEST(special_set_consistency) {
    static const char handled[] = "\\`*_!<[]{}";
    u8 bytes[256];
    u64 sp[4];
    for (int c = 0; c < 256; c += 1) bytes[c] = (u8)c;
    for (int math = 0; math <= 1; math += 1) {
        leaf_sp(bytes, 256, sp, math);
        for (int c = 0; c < 256; c += 1) {
            int found = math && c == '$';
            for (const char *h = handled; *h; h += 1) if (*h == c) found = 1;
            ASSERT(is_special(math, (u8)c) == found);
            ASSERT(!!(sp[c >> 6] & (1ULL << (c & 63))) == found);
        }
    }
    return 0;
}

// Consumed-range advancement must not lose literal runs, escaped code
// delimiters, or the interior tokens of HTML that contains backticks.
TEST(inline_consumed_ranges) {
    static const struct {
        const char *input;
        u32 mask;
        Token tokens[8];
        isize count;
    } cases[] = {
        {"***a***", IM_ALL,
         {{0, 3, TOK_EMPH, TOKF_CAN_OPEN, {0}, 0}, {4, 3, TOK_EMPH, TOKF_CAN_CLOSE, {0}, 0}}, 2},
        {"a *** b", IM_ALL, {{0}}, 0},
        {"\\*x", IM_ALL, {{0, 1, TOK_ESCAPE, 0, {0}, 0}}, 1},
        {"\\``x`", IM_ALL,
         {{0, 1, TOK_ESCAPE, 0, {0}, 0}, {1, 2, TOK_CODE, TOKF_ESCAPED, {0}, 0},
          {4, 1, TOK_CODE, 0, {0}, 0}}, 3},
        {"<a x='*[]'>t", IM_ALL, {{0, 11, TOK_HTML_INLINE, 0, {0}, 0}}, 1},
        {"<a x='`*[]'>t", IM_ALL,
         {{0, 12, TOK_HTML_INLINE, 0, {0}, 0}, {6, 1, TOK_CODE, 0, {0}, 0},
          {7, 1, TOK_EMPH, TOKF_CAN_OPEN | TOKF_CAN_CLOSE, {0}, 0},
          {8, 1, TOK_LINK_OPEN, 0, {0}, 0}, {9, 1, TOK_LINK_CLOSE, 0, {0}, 0}}, 5},
        {"<a x='`*[]'>t", IM_ANGLE, {{0, 12, TOK_HTML_INLINE, 0, {0}, 0}}, 1},
        {"***a***", 0, {{0}}, 0},
    };
    u8 memory[4096];
    for (isize c = 0; c < countof(cases); c += 1) {
        String input = str_from_cstr(cases[c].input);
        NlStop ns = scan_nl_stop(input, arena_init(memory, (isize)sizeof(memory)), 0);
        ASSERT(ns.nl != NULL);
        for (int cm = 0; cm < 2; cm += 1) {
            Token tokens[32];
            isize n = scan_inline(input, 0, input.len, ns.sp, tokens, 0, cases[c].mask,
                                 cm ? &g_cm_rules : &g_md_rules, 0, 0);
            ASSERT(n == cases[c].count);
            for (isize i = 0; i < n; i += 1) {
                const Token *expected = &cases[c].tokens[i];
                ASSERT(tokens[i].off == expected->off);
                ASSERT(tokens[i].len == expected->len);
                ASSERT(tokens[i].kind == expected->kind);
                ASSERT(tokens[i].flags == expected->flags);
            }
        }
    }
    return 0;
}

TEST(scan_tail_boundaries) {
    u8 data[192], memory[4096];
    static const u8 pattern[] = "a\n* \n#\n[\\]!";
    for (isize i = 0; i < (isize)sizeof(data); i += 1) data[i] = pattern[i % (countof(pattern) - 1)];
    for (isize n = 1; n <= (isize)sizeof(data); n += 1) {
        String input = {data, n};
        NlStop ns = scan_nl_stop(input, arena_init(memory, (isize)sizeof(memory)), 0);
        ASSERT(ns.nl && !ns.has_cr);
        isize breaks = 0;
        for (isize i = 0; i < ((n + 63) & ~(isize)63); i += 1) {
            u64 bit = 1ULL << (i & 63);
            int nl = i < n && data[i] == '\n';
            breaks += nl;
            ASSERT(!!(ns.nl[i >> 6] & bit) == nl);
            ASSERT(!!(ns.sp[i >> 6] & bit) == (i < n && is_special(0, data[i])));
            ASSERT(!!(ns.stop[i >> 6] & bit) == (nl && (i + 1 == n || data[i + 1] != 'a')));
            ASSERT(!!(ns.wsnl[i >> 6] & bit) == (nl && i && data[i - 1] == ' '));
        }
        ASSERT(ns.breaks == breaks);
        u8 last = data[n - 1];
        data[n - 1] = '\r';
        ns = scan_nl_stop(input, arena_init(memory, (isize)sizeof(memory)), 0);
        ASSERT(ns.has_cr);
        data[n - 1] = last;
    }
    return 0;
}

// A run/span may consume several bitmap words, while the segment ends before
// the rest of the document's special bytes in its final word.
TEST(inline_bitmap_boundaries) {
    u8 data[192], memory[4096];
    for (int cm = 0; cm < 2; cm += 1) {
        const ParseRules *rules = cm ? &g_cm_rules : &g_md_rules;
        for (isize i = 0; i < (isize)sizeof(data); i += 1) data[i] = '`';
        data[82] = 'a';
        String input = {data, (isize)sizeof(data)};
        NlStop ns = scan_nl_stop(input, arena_init(memory, (isize)sizeof(memory)), 0);
        ASSERT(ns.nl != NULL);
        Token tokens[32];
        isize n = scan_inline(input, 17, 131, ns.sp, tokens, 0, IM_ALL, rules, 0, 0);
        ASSERT(n == 2);
        ASSERT(tokens[0].kind == TOK_CODE && tokens[0].off == 17 && tokens[0].len == 65);
        ASSERT(tokens[1].kind == TOK_CODE && tokens[1].off == 83 && tokens[1].len == 65);
        ASSERT(tokens[0].flags == 0 && tokens[1].flags == 0);

        for (isize i = 0; i < (isize)sizeof(data); i += 1) data[i] = '*';
        mem_copy(data, "a <i x=\"", 8);
        data[140] = '"'; data[141] = '>'; data[142] = 't'; data[143] = ' ';
        ns = scan_nl_stop(input, arena_init(memory, (isize)sizeof(memory)), 0);
        ASSERT(ns.nl != NULL);
        n = scan_inline(input, 0, 144, ns.sp, tokens, 0, IM_ALL, rules, 0, 0);
        ASSERT(n == 1);
        ASSERT(tokens[0].kind == TOK_HTML_INLINE && tokens[0].off == 2 && tokens[0].len == 140);
        ASSERT(tokens[0].flags == 0);

        n = scan_inline(input, 64, 0, ns.sp, tokens, 0, IM_ALL, rules, 0, 0);
        ASSERT(n == 0);
    }
    return 0;
}

// =============================================================================
// MmDoc (index-based AST, parser.h/render.c) tests.
//
// Two reusable checks, run over every case below: structural invariants over
// one MmDoc alone, checking nested ranges and source-backed fields.
// =============================================================================

// Nested-range check for arena indices [lo, hi): every node's skip partitions
// the range exactly (no gaps/overlaps into the parent's own span), and its
// scalar fields are in bounds. Recursion depth tracks tree nesting depth, not
// node count.
// `parent_type` is the type of the node whose children [lo, hi) are, or -1 at the
// root: link-field nodes are only legal directly under a LINK / IMAGE / MM_NODE_REF_DEF,
// and only as a leading run, which this checks.
static int da_check_range(MmDoc *da, isize doc_len, isize lo, isize hi, int parent_type) {
    isize i = lo;
    int seen_content = 0; // a field child may not follow a content child
    // Children of these keep their embedded newlines by design (parser.h): the
    // body of a code block, HTML block or custom block is one verbatim slice,
    // not inline content, and nothing downstream wants it cut per line.
    int inline_text = parent_type != MM_NODE_CODE_BLOCK && parent_type != MM_NODE_HTML_BLOCK
                   && parent_type != MM_NODE_HTML_INLINE && parent_type != MM_NODE_CUSTOM
                   && parent_type != MM_NODE_URL && parent_type != MM_NODE_TITLE && parent_type != MM_NODE_LABEL;
    while (i < hi) {
        MmNode *nd = &da->nodes[i];
        ASSERT(nd->skip > i);
        ASSERT(nd->skip <= hi);
        ASSERT(nd->type <= MM_NODE_TYPE_MAX);
        MmSlice payload = mm_node_payload(nd);
        ASSERT((isize)payload.off + payload.len <= doc_len);
        switch (nd->type) {
            case MM_NODE_MATH: {
                isize last = i + 1;
                ASSERT(nd->skip > last && nd->level <= 1 && nd->aux == 0 && payload.len == 0);
                while (ND(da, last).skip < nd->skip) last = ND(da, last).skip;
                // A break next to either dollar leaves an empty or joined chunk there.
                if (ND(da, i + 1).level == MM_JOIN_NONE)
                    for (int k = 1; k <= 1 + nd->level; k += 1) ASSERT(da->base[(isize)ND(da, i + 1).text_off - k] == '$');
                if (ND(da, last).text_len)
                    for (int k = 0; k <= nd->level; k += 1) ASSERT(da->base[(isize)ND(da, last).text_off + ND(da, last).text_len + k] == '$');
                seen_content = 1;
                break;
            }
            case MM_NODE_MATH_BLOCK: {
                ASSERT(nd->text_off + 4 <= nd->block_end && nd->block_end <= doc_len);
                ASSERT(nd->level == 0 && nd->aux == 0 && payload.len == 0);
                String block = str_trim_right((String){(u8 *)da->base + nd->text_off, nd->block_end - nd->text_off});
                ASSERT(str_eq((String){block.data, 2}, S("$$")));
                ASSERT(str_eq((String){block.data + block.len - 2, 2}, S("$$")));
                for (isize child = i + 1; child < nd->skip; child += 1)
                    ASSERT(ND(da, child).type == MM_NODE_TEXT && ND(da, child).skip == child + 1);
                seen_content = 1;
                break;
            }
            case MM_NODE_WIKILINK:
                ASSERT(nd->aux == 0 && nd->level <= 1 && nd->text_off >= 2 + nd->level && nd->text_len);
                ASSERT((isize)nd->text_off + nd->text_len + 2 <= doc_len);
                ASSERT(str_eq((String){(u8 *)da->base + nd->text_off - 2, 2}, S("[[")));
                ASSERT(str_eq((String){(u8 *)da->base + nd->text_off + nd->text_len, 2}, S("]]")));
                ASSERT(!nd->level || da->base[nd->text_off - 3] == '!');
                ASSERT(ND(da, i + 1).type == MM_NODE_URL && ND(da, i + 1).text_len);
                ASSERT(ND(da, i + 1).text_off == nd->text_off);
                __attribute__((fallthrough));
            case MM_NODE_BRACE_SPAN:
                ASSERT(nd->text_off > 0);
                ASSERT((isize)nd->text_off + nd->text_len < doc_len);
                if (nd->type == MM_NODE_BRACE_SPAN) {
                    ASSERT(da->base[nd->text_off - 1] == '{');
                    ASSERT(da->base[nd->text_off + nd->text_len] == '}');
                }
                for (isize child = i + 1; child < nd->skip; child += 1) {
                    MmNode ch = da->nodes[child];
                    if (!ch.text_len) continue;
                    ASSERT(ch.text_off >= nd->text_off);
                    ASSERT((isize)ch.text_off + ch.text_len <= (isize)nd->text_off + nd->text_len);
                }
                seen_content = 1;
                break;
            case MM_NODE_URL: case MM_NODE_TITLE: case MM_NODE_LABEL:
                ASSERT(parent_type == MM_NODE_LINK || parent_type == MM_NODE_IMAGE ||
                       parent_type == MM_NODE_REF_DEF || (parent_type == MM_NODE_WIKILINK && nd->type == MM_NODE_URL) ||
                       (parent_type == MM_NODE_CODE_BLOCK && nd->type == MM_NODE_LABEL));
                ASSERT(!seen_content);       // fields lead; link_fields_end relies on it
                if (nd->skip != i + 1) {
                    ASSERT(nd->text_len == 0);
                    for (isize child = i + 1; child < nd->skip; child += 1) {
                        ASSERT(ND(da, child).type == MM_NODE_TEXT);
                        ASSERT(ND(da, child).skip == child + 1);
                    }
                }
                ASSERT(nd->aux == 0);
                break;
            case MM_NODE_LIST:
                ASSERT(nd->text_off < nd->block_end && nd->block_end <= doc_len);
                ASSERT(payload.len <= 9 && payload.len <= nd->block_end - nd->text_off);
                seen_content = 1;
                break;
            case MM_NODE_LIST_ITEM:
                ASSERT(nd->text_off < nd->block_end && nd->block_end <= doc_len);
                ASSERT(((int)nd->aux & ~3) == 0);
                seen_content = 1;
                break;
            case MM_NODE_BLOCKQUOTE:
                ASSERT(nd->text_off < nd->block_end && nd->block_end <= doc_len);
                ASSERT(da->base[nd->text_off] == '>' && payload.len == 0 && nd->aux == 0);
                seen_content = 1;
                break;
            case MM_NODE_HTML_BLOCK:
                ASSERT(nd->text_off < nd->block_end && nd->block_end <= doc_len);
                ASSERT(nd->skip == i + 1 ? payload.len > 0 : nd->aux == -1 && payload.len == 0);
                seen_content = 1;
                break;
            case MM_NODE_REF_DEFS:
            case MM_NODE_REF_DEF:
                ASSERT(nd->text_off < nd->block_end && nd->block_end <= doc_len);
                ASSERT(da->base[nd->text_off] == '[' && payload.len == 0);
                if (nd->type == MM_NODE_REF_DEF) ASSERT(parent_type == MM_NODE_REF_DEFS);
                else {
                    ASSERT(i + 1 < nd->skip && nd->text_off == ND(da, i + 1).text_off);
                    for (isize j = i + 1; j < nd->skip; j = ND(da, j).skip) {
                        ASSERT(ND(da, j).type == MM_NODE_REF_DEF);
                        ASSERT(ND(da, j).block_end <= nd->block_end);
                        if (ND(da, j).skip == nd->skip) ASSERT(ND(da, j).block_end == nd->block_end);
                    }
                }
                seen_content = 1;
                break;
            case MM_NODE_CUSTOM:
            case MM_NODE_CODE_BLOCK:
                ASSERT(nd->text_off < nd->block_end && nd->block_end <= doc_len);
                ASSERT(payload.len == 0 && nd->aux == 0);
                seen_content = 1;
                break;
            case MM_NODE_TEXT:
                ASSERT(((int)nd->aux & ~MM_TEXT_NO_WS_NL) == 0);
                // The bit is a promise the renderer merges chunks on, so verify
                // it against the bytes: a false positive keeps trailing
                // whitespace that CommonMark drops at a soft break. Checked in
                // document coordinates, since what matters is the byte before
                // the newline wherever the run's chunks sit.
                if ((nd->aux & MM_TEXT_NO_WS_NL) && da->base)
                    for (isize b = 0; b < nd->text_len; b += 1) {
                        isize at2 = (isize)nd->text_off + b;
                        if (da->base[at2] != '\n') continue;
                        ASSERT(at2 == 0 || !char_is_space(da->base[at2 - 1]));
                    }
                // The shape's promise, checked rather than assumed: an inline
                // text chunk is one source line, so the line ends are MM_JOIN_NL on
                // the chunks that follow and never bytes inside a slice. A path
                // that forgot to cut would otherwise degrade quietly -- the HTML
                // would still be right, and every consumer would be back to
                // scanning. Block content is the documented exception: a code or
                // HTML block's body keeps its newlines, and `inline_text` is what
                // the caller sets when it descended through inline content.
                if (inline_text && da->base)
                    for (isize b = 0; b < nd->text_len; b += 1)
                        ASSERT(da->base[nd->text_off + b] != '\n');
                seen_content = 1;
                break;
            default:
                if ((nd->type == MM_NODE_LINK || nd->type == MM_NODE_IMAGE) &&
                    (nd->level == MM_REF_FULL || nd->level == MM_REF_COLLAPSED)) ASSERT(nd->aux >= 0);
                // Code in a flattened image description keeps its TEXT fact.
                else ASSERT(nd->aux == 0 || (nd->type == MM_NODE_LITERAL_TEXT && nd->aux == MM_TEXT_NO_WS_NL));
                seen_content = 1;
                break;
        }
        if (da_check_range(da, doc_len, i + 1, nd->skip, nd->type)) return 1;
        i = nd->skip;
    }
    return 0;
}

static int check_arena_invariants(MmDoc *da, isize doc_len) {
    ASSERT(da != NULL);
    ASSERT(da->node_count > 0);
    ASSERT(da->nodes[0].skip == da->node_count);
    return da_check_range(da, doc_len, 0, da->node_count, -1);
}

// Match a split-eligible pointer leaf (no children) against one or more
// consecutive same-type/level arena chunks starting at *ai, advancing *ai past
// all of them. A chunk run may be non-contiguous in document offset (Phase 3.5
// copy-registry translation), so chunks are identified purely by accumulating
// text_len until it reaches p->raw_text.len -- see parser.h's MmNode comment.
// *chunked is set (not cleared) when this leaf consumed more than one chunk.
static char g_da_parse[1 << 17]; // parse arena for the small cases below

// Parse `in` and check the document's structural invariants. doc_out (may be
// NULL) receives the result for tests that need extra assertions.
//
// There is no longer a second representation to diff against: the parser's
// working tree is private and the flat array IS the parse result, so these
// invariants plus the byte-equality of rendered output are what pin it down.
static int da_check(const char *in, MmDoc **doc_out) {
    String input = str_from_cstr(in);
    MmDoc *doc = mm_parse(input, g_da_parse, (isize)sizeof g_da_parse, MM_DIALECT_MARKDOWN);
    if (!doc) {
        eprint(S("da_check: parse failed for [")); eprint_cstr(in); eprint(S("]\n"));
        return 1;
    }
    if (check_arena_invariants(doc, input.len)) return 1;
    if (!skip_check(doc, 0)) {
        eprint(S("da_check: malformed skip for [")); eprint_cstr(in); eprint(S("]\n"));
        return 1;
    }
    if (doc_out) *doc_out = doc;
    return 0;
}

TEST(da_simple_doc) { // heading, emphasis/strong/code span, tight+loose lists
    // (ordered+unordered), blockquote, fenced code, thematic break.
    return da_check(
        "# Heading\n"
        "\n"
        "A para with *em* and **strong** and `code span`.\n"
        "\n"
        "- a\n"
        "- b\n"
        "\n"
        "sep\n"
        "\n"
        "- c\n"
        "\n"
        "- d\n"
        "\n"
        "sep2\n"
        "\n"
        "1. x\n"
        "2. y\n"
        "\n"
        "sep3\n"
        "\n"
        "1. p\n"
        "\n"
        "2. q\n"
        "\n"
        "> quoted text\n"
        "\n"
        "```\n"
        "fenced code\n"
        "```\n"
        "\n"
        "---\n",
        NULL);
}

TEST(da_links) { // inline w/ and w/o title, image, full/collapsed/shortcut refs, autolinks
    return da_check(
        "[a](/u)\n"
        "\n"
        "[b](/u \"t\")\n"
        "\n"
        "![alt](/img.png \"it\")\n"
        "\n"
        "[full][1]\n"
        "\n"
        "[coll][]\n"
        "\n"
        "[short]\n"
        "\n"
        "[1]: /one\n"
        "[coll]: /coll\n"
        "[short]: /short\n"
        "\n"
        "<a@b.c>\n"
        "\n"
        "<http://x.y/>\n",
        NULL);
}

// One past a LINK / IMAGE / MM_REF_DEF's leading run of url/title/label children,
// i.e. where its *content* children (link text, image alt) begin.
//
// This lives here rather than in render.c because no renderer needs it: they all
// read the url through node_link, which hands back the same boundary in
// content_out for free. See the note there for why the generic child walk does
// not skip the field run itself.
static isize link_fields_end(const MmDoc *da, isize i) {
    isize j = i + 1, end = da->nodes[i].skip;
    for (; j < end; j = da->nodes[j].skip) {
        u8 t = da->nodes[j].type;
        if (t != MM_NODE_URL && t != MM_NODE_TITLE && t != MM_NODE_LABEL) break;
    }
    return j;
}

// Blockquote, multi-line paragraph, a link whose "](" completion lands on the
// next line: inline_zero_copy_ok forces the joined-copy path, so the resolver's
// byte store is the copy rather than the document. The parser translates each
// emitted string back through the segment map at emit time, so the link's text
// arrives as two TEXT chunks -- one per source line -- and every chunk is a
// verbatim document slice with no sentinel anywhere.
TEST(da_custom_block) { // block form: content in chunk children, like a code
    // block -- the node itself carries no slice
    MmDoc *da;
    if (da_check("{\nx\ny\n}", &da)) return 1;

    isize cn = -1;
    for (isize i = 0; i < da->node_count; i += 1) {
        if (da->nodes[i].type == MM_NODE_CUSTOM) { ASSERT(cn < 0); cn = i; }
    }
    ASSERT(cn >= 0);
    ASSERT(da->nodes[cn].skip > cn + 1);
    ASSERT(mm_node_payload(&da->nodes[cn]).len == 0);
    isize nchunk = 0;
    for (isize j = cn + 1; j < da->nodes[cn].skip; j = da->nodes[j].skip) {
        ASSERT(da->nodes[j].type == MM_NODE_TEXT);
        nchunk += 1;
    }
    ASSERT(nchunk == 2);   // "x\n" and "y\n"
    return 0;
}

TEST(da_custom_span) { // raw slice overlaps parsed children
    MmDoc *da;
    const char *in = "a {b c} d";
    if (da_check(in, &da)) return 1;

    isize cn = -1;
    for (isize i = 0; i < da->node_count; i += 1) {
        if (da->nodes[i].type == MM_NODE_BRACE_SPAN) { ASSERT(cn < 0); cn = i; }
    }
    ASSERT(cn >= 0);
    ASSERT(da->nodes[cn].skip == cn + 2);
    ASSERT(da->nodes[cn + 1].type == MM_NODE_TEXT);
    ASSERT(str_eq(node_text(da, cn + 1), S("b c")));
    // Exactly the bytes between the braces -- "a {" is 3 long, "b c" is 3.
    ASSERT(da->nodes[cn].text_off == 3);
    ASSERT(da->nodes[cn].text_len == 3);
    ASSERT(str_eq(node_text(da, cn), S("b c")));
    return 0;
}

static u32 gen_next(u32 *seed);
static void gen_put(u8 *text, isize *len, String s);
#define WIKI(target, text) "<a class=\"wikilink\" href=\"" target "\">" text "</a>"
#define EMBED(target, text) "<a class=\"wikilink embed\" href=\"" target "\">" text "</a>"
TEST(wikilinks) { // the same in both dialects unless a second result is given
    static const struct { const char *in, *want, *cm; } cases[] = {
        {"[[Note]]s ![[a.png]]", "<p>" WIKI("Note", "Note") "s " EMBED("a.png", "a.png") "</p>", 0},
        {"[[n|one *two* \\* &amp;]]", "<p>" WIKI("n", "one <em>two</em> * &amp;") "</p>", 0},
        {"[[a *b* &amp; \\*]]", "<p>" WIKI("a%20%2Ab%2A%20%26amp%3B%20%5C%2A", "a *b* &amp;amp; \\*") "</p>", 0},
        // A target is required; without display text it stands in.
        {"[[n|]] [[|x]] [[]] [[ ]] [[ |x]]", "<p>" WIKI("n", "n") " [[|x]] [[]] [[ ]] [[ |x]]</p>", 0},
        // Ends at the first `]]`, on one line.
        {"[[1, 2], [3]] [[a]]]", "<p>" WIKI("1%2C%202%5D%2C%20%5B3", "1, 2], [3") " " WIKI("a", "a") "]</p>", 0},
        {"[[a\nb]]", "<p>[[a\nb]]</p>", 0},
        // Escaped openers
        {"\\[[a]] \\![[a]] !\\[[a]]", "<p>[[a]] !" WIKI("a", "a") " ![[a]]</p>", 0},
        // Over emphasis and links; leftmost against code spans and tags
        {"*one [[two* three]]", "<p>*one " WIKI("two%2A%20three", "two* three") "</p>", 0},
        {"`[[a` b]] [[a ` b]] `x`", "<p><code>[[a</code> b]] " WIKI("a%20%60%20b", "a ` b") " <code>x</code></p>", 0},
        {"[[a <b]] *c* d>", "<p>" WIKI("a%20%3Cb", "a &lt;b") " <em>c</em> d&gt;</p>", 0},
        {"[a [[b]] c](/u) [d `[[e]]`](/u)", "<p>[a " WIKI("b", "b") " c](/u) <a href=\"/u\">d <code>[[e]]</code></a></p>", 0},
        {"[[a|b [c](/u)]]", "<p>" WIKI("a", "b [c](/u)") "</p>", 0},
        {"![a [[b|*c*]] [[d|]]](/u)", "<p><img src=\"/u\" alt=\"a [[b|*c*]] [[d|]]\" /></p>",
         "<p><img src=\"/u\" alt=\"a c d\" /></p>"},
        {"[x][[a]] [x] [[a]] [[a]](/u)\n\n[x]: /x\n[a]: /a", "<p><a href=\"/x\">x</a>" WIKI("a", "a") " <a href=\"/x\">x</a> "
         WIKI("a", "a") " " WIKI("a", "a") "(/u)</p>", 0},
        {"[a](/u \"[[x]]\")", "<p><a href=\"/u\" title=\"[[x]]\">a</a></p>", 0},
        {"[[a]]: b", "<p>" WIKI("a", "a") ": b</p>", 0},
        // Always a relative reference
        {"[[//h/a?b:c#d%20|x]]", "<p>" WIKI("/%2Fh/a%3Fb%3Ac#d%2520", "x") "</p>", 0},
        {"[[javascript:x]] [[\xc3\xa9\"|x]]", "<p>" WIKI("javascript%3Ax", "javascript:x") " " WIKI("%C3%A9%22", "x") "</p>", 0},
        // In a cell the pipe is escaped; an escaped pipe names no target.
        {"[[a\\|b\\|c]] | [[d|e]]\n-|-|-", "<table>\n<thead>\n<tr>\n<th>" WIKI("a", "b|c") "</th>\n<th>[[d</th>\n<th>e]]</th>\n"
         "</tr>\n</thead>\n</table>", 0},
        {"[[\\|e]] | [[g\\|]]\n-|-", "<table>\n<thead>\n<tr>\n<th>[[|e]]</th>\n<th>" WIKI("g", "g") "</th>\n</tr>\n</thead>\n</table>", 0},
        // Joined text: a link crossing a stripped prefix
        {"> [a\n> b](/u) [[c|*d*]]", "<blockquote>\n  <p><a href=\"/u\">a\nb</a> " WIKI("c", "<em>d</em>") "</p>\n</blockquote>", 0},
    };
    char out[2048];
    for (isize k = 0; k < countof(cases); k += 1) {
        String in = str_from_cstr(cases[k].in);
        for (MmParseMode d = MM_PARSE_MARKDOWN; d <= MM_PARSE_COMMONMARK; d++) {
            MmDoc *doc = mm_parse(in, g_da_parse, sizeof g_da_parse, d | MM_PARSE_WIKILINK);
            if (check_arena_invariants(doc, in.len)) return 1;
            isize n = mm_render_html(doc, out, sizeof out, MM_HTML_FRAGMENT);
            ASSERT(n >= 0);
            String want = str_from_cstr(d && cases[k].cm ? cases[k].cm : cases[k].want);
            if (!str_eq((String){(u8 *)out, n}, want)) {
                eprint(S("wikilinks: want ")); eprint(want);
                eprint(S("\n           got  ")); eprint((String){(u8 *)out, n}); eprint(S("\n"));
                return 1;
            }
            doc = mm_parse(in, g_da_parse, sizeof g_da_parse, d);
            for (isize i = 0; i < doc->node_count; i += 1) ASSERT(ND(doc, i).type != MM_NODE_WIKILINK);
        }
    }
    // The raw interior, including table syntax
    MmDoc *doc = mm_parse(S("a ![[b\\|c]] | d\n-|-"), g_da_parse, sizeof g_da_parse, MM_PARSE_WIKILINK);
    ASSERT(doc && ND(doc, 5).type == MM_NODE_WIKILINK && ND(doc, 5).level == 1);
    ASSERT(str_eq(node_text(doc, 5), S("b\\|c")) && str_eq(node_text(doc, 6), S("b")));
    return 0;
}

#define MATH(text) "<span class=\"math inline\">" text "</span>"
#define DISPLAY(text) "<span class=\"math display\">" text "</span>"
TEST(math) { // the same in both dialects unless a second result is given
    static const struct { const char *in, *want, *cm; } cases[] = {
        {"a$x_1 * y_2$b $$ \\frac{a}{b} < c\\\\ $$ d", "<p>a" MATH("x_1 * y_2") "b " DISPLAY(" \\frac{a}{b} &lt; c\\\\ ") " d</p>", 0},
        // The next dollar decides; no blank inside, no digit after.
        {"$5 and $10 is $x$, $a$5, $ a$ $a $", "<p>$5 and $10 is " MATH("x") ", $a$5, $ a$ $a $</p>", 0},
        {"$HOME/$PATH $$x$$5", "<p>" MATH("HOME/") "PATH " DISPLAY("x") "5</p>", 0},
        {"$$x$ y", "<p>$$x$ y</p>", 0}, {"$$$$ $$ $$", "<p>$$$$ $$ $$</p>", 0},
        {"$a$$b$ $$a$$$b$ $$$x$$$", "<p>" MATH("a") MATH("b") " " DISPLAY("a") MATH("b") " " DISPLAY("$x") "$</p>", 0},
        {"[`$x`a$x$$]$](u)", "<p><a href=\"u\"><code>$x</code>a" MATH("x") MATH("]") "</a></p>", 0},
        {"[[x$a]]b$x$$y$", "<p>" WIKI("x%24a", "x$a") "b" MATH("x") MATH("y") "</p>", 0},
        {"[x](url$test)$x$$$y$$", "<p><a href=\"url$test\">x</a>" MATH("x") DISPLAY("y") "</p>", 0},
        // Escapes
        {"\\$a$ $a\\$b$ \\$$x$ $a\\\\$", "<p>$a$ " MATH("a\\$b") " $" MATH("x") " " MATH("a\\\\") "</p>", 0},
        {"[a](/u\\$b)", "<p><a href=\"/u$b\">a</a></p>", 0},
        // Over emphasis and links; leftmost against code, tags and wikilinks
        {"*a $b* c$", "<p>*a " MATH("b* c") "</p>", 0},
        {"$a `b$ c` `d $e` f$", "<p>" MATH("a `b") " c<code> </code>d " MATH("e` f") "</p>", 0},
        {"$<b$ *q* c>", "<p>" MATH("&lt;b") " <em>q</em> c&gt;</p>", 0},
        {"[a $]$](/u) [b $[c](/v)$](/u) [d](/u$x) [e](/u$y)", "<p><a href=\"/u\">a " MATH("]") "</a> <a href=\"/u\">b " MATH("[c](/v)")
         "</a> <a href=\"/u$x\">d</a> <a href=\"/u$y\">e</a></p>", 0},
        {"$a [[b$ c]] [[d $e]] f$", "<p>" MATH("a [[b") " c]] " WIKI("d%20%24e", "d $e") " f$</p>", 0},
        {"![a $b$](/u)", "<p><img src=\"/u\" alt=\"a $b$\" /></p>", "<p><img src=\"/u\" alt=\"a b\" /></p>"},
        // Across lines and container prefixes, never a blank line
        {"$\na % b\nc$ $$\nd\n$$", "<p>" MATH("\na % b\nc") " " DISPLAY("\nd\n") "</p>", 0},
        {"> $a\n> b$ $c", "<blockquote>\n  <p>" MATH("a\nb") " $c</p>\n</blockquote>", 0},
        {"x $$a\n\nb$$", "<p>x $$a</p>\n\n<p>b$$</p>", 0},
        // Table syntax stays in the source.
        {"$a\\|b$ | $c|d$\n-|-|-", "<table>\n<thead>\n<tr>\n<th>" MATH("a\\|b") "</th>\n<th>$c</th>\n<th>d$</th>\n</tr>\n</thead>\n</table>", 0},
    };
    char out[2048];
    for (isize k = 0; k < countof(cases); k += 1) {
        String in = str_from_cstr(cases[k].in);
        for (MmParseMode d = MM_PARSE_MARKDOWN; d <= MM_PARSE_COMMONMARK; d++) {
            MmDoc *doc = mm_parse(in, g_da_parse, sizeof g_da_parse, d | MM_PARSE_MATH | MM_PARSE_WIKILINK);
            if (check_arena_invariants(doc, in.len)) return 1;
            isize n = mm_render_html(doc, out, sizeof out, MM_HTML_FRAGMENT);
            ASSERT(n >= 0);
            String want = str_from_cstr(d && cases[k].cm ? cases[k].cm : cases[k].want);
            if (!str_eq((String){(u8 *)out, n}, want)) {
                eprint(S("math: want ")); eprint(want);
                eprint(S("\n      got  ")); eprint((String){(u8 *)out, n}); eprint(S("\n"));
                return 1;
            }
            doc = mm_parse(in, g_da_parse, sizeof g_da_parse, d);
            for (isize i = 0; i < doc->node_count; i += 1) ASSERT(ND(doc, i).type != MM_NODE_MATH);
        }
    }
    // Blocks: the next `$$` decides, and has to end its line in the same container.
#define BLOCK(text) "<div class=\"math display\">" text "</div>"
    static const struct { const char *in, *want; } blocks[] = {
        {"$$\na < b\n- c\n\n===\n    d\n$$\ntext", BLOCK("a &lt; b\n- c\n\n===\n    d") "\n\n<p>text</p>"},
        {"$$ a\nb $$ ", BLOCK(" a\nb ")}, {"$$ x $$", BLOCK(" x ")}, {"$$\n$$", BLOCK("")}, {"$$\n\\$$\n$\n$$", BLOCK("\\$$\n$")},
        {"   $$\n   a\n     b\n    $$", BLOCK("a\n  b")}, {"    $$\n    a\n", "<pre><code>$$\na\n</code></pre>"},
        // Into a paragraph, but not when `$$` is open there or `$$x$$` is on one line
        {"text\n$$\n- a\n$$\ntext", "<p>text</p>\n\n" BLOCK("- a") "\n\n<p>text</p>"},
        {"$a$$b$ `x` $5\n$$\na\n$$", "<p>" MATH("a") MATH("b") " <code>x</code> $5</p>\n\n" BLOCK("a")},
        {"text\n$$x$$\ntext", "<p>text\n" DISPLAY("x") "\ntext</p>"},
        {"text $$\na\n$$", "<p>text " DISPLAY("\na\n") "</p>"},
        {"`$$`\n$$\na\n$$", "<p><code>$$</code></p>\n\n" BLOCK("a")},
        {"[x](u$$v)\n$$\na\n$$", "<p><a href=\"u$$v\">x</a></p>\n\n" BLOCK("a")},
        {"a <b title=\"$$\">x</b>\n$$\na\n$$", "<p>a <b title=\"$$\">x</b></p>\n\n" BLOCK("a")},
        {"`$$` $$x\n$$\n$$\ny\n$$", "<p><code>$$</code> " DISPLAY("x\n") "</p>\n\n" BLOCK("y")},
        {"$$a\\$$b$$", BLOCK("a\\$$b")}, {"$$a\\\\$$", BLOCK("a\\\\")},
        // Prose after the closer, or none: a paragraph
        {"> $$ a\n> ===", "<blockquote>\n  <h1>$$ a</h1>\n</blockquote>"},
        {"$$a$$ and $$b$$", "<p>" DISPLAY("a") " and " DISPLAY("b") "</p>"},
        {"$$\na\n$$ b\n\n$$\nc\n$$", "<p>" DISPLAY("\na\n") " b</p>\n\n" BLOCK("c")},
        {"$$\na\n\nb", "<p>$$\na</p>\n\n<p>b</p>"}, {"\\$$\n\na\n$$", "<p>$$</p>\n\n<p>a\n$$</p>"},
        // Containers
        {"> $$\n> a\n>\n> b\n> $$", "<blockquote>\n  " BLOCK("a\n\nb") "\n</blockquote>"},
        {"> $$\n> a\n\n$$", "<blockquote>\n  <p>$$\na</p>\n</blockquote>\n\n<p>$$</p>"},
        {"> $$\na\n$$", "<blockquote>\n  <p>" DISPLAY("\na\n") "</p>\n</blockquote>"},
        {"> text\n$$\na\n$$", "<blockquote>\n  <p>text</p>\n</blockquote>\n\n" BLOCK("a")},
        {"-   $$\n    a\n\n      b\n    $$\n- c", "<ul>\n  <li>\n    " BLOCK("a\n\n  b") "\n  </li>\n  <li>c</li>\n</ul>"},
        {"a|b\n-|-\n$$c|d\n$$", "<table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n</table>\n\n" BLOCK("c|d")},
    };
    static char lines[2048], cm[2048];
    for (isize k = 0; k < countof(blocks); k += 1) {
        String in = str_from_cstr(blocks[k].in);
        MmDoc *doc = mm_parse(in, g_da_parse, sizeof g_da_parse, MM_PARSE_MATH);
        if (check_arena_invariants(doc, in.len)) return 1;
        isize n = mm_render_html(doc, out, sizeof out, MM_HTML_FRAGMENT);
        if (n < 0 || !str_eq((String){(u8 *)out, n}, str_from_cstr(blocks[k].want))) {
            eprint(S("math block: want ")); eprint(str_from_cstr(blocks[k].want));
            eprint(S("\n            got  ")); eprint((String){(u8 *)out, n > 0 ? n : 0}); eprint(S("\n"));
            return 1;
        }
        // Both dialects agree on the tree, and CRLF changes no content.
        n = mm_ast_dump(doc, out, sizeof out);
        isize crlf = 0;
        for (isize i = 0; i < in.len; i += 1) {
            if (in.data[i] == '\n') lines[crlf++] = '\r';
            lines[crlf++] = (char)in.data[i];
        }
        doc = mm_parse((String){(u8 *)lines, crlf}, g_da_parse, sizeof g_da_parse, MM_PARSE_MATH | MM_PARSE_COMMONMARK);
        if (check_arena_invariants(doc, crlf)) return 1;
        isize m = mm_ast_dump(doc, cm, sizeof cm);
        ASSERT(str_eq((String){(u8 *)out, n}, (String){(u8 *)cm, m}));
    }
    for (MmParseMode d = MM_PARSE_MARKDOWN; d <= MM_PARSE_COMMONMARK; d++) {
        MmDoc *doc = mm_parse(S("[[a$$b]]\n$$\nx\n$$"), g_da_parse, sizeof g_da_parse,
                              d | MM_PARSE_WIKILINK | MM_PARSE_MATH);
        isize n = mm_render_html(doc, out, sizeof out, MM_HTML_FRAGMENT);
        ASSERT(n > 0 && str_eq((String){(u8 *)out, n}, S("<p>" WIKI("a%24%24b", "a$$b") "</p>\n\n" BLOCK("x"))));
    }
    MmDoc *tab = mm_parse(S("  $$\n\tx\n  $$"), g_da_parse, sizeof g_da_parse, MM_PARSE_COMMONMARK | MM_PARSE_MATH);
    isize tab_len = mm_render_fmt(tab, out, sizeof out);
    ASSERT(tab_len > 0 && str_eq((String){(u8 *)out, tab_len}, S("$$\n  x\n$$\n")));
    MmDoc *heading = mm_parse(S("$\nx\n$\n==="), g_da_parse, sizeof g_da_parse, MM_PARSE_COMMONMARK | MM_PARSE_MATH);
    isize formatted = mm_render_fmt(heading, out, sizeof out);
    ASSERT(formatted > 0 && str_eq((String){(u8 *)out, formatted}, S("# $x$\n")));
    // A dollar is escaped only for the flag that needs it.
    static const struct { MmParseMode mode; const char *want; } escapes[] = {{0, "a $ *b*\n"}, {MM_PARSE_MATH, "a \\$ *b*\n"}};
    for (int k = 0; k < 2; k += 1) {
        isize n = mm_render_fmt(mm_parse(S("a $ _b_"), g_da_parse, sizeof g_da_parse, escapes[k].mode), out, sizeof out);
        ASSERT(n > 0 && str_eq((String){(u8 *)out, n}, str_from_cstr(escapes[k].want)));
    }
    return 0;
}

TEST(app_syntax_modes) {
    static const char *cases[] = {
        "[[Note|*alias*]] ![[image.png]] $x_1$ and $$y$$\n\n$$\na\n\n- b\n$$\n",
        "| [[target\\|alias]] | $a\\|b$ |\n| --- | --- |\n| ![[x]] | `$x$` |\n",
        "> $a\n> b$ and [[x]]\n\n- $$\n  x\n  $$\n",
        "\\$5 and $10, `[[a]]` [[b|$c$]] $[[d]]$ and [[unclosed\n",
        "```js\n[[x]] $y$\n```\n\n$$\nunclosed\n",
    };
    static char out[8192], again[8192], before[8192], after[8192];
    for (MmParseMode mode = 0; mode < 16; ++mode) {
        for (isize k = 0; k < countof(cases); ++k) {
            String in = str_from_cstr(cases[k]);
            MmDoc *doc = mm_parse(in, g_da_parse, sizeof g_da_parse, mode);
            if (check_arena_invariants(doc, in.len)) return 1;
            ASSERT(skip_check(doc, 0));
            b32 seen[MM_NODE_TYPE_MAX + 1] = {0};
            for (isize i = 0; i < doc->node_count; ++i) seen[ND(doc, i).type] = 1;
            if (k == 0) {
                ASSERT(seen[MM_NODE_WIKILINK] == !!(mode & MM_PARSE_WIKILINK));
                ASSERT(seen[MM_NODE_MATH] == !!(mode & MM_PARSE_MATH));
                ASSERT(seen[MM_NODE_MATH_BLOCK] == !!(mode & MM_PARSE_MATH));
            }
            if (k == 1) ASSERT(seen[MM_NODE_TABLE] == !(mode & MM_PARSE_NO_TABLE));
            isize n = mm_render_fmt(doc, out, sizeof out);
            isize a = mm_ast_dump(doc, before, sizeof before);
            ASSERT(n > 0 && a > 0);
            if (k == 4 && (mode & MM_PARSE_COMMONMARK)) {
                String prefix = S("    [[x]] $y$\n");
                ASSERT(n >= prefix.len && str_eq((String){(u8 *)out, prefix.len}, prefix));
            }
            // CommonMark conversion emits Markdown, retaining the extension flags.
            doc = mm_parse((String){(u8 *)out, n}, g_da_parse, sizeof g_da_parse,
                           mode & ~(MmParseMode)MM_PARSE_COMMONMARK);
            if (check_arena_invariants(doc, n)) return 1;
            if (!(mode & MM_PARSE_COMMONMARK)) {
                isize b = mm_ast_dump(doc, after, sizeof after);
                ASSERT(b > 0 && str_eq((String){(u8 *)before, a}, (String){(u8 *)after, b}));
            }
            isize m = mm_render_fmt(doc, again, sizeof again);
            ASSERT(m == n && str_eq((String){(u8 *)out, n}, (String){(u8 *)again, m}));
        }
    }
    return 0;
}

// Overlapping openers, code, tags and links in every mode, down to small arenas.
TEST(app_syntax_random_documents) {
    static const char *parts[] = {"[[", "]]", "[", "]", "![[", "|", "\\", "`", "*", "**", "_", "<b ", ">", "<!--", "-->", "{", "}",
                                  "\n", "\n> ", " ", "a", "b", "](/u)", "][", "\n|-|-|\n", "&amp;", "<http://a", "!", "\n\n",
                                  "$", "$", "$$", "$x$", "5", "# ", "\n$$\n", "\n$$", "\n- ", "\n  "};
    static char html[1 << 14];
    u32 seed = 0x5171u;
    for (int sample = 0; sample < 60000; sample += 1) {
        u8 text[256];
        isize len = 0;
        for (int i = 0, n = 2 + (int)((gen_next(&seed) >> 8) % 20); i < n; i += 1)
            gen_put(text, &len, str_from_cstr(parts[(gen_next(&seed) >> 8) % (u32)countof(parts)]));
        MmParseMode mode = (MmParseMode)(sample & 15);
        MmDoc *doc = mm_parse((String){text, len}, g_da_parse, sizeof g_da_parse, mode);
        if (check_arena_invariants(doc, len) || mm_render_html(doc, html, sizeof html, MM_HTML_FRAGMENT) < 0) {
            eprint(S("app syntax: failed for [")); eprint((String){text, len}); eprint(S("]\n"));
            return 1;
        }
        isize size = 512 + (isize)((gen_next(&seed) >> 8) % 8192);
        doc = mm_parse((String){text, len}, g_da_parse, size, mode);
        if (doc && check_arena_invariants(doc, len)) return 1;
    }
    return 0;
}

// Quadratic work would take minutes here.
TEST(app_syntax_linear_time) {
    static const char *parts[] = {"[[", "![[", "[[a", "[[ ", "[[a]", "[a [[b]] ", "[ `[[a]]` ", "[[a|", "[a][[b]]", "[[a|b]]", "[[<b ", "{[[a]] ",
                                  "$", "$a", "$a ", "$$a", "$$ $", "\\$$", "$a\n", "[$a$ ", "$[[a]]", "`$a$", "$<b ", "{$a$", "$$$a$ ", "$a$5",
                                  "$$\n", "$$ a\n", "a\n$$ b\n", "> $$\n", "> $$ a\n>\n", "- $$ a\n\n  ", "> a\n$$ b\n", "$5\n$$ a $\n", "> > $$ a\n",
                                  "\\\n$$\n", "a|b\n-|-\n$$ a|b\n", "a `b` $$\nx\n$$\n",
                                  "a <!-- ", "a <![CDATA[", "a <?", "a <!D ", "[a](b", "[a](<b"};
    isize cap = 1 << 19, arena = 256 << 20;
    u8 *text = os_alloc(cap + 64);
    void *mem = os_alloc(arena);
    ASSERT(text && mem);
    for (isize k = 0; k < countof(parts); k += 1) {
        for (int close = 0; close < 3; close += 1) {
            String part = str_from_cstr(parts[k]);
            isize len = 0;
            while (len + part.len <= cap) { mem_copy(text + len, part.data, part.len); len += part.len; }
            if (close == 1) { text[len++] = ']'; text[len++] = ']'; }
            if (close == 2) for (isize i = len / 2; i < len; i += 1) text[i] = ']';
            for (MmParseMode d = 0; d <= 1; d += 1)
                ASSERT(mm_parse((String){text, len}, mem, arena, d | MM_PARSE_WIKILINK | MM_PARSE_MATH));
        }
    }
    // Exercise both bracket probes without the wikilink scanner.
    static const char *core[] = {"[[\\``", "[[\\`", "[\\`", "> - [[\n", "]( ![", "[a](b( ",
                                 "- [\n", ")[a](b(", "[a](b)[a](b"};
    for (isize k = 0; k < countof(core); k++) {
        String part = str_from_cstr(core[k]);
        isize len = 0;
        while (len + part.len <= cap) { mem_copy(text + len, part.data, part.len); len += part.len; }
        for (MmParseMode d = 0; d <= 1; d++) {
            ASSERT(mm_parse((String){text, len}, mem, arena, d));
            text[len] = ')';
            ASSERT(mm_parse((String){text, len + 1}, mem, arena, d));
        }
    }
    // Stay within the brace span limit so the inner probe runs too.
    static const struct { const char *prefix, *part, *middle; int close; } braces[] = {
        {"", "[", "}", 0}, {"", "a [b ", "}", 0}, {"", "[", "}", 1},
        {"", "[", "{a}", 1}, {"", "[", "{a}", 0}, {"{", "[", "}", 0}, {"{", "[", "}", 1},
    };
    for (isize k = 0; k < countof(braces); k++) {
        String part = str_from_cstr(braces[k].part);
        isize len = 0;
        gen_put(text, &len, str_from_cstr(braces[k].prefix));
        for (int j = 0; j < BRACE_SPAN_MAX; j++) gen_put(text, &len, part);
        gen_put(text, &len, str_from_cstr(braces[k].middle));
        if (braces[k].close) for (int j = 0; j < BRACE_SPAN_MAX; j++) text[len++] = ']';
        alarm(1);
        MmDoc *doc = mm_parse((String){text, len}, mem, arena, MM_PARSE_MARKDOWN);
        alarm(0);
        ASSERT(doc);
    }
    os_free(text, cap + 64); os_free(mem, arena);
    return 0;
}

TEST(destination_after_long_miss) {
    // The failed outer destination contains valid links at different depths.
    u8 text[512];
    String prefix = S("[outer](("), suffix = S("[a](u(v))[b](x\\(y)[c](z \"(\")[d](<p>)");
    mem_copy(text, prefix.data, prefix.len);
    for (isize i = prefix.len; i < 320; i++) text[i] = 'x';
    mem_copy(text + 320, suffix.data, suffix.len);
    for (MmParseMode d = 0; d <= 1; d++) {
        MmDoc *doc = mm_parse((String){text, 320 + suffix.len}, g_da_parse, sizeof g_da_parse, d);
        ASSERT(doc);
        int urls = 0;
        for (isize i = 0; i < doc->node_count; i++)
            if (doc->nodes[i].type == MM_NODE_URL) urls++;
        ASSERT(urls == 4);
    }
    return 0;
}

TEST(nested_image_scratch) {
    enum { depth = 16384, len = depth * 6 + 1, size = 128 * len };
    u8 *text = os_alloc(len);
    void *mem = os_alloc(size);
    ASSERT(text && mem);
    for (int i = 0; i < depth; i++) {
        mem_copy(text + 2 * i, "![", 2);
        mem_copy(text + 2 * depth + 1 + 4 * i, "](u)", 4);
    }
    text[2 * depth] = 'x';
    MmDoc *doc = mm_parse((String){text, len}, mem, size, MM_PARSE_COMMONMARK);
    ASSERT(doc && !check_arena_invariants(doc, len));
    ASSERT(doc->node_count > 2 && doc->nodes[2].type == MM_NODE_IMAGE);
    os_free(text, len);
    os_free(mem, size);
    return 0;
}

TEST(da_rich_brace_prefixes) {
    const char *cases[] = {
        "hello {my **dudes** and} buy",
        "{a {**b**} c} {}",
        "{a \\} `}` &amp; {nested} b}",
        "{<span title=\"}\">hello</span>}",
        "{[hello](/u/{id} \"}\")}",
        "[hello {my **dudes**}](/u)",
        "{[hello {**world**}](/u)}",
        "> [a\n> b](/u) {**world**} {} tail",
    };
    char input[256];
    for (isize k = 0; k < countof(cases); k += 1) {
        isize len = str_from_cstr(cases[k]).len;
        int multiline = str_find_char(str_from_cstr(cases[k]), '\n') >= 0;
        for (isize n = 0; n <= len; n += 1) {
            mem_copy(input, cases[k], n);
            input[n] = 0;
            MmDoc *da;
            if (da_check(input, &da)) return 1;
            // Incomplete multiline reference fields have a pre-existing
            // formatter limitation; still check every copied-path source range.
            if ((!multiline || str_find_char(str_from_cstr(input), ')') >= 0) && check_roundtrip(input)) return 1;
        }
        if (check_roundtrip(cases[k])) return 1;
    }
    return 0;
}

TEST(da_copy_path_seam_link) {
    MmDoc *da;
    if (da_check("> before [a\n> b](/u) after\n", &da)) return 1;

    isize link = -1;
    for (isize i = 0; i < da->node_count; i += 1) {
        if (da->nodes[i].type == MM_NODE_LINK) { ASSERT(link < 0); link = i; }
    }
    ASSERT(link >= 0);

    // The link text spans the seam, spelled as two chunks with MM_JOIN_NL on the
    // second. Assert the logical bytes rather than a chunk count, plus the part
    // that is the point of this test: each chunk resolves inside the document.
    // The walk starts past the url/title/label children, which lead.
    u8 got[32];
    isize n = 0;
    for (isize j = link_fields_end(da, link); j < da->nodes[link].skip; j = da->nodes[j].skip) {
        MmNode nd = da->nodes[j];
        ASSERT(nd.type == MM_NODE_TEXT);
        if (nd.level != MM_JOIN_NONE) {
            ASSERT(n < (isize)sizeof got);
            got[n++] = nd.level == MM_JOIN_SPACE ? (u8)' ' : (u8)'\n';
        }
        ASSERT((isize)nd.text_off + nd.text_len <= 26);
        ASSERT(n + nd.text_len <= (isize)sizeof got);
        for (isize k = 0; k < nd.text_len; k += 1) got[n++] = da->base[nd.text_off + k];
    }
    ASSERT(n == 3 && got[0] == 'a' && got[1] == '\n' && got[2] == 'b');
    return 0;
}

// Same shape, but the seam falls inside a code span. CommonMark renders the
// hard wrap as a single space; that space is carried by MM_JOIN_SPACE on the
// following chunk rather than by rewriting the bytes into a scratch buffer, so
// every chunk stays a verbatim slice of the document.
// Splitting at the seam also puts each chunk strictly inside one source line, so
// the paragraph's segment map takes each to exactly one document range.
TEST(da_code_span_seam_is_chunked) {
    MmDoc *da;
    if (da_check("> a `code\n> b` end\n", &da)) return 1;

    isize cs = -1;
    for (isize i = 0; i < da->node_count; i += 1) {
        if (da->nodes[i].type == MM_NODE_CODE_SPAN) { ASSERT(cs < 0); cs = i; }
    }
    ASSERT(cs >= 0);

    // Two chunks ("code" / "b"), the second joined by a space.
    isize nchunk = 0;
    for (isize j = cs + 1; j < da->nodes[cs].skip; j = da->nodes[j].skip) {
        ASSERT(da->nodes[j].type == MM_NODE_TEXT);
        ASSERT(da->nodes[j].level == (nchunk == 0 ? MM_JOIN_NONE : MM_JOIN_SPACE));
        nchunk += 1;
    }
    ASSERT(nchunk == 2);
    return 0;
}

// Code lines are content-only chunks, each after the first led by MM_JOIN_NL.
// The final line ending is implied, so a missing one at EOF changes nothing.
TEST(da_code_block_lines_are_content_only) {
    MmDoc *da;
    for (int eof_nl = 0; eof_nl < 2; eof_nl += 1) {
        if (da_check(eof_nl ? "    a\n\n    b\n" : "    a\n\n    b", &da)) return 1;
        ASSERT(da->node_count == 5 && da->nodes[1].type == MM_NODE_CODE_BLOCK);
        ASSERT(str_eq(node_text(da, 2), S("a")) && da->nodes[2].level == MM_JOIN_NONE);
        ASSERT(da->nodes[3].text_len == 0 && da->nodes[3].level == MM_JOIN_NL);
        ASSERT(str_eq(node_text(da, 4), S("b")) && da->nodes[4].level == MM_JOIN_NL);
    }
    return 0;
}

// No payload slice holds a line ending, whatever the input's line endings.
// Block syntax ranges are exempt: they cover physical lines.
TEST(payload_slices_hold_no_line_ending) {
    static char arena_buf[1 << 20];
    static u8 input[4096];
    static const char *cases[] = {
        "x <http://a\nb>\n", "x <a@b\nc>\n", "<!--open\n", "<!--open\n\n", "<div>\na\n</div>\n",
        "<style>\nx\n", "> <div>\n> b\n", "- <!--open\n  x\n", "x <span\n id=x>body</span>\n",
        "foo <!-- a --\ncomment -->\n", "[a](foo\nbar)\n", "[a](<foo\nbar>)\n", "[a](/u \"t\n2\")\n",
        "[x][a\nb]\n\n[a b]: /u\n", "[a]: /u\n \"t\n2\"\n\n[a]\n", "> [a](/u \"x\n> y\")\n",
        "```js\nx\n\ny\n```\n", "    a\n\n    b\n", "- a\n\n\t  code\n", "{\nraw\n}\n",
        "a  \nb\\\nc\n", "`a\nb`\n", "![a\nb](u)\n", "# h\n***\n- - -\n", "|a|b|\n|-|-|\n|x|y|\n",
        "a\n===\n", "x\n<b\n===\n>\n", "<!x\n\npara\n",
    };
    for (isize c = 0; c < (isize)countof(cases); c += 1) {
        String lf = str_from_cstr(cases[c]);
        for (int eol = 0; eol < 3; eol += 1) {
            isize n = 0;
            for (isize k = 0; k < lf.len; k += 1) {
                if (lf.data[k] != '\n' || eol == 0) { input[n++] = lf.data[k]; continue; }
                input[n++] = '\r';
                if (eol == 1) input[n++] = '\n';
            }
            for (int dialect = 0; dialect < 2; dialect += 1) {
                MmDoc *doc = mm_parse((String){input, n}, arena_buf, (isize)sizeof(arena_buf), (MmParseMode)dialect);
                ASSERT(doc != NULL);
                for (isize i = 0; i < doc->node_count; i += 1) {
                    MmSlice s = mm_node_payload(&doc->nodes[i]);
                    ASSERT((u64)s.off + s.len <= (u64)n);
                    for (u32 k = 0; k < s.len; k += 1) {
                        if (input[s.off + k] == '\n' || input[s.off + k] == '\r') {
                            eprint_cstr("line ending in payload: "); eprint(lf); eprint_cstr("\n");
                            ASSERT(0);
                        }
                    }
                }
            }
        }
    }
    return 0;
}

TEST(late_bare_cr) {
    static u8 arena[1 << 20], input[4200];
    for (isize pos = 4095; pos <= 4097; pos++) {
        for (isize i = 0; i < pos; i++) input[i] = 'x';
        input[pos] = '\r';
        input[pos + 1] = 'y';
        for (int dialect = 0; dialect < 2; dialect++) {
            MmDoc *doc = mm_parse((String){input, pos + 2}, arena, sizeof(arena), (MmParseMode)dialect);
            ASSERT(doc && doc->node_count == 4);
            ASSERT(doc->nodes[2].text_off == 0 && doc->nodes[2].text_len == (u32)pos);
            ASSERT(doc->nodes[3].text_off == (u32)pos + 1 && doc->nodes[3].level == MM_JOIN_NL);
            ASSERT(str_eq(node_text(doc, 3), S("y")));
        }
    }
    return 0;
}

TEST(da_empty_doc)   { return da_check("", NULL); }
TEST(da_refdef_only) { return da_check("[a]: /u\n", NULL); }

TEST(da_deep_nested_list) { // 6 levels
    return da_check(
        "- l1\n"
        "    - l2\n"
        "        - l3\n"
        "            - l4\n"
        "                - l5\n"
        "                    - l6\n",
        NULL);
}

// Fixtures: invariants + equivalence over every file in test/cases/*.md. Read
// relative to CWD (repo root; see build.sh) like the conformance harness above,
// into a heap buffer sized for these specific files -- SKIP (not FAIL) if a
// fixture is missing, same stance as run_conformance.
static int da_check_fixture(const char *path) {
    isize cap = 2 * 1024 * 1024;
    char *src = os_alloc(cap);
    if (!src) {
        eprint(S("da fixture: alloc failed for ")); eprint_cstr(path); eprint(S("\n"));
        return 1;
    }
    isize n = read_file(str_from_cstr(path), src, cap);
    if (n < 0) {
        eprint(S("da fixture: SKIP (not found): ")); eprint_cstr(path); eprint(S("\n"));
        os_free(src, cap);
        return 0;
    }
    String input = {(u8 *)src, n};
    isize arena_size = n * 128 + (1 << 20); // matches bench.c's parse-arena sizing
    void *arena_buf = os_alloc(arena_size);
    if (!arena_buf) {
        eprint_cstr("da fixture: parse-arena alloc failed\n");
        os_free(src, cap);
        return 1;
    }
    MmDoc *doc = mm_parse(input, arena_buf, arena_size, MM_DIALECT_MARKDOWN);
    if (!doc) {
        eprint(S("da fixture: parse failed for ")); eprint_cstr(path); eprint(S("\n"));
        os_free(arena_buf, arena_size);
        os_free(src, cap);
        return 1;
    }
    int rc = 0;
    if (check_arena_invariants(doc, input.len)) rc = 1;
    else if (!skip_check(doc, 0)) {
        eprint(S("da fixture: malformed skip for ")); eprint_cstr(path); eprint(S("\n"));
        rc = 1;
    }
    os_free(arena_buf, arena_size);
    os_free(src, cap);
    return rc;
}

TEST(da_fixture_mobydick)      { return da_check_fixture("test/cases/mobydick.md"); }
TEST(da_fixture_mobydick_hard) { return da_check_fixture("test/cases/mobydick-hard.md"); }

TEST(da_wide_text) {
    isize code_n = 150000; // fenced code block: 'x', newline every 80 cols
    isize para_n = 70000;  // one long single-line paragraph
    isize cap = code_n + para_n + 8192;
    char *buf = os_alloc(cap);
    ASSERT(buf != NULL);

    isize p = 0;
    buf[p++] = '`'; buf[p++] = '`'; buf[p++] = '`'; buf[p++] = '\n';
    isize col = 0;
    for (isize i = 0; i < code_n; i += 1) {
        buf[p++] = 'x';
        col += 1;
        if (col == 80) { buf[p++] = '\n'; col = 0; }
    }
    if (col != 0) buf[p++] = '\n';
    buf[p++] = '`'; buf[p++] = '`'; buf[p++] = '`'; buf[p++] = '\n';
    buf[p++] = '\n';
    for (isize i = 0; i < para_n; i += 1) buf[p++] = 'a';
    buf[p++] = '\n';

    String input = {(u8 *)buf, p};
    isize arena_size = p * 128 + (1 << 20);
    void *arena_buf = os_alloc(arena_size);
    ASSERT(arena_buf != NULL);
    MmDoc *doc = mm_parse(input, arena_buf, arena_size, MM_DIALECT_MARKDOWN);
    ASSERT(doc != NULL);
    ASSERT(check_arena_invariants(doc, input.len) == 0);
    ASSERT(skip_check(doc, 0));

    MmNode last = doc->nodes[doc->node_count - 1];
    ASSERT(last.type == MM_NODE_TEXT && last.text_len == (u32)para_n);

    os_free(arena_buf, arena_size);
    os_free(buf, cap);
    return 0;
}

TEST(da_long_link_fields) {
    static u8 arena_a[32 << 20], arena_b[32 << 20], expected[1 << 20];
    Buf source = buf_make(g_big_in, sizeof g_big_in);
    buf_write(&source, S("[x]("));
    isize url_start = source.len;
    buf_byte(&source, '/');
    for (isize i = 0; i < 70000; i += 1) buf_byte(&source, 'a');
    String url = {source.data + url_start, source.len - url_start};
    buf_write(&source, S(" \""));
    isize title_start = source.len;
    for (isize i = 0; i < 65535 - 1; i += 1) buf_byte(&source, 'b');
    buf_write(&source, S("\xF0\x9F\x98\x80"));
    String title = {source.data + title_start, source.len - title_start};
    buf_write(&source, S("\")"));
    ASSERT(!source.overflow);

    for (int dialect = MM_DIALECT_MARKDOWN; dialect <= MM_DIALECT_COMMONMARK; dialect += 1) {
        MmDoc *doc = mm_parse((String){source.data, source.len}, arena_a, sizeof arena_a, (MmParseMode)dialect);
        ASSERT(doc != NULL);
        ASSERT(check_arena_invariants(doc, source.len) == 0 && skip_check(doc, 0));
        isize link = 0;
        while (link < doc->node_count && ND(doc, link).type != MM_NODE_LINK) link += 1;
        ASSERT(link < doc->node_count);
        u8 *arena_end = doc->arena->end;
        isize content;
        LinkData fields = node_link(doc, link, &content);
        ASSERT(str_eq(fields.url, url) && str_eq(fields.title, title));
        ASSERT(fields.url.data == url.data && fields.title.data == title.data);
        ASSERT(doc->arena->end == arena_end); // contiguous fields need no copy
        ASSERT(str_eq(node_text(doc, content), S("x")));
        ASSERT(ND(doc, link + 1).type == MM_NODE_URL && ND(doc, link + 1).text_len == (u32)url.len);
        isize title_field = ND(doc, link + 1).skip;
        ASSERT(ND(doc, title_field).type == MM_NODE_TITLE && ND(doc, title_field).text_len == (u32)title.len);

        Buf want = buf_make(expected, sizeof expected);
        buf_write(&want, S("<p><a href=\"")); buf_write(&want, url);
        buf_write(&want, S("\" title=\"")); buf_write(&want, title);
        buf_write(&want, S("\">x</a></p>"));
        MmHtmlMode mode = dialect == MM_DIALECT_COMMONMARK
            ? MM_HTML_FRAGMENT | MM_HTML_COMMONMARK : MM_HTML_FRAGMENT;
        if (dialect == MM_DIALECT_COMMONMARK) buf_byte(&want, '\n');
        isize rendered = mm_render_html(doc, g_big_out, sizeof g_big_out, mode);
        ASSERT(!want.overflow && rendered == want.len);
        ASSERT(str_eq((String){(u8 *)g_big_out, rendered}, (String){want.data, want.len}));

        isize formatted = mm_render_fmt(doc, g_big_out, sizeof g_big_out);
        ASSERT(formatted > 0);
        MmDoc *again = mm_parse((String){(u8 *)g_big_out, formatted}, arena_b, sizeof arena_b, MM_DIALECT_MARKDOWN);
        ASSERT(again != NULL);
        link = 0;
        while (link < again->node_count && ND(again, link).type != MM_NODE_LINK) link += 1;
        ASSERT(link < again->node_count);
        fields = node_link(again, link, NULL);
        ASSERT(str_eq(fields.url, url) && str_eq(fields.title, title));
    }
    return 0;
}

TEST(image_alt_line_chunks_markdown) {
    // A literal description is inline text: one chunk per source line, the
    // line end carried as MM_JOIN_NL, never a newline inside a slice.
    MmDoc *doc = NULL;
    if (da_check("![a\nb](/u)\n", &doc)) return 1;
    isize image = 0;
    while (image < doc->node_count && doc->nodes[image].type != MM_NODE_IMAGE) image += 1;
    ASSERT(image < doc->node_count);
    isize j = doc->nodes[image + 1].skip; // past the URL field
    ASSERT(j + 2 == doc->nodes[image].skip);
    ASSERT(str_eq(node_text(doc, j), S("a")) && doc->nodes[j].level == MM_JOIN_NONE);
    ASSERT(str_eq(node_text(doc, j + 1), S("b")) && doc->nodes[j + 1].level == MM_JOIN_NL);
    if (da_check("![\n]\n", NULL)) return 1;
    return check_html("![a\nb](/u)", "<p><img src=\"/u\" alt=\"a\nb\" /></p>");
}

// Generated block-structure documents, from the block-planner experiment
// (experiment/block-refinement): containers, lazy lines, lists, HTML blocks,
// definitions and raw blocks, mixed line by line under fixed seeds. There they
// were diffed against a second parser; here each document, in both dialects,
// must parse in a large arena, keep the AST invariants, render, agree with any
// smaller arena that also succeeds, and format. A Markdown source must also
// keep its meaning and format stably (the CommonMark-to-Markdown conversion is
// lossy by design, so only its formatting is required).
//
// Known formatter failures are pinned by count and by a fingerprint of which
// documents fail, so a fix and a regression both show up here:
//   - lone \r, \v or \f content in items and quotes is dropped
//     (`- \r`); list looseness flips around quotes, empty items and
//     definition-like lines in items (`- >\n  t`, `- []:/`); a lazy line ending
//     a multi-line inline construct gets a prefix and changes block (`><a\n# >`,
//     `>[\n- ]`); a lazy `=` after a hard break becomes an underline
//     (`>d  \n=`).
enum { GEN_BIG = 16 << 20, GEN_SMALL = 65536, OUT_GEN = 1 << 20 };
enum { GEN_KNOWN_FORMAT = 1661 };
static const u32 GEN_KNOWN_FORMAT_FP = 1223616138u;

typedef struct {
    void *big, *small, *again;
    char *html, *html_small, *fmt, *fmt_again, *dump_a, *dump_b;
    isize docs, failed, format;
    u32 format_fp; // FNV-1a over the failing document numbers
    isize budget_step; // 0: doubling budgets; otherwise every step bytes
} GenRun;

static u32 gen_fp(u32 h, isize doc) { return (h ^ (u32)doc) * 16777619u; }

static void gen_report(GenRun *g, const char *what, String input, int cm) {
    g->failed += 1;
    if (g->failed > 5) return;
    eprint_cstr("generated document, "); eprint_cstr(cm ? "CommonMark" : "Markdown");
    eprint_cstr(": "); eprint_cstr(what); eprint_cstr(":\n"); eprint(input); eprint_cstr("\n");
}

static void gen_check_dialect(GenRun *g, String input, int cm) {
    MmParseMode dialect = cm ? MM_DIALECT_COMMONMARK : MM_DIALECT_MARKDOWN;
    MmHtmlMode mode = (MmHtmlMode)(MM_HTML_FRAGMENT | (cm ? MM_HTML_COMMONMARK : 0));
    MmDoc *doc = mm_parse(input, g->big, GEN_BIG, dialect);
    if (!doc) { gen_report(g, "parse failed", input, cm); return; }
    if (check_arena_invariants(doc, input.len) || !skip_check(doc, 0))
        gen_report(g, "AST invariants", input, cm);
    isize html = mm_render_html(doc, g->html, OUT_GEN, mode);
    if (html < 0) gen_report(g, "render failed", input, cm);
    // A smaller arena may fail outright, but a parse or render it completes
    // must agree with the large one.
    for (isize budget = g->budget_step ? g->budget_step : 128; budget <= GEN_SMALL;
         budget = g->budget_step ? budget + g->budget_step : budget * 2) {
        MmDoc *small = mm_parse(input, g->small, budget, dialect);
        if (!small) continue;
        if (!mm_ast_equal(doc, small)) { gen_report(g, "small-arena AST differs", input, cm); break; }
        isize n = mm_render_html(small, g->html_small, OUT_GEN, mode);
        if (n >= 0 && html >= 0 && !str_eq((String){(u8 *)g->html, html}, (String){(u8 *)g->html_small, n})) {
            gen_report(g, "small-arena HTML differs", input, cm);
            break;
        }
    }
    isize f1 = mm_render_fmt(doc, g->fmt, OUT_GEN);
    MmDoc *again = f1 < 0 ? NULL : mm_parse((String){(u8 *)g->fmt, f1}, g->again, GEN_BIG, MM_DIALECT_MARKDOWN);
    if (!again) { gen_report(g, "format failed", input, cm); return; }
    if (cm) return;
    isize na = mm_ast_dump(doc, g->dump_a, OUT_GEN), nb = mm_ast_dump(again, g->dump_b, OUT_GEN);
    isize f2 = mm_render_fmt(again, g->fmt_again, OUT_GEN);
    if (na < 0 || nb < 0 || !str_eq((String){(u8 *)g->dump_a, na}, (String){(u8 *)g->dump_b, nb}) ||
        f2 < 0 || !str_eq((String){(u8 *)g->fmt, f1}, (String){(u8 *)g->fmt_again, f2})) {
        g->format += 1;
        g->format_fp = gen_fp(g->format_fp, g->docs);
    }
}

static void gen_check(GenRun *g, String input) {
    gen_check_dialect(g, input, 0);
    gen_check_dialect(g, input, 1);
    g->docs += 1;
}

static void gen_cases(GenRun *g, const char **cases, isize n) {
    for (isize i = 0; i < n; i += 1) gen_check(g, str_from_cstr(cases[i]));
}

static u32 gen_next(u32 *seed) { return *seed = *seed * 1664525u + 1013904223u; }

static void gen_put(u8 *text, isize *len, String s) {
    mem_copy(text + *len, s.data, s.len);
    *len += s.len;
}

// `depth` container prefixes per line, each with 0-3 leading spaces and an
// optional space after '>'.
static void gen_quote_prefixes(u8 *text, isize *len, int depth, u32 *seed) {
    for (int q = 0; q < depth; q += 1) {
        gen_next(seed);
        int spaces = (int)((*seed >> 12) % 4);
        for (int p = 0; p < spaces; p += 1) text[(*len)++] = ' ';
        text[(*len)++] = '>';
        if (*seed & 1) text[(*len)++] = ' ';
    }
}

static void gen_quotes(GenRun *g) {
    static const char *cases[] = {
        "> text\n", "> a\n> b\n", "> a\n> b\n> ---\n", "> # head\n> para\n", ">     code\n",
        ">     code\n>\n>     more\n>\n", "> para\n>     continuation\n", "    code\n\n    more\n",
        "word\n    not code\n", "> > nested\n> > two\n>\n> outer\n", "> {\n> > literal\n>     indent\n> }\n",
        "{\n> literal\n}\n", "> <div>\n> text\n", "> [not-a-definition]\n> next\n",
        "> # head\nplain outside\n", ">     code\nplain outside\n", "> # head\n> ---\n",
        "> a\n> * * *\n", "> a\n> --x\n", "> a\n> # head\n> b\n", ">     > literal\n", "   > code\n",
        ">\tcode", "> >\tcode\n", ">     code\n>   \n>     more", "> word  \n> next\n", "> `a\n> b`\n",
        "> <a\n> href='x'>link</a>\n", ">\n", "> >\n", ">     \n", ">     # noheading\n",
        "> a\n>     # head\n", "> \r\n> word\n", "> word\n> \r\n> next\n", "> \v\n> word\n",
        "> \f\n> word\n", "> {\n> raw\noutside\n", "> > {\n> > raw\n> outer\n", "> > # h\n> outer\n",
        "word\n>     not a quote block\n", "> {\n>", "> {\n>\n", ">{\n>}", ">     x\n", "> a\nb\n",
    };
    gen_cases(g, cases, countof(cases));
    static const char *content[] = {
        "text", "another *inline* [link](url)", "", " ", "\t", "\r", "    code", "\tcode",
        "# heading ###", "###", "####### literal", "  ## heading", "=", "---", "___", "* * *",
        "{", "{ \t", "}", "    }", "{a *span*}", "   {", "<div>", "[id]", "--x",
        "word  ", "`a", "b`", "<a", "href='x'>link</a>", "    # text", "    * * *",
    };
    u32 seed = 0x71c9f213;
    for (int sample = 0; sample < 4000; sample += 1) {
        u8 text[4096];
        isize len = 0;
        int lines = 1 + (int)(gen_next(&seed) % 24);
        for (int i = 0; i < lines; i += 1) {
            gen_quote_prefixes(text, &len, 1 + sample % 4, &seed);
            gen_next(&seed);
            gen_put(text, &len, str_from_cstr(content[(seed >> 8) % countof(content)]));
            if (i + 1 < lines || (seed & 1)) text[len++] = '\n';
        }
        gen_check(g, (String){text, len});
    }
}

static void gen_lazy(GenRun *g) {
    static const char *cases[] = {
        "> a\nb\n", "> a\nb\n> c\n", "> a\nb\n> # h\n", "> a\n# not heading\n{\n[id]: /url\n- item\n> c\n",
        "> a\n---\n", "> a\n    ---\n> c\n", "> a\n\t* * *\n> b\n", "> a\n\nb\n", "> # h\nb\n",
        ">     code\nb\n", "> {\n> raw\nb\n", "> a\nb\n> ---\n", "> a\nb\n> c\n> ---\n",
        "> > a\nb\n> > c\n", "> > a\n> b\n> > c\n", "> > a\nb\n> c\n", "> > a\nb\n> # notheading\n",
        "> > a\nb\n> > # heading\n> outer\n", "> > a\n> ---\n", "> > a\n---\n", "> a\n> > b\nc\n> > d\n",
        "> a\n> > # h\nc\n", "> a\n> > b\n>\n> c\n", "> a\nb\n> {\n> raw\n> }\noutside\n",
        "> a\nb  \n   c\n\t d\n> e\n", "> `a\nb`\n> c\n", "> [link](\n/url)\n", "> [id]\n[id]: /url\n",
        "> > a\nb\nc\n> > d\n",
    };
    gen_cases(g, cases, countof(cases));
    static const char *content[] = {
        "word", "another *inline* [link](url)", "", " ", "\t", "\r", "\v", "\f",
        "    code", "\tcode", "# heading", "####### literal", "  ## heading", "=", "---",
        "___", "{", "}", "    }", "{a *span*}", "[id]", "--x", "word  ",
        "`a", "b`", "<https://example.com>", "    # text",
    };
    u32 seed = 0xb579f13;
    for (int sample = 0; sample < 4000; sample += 1) {
        u8 text[4096];
        isize len = 0;
        for (int q = 0; q < 1 + sample % 4; q += 1) gen_put(text, &len, S("> "));
        gen_put(text, &len, S("seed\n"));
        int lines = 1 + (int)(gen_next(&seed) % 24);
        for (int i = 0; i < lines; i += 1) {
            gen_quote_prefixes(text, &len, (int)((gen_next(&seed) >> 8) % 5), &seed);
            gen_next(&seed);
            gen_put(text, &len, str_from_cstr(content[(seed >> 8) % countof(content)]));
            if (i + 1 < lines || (seed & 1)) text[len++] = '\n';
        }
        gen_check(g, (String){text, len});
    }
}

// Lines of `opener` then each a prefix and a content pick.
static void gen_prefixed(GenRun *g, u32 seed, int samples, const char *opener,
                         const char **prefixes, isize nprefix, const char **content, isize ncontent) {
    for (int sample = 0; sample < samples; sample += 1) {
        u8 text[4096];
        isize len = 0;
        gen_put(text, &len, str_from_cstr(opener));
        int lines = 1 + (int)(gen_next(&seed) % 24);
        for (int i = 0; i < lines; i += 1) {
            gen_next(&seed);
            gen_put(text, &len, str_from_cstr(prefixes[(seed >> 8) % nprefix]));
            gen_next(&seed);
            gen_put(text, &len, str_from_cstr(content[(seed >> 8) % ncontent]));
            if (i + 1 < lines || (seed & 1)) text[len++] = '\n';
        }
        gen_check(g, (String){text, len});
    }
}

static void gen_lists(GenRun *g) {
    static const char *cases[] = {
        "- a\n- b\n", "1. a\n2. b\n", "- a\n+ b\n1. c\n", "- \n- b\n", "-   \n  foo\n", "- a\n\n- b\n",
        "- a\n\n  b\n", "- a\n\noutside\n", "- a\n  - nested\n  - more\n- b\n",
        "- a\n    - nested\n    - more\n- b\n", "- outer\n  - inner\n\n  after\n", "- a\n\n  > quote\n",
        "- > a\n  > b\n  >\n  > c\n", "- {\n raw\n}\n", "- {\n \n \n- b\n", "- {\n  \n    \n  }\n",
        "- a\nb\nc\n- d\n", "- a\n# heading\n", "- a\n> quote\n", "- a\n[id]: /url\n", "- a\n{ \n",
        "- a\n---\n", "- a\n  ---\n", "- a\nb\n  ---\n", "- a\n  b\n  ---\n", "prose\n- item\n",
        "prose\n    - item\n", "prose\n- - -\n", "prose\n* * *\n", "-\titem\n\tmore\n",
        "123. item\n    continuation\n", "-     code\n", "- a\n      code\n", "-     code\n\n      more\n",
        "-     code\n\n        more\n", "- > > a\nb\n  > > c\n", "> - a\n> - b\n", "> - a\nb\n> - c\n",
        "> - a\n- literal\n", "- - a\n  - b\n", "- a\n  - b\n   - c\n", "- > \n- b\n", "- > a\n\n- b\n",
    };
    gen_cases(g, cases, countof(cases));
    static const char *content[] = {
        "word", "another *inline* [link](url)", "", " ", "\t", "\r", "\v", "    code",
        "# heading", "####### literal", "---", "___", "* * *", "{", "}", "{a *span*}",
        "[id]", "--x", "word  ", "`a", "b`", "> quote",
    };
    static const char *prefixes[] = {"- ", "+ ", "1. ", "12. ", "  ", "    ", "      ", "", "-\t", "-     "};
    gen_prefixed(g, 0x2e7c13f1, 4000, "- seed\n", prefixes, countof(prefixes), content, countof(content));
}

static void gen_html_definitions(GenRun *g) {
    static const char *cases[] = {
        "<div>\n# raw\n\n[id]: /hidden\n</div>\n\n[id]: /visible\n", "<div>\nraw\n\n# outside without closer\n",
        "<div>same-line</div>\nafter\n", "  <DIV>\n raw </div>\n\n</DIV>\n", "</div>\nafter\n",
        "<hr>\nraw\n\nafter\n", "<!-- a\n\n# raw\n--> trailing\nafter\n", "<!-- unclosed\n\nraw\n",
        "<!DOCTYPE html>\nafter\n", "<![CDATA[\n\nraw\n]]>\nafter\n", "<!?unknown\nraw\n\nafter\n",
        "<script>\n\n[id]: /hidden\n</script>\n", "<div/>\n\n# next\n", "<?pi?>\nordinary\n",
        "word\n<div>\nnot a block\n", "> <div>\n> # still Markdown\n", "- <div>\n  # heading\n",
        "[a]: /url\n[b]: <other> 'title'\n\n[a] [b]\n", "[a]: /url\n  \"next title\"\n[a]\n",
        "[a]: /url \"\"\n[b]: /other\n\"\"\n", "[a]: /url\n\"not consumed\" junk\n", "[a]:\n---\n",
        "[a]: /url extra\nnext\n", "    [a]: /code\n", "> [a]: /url\n> \"title\"\n> [a]\n",
        "> [a]: /url\n\"outside title\"\n", "- [a]: /url\n  \"title\"\n  [a]\n", "- [a]: /url\n\"outside title\"\n",
        "> - [a]: /url\n>   \"title\"\n>   [a]\n", "> > [a]: /url\n> \"partial prefix\"\n",
        "- [a]: /url\n\n  [b]: /other\n", "[forward]\n\n[forward]: /url\n", "> paragraph\n[id]: /literal\n",
        "- paragraph\n[id]: /literal\n", "{\n[id]: /literal\n<div>\n}\n",
        "[a]: /url\n\"title\"\n[b]: /other\n\n[c]: /third\n", "[a]: /url\n\"title\"\n[b]: /other\n",
        "<div>\n\n[id]: /hidden\n</div>\n",
    };
    gen_cases(g, cases, countof(cases));
    static const char *content[] = {
        "word", "", " ", "\t", "\r", "# heading", "---", "* * *", "{", "}", "[id]",
        "<div>", "</div>", "<hr>", "<!--", "-->", "<!DOCTYPE html>", "<![CDATA[", "]]>",
        "<script>", "</script>", "[id]: /url", "[id]: /url \"title\"", "[bad]:", "[id]: /url extra",
        "\"title\"", "'title'", "(title)", "\"\"", "\"title\" junk", "<https://example.com>",
    };
    static const char *prefixes[] = {"", "> ", "- ", "  ", "    ", "  > ", "  - ", "> - ", "- > "};
    gen_prefixed(g, 0x3a8fe17, 4000, "", prefixes, countof(prefixes), content, countof(content));
    // Bodies past the former 16-bit slice limit.
    static u8 large[80000];
    String open = S("<div>\n"), close = S("\n</div>\n[id]: /url\n");
    isize len = 0;
    gen_put(large, &len, open);
    for (isize i = 0; i < 70000; i += 1) large[len++] = 'a';
    gen_put(large, &len, close);
    gen_check(g, (String){large, len});
    len = 0;
    large[len++] = '[';
    for (isize i = 0; i < 70000; i += 1) large[len++] = 'a';
    gen_put(large, &len, S("]: /url\n"));
    gen_check(g, (String){large, len});
}

static void gen_repeated_items(GenRun *g) {
    static const char *cases[] = {
        "- item\nalpha\n beta\n\nword\n", "plain\nmore\n", "- item\n  body\n  more\n",
        "- item\nunprefixed\n  title\n  ---\n", "<!--\nraw -->\nordinary\nmore\n",
        "[id]: /url\n\"title\"\nordinary\nmore\n", "- text\n# heading\n---\n",
        "# head\n\n- a\none\n two\n\n- b\nthree\n four\n", "# h\nplain\nthird\n",
    };
    gen_cases(g, cases, countof(cases));
    static const char *parts[] = {"- item\n  text\n  more\n  again\n\n", "> - item\n>   text\n>   more\n>   again\n>\n"};
    static u8 text[8192];
    for (isize p = 0; p < countof(parts); p += 1) {
        isize len = 0;
        for (int i = 0; i < 128; i += 1) gen_put(text, &len, str_from_cstr(parts[p]));
        gen_check(g, (String){text, len});
    }
}

// Whole lines, `count` of them, each picked from `lines`.
static void gen_lines(GenRun *g, u32 seed, int samples, int max, const char **lines, isize nlines) {
    for (int sample = 0; sample < samples; sample += 1) {
        u8 text[4096];
        isize len = 0;
        int count = (int)(gen_next(&seed) % (u32)max);
        for (int i = 0; i < count; i += 1) {
            gen_next(&seed);
            gen_put(text, &len, str_from_cstr(lines[(seed >> 8) % nlines]));
            gen_next(&seed);
            if (i + 1 < count || (seed & 1)) text[len++] = '\n';
        }
        gen_check(g, (String){text, len});
    }
}

static void gen_containers(GenRun *g) {
    static const char *lines[] = {
        "text", "more *inline*", "", " ", "\t", "\r", "> text", "> more", ">", "> > text",
        "- item", "- next", "  continuation", "  - child", "- > quote", "  > more",
        "# heading", "---", "=", "2. next", "1. first", "    code", "{", "[id]: /url",
    };
    gen_lines(g, 0x7e91u, 4000, 12, lines, countof(lines));
    // An opener, then lines that carry its prefix or not.
    static const char *openers[] = {"> seed\n", "> > seed\n", "- seed\n", "> - seed\n", "- > seed\n", "- - seed\n"};
    static const char *prefixes[] = {"> ", "> > ", "  ", ">   ", "  > ", "      "};
    static const char *content[] = {"word", "more *inline*", "", " ", "# heading", "---", "=", "{", "[id]: /url", "    indented"};
    u32 seed = 0x927ea1u;
    for (int sample = 0; sample < 2000; sample += 1) {
        u8 text[2048];
        isize len = 0;
        int shape = sample % 6;
        gen_put(text, &len, str_from_cstr(openers[shape]));
        int count = 1 + (int)(gen_next(&seed) % 12);
        for (int line = 0; line < count; line += 1) {
            gen_next(&seed);
            if (seed & 1) gen_put(text, &len, str_from_cstr(prefixes[shape]));
            gen_put(text, &len, str_from_cstr(content[(seed >> 8) % countof(content)]));
            text[len++] = '\n';
        }
        gen_check(g, (String){text, len});
    }
}

static void gen_mixed(GenRun *g) {
    static const char *cases[] = {
        "- - -\n---\nword\n# h\n####### literal\n{\n}\n", "{\n- list\n<div>\n# h\n}\n",
        "word\nsecond\n---\n", "word\n# heading\n{\n<div>\n[id]: /url\n    indent\n2. item\n---\n",
        "word\n--x\n",
    };
    gen_cases(g, cases, countof(cases));
    static u8 prose[2048];
    for (isize i = 0; i < (isize)sizeof(prose); i += 2) { prose[i] = 'x'; prose[i + 1] = '\n'; }
    gen_check(g, (String){prose, sizeof(prose)});
    static const char *lines[] = {
        "ordinary text", "another *inline* [link](url)", "", " ", "\t", "\r",
        "# heading ###", "###", "####### literal", "#heading", "  ## indented",
        "=", "---", "  -- \t", "- - -", "* * *", "___", "==x", "----x",
        "{", "{ \t", "}", "    }", "\t}", "{not a block}", "{a *span*}",
        "    code", "\tcode", "  paragraph", "text  ", "text\\", "`code`",
        "```", "~~~", "> quote", "- item", "1. item", "2. item", "- ",
        "[id]: /url", "[id]", "<div>", "</div>", "<https://example.com>",
        "<style>", "a\t b", "**strong** &amp;", "  {", "  }", "+ item",
    };
    gen_lines(g, 0x51a7e123, 8000, 24, lines, countof(lines));
}

// Long repetitive documents, checked at every 128-byte arena budget.
static void gen_budget_sweep(GenRun *g) {
    g->budget_step = 128;
    for (int variant = 0; variant < 10; variant += 1) {
        static u8 text[4096];
        isize len = 0;
        if (variant == 1) gen_put(text, &len, S("{\n"));
        if (variant == 4) gen_put(text, &len, S("> > seed\n"));
        if (variant == 5) gen_put(text, &len, S("- seed\n"));
        if (variant == 6) gen_put(text, &len, S("- > seed\n"));
        if (variant == 8) gen_put(text, &len, S("<div>\n"));
        for (int i = 0; i < (variant >= 7 ? 100 : 400); i += 1) {
            if (variant >= 7) {
                gen_put(text, &len, variant == 7 ? S("[id]: /url\n") : variant == 9 ? S("- x\n  y\n\n") : S("raw\n"));
                continue;
            }
            if (variant >= 5) {
                gen_put(text, &len, variant == 5 ? (i % 3 ? S("  ") : S("- ")) : (i % 3 ? S("  > ") : S("- ")));
            } else {
                int prefixes = variant == 4 ? i % 3 : variant - 1;
                for (int q = 0; q < prefixes; q += 1) gen_put(text, &len, S("> "));
            }
            gen_put(text, &len, S("x*\n"));
        }
        if (variant == 8) gen_put(text, &len, S("</div>\n[id]: /url\n\"title\"\n"));
        if (variant == 1) text[len++] = '}';
        gen_check(g, (String){text, len});
    }
    g->budget_step = 0;
}

static int gen_known(const char *what, isize count, isize want, u32 fp, u32 want_fp) {
    if (count == want && fp == want_fp) return 0;
    u8 nb[24];
    eprint_cstr("generated documents: known "); eprint_cstr(what); eprint_cstr(" failures changed: ");
    eprint(str_from_i64(nb, count)); eprint_cstr(" documents (recorded ");
    eprint(str_from_i64(nb, want)); eprint_cstr("), fingerprint ");
    eprint(str_from_i64(nb, (i64)fp)); eprint_cstr(" (recorded ");
    eprint(str_from_i64(nb, (i64)want_fp)); eprint_cstr("). Review, then update GEN_KNOWN_*.\n");
    return 1;
}

TEST(generated_block_documents) {
    GenRun g = {0};
    g.format_fp = 2166136261u;
    g.big = os_alloc(GEN_BIG); g.again = os_alloc(GEN_BIG); g.small = os_alloc(GEN_SMALL);
    char *out = os_alloc(6 * OUT_GEN);
    ASSERT(g.big && g.again && g.small && out);
    g.html = out; g.html_small = out + OUT_GEN; g.fmt = out + 2 * OUT_GEN;
    g.fmt_again = out + 3 * OUT_GEN; g.dump_a = out + 4 * OUT_GEN; g.dump_b = out + 5 * OUT_GEN;
    gen_quotes(&g);
    gen_lazy(&g);
    gen_lists(&g);
    gen_html_definitions(&g);
    gen_repeated_items(&g);
    gen_containers(&g);
    gen_mixed(&g);
    gen_budget_sweep(&g);
    os_free(g.big, GEN_BIG); os_free(g.again, GEN_BIG); os_free(g.small, GEN_SMALL);
    os_free(out, 6 * OUT_GEN);
    int known = gen_known("formatter", g.format, GEN_KNOWN_FORMAT, g.format_fp, GEN_KNOWN_FORMAT_FP);
    ASSERT(g.failed == 0 && !known);
    return 0;
}

#include "markdown-syntax.h"

int run_all_tests(void) {
    int failed = 0;

    // Foundation: strings, bytes and arenas
    failed += test_string_eq();
    failed += test_string_slice();
    failed += test_string_trim();
    failed += test_string_starts_with();
    failed += test_string_ends_with();
    failed += test_string_find_char();
    failed += test_char_classification();
    failed += test_arena_double_ended();
    failed += test_arena_double_ended_exhaustion();
    failed += test_arena_invalid_requests_preserve_bounds();
    failed += test_arena_checked_array_sizes();
    failed += test_arena_init_alignment_and_small_buffers();

    // Parser input, storage and resource limits
    failed += test_arena_head_is_nodes_only();
    failed += test_node_count_representation_limit();
    failed += test_parse_invalid_arena_arguments();
    failed += test_parse_invalid_source_arguments();
    failed += test_node_skip_is_well_formed();
    failed += test_node_dense_input();
    failed += test_deep_blockquote_nesting();
    failed += test_container_depth_limit();
    failed += test_deep_emphasis_nesting();
    failed += test_parse_scratch_oom();
    failed += test_parse_arena_too_small_for_result();
    failed += test_lookahead_bounded();

    // Scanner and inline bitmap boundaries
    failed += test_special_set_consistency();
    failed += test_inline_consumed_ranges();
    failed += test_scan_tail_boundaries();
    failed += test_inline_bitmap_boundaries();

    // Basic blocks and HTML output
    failed += test_parser_basic();
    failed += test_html_rendering();
    failed += test_html_full_document();
    failed += test_multiline_paragraph();
    failed += test_setext_header();
    failed += test_root_plain_dispatch_transitions();
    failed += test_horizontal_rule();
    failed += test_blockquote();
    failed += test_blockquote_multiparagraph();
    failed += test_blockquote_with_code();
    failed += test_list();
    failed += test_code_block();
    failed += test_indented_code_blank_keeps_residual_ws();
    failed += test_multiline_code_block();
    failed += test_atx_closing_sequence_cm();
    failed += test_blockquote_closed_by_blank();
    failed += test_header_inline_content();
    failed += test_header_closing_hashes();

    // Inline text and code spans
    failed += test_emphasis();
    failed += test_strong_emphasis();
    failed += test_trailing_backslash();
    failed += test_code_span();
    failed += test_code_span_unmatched_tick();
    failed += test_code_span_wrap_is_space();
    failed += test_code_span_wrap_single_element();
    failed += test_code_span_space_strip();
    failed += test_code_span_all_spaces_cm();
    failed += test_code_span_whole_leaf();

    // Images and alt text
    failed += test_image_inline();
    failed += test_image_alt_wrap();
    failed += test_image_alt_text_cm();
    failed += test_image_alt_nesting_bound_cm();
    failed += test_image_alt_flat_chunks_cm();
    failed += test_image_alt_line_chunks_markdown();
    failed += test_image_alt_empty();

    // Raw HTML
    failed += test_html_block();
    failed += test_html_block_interior_blank();
    failed += test_html_block_closer_level();
    failed += test_html_comment_blank_terminated();
    failed += test_html_inline_continuation_indent();
    failed += test_html_table_block();
    failed += test_quotes_not_escaped();

    // Links, destinations and references
    failed += test_nested_list_links();
    failed += test_reference_link();
    failed += test_cm_ref_long_destinations();
    failed += test_cm_ref_destination_boundaries();
    failed += test_cm_destination_boundaries();
    failed += test_link_text_emphasis();
    failed += test_link_text_inline_html();
    failed += test_link_def_false_positive();
    failed += test_inline_link_title();
    failed += test_link_trailing_text();
    failed += test_link_surrounded_text();
    failed += test_image_trailing_text();
    failed += test_link_title_trailing_text();
    failed += test_link_def_next_line_title();
    failed += test_link_title_inner_quotes();
    failed += test_shortcut_before_unclosed_label();
    failed += test_link_blanks_before_destination();
    failed += test_link_def_title_continuation();
    failed += test_link_destination_parens();
    failed += test_link_title_empty_vs_absent();
    failed += test_consecutive_quoted_definitions();

    // Block nesting and indentation
    failed += test_block_setext_levels();
    failed += test_block_blockquote_split();
    failed += test_block_blockquote_joined();
    failed += test_block_blockquote_nested();
    failed += test_block_lazy_continuation();
    failed += test_indent_nested_depth();
    failed += test_indent_never_inside_verbatim();
    failed += test_indent_invisible_child();
    failed += test_block_hr_after_list_star();
    failed += test_block_hr_after_list_dash();
    failed += test_block_hr_after_list_glued();
    failed += test_block_hr_after_list_multi();

    // Emphasis and Unicode flanking
    failed += test_unclosed_emphasis_literal();
    failed += test_triple_emphasis();
    failed += test_mixed_delimiters_nest();
    failed += test_intraword_asterisk();
    failed += test_intraword_underscore();
    failed += test_intraword_no_cross_word();
    failed += test_intraword_two_delim_cross_word();
    failed += test_intraword_stray_before_pair();
    failed += test_intraword_no_cross_word_close();
    failed += test_mid_word_close_across_space_literal();
    failed += test_punct_flanked_spans_space();
    failed += test_unicode_punct_flanked_spans_space();
    failed += test_cm_unicode_flanking();
    failed += test_cm_unicode_flanking_boundaries();
    failed += test_boundary_open_spans_space();
    failed += test_dangling_opener_literal();
    failed += test_dangling_two_openers_literal();
    failed += test_space_after_opener_literal();
    failed += test_emphasis_across_lines();
    failed += test_emphasis_across_hard_break();

    // Block interruption and setext headings
    failed += test_indented_list_marker_is_code();
    failed += test_setext_only_after_paragraph();
    failed += test_setext_underline_single_char();
    failed += test_setext_underline_indent_cap();
    failed += test_cm_setext_multiline_paragraph();
    failed += test_cm_spaced_hr_and_quote_breakout();
    failed += test_quote_breakout_hr_and_fence();
    failed += test_quote_breakout_excludes();
    failed += test_item_breakout_unchanged();
    failed += test_para_interrupt_cm();
    failed += test_para_interrupt_markdown();
    failed += test_para_interrupt_cm_excludes();
    failed += test_cm_container_paragraph_interruption();
    failed += test_quote_marker_past_nesting_cap_stays_text();

    // CommonMark indentation and tabs
    failed += test_cm_indent_cursor();
    failed += test_cm_quote_tab_columns();
    failed += test_cm_logical_indent_examples();
    failed += test_cm_partial_tab_code_ast();
    failed += test_cm_partial_tab_before_heading_and_closer();

    // Autolinks and inline HTML
    failed += test_autolink_destination_backslash_cm();
    failed += test_autolink_uri_takes_no_lookup();
    failed += test_autolink_url();
    failed += test_autolink_email();
    failed += test_inline_html_passthrough();
    failed += test_angle_default_likely_first();
    failed += test_inline_html_lead_in_blockquote();
    failed += test_angle_not_tag_escaped();
    failed += test_inline_html_quoted_attr();
    failed += test_inline_html_unclosed_quote();
    failed += test_angle_cm_needs_attr_whitespace();
    failed += test_angle_cm_tag_name_and_attrs();
    failed += test_angle_cm_declaration_pi_cdata();
    failed += test_angle_cm_autolink_scheme();
    failed += test_angle_cm_multiline_tag();

    // Hard breaks
    failed += test_hard_line_break();
    failed += test_single_trailing_space_is_not_a_break();
    failed += test_hard_break_among_single_space_lines();

    // Lists and blockquotes
    failed += test_ordered_list_ol();
    failed += test_quote_para_leading_trim();
    failed += test_list_hanging_indent();
    failed += test_list_lazy_continuation();
    failed += test_list_blank_separated_one_list();
    failed += test_list_multi_paragraph_item();
    failed += test_code_in_list_item();
    failed += test_quote_in_list_item();
    failed += test_list_in_blockquote();
    failed += test_setext_in_blockquote();
    failed += test_tab_code_block();
    failed += test_short_code_chunks();
    failed += test_tab_inside_code_block_preserved();
    failed += test_hr_not_list();
    failed += test_indented_para_continuation();

    // Pipe tables
    failed += test_pipe_tables_render_and_round_trip();
    failed += test_pipe_table_escaped_pipe_raw_fields();
    failed += test_pipe_tables_recognition_and_dialects();
    failed += test_pipe_table_containers_and_setext();
    failed += test_pipe_table_after_paragraph_line();

    // Fenced code blocks
    failed += test_fenced_code_basic();
    failed += test_fenced_code_info_string();
    failed += test_fenced_code_info_string_escapes();
    failed += test_fenced_code_tilde();
    failed += test_fenced_code_closer_must_match_char();
    failed += test_fenced_code_indent();
    failed += test_fenced_code_blank_inside_one_block();
    failed += test_fenced_code_content_dedent();
    failed += test_fenced_code_closer_indent_cap();

    // Custom spans and blocks
    failed += test_custom_span();
    failed += test_custom_span_empty();
    failed += test_custom_span_nested();
    failed += test_custom_span_content_parsed();
    failed += test_custom_span_boundaries();
    failed += test_custom_span_protected_content();
    failed += test_custom_span_unclosed();
    failed += test_custom_span_one_line_only();
    failed += test_custom_span_one_line_only_in_quote();
    failed += test_custom_span_escaped_open();
    failed += test_custom_span_lone_close();
    failed += test_custom_block();
    failed += test_custom_block_blank_interior();
    failed += test_custom_block_unclosed_runs_to_eof();
    failed += test_custom_block_in_quote();
    failed += test_custom_block_empty();
    failed += test_custom_block_opener_must_be_bare();
    failed += test_custom_block_close_alone_is_text();
    failed += test_custom_block_not_in_open_paragraph();

    // Formatter
    failed += test_format_unsafe_wrap_starts();
    failed += test_fmt_period_after_digits_is_stable();
    failed += test_fmt_pipe_table_alignment_and_unicode_width();
    failed += test_fmt_pipe_table_semantic_roundtrips();
    failed += test_fmt_autolink_spelling_preserved();
    failed += test_fmt_link_title_empty();
    failed += test_fmt_bullet_padded();
    failed += test_fmt_bullet_canonical();
    failed += test_fmt_ordered_padded();
    failed += test_fmt_quote_padded();
    failed += test_fmt_emph_underscore();
    failed += test_fmt_emph_star();
    failed += test_fmt_blocks_blank_separated();
    failed += test_fmt_list_continuation_indent();
    failed += test_fmt_quote_multi_para();
    failed += test_fmt_wrap_joins_source_lines();
    failed += test_fmt_wrap_avoids_block_start();
    failed += test_fmt_wrap_runs_long();
    failed += test_fmt_wrap_in_quote();
    failed += test_fmt_para_start_escapes();
    failed += test_fmt_heading_atx();
    failed += test_fmt_heading_setext_keeps_hash();
    failed += test_fmt_hard_break();
    failed += test_fmt_code_block_blank_lines();
    failed += test_fmt_code_first_in_item();
    failed += test_fmt_custom_first_in_item();
    failed += test_fmt_quote_lazy_line();
    failed += test_fmt_quote_empty();
    failed += test_fmt_bullets_by_depth();
    failed += test_fmt_ordered_renumbered();
    failed += test_fmt_ordered_wide_marker();
    failed += test_fmt_empty_item();
    failed += test_fmt_loose_list();
    failed += test_fmt_tight_item_after_sublist();
    failed += test_fmt_emphasis();
    failed += test_fmt_code_span_padding();
    failed += test_fmt_inline_link_url_forms();
    failed += test_fmt_link_text_brackets();
    failed += test_fmt_shortcut_verbatim();
    failed += test_fmt_shortcut_brackets_when_needed();
    failed += test_fmt_bang_before_link();
    failed += test_fmt_image_alt_verbatim();
    failed += test_escaped_greater_than();
    failed += test_fmt_html_block_indent();
    failed += test_fmt_html_block_verbatim();
    failed += test_fmt_def_after_first_reference();
    failed += test_fmt_def_unreferenced_stays();
    failed += test_fmt_def_duplicate_after_winner();
    failed += test_fmt_def_out_of_quote();
    failed += test_fmt_def_fields();

    // Round trips and semantic equality
    failed += test_rt_tight_list();
    failed += test_rt_loose_list();
    failed += test_rt_tight_list_sublist();
    failed += test_rt_multi_para_item();
    failed += test_rt_quote_multi_para();
    failed += test_rt_code_in_quote();
    failed += test_rt_quote_in_list();
    failed += test_rt_list_in_quote();
    failed += test_rt_fenced_code();
    failed += test_rt_escaped_emphasis();
    failed += test_rt_hard_break();
    failed += test_rt_wrapped_paragraph();
    failed += test_rt_formatted_block_starters();
    failed += test_rt_formatted_continuation_starter();
    failed += test_rt_link_destinations();
    failed += test_empty_link_destination();
    failed += test_backslash_escapable();
    failed += test_backslash_literal();
    failed += test_backslash_before_digit_literal();
    failed += test_rt_literal_backslash();
    failed += test_fmt_custom_span();
    failed += test_fmt_custom_span_verbatim();
    failed += test_fmt_custom_brace_escaped();
    failed += test_rt_custom_span();
    failed += test_rt_custom_span_empty();
    failed += test_rt_custom_span_inner_open();
    failed += test_rt_custom_span_markup();
    failed += test_rt_custom_span_unclosed();
    failed += test_rt_custom_span_cross_line();
    failed += test_rt_custom_span_escaped();
    failed += test_rt_custom_span_in_quote();
    failed += test_rt_custom_block();
    failed += test_rt_custom_block_empty();
    failed += test_rt_custom_block_blank();
    failed += test_rt_custom_block_unclosed();
    failed += test_rt_custom_block_in_quote();
    failed += test_rt_custom_block_in_list();
    failed += test_rt_custom_block_neighbours();
    failed += test_rt_reference_link();
    failed += test_rt_reference_link_title();
    failed += test_rt_titled_def_then_quoted_line();
    failed += test_rt_title_every_delimiter();
    failed += test_rt_reference_title_quotes();
    failed += test_rt_reference_image();
    failed += test_fmt_undefined_ref_blank();
    failed += test_fmt_reference_link();
    failed += test_rt_refdefs_grouped();
    failed += test_rt_refdef_positional();
    failed += test_ast_equal_ref_vs_inline();
    failed += test_reference_link_html_unchanged();
    failed += test_rt_shortcut_ref();
    failed += test_rt_collapsed_ref();
    failed += test_rt_shortcut_in_sup();
    failed += test_fmt_shortcut_ref();
    failed += test_fmt_collapsed_ref();
    failed += test_shortcut_ref_html();
    failed += test_dup_ref_def_first_wins();
    failed += test_undef_shortcut_ref_html();
    failed += test_undef_full_ref_html();
    failed += test_undef_collapsed_ref_html();
    failed += test_ref_blank_count();
    failed += test_undef_ref_keeps_blanks();
    failed += test_ast_equal_shortcut_vs_full();
    failed += test_fmt_hr_canonical();
    failed += test_rt_former_failures();
    failed += test_dump_ignores_spelling();
    failed += test_dump_sees_meaning();
    failed += test_ast_equal_detects_change();

    // Documented-rule gap tests (Gruber Markdown docs)
    failed += test_markdown_syntax();
    failed += test_markdown_syntax_raw_fields();
    failed += test_atx_h6();
    failed += test_atx_close_mismatch();
    failed += test_bq_lazy_continuation();
    failed += test_bq_nested();
    failed += test_bullet_plus();
    failed += test_bullet_dash();
    failed += test_list_marker_indent_3();
    failed += test_accidental_ol();
    failed += test_escaped_ol_period();
    failed += test_hr_underscores();
    failed += test_hr_asterisks();
    failed += test_ref_space_brackets();
    failed += test_ref_title_parens();
    failed += test_ref_title_single_q();
    failed += test_ref_url_angle();
    failed += test_ref_case_insensitive();
    failed += test_image_inline_title();
    failed += test_block_html_no_md();

    // CommonMark list markers and continuation columns
    failed += test_list_cm_ordered_start();
    failed += test_list_cm_ordered_delim();
    failed += test_list_cm_digit_cap();
    failed += test_list_cm_marker_change();
    failed += test_cm_list_content_column_and_tabs();
    failed += test_cm_list_empty_item_blank_prefix();
    failed += test_cm_list_blank_ownership();

    // CommonMark HTML blocks
    failed += test_html_block_keeps_own_indent_cm();
    failed += test_html_block_cm_type1();
    failed += test_html_block_cm_type6();
    failed += test_html_block_cm_type7();
    failed += test_html_block_cm_type3();
    failed += test_html_block_cm_paragraph_interrupt();
    failed += test_html_block_cm_in_containers();
    failed += test_html_block_cm_trailing_raw_blanks();
    failed += test_html_block_cm_delimiter_ranges();
    failed += test_html_block_cm_container_source_slices();
    failed += test_html_block_cm_container_long_line();

    // Escapes and entities
    failed += test_entity_passthrough();
    failed += test_entity_in_code_escaped();
    failed += test_cm_escaped_ampersand_provenance();
    failed += test_code_block_escapes();
    failed += test_escape_hash();
    failed += test_escape_bang();
    failed += test_escape_brackets();
    failed += test_escape_parens();
    failed += test_escape_braces();
    failed += test_escape_underscore();
    failed += test_escape_backtick();

    // Link bracket matching
    failed += test_link_nested_brackets();
    failed += test_link_nested_brackets_ref();
    failed += test_link_unclosed_outer_bracket();
    failed += test_link_code_span_wins();
    failed += test_link_code_span_wins_ref();
    failed += test_link_code_span_wins_open();
    failed += test_link_bracket_inside_raw_html();
    failed += test_link_plain_still_works();

    // Delimiter pairing
    failed += test_emph_rule_of_3_strong_inside_em();
    failed += test_emph_rule_of_3_parens();
    failed += test_long_delimiter_run_remainders_and_literal_excess();
    failed += test_emphasis_placeholder_promotion();
    failed += test_emph_runs_cm();
    failed += test_emph_rule_of_3_underscore();
    failed += test_emph_rule_of_3_unpaired_stays_literal();
    failed += test_emph_rule_of_3_closing_run_of_3();
    failed += test_emph_closer_reaches_past_mismatch();
    failed += test_emph_closer_reaches_past_strong();
    failed += test_emph_rule_of_3_not_over_eager();

    // CommonMark HTML serialization and reference matching
    failed += test_cm_blocks_self_terminate();
    failed += test_cm_list_tight();
    failed += test_cm_list_loose();
    failed += test_cm_list_item_block_child();
    failed += test_cm_list_partial_indent();
    failed += test_cm_list_partial_indent_controls();
    failed += test_cm_list_partial_indent_tabs();
    failed += test_cm_blockquote();
    failed += test_cm_code_block();
    failed += test_cm_full_document();
    failed += test_cm_default_unchanged();
    failed += test_cm_quotes_escaped();
    failed += test_cm_quotes_escaped_in_code();
    failed += test_cm_quotes_raw_html_verbatim();
    failed += test_cm_entities();
    failed += test_cm_entities_in_link_fields();
    failed += test_cm_entity_crosses_text_chunk();
    failed += test_cm_entity_crosses_alt_chunk();
    failed += test_cm_trailing_whitespace();
    failed += test_cm_link_field_backslash_unescape();
    failed += test_cm_unicode_reference_case_fold();
    failed += test_cm_ascii_reference_case_fold();

    // Destination percent-encoding
    failed += test_href_safe_untouched();
    failed += test_href_encodes_non_ascii();
    failed += test_href_encodes_quote();
    failed += test_href_encodes_backslash();
    failed += test_href_encodes_brackets();
    failed += test_img_src_encoded();
    failed += test_href_encodes_late_unsafe();
    failed += test_href_safe_set();

    // Consumer caches, repeat rendering and failure rollback
    failed += test_arena_title_escaping();
    failed += test_repeated_render_refs();
    failed += test_repeated_render_chunked_inline_fields();
    failed += test_repeated_render_chunked_ref_fields();
    failed += test_render_required_cache_precedes_optional_bitmap();
    failed += test_render_reference_cache_partial_failure_rollback();
    failed += test_format_and_dump_failure_scopes_preserve_caches();
    failed += test_dump_too_small_buffer_fails_cleanly();
    failed += test_dump_without_definitions_needs_no_sorting_scratch();

    // Nested references and definition precedence
    failed += test_cm_label_character_limit();
    failed += test_cm_shortcut_before_malformed_label();
    failed += test_cm_inner_link_after_blank();
    failed += test_inner_explicit_ref_precedes_outer_ref();
    failed += test_unresolved_reference_text_and_image_alt_chunks();
    failed += test_inner_ref_inert_inside_code_html_or_image();
    failed += test_nested_shortcut_label();
    failed += test_p7_ref_fields_source_backed();
    failed += test_link_cm_inner_inline_deactivation();
    failed += test_cm_inner_probe_reuse();
    failed += test_linked_image_in_both_dialects();
    failed += test_link_cm_reference_label_escapes();
    failed += test_cm_reference_definitions_reject_invalid();
    failed += test_cm_parenthesized_link_title();
    failed += test_cm_reference_definitions_do_not_loosen_empty_item();
    failed += test_link_cm_destination_line_end();
    failed += test_cm_reference_definitions_multiline();
    failed += test_cm_definition_continuation_lines();

    // Inline source coordinates and scratch lifetimes
    failed += test_inline_segment_source_mapping();
    failed += test_copied_inline_empty_field_coordinates();
    failed += test_sparse_inline_tokens_in_small_arena();
    failed += test_inline_copy_scratch_allocation_failures();
    failed += test_contained_reference_probe_scratch_scope();
    failed += test_inline_scratch_reused_before_reference_probe();
    failed += test_nested_inline_scratch_lifetime();

    // Multiline fields and container seams
    failed += test_cm_nested_inline_copied_labels();
    failed += test_cm_inline_fields_across_container_seams();
    failed += test_render_breaks_info_and_title_text();
    failed += test_link_title_with_paren_wraps_across_seam();
    failed += test_emphasis_flanking_at_container_seam();

    // Flat document layout, chunks and source boundaries
    failed += test_da_simple_doc();
    failed += test_da_links();
    failed += test_da_custom_span();
    failed += test_da_rich_brace_prefixes();
    failed += test_wikilinks();
    failed += test_math();
    failed += test_app_syntax_modes();
    failed += test_app_syntax_random_documents();
    failed += test_app_syntax_linear_time();
    failed += test_destination_after_long_miss();
    failed += test_nested_image_scratch();
    failed += test_da_custom_block();
    failed += test_da_copy_path_seam_link();
    failed += test_da_code_span_seam_is_chunked();
    failed += test_da_code_block_lines_are_content_only();
    failed += test_payload_slices_hold_no_line_ending();
    failed += test_late_bare_cr();
    failed += test_da_empty_doc();
    failed += test_da_refdef_only();
    failed += test_da_deep_nested_list();
    failed += test_da_fixture_mobydick();
    failed += test_da_fixture_mobydick_hard();
    failed += test_da_wide_text();
    failed += test_da_long_link_fields();

    // Generated block combinations
    failed += test_generated_block_documents();

    return failed;
}

int main(void) {
    int failed = run_all_tests();
    conformance_check(); // informational; does not affect exit status yet
    if (failed) {
        u8 nb[21];
        eprint(S("\n=== ")); eprint(str_from_i64(nb, failed));
        eprint(S(" tests FAILED ===\n"));
        return 1;
    }
    print(S("=== All tests PASSED ===\n"));
    return 0;
}

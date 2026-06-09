#include "test.h"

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

TEST(parser_basic) {
    char arena_buf[4096];
    String input = {(u8 *)"# Hello\n\nWorld", 13};
    
    Node *doc = md_parse(input, arena_buf, (isize)sizeof(arena_buf));
    ASSERT(doc != NULL);
    
    // For now, just check that parsing doesn't crash
    // More detailed tests will be added later
    
    md_free(doc);
    return 0;
}

TEST(html_rendering) {
    char output[1024];
    String input = {(u8 *)"# Hello", 7};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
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

TEST(multiline_paragraph) {
    char output[1024];
    String input = {(u8 *)"Hello\nWorld", 11};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Output should be <p>HelloWorld</p> (no newline handling yet)
    // Just check it doesn't crash and produces output
    ASSERT(len > 0);
    
    return 0;
}

TEST(setext_header) {
    char output[1024];
    String input = {(u8 *)"Hello\n=====\nWorld", 17};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <h1>Hello</h1><p>World</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(horizontal_rule) {
    char output[1024];
    String input = {(u8 *)"---\nWorld", 9};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <hr /><p>World</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(blockquote) {
    char output[1024];
    String input = {(u8 *)"> Hello\n\nWorld", 14};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // Quoted content is parsed as blocks (wrapped in <p>); a blank line ends it.
    ASSERT(strcmp(output, "<blockquote><p>Hello</p></blockquote>\n\n<p>World</p>") == 0);

    return 0;
}

TEST(blockquote_multiparagraph) {
    char output[1024];
    String input = {(u8 *)"> a\n> b\n>\n> c", 13};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // Lazy line join within a quoted paragraph; ">" alone separates paragraphs.
    ASSERT(strcmp(output, "<blockquote><p>a\nb</p><p>c</p></blockquote>") == 0);

    return 0;
}

TEST(blockquote_with_code) {
    char output[1024];
    String input = {(u8 *)"> text\n>\n>     code", 19};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // Quoted content parses as blocks: a paragraph then an indented code block.
    ASSERT(strcmp(output,
        "<blockquote><p>text</p><pre><code>code\n</code></pre></blockquote>") == 0);

    return 0;
}

TEST(list) {
    char output[1024];
    String input = {(u8 *)"* Item 1\n* Item 2", 17};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    ASSERT(strcmp(output, "<ul><li>Item 1</li><li>Item 2</li></ul>") == 0);

    return 0;
}

TEST(code_block) {
    char output[1024];
    String input = {(u8 *)"    code\ntext", 13};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    ASSERT(strcmp(output, "<pre><code>code\n</code></pre>\n\n<p>text</p>") == 0);

    return 0;
}

TEST(emphasis) {
    char output[1024];
    String input = {(u8 *)"*hello* world", 13};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    ASSERT(strcmp(output, "<p><em>hello</em> world</p>") == 0);

    return 0;
}

TEST(code_span) {
    char output[1024];
    String input = {(u8 *)"`code` text", 11};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    ASSERT(strcmp(output, "<p><code>code</code> text</p>") == 0);

    return 0;
}

TEST(strong_emphasis) {
    char output[1024];
    String input = {(u8 *)"**bold** text", 13};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    ASSERT(strcmp(output, "<p><strong>bold</strong> text</p>") == 0);

    return 0;
}

TEST(html_block) {
    char output[1024];
    String input = {(u8 *)"<div>\n  hi\n</div>\n\ntext", 23};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // Block-level HTML passes through verbatim (not escaped, not wrapped); the
    // following paragraph is a separate block.
    ASSERT(strcmp(output, "<div>\n  hi\n</div>\n\n<p>text</p>") == 0);

    return 0;
}

TEST(nested_list_links) {
    char output[1024];
    String input = {(u8 *)"* [a](#a)\n    * [b](#b)", 23};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // List items are inline-parsed (links render); deeper indent nests a <ul>.
    ASSERT(strcmp(output,
        "<ul><li><a href=\"#a\">a</a><ul><li><a href=\"#b\">b</a></li></ul></li></ul>") == 0);

    return 0;
}

TEST(multiline_code_block) {
    char output[1024];
    String input = {(u8 *)"    a\n    b\n\ntext", 17};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // Both indented lines belong to one block; the trailing blank ends it.
    ASSERT(strcmp(output, "<pre><code>a\nb\n</code></pre>\n\n<p>text</p>") == 0);

    return 0;
}

TEST(quotes_not_escaped) {
    char output[1024];
    String input = {(u8 *)"say \"hi\"", 8};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // A double quote in body text is not escaped (only attributes escape it).
    ASSERT(strcmp(output, "<p>say \"hi\"</p>") == 0);

    return 0;
}

TEST(reference_link) {
    char output[1024];
    String input = {(u8 *)"see [a][1] now\n\n[1]: /u", 23};

    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);

    // [a][1] resolves against the definition; the definition line emits nothing.
    ASSERT(strcmp(output, "<p>see <a href=\"/u\">a</a> now</p>") == 0);

    return 0;
}

// =============================================================================
// Conformance check (informational, north-star)
//
// Feeds the official Markdown source through the engine and compares against a
// curated snapshot of the rendered daringfireball page. Expected to FAIL until
// the parser is built out; it does NOT contribute to the pass/fail count yet.
// Fixtures are read relative to CWD, which is the repo root (build.sh runs
// ./markdown_test from there).
// TODO: flip to required (count toward `failed`) once it reaches green.
// =============================================================================

static char g_md_input[1 << 16];     // 64 KB  (source is ~28 KB)
static char g_md_expected[1 << 17];  // 128 KB (golden is ~32 KB)
static char g_md_output[1 << 19];    // 512 KB render target (avoid silent truncation)
static char g_md_arena[4 << 20];     // 4 MB parse arena
static char g_norm_a[1 << 19];       // normalized actual
static char g_norm_e[1 << 17];       // normalized expected

static long read_file(const char *path, char *buf, long cap) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, (size_t)cap, f);
    fclose(f);
    return (long)n;
}

// Write a normalized HTML buffer one token per line (newline before each '<'
// and after each '>') so `git diff --no-index` aligns on real content changes.
static void write_pretty(const char *path, const char *s, long n) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    for (long k = 0; k < n; k++) {
        char c = s[k];
        if (c == '<' && k > 0) fputc('\n', f);
        fputc(c, f);
        if (c == '>') fputc('\n', f);
    }
    fclose(f);
}

// Tag-boundary normalization: drop whitespace adjacent to a tag boundary
// (between '>' and '<'), collapse other whitespace runs to a single space, trim
// ends. This compares HTML for functional equivalence, ignoring the formatting
// whitespace Markdown.pl emits between/inside elements.
static long normalize_html(const char *src, long n, char *dst, long cap) {
    long o = 0;
    int pending_ws = 0;
    for (long i = 0; i < n; i++) {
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
static void run_conformance(const char *name, const char *text_path, const char *expected_path) {
    long in_len  = read_file(text_path, g_md_input, (long)sizeof g_md_input);
    long exp_len = read_file(expected_path, g_md_expected, (long)sizeof g_md_expected);
    if (in_len < 0 || exp_len < 0) {
        printf("CONFORMANCE[%s]: SKIP (fixtures not found; run from repo root)\n", name);
        return;
    }

    String input = {(u8 *)g_md_input, (isize)in_len};
    Node *doc = md_parse(input, g_md_arena, (isize)sizeof g_md_arena);
    if (!doc) {
        printf("CONFORMANCE[%s]: FAIL (md_parse returned NULL)\n", name);
        return;
    }
    md_render_html(doc, g_md_output, (int)sizeof g_md_output, MD_HTML_FRAGMENT);

    long out_len = 0;
    while (out_len < (long)sizeof g_md_output && g_md_output[out_len] != '\0') out_len++;

    long na = normalize_html(g_md_output,   out_len, g_norm_a, (long)sizeof g_norm_a);
    long ne = normalize_html(g_md_expected, exp_len, g_norm_e, (long)sizeof g_norm_e);

    char exp_file[64], act_file[64];
    snprintf(exp_file, sizeof exp_file, "/tmp/mm_%s_expected.txt", name);
    snprintf(act_file, sizeof act_file, "/tmp/mm_%s_actual.txt", name);
    write_pretty(exp_file, g_norm_e, ne);
    write_pretty(act_file, g_norm_a, na);

    if (na == ne) {
        long i = 0;
        while (i < na && g_norm_a[i] == g_norm_e[i]) i++;
        if (i == na) {
            printf("CONFORMANCE[%s]: PASS (%ld normalized bytes)\n", name, na);
            return;
        }
    }

    printf("CONFORMANCE[%s]: FAIL (normalized: expected %ld bytes, actual %ld). Diff:\n", name, ne, na);
    printf("  git diff --no-index %s %s\n", exp_file, act_file);
}

static void conformance_check(void) {
    run_conformance("syntax", "test/cases/syntax.text", "test/cases/syntax.expected.html");
    run_conformance("tahoe",  "test/cases/tahoe.text",  "test/cases/tahoe.expected.html");
}

// =============================================================================
// Test Runner
// =============================================================================

int run_all_tests(void) {
    int failed = 0;
    
    failed += test_string_eq();
    failed += test_string_slice();
    failed += test_string_trim();
    failed += test_string_starts_with();
    failed += test_string_ends_with();
    failed += test_string_find_char();
    failed += test_char_classification();
    
    // Parser tests
    failed += test_parser_basic();
    failed += test_html_rendering();
    failed += test_multiline_paragraph();
    failed += test_setext_header();
    failed += test_horizontal_rule();
    failed += test_blockquote();
    failed += test_blockquote_multiparagraph();
    failed += test_blockquote_with_code();
    failed += test_list();
    failed += test_code_block();
    failed += test_emphasis();
    failed += test_code_span();
    failed += test_strong_emphasis();
    failed += test_html_block();
    failed += test_nested_list_links();
    failed += test_multiline_code_block();
    failed += test_quotes_not_escaped();
    failed += test_reference_link();

    return failed;
}

int main(void) {
    int failed = run_all_tests();
    conformance_check(); // informational; does not affect exit status yet
    if (failed) {
        fprintf(stderr, "\n=== %d tests FAILED ===\n", failed);
        return 1;
    }
    printf("=== All tests PASSED ===\n");
    return 0;
}

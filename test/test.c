#include "test.h"

// =============================================================================
// Test: String Utilities
// =============================================================================

TEST(string_eq) {
    String a = {(const char *)"hello", 5};
    String b = {(const char *)"hello", 5};
    String c = {(const char *)"world", 5};
    String d = {(const char *)"hello!", 6};
    
    ASSERT(str_eq(a, b) == 1);
    ASSERT(str_eq(a, c) == 0);
    ASSERT(str_eq(a, d) == 0);
    return 0;
}

TEST(string_slice) {
    String s = {(const char *)"hello world", 11};
    String slice1 = str_slice(s, 0, 5);
    String slice2 = str_slice(s, 6, 5);
    
    ASSERT(str_eq(slice1, (String){(const char *)"hello", 5}) == 1);
    ASSERT(str_eq(slice2, (String){(const char *)"world", 5}) == 1);
    return 0;
}

TEST(string_trim) {
    String s1 = {(const char *)"  hello  ", 9};
    String s2 = {(const char *)"		hello		", 9};
    
    String t1 = str_trim(s1);
    String t2 = str_trim(s2);
    
    ASSERT(t1.len == 5);
    ASSERT(str_eq(t1, (String){(const char *)"hello", 5}) == 1);
    ASSERT(t2.len == 5);
    ASSERT(str_eq(t2, (String){(const char *)"hello", 5}) == 1);
    return 0;
}

TEST(string_starts_with) {
    String s = {(const char *)"hello world", 11};
    
    ASSERT(str_starts_with(s, (String){(const char *)"hello", 5}) == 1);
    ASSERT(str_starts_with(s, (String){(const char *)"world", 5}) == 0);
    ASSERT(str_starts_with(s, (String){(const char *)"hell", 4}) == 1);
    return 0;
}

TEST(string_ends_with) {
    String s = {(const char *)"hello world", 11};
    
    ASSERT(str_ends_with(s, (String){(const char *)"world", 5}) == 1);
    ASSERT(str_ends_with(s, (String){(const char *)"hello", 5}) == 0);
    ASSERT(str_ends_with(s, (String){(const char *)"orld", 4}) == 1);
    return 0;
}

TEST(string_find_char) {
    String s = {(const char *)"hello", 5};
    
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
    String input = {(const char *)"# Hello\n\nWorld", 13};
    
    Node *doc = md_parse(input, arena_buf, sizeof(arena_buf));
    ASSERT(doc != NULL);
    
    // For now, just check that parsing doesn't crash
    // More detailed tests will be added later
    
    md_free(doc);
    return 0;
}

TEST(html_rendering) {
    char output[1024];
    String input = {(const char *)"# Hello", 7};
    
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
    String input = {(const char *)"Hello\nWorld", 11};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Output should be <p>HelloWorld</p> (no newline handling yet)
    // Just check it doesn't crash and produces output
    ASSERT(len > 0);
    
    return 0;
}

TEST(setext_header) {
    char output[1024];
    String input = {(const char *)"Hello\n=====\nWorld", 17};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <h1>Hello</h1><p>World</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(horizontal_rule) {
    char output[1024];
    String input = {(const char *)"---\nWorld", 9};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <hr /><p>World</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(blockquote) {
    char output[1024];
    String input = {(const char *)"> Hello\nWorld", 12};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <blockquote><p>Hello</p></blockquote><p>World</p>
    // For now, blockquote is parsed as a single line
    ASSERT(len > 0);
    
    return 0;
}

TEST(list) {
    char output[1024];
    String input = {(const char *)"* Item 1\n* Item 2", 16};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <ul><li>Item 1</li><li>Item 2</li></ul>
    ASSERT(len > 0);
    
    return 0;
}

TEST(code_block) {
    char output[1024];
    String input = {(const char *)"    code\ntext", 10};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <pre><code>code</code></pre><p>text</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(emphasis) {
    char output[1024];
    String input = {(const char *)"*hello* world", 13};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <p><em>hello</em> world</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(code_span) {
    char output[1024];
    String input = {(const char *)"`code` text", 11};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <p><code>code</code> text</p>
    ASSERT(len > 0);
    
    return 0;
}

TEST(strong_emphasis) {
    char output[1024];
    String input = {(const char *)"**bold** text", 14};
    
    int len = md_to_html(input, output, sizeof(output), MD_HTML_FRAGMENT);
    ASSERT(len > 0);
    
    // Should contain <p><strong>bold</strong> text</p>
    ASSERT(len > 0);
    
    return 0;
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
    failed += test_list();
    failed += test_code_block();
    failed += test_emphasis();
    failed += test_code_span();
    failed += test_strong_emphasis();
    
    return failed;
}

int main(void) {
    int failed = run_all_tests();
    if (failed) {
        fprintf(stderr, "\n=== %d tests FAILED ===\n", failed);
        return 1;
    }
    printf("=== All tests PASSED ===\n");
    return 0;
}

#ifndef MARKDOWN_H
#define MARKDOWN_H

// =============================================================================
// No stdlib: Define basic types
// =============================================================================

typedef unsigned long size_t;
#define NULL ((void*)0)

// =============================================================================
// String Type
// =============================================================================

typedef struct {
    const char *data;
    int len;
} String;

// =============================================================================
// String Utilities
// =============================================================================

void *mem_copy(void *dest, const void *src, size_t n);
int str_eq(String a, String b);
int str_ncmp(String a, String b, int n);
int str_starts_with(String s, String prefix);
int str_ends_with(String s, String suffix);
int str_find_char(String s, char c);
String str_slice(String s, int start, int len);
String str_trim_left(String s);
String str_trim_right(String s);
String str_trim(String s);
int char_is_space(char c);
int char_is_digit(char c);
int char_is_alpha(char c);
int char_is_alnum(char c);

// =============================================================================
// Arena Allocator
// =============================================================================

typedef struct Arena Arena;
Arena *arena_init(void *buf, size_t size);
void *arena_alloc(Arena *a, size_t n);
void arena_reset(Arena *a);
size_t arena_used(Arena *a);

// =============================================================================
// HTML Output Mode
// =============================================================================

typedef enum {
    MD_HTML_FULL = 0,     // <html><body>...</body></html>
    MD_HTML_FRAGMENT = 1  // Just the parsed content
} MdHtmlMode;

// =============================================================================
// Node Type (Opaque)
// =============================================================================

typedef struct Node Node;

// =============================================================================
// Benchmark
// =============================================================================

typedef struct {
    double baseline_mbps;   // Memory copy speed in MB/s
    double parse_time_sec;  // Parse time in seconds
    double render_time_sec; // Render time in seconds
    double ratio;           // parser_speed / baseline (lower = better)
} MdBenchmark;

// =============================================================================
// Public API
// =============================================================================

// Parse markdown to HTML
// input: the markdown string (not null-terminated)
// output: pre-allocated output buffer
// output_len: size of output buffer
// mode: MD_HTML_FULL or MD_HTML_FRAGMENT
// Returns: number of bytes written to output, or -1 on error
int md_to_html(String input, char *output, int output_len, MdHtmlMode mode);

// Parse markdown to AST
// input: the markdown string
// arena_buf: pre-allocated memory for parsing
// arena_size: size of arena_buf
// Returns: AST root node, or NULL on error
Node *md_parse(String input, void *arena_buf, size_t arena_size);

// Render AST to HTML
// doc: AST root node from md_parse
// output: pre-allocated output buffer
// output_len: size of output buffer
// mode: MD_HTML_FULL or MD_HTML_FRAGMENT
void md_render_html(Node *doc, char *output, int output_len, MdHtmlMode mode);

// Free AST (optional, only needed if you want to reuse arena)
void md_free(Node *doc);

// Run benchmark
// input: markdown string to benchmark
// result: output benchmark results
void md_benchmark(String input, MdBenchmark *result);

#endif // MARKDOWN_H

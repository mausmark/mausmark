# opencode Agent Instructions

## Project: Markdown Parser in C (no stdlib)

### Build
```bash
./build.sh
```

### Test
```bash
./markdown_test
```

### Strict Mode (Lint + Sanitize)
```bash
CC=clang SANITIZE=1 WERROR=1 ./build.sh
```

---

### Key Constraints
- **No stdlib**: Do not use `malloc`, `printf`, `memcpy`, `strcpy`, etc.
- **String type**: `typedef struct { const char *data; int len; } String;`
- **Memory**: User provides arena buffer; bump-pointer only
- **AST**: Fully exposed for manipulation; supports custom extensions
- **Inline tags**: Unclosed tags implicitly close at block boundaries
- **Performance**: Target <10x memory copy speed

### File Structure
```
.
├── AGENTS.md      # This file
├── build.sh       # Build script
├── markdown.h     # Public API
├── markdown.c     # Core implementation
└── test/
    ├── test.h     # Test utilities
    ├── test.c     # Test runner + benchmark
    └── cases/      # Test markdown files
```

### Custom Extensions
- Curly braces `{}` are reserved for custom functionality
- AST is mutable - traverse and modify as needed
- Use `NODE_CUSTOM` for extension nodes

---

## Backlog

North-star: make the `syntax_doc` conformance test (in `test/test.c`, currently informational)
match the curated golden `test/cases/syntax.expected.html`. Items below drive toward that.

### Goals / features
- **SmartyPants-like typography**: curly quotes `“ ” ‘ ’`, em/en-dashes, ellipses. Dominant
  systemic divergence from the curated golden. Decide: emit it, or de-SmartyPants the golden.
- **Multi-line blockquotes** (#5): blockquotes are still single-line — each `>` line becomes
  its own `<blockquote>`. Should collect consecutive `>` lines into one blockquote and parse
  the stripped content as blocks (inner `<p>`s). Dominant remaining structural diff.
- **SmartyPants** (deferred by decision): curly quotes, em/en-dashes, ellipses. ~half the
  remaining normalized diff. Decide later: emit in engine, or de-SmartyPants the golden.
- Automatic links (`<http://…>`, `<email>`), images with title attribute, HTML entities,
  ordered vs unordered lists (`<ol>` vs `<ul>`), multi-paragraph list items.
- **Whitespace granularity** (deferred strictness): trailing `\n` at document end, internal
  newlines inside `<ul>`/`<blockquote>`. Conformance compares under tag-boundary normalization,
  so this is informational.

Conformance workflow: `./build.sh` writes normalized, one-token-per-line snapshots to
`/tmp/mm_expected.txt` and `/tmp/mm_actual.txt`; inspect with
`git diff --no-index /tmp/mm_expected.txt /tmp/mm_actual.txt`.

Done: HTML block passthrough; top-level `\n\n` separation; inline-parsed + nested lists with
inline links; reference-style links + link definitions; paragraph line-joining; multi-line
indented code blocks; `"` no longer escaped in body text (only attributes); fixed missing
closing `"` in `<a href>`; arena allocations now aligned (UBSan); golden keeps header ids;
conformance metric is tag-boundary-normalized git diff.

### Known bugs (from code review; numbering matches plan Pass 1)
- #4 emphasis flanking uses `text.data[start-1]` instead of the char just before the delimiter.
- #5 blockquote/list/code are single-line / first-line only; no inline parsing inside list items;
  blockquote content not wrapped in `<p>`.
- #6 dead code: `StringBuilder`/`SbChunk`, `ParserInput`, unused `Parser` inline-state fields.
- #7 `md_render_html` truncates silently on a short buffer; no NUL on exact-full buffer.

(#1 inline-dropped, #2 double-read dispatch, #3 wrong literal lengths fixed in Pass 3.)

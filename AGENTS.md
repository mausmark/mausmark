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
- **Reference-style links** (`[text][id]`, `[text][]`, `[id]`) + link reference definitions
  (`[id]: url "title"`). Current conformance divergence (normalized offset ~1414): a reference
  link renders as literal `[see the source...][src]` instead of `<a href="...">`. Needs a
  document-global pass to collect definitions before resolving references.
- Automatic links (`<http://…>`, `<email>`), images with title attribute, HTML entities,
  ordered vs unordered lists (`<ol>` vs `<ul>`), multi-paragraph list items / blockquotes.
- **Whitespace granularity** (deferred strictness): trailing `\n` at document end, internal
  newlines inside `<ul>`/`<blockquote>`. The conformance check now compares under
  tag-boundary normalization, so this is informational rather than blocking.

Done: HTML block passthrough; top-level `\n\n` separation; inline-parsed + nested lists with
inline links; fixed missing closing `"` in `<a href>` rendering; conformance metric switched
to tag-boundary normalization.

### Known bugs (from code review; numbering matches plan Pass 1)
- #4 emphasis flanking uses `text.data[start-1]` instead of the char just before the delimiter.
- #5 blockquote/list/code are single-line / first-line only; no inline parsing inside list items;
  blockquote content not wrapped in `<p>`.
- #6 dead code: `StringBuilder`/`SbChunk`, `ParserInput`, unused `Parser` inline-state fields.
- #7 `md_render_html` truncates silently on a short buffer; no NUL on exact-full buffer.

(#1 inline-dropped, #2 double-read dispatch, #3 wrong literal lengths fixed in Pass 3.)

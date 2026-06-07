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

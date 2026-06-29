# Mausmark

A fast, dependency-free Markdown parser.
Produces a tree of the document, leaving most of peculiarities to renderer.

-   The core is freestanding C (`-ffreestanding`): no `malloc`, `printf`,
    `memcpy`, or `string.h`. Memory comes from a single caller-provided arena,
    bump-allocated.
-   One pass: parses to an AST and renders to the output buffer, no per-node
    allocation. ~1 GB/s on a syntax-dense fixture (M3 Pro); see
    [Performance](#performance).
-   Single translation unit, no build system or link step. The same source
    compiles to native or `wasm32`.

## Quick start

    ./build.sh cli                 # builds ./mausmark
    ./mausmark README.md           # markdown file -> HTML on stdout
    cat README.md | ./mausmark     # or read stdin
    ./mausmark format file.md      # reformat markdown ->  markdown

Default output is an HTML fragment; `--full` emits a complete document.

## Decisions & divergences

The project has started as a simple Markdown tool. It became clear that
there’s no use of the parser that doesn’t recognise some features that are
commonly associated with Markdown.
Currently the project targets some complience with CommonMark spec.
Current intentional choicesand gaps:

-   **Backslash escapes** use original Markdown’s set (``\ ` * _ { } [ ] ( ) # + - . !``),
    not CommonMark’s full ASCII-punctuation set. A backslash before any other byte
    is a literal backslash.
-   **Fenced code** uses backtick fences only (` ``` `, ≥3) starting at column 0 —
    no `~~~` fences and no leading-space indentation. The info string (language)
    after an opening fence is recognized but discarded.
-   **Reference links are resolved by the renderer, not the parser.** The parser
    emits a link/image node carrying only the reference label and style; the HTML
    renderer looks the label up against the document's definitions and, when there
    is no match, emits the literal source text (`[text]`, `[text][id]`, `[text][]`).
-   **Blockquote marker** consumes `>` plus up to 3 following spaces (so the 4-column
    `>   ` marker round-trips); indented code inside a quote therefore needs
    `>` + 3 + 4 spaces of indent rather than CommonMark's `>` + 1 + 4.
-   **Paragraph continuation lines** are left-trimmed (CommonMark behavior) — leading
    whitespace on wrapped lines is not content.
-   **Whitespace after a block marker** (1–3 spaces) is normalized away in the AST.

## TODO:

-   make `md_render_html` CommonMark-exact and wire the spec suite as a test gate;
-   resolve reference-link labels in the Telegram (`md_render_tgmd`) and WASM DOM
    (`md_flatten_dom`) renderers — only `md_render_html` resolves today, so those
    paths emit an empty url for reference links;
-   support leading whitespace before ordered-list numbers so items align by the
    dot (` 9.` / `10.`).

## Embedding

The parser is a freestanding core plus an OS layer that provisions memory. One
consumer source compiles as a single translation unit (unity build); the core
inlines into it.

### Convenience API (hosted)

Include `os.c` — it pulls in `markdown.c` and provides `md_to_html`, which mmaps
a worst-case arena, parses, renders, and frees it.

    #include "os.c"
    
    String input = { (u8 *)src, src_len };       // not null-terminated
    int n = md_to_html(input, out, out_cap, MD_HTML_FRAGMENT);
    // n = bytes written to out, or -1 on error

### Core API (caller-provided arena)

The core takes an arena and returns the AST. `md_parse` bump-allocates from the
arena; `md_render_html` writes to the output buffer.

    #include "markdown.h"
    
    Node *doc = md_parse(input, arena_buf, arena_size);  // NULL on error
    md_render_html(doc, out, out_cap, MD_HTML_FRAGMENT);
    md_free(doc);                                        // no-op; kept for stability

The `Node` type is exposed in `markdown.h` and the tree is mutable between parse
and render. Curly braces `{}` in the input are reserved for `NODE_CUSTOM`
extension nodes.

`String` is a length-delimited slice, not a C string:

    typedef struct { u8 *data; isize len; } String;

### WebAssembly

`wasm.c` is a sibling OS layer (no mmap) that builds to a freestanding
`wasm32` module — see `web/` for a browser demo.

    ./build.sh wasm                # -> web/mausmark.wasm

The build uses Homebrew `llvm` + `lld` (Apple clang ships no wasm backend);
override with `WASM_CC` / `WASM_LD_DIR`.

## Building

`build.sh` is the whole build system. Each target is one `gcc`/`clang`
invocation; there is no library to install.

    ./build.sh test                # build + run the test harness
    ./build.sh bench [input-file]  # build + run the benchmark (default: syntax fixture)
    ./build.sh cli                 # build ./mausmark
    ./build.sh wasm                # build web/mausmark.wasm

Strict mode (lint + Address/UB sanitizers, warnings as errors):

    CC=clang SANITIZE=1 WERROR=1 ./build.sh test

## Performance

The benchmark times parse+render over a cache-resident input and reports
throughput plus the ratio against a libc `memcpy` of the same bytes. Numbers
are informational (single machine, M3 Pro, sanitizer-free builds).

| Input                               | parse+render | vs memcpy |
|-------------------------------------|-------------:|----------:|
| `syntax.text` (27 KB, syntax-dense) |   ~1.18 GB/s |      ~66× |
| `mobydick.md` (1.2 MB, prose)       |   ~3.88 GB/s |      ~21× |

For context, a one-off run against cmark 0.31.2 on the same harness measured
~8–18× faster across fixtures — though cmark allocates and frees its AST per
call while this bench reuses one arena, so part of that gap is allocation, not
parsing.

The project's target is <10× memcpy; the syntax-dense fixture is ~66×
currently. Render is ~22–32% of parse+render time; the AST node is 48 bytes.

## Status

Pre-alpha. Actively developed. Project page with demo: https://myshkin.eu/mausmark

## License

MIT. See [LICENSE](LICENSE).


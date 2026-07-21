# Mausmark

A fast, dependency-free Markdown parser in C.

It parses Markdown into a document tree and ships a renderer for HTML.

## Why

-   **No dependencies.** The core uses no C standard library and no OS calls:
    no hidden allocations, no I/O. All memory comes from a single
    caller-provided arena, so the caller controls where memory lives and how
    much is used, and the parser runs anywhere a C function can be called —
    including `wasm32` with no runtime shims.
-   **No build system** Single translation unit, one compiler invocation,
    no build system or link step. The same source compiles to native or wasm.
-   **Fast.** A typical web article (~10 KB) parses and renders in ~6.9 µs;
    a book (Moby-Dick, 1.2 MB) in ~0.32 ms on an M3 Pro. See
    [Performance](#performance).

## Quick start

    ./build.sh cli                 # builds ./mausmark
    ./mausmark README.md           # markdown file -> HTML on stdout
    cat README.md | ./mausmark     # or read stdin
    ./mausmark format file.md      # reformat markdown -> markdown

Default output is an HTML fragment; `--full` emits a complete document.

## Decisions & divergences

Mausmark aims to be mostly compatible with CommonMark. It’s leaning towards the
original Markdown and uses curly brakets to allow for custom functionality. Here
are some of intentional divergences:

-   **Backslash escapes** use original Markdown’s set (``\ ` * _ { } [ ] ( ) # + - . !``),
    not CommonMark’s full ASCII-punctuation set. A backslash before any other
    byte is a literal backslash.
-   **Fenced code** uses backtick fences only (` ``` `, ≥3) — no `~~~`
    fences. A fence cannot be indented: it must start at the beginning of the
    line’s content (blockquote markers may precede it, so fences work inside
    blockquotes, but not inside list items, where content is indented). The
    info string (language) after an opening fence is ignored.
-   **Reference links are resolved by the renderer, not the parser.** The
    parser emits a link/image node carrying the reference label and which
    source form it was written in (`[text]`, `[text][id]`, or `[text][]`);
    renderers look the label up against the document’s definitions and, when
    there is no match, use the source form to emit the literal source text.
-   **Paragraph continuation lines** are left-trimmed (CommonMark behavior) —
    leading whitespace on wrapped lines is not content.
-   **Whitespace after a block marker** (1–3 spaces) is normalized away in
    the AST.

Known limits:

-   Inputs are limited to 4 GB (offsets are 32-bit by design).
-   The HTML renderer allocates its scratch into the parse arena, so parse
    and render currently share one arena’s lifetime and budget.
-   No tables yet.

TODO:

-   Recheck `md_flatten_arena` throughput on `mobydick-hard.md`: one
    before/after run showed a ~4.4% drop while parse-and-render stayed flat.

## Embedding

The API is not settled yet; embedding docs will come once it is. For now the
public surface is `src/parser.h`, and the consumer roots (`src/mausmark.c`,
`src/wasm.c`, `test/test.c`) show the include layout.

## Building

`build.sh` is the whole build system. Each target is one `gcc`/`clang`
invocation; there is no library to install.

    ./build.sh test                # build + run the test harness
    ./build.sh bench [input-file]  # build + run the benchmark (default: mobydick.md)
    ./build.sh cli                 # build ./mausmark
    ./build.sh wasm                # build web/mausmark.wasm (browser demo in web/)

The wasm target uses Homebrew `llvm` + `lld` (Apple clang ships no wasm
backend); override with `WASM_CC` / `WASM_LD_DIR`.

Strict mode (lint + Address/UB sanitizers, warnings as errors):

    CC=clang SANITIZE=1 WERROR=1 ./build.sh test

## Performance

Measured on an M3 Pro over cache-resident inputs (`./build.sh bench <file>`
reproduces; sanitizer-free build, median of 5).

| Input                                           | to AST   | to HTML | vs memcpy |
|-------------------------------------------------|---------:|--------:|----------:|
| `mobydick.md` (1.2 MB, prose ~183 B/line)       | 5.6 GB/s | 3.6 GB/s (~0.32 ms) | ~21× |
| `mobydick-hard.md` (1.2 MB, wrapped ~62 B/line) | 3.9 GB/s | 2.6 GB/s (~0.45 ms) | ~31× |

A typical web article (~10 KB, link/refdef-dense) parses and renders at
~1.5 GB/s (~6.9 µs).

The wasm build runs at roughly two-thirds of native speed: parsing the same
fixtures to a DOM-ready tree in V8 (Node, same machine) runs at ~2.5 and
~1.7 GB/s.

## Status

Pre-alpha: actively developed, API not yet stable. Correctness is exercised
by a fixture test suite (`./build.sh test`), also run under Address/UB
sanitizers (see strict mode above).
Project page with a live browser demo: https://myshkin.eu/mausmark

## License

MIT. See [LICENSE](LICENSE).

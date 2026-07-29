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
-   **Fast.** A real-world article (~7 KB) parses and renders in ~4 µs; a book
    (Moby-Dick, 1.2 MB) in ~0.33 ms on an M3 Pro. See
    [Performance](#performance).

## Quick start

    ./build.sh cli                 # builds ./mausmark
    ./mausmark README.md           # markdown file -> HTML on stdout
    cat README.md | ./mausmark     # or read stdin
    ./mausmark format file.md      # reformat markdown -> markdown

Default output is an HTML fragment; `--full` emits a complete document.

## npm package

The alpha npm package exposes the parser's indexed AST without imposing a
renderer. It is ESM-only and includes TypeScript declarations.

    npm install mausmark@alpha

Initialize WebAssembly once, then parsing is synchronous:

```ts
import {createParser, ListFlags, NodeType} from 'mausmark'

const parser = await createParser()
const doc = parser.parse('# Hello\n\n1. one\n2. two')
const escapeHtml = (value: string) => value
  .replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;')

function render(index: number): string {
  const children = () => [...doc.children(index)].map(render).join('')
  switch (doc.type(index)) {
    case NodeType.DOC:
    case NodeType.SPAN:
      return children()
    case NodeType.HEADER:
      return `<h${doc.level(index)}>${children()}</h${doc.level(index)}>`
    case NodeType.PARAGRAPH:
      return `<p>${children()}</p>`
    case NodeType.LIST: {
      const tag = doc.flags(index) & ListFlags.ORDERED ? 'ol' : 'ul'
      return `<${tag}>${children()}</${tag}>`
    }
    case NodeType.LIST_ITEM:
      return `<li>${children()}</li>`
    case NodeType.TEXT:
      return escapeHtml(doc.text(index))
    default:
      return children()
  }
}

const html = render(0)
```

`MausmarkDocument` is a compact, JS-owned snapshot: parsing another document
does not invalidate it. Nodes are addressed by integer index. `children(index)`
iterates direct content children and hides the internal URL/title/label field
nodes; `subtreeEnd(index)` exposes the preorder boundary for lower-level walks.
`joinedText(index)` assembles chunked code span, code block, and image content,
and `link(index)` returns a link's raw URL, title, label, and reference style.
Reference resolution remains renderer policy and is not performed by the core
package.

The alpha supports Node.js 22.14+ and modern browsers with WebAssembly SIMD.
Inputs are limited to 64 MiB and parser arena growth to 512 MiB. The API and AST
helpers may change between alpha releases.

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

-   A link url/title/label that spans a soft-wrap seam renders empty, so a
    multi-line reference definition fails its lookup. Now that these are child
    nodes they could carry the value as several chunks, the way link text
    already does.

## Embedding

The API is not settled yet; embedding docs will come once it is. For now the
public surface is `src/parser.h`, and the consumer roots (`src/mausmark.c`,
`src/wasm.c`, `test/test.c`) show the include layout.

## Building

`build.sh` is the whole build system. Each target is one `gcc`/`clang`
invocation; there is no library to install.

    ./build.sh test                # build + run the test harness
    ./build.sh spec                # CommonMark conformance (gated; needs node)
    ./build.sh bench [input-file]  # build + run the benchmark (default: mobydick.md)
    ./build.sh cli                 # build ./mausmark
    ./build.sh wasm                # build web/mausmark.wasm (browser demo in web/)
    ./build.sh wasm-core           # build dist/mausmark.wasm (AST-only npm artifact)
    ./build.sh wasm-check          # SIMD vs scalar wasm + JS-DOM equivalence
    npm test                       # build and test the npm package + its types

On macOS, the wasm targets use Homebrew `llvm` + `lld` (Apple clang ships no
wasm backend). Elsewhere they use `clang` + `wasm-ld`; override with `WASM_CC`
/ `WASM_LD_DIR`.

Strict mode (lint + Address/UB sanitizers, warnings as errors):

    CC=clang SANITIZE=1 WERROR=1 ./build.sh test

## Performance

Measured on an M3 Pro over cache-resident inputs (`./build.sh bench <file>`
reproduces; sanitizer-free build, median of 5).

| Input                                                | to AST   | to HTML             | vs memcpy |
|------------------------------------------------------|---------:|--------------------:|----------:|
| `mobydick.md` (1.2 MB, prose ~183 B/line)            | 5.2 GB/s | 3.5 GB/s (~0.33 ms) |      ~22× |
| `mobydick-hard.md` (1.2 MB, wrapped ~62 B/line)      | 4.2 GB/s | 2.6 GB/s (~0.44 ms) |      ~30× |
| 10 real articles, mean 6.8 KB (link/ref-heavy)       | 2.3 GB/s | 1.6 GB/s (~4.2 µs)  |      ~51× |

Sizing the arena: the document is 16 B per node — 130 KB for Moby-Dick's 8346
nodes, ~0.1× the input. Total arena use after parse and render is ~0.8× the input
for a book and ~1.3× for a small article.

The wasm build runs at ~0.55–0.65× native speed, on every input tested.

## Status

Alpha: actively developed, API not yet stable. Correctness is exercised
by a fixture test suite (`./build.sh test`), also run under Address/UB
sanitizers (see strict mode above).
Project page with a live browser demo: https://myshkin.eu/mausmark

## License

MIT. See [LICENSE](LICENSE).

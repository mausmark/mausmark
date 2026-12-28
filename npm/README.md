# Mausmark for JavaScript

Use `mausmark` to build an outline, highlight Markdown in an editor or
write a renderer. Pass a string to `parse()` and you get a syntax tree
with ranges back into the original text.

The package includes the compiled WebAssembly parser and TypeScript
declarations. It runs in Node.js, Bun, Deno and browsers with no runtime
dependencies.

[Inspect a syntax tree](https://myshkin.eu/mausmark/parser) · [Release
notes](https://github.com/mausmark/mausmark/blob/main/RELEASE-NOTES.md)

## Install

    npm install mausmark

Mausmark requires WebAssembly SIMD.

-   **Node.js:** use 22.14 or newer.
-   **Deno:** grant read access to the bundled `mausmark.wasm` file.
-   **Browsers:** make sure your bundler includes `mausmark.wasm` as an
    asset and preserves the URL used to load it.

## Quick start

To print an outline, save this as `outline.mjs` and run
`node outline.mjs`:

    import {createParser, NodeType} from "mausmark";

    const parser = await createParser();
    const doc = parser.parse("# Notes\n\n## Reading\n\n## Writing");

    for (let i = 0; i < doc.nodeCount; i++) {
        if (doc.type(i) === NodeType.HEADING) {
            console.log(doc.level(i), doc.joinedText(i));
        }
    }
    // 1 Notes
    // 2 Reading
    // 2 Writing

`createParser()` loads the WebAssembly module asynchronously. Reuse the
parser across documents. `parse()` takes a Markdown string and returns a
document synchronously. Earlier documents stay valid after the next
call. The input limit is 64 MiB in UTF-8.

## Dialects and extensions

The default dialect is Markdown with brace spans and custom blocks. Pass
`Dialect.COMMONMARK` as the second argument to `parse()` for
CommonMark 0.31.2.

Both dialects enable pipe tables by default. Use `ParseMode.NO_TABLE` to
disable them. Wikilinks (including embeds) and math (inline and display)
are opt-in. Here’s how to combine options with `|` using the parser from
the quick start:

    import {Dialect, ParseMode} from "mausmark";

    const mode = Dialect.COMMONMARK | ParseMode.WIKILINK | ParseMode.MATH;
    const notes = parser.parse("See [[Notes|the proof]] for $x^2$.", mode);

Mausmark matches [649 of 652 CommonMark
examples](https://github.com/mausmark/mausmark/blob/main/DEVELOPING.md#commonmark-coverage).
The remaining three depend on reference link resolution, which is left
to the renderer. GitHub-style task lists and strikethrough are unsupported.
See the [wikilink and math syntax
rules](https://github.com/mausmark/mausmark/blob/main/DEVELOPING.md#opt-in-syntax).

## Reading the tree

Each node has an integer index from `0` (the root) to
`doc.nodeCount - 1`. Parents come before their descendants. Scan all
nodes as above, or use `doc.children(0)` to visit just the top-level
blocks.

-   `doc.type(i)` identifies the node. For `NodeType.HEADING`,
    `doc.level(i)` gives the heading depth.
-   `doc.children(i)` iterates direct content children, skipping link
    metadata. `doc.subtreeEnd(i)` gives the first index past the
    subtree.
-   `doc.text(i)` reads the node’s own source text. `doc.joinedText(i)`
    joins its immediate text chunks. For a heading like `# Read *this*`,
    walk the children to include the emphasized word.
-   `doc.link(i)` returns raw fields such as the URL, title and
    reference label for links and images. For wikilinks, `url` holds the
    target name.
-   `doc.offset(i)` and `doc.length(i)` locate the node’s text.
    `doc.blockRange(i)` returns `{start, end}` for the whole block,
    including Markdown syntax, or `undefined` if the node has no block
    range.

Offsets and lengths count UTF-8 bytes. Range ends are exclusive. For
example, `# Café` spans bytes `0` to `7` because `é` takes two bytes. To
[extract a source
range](https://github.com/mausmark/mausmark/blob/main/DEVELOPING.md#javascript-source-ranges),
slice the UTF-8 bytes before decoding them.

See the [TypeScript
API](https://github.com/mausmark/mausmark/blob/main/npm/src/core.ts) for
node-specific values such as list flags and table alignment.

## Writing a renderer

The npm package leaves rendering to you. For a browser example, copy
[dom-example.js](https://github.com/mausmark/mausmark/blob/main/npm/dom-example.js)
from `node_modules/mausmark/` into your project. With an `<article>`
element on the page, render the document from the first example:

    import {renderToDom} from "./dom-example.js";

    renderToDom(doc, document.querySelector("article"));

The parser leaves reference links unresolved. Your renderer can use
`normalizeReferenceLabel` from `mausmark/references` to match labels to
definitions.

**The example passes URLs through unchecked.** Before rendering
untrusted input, restrict URL schemes and sanitize any raw HTML you
emit.

## Performance

The WebAssembly module is 74.5 KiB (33.1 KiB gzip, 29.1 KiB Brotli) with
Clang 23.1.7. The table shows parsing throughput after warmup on an
Apple M3 Pro with Node.js 26.14.0 and Bun 1.4.5.

| Input                    | Node (GB/s) | Bun (GB/s) |
| ------------------------ | ----------: | ---------: |
| Moby-Dick (1.2 MB)       |        5.80 |       7.58 |
| Line-wrapped Moby-Dick   |        3.51 |       4.64 |
| Pro Git (9 chapters)     |        2.05 |       2.70 |
| curl docs (910 files)    |        0.70 |       0.80 |
| tldr pages (5,519 files) |        0.45 |       0.54 |

The two Moby-Dick inputs and Pro Git use Markdown; curl and tldr use
CommonMark. Each figure is the median of three runs, each reporting the
median of five samples with preloaded UTF-8 input and reused parser
memory. These timings exclude initialization, input encoding and
copying, snapshot copying, and rendering. See the [benchmark
methodology](https://github.com/mausmark/mausmark/blob/main/benchmark/README.md#wasm-build-experiments).

## Support

Before 1.0, minor releases may change the API. [Report a bug or request
a feature](https://github.com/mausmark/mausmark/issues) · [Report a
vulnerability
privately](https://github.com/mausmark/mausmark/blob/main/SECURITY.md)

## License

[MIT](https://github.com/mausmark/mausmark/blob/main/LICENSE). Separate
notices apply to [Unicode
data](https://github.com/mausmark/mausmark/blob/main/UNICODE-LICENSE.txt)
and [HTML
entities](https://github.com/mausmark/mausmark/blob/main/HTML-LICENSE.txt).

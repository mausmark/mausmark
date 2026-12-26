# Mausmark

Mausmark is a renderer-agnostic Markdown parser compiled to WebAssembly.
It parses source into a syntax tree you can inspect or render yourself.

[Project page and demo](https://myshkin.eu/mausmark) · [Release
notes](RELEASE-NOTES.md)

Pre-1.0: minor versions may change the API.

## Install

    npm install mausmark

Requires Node.js 22.14+ or a modern browser with WebAssembly SIMD.
Browser bundlers must emit the package-relative `.wasm` asset.

## Usage

    import {createParser, Dialect, NodeType, ParseMode} from "mausmark";
    
    const parser = await createParser();
    const doc = parser.parse("# Hello\n\nThis is **Mausmark**.");
    
    for (let i = 0; i < doc.nodeCount; i++) {
        if (doc.type(i) === NodeType.HEADING) {
            console.log(doc.joinedText(i)); // "Hello"
        }
    }

Initialize the parser once. Each `parse()` call is synchronous and
returns an independent snapshot. Input is limited to 64 MiB, and the
parser arena is capped at 512 MiB.

## Dialects

Pipe tables are enabled by default in both Markdown and CommonMark.
Disable them with the `ParseMode.NO_TABLE` flag. Other GFM features such
as task lists and strikethrough are not supported.

The default Markdown dialect also supports brace syntax. A single-line
`BRACE_SPAN` such as `{text **bold**}` exposes both its raw interior and
parsed inline children. A `{` alone on a line opens a raw custom block,
closed by a `}` line.

Pass `Dialect.COMMONMARK` as the second argument to `parse()` for
CommonMark 0.31.2. Braces are ordinary text in this dialect. Mausmark
matches 649 of 652 spec examples; the remaining three depend on
resolving reference links during parsing.

Wikilinks and math are off by default in both dialects. Combine flags
with `|` to enable either or both for a single parse:

    const mode = Dialect.COMMONMARK | ParseMode.WIKILINK | ParseMode.MATH;
    const doc = parser.parse("See [[Notes|the proof]] for $x^2$.", mode);

### Wikilinks

Pass `ParseMode.WIKILINK`, alone or combined with a dialect, to parse
`[[target]]`, `[[target|display *text*]]`, and `![[embed]]`:

    const doc = parser.parse(markdown, Dialect.COMMONMARK | ParseMode.WIKILINK);

On a `WIKILINK` node, `link(index).url` is the target as written: a note
name for your app to resolve, not a URL. `level(index)` is `1` for an
embed. The children hold the display text, and `text(index)` the whole
raw interior. `[[target|]]` has no children, so show its target.

A wikilink ends at the first `]]` on the same line. Inside a table cell,
write the separator as `\|`. Escape the opening bracket (`\[[Notes]]`)
to keep literal brackets. With the flag on, `array[[0]]` contains a link.

### Math

Pass `ParseMode.MATH` to parse `$inline$` and `$$display$$` math. A
`MATH` node keeps its source untouched: `joinedText(index)` returns it
without the dollar signs, and `level(index)` is `1` for display math.
Pass both to a library such as KaTeX or MathJax.

`$5 and $10` stays text: a space or tab just inside either single `$`
prevents a match, as does a digit after the closer. Write `\$` for a
literal dollar sign. Math can span several lines of a paragraph, but
not a blank line.

A line starting with `$$` opens a `MATH_BLOCK` if the next unescaped `$$`
ends its line in the same list item or quote:

```md
$$
a = b

- c
$$
```

`joinedText(index)` returns the formula with its internal blank lines.
Inside a paragraph, `$$x$$` stays inline, and an open display formula gets
the next `$$`. A multiline block can otherwise interrupt a paragraph.
Without a matching closer, normal Markdown parsing continues.

## AST

The root is node `0`. In index order, each node is followed by all its
descendants before the next sibling. Source offsets and lengths are
measured in UTF-8 bytes. The package includes TypeScript declarations
and named constants; use the constants rather than relying on their
numeric values.

-   `type(index)` returns a `NodeType`.
-   `children(index)` iterates direct content children, skipping link
    metadata.
-   `subtreeEnd(index)` gives the first index after a node and its
    descendants.
-   `text(index)` decodes the node’s own source slice. `offset(index)`
    and `length(index)` locate that slice.
-   `joinedText(index)` assembles immediate text chunks, including line
    breaks. For nested markup, walk the children instead.
-   `blockRange(index)` gives the source range of the whole block,
    including its Markdown syntax. The end is exclusive. Nodes without a
    block range return `undefined`. Table cell ranges exclude delimiter
    pipes and surrounding whitespace but include inline Markdown syntax.
-   `link(index)` returns the raw URL, title, label, and reference style
    for a link, image, or reference definition, and the target of a
    wikilink.
-   `level(index)` carries type-specific values such as heading depth,
    text join codes, or header cell alignment.
-   `flags(index)` reports list properties such as `ListFlags.ORDERED`
    and `ListFlags.LOOSE`. On a reference such as `[a] [b]` it counts the
    blanks between the brackets; put them back when the label is
    undefined.

## Writing a renderer

The package includes [dom-example.js](dom-example.js), a DOM renderer
you can copy and adapt. After copying it into your project:

    import {renderToDom} from "./dom-example.js";

    renderToDom(parser.parse(source), document.querySelector("article"));

When adapting the example, use `normalizeReferenceLabel` from
`mausmark/references` to match reference links against definitions. The
parser leaves these links unresolved. CommonMark reference matching uses
the JavaScript runtime's Unicode version, so labels with newer case
mappings can resolve differently across runtimes. For untrusted input,
check URL schemes and sanitize any raw HTML you choose to emit.

## Performance

Built with Clang 23.1.7, the 0.9.0 WebAssembly module is 74.5
KiB (33.1 KiB with gzip, 29.1 KiB with Brotli). On an Apple M3 Pro with
Node.js 26.14.0 and Bun 1.4.5, warmed source-to-AST throughput was:

| Input                    | Node (GB/s) | Bun (GB/s) |
| ------------------------ | ----------: | ---------: |
| Moby-Dick (1.2 MB)       |        5.80 |       7.58 |
| Line-wrapped Moby-Dick   |        3.51 |       4.64 |
| Pro Git (9 chapters)     |        2.05 |       2.70 |
| curl docs (910 files)    |        0.70 |       0.80 |
| tldr pages (5,519 files) |        0.45 |       0.54 |

The two Moby-Dick inputs and Pro Git use Markdown; curl and tldr use
CommonMark. Each figure is the median of three runs, each reporting the
median of five samples with preloaded UTF-8 input and a reused parser
arena. These timings exclude initialization, input encoding and copying,
snapshot copying, and rendering.

## License

The npm package is licensed under [MIT](LICENSE). The implementation
source is currently private. Separate notices apply to [Unicode
data](UNICODE-LICENSE.txt) and [HTML entities](HTML-LICENSE.txt).

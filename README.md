# Mausmark

A fast, renderer-agnostic Markdown parser.

It aims to support and extend Markdown. It is also practical, so it
parses CommonMark too. Distributed as a WASM build.

Project page and demo: https://myshkin.eu/mausmark

> Pre-1.0: minor versions may change the API.

## Install

    npm install mausmark

Requires Node.js 22.14+ or a modern browser with WebAssembly SIMD.
Browser bundlers must emit the package-relative `.wasm` asset.

## Usage

    import {createParser, Dialect, NodeType} from "mausmark";

    const parser = await createParser();
    const document = parser.parse("# Hello\n\nThis is **Mausmark**.");

    // ...or parser.parse(source, Dialect.COMMONMARK) for CommonMark input.

    for (let index = 0; index < document.nodeCount; index += 1) {
        if (document.type(index) === NodeType.HEADING) {
            console.log(document.joinedText(index)); // "Hello"
        }
    }

The document is a flat array of nodes, so finding every node of one type
is a single loop; [Writing a renderer](#writing-a-renderer) walks it as
a tree. Initialize the parser once and reuse it. Initialization is
asynchronous; `parse()` is synchronous. Returned documents are
independent snapshots and remain valid after later parses.

## AST

The root is node `0`. Nodes use integer indexes into a compact preorder
table. TypeScript declarations and runtime constants are included.

-   `type(index)` returns a `NodeType`.
-   `children(index)` iterates direct content children.
-   `text(index)` decodes one node’s source slice.
-   `joinedText(index)` joins a node’s text chunks back into one string.
-   `link(index)` returns raw URL, title, label, and `ReferenceStyle`.
-   `level(index)` carries heading levels and other type-specific
    values.
-   `flags(index)` carries `ListFlags.ORDERED` and `ListFlags.LOOSE` on
    lists.
-   `offset(index)` and `length(index)` are UTF-8 byte offsets.
-   `subtreeEnd(index)` supports lower-level preorder traversal.

Text arrives in chunks, one per source line: a soft line break is not a
byte inside a slice but the next chunk’s join code, so line structure is
read off the tree rather than by scanning for newlines. `joinedText()`
reassembles a run when you just want the string; `children()` walks the
chunks when you care about source lines.

In the CommonMark dialect, an escaped ampersand is
`NodeType.LITERAL_TEXT` rather than `NodeType.TEXT`: its text is literal
and must not be entity-decoded together with the following chunk. Both
types contain source-backed text slices.

The tree also holds internal URL, title, and label nodes; `children()`
skips them. Reference links remain unresolved so renderers can choose
their own lookup approach. The tree is meant to carry enough info about
the document so that you could reproduce it exactly (minus whitespace).
Raw HTML is returned as `NodeType.HTML_BLOCK` or `NodeType.HTML_INLINE`;
sanitize it when parsing untrusted input.

Both Markdown and CommonMark support pipe tables starting at a block
boundary with a header and a matching GFM-style divider row. Leave a
blank line before a table that follows a paragraph. Colons on the
divider set left, center, or right column alignment. Body rows must
contain a structural pipe; HTML rendering treats missing cells as empty
and ignores excess cells; the tree and formatter retain excess source
cells. Escape a literal pipe within a table as `\|`, including inside
code spans. Outside tables the Markdown dialect preserves the backslash
in `\|`. A following line without a structural pipe ends the table and
is parsed as ordinary block content. Valid Markdown block openers,
including reference definitions, also take precedence. Use a leading `|`
to keep definition-shaped text in a cell. Backtick fences open blocks in
CommonMark; in the Markdown dialect a custom block opens with `{` alone
on its line. Native HTML rendering emits alignment as `align`
attributes. In right-aligned columns, the formatter lines up numeric
body cells by decimal point, treating integers as having an implied
point after the last digit. It measures the Markdown source, counting
combining marks as zero columns and wide/fullwidth characters as two.
Widths are per Unicode scalar; an editor that displays a multi-character
emoji as one glyph can differ. This is a bounded subset, not full GFM or
MultiMarkdown table support. Pass `--no-table` to disable recognition in
either dialect (`--cm --no-table` for plain CommonMark). In JS use
`ParseMode.NO_TABLE` alone for Markdown, or
`ParseMode.COMMONMARK | ParseMode.NO_TABLE` for CommonMark. C uses the
same bitmask: `MM_PARSE_COMMONMARK | MM_PARSE_NO_TABLE`.

In the tree, a `TABLE` contains `TABLE_ROW` nodes, header first; rows
contain `TABLE_CELL` nodes. Header cell `level()` records a
`TableAlignment`: `DEFAULT` (0), `LEFT` (1), `CENTER` (2), or `RIGHT`
(3). Body rows preserve their original cell counts, so renderers should
apply the header width when presenting a rectangular table. A short
plain cell stores its text directly on the cell node. For rich content,
walk the cell's inline children.

In the default Markdown dialect, `{text **bold** text}` is a
`NodeType.BRACE_SPAN` with parsed inline children. `text(index)` returns
the exact original interior, `text **bold** text`, excluding its outer
braces; `offset()` and `length()` locate that interior in the UTF-8
source. Choose raw interpretation or child traversal, rather than
emitting both. The example renderer shows braces around the rendered
children; remove the delimiter output to make the container transparent.

Brace spans nest, support escaped braces, and keep code, HTML tokens,
and link metadata intact. Markdown delimiters cannot pair across span
boundaries. Unclosed spans stay literal. Spans are single-line, with a
maximum interior of 65,535 UTF-8 bytes and 32 levels of brace nesting;
beyond these limits braces stay literal. The Markdown formatter
preserves interiors verbatim. Multiline `NodeType.CUSTOM` blocks remain
raw, and CommonMark treats braces as ordinary text.

Compare node types against the exported constants: their numeric values
can change between versions.

### Upgrading from 0.3.x to 0.4.0

For most projects this is a drop-in update: if your renderer doesn't
output images, you don't need to change anything.

-   To output images in the Markdown dialect, make sure you read the
    description with `joinedText(index)`.
-   CommonMark image descriptions should be read the same way; they are
    plain text now. A reference inside one stays a LINK or IMAGE node
    for your renderer to resolve.

For more details, see the [release notes](RELEASE-NOTES.md).

## Writing a renderer

Walk from node `0` with `children(index)`, which yields direct content
children and skips a link’s leading URL/title/label fields. Do not
iterate every node index as though each were a sibling:
`subtreeEnd(index)` is the next sibling in the preorder table. For
example, this deliberately simple plain-text renderer omits URLs, raw
HTML, custom nodes, list markers, and entity decoding:

    import {createParser, Join, NodeType} from "mausmark"
    import type {MausmarkDocument} from "mausmark"

    function plainText(doc: MausmarkDocument, index = 0): string {
      const type = doc.type(index)
      switch (type) {
        case NodeType.TEXT: {
          const join = doc.level(index)
          return (join === Join.SPACE ? " " : join === Join.NL ? "\n" : "") + doc.text(index)
        }
        case NodeType.LITERAL_TEXT:
          return doc.text(index)
        case NodeType.HARD_BREAK:
          return "\n"
        case NodeType.CODE_SPAN:
        case NodeType.CODE_BLOCK:
          return doc.joinedText(index)
        case NodeType.HTML_INLINE:
        case NodeType.HTML_BLOCK:
        case NodeType.CUSTOM:
        case NodeType.REF_DEFS:
        case NodeType.REF_DEF:
          return ""
      }

      let text = ""
      for (const child of doc.children(index)) text += plainText(doc, child)
      if (type === NodeType.PARAGRAPH || type === NodeType.HEADING || type === NodeType.LIST_ITEM) text += "\n"
      return text
    }

    const parser = await createParser()
    console.log(plainText(parser.parse("# Hello\n\nA **wrapped** paragraph.")))

For a starting point that renders to the DOM, the package includes
`dom-example.js`, an incomplete renderer meant to be copied and adapted.

Things to decide when building a richer renderer:

-   Text is source-backed and split into chunks, often by line or by the
    65,535-byte slice limit. For `TEXT` chunks, `level()` is a `Join`
    code to emit *before* `text()` (`Join.NL` is a soft break).
    `joinedText()` assembles a node’s immediate text chunks, useful for
    code spans/blocks and metadata fields; it does not recursively
    render arbitrary inline markup. In CommonMark, a `LITERAL_TEXT` leaf
    must not be entity-decoded with its neighboring `TEXT`.
-   `link(index)` works on `LINK`, `IMAGE`, and `REF_DEF` and returns
    **raw** URL, title, label, and `ReferenceStyle`. In table cells the
    table-syntax backslash before an escaped pipe is removed, including
    in these fields; other escapes and entities remain raw. Destinations
    and titles over 65,535 bytes are kept as field-child text chunks;
    `link()` joins them without truncation. Inline links and autolinks
    already have destinations; `FULL`, `COLLAPSED`, and `SHORTCUT` need
    a definition lookup. Scan all node indexes for `REF_DEF` (including
    definitions in containers), store the first definition for each
    normalized label, and decide how to render unresolved references.
    CommonMark label matching uses Unicode case folding and whitespace
    collapse, not just `toLowerCase()`;
    `normalizeReferenceLabel(label, "markdown" | "commonmark")` from
    `mausmark/references` does either. An `AUTOLINK_EMAIL` URL is the
    bare address; add `mailto:` when emitting it. `title === ""` alone
    does not distinguish an absent title from an explicit empty title;
    inspect the leading `TITLE` field if that matters to your output.
-   For lists, `flags(index)` has `ListFlags.ORDERED` and
    `ListFlags.LOOSE` on `LIST` / `LIST_ITEM`. `level()` on a list
    records its marker character; `text()` on a CommonMark ordered list
    holds its starting digits. Tight list items normally omit paragraph
    wrappers. A fenced code block’s info string is its leading `LABEL`
    field: when node `index + 1` is inside the block and is a `LABEL`,
    read it with `joinedText(index + 1)`. `link(index)` covers link-like
    nodes only.
-   `HTML_BLOCK` and `HTML_INLINE` are raw input, not sanitized HTML.
    Escape output for your target format and apply an explicit policy
    for untrusted input.

## Performance

The SIMD WebAssembly parser build is 74,436 bytes uncompressed or 27,066
bytes with Brotli (quality 11, offline precompression). Source-to-AST
measurements for v0.5.1 on November 21, 2026, on an Apple M3 Pro,
Node.js 26.3.1 and Bun 1.4.2, compiled with Clang 22.1.7 at `-Os` with
LTO:

| Input                  | Node (µs) | Bun (µs) | Node (GB/s) | Bun (GB/s) |
| ---------------------- | --------: | -------: | ----------: | ---------: |
| Moby-Dick (1.2 MB)     |    304    |   245    |        3.96 |       4.92 |
| Line-wrapped Moby-Dick |    400    |   296    |        2.98 |       4.03 |
| Pro Git chapters       |     34.4  |    27.4  |        1.62 |       2.04 |
| tldr pages             |      1.34 |     1.12 |        0.42 |       0.50 |

These are warmed parser-export timings with preloaded UTF-8 input and a
reused arena, including JavaScript iteration and export-call overhead.
They exclude initialization, input encoding/copying, AST snapshot
copying, and rendering; they are not end-to-end timings of the package’s
`parse()` method. The corpus rows (Pro Git, tldr) report average time
per document; figures are medians across three alternating passes, each
with five timing samples. Both Moby-Dick inputs and Pro Git use
Markdown; tldr uses CommonMark. GB/s uses decimal bytes.

## Notes

-   Input is limited to 64 MiB; parser arena growth is limited to 512
    MiB.
-   Two input dialects. `Dialect.MARKDOWN` (the default) extends
    original Markdown with brace syntax and pipe tables;
    `Dialect.COMMONMARK` is based on CommonMark 0.31.2, currently
    649/652 (99.5%) of its spec suite byte-exact. Three
    definition-dependent reference-link cases are intentionally
    unresolved.
-   Unlike CommonMark, an image description is plain alt text, not
    inline content.
-   No full GFM dialect: strikethrough, task lists and autolink literals
    are not supported.

The npm package contains ESM bindings, TypeScript declarations,
precompiled WebAssembly, and the renderer example. The implementation
source is currently private; the distributed package is licensed under
MIT.

## License

MIT. See [LICENSE](LICENSE). Unicode data carries the notice in
[UNICODE-LICENSE.txt](UNICODE-LICENSE.txt); HTML entity data carries the
notice in [HTML-LICENSE.txt](HTML-LICENSE.txt).

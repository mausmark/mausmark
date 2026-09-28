# Mausmark

A fast, renderer-agnostic Markdown parser.

Currently in development: CommonMark spec compliance.

> Alpha: still in active development the API may change.

## Install

    npm install mausmark@alpha

## Usage

    import {createParser, Dialect, NodeType} from "mausmark"

    const parser = await createParser()
    const document = parser.parse("# Hello\n\nThis is **Mausmark**.")
    // ...or parser.parse(source, Dialect.COMMONMARK) to read CommonMark.

    function visit(index: number): unknown {
      switch (document.type(index)) {
        case NodeType.TEXT:
          return document.text(index)
        default:
          return [...document.children(index)].map(visit)
      }
    }

    const result = visit(0)

Initialize the parser once and reuse it. Initialization is asynchronous;
`parse()` is synchronous. Returned documents are independent snapshots and
remain valid after later parses.

## AST

The root is node `0`. Nodes use integer indexes into a compact preorder table.
TypeScript declarations and runtime constants are included.

-   `type(index)` returns a `NodeType`.
-   `children(index)` iterates direct content children.
-   `text(index)` decodes one node’s source slice.
-   `joinedText(index)` joins a node's text chunks back into one string.
-   `link(index)` returns raw URL, title, label, and `ReferenceStyle`.
-   `level(index)` carries heading levels and other type-specific values.
-   `flags(index)` carries `ListFlags.ORDERED` and `ListFlags.LOOSE` on lists;
    text chunks can carry an internal whitespace hint.
-   `offset(index)` and `length(index)` are UTF-8 byte offsets.
-   `subtreeEnd(index)` supports lower-level preorder traversal.

Text arrives in chunks, one per source line: a soft line break is not a byte
inside a slice but the next chunk's join code, so line structure is read off the
tree rather than by scanning for newlines. `joinedText()` reassembles a run when
you just want the string; `children()` walks the chunks when you care where the
lines were.

In the CommonMark dialect, an escaped ampersand is `NodeType.LITERAL_TEXT` rather
than `NodeType.TEXT`: its text is literal and must not be entity-decoded together
with the following chunk. Both types contain source-backed text slices.

`children()` hides internal URL, title, and label nodes. Reference links remain
unresolved so renderers can choose their own lookup approach. The tree is meant
to carry enough info about the document so that you could reproduce it exactly
(minus whitespace). Raw HTML is returned as `NodeType.HTML_BLOCK` or
`NodeType.HTML_INLINE`; sanitize it when parsing untrusted input.

The exported node values are a versioned WASM wire format, not an ordering to
infer node behavior from. Package, demo, and test constants are generated from
the C definitions; the current ABI is 4. Older AST consumers must update their
node-kind names and numbers (`HEADER` → `HEADING`, `HR` →
`THEMATIC_BREAK`, `HTML_SPAN` → `HTML_INLINE`, `LINE_BREAK` →
`HARD_BREAK`, `TEXT_RAW` → `LITERAL_TEXT`).

## Writing a renderer

Walk from node `0` with `children(index)`, which yields direct content children
and skips a link's leading URL/title/label fields. Do not iterate every node
index as though each were a sibling: `subtreeEnd(index)` is the next sibling in
the preorder table. For example, this deliberately simple plain-text renderer
omits URLs, raw HTML, custom nodes, list markers, and entity decoding:

```ts
import {createParser, Join, NodeType} from "mausmark"
import type {MausmarkDocument} from "mausmark"

function plainText(doc: MausmarkDocument): string {
  function content(index: number): string {
    return [...doc.children(index)].map(visit).join("")
  }

  function visit(index: number): string {
    switch (doc.type(index)) {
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
      case NodeType.PARAGRAPH:
      case NodeType.HEADING:
      case NodeType.LIST_ITEM:
        return content(index) + "\n"
      default:
        return content(index)
    }
  }

  return visit(0)
}

const parser = await createParser()
console.log(plainText(parser.parse("# Hello\n\nA **wrapped** paragraph.")))
```

Things to decide when building a richer renderer:

-   Text is source-backed and split into chunks, often by line or by the 65,535-byte
    slice limit. For `TEXT` chunks, `level()` is a `Join` code to emit *before*
    `text()` (`Join.NL` is a soft break). `joinedText()` assembles a node's
    immediate text chunks, useful for code spans/blocks and metadata fields; it
    does not recursively render arbitrary inline markup. In CommonMark, a
    `LITERAL_TEXT` leaf must not be entity-decoded with its neighboring `TEXT`.
-   `link(index)` works on `LINK`, `IMAGE`, and `REF_DEF` and returns **raw** URL,
    title, label, and `ReferenceStyle`. Inline links and autolinks already have
    destinations; `FULL`, `COLLAPSED`, and `SHORTCUT` need a definition lookup.
    Scan all node indexes for `REF_DEF` (including definitions in containers),
    store the first definition for each normalized label, and decide how to
    render unresolved references. CommonMark label matching uses Unicode case
    folding and whitespace collapse, not just `toLowerCase()`. An
    `AUTOLINK_EMAIL` URL is the bare address; add `mailto:` when emitting it.
    `title === ""` alone does not distinguish an absent title from an explicit
    empty title; inspect the leading `TITLE` field if that matters to your output.
-   For lists, `flags(index)` has `ListFlags.ORDERED` and `ListFlags.LOOSE` on
    `LIST` / `LIST_ITEM`. `level()` on a list records its marker character;
    `text()` on a CommonMark ordered list holds its starting digits. Tight list
    items normally omit paragraph wrappers. A fenced code block's info string
    is its `LABEL` field (available via `link(index)` only for link-like nodes,
    so inspect the leading field node for code blocks).
-   `HTML_BLOCK` and `HTML_INLINE` are raw input, not sanitized HTML. Escape
    output for your target format and apply an explicit policy for untrusted
    input. The built-in native HTML renderer in `src/render.c` is an example of
    output-specific rules, not a parser guarantee.

## Notes

-   ESM-only.
-   Node.js 22.14+ or a modern browser with WebAssembly SIMD.
-   Browser bundlers must emit the package-relative `.wasm` asset.
-   Input is limited to 64 MiB; parser arena growth is limited to 512 MiB.
-   Two input dialects, parsed at the same speed. `Dialect.MARKDOWN` (the
    default) is original Markdown; `Dialect.COMMONMARK` is CommonMark 0.31.2,
    currently 649/652 (99.5%) of the 0.31.2 spec suite byte-exact. Three
    definition-dependent reference-link cases remain unresolved.
-   No GFM yet: no tables, strikethrough, task lists or autolink literals.

The npm package contains ESM bindings, TypeScript declarations, and precompiled
WebAssembly. The implementation source is currently private; the distributed
package is licensed under MIT.

Project page and demo: https://myshkin.eu/mausmark

## License

MIT. See [LICENSE](LICENSE).

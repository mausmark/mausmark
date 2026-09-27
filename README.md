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

# Mausmark

A fast, renderer-agnostic Markdown parser.

> Alpha: still in active development the API may change.

## Install

```sh
npm install mausmark@alpha
```

## Usage

```ts
import {createParser, NodeType} from 'mausmark'

const parser = await createParser()
const document = parser.parse('# Hello\n\nThis is **Mausmark**.')

function visit(index: number): unknown {
  switch (document.type(index)) {
    case NodeType.TEXT:
      return document.text(index)
    default:
      return [...document.children(index)].map(visit)
  }
}

const result = visit(0)
```

Initialize the parser once and reuse it. Initialization is asynchronous;
`parse()` is synchronous. Returned documents are independent snapshots and
remain valid after later parses.

## AST

The root is node `0`. Nodes use integer indexes into a compact preorder table.
TypeScript declarations and runtime constants are included.

-   `type(index)` returns a `NodeType`.
-   `children(index)` iterates direct content children.
-   `text(index)` decodes one node's source slice.
-   `joinedText(index)` joins chunked code or image content.
-   `link(index)` returns raw URL, title, label, and `ReferenceStyle`.
-   `level(index)` carries heading levels and other type-specific values.
-   `flags(index)` carries `ListFlags.ORDERED` and `ListFlags.LOOSE`.
-   `offset(index)` and `length(index)` are UTF-8 byte offsets.
-   `subtreeEnd(index)` supports lower-level preorder traversal.

`children()` hides internal URL, title, and label nodes. Reference links remain
unresolved so renderers can choose their own lookup and URL policies. Raw HTML
is returned as `NodeType.HTML`; sanitize it when parsing untrusted input.

## Notes

-   ESM-only.
-   Node.js 22.14+ or a modern browser with WebAssembly SIMD.
-   Browser bundlers must emit the package-relative `.wasm` asset.
-   Input is limited to 64 MiB; parser arena growth is limited to 512 MiB.
-   Broadly CommonMark-compatible, but not fully conformant.
-   Backtick fences only; no `~~~` fences or tables yet.
-   Fence info strings are currently ignored.

The npm package contains ESM bindings, TypeScript declarations, and precompiled
WebAssembly. The implementation source is currently private; the distributed
package is licensed under MIT.

Project page and demo: https://myshkin.eu/mausmark

## License

MIT. See [LICENSE](LICENSE).

# Mausmark v0.3.0

## Rich brace spans

The default Markdown dialect now parses inline markup inside curly brace
spans:

    There {is **bold** word} inside.

`NodeType.BRACE_SPAN` exposes both parsed inline children and the exact
raw interior through `text(index)`. Spans support nesting and escaped
braces; code, HTML tokens, and link metadata retain their existing
interpretation. Renderers can traverse the children or interpret the raw
interior, but should not emit both. The example DOM renderer preserves
the braces around the rendered children.

Spans are single-line, limited to 65,535 interior UTF-8 bytes and 32
levels of brace nesting. Unclosed or over-limit braces stay literal.
CommonMark treats braces as ordinary text, as before.

## Fixes and improvements

-   Source chunks no longer split multibyte UTF-8 characters.
-   Oversized link destinations and titles use field-child text chunks
    rather than being truncated; `link()` returns the complete fields.
-   Node text extraction uses a zero-copy Buffer view of the document's
    owned source bytes, without retaining the original input string.
    Browser text decoding is unchanged.
-   Unicode classification uses project-owned generated tables, with the
    same Unicode 15.0.0 classifications as before. The package includes
    `UNICODE-LICENSE.txt`.
-   Expanded default-Markdown syntax coverage and scalar/SIMD
    equivalence tests.

## Migration from 0.2.x

-   Inline brace spans were raw `NodeType.CUSTOM` leaves; they are now
    `NodeType.BRACE_SPAN` containers. Update custom renderers
    accordingly. Multiline `CUSTOM` blocks are unchanged.
-   WASM ABI version **4 → 5**: use matching bindings and WASM binaries.
    Native consumers should recompile. The 16-byte node layout and
    existing node-type numeric values are unchanged.
-   The JavaScript parser and document method signatures are unchanged.

CommonMark 0.31.2 coverage remains **649/652** examples byte-exact. The
three definition-dependent reference-link exceptions remain.

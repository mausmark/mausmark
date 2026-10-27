# Mausmark v0.4.1

-   Simplified the DOM renderer example and fixed rendering of email
    autolinks and literal-text line joins.
-   Fixed: Node and browser bindings preserve a leading UTF-8 BOM when
    decoding source ranges instead of silently stripping it.
-   Faster emphasis classification in native ARM64 builds.
-   Added real-browser regression coverage and browser benchmark
    tooling.
-   Package exports and WASM ABI remain unchanged.

# Mausmark v0.4.0

-   Image descriptions are alt text, not inline formatting. CommonMark
    keeps the text between the markup (`![a *b*](/i)` → `a b`); Markdown
    keeps the literal source, one chunk per line. Reference nodes remain
    until the renderer resolves them or restores literal brackets.
-   Image descriptions nested deeper than 32 levels now stay literal.
-   New `mausmark/references` export:
    `normalizeReferenceLabel(label, 'markdown' | 'commonmark')`.
-   DOM example: `renderToDom(doc, parent, {referenceMatching})`,
    explicit empty titles, entities decoded in alt text.
-   Fixed: CommonMark list markers indented four or more columns no
    longer interrupt a paragraph.
-   Fixed: an HTML block or fence on a line without `>` ends the
    blockquote instead of continuing its paragraph.
-   Fixed: in CommonMark, code inside an indented fence keeps the right
    indentation when its lines start with tabs.
-   Fixed: link titles and labels continuing onto a following `> ` line
    keep their content.
-   Faster source-to-AST in WASM: Moby-Dick 4–11%, tldr pages 10–24%;
    articles and docs unchanged.
-   WASM build 78.0 KB (26.1 KB Brotli), up from 75.8 KB.
-   `joinedText()` applies line joins to `LITERAL_TEXT` chunks too.
-   Package includes `HTML-LICENSE.txt`.
-   Migration: CommonMark image children are text chunks plus reference
    containers; use the DOM example's alt-text traversal for references,
    or `joinedText()` for chunk-only descriptions. WASM ABI stays 5.

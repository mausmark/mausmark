# Mausmark npm release notes

## v0.9.2

-   Reduce repeated work on incomplete inline HTML, link destinations,
    unmatched brackets before closing braces, labels with escaped backticks
    and invalid CommonMark reference definitions.
-   Keep escaped backticks in CommonMark link labels from opening code spans.
-   Reduce temporary memory use for nested CommonMark images.
-   The JavaScript API and ABI 10 are unchanged.

## v0.9.1

-   The [source repository](https://github.com/mausmark/mausmark) includes
    the C parser, WebAssembly bindings, tests and benchmarks. The npm
    package links to the repository and [issue tracker](https://github.com/mausmark/mausmark/issues).
-   The README now shows how to extract headings, choose a dialect and
    use source ranges. Parser behavior, the JavaScript API and ABI 10
    are unchanged from 0.9.0.

## v0.9.0

### Migration

-   Update the JS bindings and WASM asset together. **ABI 10** adds
    three node kinds. Existing kind numbers and the 16-byte node layout
    are unchanged. Update exhaustive renderers for `WIKILINK`, `MATH`
    and `MATH_BLOCK`.
-   Both extensions are off by default in Markdown and CommonMark.
    Existing callers can keep their parse modes. To enable both, pass
    `ParseMode.WIKILINK | ParseMode.MATH` along with any dialect and
    `NO_TABLE` flags.

### New syntax

-   `[[Note|alias]]` and `![[image]]` expose a raw target through
    `link(index).url`. Resolve the name in your application. Level 1
    marks an embed. Escape the first bracket to keep `\[[Note]]` literal.
-   `$x$` and `$$x$$` in prose produce `MATH`; level 1 requests display
    rendering. A standalone display formula can produce `MATH_BLOCK`
    with internal blank lines. Read either with `joinedText(index)`.
    Mausmark leaves typesetting to the application.

## v0.8.0

### Migration

-   In the default Markdown dialect, **add a blank line before a list**
    that follows a paragraph, including inside a blockquote. Without
    the blank line, `- item` and `1. item` continue the paragraph.
    Nested lists are unchanged.
-   In the same dialect, a heading or thematic break can now interrupt
    a top-level paragraph. A setext underline turns only the preceding
    line into a heading. Escape a literal marker at the start of a line,
    for example `\#` or `\>`. The latter now renders as `>`.
-   In both dialects, a matching table delimiter can turn the last line
    of a paragraph into a table header. Use `ParseMode.NO_TABLE` to
    disable table recognition.
-   Custom renderers: when a full or collapsed link or image reference
    is undefined, restore the blanks between its bracket pairs using
    `flags(index)`. For example, `[a]  [b]` has a count of two.
    The WASM ABI remains at 9.

### Other changes

-   Markdown accepts blanks before link destinations and quotes inside
    titles. A definition with a title, including an empty one, leaves
    the next line alone.
-   For multiline Markdown HTML blocks, a closing tag indented deeper
    than its opener no longer ends the block.
-   CommonMark counts the 999-character reference label limit in Unicode
    code points, retries shortcut references after malformed labels, and
    tightens destination and title parsing.
-   The WASM scanner skips work on stretches of plain text with no
    line endings or inline markers.

## v0.7.3

-   Faster parsing of consecutive lines in top-level indented code
    blocks.

## v0.7.2

-   Faster parsing of plain single-line paragraphs, links, text with
    parentheses, and fenced code blocks.
-   CommonMark now rejects unescaped `(` inside parenthesized link
    titles, both in inline links and in reference definitions.

## v0.7.1

-   The WebAssembly module in the npm package now fits the existing gzip
    and Brotli size budgets. The parser API and WASM ABI are unchanged
    from v0.7.0.

## v0.7.0

-   `blockRange(cell)` now covers the trimmed cell syntax, excluding
    delimiter pipes. An empty cell has a zero-length range.
-   CRLF and bare CR are parsed like LF. Source ranges still address the
    original UTF-8 bytes.
-   Renderer migration: code and custom block lines no longer include
    their line endings. Join their content chunks and append a final
    newline if there was at least one content line. Multiline HTML
    blocks may now have empty `text(index)`; use `joinedText(index)`.
    Multiline inline HTML uses sibling chunks with `Join.NL` on
    continuation lines.
-   WASM ABI is 9 now. Deploy the matching JS bindings and WASM
    together.
-   Native C callers: use `MmParseMode` in place of `MmDialect`, and
    `mm_parse` followed by `mm_render_html` in place of the native
    `mm_to_html` helper.
-   The CLI `format` command no longer reparses its output to check for
    changes in meaning or formatting stability before emitting it.

## v0.6.0

-   `blockRange(index)` returns the complete syntax of supported blocks,
    including lists and list items, as a half-open UTF-8 byte range.
    `text(list)` still returns the CommonMark starting digits, including
    leading zeroes.
-   Migration for table renderers: walk `children(cell)` for both plain
    and rich cells. `text(cell)` is now empty; plain text lives in a
    `TEXT` child.
-   Contiguous text and metadata no longer split at 65,535 bytes. Line
    joins and discontinuous fields still use chunks.
-   WASM ABI is **8**. Deploy the JS bindings and WASM together. Records
    remain 16 bytes; the last word is now a 32-bit payload length or
    exclusive block end.
-   Fixed indented CommonMark HTML block termination and CRLF handling
    for list markers, fences, setext headings, table delimiters and
    Markdown custom blocks.

## v0.5.1

-   Faster parsing of tab-indented CommonMark input.

## v0.5.0

-   Both dialects now recognize pipe tables. Custom renderers can handle
    `TABLE`, `TABLE_ROW` and `TABLE_CELL`; header cells carry column
    alignment.
-   The formatter pads table columns to a common width, counting wide
    characters as two columns and combining marks as zero. Numbers in
    right-aligned columns line up on the decimal point.
-   WASM ABI is now 7. Deploy the matching JS bindings and WASM
    together. Node records remain 16 bytes.
-   Faster WASM parsing of adjacent backslash escapes and faster
    native/WASM HTML rendering of code chunks that are contiguous in the
    source.
-   Fixed native HTML escaping for multiline reference titles on links
    and images when using the CommonMark parser with default HTML
    output.
-   Faster parsing of deeply nested brackets and consecutive quoted
    reference definitions in CommonMark.
-   Faster Markdown formatting for long paragraphs where wrapping would
    turn text into a list or another block. Existing line breaks chosen
    by the formatter are preserved.
-   Migration: CommonMark input now parses a pipe header followed by a
    divider row as a table, where v0.4 produced paragraphs. To keep the
    previous output, use `ParseMode.COMMONMARK | ParseMode.NO_TABLE`, or
    `--cm --no-table` in the CLI. Existing `Dialect` constants still
    work.

## v0.4.1

-   Simplified the DOM renderer example and fixed rendering of email
    autolinks and literal-text line joins.
-   Fixed: Node and browser bindings preserve a leading UTF-8 BOM when
    decoding source ranges instead of silently stripping it.
-   Faster emphasis classification in native ARM64 builds.
-   Added real-browser regression coverage and browser benchmark
    tooling.
-   Package exports and WASM ABI remain unchanged.

## v0.4.0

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

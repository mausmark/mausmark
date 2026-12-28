# Mausmark

Mausmark is a small, dependency-free Markdown parser written in C.
It’s designed to parse a whole document quickly and give your
application a syntax tree that points back into the original text.

The same parser runs natively and in the browser.
[Try the live demo](https://myshkin.eu/mausmark/parser).

## Using the parser

-   **C:** Mausmark uses a [unity build](DEVELOPING.md#layers-not-object-files).
    You can include just the parts you need.
-   **JavaScript and TypeScript:** Mausmark is available as an
    [npm package](npm/README.md).
-   **Swift on macOS:** Build the [C bridge](src/mausmark_bridge.h)
    with `./build.sh macos-bridge`.

## How the tree works

Mausmark parses the whole document into a flat array of 16-byte nodes.
Each parent comes before its children. To build an outline, scan the
array for headings. To visit only top-level blocks, use each block’s
`skip` index to jump past all its descendants.

Text nodes point into the original document. In C, you pass the source
bytes and a working buffer to `mm_parse`. Keep both intact while you
use the tree. You can reuse the buffer for the next document.

## Command line

With a POSIX shell and Clang, run these commands from the repository
root to build the CLI and render this README as HTML:

    ./build.sh cli
    ./mausmark README.md

To print the same document as formatted Markdown:

    ./mausmark format README.md

## Markdown syntax

The default dialect targets Markdown.pl 1.0.2b7 and adds brace spans and
raw custom blocks. Use `--cm` on the command line for CommonMark 0.31.2.

Both dialects recognise pipe tables by default (`--no-table` disables
them). You can enable [wikilinks and math](DEVELOPING.md#opt-in-syntax)
independently with `--wikilink` and `--math`.

Mausmark matches [649 of 652 CommonMark examples](DEVELOPING.md#commonmark-coverage).
The other three depend on reference link resolution, which Mausmark
leaves to the application. Applications also handle task lists and
footnotes. See [how to implement both in the browser](https://myshkin.eu/mausmark/examples).

Please [report any issues](CONTRIBUTING.md).

## License

[MIT](LICENSE). Separate notices apply to [Unicode
data](UNICODE-LICENSE.txt), [HTML entities](HTML-LICENSE.txt) and
[test fixtures](test/NOTICE.md).

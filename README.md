# Mausmark

Mausmark is a small, dependency-free Markdown parser written in C. It’s
designed to parse a whole document quickly into an abstract syntax tree
(AST) that points back into the original text.

[Try Mausmark in your browser](https://myshkin.eu/mausmark/parser).

## Using the parser

-   **C:** Mausmark uses a unity build. Include just the parts you need.
-   **JavaScript and TypeScript:** Mausmark is available as an [npm
    package](npm/README.md).
-   **Swift on macOS:** Build the [C bridge](src/mausmark_bridge.h) with
    `./build.sh macos-bridge`.

## How the tree works

Mausmark parses the whole document into a flat array of 16-byte nodes.
Each parent comes before its children. To build an outline, scan the
array for headings. To visit only top-level blocks, use each block’s
`skip` index to jump past all its descendants.

Text nodes point into the original document. In C, you pass the source
bytes and a working buffer to `mm_parse`. Keep both intact while you use
the tree. You can reuse the buffer for the next document.

For a minimal C example, save this as `example.c` in the repository root
and compile it with `clang -Isrc example.c -o example`:

    #include <stdio.h>
    #include "base.h"
    #include "parser.h"
    #include "document.c"
    #include "parser.c"

    int main(void) {
        static _Alignas(16) u8 arena[65536];
        MmDoc *doc = mm_parse(S("# Notes\n"), arena, sizeof arena, MM_PARSE_MARKDOWN);
        if (!doc) return 1;
        for (isize i = 0; i < doc->node_count; i++) {
            if (doc->nodes[i].type == MM_NODE_TEXT) {
                String s = node_text(doc, i);
                fwrite(s.data, 1, (size_t)s.len, stdout);
            }
        }
        return 0;
    }

The buffer size here is for this example. `mm_parse` returns `NULL` if
the document needs more space.

## Performance

On an Apple M3 Pro, Mausmark built a 5,407-node AST from all 1.2 MB of
*Moby-Dick* in **131 µs**.

### Markdown to AST throughput

| Input                    |    Native | Node.js (WASM) | Bun (WASM) |
| ------------------------ | --------: | -------------: | ---------: |
| Moby-Dick                | 9.18 GB/s |      5.80 GB/s |  7.58 GB/s |
| Moby-Dick, line-wrapped  | 7.21 GB/s |      3.51 GB/s |  4.64 GB/s |
| Pro Git (9 chapters)     | 4.09 GB/s |      2.05 GB/s |  2.70 GB/s |
| curl docs (910 files)    | 1.14 GB/s |      0.70 GB/s |  0.80 GB/s |
| tldr pages (5,519 files) | 0.74 GB/s |      0.45 GB/s |  0.54 GB/s |

Each file was parsed separately, using CommonMark for curl and tldr and
the default dialect for the books. These are warm parser timings with
UTF-8 input in memory and reusable buffers. They exclude startup,
encoding, input and tree copies, and rendering.

The [npm package](npm/README.md) includes a WebAssembly build of
Mausmark that weighs **29.1 KiB** with Brotli compression (32.9 KiB
gzip, 73.2 KiB uncompressed).

### Memory use

`mm_parse` makes no heap allocations. It uses a buffer you supply. For
*Moby-Dick*, usage peaked at **720 KiB** during parsing and fell to **85
KiB** when the tree was ready. Keep the whole buffer and the original
source alive while using the tree.

| Input                   |  Peak / source | Retained / source | Minimum buffer |
| ----------------------- | -------------: | ----------------: | -------------: |
| Moby-Dick               |          0.61× |             0.07× |        953 KiB |
| Moby-Dick, line-wrapped |          0.92× |             0.28× |      1,434 KiB |
| Pro Git                 |  1.18× / 1.27× |     0.40× / 0.50× |         98 KiB |
| curl docs               |  3.68× / 9.03× |     0.95× / 1.42× |        102 KiB |
| tldr pages              | 5.51× / 11.22× |     1.63× / 2.83× |         31 KiB |

Ratios show occupied bytes per source byte, excluding the source itself.
For collections, the two values are the median and 95th percentile per
file. The last column gives the smallest 16-byte-aligned buffer that
handled every file one at a time, rounded up to whole KiB. It includes
space reserved for temporary work.

See how it is measured [throughput] and [memory], plus [comparisons
with other parsers].

  [throughput]: benchmark/README.md#wasm-build-experiments
  [memory]: benchmark/README.md#native-parser-memory
  [comparisons with other parsers]: benchmark/README.md#native-cross-parser-comparison

## Command line

With a POSIX shell and Clang, run these commands from the repository
root to build the CLI and render this README as HTML:

    ./build.sh cli
    ./mausmark README.md

**Untrusted Markdown:** The HTML renderer passes through raw HTML and
allows URLs such as `javascript:`. Before displaying the output in a
browser, sanitize the HTML and restrict allowed URL schemes. See
[security guidance](SECURITY.md) for parsing limits.

To print the same document as formatted Markdown:

    ./mausmark format README.md

## Markdown syntax

The default dialect targets Markdown.pl 1.0.2b7 and adds brace spans and
raw custom blocks. Use `--cm` on the command line for CommonMark 0.31.2.

Both dialects recognise pipe tables by default (`--no-table` disables
them). You can enable wikilinks and math independently with `--wikilink`
and `--math`.

Mausmark matches 649 of 652 [CommonMark
examples](https://spec.commonmark.org/0.31.2/spec.json). The other three
depend on reference link resolution, which Mausmark leaves to the
application. Applications also handle task lists and footnotes. See [how
to implement both in the browser](https://myshkin.eu/mausmark/examples).

Please [report any issues](CONTRIBUTING.md).

## Credits

Mausmark logo by [Dmitry Sivukhin (@tranya)](https://www.behance.net/tranya).

## License

[MIT](LICENSE). Separate notices apply to [Unicode
data](UNICODE-LICENSE.txt), [HTML entities](HTML-LICENSE.txt) and [test
fixtures](test/NOTICE.md).

# Mausmark

Mausmark is a Markdown parser written in C. The same core powers the
[npm package](README.md), the native CLI, and editor integrations. The
parser produces a syntax tree; consumers decide how to resolve
references, render content, or use source ranges.

## What to build

Run commands from the repository root. See
[DEVELOPING.md](DEVELOPING.md) for prerequisites and tests.

| Target                                      | Build                     | Entry point                                                                        |
| ------------------------------------------- | ------------------------- | ---------------------------------------------------------------------------------- |
| Node.js, Bun, Deno and browsers             | `npm run build`           | [JS API and examples](README.md)                                                   |
| Native HTML renderer and Markdown formatter | `./build.sh cli`          | `./mausmark README.md` or `./mausmark format README.md`                            |
| Vim folding and highlighting                | `./build.sh vim-helper`   | [Vim plugin setup](vim/README.md)                                                  |
| Swift on macOS                              | `./build.sh macos-bridge` | [C bridge API](src/mausmark_bridge.h) and `build/macos-bridge/libMausmarkBridge.a` |

## Parser

The default dialect targets Markdown.pl 1.0.2b7 and adds brace spans and
raw custom blocks. The second dialect targets CommonMark 0.31.2. Both
recognize pipe tables by default. The CLI accepts `--cm`, `--no-table`,
`--wikilink` and `--math`. The last two enable independent
[syntax extensions](DEVELOPING.md#opt-in-syntax). The Vim helper uses
Markdown and the macOS bridge uses CommonMark, both without extensions.

[The parser](src/parser.c) scans the input into bitmaps, identifies
blocks, and resolves inline syntax within each block. It writes 16-byte
nodes in preorder. Each node records the index just past its subtree, so
consumers can skip a whole section of the tree without walking its
descendants.

The [native API](src/parser.h) borrows the input bytes and uses a
caller-provided arena. The [JS bindings](js/core.ts) return an
independent snapshot so the next parse can reuse WebAssembly memory.

## Releases

Versions and [release notes](RELEASE-NOTES.md) track the `mausmark` npm
package. For native builds and editor integrations, include the Git
revision (`git rev-parse HEAD`) when [reporting an issue](CONTRIBUTING.md).
See [SECURITY.md](SECURITY.md) for private vulnerability reports.

## Further reading

-   [Test fixture sources and licenses](test/NOTICE.md)
-   [Benchmark workloads and measurement methods](benchmark/README.md)
-   [Markdown syntax coverage](test/markdown-syntax.md)
-   [Roadmap and open dialect decisions](ROADMAP.md)

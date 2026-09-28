# Developing Mausmark

Internal development notes for the native C implementation and npm artifact.
This file is not included in the npm package.

## Native CLI

```sh
./build.sh cli
./mausmark README.md
cat README.md | ./mausmark
./mausmark format file.md
```

Default output is an HTML fragment; `--full` emits a complete document.

## Build Targets

`build.sh` is the build system. Native targets compile one unity translation
unit; WASM targets generate the shared ABI definitions first.

```sh
./build.sh test
./build.sh spec
./build.sh golden [--update]
./build.sh bench [input-file]
./build.sh cli
./build.sh wasm
./build.sh wasm-core
./build.sh wasm-check
./build.sh codegen
npm test
```

`codegen` compiles `src/codegen.c` on the host and regenerates `js/abi.ts` and
`web/abi.js` from `src/abi.h` and `src/parser.h`. The C lists define wire values
once; a node-kind or layout change must also bump `MM_ABI_VERSION`. npm builds
and WASM builds regenerate their dependent files before compiling.
`./build.sh codegen-check` verifies the checked-in files are current; CI checks
that the build did not change either generated file.

Names follow ownership: `mm_` / `Mm` / `MM_` for project-wide interfaces and
types, `md_` for original Markdown-specific behavior, `cm_` for CommonMark
behavior. The demo and equivalence tests import the generated wire vocabulary.
This ABI revision changes `MdDoc`/`MdNode` to `MmDoc`/`MmNode`, shared `md_*`
entry points to `mm_*`, and the node-kind values; native consumers should
recompile and WASM consumers should check `MM_ABI_VERSION`.
The no-op `mm_free` and the redundant `mm_node_count`/`mm_node_size` wrappers
are gone: `MmDoc` exposes `node_count`, and `sizeof(MmNode)` gives its record
size. `mm_render_fmt` no longer takes an unused input-dialect argument; it
always emits Markdown.

`wasm` builds the browser demo artifact at `web/mausmark.wasm`.
`wasm-core` builds the AST-only npm artifact at `dist/mausmark.wasm`.

The full gate is what CI runs, and all five steps matter:

```sh
npm test && CC=clang SANITIZE=1 WERROR=1 ./build.sh test \
  && CC=clang WERROR=1 ./build.sh spec && CC=clang WERROR=1 ./build.sh golden \
  && WERROR=1 ./build.sh wasm-check
```

`WERROR=1` on the **wasm** target is not redundant: `isize` is 32 bits on wasm32,
so `(isize)tok.off + tok.len` re-promotes the sum to unsigned and trips
`-Wsign-compare` there while staying clean on LP64. Cast both operands. Running
the bare `./build.sh wasm-check` will not catch it.

Two oracles, one per dialect: `cmark` for `--cm`, **Markdown.pl 1.0.2b7** for the
default. Markdown.pl is deliberately not vendored -- fetch
`daringfireball.net/projects/downloads/Markdown_1.0.2b7.tbz` into a scratch
directory when you need it. Known broken output, such as #533's nested anchors,
is an explicit exception. Prefer the implementation over its documentation:
mausmark's wrong `>= 3` setext underline and its wrong 4-space list nesting both
came from reading the docs' examples instead of the regexes.

When comparing against `cmark` by hand, always pass `--unsafe`. Its CLI defaults
to safe mode and replaces raw HTML with `<!-- raw HTML omitted -->`, so plain
`cmark` silently agrees with almost any output on HTML-bearing input: a corpus
diff over 22,308 files read 305 differing without it and 32 with it.

`spec` gates CommonMark pass *counts*; `golden` gates per-example *output*. The
two catch different things. A change that fixes three spec examples and breaks
three keeps the counts, and a deliberate divergence fails the suite already, so
altering one moves no gated number — `golden` records mausmark's own output for
all 652 examples plus the dialect shapes in `test/golden.mjs` and fails on any
byte that moves. It asserts nothing about CommonMark: a diff is a question, so
bless it with `--update` and commit, or revert. Run `spec` once first to fetch
the shared fixture.

## CommonMark scope and known exceptions

`--cm` targets CommonMark 0.31.2 with both its parse dialect and HTML output
mode. The current exact and normalized result is **649/652**;
`./build.sh spec --failures` is authoritative. The only failing examples are
**#523, #569 and #571**, all involving reference-link definedness during inline
parsing:

- `*foo [bar* baz]` (#523): an undefined shortcut must leave the brackets as
  text so emphasis can cross them. Defining `[bar* baz]: /url` later changes
  the required AST: the link wins and the emphasis opener stays literal.
- `[foo][bar][baz]` (#569/#571): when `bar` is undefined but `baz` is defined,
  CommonMark leaves `[foo]` literal and links `bar` using `baz`. Defining `foo`
  as well does not make the undefined `[foo][bar]` form a link.

These are intentionally deferred, not part of the current merge scope. The
parser emits a paragraph's inline children when it ends, before later definitions
are known; the flat preorder node array cannot splice different children in
afterward. The renderer currently resolves raw reference labels, and syntax-only
bracket precedence can therefore differ from cmark beyond these three suite
examples (notably an outer defined reference containing an undefined explicit
inner candidate). Keep the Markdown dialect unchanged. If real use warrants
full compliance later, evaluate an exact block-aware definition pass followed
by a CommonMark reparse on ambiguous documents; a regex over `[label]:` is not
sound inside code blocks or containers. That change would also make definition
availability affect AST structure, so revisit the documented consumer-owned
reference-resolution contract before doing it.

An escaped `&` in CommonMark text is `MM_NODE_LITERAL_TEXT` (spec #14), a
source-backed single-byte leaf that interrupts ordinary TEXT coalescing. It
prevents `\&ouml;` from becoming an entity while leaving the default dialect
unchanged. The grouped node values live in `src/abi.h`; C, generated JS, demo
and WASM ABI version must move together. Avoid a per-text-node renderer branch
on the ordinary TEXT path.

The parser marks Markdown syntax and the extent of embedded HTML; it does not
validate, decode or repair HTML. Do not conflate parser recognition with HTML
string rendering. For small performance differences, use `bench-layout` against
the pre-change tree with the same alignment flags and treat fewer than 8 of 10
winning pairs as unproven; check AST and render throughput separately.

On macOS, the wasm targets use Homebrew `llvm` and `lld`. Elsewhere they use
`clang` and `wasm-ld`; override with `WASM_CC` and `WASM_LD_DIR`.

Strict native test mode:

```sh
CC=clang SANITIZE=1 WERROR=1 ./build.sh test
```

## Embedding

The native API is declared in `src/parser.h`. Consumer roots in
`src/mausmark.c`, `src/wasm.c`, and `test/test.c` demonstrate the unity-build
include order: base, parser header, document operations, parser, formatter,
HTML renderer, then platform code. `src/document.c` owns tree operations;
reference lookup and render caches belong to `src/render.c`.

The core is freestanding: it uses no C standard library or OS calls, and all
memory comes from a caller-provided arena.

## Renderer development

The npm-facing traversal guide is in [README.md](README.md#writing-a-renderer).
For native renderers, `src/parser.h` defines the node contract and
`src/document.c` supplies the internal `ND`, `KIDS`, `node_text`, `node_link`,
and `node_refdef` helpers. The latter are unity-build helpers, not separate
linkable library symbols. Keep the input bytes and parse arena alive as long as
the `MmDoc` is used: its slices refer to the caller's input buffer. For a direct
child walk, start at `i + 1`, stop at `nodes[i].skip`, and advance to each
child's `skip`; walking every index visits descendants too. Unlike the JS
`children()` accessor, `KIDS` includes leading URL/title/label field nodes.
`node_link` reports where content begins for links/images; `node_refdef`
assembles fields that span lines in reference definitions.

Keep rendering policy out of the parser. `src/render.c` demonstrates collecting
definitions from the entire flat tree (first matching definition wins),
handling unresolved references, distinguishing the two input dialects' entity
rules, and treating raw HTML as raw input. `src/formatter.c` demonstrates a
different output target over the same AST. Neither HTML escaping nor reference
normalization is implicit in `MmDoc`.

When adding a renderer or changing the AST contract, exercise at least a
soft-wrapped paragraph (including whitespace before the break), a long chunked
text run, inline and reference links (including missing and duplicate
definitions), nested tight/loose lists, code with an info string, an escaped
CommonMark ampersand, and raw HTML. Run `npm test`, `./build.sh test`, and
`./build.sh golden`; the latter detects per-example output changes that the
CommonMark pass count alone cannot catch.

## Performance

Measured on an M3 Pro, cache-resident, sanitizer-free, `clang -O2`, 2026-09-23.
Absolute figures are the median across ten differently aligned builds (five
~250-ms repetitions per phase per build). Changes compare `ac10019` against
`c04b8f1`, before the plain-inline and simple-link-label fast paths: each build
is paired with the same code alignment, and the delta is the median of those
ten pairs, not a ratio of the rounded absolute figures. The Moby-Dick rows use
`test/bench.c`:

| Input | To AST | To HTML | AST change (wins) | HTML change (wins) |
|---|---:|---:|---:|---:|
| `mobydick.md` (1.2 MB, prose) | 4.85 GiB/s (~0.233 ms) | 3.06 GiB/s (~0.37 ms) | +5.39% (10/10) | +2.92% (10/10) |
| `mobydick-hard.md` (1.2 MB, wrapped) | 3.62 GiB/s (~0.312 ms) | 2.31 GiB/s (~0.49 ms) | +4.27% (9/10) | +2.81% (8/10) |

Other real input shapes, each file parsed separately with
`test/bench_ast_batch.c` (the pinned curl/tldr corpora below):

| Input | AST time | HTML time | AST change (wins) | HTML change (wins) |
|---|---:|---:|---:|---:|
| curl (910 files, median 1.7 KB) | 4.35 µs/doc | 6.24 µs/doc | +1.86% (9/10) | +1.45% (10/10) |
| tldr (5,519 files, median 0.5 KB) | 1.15 µs/doc | 1.63 µs/doc | +3.19% (9/10) | +1.87% (9/10) |

Render-only timings are flat: the HTML changes come from parsing. The earlier
2026-09-21 table was a snapshot of an older revision, not a before measurement
for these two fast paths. In particular, wrapped Moby-Dick already ran around
3.44 GiB/s to AST at `c04b8f1`; its move from the old table's 2.9 GiB/s cannot
be attributed to the two changes measured here.

On CommonMark input, the same paired AST batch comparison finds curl +2.56%
(10/10 layouts) and tldr +3.07% (9/10 layouts). HTML figures above use the
default Markdown input and output conventions.

Run `./build.sh bench <file>` to reproduce native measurements. The wasm build
runs at roughly 0.55-0.65x native speed on the tested inputs.

For a source-to-AST or source-to-HTML comparison at real document boundaries, run
`./build.sh bench-ast-batch --list=.benchmark-cache/corpora/curl/files.txt` or
`--list=.benchmark-cache/corpora/tldr/files.txt` after `./benchmark/bench.sh setup`.
You can also pass separate file paths as arguments. `--html` selects parse +
render. The timed loops reuse their allocations and visit every file separately:
one builds the requested output, the other copies each file into its own
validated destination. The reported memcpy ratio is a hot-cache copy floor with
the same call sizes, not an AST construction target.
`--cm` selects CommonMark; `--hash` prints an AST-field checksum for comparison
between builds without timing. `STATS=1 ./build.sh bench-ast-batch --stats ...`
counts nonempty link labels and those emitted directly; the counting build is
not suitable for timing.

The spread between the two megabyte fixtures is the point of having both:
`mobydick-hard.md` is the same book soft-wrapped, so it carries 2.9x the line
ends (19,343 against 6,581) and 2.5x the nodes, and costs ~1.3x the AST time
per byte. Inline text is one chunk per source line, so what the wrapped fixture
measures is how the cost tracks line count rather than byte count.

> `mobydick-hard.md` changed on 2026-09-21: 2,296 line ends carried a single
> trailing space, left by whatever wrapped the file, and none of them was a hard
> break. The curl and tldr corpora have 0.00% such line ends, so the fixture was
> measuring an artifact, and one that fell off a cliff: a hard-break gate keyed on *any*
> trailing whitespace scans a whole paragraph for one stray space. The spaces
> are stripped and the case moved into `test/test.c`
> (`single_trailing_space_is_not_a_break`, `hard_break_among_single_space_lines`).
> Numbers for this fixture from before that date are not comparable.

The table is the **Markdown** dialect. `./build.sh bench --cm <file>` times the
CommonMark one, which is meant to be a peer rather than a slower conformance
mode. Measured 2026-09-21 as five interleaved pairs per fixture (one binary, so
code layout is not a variable):

| Input | CommonMark, to AST | to HTML |
|---|---:|---:|
| `mobydick-hard.md` | −2.2% (1/5 to CM) | ±0.0% (1/5 to CM) |

So: a couple of percent of parse cost on this fixture.

The depth-0 paragraph swallow loop is the mechanism that used to separate them,
and it is still the thing that differs: `STATS=1 ./build.sh bench --cm` counts
`mobydick-hard.md` sending **2,668** lines through the per-line loop (10,231
more are hopped). Do not read the counter as a cost without measuring one.

The document uses 16 bytes per node. Moby-Dick's 8,389 nodes occupy about 131
KB, roughly 0.1x its source size. Node count tracks source *lines*, not just
constructs: inline text is one chunk per line, so the soft-wrapped
`mobydick-hard.md` holds 21,268 nodes (332 KB, 0.3x input) for the same book.

A caution the two fixtures above are there to enforce: a whole-paragraph scan
gated on a per-line bitmap costs the paragraph, not the line. The bitmaps
`scan_nl_stop` builds are cheap to *query* and that makes them tempting as
gates, but a gate that is a superset of the thing it guards will open on the
first false positive in a range and pay for all of it. `range_has_hard_break` is
the shape that works: query the wide bitmap, then settle the question precisely
on the few positions it flagged, rather than widening the gate or building a
second bitmap for every document to carry.

## Future work

-   Consider opt-in Unicode unordered-list markers `•` (bullet) and `·` (middle
    dot) in a future dialect or extension. Gruber mentioned `•` as plausible
    with modern UTF-8 in his [2017 note on unordered lists](https://daringfireball.net/2017/07/unordered_lists_in_markdown);
    he did not add it to Markdown's published syntax, and `·` is a separate
    project idea.
    Design their UTF-8 recognition, indentation/continuation, and formatter
    round-trip together; neither the Markdown nor CommonMark dialect accepts
    them as list markers today.

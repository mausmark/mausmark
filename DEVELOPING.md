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
./build.sh fmt-check [file|dir ...]
./build.sh bench [input-file]
./build.sh cli
./build.sh wasm
./build.sh wasm-core
./build.sh wasm-check
./build.sh bench-wasm-build [file.md|dir ...]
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
`bench-wasm-build` builds temporary SIMD AST-only WASM binaries at `-Oz`,
`-O2`, and `-O3` and reports their byte sizes and Markdown/CommonMark parse
throughput. It defaults to `mobydick.md` and `mobydick-hard.md`; directories
expand to their immediate `.md` files. Node is required and Bun is measured
too when installed. Each runtime/optimization/dialect combination gets a
fresh process; timing covers only `mm_parse_dom` with input and arena already
in WASM memory (not module startup or the JS package API). Ratios compare
dialects and optimization levels within one runtime and fixture. The temporary
binaries are removed on exit; this does not change `dist/` or `web/`.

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

Measured on an M3 Pro, cache-resident, sanitizer-free, `clang -O2`, 2026-09-29.
Absolute figures are the median across ten differently aligned builds (five
~250-ms repetitions per phase per build). Changes compare this revision
against `285869b`: each build is paired with the same code alignment, and the
delta is the median of those ten pairs, not a ratio of the rounded absolute
figures. The Moby-Dick rows use `test/bench.c`:

| Input | To AST | To HTML | AST change (wins) | HTML change (wins) |
|---|---:|---:|---:|---:|
| `mobydick.md` (1.2 MB, prose) | 5.13 GiB/s (~0.219 ms) | 3.17 GiB/s (~0.354 ms) | +9.2% (10/10) | +6.3% (10/10) |
| `mobydick-hard.md` (1.2 MB, wrapped) | 3.74 GiB/s (~0.303 ms) | 2.27 GiB/s (~0.498 ms) | +6.5% (9/10) | +3.8% (8/10) |

Other real input shapes, each file parsed separately with
`test/bench_ast_batch.c` (the pinned curl/tldr corpora below):

| Input | AST time | HTML time | AST change (wins) | HTML change (wins) |
|---|---:|---:|---:|---:|
| curl (910 files, median 1.7 KB) | 4.13 µs/doc | 6.18 µs/doc | +4.5% (9/10) | +4.2% (10/10) |
| tldr (5,519 files, median 0.5 KB) | 1.13 µs/doc | 1.64 µs/doc | +3.8% (8/10) | +3.4% (10/10) |

The changes since `285869b` are all in the parse:

-   the small per-line helpers (`bits_next`, `node_create`, `match_prefix`,
    `list_marker`, `emit_slice_as`, `emit_text_run` and a few more) are forced
    inline, because `parse_doc` is past clang's inlining budget;
-   a leaf with no live inline special takes the plain-text path whatever its
    segment count, so quoted and list paragraphs skip the tokenizer, and `( ) ] !`
    alone no longer count as live;
-   the setext lookahead's prefix match is reused by the next line's turn;
-   quoted continuation lines are hopped the way depth-0 continuation lines
    already were.

Render-only timings move −0.3% to −1.4%, since `bits_next` is inlined into the
escaper too. The gains are largest on quote-heavy documents: on the ten Daring
Fireball articles used as a reference row (not in the repo), AST gains run from
+2.4% to +51.9%, and the row's mean AST time went from 40.3x to 34.1x memcpy.

On CommonMark input, the same paired AST batch comparison finds curl +3.6%
(9/10 layouts) and tldr +3.3% (9/10 layouts). HTML figures above use the
default Markdown input and output conventions.

Run `./build.sh bench <file>` to reproduce native measurements. The wasm build
runs at roughly 0.55-0.65x native speed on the tested inputs. Its SIMD parse
moved +10% on `mobydick.md` and +15% on `mobydick-hard.md` (single runs).

`test/bench.c` times one document in a loop, so the branch predictor learns it:
a looped article loses 2-4% of its cycles to mispredicts, while curl and tldr,
concatenated into one document that never repeats, lose 27% and 15%.
Mispredict-bound work only shows on input like that.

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
ends (19,343 against 6,581) and 2.5x the nodes, and costs ~1.4x the AST time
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
-   Markdown dialect: a `"` inside a link title, escaped or bare, stops both
    the inline link and the reference definition from parsing; the source
    comes out as literal text. Markdown.pl 1.0.2b7 links all of them:
    `[x](/a_b "t\"q")` and `[x]: /a_b "t\"q"` give `title="t\&quot;q"`
    (backslash kept), `[x](/a_b "t"q")` gives `title="t&quot;q"` (the last
    quote closes). `--cm` already matches cmark (`t&quot;q` for the escaped
    form, literal text for the bare one). Decide whether to keep the backslash
    as Markdown.pl does or drop it as cmark does.

### Performance

#### Direct release comparison: v0.2.0 → `5e7bbb0` (2026-10-01)

README runtime comparison on updated fixtures: five alternating Node 26.3.1 /
Bun 1.4.2 pairs, same SIMD WASM binary and batch harness, matching AST signatures
across runtimes. Node/Bun medians in µs/document: prose Markdown 302.612/261.438,
prose CommonMark 306.821/258.691; wrapped Markdown 425.947/304.000,
wrapped CommonMark 432.113/305.849; Pro Git Markdown 35.396/30.809;
tldr CommonMark 1.708/1.534. README combines the close Moby-Dick dialect
results with rounded figures. Script and full samples are preserved as
`readme-runtime-compare.py` and `readme-runtime-results.json` in the session
temporary directory.

Subsequent Moby-Dick fixture update: five alternating old/new input pairs on
the same `5e7bbb0` SIMD WASM binary (Node 26.3.1, same harness) gave updated
prose 303.618/310.395 µs (Markdown/CommonMark), 1,204,076 bytes,
3.966/3.879 GB/s; updated wrapped text 425.259/430.309 µs, 1,193,235 bytes,
2.806/2.773 GB/s. Same-session old-input medians were 345.594/361.541 µs for
prose and 514.713/568.106 µs for wrapped text. Paired throughput changes were
+12.95%/+15.40% and +19.15%/+33.15%, respectively. These are fixture effects,
not additional parser gains; the release comparison below still refers to the
old fixtures. README absolute figures now use the updated inputs. Input hashes,
binary hash, all samples and the rerun script are preserved in the session
temporary directory as `moby-update-wasm-results.json` and
`moby-update-compare.py`. Old/new AST signatures are not expected to match
because the source content changed.

Measured directly, not compounded from incremental deltas. Baseline is
`9fe6cd3` (`v0.2.0`), candidate is committed `5e7bbb0`; neither includes the
later experimental variants. Apple M3 Pro, Homebrew clang 22.1.7, `-O2`, no
PGO/sanitizers/stat counters. Native comparisons use ten paired code layouts,
alternating run order and the median of paired throughput ratios; each cell
is the harness's five ~250-ms repetitions. Inputs and allocations are prepared
outside timing and real documents are parsed separately.

WASM is the AST-only SIMD build at the same optimization level, measured in
Node v26.3.1 with five alternating pairs and a fresh process per binary/dialect/
fixture combination. The batch harness preloads inputs, reuses one arena,
calibrates to ~250 ms, warms for at least 300 ms and takes five repetitions.
Timing includes the JS iteration/export-call overhead, but excludes module
loading, input copying, AST reads/hashing and allocation. These are parse-to-AST
figures, not HTML rendering or package-API latency. All native AST hashes and
WASM node signatures match between revisions.

| Input / dialect | Native throughput change (wins) | Node WASM throughput change (wins) |
|---|---:|---:|
| Moby-Dick prose / Markdown | +9.87% (10/10) | +5.48% (5/5) |
| Moby-Dick prose / CommonMark | +8.68% (10/10) | +5.65% (5/5) |
| Moby-Dick wrapped / Markdown | +17.22% (10/10) | +5.61% (5/5) |
| Moby-Dick wrapped / CommonMark | +14.75% (10/10) | +5.09% (5/5) |
| curl / Markdown | +4.37% (9/10) | +1.84% (5/5) |
| curl / CommonMark | +3.53% (9/10) | +2.09% (4/5) |
| Pro Git / Markdown | +11.33% (10/10) | +4.39% (5/5) |
| Pro Git / CommonMark | +6.60% (10/10) | +1.48% (4/5) |
| Daring Fireball b1–b10 batch / Markdown | +4.29% (9/10) | +2.98% (5/5) |
| tldr / CommonMark | +1.91% (8/10) | −0.15% (2/5; effectively flat) |

Stripped AST-only SIMD WASM size is 95,620 → 96,166 bytes: +546 bytes (+0.57%).
ABI, 16-byte node layout and parsing semantics are unchanged. Native medians
for Markdown prose/wrapped are 212.428/282.261 → 194.070/240.875 µs/document;
the throughput deltas above are paired ratios, not ratios of these independent
medians. Scripts and raw data are in the session temporary directory:
`release-compare.py`, `release-native-results.json`, `release-wasm-batch.mjs`,
`release-wasm-compare.py`, `release-wasm-results.json`. Source snapshots are
rebuilt from the two git revisions; no working-tree experimental code is timed.

#### Non-PGO investigation ledger (2026-09-30)

The remaining PGO gain is the target, not a promise that each source change
must improve throughput. Preserve failed variants and use them to distinguish
mechanisms. Current experiments use full source-to-AST batch timing and both
dialects; ten-layout comparisons alternate candidate/reference run order.
Experimental parsers, scripts and raw JSON results were kept outside the repo in
the session's temporary directory; they were gone by 2026-10-01, so re-checks
start from rebuilt prototypes. No experimental compiler flags are enabled in
shipping builds.

- [x] **Separate inlining from placement.** With the held-out Pro Git profile,
  disable inliner cost-benefit analysis and set hot/local-hot thresholds to 225:
  most PGO gains remain (+23%/+35% Markdown prose/wrapped in a three-pair screen).
  Disable probability-driven machine block placement: the gains largely vanish.
  Also measure the non-PGO no-placement control, which itself loses throughput.
  This implicates placement and its interactions, not an exact additive cost
  attribution. It does not isolate profile effects on earlier optimization passes.
- [x] **Inline the whole resolver only at blank-line paragraph completion.**
  An always-inline, flatten wrapper gives Markdown +0.48% prose, −1.97% wrapped,
  −0.56% curl, +0.34% tldr; CommonMark +1.21%, −5.30%, −0.15%, −0.40%.
  Flattening is broader than PGO's selective inlining; reject this variant,
  not the entire call-site specialization hypothesis.
- [x] **Inline only the plain-text resolver at that call site.** Keep token
  resolution out of line: Markdown +0.96%, −0.36%, −0.28%, +0.40%; CommonMark
  +0.24%, −3.27%, −0.59%, −1.75% (prose/wrapped/curl/tldr). Thus this simple
  split alone is insufficient; moving plain code into the caller does not
  reproduce the profile-driven layout.
- [x] **Outline fence content processing.** Markdown −1.63%, −2.40%, +0.17%,
  +0.11%; CommonMark −1.43%, −5.18%, −0.02%, −0.22%. A smaller line loop alone
  is not sufficient.
- [x] **Combine fence and HTML outlining.** Markdown −2.81%, −2.94%, −0.28%,
  +0.32%; CommonMark −0.23%, −0.67%, −0.19%, −0.61%. No useful combination yet.
- [x] **Try different placement/tail-duplication heuristics without a profile.**
  Extended-TSP placement with `ext-tsp-apply-without-profile` hurts prose and
  wrapped text in the three-pair screen. Raising `tail-dup-placement-threshold`
  to 16 initially looked promising on CommonMark wrapped (+8.8%), but ten-layout
  validation gives −0.17% (4/10): do not treat the screening result as established.
  The same validation gives Markdown wrapped +3.38% (8/10), but Markdown tldr
  −1.52% (2/10). Keep this as a clue about join-block duplication, not a build flag.
- [x] **Shorten the ordinary-content route after indentation handling.** First
  try an ASCII-letter gate, then a 256-byte block-initial classifier that skips
  fence/HTML/reference/thematic/list recognizers on non-marker bytes. Preserve
  setext lookahead, open block handling and container precedence. Retain the
  classifier: Markdown prose +5.45% (10/10), wrapped +5.31% (8/10), curl +0.69%
  (9/10), tldr +0.40% (6/10); CommonMark +3.43% (10/10), +3.49% (8/10), +0.38%
  (6/10), +2.44% (8/10). Expanded tests find Pro Git +3.51%/+1.82% (8/10 each)
  and short curl +2.20%/+1.43% (8/10, 9/10). Container/code subsets have no
  established regression. Tldr varies between sweeps; do not claim its gain.
  Node SIMD WASM five-pair checks show mostly neutral/small positive results:
  Markdown prose +1.87% (5/5), wrapped approximately flat; CommonMark prose
  +1.16% (5/5), wrapped +1.91% (4/5). The first Pro Git chapter regresses
  −1.27% in CommonMark (0/5), while summed per-file times over all English
  chapters have noisy positive medians (+1.40% Markdown, +1.25% CommonMark,
  three pairs, 2/3 each). Keep this per-document caveat, not a universal WASM
  speedup claim. Native/WASM/package/spec/golden gates pass; 2,048 generated
  byte-prefix/context cases and real corpus AST hashes match in both dialects
  (2026-10-01).
  Follow-up on `~/projects/mausmark-corpora/df/b1.md` through
  `b10.md`: Markdown batch +1.75% (10/10 layouts); nine individual articles
  gain +1.38% to +4.03% with at least 8/10 wins, b9 is flat (+0.06%, 5/10).
  CommonMark batch +0.83% (8/10); individual gains range +0.08% to +2.85%,
  with b2/b3/b4/b7/b10 winning at least 8/10. All article AST hashes match.
  Individual comparisons use the harness's higher-resolution us/doc output,
  not its rounded ms/batch output. An initial article sweep had a recording
  indentation error; its incomplete pairs were discarded and the entire sweep
  rerun. Raw paired results are in `bench-ordinary-table-articles.json` in the
  session temporary directory.
- [ ] Identify which hot join blocks PGO duplicates/reorders; compare machine
  code with default and raised tail-duplication thresholds before changing source.
  Then duplicate in source only the blocks the wrapped path runs, leaving the
  ones tldr runs at the default: the aim is the Markdown wrapped +3.38% without
  the tldr −1.52%.
- [ ] **Re-validate forcing `parse_html_block` out of line.** Ten paired layouts
  gave Markdown +0.46% prose (5/10), +3.15% wrapped (7/10), +1.26% curl (7/10),
  +1.09% tldr (8/10); CommonMark +0.93% (8/10), +0.80% (6/10), +1.26% (7/10),
  +0.19% (5/10). AST hashes matched in both dialects. No cell lost; the
  prototype was removed for falling short of PGO, not for a regression.
  Moby-Dick contains no `<`, so the wrapped +3.15% is a `parse_doc` layout
  effect, on the same fixture and of the same size as the tail-duplication
  +3.38%: check whether both move the same blocks, and measure them together.
  Add the article row; seven of its ten articles have line-initial HTML.
- [ ] Extract or duplicate a compact paragraph continuation/completion path,
  targeting those blocks rather than reducing total function size indiscriminately.
- [x] **Direct root-paragraph entry** (2026-10-01, against `48e2652`). When
  depth is zero, no fence/HTML block is active, and the line starts with an
  ASCII letter, skip prefix/blank/container/indent dispatch and go directly to
  the ordinary-line path. Still close any indented block and run setext
  lookahead. Compare baseline, narrow letter gate and a broader shared-table
  gate in the same ten-layout sweep, rotating run order among all three.
  Retain the narrow gate: Markdown prose +5.06% (10/10), wrapped +7.09% (10/10),
  curl +1.74% (9/10), Pro Git +8.47% (10/10); CommonMark curl +2.16% (10/10),
  Pro Git +4.51% (10/10), tldr +0.29% (6/10). The article batch is effectively
  flat in this sweep (+0.06%, 5/10). A preceding two-way sweep also found
  CommonMark prose +4.96% (9/10) and wrapped +4.31% (9/10).
  The broader gate gives comparable gains but no consistent head-to-head
  advantage; retain the narrower change without modifying the committed
  classifier. Tldr's intended dialect is CommonMark; legacy-Markdown timings
  there are stress tests, not primary product-performance evidence. Curl and
  Pro Git are still reported in both dialects, not assigned an intended dialect.
  Node SIMD WASM five-pair medians: prose +3.05%/+4.41%, wrapped +5.20%/+2.85%,
  first Pro Git chapter +2.76%/+4.61% (Markdown/CommonMark). README and article
  b3 are mixed: Markdown −2.63%/−1.26% (2/5 each), CommonMark −0.23%/+1.03%
  (1/5, 4/5), so this is not a universal per-document WASM gain. All AST hashes
  match; full correctness gates pass. `root_plain_dispatch_transitions` pins
  code closure, setext lookahead and active raw-block precedence. Scripts,
  parser variants and JSON results are preserved in the session temp directory
  (`root-compare.py`, `root-head-to-head.json`, `root-narrow-wasm.json`).
- [ ] Outline reference-definition handling and test useful combinations.
- [ ] Reprofile promising candidates, quantify the remaining PGO gap, and check
  native/WASM correctness and performance before retaining production changes.

##### Follow-up against `5e7bbb0` (2026-10-01): rerun candidates

**Timing caveat:** these sweeps were long and the machine was used for other
work during them. Treat the numbers as exploratory observations, not firm
rejections or isolated causal evidence. Alternating paired run order and ten
code layouts do not eliminate workload/frequency interference. No variant from
this follow-up is retained; all remain eligible for an idle-machine rerun.

A three-pair held-out PGO remeasurement found Markdown prose +24.18%, wrapped
+23.19%, curl +6.00%, tldr +11.04%; CommonMark +24.20%, +18.70%, +9.67%,
+11.15%. Training still uses Pro Git English and repo documentation in both
dialects. This suggests remaining headroom but does not precisely attribute
the reduction from earlier PGO measurements.

All eight variants below were compared independently to `5e7bbb0`, using
Homebrew clang `-O2`, full source-to-AST batch timing, ten paired code layouts,
alternating candidate/reference run order and matching AST hashes in both
dialects. Article timings visit b1–b10 separately in one batch. Tldr's primary
dialect is CommonMark; legacy-Markdown tldr remains a secondary stress test.

| Variant | MD prose | MD wrapped | MD curl | MD articles | CM curl | CM tldr |
|---|---:|---:|---:|---:|---:|---:|
| Container route at redispatch | −1.45% | −1.57% | −0.17% | −0.08% | −0.70% | +0.34% |
| Fully matched open-paragraph continuation | −0.42% | ~0% | −0.43% | +0.86% | ~0% | +0.17% |
| Single quote, after prefix matching | +0.46% | +1.55% | −0.50% | +1.68% | −0.58% | +0.88% |
| Single quote, direct prefix scan | −2.76% | −2.47% | −1.62% | +0.19% | −1.49% | −1.76% |
| Post-prefix quote route, Markdown only | −1.14% | +0.53% | −0.78% | +0.91% | −0.76% | −0.04% |
| Root paragraph, early blank completion | +2.44% | +1.34% | −1.55% | +0.86% | −0.80% | −2.64% |
| Root blank, short exit at existing flush | −0.17% | −1.52% | −1.20% | −1.04% | −2.62% | −1.06% |
| HTML outlining on updated baseline | −2.89% | −2.43% | −1.84% | +0.20% | −1.84% | −0.43% |

Recipes for rebuilding the experiments if temporary snapshots are unavailable:

1. **Redispatch route:** after prefix/lazy/list-blank handling, before opening
   quotes, gate on `depth > 0`, letter-start `rest`, and no partial tab. Close
   indented code, initialize ordinary-line offsets/content and jump to
   `ordinary_line`. This also handles letter-start content of newly opened items.
2. **Open paragraph:** instead put the gate immediately after prefix matching;
   require `paragraph.node`, `matched == depth`, letter-start `rest` and no
   partial tab. Reset `memo_pos` and initialize ordinary-line state. The proposed
   invariant is that an open paragraph has already settled list blanks; any
   later blank would flush it. Recheck this invariant when reconstructing.
3. **Post-prefix quote:** restrict (2) to `depth == 1` and `stk[0].kind == C_QUOTE`.
4. **Direct prefix:** for an open single-quote paragraph, call `quote_text_start`
   before generic prefix matching. On success set matched depth to one, source
   offsets and the space-only CommonMark cursor; jump to `ordinary_line`.
5. **Markdown-only quote:** add `!indent_cm` to (3); leave CommonMark on its
   original source path. Code-layout effects still affect both dialects.
6. **Early root completion:** after the root letter-start fast path, before
   prefix matching, test `depth == 0 && paragraph.node && is_blank(line)`;
   reset the memo, flush, advance and continue.
7. **Existing blank-site exit:** instead, immediately after `FLUSH_PARA()` in
   the existing blank branch, advance/continue for `depth == 0 && !indented.node`.
   Keep deferred indented-code blanks on the normal path.
8. **HTML outlining:** add `__attribute__((noinline))` to `parse_html_block` only.

Temporary artifacts live under
`/private/var/folders/nb/9ytlckrd3d7cp72f4gpp7cq80000gn/T/opencode/`:

| Variant | Parser snapshot | Raw JSON |
|---|---|---|
| 1 | `container-redispatch-parser.c` | `bench-container-letter-route.json` |
| 2 | `container-open-para-parser.c` | `bench-container-open-para-route.json` |
| 3 | `quote-post-prefix-parser.c` | `bench-quote-open-para-route.json` |
| 4 | `quote-direct-prefix-parser.c` | `bench-quote-direct-prefix-route.json` |
| 5 | `quote-markdown-only-parser.c` | `bench-quote-markdown-only-route.json` |
| 6 | `root-blank-early-parser.c` | `bench-root-blank-completion.json` |
| 7 | `root-blank-short-exit-parser.c` | `bench-root-blank-short-exit.json` |
| 8 | `html-outline-after-root-parser.c` | `bench-html-outline-after-root.json` |

The JSON retains both dialects, container-subset results and individual pairs
for recomputing win counts. Temporary files are not durable project artifacts;
the recipes above are the permanent rerun record. Rebuild against the desired
baseline, verify AST hashes/correctness, then benchmark on an idle machine before
accepting or rejecting these ideas. Avoid assuming that an early-exit branch
must save cycles: check generated block layout and register lifetimes too.

The individual resolver and fence prototypes passed sanitizer tests. All source
variants matched AST hashes on prose/wrapped/curl/tldr in both dialects.
The resolver/fence prototypes are not retained; the ordinary-content classifier
is retained. Three-pair screens are exploratory; promotion requires
paired-layout validation and broader regression checks.

Two gaps limit the rejections above. No variant was timed on the article row
(df b1–b10), the input shape where the 2026-09-29 changes gained most. The
resolver, fence and combined-outlining figures carry no win counts, and the
tail-duplication row shows a screen moving from +8.8% to −0.17% under
validation.

Ordered by expected effect on source → AST. Figures are 10-layout paired
measurements against `285869b` unless noted.

-   **PGO.** A clang `-fprofile-instr-generate`/`-use` build is +26% to +43%
    to AST on the reference articles, +36% on `mobydick.md`, +8% on curl and
    +21% on tldr. A profile trained without the measured files gives +30% to
    +36% on those articles and on Moby-Dick, and +5% on curl.
    -   Mechanism: block layout from real frequencies. It cuts front-end
        stalls from 29% to 17% of cycles on a quote-heavy article. In single
        builds, turning off hot/cold splitting and the outliner loses nothing,
        and turning the inlining back down to normal thresholds keeps +24-29%.
    -   Source hints don't reproduce it (see below); forced inlining got part
        of it.
    -   Open: whether a native-trained profile applies to the wasm build, and
        where the profile lives and how it is refreshed.
    -   Current-tree check (2026-09-30, Homebrew clang, three alternating pairs,
        not a ten-layout comparison): training on Pro Git English plus README
        and DEVELOPING in both dialects still gives Markdown AST +31.5% prose,
        +30.4% wrapped, +6.7% curl and +15.4% tldr on held-out inputs;
        CommonMark +28.8%, +34.5%, +9.5% and +15.3%. All AST hashes match.
        Compiler remarks show selective `resolve_segs` inlining at the blank-line
        paragraph flush; `parse_doc`'s stack frame grows from 1,232 to 1,360 bytes.
        Thus smaller total function size alone does not explain this profile's
        gains; investigate hot-path layout and selective paragraph inlining.
-   **Line-offset array.** Newline offsets written during `scan_nl_stop`'s
    existing per-newline walk, one store and 4 bytes per line; keep the bitmap
    for short-line input.
    -   Readers: the `parse_doc` line loop, the setext lookahead,
        `emit_text_lines`' cuts (`bits_count` becomes an index difference), and
        `resolve_segs`' multiline test. Today there are 3.7-4.8 `bits_next`
        calls per line with variable trip counts, and `emit_text_lines` is
        10-17% of AST on wrapped or quoted input.
    -   Risk: keeping the line index in step with `pos` at every multi-line
        jump (hop, HTML block, refdef groups, two-line setext).
    -   Prototype the line loop and `emit_text_lines` first.
-   **Branch-reduced line dispatch.** Mispredicts are 27% (curl) and 15% (tldr)
    of cycles on non-repeating input; see the predictor note above. Measure
    again after the line-offset array before designing a table-driven
    dispatch on the first content byte.
-   **Escape bitmap (HTML).** `esc_bitmap_build` is a second whole-document
    sweep that every source → HTML call pays and never reuses: 7-14% of HTML on
    prose. The render row of `test/bench.c` reuses the cached bitmap and hides
    it.
-   **Wider container hop.** Nested quotes and list-item continuation lines
    still take the per-line dispatch. Count their traffic before building it;
    the reference articles barely have any.

Tried with no gain; don't retry without a new mechanism:

-   Passing `aux` into `emit_one` to write the complete node instead of
    patching `aux` afterward in `emit_slice_as` and `emit_chunk_cb`. Expanded
    ten-layout paired full-parse timings (alternating run order, both dialects)
    confirmed a small Markdown tldr gain (+0.66%, 8/10), but not a general win:
    Pro Git −0.47%/−0.19%, container-heavy curl −0.99%/−1.28%, code-heavy curl
    +1.04%/+1.37%, link-heavy curl +0.78%/+1.33% (Markdown/CommonMark).
    The curl subsets overlap: 19 files with at least five Markdown links,
    53 with at least ten quote/list lines, 413 with at least ten indented or
    fence lines, and 225 under 1,000 decoded characters. All subset and Pro Git
    AST hashes matched in both dialects. Three alternating Node SIMD WASM
    pairs on prose, wrapped Moby-Dick and README were mixed (median deltas
    −4.08% to +2.00%); all node signatures matched. Prototype removed rather
    than trading container performance for a sub-percent tldr gain (2026-09-30).

-   `__builtin_expect` hints. Eight by hand were neutral to −4%, and ~700
    generated from llvm-cov branch bias (≥98% one way in every run, both
    dialects) were −1% to −6%.
-   `-O3`, `-mllvm -inline-threshold=500` or `=2000`, `-fno-jump-tables`.
-   Retaining the first newline found by `resolve_segs` in `Parser`, then
    branching in `emit_text_lines` to reuse it before falling back to
    `bits_next`. Against the bitmap-cursor version of text emission, ten paired
    layouts (alternating candidate/reference run order, full parse timing with
    `bench_ast_batch`) gave Markdown AST throughput deltas of −0.46% prose,
    −1.39% wrapped, −0.25% curl and −0.09% tldr; CommonMark was +0.23%, −1.38%,
    −0.31% and −0.70%. None won 8/10 pairs. Duplicate work exists, but adding
    this per-run branch and state did not produce a gain (2026-09-30).
-   Folding a quoted line's soft break into the next line's chunk instead of a
    zero-length `MM_JOIN_NL` chunk. It had 27% fewer nodes on a quote-heavy
    article and was −0.4% to −1.9% to AST: the pending-join bookkeeping in every
    flush costs more than the node stores it removes.

`STATS=1 ./build.sh bench-ast-batch --stats <files|--list=...>` also reports
text-run shapes and first-newline lookups that repeat leaf classification.
These are event counts, not timing attribution. In the Markdown dialect:

| Input | Text runs | Single-line leaf | No cut | One cut | Multiple cuts | Repeated first newline |
|---|---:|---:|---:|---:|---:|---:|
| wrapped Moby-Dick | 3,820 | 1,477 | 342 | 373 | 1,628 | 1,867 |
| curl | 53,728 | 20,264 | 17,058 | 9,726 | 6,673 | 11,250 |
| tldr | 55,979 | 35,868 | 13,128 | 6,983 | 0 | 5,227 |

The cut buckets describe the bounded zero-copy batching path only; seven curl
runs use the general path. The repeat count is a subset of cut-bearing runs,
not another run category. `BENCH_STATS` adds the classification offset and
counters only to counting builds; normal builds carry neither.

The zero-copy emitter now writes the optional pre-newline text node once, then
writes every post-newline node unconditionally (including empty join nodes).
For one cut it writes the second node directly, without setting up the bitmap
cursor. Ten paired layouts against the preceding conditional-store emitter
(full `bench_ast_batch` parse timing, alternating candidate/reference run
order) gave +2.74% Markdown and +5.24% CommonMark on wrapped Moby-Dick
(8/10 and 10/10 wins). Markdown prose was +0.68% (7/10); curl and tldr
were near flat in both dialects. A version without the one-cut case slowed
short-document workloads, where one-cut runs dominate (2026-09-30).

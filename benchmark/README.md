# Mausmark benchmarks

Run from the repository root. The drivers share Markdown fixtures in
`test/cases/` with the correctness suites.

| Measurement | Command | Driver |
| --- | --- | --- |
| Native parse, render, combined and memcpy | `./build.sh bench -- README.md` | `bench.c` |
| Native parse batches with document boundaries | `./build.sh bench-ast-batch -- test/cases/mobydick.md` | `bench_ast_batch.c` |
| Scalar vs SIMD WASM parse and HTML | `./build.sh bench-wasm -- --both README.md` | `bench_wasm.mjs` |
| Native comparison across ten layouts | `./build.sh bench-layout -- /path/to/reference README.md` | `bench-layout.sh` |

For the npm AST-only artifact, see [parser investigation](#parser-investigation).
For cross-parser stream comparisons, see [native retained-stream comparison](#native-retained-stream-comparison).

## Browser benchmarks

    npm run setup:chrome                       # once, if Chrome is not installed
    npm run bench:browser -- --browsers=chrome   # builds both shipping WASM artifacts
    # Reuse existing builds, or select a short run:
    node benchmark/browser/run.mjs --browsers=chrome --workloads=small --samples=3

Chrome, Safari and Firefox use the same WebDriver infrastructure as
browser tests; available browsers run sequentially. Explicit
driver/binary environment overrides from `test:browser` also apply. With
no selector, all available browsers run; finding no browser is an error.
Safari needs Remote Automation enabled. Safari Technology Preview is
opt-in with `--browsers=stp`, using its own bundled driver and explicit
STP browser capability, not regular Safari. `STPDRIVER` selects a custom
STP driver; `SAFARI_DIAGNOSE=1` enables diagnostic logs for either
Safari.

The primary target, `web`, is the actual renderer and editor-update
implementation imported by `web/index.html`. `example` uses the public
browser API and `dom-example.js`. Select with `--targets=web,example`.
Both input dialects run, with Markdown reference matching for the web
renderer. The full demo update uses the demo's fixed Markdown dialect
only.

Modes (`--modes=parse,dom,attached,layout,demo`):

-   `parse`: string → document, including encoding and reference
    preparation for the web renderer, or owned snapshot creation for the
    public API.
-   `dom`: an already parsed document → fresh detached DOM. The web
    document is borrowed WASM memory; it is not retained across parses.
-   `attached`: string → fresh DOM → replacement of attached output. No
    forced layout or paint is included.
-   `layout`: the attached path plus a forced `offsetHeight` read each
    iteration.
-   `demo`: the real demo update: source `innerText` read, parsing,
    range building, output replacement, source-span rebuilding and caret
    save/restore. Source assignment and caret setup are outside timing.
    This is a repeated update of the same text with a caret at the
    start, not simulated typing or paint latency.

`small` is a checked-in shared-subset fixture, `medium` repeats it 64
times, and `mobydick` is the existing complete large document. Documents
are not split into paragraph-sized operations. The small fixture has an
exact DOM golden checked before timing; every workload also checks
repeat-render determinism. Output signatures are reported per target,
not assumed equal: these renderers have different semantics for raw
HTML, entities, references and fenced info strings. The web renderer
additionally emits source-index attributes. Do not interpret their
timings as equivalent-work parser or renderer rankings.

Each target/workload/dialect starts in a fresh page. Initialization
(local HTTP fetch + WASM instantiation, not module import) and the first
parse are reported separately; neither is a cold-network measurement.
Each mode has a 300 ms warmup, calibrated batches aiming at 30 ms, and
seven raw samples by default. Timing happens entirely in the browser,
excluding WebDriver calls. Parse batches are capped at 65,536 documents;
DOM batches at 4,096, reduced for larger sources using an 8 MiB
input-volume budget (not a DOM memory estimate). GC is not forced or
subtracted. The DOM mode includes allocation, but not guaranteed
collection of all discarded nodes. Component timings are not additive.
External image/media/frame loads are blocked; no untrusted corpus should
be used.

JSON defaults to ignored `benchmark/results/browser.json`
(`--output=path`), including browser capabilities/versions, viewport,
CPU/OS, Git status/revision, source and binary SHA-256 hashes, raw
batches, medians and min/max variability. Keep the benchmark
foregrounded and the machine idle; run independent passes and alternate
candidate order before drawing conclusions. Results from different
engines, headless/headed modes, machines or viewport sizes are not
interchangeable. The manual **Browser benchmark** GitHub Actions
workflow publishes Chrome results as an artifact; it deliberately has no
performance threshold and is not part of `npm test`.

## Parser investigation

`investigate.mjs` and the paired comparisons run both dialects on the
two checked-in Moby Dick fixtures by default. Native runs need Node and
the native binary; only `--wasm` investigations need `npm run build`.
Run from the repository root. Build and measure sequentially:

    ./build.sh bench-ast-batch --strict -- --hash test/cases/mobydick.md
    node benchmark/investigate.mjs --native > benchmark/results/investigation-native.json
    node benchmark/investigate.mjs --html > benchmark/results/investigation-html.json
    node benchmark/investigate.mjs --render-first > benchmark/results/investigation-render-first.json
    node benchmark/investigate.mjs --render-repeat > benchmark/results/investigation-render-repeat.json
    ./build.sh bench-ast-batch --stats --strict -- --stats test/cases/mobydick.md
    node benchmark/investigate.mjs --stats > benchmark/results/investigation-counters.json
    npm run build
    node benchmark/investigate.mjs --wasm > benchmark/results/investigation-wasm-node.json
    bun benchmark/investigate.mjs --wasm > benchmark/results/investigation-wasm-bun.json

Set `PERF_WORKLOADS` to an ordered comma-separated list for investigations,
paired comparisons, or `profile-native.mjs`. `mobydick` and `mobydick-hard`
are checked in. `curl` and `tldr` use the lists from `./benchmark/bench.sh
setup` under `MAUSMARK_BENCH_CACHE` (default `.benchmark-cache`).
`grubs` requires the local `grubs.text` article, which is not distributed.
Fixture paths remain accepted as aliases. Only selected inputs are required.

    PERF_WORKLOADS=mobydick node benchmark/investigate.mjs --native
    PERF_WORKLOADS=grubs,mobydick,mobydick-hard,curl,tldr node benchmark/investigate.mjs --native

`inline-differential.mjs --corpora` also accepts `PERF_WORKLOADS`;
its default includes both Moby Dick fixtures plus curl and tldr.

For Markdown pipe tables, compare these three parse-only workloads
separately. The misleading fixture has invalid divider cells and
header-count mismatches; the dense fixture produces table nodes, so its
timings are not equivalent work on parsers without tables.

    python3 benchmark/pipe-tables.py .benchmark-cache/pipe-tables
    ./build.sh bench-ast-batch -- --samples test/cases/mobydick.md
    ./mausmark_bench_ast_batch --samples .benchmark-cache/pipe-tables/misleading.md
    ./mausmark_bench_ast_batch --samples .benchmark-cache/pipe-tables/dense.md

Native results include raw samples and an untimed logical AST hash. WASM
results separate the public Node entry-point API (string to owned
document) from resident input/export-call parsing, and report
initialization, first batch, node counts, AST signatures, and a separate
adapter-retry diagnostic pass. Component
encoding/input-copy/snapshot-copy microbenchmarks are **not additive**:
allocation, GC, memory layout, and arena sizes differ. Snapshot-copy
tests measure byte volume and allocation, not access to a retained valid
document. The API loop discards documents; it does not characterize
retained-document memory usage or DOM work. Each workload/dialect uses a
fresh process; repeated candidate comparisons still need alternating
order and independent passes. The first batch is not per-file cold
latency. Core WASM memory is deliberately pre-grown, not a
package-memory footprint estimate. Source/binary hashes identify local
modifications as well as the recorded Git revision.

The render modes measure batches directly from independently retained
native ASTs. First-render batches are reparsed outside the clock, so
caches start empty; repeat-render batches reuse caches. First/repeat
HTML must agree before timing. One clock interval is used per batch, not
per document; its overhead matters for single-file microsecond results.
These modes reserve an arena per document and are not measurements of
the parser's single reused-arena footprint. Neither includes source
parsing, output decoding, or DOM construction in its timing.

For paired source experiments, preserve baseline/candidate artifacts
separately:

    node benchmark/compare-native.mjs /path/to/baseline /path/to/candidate
    node benchmark/compare-wasm.mjs /path/to/baseline.wasm /path/to/candidate.wasm
    bun benchmark/compare-wasm.mjs /path/to/baseline.wasm /path/to/candidate.wasm

Both drivers check AST agreement before accepting timings and default to
three alternating passes (`PERF_PASSES=1` is a screen, not
confirmation). Native results include raw samples and paired ratios.
WASM uses the existing calibrated core-only worker, not
the public API loop. Native layout checks remain necessary for promising
small changes. For external sampling of a native batch, build with
`--profile`, then set `MAUSMARK_PROF_BATCH=10000` when invoking
`mausmark_bench_ast_batch --list=...`; it runs only parsing, without
per-document timers or the memcpy benchmark. Do not report sampler-build
throughput.
`node benchmark/profile-native.mjs ./mausmark_bench_ast_batch /path/to/results`
automates five-second macOS samples of the Markdown workload batches;
profiling both dialects or instruction-level attribution requires
additional runs.

For runtime-tiering diagnostics, `WASM_BENCH_WARM_MS=2000` extends each
workload's additional warmup (default 300 ms); `PERF_WORKLOADS=tldr`
limits a paired WASM comparison. Keep these settings with results rather
than mixing different warmup policies into one headline.
`node benchmark/pgo.mjs` builds a separate native baseline/PGO pair and
records compiler commands, remarks and training hashes in
`.benchmark-cache/profiles/investigation-pgo/`. Training uses optional
Pro Git English and repository documentation in both dialects, holding
out all five investigation workloads. This does not change shipping
build policy.

## WASM build experiments

The build-matrix experiment is separate from the native comparison
below:

    ./build.sh bench-wasm-build --strict -- test/cases/mobydick.md
    ./build.sh bench-wasm-build -- --opt=Os --lto=on --binaryen=off -- README.md

`--strict` before the first `--` is a build modifier. Experiment
arguments belong after it: `--opt=O2|Os|Oz|O3` selects one optimization
(default: all four), `--lto=on|off|both` selects LTO candidates, and
`--binaryen=auto|off` controls optional Binaryen runs. A second `--`
ends experiment options before workloads. The default matrix retains the
original seven compiler variants, without O3+LTO; explicit
`--opt=O3 --lto=on` enables that candidate. Every selection includes an
O2/no-LTO reference. Workload options such as `--batch=dir` and
`--list=file` belong to the measurement driver and pass through
unchanged.

The script builds temporary SIMD AST-only binaries using the same
compiler recipe as shipping WASM, and cleans them up afterward.
`WASM_BENCH_PASSES=1` screens instead of the default three alternating
passes; `WASM_BENCH_JSON=path` saves hashes, sizes and timing samples.
These timings cover the parser export with preloaded input, not public-JS-API latency.

## WASM source to HTML: markdown-wasm suite

On December 5, 2026 (Apple M3 Pro, Node.js 26.14.0), Mausmark had the
highest measured operations/s on all 27 fixtures in the five-parser
`markdown-wasm` suite. The two WASM entries took UTF-8 buffers and returned
HTML memory views, with CommonMark parsing and pipe tables disabled.
The benchmark does not require byte-identical HTML across parsers.

| Mausmark metric | Previous full run | December 5 run |
| --- | ---: | ---: |
| Average throughput (suite MB/s) | 263.7 | 293.7 |
| Slowest fixture, `spec.md` (µs/document) | 522.5 | 481.3 |
| `inline-links-flat.md` throughput relative to markdown-wasm | 1.05× | 1.23× |

These are the suite's graph metrics: average throughput weights each
fixture equally, and maximum time is the reciprocal of the slowest
fixture's ops/s, not the slowest individual call.

## Native retained-stream comparison

For Bun's built-in Markdown API, run `bun benchmark/bun.mjs` after
corpus setup. It rebuilds the SIMD WASM C renderer and measures Markdown
string → HTML string in Bun, including WASM input encoding and output
decoding. It does **not** measure the npm AST API or join the native
render-stream leaderboard below. Bun's GFM extensions are disabled. The
CommonMark fixture `test/spec-0.31.2.json` must be cached (run
`./build.sh spec` once); `--corpus=curl` or `--corpus=tldr` selects a
single workload.

This benchmark compares the time from Markdown source bytes to a
retained render stream: the flat, byte-comparable record encoding in
`native/stream.h`, with text already decoded and references resolved,
carrying enough structure to render the document without knowing
Markdown.

No implementation converts into another parser’s node tree to get there,
so none is measured on its home ground. Each pays for its own
representation -- cmark’s linked nodes, Comrak’s, Ox Content’s and
Ferromark’s arena ASTs, Mausmark’s packed AST, MD4C’s callbacks,
pulldown’s events -- plus the write into the shared encoding. Mausmark’s
caller-owned arena is reused capacity, analogous to pages retained by a
system allocator.

The benchmark reports the result it measures. It does not substitute a
parser’s native timing when its stream conversion loses. Differences
below the recorded 8.5% code-layout sensitivity band are labeled
inconclusive.

This system is independent of `benchmark/bench.c` and
`build.sh bench-layout`. It does not change or feed the development
performance table.

December 5, 2026, Apple M3 Pro: median source-to-stream throughput with
all seven implementations enabled (MiB/s, complete workloads).

| Corpus | Mausmark | Ferromark | Mausmark stream byte-identical to cmark? |
| --- | ---: | ---: | :---: |
| curl | 571.3 | 476.2 | No |
| tldr | 409.5 | 345.2 | Yes |
| Pro Git, concatenated | 1,222.9 | 1,203.3 | No |
| Pro Git, English chapters | 1,470.8 | 1,465.4 | No |
| Bible | 962.4 | 693.6 | Yes |
| Moby-Dick | 5,076.2 | 3,203.5 | Yes |
| Moby-Dick, line-wrapped | 2,143.6 | 1,413.8 | Yes |

The Mausmark–Ferromark gaps on Pro Git (1.6% bulk, 0.4% English) are
inside the 8.5% sensitivity band. The WASM HTML throughput gain above
does not carry over to this workload: the native headline ends before
HTML rendering.

## Requirements

-   Node.js 22.14 or newer
-   a C11 compiler, `ar`, and `tar`
-   Rust 1.95 or newer (both new engines’ minimum), required only by
    `benchmark/`
-   network access for `setup` only

`CC`, `AR`, `CARGO`, and `MAUSMARK_BENCH_CACHE` override the
corresponding tools and the default `.benchmark-cache/` location.

## Commands

    ./benchmark/bench.sh setup
    ./benchmark/bench.sh check
    ./benchmark/bench.sh run
    # Include the slower reference contender as well:
    ./benchmark/bench.sh check --all
    ./benchmark/bench.sh run --all

The default lineup is Mausmark, cmark, MD4C, pulldown-cmark, Ox Content,
and Ferromark. Comrak remains available with `--all`, but is no longer
built or timed by default: the five-round October 25, 2026 run placed it
below cmark on both complete corpora and every non-empty size bucket
(16–24% lower median throughput). Selection is explicit and stable, not
a filter that hides slow rows after a run.

`setup` downloads immutable, commit- or version-addressed source
archives, verifies their SHA-256 digests, checks the complete
selected-file manifests, and prepares a local Cargo vendor directory.
`check` and `run` are offline. Both rebuild all selected runners from
the verified source; `run` cannot time a binary left by `check`. `check`
also runs the arena-adapter unit tests. All four Rust runners' transitive
archives are pinned by their checked-in Cargo lockfiles and
vendored into the same offline cache; no runtime/npm dependency is
added.

Ox Content uses `ParserOptions::default()` (all extensions off).
Ferromark uses `ParserOptions::commonmark()` with
`image_alt_content: true`, retaining parsed image children for the
stream instead of taking a faster flattened-alt path. Both adapters use
the shared C stream writers, and parser arena teardown is inside
headline build time. Neither parses source again to recover omitted
ordered-list delimiters. Ox Content exposes only flattened image alt
text. Their mdast text nodes combine soft breaks with text; the adapter
emits explicit softbreak records for LF. Buffer differences remain
visible, even when HTML matches. Native diagnostics observe each
retained AST outside timing and are not an equivalent-output ranking.
Ferromark derives from Ox Content; these are related implementations,
not independent parser designs.

The Pro Git replay traced a parse-time regression to HTML delimiter scanning and tab-width handling in blockquote prefixes. Use the parse-only benchmark to check parser changes independently of retained-stream conversion.

The default setup obtains the permissively licensed curl headline
corpus, the CC BY 4.0 tldr corpus, and the correctness fixtures. Pro Git
is optional:

    ./benchmark/bench.sh setup --with-progit
    ./benchmark/bench.sh run --corpus=progit-bulk
    ./benchmark/bench.sh run --corpus=progit-english

Use `--corpus=curl` or `--corpus=tldr` to run one public workload. A run
includes the complete workload and every non-empty size bucket: small is
at most 4 KiB, medium is 4-32 KiB, and large is over 32 KiB.

Readable and JSON reports are written under ignored
`benchmark/results/`. JSON contains every raw sample, environment and
revision metadata, source and binary hashes, dependency pins,
correctness scores, output agreement groups, component times, memory
accounting, and native diagnostics.

## Why These Corpora

The corpus is meant to be culturally and technically neutral:
foundational tools and broadly applicable technical documentation,
rather than material identified with one language community, framework,
vendor or Markdown flavor. Selections are whole documented directories,
never hand-picked favorable files, and a corpus is never silently
refreshed when upstream changes.

**curl documentation is the headline workload.** Permissively licensed,
ordinary infrastructure documentation, redistributable, and reproducible
by commercial users without a license question. It supplies varied
medium-sized documents with headings, prose, links, lists, code, tables
and metadata, and each file is parsed as its own document rather than
concatenated.

**tldr pages are the small-document workload.** Thousands of short
practical pages, parsed separately, which is what makes them measure
per-document call and allocation overhead instead of throughput. The
`{{...}}` placeholders are corpus-native text and are not rewritten.

**Pro Git is the bulk workload and exists for one reason**:
methodological comparability with cmark’s own published benchmark, which
concatenates it. That is why it is reproduced in cmark’s language order
rather than chosen on its merits, and why it is optional — see Pinned
Inputs for how the concatenation is built and where it deliberately
differs from cmark’s Makefile.

**The CommonMark suite is correctness only.** Its examples are
specification cases rather than naturally authored documents, so using
them as a speed corpus would tie the result to one flavor.
`test/spec.mjs` remains Mausmark’s own compliance gate and is untouched
by this benchmark.

## Pinned Inputs

| Input                    | Release           | Commit                                      |
| ------------------------ | ----------------- | ------------------------------------------- |
| cmark                    | 0.31.2            | `eec0eeba6d31189fd828314576494566d539b1e3`  |
| MD4C                     | v0.6.0            | `7fc1815a5eeba2af7d6120a76202bf59f3b6e6e4`  |
| pulldown-cmark           | 0.13.6            | `014b61d38d235f382935bb676bab872b7680afa2`  |
| Comrak                   | 1.2.0             | `d9cf1705672f5a34e959a8db7c388a998c5d1b6b`  |
| Ox Content               | 3.9.0             | crates.io archive + Cargo lock SHA-256 pins |
| Ferromark                | 4.1.0             | crates.io archive + Cargo lock SHA-256 pins |
| curl docs                | curl-8\_22\_0     | `01346829096c61b372692f6dc43ffa778c6caccd`  |
| tldr pages               | v2.3              | `3b17800dbd75c5e19287e2f955c5886c446d2ec3`  |
| Pro Git first edition    | archived revision | `61833a527c6ac0c44cc40793c034b81599c25efc`  |
| CommonMark specification | 0.31.2            | `9103e341a973013013bb1a80e13567007c5cef6f`  |

Parser archive checksums, selected byte counts, and selection digests
are in `benchmark/manifest.json`; the Rust engines' transitive archive
checksums are in their Cargo lockfiles. `benchmark/manifests/` records
every selected curl, tldr, and Pro Git file with its byte length and
SHA-256. Setup rejects missing, added, or changed selected files.

curl selects every `docs/**/*.md` file and parses each separately. tldr
selects every English `pages/**/*.md` command page and preserves
`{{...}}` placeholders. No fetched source or corpus content is committed
or included in the npm package.

The Pro Git bulk file reproduces cmark’s language order and starts with
exactly one newline. Within each language, `$lang/*/*.markdown` paths
are bytewise sorted and appended without separators. Between language
editions, the bulk file includes at least two blank lines. Unlike cmark’s
published Makefile run, the repository revision is pinned and collation
is forced to byte order. The corpus is comparable; the measured boundary
is not, because cmark’s own `bench` target measures source to HTML.

## Licenses

-   cmark and Comrak: BSD-2-Clause, with bundled notices
-   MD4C, pulldown-cmark, Ox Content, and Ferromark: MIT
-   curl documentation: curl license
-   tldr pages: CC BY 4.0
-   CommonMark specification fixtures: CC BY-SA 4.0
-   Pro Git first edition: CC BY-NC-SA 3.0

Pro Git is fetch-only, is never needed for a complete headline report,
and must not be redistributed with Mausmark. Its non-commercial
share-alike license can make that optional workload unsuitable for
commercial benchmark users.

## Render Stream Contract

`native/stream.h` defines the encoding: preorder records, one byte of
kind followed by fixed fields and length-prefixed strings, no padding
and no pointers. Two buffers are therefore equal exactly when the
documents they describe are, which is what makes byte-comparing them
meaningful.

Records use an explicit `STREAM_CLOSE` rather than a subtree-skip field.
Enter/exit is what `cmark_iter`, MD4C’s callbacks and pulldown’s events
all hand over natively; a skip field would mirror Mausmark’s packed
layout and hand it the encoding.

Every implementation reserves by the same formula from input length
(`stream_reserve_for`: four times input plus a small floor), so no
producer pays growth reallocation and none is sized by what its own
representation happens to know early. Overflow past the reservation is
recorded, not hidden: the buffer is still correct, just no longer
preallocated.

Text is written through `stream_text_append`, which grows the trailing
text record when nothing has been written after it. A producer handing
text over in fragments -- MD4C, pulldown, and Mausmark’s chunked runs --
therefore needs no buffer of its own, and a run split across chunks or
soft-wrap seams lands as one record, the way cmark’s parser coalesces.

Two record details exist to keep a distinction a length alone cannot
carry. An absent link title is not an empty one: cmark renders
`title=""` for `[a](b "")` and no attribute at all for `[a](b)`, so
`STREAM_LINK_HAS_TITLE` is a flag. A hard break’s marking spaces are not
content, and a producer that has already written the text learns of the
break one record late, so `stream_text_trim_trailing_space` drops the
space retroactively.

Before timing, every stream must:

-   open with `STREAM_DOCUMENT` and close balanced (`stream_validate`);
-   keep every length in bounds and every nesting legal;
-   render fully through `stream_render_html`, from the buffer alone;
-   reproduce byte for byte on a repeated parse.

The benchmark repeats byte-exact cmark HTML comparison over all 652
CommonMark 0.31.2 examples, rendered from each implementation’s own
buffer, and separately reports how many buffers are byte-identical to
cmark’s. A row can render correct HTML from a buffer that still
disagrees on representation, and only the second number makes a timing
row like-for-like. Both `check` and `run` compare the exact HTML and
stream mismatch lists against `correctness` in `benchmark/manifest.json`
before timing. CommonMark uses example numbers; adapter fixtures use
names. A new mismatch fails even if another example now passes. Review
resolved cases and remove them from the baseline before running again.
Invalid streams always fail. Known mismatches remain in the score and
the corresponding documents remain in timing. Real-corpus render hashes are agreement
data, not a claim that cmark’s interpretation is the universal correct
one.

`stream_render_html` uses cmark’s `strbuf` and `houdini` escapers
through cmark’s default allocator. That is output formatting shared by
the gate, not a parser representation, and it is outside every timed
path.

Mausmark’s producer walks the packed AST directly. It decodes CommonMark
entities, strips punctuation escapes, resolves references with Unicode
case folding from `src/unicode_fold.inc`, rebuilds explicit
soft/hard-break records, and joins chunked literals. Tight and loose
items both retain paragraph nodes. The converter reads ordered-list
digits through the payload accessor, fence info from the leading label,
and title presence from the title field. Image descriptions preserve
text and joins but flatten inline formatting, so their stream can differ
from cmark even when the rendered alt text matches.

MD4C attributes and callback fragments are decoded before callback
storage expires. Pulldown-cmark strings are copied before parser storage
is dropped, and its suppressed tight-list paragraphs are restored; a
list’s `)` delimiter is not exposed by its public events, which is
reported as a known gap.

cmark’s stream producer includes cmark’s private `node.h` and uses
its 0.31.2 layout to read node fields. This coupling is deliberate and
covered by the source checksums in the manifest.

The benchmark now pins Comrak 1.2.0; MDN’s Rari used 0.55.0 at the
inspected revision. The benchmark builds with `default-features = false` and parses with
`Options::default()`: no GFM tables/autolinks, smart typography, or
other extensions. This compares CommonMark interpretation, not MDN’s
full rendering pipeline. Its adapter walks the public AST iteratively
and copies decoded literals/resolved links into the same C stream
writers; scratch-AST destruction stays inside the timed build. The AST
exposes ordered-list delimiters, but conflates absent and explicitly
empty link titles. The adapter leaves that limitation visible in buffer
identity scores, without reparsing source or dropping examples.

All Rust runners use committed Cargo lockfiles and the
checksum-verified local vendor directory. Setup pins Comrak’s
transitive/build dependencies as well; `check` and `run` build with
`--locked --offline`. Comrak adapter unit tests can be run after a
benchmark build (which creates `libbenchcmark.a`):

    CARGO_HOME="$PWD/.benchmark-cache/cargo" \
    RUSTFLAGS="-C target-cpu=native -L native=$PWD/.benchmark-cache/build -l static=benchcmark" \
    cargo test --release --locked --offline \
      --manifest-path benchmark/native/comrak/Cargo.toml \
      --target-dir .benchmark-cache/build/cargo-target

Substitute `MAUSMARK_BENCH_CACHE`’s location in that command when using
a custom cache. No fetched parser sources or dependency files enter the
npm package.

## Timing And Memory

Optimized C uses `-O3 -DNDEBUG -flto -ffreestanding -march=native`. Rust
uses `opt-level=3`, fat LTO, one codegen unit, `panic=abort`, and
`target-cpu=native`. No parser-specific SIMD or LTO variant is silently
enabled. Commands and hashes are recorded in each result.

Each sample is an isolated process operation over a deterministic
document batch. Runners warm up, calibrate to approximately 250 ms, and
the orchestrator collects five samples while rotating implementation
order. Reports include median, minimum, maximum, and spread. Source
loading, manifest validation, and immutable initialization occur before
timing. That includes UTF-8 validation of every pulldown-cmark and
Comrak input, which is a pass over every source byte and happens at load
time, not inside the measured interval.

The headline interval contains construction and nothing else: no
per-document phase timer, no structural validation of a parser’s native
output, and no event or node checksum. Those cost real time and are not
part of reaching the common tree. Component splits come from a separate
instrumented pass over the same batch, and the report states what that
pass costs over the headline, so the instrumentation is visible instead
of being charged to whichever implementation happens to expose a
component boundary.

Two asymmetries are known and not corrected. pulldown-cmark and Comrak
reach the shared stream helpers across a non-LTO FFI boundary, so those
calls cannot inline the way MD4C’s and Mausmark’s do under `-flto`; the
adapters minimise the number of crossings instead, and cross-language
LTO is not worth the toolchain coupling. And `-ffreestanding` in the
recorded C flags implies `-fno-builtin` on GCC but not on Clang, so
overriding `CC` changes memcpy and memset code generation for every
implementation at once.

The headline timer ends after every stream in the batch is complete and
parser-specific objects and conversion scratch are released. Traversal,
cmark rendering, tree destruction, and OS memory reclamation are
separate lifecycle timers. Mausmark pre-grows one virtual arena to
`max(64 MiB, largest_input * 128 + 64 KiB)` and reuses it between
documents. The next parse logically resets the arena in constant time,
just as `free` can return memory to a process allocator without
returning its pages to the OS.

One full-arena decommit is measured at the end of each isolated sample,
after all calibrated timed batches, and stays outside the headline. It
does not evict the arena between timed iterations. Correctness checks
decommit before inspecting and rendering the stream, proving that no
record borrows from the packed AST. Reserved, touched, and retained
arena capacity remain separate memory diagnostics.

Reported bytes are the stream itself: `retainedBytes` is the records
written, `capacityBytes` the reservation every implementation sizes by
the same formula. The footprint column therefore compares producers
rather than allocators, and no allocator interposition is involved. It
does not capture a parser’s internal scratch. Mausmark’s virtual arena
reservation and packed payload are reported separately.

Native diagnostics are not one leaderboard. Mausmark’s packed AST,
cmark’s node tree, and Comrak’s arena AST appear together as retained
native representations -- cmark’s row is the one place a cmark tree is
still built, because its native representation is that tree and the row
has nothing else to measure. MD4C callback consumption and exhausted
pulldown-cmark events appear in a separately labeled event-floor
section. Parser components explain architecture but never replace the
source-to-stream headline. Comrak’s native diagnostic includes arena
construction and parsing; it consumes the resulting nodes and releases
the arena outside its parse timer. Its internal allocation capacity is
not measured (`nativePayloadBytes` is zero, meaning unreported, not an
empty AST).

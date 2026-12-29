# Mausmark benchmarks

Run from the repository root. The drivers share Markdown fixtures in
`test/cases/` with the correctness suites.

| Measurement                                   | Command                                                   | Driver              |
| --------------------------------------------- | --------------------------------------------------------- | ------------------- |
| Native parse, render, combined and memcpy     | `./build.sh bench -- README.md`                           | `bench.c`           |
| Native parse batches with document boundaries | `./build.sh bench-ast-batch -- test/cases/mobydick.md`    | `bench_ast_batch.c` |
| Scalar vs SIMD WASM parse and HTML            | `./build.sh bench-wasm -- --both README.md`               | `bench_wasm.mjs`    |
| Native comparison across ten layouts          | `./build.sh bench-layout -- /path/to/reference README.md` | `bench-layout.sh`   |

For the npm AST-only artifact, see [parser
investigation](#parser-investigation). For cross-parser comparisons, see
[native cross-parser comparison](#native-cross-parser-comparison).

## Browser benchmarks

    npm --prefix npm run setup:chrome                       # once, if Chrome is not installed
    npm --prefix npm run bench:browser -- --browsers=chrome   # builds both shipping WASM artifacts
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
browser API and `npm/dom-example.js`. Select with `--targets=web,example`.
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
performance threshold and is not part of `npm --prefix npm test`.

## Parser investigation

`investigate.mjs` and the paired comparisons run both dialects on the
two checked-in Moby Dick fixtures by default. Native runs need Node and
the native binary; only `--wasm` investigations need `npm --prefix npm run build`.
Run from the repository root. Build and measure sequentially:

    ./build.sh bench-ast-batch --strict -- --hash test/cases/mobydick.md
    node benchmark/investigate.mjs --native > benchmark/results/investigation-native.json
    node benchmark/investigate.mjs --html > benchmark/results/investigation-html.json
    node benchmark/investigate.mjs --render-first > benchmark/results/investigation-render-first.json
    node benchmark/investigate.mjs --render-repeat > benchmark/results/investigation-render-repeat.json
    ./build.sh bench-ast-batch --stats --strict -- --stats test/cases/mobydick.md
    node benchmark/investigate.mjs --stats > benchmark/results/investigation-counters.json
    npm --prefix npm run build
    node benchmark/investigate.mjs --wasm > benchmark/results/investigation-wasm-node.json
    bun benchmark/investigate.mjs --wasm > benchmark/results/investigation-wasm-bun.json

Set `PERF_WORKLOADS` to an ordered comma-separated list for
investigations, paired comparisons, or `profile-native.mjs`. `mobydick`
and `mobydick-hard` are checked in. `curl` and `tldr` use the lists from
`./benchmark/bench.sh setup` under `MAUSMARK_BENCH_CACHE` (default
`.benchmark-cache`). `grubs` requires the local `grubs.text` article,
which is not distributed. Fixture paths remain accepted as aliases. Only
selected inputs are required.

    PERF_WORKLOADS=mobydick node benchmark/investigate.mjs --native
    PERF_WORKLOADS=grubs,mobydick,mobydick-hard,curl,tldr node benchmark/investigate.mjs --native

`inline-differential.mjs --corpora` also accepts `PERF_WORKLOADS`; its
default includes both Moby Dick fixtures plus curl and tldr.

### Synthetic field handbook

Generate locally, then run either measurement from the repository root:

    node benchmark/handbook.mjs
    ./build.sh bench-ast-batch --strict -- --hash test/cases/mobydick.md
    PERF_WORKLOADS=handbook-all node benchmark/investigate.mjs --native
    PERF_WORKLOADS=handbook-all node benchmark/investigate.mjs --html

`handbook-all` selects the same 526,452 bytes as one `handbook`, 16
`handbook-chapters` or 1,654 `handbook-snippets`. Each name also works
independently. The seeded generator needs no downloads. `workloads.mjs`
checks the generated bytes and document boundaries before timing.

The generator groups related blocks to preserve long runs of prose and
code. Byte targets: 20% unwrapped prose, 15% wrapped prose, 15% command
examples, 15% fenced and indented code, 10% links, 8% lists, 5% tables,
5% correspondence, 3% HTML and 4% field notes (Unicode, logs, broken
markup). The mix is experimental. Repeated templates can make branches
more predictable than in independently written documents.

The combined MiB/s is total bytes divided by total time for one pass
over each size, using each batch's median. Check the three individual
rates for regressions. Markdown and CommonMark parsing stay separate;
the investigation runner uses fragment HTML for both. The native
cross-parser comparison has different table and HTML flags. Recheck
changes on real corpora before drawing conclusions.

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
WASM uses the existing calibrated core-only worker, not the public API
loop. Native layout checks remain necessary for promising small changes.
For external sampling of a native batch, build with `--profile`, then
set `MAUSMARK_PROF_BATCH=10000` when invoking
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

The [main README](../README.md#performance) pairs the WASM results
below with a separate native run on an Apple M3 Pro (Apple Clang 21).
Both report the median of three runs of five samples each. For native
throughput, divide the total input bytes by the document count and the
median `AST` time in µs/document, then divide by 1,000 for decimal GB/s.
After `./benchmark/bench.sh setup --with-progit`, run each workload three times:

    ./build.sh bench-ast-batch -- --samples test/cases/mobydick.md
    ./mausmark_bench_ast_batch --samples test/cases/mobydick-hard.md
    ./mausmark_bench_ast_batch --samples --list=.benchmark-cache/corpora/progit/english-files.txt
    ./mausmark_bench_ast_batch --samples --cm --list=.benchmark-cache/corpora/curl/files.txt
    ./mausmark_bench_ast_batch --samples --cm --list=.benchmark-cache/corpora/tldr/files.txt

The [package performance table](../npm/README.md#performance) uses the
December 29, 2026 run on AC power with 0.9.2 WASM SHA-256 prefix `3bcd519ffa8b`.
After `npm --prefix npm run build`, the `wasm-build.mjs --measure` worker timed
`npm/dist/mausmark.wasm` in Node and Bun, alternating runtime order across
three passes. Each pass used a fresh process per runtime and dialect,
with Moby-Dick, line-wrapped Moby-Dick and the nine Pro Git English
chapters in Markdown, then curl and tldr in CommonMark. Input and AST
signatures matched across runtimes and passes.

### 0.9.0 comparison with npm 0.8.0

The published baseline (`f7feaf87dabb`) and candidate (`bffa00b81cbd`)
produced matching tree hashes for 8,115 inputs in each dialect with
extensions off. Native HTML and Markdown output hashes also matched.
On the M3 Pro, six alternating pairs per dialect and workload gave
the following median changes in parse time. Negative means faster.
Wins count pairs with lower candidate time.

| Runtime | Markdown articles | CommonMark articles | Wins across 12 rows |
| --- | ---: | ---: | ---: |
| Native | −5.03% (6/6) | −2.88% (5/6) | 61/72 |
| Node WASM | −1.64% (6/6) | −3.04% (6/6) | 63/72 |

Each dialect covered ten local articles, both Moby-Dick inputs, curl,
tldr and Pro Git (bulk for native, English chapters for WASM). The
paired Node check used 100 ms warmup and five 30 ms samples per row.
No row lost a two-sided sign test at 5% or exceeded 1% median slowdown.
These are local measurements; some runs overlapped other tests.

Clang 23.1.7, AST-only SIMD build, bytes measured by `npm/test/wasm_size.mjs`:

| Build (cumulative) | Raw | gzip 9 | Brotli 11 |
| --- | ---: | ---: | ---: |
| 0.8.0 | 71,254 | 31,433 | 27,725 |
| With wikilinks | 72,804 | 32,153 | 28,377 |
| With inline math | 73,810 | 32,718 | 28,897 |
| With block math (0.9.0) | 76,278 | 33,851 | 29,807 |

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
These timings cover the parser export with preloaded input, not
public-JS-API latency.

## Native parser memory

Run the probe separately from timing. After `./benchmark/bench.sh setup --with-progit`:

    ./build.sh bench-ast-batch --stats -- --memory test/cases/mobydick.md
    ./mausmark_bench_ast_batch --memory test/cases/mobydick-hard.md
    ./mausmark_bench_ast_batch --memory --list=.benchmark-cache/corpora/progit/english-files.txt
    ./mausmark_bench_ast_batch --memory --cm --list=.benchmark-cache/corpora/curl/files.txt
    ./mausmark_bench_ast_batch --memory --cm --list=.benchmark-cache/corpora/tldr/files.txt

Rebuild without `--stats` before timing. The [README](../README.md#memory-use)
uses the same 64-bit M3 Pro and dialects as the throughput runs.

- **Peak:** maximum simultaneous occupancy of the main and scratch
  arenas during `mm_parse`, sampled after each allocation. Includes
  arena headers and alignment padding.
- **Retained:** occupied main arena bytes when `mm_parse` returns,
  including the nodes and document and arena headers. The caller still
  owns the entire allocation. Both measures exclude unused capacity,
  input, stack, rendering and benchmark allocations.
- **Ratios:** divide each measurement by that file’s UTF-8 byte length,
  then take nearest-rank p50 and p95 independently. Empty files count
  toward buffer sizing only. With nine Pro Git chapters, p95 is the maximum.
- **Buffer:** binary search for the smallest successful parse in 64-byte
  increments per file, then take the maximum across files. The buffer
  starts on a 16-byte boundary so both regions remain aligned. This
  measures the requirements of these inputs only.

## WASM source to HTML: markdown-wasm suite

On December 5, 2026 (Apple M3 Pro, Node.js 26.14.0), Mausmark had the
highest measured operations/s on all 27 fixtures in the five-parser
`markdown-wasm` suite. The two WASM entries took UTF-8 buffers and
returned HTML memory views, with CommonMark parsing and pipe tables
disabled. The benchmark does not require byte-identical HTML across
parsers.

| Mausmark metric                                             | Previous full run | December 5 run |
| ----------------------------------------------------------- | ----------------: | -------------: |
| Average throughput (suite MB/s)                             |             263.7 |          293.7 |
| Slowest fixture, `spec.md` (µs/document)                    |             522.5 |          481.3 |
| `inline-links-flat.md` throughput relative to markdown-wasm |             1.05× |          1.23× |

These are the suite's graph metrics: average throughput weights each
fixture equally, and maximum time is the reciprocal of the slowest
fixture's ops/s, not the slowest individual call.

## Native cross-parser comparison

For Bun's built-in Markdown API, run `bun benchmark/bun.mjs` after
corpus setup. It rebuilds the SIMD WASM C renderer and measures Markdown
string → HTML string in Bun, including WASM input encoding and output
decoding. It does **not** measure the npm AST API or join the native
render-stream leaderboard below. Bun's GFM extensions are disabled. The
CommonMark fixture `test/spec-0.31.2.json` must be cached (run
`./build.sh spec` once); `--corpus=curl` or `--corpus=tldr` selects a
single workload.

`./benchmark/bench.sh run` measures every parser three ways in the same
rounds: the headline below, source-to-HTML for context, and each
engine’s own representation as a diagnostic.

**Headline: source to a retained render stream**: the flat,
byte-comparable record encoding in `native/stream.h`, with text already
decoded and references resolved. It is the minimal useful thing a
consumer can do with a parsed document -- structure plus its plain text,
enough for a GPU or terminal renderer as much as an HTML one, without
knowing Markdown. It measures how quickly the structure becomes usable,
not only how quickly a tree exists: a tree’s own speed can mislead
depending on what it provides, such as undecoded text, unresolved
references, or soft breaks inside text. Every implementation pays for
its own representation -- cmark’s linked nodes, Comrak’s, Ox Content’s
and Ferromark’s arena ASTs, Mausmark’s packed AST, MD4C’s callbacks,
pulldown’s events -- plus this harness’s adapter into the shared
encoding, so the adapters must be as good as the parser deserves.
Mausmark’s caller-owned arena is reused capacity, analogous to pages
retained by a system allocator.

A separate instrumented pass splits the stream time into parsing,
conversion, and teardown for Mausmark, cmark, Ox Content, and Ferromark
(pulldown-cmark and MD4C interleave the two). On December 16 that split
found the Ox Content and Ferromark adapter spending twice cmark’s
conversion time on the same output: the standard library’s scalar search
for soft breaks inside mdast text, and an explicit work stack. Using the
`memchr` crate both engines already depend on and a recursive walk (both
parsers bound nesting) cut their conversion by about 30% and raised
their stream throughput by about 15%. Their remaining conversion,
about 1.5× cmark’s on curl, is the scan for soft breaks that their text
representation requires, and the copy every implementation pays.

The benchmark reports the result it measures. It does not substitute a
parser’s native timing when its stream conversion loses. Each
implementation is compared with the Mausmark process of the same round,
and the report shows the median per-round ratio with a distribution-free
interval: with nine rounds, the second-smallest and second-largest
ratios, with nominal coverage of 96% for independent rounds. This
interval describes variation across rounds of the same builds. It does
not measure the effect of a code change across builds.

**Context: source to HTML through each parser’s own renderer.** HTML is
one consumer among many, and rendering is left to the consumer; this
section shows the classic Markdown-to-HTML path for context, not what
Mausmark optimizes. No adapter code of this harness is in its timed
path: each row is the parser and renderer its users call. All use
CommonMark serialization, allow raw HTML, and leave extensions off:

| Parser         | Entry point and settings                                                                                       |
| -------------- | -------------------------------------------------------------------------------------------------------------- |
| Mausmark       | `mm_parse(MM_PARSE_COMMONMARK \| MM_PARSE_NO_TABLE)`, `mm_render_html(MM_HTML_FRAGMENT \| MM_HTML_COMMONMARK)` |
| cmark          | `cmark_markdown_to_html(CMARK_OPT_UNSAFE)`                                                                     |
| MD4C           | `md_html` (`md4c-html.c`), `MD_DIALECT_COMMONMARK`, `MD_HTML_FLAG_XHTML`                                       |
| pulldown-cmark | `html::push_html`, `Options::empty()`                                                                          |
| Ox Content     | `HtmlRenderer::render_borrowed`, default parser options                                                        |
| Ferromark      | `HtmlRenderer::render_borrowed`, `ParserOptions::commonmark()`                                                 |
| Comrak         | `format_html`, `render.unsafe`                                                                                 |

Ferromark and Ox Content renderers are set to `xhtml`, `<br />` hard
breaks, and no bare-URL autolinking or link targets; Ferromark also
without heading ids, callouts, or fence metadata attributes. Ox Content
has no option to stop generating heading ids, so that work stays in its
timing. Output goes to one buffer reused across documents, as a caller
writing each page out would: Mausmark’s is reserved once like its arena
and doubles on overflow as the CLI does; MD4C’s callback and the Rust
renderers’ strings keep their capacity. cmark’s API allocates and
returns its own output, which is freed on the next call, inside the
timing. Ox Content and Ferromark reuse one pre-sized arena, reset per
document; Comrak’s typed arena cannot be reset, so each document gets a
fresh one, as its own `markdown_to_html` does. One timer covers each
batch.

Renderers serialize differently (a newline after `<li>`, `&#39;` or `'`,
`<br>` or `<br />`), so HTML is compared after normalization in the
spirit of the CommonMark spec’s `normalize.py`
(`native/html-normalize.mjs`): semicolon-terminated character references
decoded using the checked-in WHATWG table for names, tag names lowercased,
attributes sorted, void tags spelled alike and heading `id` attributes
ignored. Compared with the reference normalizer, we preserve whitespace
inside inline `<code>` as well as `<pre>`. Only HTML whitespace collapses
in prose or disappears next to block tags; non-breaking spaces survive.
URLs keep their original percent encoding and trailing slashes.
Before timing, `check` and `run` compare every implementation’s
HTML for the 652 CommonMark examples against the spec and pin the misses
in `benchmark/manifest.json` (`commonmark-html`), and report per corpus
document whether each HTML is equivalent, and byte-identical, to
cmark’s. On December 17 every implementation was equivalent to cmark on
all 910 curl and 5,519 tldr documents except one curl document for Ox
Content, which does not percent-encode link destinations (12 spec
examples). Mausmark and Comrak were byte-identical to cmark on every
document.

This system is independent of `benchmark/bench.c` and
`build.sh bench-layout`. It does not change or feed the development
performance table.

### Native results: curl and tldr

The following native tables use the December 17, 2026 run on an Apple
M3 Pro at `fabc02e`: nine rounds with all seven parsers across 13 workloads.
Stream throughput in median MiB/s. Percentages compare each parser with
Mausmark in the same round. Brackets show the nominal 96% interval.

| Implementation |  curl |           vs Mausmark |  tldr |          vs Mausmark |
| -------------- | ----: | --------------------: | ----: | -------------------: |
| Mausmark       | 613.8 |                       | 436.3 |                       |
| Ferromark      | 527.9 | −14.3% [−14.5, −13.8] | 403.0 |    −7.5% [−7.7, −7.0] |
| Ox Content     | 518.7 | −15.4% [−17.3, −15.1] | 389.1 | −10.8% [−11.3, −10.4] |
| pulldown-cmark | 360.7 | −41.3% [−41.7, −41.1] | 243.9 | −44.1% [−44.4, −44.0] |
| MD4C           | 337.0 | −45.2% [−45.6, −45.0] | 226.0 | −48.2% [−48.5, −48.1] |
| cmark          | 164.5 | −73.2% [−73.4, −73.1] | 147.8 | −66.2% [−66.4, −65.9] |
| Comrak         | 164.7 | −73.2% [−73.5, −73.0] | 126.6 | −71.0% [−71.1, −70.9] |

Mausmark’s stream matched cmark’s on both corpora. All seven streams
matched on tldr. On curl, pulldown-cmark, Ferromark and Ox Content
produced a different stream from cmark in the small bucket only.
On the six large curl documents Mausmark reached 994.6 MiB/s,
Ferromark 769.1 and Ox Content 723.1.

Median time per batch from the separate instrumented pass:

| Implementation | curl parse | curl conversion | tldr parse | tldr conversion |
| -------------- | ---------: | --------------: | ---------: | --------------: |
| Mausmark       |    2.29 ms |         1.48 ms |    4.24 ms |         2.50 ms |
| Ferromark      |    2.67 ms |         1.62 ms |    4.96 ms |         2.29 ms |
| Ox Content     |    2.78 ms |         1.65 ms |    5.25 ms |         2.29 ms |
| cmark          |   11.36 ms |         1.09 ms |   15.64 ms |         1.89 ms |

On tldr, Mausmark spent 0.73 ms less than Ferromark parsing the batch
and 0.22 ms more converting it, using unrounded medians. Peak Mausmark
arena usage was 645.41 KiB on curl and 9.14 KiB on tldr, out of 64 MiB
reserved for each workload.

Source to HTML through each parser’s own renderer, median MiB/s:

| Implementation |  curl | vs Mausmark |  tldr | vs Mausmark |
| -------------- | ----: | ----------: | ----: | ----------: |
| Mausmark       | 670.6 |             | 458.0 |             |
| Ferromark      | 629.2 |       −6.2% | 462.0 |       +0.8% |
| Ox Content     | 579.1 |      −13.7% | 429.8 |       −6.1% |
| pulldown-cmark | 355.7 |      −47.0% | 247.0 |      −46.0% |
| MD4C           | 302.7 |      −54.9% | 195.4 |      −57.4% |
| cmark          | 145.7 |      −78.3% | 122.2 |      −73.3% |
| Comrak         | 143.1 |      −78.7% | 106.2 |      −76.8% |

### Native results: Pro Git, Bible and Moby-Dick

Pro Git bulk is one concatenated document; English is nine separate
chapters. The current bulk input includes 63 more separator bytes than
the December 5 run. Each book fixture is a single document.

**Retained render stream**, median MiB/s:

| Implementation | Pro Git bulk | Pro Git English | Bible | Moby-Dick | Line-wrapped Moby-Dick |
| -------------- | -----------: | --------------: | ----: | --------: | ---------------------: |
| Mausmark       |      1,327.5 |         1,733.3 | 936.5 |   5,149.3 |                2,346.3 |
| Ferromark      |      1,261.0 |         1,631.8 | 727.8 |   4,053.4 |                1,590.0 |
| Ox Content     |      1,153.9 |         1,553.6 | 725.7 |   4,080.4 |                1,562.4 |
| pulldown-cmark |        772.5 |           731.2 | 504.2 |   1,828.9 |                  850.4 |
| MD4C           |        682.5 |           657.1 | 535.8 |   1,448.0 |                  796.9 |
| cmark          |        375.0 |           407.1 | 220.6 |     634.8 |                  314.1 |
| Comrak         |        451.7 |           501.6 | 292.6 |     960.2 |                  380.6 |

**Source to HTML**, median MiB/s:

| Implementation | Pro Git bulk | Pro Git English | Bible | Moby-Dick | Line-wrapped Moby-Dick |
| -------------- | -----------: | --------------: | ----: | --------: | ---------------------: |
| Mausmark       |      1,303.4 |         1,791.7 | 977.0 |   4,382.8 |                3,317.7 |
| Ferromark      |      1,364.1 |         1,702.9 | 808.1 |   3,578.2 |                2,191.9 |
| Ox Content     |      1,090.7 |         1,415.5 | 810.6 |   3,488.9 |                2,083.7 |
| pulldown-cmark |        704.2 |           660.4 | 479.3 |   1,237.1 |                  715.1 |
| MD4C           |        620.7 |           597.2 | 475.7 |   1,032.6 |                  628.0 |
| cmark          |        319.4 |           333.8 | 201.1 |     501.2 |                  276.0 |
| Comrak         |        395.3 |           416.2 | 260.2 |     847.2 |                  336.0 |

On Pro Git bulk, Ferromark’s paired difference from Mausmark was −5.1%
for stream throughput and +4.5% for HTML. On the English chapters the
intervals included zero for both stream (−3.5% [−8.3, +3.3]) and HTML
(−6.3% [−11.5, +9.3]). Post-run clocks differed by more than 3% in
three of nine English rounds for each measure. All rounds are included.

Mausmark matched cmark’s stream checksums and produced byte-identical
HTML on all five workloads. Only MD4C differed from cmark in stream
checksum or normalized HTML: the bulk Pro Git document and one English
chapter.

### Native results: synthetic field handbook

Median MiB/s for the [same text at three document sizes](#synthetic-field-handbook).
The native comparison disables table parsing. All seven parsers matched
cmark’s stream checksums and normalized HTML across all three workloads.

| Implementation | Book stream | Chapters stream | Snippets stream | Book HTML | Chapters HTML | Snippets HTML |
| -------------- | ----------: | --------------: | --------------: | --------: | ------------: | ------------: |
| Mausmark       |       969.2 |           990.3 |           899.8 |   1,039.5 |       1,057.0 |         973.0 |
| Ferromark      |       743.4 |           734.0 |           701.3 |     821.5 |         816.4 |         827.6 |
| Ox Content     |       785.4 |           765.8 |           772.0 |     870.1 |         857.3 |         906.4 |
| pulldown-cmark |       544.4 |           530.0 |           415.7 |     514.6 |         507.3 |         434.9 |
| MD4C           |       510.7 |           497.6 |           343.2 |     473.2 |         461.5 |         255.8 |
| cmark          |       251.9 |           259.5 |           248.3 |     230.7 |         232.2 |         205.8 |
| Comrak         |       302.9 |           299.1 |           220.7 |     265.0 |         261.8 |         185.3 |

### December 16 adapter experiments

Earlier paired experiments isolated three changes to the Mausmark
adapter. Each left its stream unchanged byte for byte:

-   Entity decoding is a consumer’s job by design (see `DEVELOPING.md`,
    *Entity decoding stays with consumers*). The adapter used to scan
    every text chunk for `&`; it now finds the valid references once per
    document and decodes only inside a paragraph or heading whose span
    holds one, copying every other chunk verbatim. Paired: curl
    conversion −15%, stream +7.6%; tldr conversion −3%.
-   Every Mausmark code span holds exactly one text chunk, but the
    adapter wrote only childless spans directly; all others were joined
    into scratch and copied twice. One chunk without a join is now
    written from the source slice. tldr, whose pages are mostly `{{…}}`
    code spans (29,886 per batch), lost 7.2% of its batch time;
    curl 1.7%.
-   The adapter’s scratch buffers were freed after every document and
    grew again for the next one’s first link or code span; they now live
    for the process, which took a further 2.3% off curl’s batch time.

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

`run` prints one table per requested corpus. Stream and HTML rates are
median MiB/s. Each `vs MM` column shows the median percentage difference
from Mausmark across paired rounds. Positive values mean higher throughput.
`Stream diff` flags a byte mismatch with cmark, while `HTML diff` counts
documents that differ after normalization. Progress goes to stderr.
The full text report (including size buckets, intervals and component
timings) and raw JSON are saved under `benchmark/results/`.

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
also runs the arena-adapter unit tests. All four Rust runners'
transitive archives are pinned by their checked-in Cargo lockfiles and
vendored into the same offline cache; no runtime/npm dependency is
added.

Ox Content uses `ParserOptions::default()` (all extensions off).
Ferromark uses `ParserOptions::commonmark()` with
`image_alt_content: true`, retaining parsed image children for the
stream instead of taking a faster flattened-alt path. Both adapters use
the shared C stream writers. Each process creates one arena, pre-sized
by the engine’s own `capacity_for_source_len` heuristic for the largest
document, and `reset()`s it after every document: the reuse both
allocators document, and the same reused-capacity policy Mausmark gets.
The reset is inside the stream build time. A fresh `Allocator::new()`
per document instead pays bumpalo’s chunk growth on every parse; it
measured 2–9% slower on the stream comparison. Neither parses source
again to recover omitted ordered-list delimiters. Ox Content exposes
only flattened image alt text. Their mdast text nodes combine soft
breaks with text; the adapter emits explicit softbreak records for LF.
Buffer differences remain visible, even when HTML matches. Native
diagnostics observe each retained AST outside timing and are not an
equivalent-output ranking. Ferromark derives from Ox Content; these are
related implementations, not independent parser designs.

The Pro Git replay traced a parse-time regression to HTML delimiter
scanning and tab-width handling in blockquote prefixes. Use the
parse-only benchmark to check parser changes independently of
retained-stream conversion.

The default setup obtains the permissively licensed curl headline
corpus, the CC BY 4.0 tldr corpus, and the correctness fixtures. Pro Git
is optional:

    ./benchmark/bench.sh setup --with-progit
    ./benchmark/bench.sh run --corpus=progit-bulk
    ./benchmark/bench.sh run --corpus=progit-english

To reproduce the December 17 comparison, run setup with Pro Git as above.
The optional Bible workload uses the King James Version linked from
[iA’s editor comparison](https://ia.net/topics/the-fastest-markdown-editor).
The following commands download it into the local cache and verify the
December benchmark input. Run them from the repository root.

```sh
cache=${MAUSMARK_BENCH_CACHE:-.benchmark-cache}
node benchmark/handbook.mjs
(
    set -e
    mkdir -p "$cache/corpora/bible"
    cd "$cache/corpora/bible"
    curl -fsSL https://static.ia.net/2026/11/Bible.md -o Bible.md
    echo '04c02c5ad5a1b5fc9c7efdc8e79415ac31f0bd4dfd8759d565eae92c324f1994  Bible.md' | shasum -a 256 -c -
    printf '%s\n' "$PWD/Bible.md" > files.txt
) || exit 1
for corpus in mobydick mobydick-hard; do
    mkdir -p "$cache/corpora/$corpus"
    printf '%s\n' "$PWD/test/cases/$corpus.md" > "$cache/corpora/$corpus/files.txt"
done
./benchmark/bench.sh run --all --corpus=curl --corpus=tldr \
    --corpus=progit-bulk --corpus=progit-english \
    --corpus=bible --corpus=mobydick --corpus=mobydick-hard \
    --corpus=handbook --corpus=handbook-chapters --corpus=handbook-snippets
```

Use `--corpus=curl` or `--corpus=tldr` to run one public workload.
curl runs in full and by size: small is at most 4 KiB, medium is over
4 KiB through 32 KiB, and large is over 32 KiB. tldr runs once as a
dense, short-document workload. All 5,519 pages fit in the small bucket,
so `--corpus=tldr-small` is an alias for `--corpus=tldr`.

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
| Comrak                   | 1.4.0             | `579421d358a61e7fbd97e6ceda58d50d69e3374a`  |
| Ox Content               | 3.15.0            | crates.io archive + Cargo lock SHA-256 pins |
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
editions, the bulk file includes at least two blank lines. Unlike
cmark’s published Makefile run, the repository revision is pinned and
collation is forced to byte order. The corpus is comparable; the
measured boundary is not, because cmark’s own `bench` target measures
source to HTML.

## Licenses

`test/cases/mobydick.md` comes from Jesse Grosjean’s
[Moby Dick Workout](https://github.com/jessegrosjean/mobydickworkout),
derived from Project Gutenberg. `mobydick-hard.md` was generated by running
the original `mobydick.md` through Mausmark’s formatter. It is a fixed
benchmark input. The [MIT notice](../test/cases/MOBYDICK-LICENSE.txt)
applies to both files.
The iA Bible download is for local benchmarking; redistribution rights
for that Markdown edition have not been verified.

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

Every implementation allocates one stream buffer per document during
the timed build. `stream_reserve_for` starts it at `4 * input_bytes + 256`
bytes regardless of the parser’s representation. If a record will not
fit, the writer doubles capacity as needed. The batch retains all
streams until traversal and checksum calculation finish.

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
the corresponding documents remain in timing. Real-corpus render hashes
are agreement data, not a claim that cmark’s interpretation is the
universal correct one.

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

The benchmark now pins Comrak 1.4.0; MDN’s Rari used 0.55.0 at the
inspected revision. The benchmark builds with `default-features = false`
and parses with `Options::default()`: no GFM tables/autolinks, smart
typography, or other extensions. This compares CommonMark
interpretation, not MDN’s full rendering pipeline. Its adapter walks the
public AST iteratively and copies decoded literals/resolved links into
the same C stream writers; scratch-AST destruction stays inside the
timed build. The AST exposes ordered-list delimiters, but conflates
absent and explicitly empty link titles. The adapter leaves that
limitation visible in buffer identity scores, without reparsing source
or dropping examples.

All Rust runners use committed Cargo lockfiles and the checksum-verified
local vendor directory. Setup pins Comrak’s transitive/build
dependencies as well; `check` and `run` build with `--locked --offline`.
Comrak adapter unit tests can be run after a benchmark build (which
creates `libbenchcmark.a`):

    CARGO_HOME="$PWD/.benchmark-cache/cargo" \
    RUSTFLAGS="-C target-cpu=native -L native=$PWD/.benchmark-cache/build -l static=benchcmark" \
    cargo test --release --locked --offline \
      --manifest-path benchmark/native/comrak/Cargo.toml \
      --target-dir .benchmark-cache/build/cargo-target

Substitute `MAUSMARK_BENCH_CACHE`’s location in that command when using
a custom cache. No fetched parser sources or dependency files enter the
npm package.

## Timing And Memory

Optimized C uses `-O3 -DNDEBUG -flto -march=native`; Mausmark’s own
translation unit adds its shipping `-ffreestanding`. Rust uses
`opt-level=3`, fat LTO, one codegen unit, `panic=abort`, and
`target-cpu=native`. No parser-specific SIMD or LTO variant is silently
enabled. Commands and hashes are recorded in each result.

Each sample is an isolated process operation over a deterministic
document batch. Runners warm up with whole passes until at least 50 ms
of timed work (one pass of a small corpus is well under a millisecond,
too short for the CPU to reach its sustained clock), calibrate to
approximately 250 ms, and time each pass. A process’s throughput is its
median pass, which a one-off interruption cannot move; the mean and the
p10/median/p90 pass times are recorded alongside. Source loading,
manifest validation, and immutable initialization occur before timing.
That includes UTF-8 validation of every Rust runner’s input, which is a
pass over every source byte and happens at load time, not inside the
measured interval.

The orchestrator keeps the CPU busy for 0.5 s before the first round,
then collects nine rounds while rotating implementation order. Within a
round and corpus, one mode runs for every implementation before the next
mode starts (HTML, then stream, then native), so the processes a paired
ratio compares run within a few seconds of each other. On Apple silicon
the clock level moves with load from other processes and holds for
seconds, and a 250 ms process usually sees just one level, so
independent medians carry it while paired ratios largely cancel it.
`clock_probe.c` reads the effective core clock (a dependent add chain,
so it identifies levels rather than calibrating a frequency) just before
and after every HTML and stream process. The report gives the range of
readings per corpus and marks rounds whose two processes ended more than
3% apart in clock; the reading before a process also shows a cluster
that was still idle.

Native AST diagnostics have no clock probes. On December 17, a separate
run with probes inside the process measured the same Mausmark build at
738–743 MiB/s on tldr near 3.78 GHz and 791–798 MiB/s near 4.03 GHz.
The apparent 6% AST drop on curl and tldr between the December 16 and 17
reports did not reproduce in ten paired rounds of `eb04bc3` and `fabc02e`
(median changes +0.6% and +0.3%, respectively).

This was established on December 16, after five-process runs had moved
by up to 8% with no code change. Within one process, eight different
arena mappings and eight input placements agreed within 0.7%, and
disabling ASLR left the spread between processes unchanged, so address
placement is not the cause. Mausmark’s throughput per measured GHz
stayed at 452–461 MiB/s while throughput itself moved from 1,639 to
1,797 MiB/s; 250 ms windows inside one long process varied as much as
separate processes did. A busy neighbouring thread cost Mausmark about
twice what it cost Ferromark (4.3% against 2.6%), because Mausmark’s
throughput follows the clock more closely, and starting a process
after 0.3 s of idle cost 13–19%.

The stream timer covers parsing, allocation, conversion and per-document
teardown, including freeing cmark’s tree and resetting the Ox Content
and Ferromark arenas. Traversal, checksums and freeing the retained
streams happen after the timer stops. Phase timers and Mausmark’s AST
validation run in a separate instrumented process. The detailed report
compares its batch time with the uninstrumented build.

Known asymmetries:

-   In the stream comparison, the Rust runners reach the shared stream
    helpers across a non-LTO FFI boundary, so those calls cannot inline
    the way the C adapters’ do under `-flto`. Building the helpers
    without LTO for the C engines cost them 0–2.6% (December 16, paired,
    within noise), and a Ferromark build with cross-language LTO
    (Homebrew clang matching rustc’s LLVM, `ld64.lld`, and a linker
    wrapper) left its conversion time unchanged, so it is not worth the
    toolchain coupling.
-   `-ffreestanding` implies `-fno-builtin` on Clang as well as GCC: it
    stops `strlen` folding and small `memcmp` inlining. Only Mausmark’s
    translation unit uses it, as its own build does. Applied to cmark
    and MD4C it cost them 2–7%.
-   Native AST diagnostics and MD4C callbacks time each document separately, about 40 ns of
    clock reads per document in both C and Rust: roughly 5% of a tldr
    pass for the fastest engines and 2% on curl. Pulldown-cmark times
    the whole event batch. Both event diagnostics consume each event’s
    kind and length, not its bytes; hashing every text byte inside the
    timer had cost MD4C and pulldown-cmark 23–37%. The HTML comparison
    uses one timer per batch for every parser.

Mausmark reserves one virtual arena of
`max(64 MiB, largest_input * 128 + 64 KiB)` and reuses it between
documents and iterations, along with the adapter’s conversion buffers.
The next parse logically resets the arena in constant time,
just as `free` can return memory to a process allocator without
returning its pages to the OS.

One full-arena decommit is measured at the end of each isolated sample,
after all calibrated timed batches, and stays outside the stream timing.
It does not evict the arena between timed iterations. Correctness checks
decommit before inspecting and rendering the stream, proving that no
record borrows from the packed AST.

The detailed report separates Mausmark's reused arena from the retained
streams. `raw[corpus].mausmark` includes three byte counts:

-   `nativeCapacityBytes`: virtual reservation for the main and scratch
    regions, not resident memory.
-   `nativePeakBytes`: maximum simultaneously allocated across both
    regions during parsing and stream conversion, including arena headers
    and alignment. A separate probe observes both ends of each arena on
    every allocation, once per corpus, and checks its stream checksum
    against every timed round. The timed binary has no allocation hooks.
-   `nativePayloadBytes`: largest main-arena payload just after parsing
    one document, excluding the arena header. Older stream results summed
    these payloads across documents despite reusing the arena.

These are not process memory totals. In particular, the adapter's heap
buffers and the stream allocations are outside the arena. The peak is
not the minimum usable reservation: the parser partitions the reservation
between main and scratch storage before parsing.

Reported bytes are the stream itself: `retainedBytes` is the records
written, `capacityBytes` the reservation every implementation sizes by
the same formula. The footprint column therefore compares producers
rather than allocators, and no allocator interposition is involved. It
does not capture a parser’s internal scratch. Mausmark’s virtual arena
reservation and packed payload are reported separately.

Native diagnostics group Mausmark’s packed AST, cmark’s node tree and
the Comrak, Ox Content and Ferromark arena ASTs separately from MD4C
callbacks and pulldown-cmark events. These representations differ, so
their timings explain costs rather than rank parsers. The retained
render stream is the headline; HTML provides context. Comrak’s
native diagnostic includes arena construction and parsing; it consumes
the resulting nodes and releases the arena outside its parse timer. Its
internal allocation capacity is not measured (`nativePayloadBytes` is
zero, meaning unreported, not an empty AST).

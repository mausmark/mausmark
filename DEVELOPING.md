# Developing Mausmark

Contributor entry point for the native core, CLI, WASM adapter, and JS package.
Run commands from the repository root. The npm usage/API guide is [README.md](README.md).
Detailed rationale and dated experiments live in [development notes](docs/development-notes.md).

## First build

You need:

- A POSIX shell, Clang, and ordinary developer tools (`awk`, `nm`, `cmp`).
- Node.js **22.14 or newer**, with npm, for JS builds and test drivers.
- Clang with a wasm32 target and `wasm-ld`/LLD for WASM. On macOS the build
  locates Homebrew `llvm` and `lld`; elsewhere it uses `clang` and `wasm-ld`.
  Override discovery with `WASM_CC` and `WASM_LD_DIR`.
- AddressSanitizer/UndefinedBehaviorSanitizer support for the strict native gate.

For example, `brew install llvm lld` supplies the WASM tools on macOS;
`apt-get install clang lld` supplies them on Debian/Ubuntu. These are setup
examples, not a promise of a tested OS/compiler support matrix.

```sh
npm ci
./build.sh test --strict
./build.sh cli
./mausmark README.md
npm test
```

`npm test` checks build commands and source layers, builds the AST-only WASM and JS bindings,
enforces WASM size budgets, and runs package, type, and available-browser tests. `npm run prepack`
uses that same gate. Native CLI usage also includes `./mausmark format file.md`;
default HTML output is a fragment, and `--full` emits a complete document.

## Browser tests

After `npm run build`, run `npm run test:browser`. A small dependency-free W3C
WebDriver client serves the shipped browser bindings, WASM and DOM example over
loopback HTTP and runs the regression suite in each available browser:

- Chrome: a cached Chrome-for-Testing pair (see below), otherwise `chromedriver`
  on PATH, using headless Chrome.
- Safari: `safaridriver` on PATH or `/usr/bin/safaridriver` on macOS. Enable
  Safari's **Allow Remote Automation** setting first. Safari runs visibly. If
  session creation times out, quit Safari and let the driver launch it.
- Firefox: `geckodriver` on PATH, using headless Firefox.

Install the browser as well as its compatible driver. Set `CHROMEDRIVER`,
`SAFARIDRIVER`, or `GECKODRIVER` to override an executable's path. `CHROME_BINARY`
selects a specific Chrome browser executable. Setting either Chrome override
disables cached-pair selection: use both overrides to select a custom pair.
No npm browser automation packages are used, and test runs never download browsers.

### Pinned Chrome for Testing

Run `npm run setup:chrome` once, then `npm run test:browser`. Setup downloads
Chrome and ChromeDriver at the exact version in `test/browser/chrome-version.json`
from Google's Chrome-for-Testing JSON API. Both binaries are verified with
`--version` and cached together in the gitignored `.browser-cache/` directory.
The runner explicitly selects that browser binary, independent of everyday
Chrome's auto-updates. Repeated setup reuses the cache without downloading.

Setup supports macOS and Linux (x64/arm64) and requires `unzip` on PATH. To update,
choose a version from the [official availability dashboard](https://googlechromelabs.github.io/chrome-for-testing/),
change the committed version pin, and rerun setup. Both binaries update together.

Missing drivers are reported as skips; installed drivers that cannot start a
session and failing assertions fail the command. All discovered drivers are
attempted, even after failures. With no drivers installed the default is a skip;
use `npm run test:browser -- --require-browser` in CI to require at least one.
Sessions, driver processes, and the HTTP server are closed after the run.

Safari Technology Preview is a separate, opt-in target:

```sh
npm run test:browser -- --browsers=stp --require-browser
npm run bench:browser -- --browsers=stp
```

`stp` uses `/Applications/Safari Technology Preview.app/Contents/MacOS/safaridriver`
and requests `browserName: "Safari Technology Preview"`; it never falls back to
regular Safari. `STPDRIVER` overrides only the STP driver. Enable remote automation
in STP's own Developer settings. `--browsers=safari` selects regular Safari instead.
STP is not added to default runs to avoid interrupting separate MCP/browser work.
To capture driver diagnostics, prefix either command with `SAFARI_DIAGNOSE=1`;
logs are saved under `~/Library/Logs/com.apple.WebDriver/`.

If STP session creation times out while “Finding or launching a compatible local
Safari and waiting for its RWIApplication to appear and become ready”, quit STP
yourself with Cmd-Q, then rerun the command so its driver launches the automation
instance. This resolved the timeout on macOS 27.0.1 with STP Release 255, with
remote automation already enabled. Closing a window alone may leave STP running.
Regular Safari can remain open. The harness never quits either browser application
or stops unrelated MCP drivers; it only closes its own WebDriver session and
driver process. Avoid concurrent STP MCP activity during WebDriver runs.

The browser suite exercises the starter renderer with the native DOM and simple
Unicode input, plus the web renderer's entity/reference handling and demo caret
preservation. Starter-renderer fixtures are
shared with `test/dom-example.test.mjs`, and source-preservation fixtures with
`test/text-decoding.test.mjs`.

### Browser benchmarks

Run `npm run bench:browser -- --browsers=chrome` to build and measure the actual
web renderer and `dom-example.js`. The harness reuses the browser setup above,
but timing runs in the page, not across WebDriver requests. It reports parsing,
detached DOM construction, attached output, forced layout, and full demo updates
separately. See [methodology and options](benchmark/README.md#browser-benchmarks).
Benchmarks are opt-in and do not impose performance thresholds on `npm test`.

## Build commands

Use **target + modifiers + `--` + driver arguments**:

```sh
./build.sh cli --debug
./build.sh test --sanitize --strict
./build.sh bench --profile -- --cm README.md
./build.sh bench-ast-batch --stats -- --stats --list=files.txt
./build.sh spec --strict -- --failures
./build.sh wasm --ast-only --strict
```

| Modifier | Meaning |
| --- | --- |
| `--debug` | Native `-O0` and debug symbols |
| `--profile` | Native `-O2`, symbols and frame pointers |
| `--sanitize` | Native ASan + UBSan, symbols and frame pointers; keeps the selected optimization |
| `--strict` | Compiler warnings as errors |
| `--stats` | Native benchmark counters; do not use the resulting build for timings |
| `--ast-only` | `wasm` writes the npm AST artifact instead of the browser artifact |

`--debug` and `--profile` conflict. Native instrumentation is rejected for WASM
and ABI-codegen targets. The default target is `test`; all builds are unity builds.
Native release flags remain `-O2`; WASM remains `-Os` + LTO. `cli --debug` writes
the ordinary `mausmark` path. `wasm` writes `web/mausmark.wasm`, and
`wasm --ast-only` writes `dist/mausmark.wasm`. `wasm-check` builds scalar/SIMD
variants and checks correctness, not throughput.

Clang is the default native compiler, including native test drivers. Override
`CC` for another compiler, such as `CC=gcc` for compatibility testing.
Compiler/tool locations remain environment choices: `CC`, `WASM_CC`,
`WASM_LD_DIR`, and the benchmark's `WASM_OPT_BIN`. `CC`/`WASM_CC` name one
executable (paths with spaces work); use an executable wrapper for custom
compiler arguments. The old `SANITIZE`, `WERROR`, `PROF`, `STATS`, `CFLAGS`,
`WASM_OPT`, and `WASM_LTO` build settings are rejected instead of silently ignored.
Use `cli --debug` instead of the old `debug` target and `wasm --ast-only` instead
of `wasm-core`. `./build.sh --help` lists targets and modifiers.

Build-optimization experiments belong in `benchmark/wasm-build.sh`; the normal
build has no optimization/LTO switches. The experiment shares the shipping WASM
compiler recipe in `tools/build-wasm.sh`. See the
[benchmark commands](benchmark/README.md#wasm-build-experiments).

## Layers, not object files

**The unity build stays. The parser stays in one file.** Layers specify ownership
and dependency direction; they do not introduce object boundaries, virtual
dispatch, or additional public interfaces.

| Layer | Files | Responsibility |
| --- | --- | --- |
| Foundation | `src/base.h` | Types, bounded byte operations, strings, arenas, output sink |
| Document contract | `src/abi.h`, `src/parser.h` | Wire vocabulary, flat AST layout, API and memory contracts |
| Document operations | `src/document.c` | Traversal, field reconstruction, equality, semantic dump |
| Producer | `src/parser.c` | Source bytes → source-backed flat AST |
| Independent consumers | `src/render.c`, `src/formatter.c` | HTML rendering and canonical Markdown output |
| Platform services | `src/os.h`, `src/os.c` | OS allocation, mappings, files, streams |
| Adapters / roots | `src/mausmark.c`, `src/wasm.c`, `js/` | Compose APIs and own invocation/resource lifetimes |

The core depends on the foundation and document contract/operations, never OS
services. The OS branch depends only on the foundation. Consumers need neither
the parser implementation nor another consumer. `src/codegen.c` is a hosted
build tool, not part of the runtime core.

A native unity root includes just the implementations it needs, in order:

```c
#include "base.h"
#include "parser.h"
#include "document.c"
#include "parser.c"     // omit for a consumer of an existing document
#include "render.c"     // optional; formatter.c is independent too
#include "os.h"         // only for roots using OS services
#include "os.c"
```

Compile the root once, not each included `.c` file separately. Internal helpers
remain `static`. `npm run test:layers` links minimal unity roots and checks
allowed includes, catching dependencies hidden by the complete application.
Optional CommonMark dialect extraction/conditional builds remain future work;
there is no dialect-disable switch today.

## Memory and document ownership

- **Native:** `mm_parse` copies no source. Keep source bytes alive and unchanged,
  and do not reset or overwrite the caller-owned arena during the document's
  lifetime. Reusing that storage
  invalidates the old document. Source length is `0..INT32_MAX-64`; NULL is valid
  only for an empty source. Parse failure returns NULL.
- Nodes are packed **16-byte preorder records**, not pointers. The root is index
  zero; `skip` is the first index after a subtree. Fields remain original-source
  slices, potentially split into chunks with explicit joins.
- Temporary reconstruction uses scoped scratch. Do not let scratch pointers
  escape their scope. Preserve an arena error that predates a helper call.
- **HTML rendering mutates caches** in the document arena. Required references
  precede the optional escape bitmap; failed builds roll back and successful
  caches survive output failure. Do not assume concurrent rendering of one
  native document is safe.
- Native rendering/formatting returns a byte count, or `-1` on output/allocation
  failure. Output is **not NUL-terminated**. Use the returned length.
- **JS:** `createParser()` initializes asynchronously; `parse()` is synchronous.
  Returned documents own independent source/node snapshots and survive later
  parses. Do not apply the native arena-reuse lifetime to the public JS API.

`src/parser.h` is authoritative for exact contracts. Formatting always emits
Markdown: CommonMark input conversion can be lossy, such as losing fence info.

## Parser and renderer policy

Parsing describes structure and retains raw field spelling. Reference lookup,
entity decoding, HTML escaping, and output conventions belong to consumers.
Input dialect and HTML output convention are independent choices.

Image descriptions are alt text, held as flat source-backed chunks, never an
inline subtree. Markdown keeps the literal description; HTML only escapes it for
the attribute. CommonMark resolves the description and keeps the text between
the markup (`flatten_alt` in `parser.c`); code span and inline HTML chunks become
LITERAL_TEXT, and HTML gives TEXT chunks the CommonMark text rules. Nesting is
bounded by `NEST_DEPTH_MAX`, shared with brace spans.

Native consumer helpers in `document.c` include `ND`, `KIDS`, `node_text`,
`node_link`, and `node_refdef`. Walk children by advancing to each child's `skip`,
not by incrementing through every descendant. Unlike JS `children()`, `KIDS`
includes leading URL/title/label field nodes; `node_link` identifies where content
starts. Preserve the difference between an absent and an empty title.

The DOM example and web demo default to Markdown reference matching. Explicit
CommonMark lookup collapses ASCII whitespace and uses our small runtime-based
Unicode folding implementation. Neither policy decodes label entities/escapes
or applies NFC. Native Unicode folding uses pinned standards data; the JS
implementation depends on runtime Unicode support and is compared with it in
tests. See [Writing a renderer](README.md#writing-a-renderer) for the public JS API.

## Correctness gates

Run builds **sequentially**: ABI generation and output paths are shared.

```sh
./build.sh test --sanitize --strict
./build.sh spec --strict
./build.sh golden --strict
./build.sh fmt-check --strict
./build.sh wasm-check --strict
npm test
```

| Gate | What it establishes |
| --- | --- |
| `test` | Native regressions, syntax-page expectations, memory/error contracts; registration audited before compilation |
| `spec` | CommonMark suite results; fetches its fixture on first use |
| `golden` | Per-example output stability, not proof that output is correct |
| `fmt-check` | Canonical formatting round trips and stability |
| `wasm-check` | Scalar/SIMD AST agreement and native-HTML/JS-consumer comparisons |
| `npm test` | Build-command/layer checks, artifact size, owned JS API, package contents, DOM example, types |

`fmt-check` also includes benchmark corpora when cached. A fresh checkout runs
the spec and checked-in cases; it does not implicitly reproduce a corpus-expanded
run. Use `./benchmark/bench.sh setup` for those additional inputs, following the
[benchmark setup instructions](benchmark/README.md).

`--strict` matters on wasm32 as well as native: pointer-sized arithmetic and
signedness differ. Do not change a golden snapshot or size budget just to make a
failure disappear. Explain the behavior/resource change and review it first.

The compatibility target for the default dialect is **Markdown.pl 1.0.2b7**.
See the [syntax-page claim map](test/markdown-syntax.md). The Perl implementation
is not vendored; fetch the reference archive from
<https://daringfireball.net/projects/downloads/Markdown_1.0.2b7.tbz> into scratch
when doing differential work. When comparing against the cmark CLI, use
`cmark --unsafe` so raw HTML is not silently suppressed.

CommonMark currently matches **649/652** suite examples; the three failures
are unresolved reference-definedness cases.
`./build.sh spec -- --failures` gives current results; the
[exception notes](docs/development-notes.md#commonmark-scope-and-known-exceptions)
explain the parser/renderer implications. A passing golden gate does not erase
these exceptions.

## Generated data and explicit network setup

Ordinary builds use checked-in generated files and need no standards downloads.
Full CI additionally checks regeneration and compiled lookups against primary
standards inputs. Fetch/cache those inputs explicitly before the offline tests:

```sh
node tools/unicode.mjs --fetch --check
node tools/case-fold.mjs --fetch --check
node tools/entities.mjs --fetch --check
npm run check:unicode
npm run test:unicode
npm run check:entities
npm run test:entities
```

The generators pin inputs by SHA-256 and cache them in ignored `.unicode-cache/`
and `.html-cache/`. No cmark tables/code are generator inputs. Unicode
classification belongs to the parser; Unicode folding and named HTML entities
belong to the HTML renderer. Attribution is in `UNICODE-LICENSE.txt` and
`HTML-LICENSE.txt`. For intentional generator changes, run the generator without
`--check`, review the output, then rerun its checks/tests. Downloads during setup,
`npm ci`, and initial `spec` fixture acquisition still require network access.

`src/abi.h` and `src/parser.h` are the source for `js/abi.ts` and `web/abi.js`:

```sh
./build.sh codegen
./build.sh codegen-check
```

Incompatible wire layout/export changes require an `MM_ABI_VERSION` bump and
matching consumer updates. Check [.github/workflows/ci.yml](.github/workflows/ci.yml)
for the exact CI sequence; this guide does not imply coverage of other platforms.

Validated on the current macOS machine (2026-10-14) in an isolated source snapshot
without existing `node_modules`, built artifacts, spec/standards caches, benchmark
corpora, or the local article fixture: `npm ci`, all six correctness gates above,
the three explicit standards fetch/checks, and both compiled standards suites
passed. The formatter covered 654 checked-in/spec inputs, not the 7,083 inputs of
the corpus-expanded local run. This was a source-snapshot check, not a published
checkout or a cross-platform validation.

## Making a change

1. Identify its owner: foundation, document contract, producer, consumer, or
   adapter. Do not make a lower layer include a higher one for a helper.
2. Add a reduced regression case with explicit expectations. Native `TEST(name)`
   cases must also be registered in `run_all_tests()`; the registration audit
   includes `test/markdown-syntax.h`.
3. Preserve source bounds, preorder/subtree nesting, chunk joins, arena lifetimes,
   and failure propagation. For field changes, cover empty/absent values,
   multiline containers, UTF-8, and chunk-size seams.
4. Run the relevant focused tests, then the correctness gates above. Keep
   behavior-preserving refactors separate from deliberate syntax/API changes.
5. Explain retained complexity and measured tradeoffs. Small costs can be worth
   clearer code; deep performance tuning follows cleanup, not the other way round.

For performance work start with [benchmark documentation](benchmark/README.md).
Name the measured boundary (AST, HTML, or public API), keep dialects/runtimes
separate, and validate output before interpreting timing. Historical samples and
local-only article fixtures are not reproducible dependencies of a fresh checkout;
see [the archived notes](docs/development-notes.md) for their context.

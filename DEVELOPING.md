# Developing Mausmark

See [README.md](README.md) for the project overview and
[npm/README.md](npm/README.md) for the npm package API. Run commands from the
repository root.

## First build

You need:

-   A POSIX shell, Clang, and ordinary developer tools (`awk`, `nm`,
    `cmp`).
-   Node.js **22.14 or newer**, with npm, for JS builds and test
    drivers.
-   Clang with a wasm32 target and `wasm-ld`/LLD for WASM. On macOS the
    build locates Homebrew `llvm` and `lld`; elsewhere it uses `clang`
    and `wasm-ld`. Override discovery with `WASM_CC` and `WASM_LD_DIR`.
-   AddressSanitizer/UndefinedBehaviorSanitizer support for the strict
    native gate.

For example, `brew install llvm lld` supplies the WASM tools on macOS;
`apt-get install clang lld` supplies them on Debian/Ubuntu. These are
setup examples, not a promise of a tested OS/compiler support matrix.

    npm --prefix npm ci
    ./build.sh test --strict
    ./build.sh cli
    ./mausmark README.md
    npm --prefix npm test

`npm --prefix npm test` checks build commands and source layers, builds the AST-only
WASM and JS bindings, enforces WASM size budgets, and runs package,
type, and available-browser tests. `npm --prefix npm run prepack` uses that same
gate. Native CLI usage also includes `./mausmark format file.md`;
default HTML output is a fragment, and `--full` emits a complete
document.

## Native Vim helper

`./build.sh vim-helper --strict` builds `./mausmark_vim` from
`src/vim_helper.c`. Start it once per Vim session. Send a decimal ASCII
header `bufnr changedtick byte_count\n` followed by exactly `byte_count`
UTF-8 bytes (up to 64 MiB). Join buffer lines with LF, with no extra
terminator. Each snapshot is parsed independently in the Markdown
dialect. For example:

    printf '1 7 11\n# Hi\nbody é' | ./mausmark_vim

Each reply is one ASCII line:
`bufnr changedtick|folds|H1|H2|H3|H4|H5|H6|code|url`. Each batch is a
space-separated list of comma-separated decimal records; empty batches
retain their `|` separators. Folds contain inclusive start/end lines.
Highlight records have the shape accepted by Vim's `prop_add_list()`:
start line, start byte column, end line, exclusive end byte column (all
one-based). A fifth value of `1` marks a single-line `#` heading. Use a
raw Vim channel for input and newline mode for output. Clean EOF between
requests exits successfully; an invalid or truncated request exits with
a diagnostic on stderr.

For installation and usage, see the [Vim plugin README](vim/README.md).
After building the helper, run the headless Vim regression test from the
repository root:

    vim -Nu NONE -i NONE -n -es -S test/vim_folds.vim

## Browser tests

After `npm --prefix npm run build`, run `npm --prefix npm run test:browser`. A small
dependency-free W3C WebDriver client serves the shipped browser
bindings, WASM and DOM example over loopback HTTP and runs the
regression suite in each available browser:

-   Chrome: a cached Chrome-for-Testing pair (see below), otherwise
    `chromedriver` on PATH, using headless Chrome.
-   Safari: `safaridriver` on PATH or `/usr/bin/safaridriver` on macOS.
    Enable Safari's **Allow Remote Automation** setting first. Safari
    runs visibly. If session creation times out, quit Safari and let the
    driver launch it.
-   Firefox: `geckodriver` on PATH, using headless Firefox.

Install the browser as well as its compatible driver. Set
`CHROMEDRIVER`, `SAFARIDRIVER`, or `GECKODRIVER` to override an
executable's path. `CHROME_BINARY` selects a specific Chrome browser
executable. Setting either Chrome override disables cached-pair
selection: use both overrides to select a custom pair. No npm browser
automation packages are used, and test runs never download browsers.

### Pinned Chrome for Testing

Run `npm --prefix npm run setup:chrome` once, then `npm --prefix npm run test:browser`. Setup
downloads Chrome and ChromeDriver at the exact version in
`test/browser/chrome-version.json` from Google's Chrome-for-Testing JSON
API. Both binaries are verified with `--version` and cached together in
the gitignored `.browser-cache/` directory. The runner explicitly
selects that browser binary, independent of everyday Chrome's
auto-updates. Repeated setup reuses the cache without downloading.

Setup supports macOS and Linux (x64/arm64) and requires `unzip` on PATH.
To update, choose a version from the [official availability
dashboard](https://googlechromelabs.github.io/chrome-for-testing/),
change the committed version pin, and rerun setup. Both binaries update
together.

Missing drivers are reported as skips; installed drivers that cannot
start a session and failing assertions fail the command. All discovered
drivers are attempted, even after failures. With no drivers installed
the default is a skip; use `npm --prefix npm run test:browser -- --require-browser`
in CI to require at least one. Sessions, driver processes, and the HTTP
server are closed after the run.

Safari Technology Preview is a separate, opt-in target:

    npm --prefix npm run test:browser -- --browsers=stp --require-browser
    npm --prefix npm run bench:browser -- --browsers=stp

`stp` uses
`/Applications/Safari Technology Preview.app/Contents/MacOS/safaridriver`
and requests `browserName: "Safari Technology Preview"`; it never falls
back to regular Safari. `STPDRIVER` overrides only the STP driver.
Enable remote automation in STP's own Developer settings.
`--browsers=safari` selects regular Safari instead. STP is not added to
default runs to avoid interrupting separate MCP/browser work. To capture
driver diagnostics, prefix either command with `SAFARI_DIAGNOSE=1`; logs
are saved under `~/Library/Logs/com.apple.WebDriver/`.

If STP session creation times out while “Finding or launching a
compatible local Safari and waiting for its RWIApplication to appear and
become ready”, quit STP yourself with Cmd-Q, then rerun the command so
its driver launches the automation instance. This resolved the timeout
on macOS 27.0.1 with STP Release 255, with remote automation already
enabled. Closing a window alone may leave STP running. Regular Safari
can remain open. The harness never quits either browser application or
stops unrelated MCP drivers; it only closes its own WebDriver session
and driver process. Avoid concurrent STP MCP activity during WebDriver
runs.

The browser suite exercises the starter renderer with the native DOM and
simple Unicode input, plus the web renderer's entity/reference handling
and demo caret preservation. Starter-renderer fixtures are shared with
`npm/test/dom-example.test.mjs`, and source-preservation fixtures with
`npm/test/text-decoding.test.mjs`.

### Browser benchmarks

Run `npm --prefix npm run bench:browser -- --browsers=chrome` to build and measure
the actual web renderer and `npm/dom-example.js`. The harness reuses the
browser setup above, but timing runs in the page, not across WebDriver
requests. It reports parsing, detached DOM construction, attached
output, forced layout, and full demo updates separately. See
[methodology and options](benchmark/README.md#browser-benchmarks).
Benchmarks are opt-in and do not impose performance thresholds on
`npm --prefix npm test`.

## Build commands

Use **target + modifiers + `--` + driver arguments**:

    ./build.sh cli --debug
    ./build.sh test --sanitize --strict
    ./build.sh bench --profile -- --cm README.md
    ./build.sh bench-ast-batch --stats -- --stats --list=files.txt
    ./build.sh spec --strict -- --failures
    ./build.sh wasm --ast-only --strict

| Modifier     | Meaning                                                                          |
| ------------ | -------------------------------------------------------------------------------- |
| `--debug`    | Native `-O0` and debug symbols                                                   |
| `--profile`  | Native `-O2`, symbols and frame pointers                                         |
| `--sanitize` | Native ASan + UBSan, symbols and frame pointers; keeps the selected optimization |
| `--strict`   | Compiler warnings as errors                                                      |
| `--stats`    | Native benchmark counters; do not use the resulting build for timings            |
| `--ast-only` | `wasm` writes the npm AST artifact instead of the browser artifact               |

`--debug` and `--profile` conflict. Native instrumentation is rejected
for WASM and ABI-codegen targets. The default target is `test`; all
builds are unity builds. Native release flags remain `-O2`; WASM remains
`-Os` + LTO. `cli --debug` writes the ordinary `mausmark` path. `wasm`
writes `web/mausmark.wasm`, and `wasm --ast-only` writes
`npm/dist/mausmark.wasm`. `wasm-check` builds scalar/SIMD variants and
checks correctness, not throughput.

Clang is the default native compiler, including native test drivers.
Override `CC` for another compiler, such as `CC=gcc` for compatibility
testing. Compiler/tool locations remain environment choices: `CC`,
`WASM_CC`, `WASM_LD_DIR`, and the benchmark's `WASM_OPT_BIN`.
`CC`/`WASM_CC` name one executable (paths with spaces work); use an
executable wrapper for custom compiler arguments. The old `SANITIZE`,
`WERROR`, `PROF`, `STATS`, `CFLAGS`, `WASM_OPT`, and `WASM_LTO` build
settings are rejected instead of silently ignored. Use `cli --debug`
instead of the old `debug` target and `wasm --ast-only` instead of
`wasm-core`. `./build.sh --help` lists targets and modifiers.

Build-optimization experiments belong in `benchmark/wasm-build.sh`; the
normal build has no optimization/LTO switches. The experiment shares the
shipping WASM compiler recipe in `tools/build-wasm.sh`. See the
[benchmark commands](benchmark/README.md#wasm-build-experiments).

## Layers, not object files

**The unity build stays. The parser stays in one file.** Layers specify
ownership and dependency direction; they do not introduce object
boundaries, virtual dispatch, or additional public interfaces.

| Layer                 | Files                                 | Responsibility                                               |
| --------------------- | ------------------------------------- | ------------------------------------------------------------ |
| Foundation            | `src/base.h`                          | Types, bounded byte operations, strings, arenas, output sink |
| Document contract     | `src/abi.h`, `src/parser.h`           | Wire vocabulary, flat AST layout, API and memory contracts   |
| Document operations   | `src/document.c`                      | Traversal, field reconstruction, equality, semantic dump     |
| Producer              | `src/parser.c`                        | Source bytes → source-backed flat AST                        |
| Independent consumers | `src/render.c`, `src/formatter.c`     | HTML rendering and canonical Markdown output                 |
| Platform services     | `src/os.h`, `src/os.c`                | OS allocation, mappings, files, streams                      |
| Adapters / roots      | `src/mausmark.c`, `src/wasm.c`, `npm/src/` | Compose APIs and own invocation/resource lifetimes           |

The core depends on the foundation and document contract/operations,
never OS services. The OS branch depends only on the foundation.
Consumers need neither the parser implementation nor another consumer.
`src/codegen.c` is a hosted build tool, not part of the runtime core.

A native unity root includes just the implementations it needs, in
order:

    #include "base.h"
    #include "parser.h"
    #include "document.c"
    #include "parser.c"     // omit for a consumer of an existing document
    #include "render.c"     // optional; formatter.c is independent too
    #include "os.h"         // only for roots using OS services
    #include "os.c"

Compile the root once, not each included `.c` file separately. Internal
helpers remain `static`. `npm --prefix npm run test:layers` links minimal unity roots
and checks allowed includes, catching dependencies hidden by the
complete application. Optional CommonMark dialect extraction/conditional
builds remain future work; there is no dialect-disable switch today.

## Memory and document ownership

-   **Native:** `mm_parse` copies no source. Keep source bytes alive and
    unchanged, and do not reset or overwrite the caller-owned arena
    during the document's lifetime. Reusing that storage invalidates the
    old document. Source length is `0..INT32_MAX-64`; NULL is valid only
    for an empty source. Parse failure returns NULL.
    `mm_parse` reserves one quarter of the buffer for scratch space.
    Either region can fill up while the other still has room. To find
    the smallest working buffer in 64-byte steps for a specific file,
    run `./build.sh bench-ast-batch --stats -- --memory file.md`.
    Allow additional space for rendering and for inputs with different
    structure. See [native parser memory](benchmark/README.md#native-parser-memory).
-   Nodes are packed **16-byte preorder records**, not pointers. The
    root is index zero; `skip` is the first index after a subtree.
    Fields remain original-source slices, potentially split into chunks
    with explicit joins.
-   Temporary reconstruction uses scoped scratch. Do not let scratch
    pointers escape their scope. Preserve an arena error that predates a
    helper call.
-   **HTML rendering mutates caches** in the document arena. Required
    references precede the optional escape bitmap; failed builds roll
    back and successful caches survive output failure. Do not assume
    concurrent rendering of one native document is safe.
-   Native rendering/formatting returns a byte count, or `-1` on
    output/allocation failure. Output is **not NUL-terminated**. Use the
    returned length.
-   **JS:** `createParser()` initializes asynchronously; `parse()` is
    synchronous. Returned documents own independent source/node
    snapshots and survive later parses. Do not apply the native
    arena-reuse lifetime to the public JS API.

`src/parser.h` is authoritative for exact contracts. Formatting always
emits Markdown: CommonMark input conversion can be lossy, such as losing
fence info.

## JavaScript source ranges

The [document API](npm/src/core.ts) uses UTF-8 byte offsets. To extract a
block from a JavaScript string, encode the source with `TextEncoder` and
slice the bytes from `start` up to `end` (exclusive). `blockRange(i)`
returns `undefined` for nodes without a block range. Table cell ranges
include inline syntax but exclude delimiter pipes and surrounding
whitespace. The parser arena is capped at 512 MiB.

In the default dialect, a single-line brace span such as `{a *word*}`
exposes both the raw interior via `text(i)` and parsed inline children
via `children(i)`. Choose one view to avoid duplicating content. A `{`
on its own line opens a raw custom block closed by a `}` line.
CommonMark treats these braces as ordinary text.

## Opt-in syntax

ABI 10 adds `WIKILINK`, `MATH` and `MATH_BLOCK`. The 16-byte node layout
and existing kind numbers are unchanged. Rebuild native consumers and
deploy the JS bindings and WASM together. Update exhaustive switches and
any tables indexed by node kind through `MM_NODE_TYPE_MAX`.

| Syntax                  | Native              | JS                   | CLI          |
| ----------------------- | ------------------- | -------------------- | ------------ |
| Wikilinks and embeds    | `MM_PARSE_WIKILINK` | `ParseMode.WIKILINK` | `--wikilink` |
| Inline and display math | `MM_PARSE_MATH`     | `ParseMode.MATH`     | `--math`     |

Both flags default to off. Combine them with either dialect and with
`NO_TABLE`. For example, `./mausmark --cm --wikilink --math notes.md`
reads CommonMark with both extensions. The formatter takes `--cm-parse`
for CommonMark input. Its output is Markdown; retain the extension and
table flags when parsing that output again.

-   `[[target|alias]]` needs a nonblank target and closes at the first
    `]]` on the line. Even `array[[0]]` contains a link; `\[[` escapes
    the opener. `link(i).url` holds the target name for your application
    to resolve. `text(i)` gives the raw interior. `![[target]]` sets
    level 1. Render the children or, for `[[target|]]`, the target.
-   `$x$` and `$$x$$` inside a paragraph produce `MATH` with level 0 and
    1 respectively. A soft break is allowed. Single dollars reject
    adjacent interior spaces or tabs and a digit following the closer.
    Thus `$5 and $10` stays text. An odd run of backslashes escapes a
    dollar. `joinedText(i)` returns the original formula without its
    delimiters for both spans and blocks.
-   At a block boundary `$$` produces `MATH_BLOCK` when the next
    unescaped `$$` ends its line within the same container. Blank lines
    and list markers inside the block are formula text. An unmatched
    opener leaves normal Markdown parsing in effect. A multiline block
    can interrupt prose unless a display span is already open.
-   Both extensions take precedence over crossing emphasis and links.
    Against code spans, inline tags and each other, the earlier opener
    wins. Tables split first: `\|` separates a wikilink alias in a cell
    and remains literal TeX inside math.

## Parser and renderer policy

Parsing describes structure and retains raw field spelling. Reference
lookup, entity decoding, HTML escaping, and output conventions belong to
consumers. Input dialect and HTML output convention are independent
choices.

Image descriptions are alt text, held as flat source-backed chunks,
never an inline subtree. Markdown keeps the literal description; HTML
only escapes it for the attribute. CommonMark resolves the description
and keeps the text between the markup (`flatten_alt` in `parser.c`);
code span and inline HTML chunks become LITERAL\_TEXT, and HTML gives
TEXT chunks the CommonMark text rules. Nesting is bounded by
`NEST_DEPTH_MAX`, shared with brace spans.

Native consumer helpers in `document.c` include `ND`, `KIDS`,
`node_text`, `node_link`, and `node_refdef`. Walk children by advancing
to each child's `skip`, not by incrementing through every descendant.
Unlike JS `children()`, `KIDS` includes leading URL/title/label field
nodes; `node_link` identifies where content starts. Preserve the
difference between an absent and an empty title.

The DOM example and web demo default to Markdown reference matching.
Explicit CommonMark lookup collapses ASCII whitespace and uses our small
runtime-based Unicode folding implementation. Neither policy decodes
label entities/escapes or applies NFC. Native Unicode folding uses
pinned standards data; JS follows the runtime's Unicode version.
`npm/test/reference-matching.test.mjs` adjusts the native test oracle using
the known differences in `CaseFolding.txt` (C/F mappings). Review those
differences when updating the native pin or testing a new Unicode
version. See [Writing a renderer](npm/README.md#writing-a-renderer) for the
public JS API.

## Design decisions

Standing decisions and their reasons. Change one deliberately, not as a
side effect of other work.

### Parser scope

Each dialect defines its special characters. Named flags opt into
additional syntax. The parser identifies the boundaries of embedded HTML
and math; consumers handle validation, rendering and repair.

For a conformance gap, ask what the parser must recognise versus what a
consumer must process. Entity resolution is a consumer's job; fields are
verbatim source slices. For an info string or a title, the parser marks
the extent and the renderer names and escapes it. For HTML blocks, the
parser finds the extent so it is not inline-parsed. Still open: raw
inline HTML, where choosing pass-through versus escape needs some
recognition.

### Entity decoding stays with consumers

Entity and character references matter only to documents written with
HTML in mind; elsewhere the parser should cost nothing for them, and a
renderer that does not deal with HTML should not have to think about
them. Do not add a decoding pass, an "has entity" flag, or a side table
to the parser, even when profiling a consumer points there.

The consumer is the better place to decide, because it knows its inputs:
it can strip or convert references once at import, decode only documents
that contain `&`, flag them and decode lazily, or ignore them when its
sources have none. A parser could only pick the strategy that is always
correct and always the most expensive: checking every chunk of every
document. On December 16, 1 of 910 curl documents and 2 of 5,519 tldr
pages contained anything shaped like a reference.

The benchmark’s stream adapter is such a consumer. It finds the valid
references once per document and decodes only inside a paragraph or
heading whose span holds one; every other chunk is copied verbatim.
Scanning each chunk for `&` instead had cost 15% of its conversion time
on curl (7.6% of the whole stream) and about 3% on tldr.

### Renderers own output encoding

Each renderer prepares content for its target. The HTML-string renderer
must emit a valid string, with escaping and URL percent-encoding; a DOM
renderer passes raw values. Test for a mode flag: would a DOM renderer
do this too? If not, it is the string renderer's unconditional job, and
its cost is an optimization problem, not a reason for a flag. Mode bits
are for genuine dialect choices: block separation, escape set, intraword
emphasis.

### Conformance

-   `--cm` takes what the spec says. CommonMark work does not change the
    default dialect's output; porting behaviour to the default dialect
    is a separate step after full compliance.
-   The spec suite measures; it does not decide. Judge each candidate on
    a concrete example with three outputs: `cmark --unsafe`,
    Markdown.pl, and mausmark. Common sense decides: keep original
    Markdown's intent without its bugs. Treat the Perl implementation's
    regexes, not the syntax page's examples, as the authority.
-   A spec-suite scan proves no exactness regression, not no dialect
    regression. Markdown.pl agreement can be parity by absence: it has
    no fenced code.
-   Order work by real-world incidence from a corpus diff, not by spec
    example count. HTML-block work goes last.
-   Conformance is not taken at any cost. An item that measurably slows
    rendering can be deferred on that evidence.
-   Nesting is bounded, which no spec asks for: 32 open emphasis
    delimiters (`EMPH_MAX`), 32 nested links, images and brace spans
    (`NEST_DEPTH_MAX`), and 32 container levels (`CONT_MAX`). Past a
    bound the marker stays literal text. These are resource limits, kept
    deliberately; they are not conformance gaps.
-   Brace spans are a deliberate divergence: original Markdown reserved
    braces, so mausmark claims them. They are not a CommonMark question.
    Personal-style features follow the same template and use only
    symbols Markdown defines as special.

### Block architecture

One stateful pass owns block structure. Block tokenization is not
separable from block parsing — which blocks are open decides how a line
is classified — so a block-level lexer duplicates container logic. The
earlier lexer/parser split had two container models, and they diverged
on glued marker lines. The pipeline is:

1.  A stateless SIMD substrate: newline, stop (non-boring line starts)
    and special character bitmaps in one sweep (`scan_nl_stop`).
2.  A single line-driven block pass that jumps letter-start continuation
    lines via the stop map.
3.  Bounded per-leaf inline tokenizing against the shared bitmaps,
    zero-copy across line seams.

Gate whole-line scans behind a cheap first-byte test.

### Text is per line

No slice holds a line ending. Inline TEXT, code and HTML block lines,
inline HTML and link fields that span lines are one content-only chunk
per line, each after the first led by `MM_JOIN_NL`; a soft break is
`MM_JOIN_NL` on the following chunk. A code or custom block's final line
ending is implied: consumers that want it append it. A single-line HTML
block stays one leaf.

The parser only sees `\n`. `mm_parse` parses input holding a `\r` from a
copy with CRLF and bare CR rewritten to LF, then maps node offsets back
to the caller's bytes (`eol_remap`), so scanners need no CR cases and
offsets still index the original. The existing block scan detects both
line endings; LF-only input needs no separate CR scan or offset map.
`./build.sh spec` gates that every example renders identically as LF,
CRLF and bare CR. A per-line tree does not oblige a per-line consumer:
chunks stay contiguous in the source, so the renderer merges them into
one escape call when `MM_TEXT_NO_WS_NL` allows. Hard breaks are found by
test-on-hit (`range_has_hard_break` walks whitespace line ends), not by
a dedicated bitmap: another bitmap costs every document, while trailing
whitespace is rare in real input.

### Platform layer API

No NUL-terminated strings or raw descriptors in APIs. Paths are
`String`, converted to a C string inside `os.c` just before the syscall.
Descriptors are wrapped as `File` (`{ u64 v }`, zero is invalid, stores
fd + 1).

### Integration: renderers over plugins

Use original Markdown syntax and put customization in document
structure. Parse once into a lossless tree and write small renderers per
use. A renderer cannot regress parse speed, memory, or the tree other
consumers see; a parser plugin can. When legacy content does not fit,
first ask whether a renderer can recognise it without hints in the
source, before proposing notation. Upgrades are tree-shape changes,
translated in each renderer or in one adapter. Change the parser only
for a measured reason.

### Performance goal

Aspirational: source to HTML within 10x of L1-resident `memcpy`.
Existing parsers are not the ceiling. Closing the gap is expected to
need architectural change, not tuning. When article-shaped input and
soft-wrapped prose conflict, optimize for articles (the README article
row).

### README audience

The root README introduces the parser and its integrations.
`npm/README.md` serves package users. Summarize supported syntax there and
keep delimiter rules and node contracts in this guide and the API
reference. The performance table measures the shipping WASM parser from
preloaded UTF-8 input to AST in Node and Bun. Native HTML throughput,
`memcpy` comparisons, and build details belong in benchmark docs.

## Correctness gates

Run builds **sequentially**: ABI generation and output paths are shared.

    ./build.sh test --sanitize --strict
    ./build.sh spec --strict
    ./build.sh golden --strict
    ./build.sh fmt-check --strict
    ./build.sh wasm-check --strict
    npm --prefix npm test

| Gate         | What it establishes                                                                                           |
| ------------ | ------------------------------------------------------------------------------------------------------------- |
| `test`       | Native regressions, syntax-page expectations, memory/error contracts; registration audited before compilation |
| `spec`       | CommonMark suite results; fetches its fixture on first use                                                    |
| `golden`     | Per-example output stability, not proof that output is correct                                                |
| `fmt-check`  | Canonical formatting round trips and stability                                                                |
| `wasm-check` | Scalar/SIMD AST agreement and native-HTML/JS-consumer comparisons                                             |
| `npm --prefix npm test`   | Build-command/layer checks, artifact size, owned JS API, package contents, DOM example, types                 |

CI runs on Ubuntu. The x64 job also builds `vim-helper --strict` and
runs the headless Vim test. The ARM64 job runs the native sanitizer,
spec, golden and formatter checks to exercise NEON.
A separate x64 job runs `./benchmark/bench.sh setup` and
`./benchmark/bench.sh check --all` to check all seven native adapters
against the [correctness
baselines](benchmark/README.md#render-stream-contract). Only downloaded
archives are cached; setup verifies their hashes.

Run **macOS native checks** manually from GitHub Actions for Apple
silicon coverage, the universal bridge build and adapter checks.

`fmt-check` also includes benchmark corpora when cached. A fresh
checkout runs the spec and checked-in cases; it does not implicitly
reproduce a corpus-expanded run. Use
`./benchmark/bench.sh setup --with-progit` for those additional inputs,
following the [benchmark setup instructions](benchmark/README.md).

`--strict` matters on wasm32 as well as native: pointer-sized arithmetic
and signedness differ. Do not change a golden snapshot or size budget
just to make a failure disappear. Explain the behavior/resource change
and review it first.

The compatibility target for the default dialect is
**Markdown.pl 1.0.2b7**. See the [syntax-page claim
map](test/markdown-syntax.md). The Perl implementation is not vendored;
fetch the reference archive from
<https://daringfireball.net/projects/downloads/Markdown_1.0.2b7.tbz>
into scratch when doing differential work. When comparing against the
cmark CLI, use `cmark --unsafe` so raw HTML is not silently suppressed.

### CommonMark coverage

Mausmark matches **649/652** CommonMark 0.31.2 examples. In #523, #569
and #571, the required inline tree depends on whether a reference is
defined later in the document. The parser emits inline children at
paragraph close; renderers resolve the labels but cannot change bracket
or emphasis precedence. `./build.sh spec -- --failures` lists the
current differences.

## Native fuzz tests

Use Clang with libFuzzer, ASan and UBSan. On macOS, set
`CC="$(brew --prefix llvm)/bin/clang"` if Apple Clang lacks libFuzzer.
Choose `PARSE`, `HTML`, `FMT` or `DUMP` and use a separate writable
corpus for each target. For example:

    target=PARSE
    dir="build/fuzz/$target"
    mkdir -p "$dir/corpus"
    cp benchmark/fixtures/browser.md "$dir/corpus/"
    "${CC:-clang}" -g -O1 -ffreestanding -fno-omit-frame-pointer \
        -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
        -Isrc -D"FUZZ_$target" test/fuzz.c -o "$dir/run"
    "$dir/run" -max_len=65536 -timeout=15 -max_total_time=60 \
        -artifact_prefix="$dir/" "$dir/corpus"

Each input runs through all 16 parse modes. The parser target checks
subtree bounds and source ranges. The other targets check output lengths
and exercise the consumers under sanitizers, including all four HTML
modes. The fixed arena and output buffers allow resource errors.
Use `fmt-check` separately for formatter round trips.

The command above is a one-minute smoke test. For the
[extended run](ROADMAP.md#extended-fuzzing-later-09x), count process
CPU time separately from libFuzzer’s elapsed time. Keep generated inputs
local. Replay a saved input by passing its path instead of a corpus
directory, then add a minimal regression to the native tests.

## Generated data and explicit network setup

Ordinary builds use checked-in generated files and need no standards
downloads. Full CI additionally checks regeneration and compiled lookups
against primary standards inputs. Fetch/cache those inputs explicitly
before the offline tests:

    node tools/unicode.mjs --fetch --check
    node tools/case-fold.mjs --fetch --check
    node tools/entities.mjs --fetch --check
    npm --prefix npm run check:unicode
    npm --prefix npm run test:unicode
    npm --prefix npm run check:entities
    npm --prefix npm run test:entities

The generators pin inputs by SHA-256 and cache them in ignored
`.unicode-cache/` and `.html-cache/`. No cmark tables/code are generator
inputs. Unicode classification belongs to the parser; Unicode folding
and named HTML entities belong to the HTML renderer. Attribution is in
`UNICODE-LICENSE.txt` and `HTML-LICENSE.txt`. For intentional generator
changes, run the generator without `--check`, review the output, then
rerun its checks/tests. Downloads during setup, `npm --prefix npm ci`, and initial
`spec` fixture acquisition still require network access.

`src/abi.h` and `src/parser.h` are the source for `npm/src/abi.ts` and
`web/abi.js`:

    ./build.sh codegen
    ./build.sh codegen-check

Incompatible wire layout/export changes require an `MM_ABI_VERSION` bump
and matching consumer updates. Check
[.github/workflows/ci.yml](.github/workflows/ci.yml) for the exact CI
sequence; this guide does not imply coverage of other platforms.

On 2026-12-27, two fresh local clones of `fd8567c` on macOS 27.3 with
Node.js 24.24.0 passed the checks above. The first started with empty
npm, standards and browser caches. It passed 1,973 formatter checks,
the native and WASM suites, and 50 browser tests each in Chrome, Safari
and Firefox. The second fetched the default benchmark dependencies and
passed `./benchmark/bench.sh check --all` for all seven adapters.

## Staging an npm release

The [release workflow](.github/workflows/publish.yml) uses the `npm`
GitHub environment. Restrict it to release tags matching `v*`. Configure
the npm trusted publisher for `mausmark/mausmark`, `publish.yml` and
environment `npm`. Leave direct publishing and dist-tag management
disabled. No npm token is needed.

1.  Update the version and lockfile in `npm/` and the root release
    notes. The package build copies the notes and license files into
    `npm/` before packing. Push to `main` and
    verify all CI jobs. Running **Stage npm release** manually builds
    and tests the tarball without submitting it to npm.
2.  Tag that commit `v` followed by the exact package version. Push the
    tag explicitly, for example `git push origin refs/tags/v0.9.1`.
    Only a newly created tag in the public repository can stage a
    release. The tagged commit must be reachable from `main`.
3.  Check the workflow result and review the version, source, dist-tag
    and tarball checksum in npm’s **Staged Packages**. Approve with 2FA
    to publish. Verify the published version and provenance on npm.

## Making a change

1.  Identify its owner: foundation, document contract, producer,
    consumer, or adapter. Do not make a lower layer include a higher one
    for a helper.
2.  Add a reduced regression case with explicit expectations. Native
    `TEST(name)` cases must also be registered under the matching
    behavior in `run_all_tests()` in `test/test.c`. The registration
    audit includes `test/markdown-syntax.h`.
3.  Preserve source bounds, preorder/subtree nesting, chunk joins, arena
    lifetimes, and failure propagation. For field changes, cover
    empty/absent values, multiline containers, UTF-8, and chunk-size
    seams.
4.  Run the relevant focused tests, then the correctness gates above.
    Keep behavior-preserving refactors separate from deliberate
    syntax/API changes.
5.  Explain retained complexity and measured tradeoffs. Small costs can
    be worth clearer code; deep performance tuning follows cleanup, not
    the other way round.

For performance work start with [benchmark
documentation](benchmark/README.md). Name the measured boundary (AST,
HTML, or public API), keep dialects/runtimes separate, and validate
output before interpreting timing. Historical samples and local-only
article fixtures are not reproducible dependencies of a fresh checkout.

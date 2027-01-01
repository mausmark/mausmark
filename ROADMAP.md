# Roadmap: Mausmark in real projects

Keep Markdown practical across applications, hardware and platforms.
Preserve the structure applications need, spend as little time and memory
as possible finding it, and keep the parser usable when the host changes.

-   **0.9: open the source.** Anyone can inspect, build, test and try
    Mausmark. Interfaces and parsing behaviour can still change.
-   **1.0: declare production readiness.** Application maintainers know
    what they can rely on, what an upgrade can change and what it costs
    to use the parser on their target machines.

## 0.9 — Open the source

### Ship opt-in wikilinks and math (0.9.0)

-   [x] Record the published npm 0.8.0 revision `e48acbb` (public history:
    `dd81c60`) as the fixed comparison point. Save the binaries, build environment, package
    inventory, corpus hashes, correctness results and timings.
-   [x] Check multiline and unclosed display math and inline math across
    a soft break in Obsidian and iA Writer.
    Record the decisions in the [syntax notes](#app-syntax-behind-parser-flags).
-   [x] Bump the ABI to 10. Add wikilinks and embeds, then inline
    and block math. Give each family
    its own flag, off by default in both dialects.
-   [x] Update the tree API, CLI, formatter, renderers, JS bindings,
    generated constants, examples and benchmark adapters together.
    Keep the Vim helper and native bridge on their existing defaults.
    Document scope, escapes, precedence and migration in the developer
    guide and release notes.
-   [x] Exercise all 16 mode combinations on focused fixtures. Check tree
    validity and scalar/SIMD agreement. Verify Markdown formatting
    preserves meaning and is idempotent. Review CommonMark conversion
    output and check that formatting it again as Markdown with the same
    flags, including `NO_TABLE`, leaves it unchanged.
-   [x] With the new flags off, match both dialects' 0.8.0 trees on all
    8,115 baseline files. Alternate benchmark runs against the fixed
    baseline, report the article result and paired wins, and check for
    significant losses with a sign test. Investigate any significant
    loss or median slowdown over 1% on any row before proceeding.
    [Local results and sizes](benchmark/README.md#090-comparison-with-npm-080).
-   [x] Raise the 0.9.0 WASM budgets from 32,000 to 34,500 bytes gzip
    and from 28,000 to 30,000 bytes Brotli. Keep raw at 80,000 bytes.
    The release build measured 76,278 raw, 33,851 gzip and 29,807 Brotli.
    Official Node 24 measured 34,099 gzip on the same binary. CI built
    a larger binary: 76,895 raw, 34,266 gzip and 29,976 Brotli.
-   [x] Verify the new limits on CI.
-   [x] Compare [per-feature sizes](benchmark/README.md#090-comparison-with-npm-080)
    with the release toolchain. Further increases require explicit approval.

### Investigate WASM size and math parsing (later 0.9.x)

-   [ ] Investigate the 2,418-byte gzip and 2,082-byte Brotli increase
    since 0.8.0. Measure how much comes from duplicated parser logic
    and compiler inlining. Test whether the previous limits can be
    restored without slowing parsing or changing syntax. Report size
    and paired timings with extensions both off and on.

-   [ ] Prototype simpler math parsing.
    Reuse code-span handling for `$…$` and `$$…$$`, preserving math
    escapes, currency rules and line breaks. Reuse fenced-block handling
    for `MATH_BLOCK` only when each `$$` delimiter occupies its own line
    within the container. Treat `$$x$$` as a display span. Decide how
    a standalone `$$` interacts with an open span and test whether this
    removes the speculative inline parse in `math_open()`. Compare
    changed trees, formatter round trips, throughput and compressed
    sizes with the current implementation before adopting the rule.

### Make the repository public (0.9.1)

-   [x] Review implementation, generated data and fixture redistribution.
    Record [test notices](test/NOTICE.md) and [benchmark terms](benchmark/README.md#licenses).
    Keep the iA Bible and Pro Git downloads out of the repository and npm.
-   [x] Smoke-test [all four fuzz targets](DEVELOPING.md#native-fuzz-tests)
    across all 16 parse modes. The initial run stopped after 4,237,238
    executions with no crashes, sanitizer findings or timeouts.
-   [x] Update README, PROJECT and DEVELOPING for public access. Add
    contribution and security policies and issue and pull request
    templates. Welcome issues; defer outside pull requests until 1.0.
-   [x] Review open tasks, third-party references and ignored local files.
-   [x] Keep a private backup. Audit all refs, history and author data
    for private material, secrets and redistribution rights. Rotate any
    exposed credentials. Prepare a clean clone with selected tags,
    remove obsolete binaries and restricted fixtures from history,
    rescan by blob ID and record old-to-new release revisions. Check
    historical builds and update revision links.
-   [x] Stage the cleaned history in a new private repository.
-   [x] Verify `fd8567c` from fresh local clones with empty caches:
    generated data, native and WASM builds, full tests, all seven
    benchmark adapters and installation from the npm tarball.
-   [x] Test the manual packaging workflow on `fb3d23c`. The package
    job passed and uploaded an artifact; staging was skipped.
-   [x] Verify GitHub CI on `1577e41` and tag `v0.9.1`. Confirm anonymous
    access, active branch and tag protections, and private vulnerability
    reporting on the public repository.
-   [x] Publish 0.9.1 through npm trusted publishing with manual approval.
    Verify installation, registry signature and provenance against `1577e41`.
-   [ ] Confirm the [project page](https://myshkin.eu/mausmark) and
    [parser page](https://myshkin.eu/mausmark/parser) show the updated
    repository and npm links. Check README rendering on npm.

### Parser and bridge fixes (0.9.2)

-   [x] Cache failed inline HTML and link destination searches and reuse
    tokens when parsing nested image descriptions.
-   [x] Scope bracket matches to the search boundary and brace context.
    Test mixed brackets and braces with a deadline per input.
-   [x] Handle escaped backticks in link labels and stop copying
    reference definitions at container boundaries.
-   [x] Read block payloads safely in the Swift bridge. Include bridge
    tests in native sanitizer runs.
-   [x] Add ARM64 native checks to CI, raise the spec baselines and
    document handling of untrusted input.

### Extended fuzzing (later 0.9.x)

-   [ ] Fuzz parsing, HTML, formatting and tree dumps across modes with
    libFuzzer, ASan and UBSan. Allocate two CPU-hours per target. Require
    a final hour per target without a new crash, sanitizer finding or
    timeout; restart that hour after a fix. Minimize failures and replay
    them in the regular test suite.

### Highlight and strikethrough (0.9.3)

-   [ ] Check single versus double tildes in Obsidian and iA Writer and
    record the decision in the [syntax notes](#app-syntax-behind-parser-flags).
-   [ ] Add `==highlight==`, then `~~strikethrough~~`, each behind its own
    flag, off by default in both dialects. Bump the ABI for the new node
    kinds and update all consumers and documentation together.
-   [ ] Expand the 0.9.0 correctness checks to all 64 mode combinations.
    Repeat the flags-off performance and WASM size checks after each feature.

### Make Mausmark usable from other languages (later 0.9.x)

Binding authors should be able to build, test and upgrade a wrapper
from a release without reading parser internals or changing the C core.

-   [ ] Start with the [Swift bridge](src/mausmark_bridge.h). Test it as
    a portable C interface with an opaque document handle. Cover parse
    modes, tree traversal, UTF-8 byte ranges and length-delimited text.
    Specify who owns each buffer, when views expire, how to free results
    and how to distinguish missing values from errors.
-   [ ] Ship a public header and reproducible static and shared library
    builds. Test linking from a clean checkout on each supported host.
    Generate machine-readable declarations and constants from the public
    header and [ABI definitions](src/abi.h). Check for drift in CI.
-   [ ] Exercise the same example in Swift and a language that can load a
    shared library directly, such as Python with `ctypes`. Publish fixtures
    with expected trees, byte ranges and text for both dialects, optional
    syntax and multibyte input. Check against JS/WASM, test cleanup on
    failure and detect incompatible library versions before parsing.
-   [ ] Follow [raylib’s bindings directory](https://github.com/raysan5/raylib/blob/master/BINDINGS.md):
    link a guide and directory from the README. Give authors a minimal
    example, the shared tests and an upgrade checklist. List each binding’s
    maintainer, installation instructions, API coverage and last tested
    Mausmark version. Distinguish project and community maintenance and
    explain how to report a new or outdated entry.

## 1.0 — Declare production readiness

Use the public 0.9.x releases to gather evidence and make the decisions
below. Record what maintainers actually had to change, measure or work
around before promising compatibility.

### Preserve document structure

-   [ ] Specify the stable JS/TypeScript API and tree semantics: node
    kinds, traversal, source ranges and units, text joins, flags,
    unresolved references and snapshot lifetime. Test existing consumers
    against upgrades and publish migration and deprecation rules.
-   [ ] Document dialect defaults, optional syntax and known differences.
    Decide how to handle CommonMark examples 523, 569 and 571 given
    separate reference resolution. Resolve or document the
    [indented-line case](#parser-review-links-and-reference-definitions).
    Keep regression fixtures for each decision.
-   [ ] For each requested convention, first try implementing it from the
    existing tree. Document a working example through an upgrade. Add
    parser syntax only where the tree loses a necessary distinction or
    existing parsing breaks the construct.

### Establish time and memory costs

-   [ ] Provide one command to reproduce the
    [npm README measurements](npm/README.md#performance). Report
    compiler, runtime, hardware, corpus and units. Measure the public
    string-to-document API separately from the warmed parser core,
    including encoding, copies and snapshot allocation.
-   [ ] Measure peak and retained memory, arena reuse and allocation
    behaviour. Separate parser, adapter and view costs. Test small files,
    long documents, a single large block and malformed inputs on desktop
    and lower-powered hardware. Document limits and failure behaviour.
-   [ ] In an editor, measure synchronous opening, time to usable syntax
    after a jump to the end, full-tree availability and edit latency
    separately. Publish the tradeoffs and set regression thresholds for
    supported workloads from the results.

### Keep integrations working across releases and hosts

-   [ ] Test a real integration through a 0.9.x upgrade. Collect external
    reports of integration cost, missing structure and resource limits.
    Use the [migration checklist](#1-use-migrations-to-drive-development)
    to record output differences, adapter code and end-to-end costs.
-   [ ] Run the [binding examples](#make-mausmark-usable-from-other-languages-later-09x)
    through a 0.9.x upgrade using only published files and instructions.
    Define separate compatibility guarantees for the public C API, native
    ABI and WASM ABI. Document supported hosts and toolchains, version
    checks and when bindings must regenerate declarations, rebuild or
    pin a revision.
-   [ ] Demonstrate the same document and mode through native and WASM
    consumers. Compare tree structure, ranges and text. Test the
    published package and documented build paths on supported platforms.
-   [ ] Review open correctness and security reports, rerun fuzzing and
    regression suites, and publish supported use cases, known limits,
    upgrade instructions and the policy for outside contributions.

## Supporting notes and research

The checklists above define the milestones. The projects, benchmarks and
experiments below are candidates for gathering evidence. A particular
migration, wider table syntax, a linter or a new distribution format
needs a demonstrated use case before it enters the release plan.

### Current baseline

-   The published v0.9.1 package includes an AST-only WASM parser, JS/TS bindings, a
    reference-label helper, and a DOM renderer example. Native HTML
    conversion and formatting exist through `build.sh cli`.
-   Preserve the freestanding core, explicit memory ownership, unity
    build, and document tree usable by independent consumers. Prefer
    renderers and small adapters over a general plugin framework.
-   Original Markdown leads; Markdown.pl **1.0.2b7** remains the
    compatibility target for that dialect. Maintain CommonMark support
    and record intentional differences without claiming universal
    parity.
-   Implement behavior in Mausmark's own style; do not import Markdown
    implementations or derived production tables. Generated Unicode and
    HTML standards data have their own pinned sources and checks.
-   The freeCodeCamp experiment demonstrated replacement of a
    substantial pipeline: 16,718 challenge files produced identical
    data, and the measured English build went from 27.2 s to 3.2 s.
    These are experiment results, not a claim of upstream adoption.
-   Both dialects support header-and-divider pipe tables through
    parsing, native HTML rendering, and Markdown formatting. Formatting
    and linting remain promising follow-ups from the freeCodeCamp
    investigation.

These are recorded project facts and results, not a fresh validation
run.

### 1. Use migrations to drive development

Choose one established project for the next attempt; the target is still
open. Start with its actual repository and build, rather than a
synthetic feature checklist. Over successive attempts, explore different
uses of Markdown, including documentation builds and editor-style
applications.

-   [ ] **Adoption-driven development: MostlyText.** Investigate
    replacing its Markdown highlighting parser with Mausmark
    ([issue #18](https://github.com/Joncallim/mostlytext/issues/18)).
    Benchmark their exact fixtures, audit syntax compatibility and
    highlighting ranges, and prototype a native Swift/Neon adapter. Use
    measured integration gaps to prioritize Mausmark development;
    validate whole-editor latency, not just parser speed.

-   [ ] **Adoption-driven development: Foam.** Explore a JS/WASM
    `ResourceParser` adapter for note metadata extraction, informed by
    [issue #1689](https://github.com/foambubble/foam/issues/1689).
    Compare against Foam's existing journal and unbroken-outline
    benchmarks, including 16k- and 72k-line outlines. Verify complete
    resources and source ranges against its parser tests; inventory gaps
    in wikilinks, embeds, YAML frontmatter, tasks, tables, tags,
    footnotes, block anchors, and remark plugin compatibility. Let
    measured adoption gaps drive reusable Mausmark capabilities,
    especially syntax spans and UTF-16 position mapping. Measure
    adapter-inclusive startup and edit responsiveness. Distinguish the
    remaining parser opportunity from the preview, workspace-filtering,
    and Orphans-panel fixes already reported upstream.

#### Inventory the existing pipeline

-   Identify every Markdown-related tool and its role: parsing,
    rendering, formatting, linting, transformations, and build
    integration.
-   Record dialects, extensions, custom syntax, configuration, and the
    contracts between tools. Include source positions and diagnostics
    where downstream consumers depend on them.
-   Establish reproducible baseline output, checks, timings, and
    fixtures.

#### Attempt replacement end to end

-   Replace the tools incrementally, aiming to cover the whole Markdown
    pipeline. Record what works directly, needs an adapter, needs custom
    consumer code, or cannot yet preserve behavior.
-   Keep a concrete pain-point ledger: failing example, incumbent
    behavior, impact on the project, workaround, and proposed reusable
    capability.
-   Investigate host friction as it appears: initialization, module and
    bundler support, WASM loading, workers, memory lifetime, and
    platform requirements.
-   Distinguish project-specific glue from functionality that belongs in
    Mausmark. Validate broader needs through further integrations.

#### Verify the result

Compare rendered output and extracted data, formatter changes,
diagnostics, integration effort, and performance at the project's actual
boundaries. Prefer exact comparisons where appropriate; record every
accepted output difference and its reason. Preserve meaningful
whitespace and syntax.

**Done when:** the pilot has a reproducible replacement, or a precise
account of its blockers, with measured results and a prioritized list of
what would make adoption closer to drop-in. A useful negative result is
also an outcome.

### 2. Extend tables when use cases justify it

The initial pipe-table subset supports a header and matching GFM-style
divider, alignment, inline content, escaped pipes, and Markdown round
trips in both dialects, with `--no-table` to disable recognition. Body
rows require a structural pipe. HTML rendering pads missing cells and
ignores excess cells, while the tree and formatter retain excess source
cells.

Pipe tables occur in both GFM and MultiMarkdown, with different feature
sets. Do not treat the initial subset as full support for either
dialect. Consider multiline cells, merged cells, captions, alternative
authoring syntax, and richer consumer examples only with an explicit use
case.

A delimiter row takes a paragraph's last line as its header, in both
dialects, as Comrak does (2026-12-24). One difference is kept: after a
delimiter row that does not match, Comrak stops looking for tables in
that paragraph; Mausmark checks each later row.

### 3. Explore formatting and linting through real workflows

Use the freeCodeCamp findings and subsequent migrations to establish
which capabilities are worth providing.

-   **Formatter:** compare the existing formatter with a project's
    current tool. Identify missing syntax, unwanted source churn,
    configuration expectations, and meaning-preservation requirements.
-   **Linter:** identify useful checks enabled by the tree and source
    information. Determine which existing checks can be replaced and
    which require project-specific knowledge or richer source positions.
    -   **Undefined link references:** consider warning when `[text][id]`
        has no matching `[id]: …` definition anywhere in the document.
        Mausmark retains reference candidates in the tree, so a linter
        can flag the label without rescanning prose. Compare this with
        CommonMark parsers that expose undefined references only as
        text. Test for false positives on ordinary bracketed prose,
        especially shortcut references like `[id]`.
-   **Integration:** establish how projects invoke these capabilities—in
    a build, editor, CI check, or command line—and what output and
    failure conventions make replacement straightforward.

Standalone products, new configuration systems, and broad rule catalogs
are not assumed outcomes. Let concrete replacement needs determine the
interface and scope.

**Done when:** a real workflow demonstrates the value and exposes a
bounded implementation scope, or the candidate is deferred with a
reason.

### 4. Package and explain what the experiments establish

-   [ ] **Inkdrop parser benchmark contribution.** Explore inclusion in
    [markdown-parser-benchmark](https://github.com/inkdropapp/markdown-parser-benchmark).
    Start with its CommonMark groups and a validated Mausmark-to-MDAST
    adapter, including decoded text, reference semantics, and source
    positions. Measure public string-to-document parsing separately from
    materialized MDAST plus serialization; include adapter costs in
    comparable results. Verify Node and Electron integration, WASM asset
    loading, initialization cost, and bundle size. Defer GFM comparisons
    until the required syntax is supported. Treat upstream inclusion as
    subject to maintainer interest.

-   [ ] **Cross-parser benchmark for JS: server and browser.** Replaces
    the `markdown-wasm` suite, which we stop using for comparisons
    (decided 2026-12-22, design only, nothing built). That suite pins
    marked 0.7.0 and markdown-it 10.0.0 from 2019 and commonmark 0.29.3
    from 2020; 24 of its 27 samples are under 1 KB; and it times
    `mm_to_html`, which the npm package does not ship. Its last run
    (2026-12-12, v0.7.2) had Mausmark ahead of markdown-wasm on all 27
    samples, 1.87× by geometric mean. v0.7.3 was not measured there.

    *   **Requirement:** the same run must work on the server and in the
        browser. Share one core (timing, adapters, stream format,
        checks) that uses only APIs present in both. Keep the Node/Bun
        and browser launchers thin; the browser one reuses the WebDriver
        harness in `test/browser/`. Proposed location: `benchmark/js/`,
        with its own pinned dependencies.
    *   **Main ranking:** parsers that run in both environments. Native
        addons and Bun go in a separate server-only table.
    *   **Test 1, render stream:** JS string → the flat records of
        `benchmark/native/stream.h`, checked against the cmark stream.
        Trees, tokens, events and callbacks can all take part. Time
        parsing and conversion separately, so a slow adapter is visible.
    *   **Test 2, native AST:** JS string → each parser's fastest public
        tree, then read every node, string and link. Parse-only time is
        a diagnostic: parsers defer different amounts of work.
    *   **Test 3, mdast objects:** needs a Mausmark-to-mdast converter,
        shared with the Inkdrop item above. No converter exists yet.
        Check it node by node against mdast-util-from-markdown; include
        conversion in the timing. Reuse Test 1's text decoding and
        reference handling.
    *   **Rules:** start from a JS string; test packages as shipped;
        CommonMark with extensions off where possible; pin and record
        parser and runtime versions; show conformance beside speed;
        report curl, tldr, Pro Git and Moby-Dick separately, without a
        combined average. Time batches, since browser clocks are coarse.
        Run timings only on an idle machine.
    *   **First step:** Test 1 with Mausmark, mdast-util-from-markdown
        and marked, passing its checks in Node and Chrome. Then add
        satteri, then the rest.

    Contenders, from npm metadata, type definitions and source read on
    2026-12-22; none has been run:

    | Parser                           | Output                        | Environment                   |
    | -------------------------------- | ----------------------------- | ----------------------------- |
    | mdast-util-from-markdown 2.1.0   | mdast                         | both                          |
    | marked 18.4.4                    | token tree (lexer)            | both                          |
    | markdown-it 15.2.0               | flat tokens                   | both                          |
    | micromark 4.0.3                  | events; Test 1 only           | both                          |
    | md4x 0.0.30                      | AST (`parseAST`)              | both (native or WASM)         |
    | satteri 0.12.0                   | mdast, or a packed buffer     | native; browser WASM unproven |
    | `@ox-content/napi` 3.16.2        | mdast as JSON or a raw buffer | server                        |
    | Bun `markdown.render`            | callbacks with joined strings | Bun; awkward for Test 1       |
    | ferromark, `@ox-content/wasm`    | HTML only                     | excluded for now              |

    satteri notes:

    *   Its parser derives from pulldown-cmark but is now its own
        single-pass SIMD parser writing an mdast arena, so our native
        pulldown-cmark results do not predict it.
    *   In 0.12.0 `markdownToMdast` builds all objects eagerly. The lazy
        fields, and Inkdrop's published "lazy" timings, belong to older
        versions such as 0.5.1. For Test 2 use `createMdastHandle`,
        `serializeHandle` and `MdastReader`, the closest match to
        `MausmarkDocument`; `position: false` skips positions in Test 3.
    *   Its WASM build needs shared memory, so the test server must send
        cross-origin isolation headers. The newest WASM package is
        0.11.7; whether it works with 0.12.0 is unknown.

-   Document subsequent migrations in the same spirit, including failed
    approaches and the amount of custom glue required.

-   Revisit positioning and artifact choices as use cases provide
    evidence. A CLI or application should follow a demonstrated
    workflow.

### Suggested migration sequence

1.  Review the freeCodeCamp findings for concrete formatter and linter
    opportunities and unresolved integration pain points.
2.  Select the next established project and inventory its Markdown
    tools.
3.  Validate the table subset against real examples from the selected
    corpus and prioritize any demonstrated gaps.
4.  Attempt the migration and prioritize implementation from its
    findings.

### Default dialect versus Gruber's MarkdownTest 1.0

Gruber's official test suite, `MarkdownTest_1.0.zip` (19 input/expected
pairs plus `MarkdownTest.pl`), last run 2026-12-24 against `./mausmark` in
the default dialect. The suite is not vendored and nothing in the repo
runs it. To reproduce, fetch it and
[Markdown.pl 1.0.2b7](https://daringfireball.net/projects/downloads/Markdown_1.0.2b7.tbz)
into scratch:

    curl -sSfLO https://daringfireball.net/projects/downloads/MarkdownTest_1.0.zip
    unzip MarkdownTest_1.0.zip && cd MarkdownTest_1.0
    perl MarkdownTest.pl --script /path/to/mausmark --testdir Tests

`MarkdownTest.pl` compares bytes after trimming trailing whitespace
only; `--tidy` needs HTML Tidy. Its exact score mostly measures HTML
layout (mausmark indents `<li>` and separates blocks with blank lines),
so we also compared after collapsing whitespace between tags.

| Comparison                      | mausmark  | Markdown.pl 1.0.2b7 |
| ------------------------------- | --------- | ------------------- |
| `MarkdownTest.pl`, exact        | 6/19      | 14/19               |
| whitespace between tags ignored | **16/19** | 19/19               |

Matching after normalization: Auto links, Blockquotes with code blocks,
Hard-wrapped paragraphs with list-like lines, Horizontal rules, Inline
HTML (Advanced), Inline HTML (Simple), Inline HTML comments, Links
inline style, Literal quotes in titles, Markdown Documentation - Basics,
Markdown Documentation - Syntax, Nested blockquotes, Ordered and
unordered lists, Strong and em together, Tabs, Tidyness. The remaining
three are listed below. Every behaviour in them was rechecked with
minimal probes against Markdown.pl.

#### Deliberate differences

-   **HTML blocks close like a fence** (decided 2026-12-24). HTML blocks
    are a legacy affordance, so the parser does not look inside them. A
    block ends at the first line that starts with its closing tag,
    indented no more than the opening tag. Markdown.pl counts nested
    tags instead. The results differ when nested tags of one name share
    a level, where the first closer ends the block, and when the closer
    is deeper than its opener. That block counts as unclosed: it runs to
    a later closer at the right level, or else ends at the first blank
    line.
-   *Links, reference style*: Markdown.pl joins `[text]` and `[label]`
    across a line break (decided 2026-12-24). It first checks that the
    label is defined. Our parser cannot, so joining would turn
    `[defined]` / `[undefined]`, which links correctly today, into plain
    text unless every renderer had a fallback. About 68,000 local
    Markdown files contain no such split.

#### Not a defect

-   *Amps and angle encoding* and *Backslash escapes*: `6 > 5.` renders
    as `6 &gt; 5.`, where the expected files have a bare `>`. Equivalent
    HTML; mausmark always encodes `>` in text.

### Parser review: links and reference definitions

-   [ ] **CommonMark: indented line after a definition.** `[x]: /u`
    followed by a line indented with a tab or four spaces gives a code
    block. cmark gives a paragraph: the line continues the paragraph the
    definition was read from.

### Open dialect decisions

-   [x] **Default-dialect paragraph interruption versus
    Markdown.pl 1.0.2b7** (decided 2026-12-24). Headings, rules and
    setext underlines interrupt a paragraph. Lists do not, unless they
    nest in another list. Both follow Markdown.pl. The remaining
    differences are kept; the list-item ones look like Markdown.pl bugs:

    | Input                                               | Markdown.pl                                                   | mausmark                                                         |
    | --------------------------------------------------- | ------------------------------------------------------------- | ---------------------------------------------------------------- |
    | `a` / `[x]: /u` at root                             | definition stripped, even mid-paragraph                       | paragraph text                                                   |
    | `> a` / `> [x]: /u`                                 | paragraph text (definitions are stripped from root text only) | definition                                                       |
    | `- a` / `  ***`                                     | list ends, rule after it                                      | rule inside the item                                             |
    | `- a` / `  # h`                                     | item text                                                     | heading inside the item                                          |

### Web demo renderer

`web/renderer.js` is the demo's own renderer, not the shipped API. Bring
it to parity when the demo work starts (found in the 2026-11 review):

-   [ ] Output differs from the C renderer: no `<ol start>`, no
    `language-x` class, no percent-encoding of destinations, lenient
    entity decoding (`&copy x` shows ©), backslash escapes stripped from
    unresolved full labels in every dialect, and a `dialect` argument
    that is accepted but ignored.
-   [ ] CUSTOM blocks may get the wrong final newline; probably fixed by
    the CRLF work, unverified in a browser.
-   [ ] Robustness: arena-size arithmetic wraps above ~16 MiB of input,
    a failed `memory.grow` is not caught, and the next `parse()`
    silently invalidates the previously returned document.
-   [ ] Payload/aux decoding is hand-copied from `parser.h`; generate it
    with the codegen like `npm/src/core.ts` will be.

### App syntax behind parser flags

-   [ ] **iA Writer Content Blocks.** Try a renderer convention for a
    standalone paragraph containing a path and optional caption, e.g.
    `/images/a_b_c.jpg "Caption"`. Use the raw `blockRange()` source
    because inline parsing can turn underscores into emphasis.
    See the [original spec](https://github.com/iainc/Markdown/blob/baf805fed1/README.md)
    and [current iA Markdown spec](https://iainc.github.io/Markdown/#content-blocks).
    If a project needs consecutive blocks without blank lines, paragraph
    interruption or block metadata, evaluate an opt-in `CONTENT_BLOCK`
    node exposing destination, title and metadata. The host resolves
    paths, reads files and embeds their contents.

-   **Wikilinks, math, highlight and strikethrough.**
    Design notes from 2026-12-23. Goal: adoption in existing
    environments (Obsidian, iA Writer, math-heavy sites). A renderer
    should use the node it gets, never guess where to rescan or reparse.

    **What goes in the parser.** The renderer owns anything decided by a
    constant-time check on a node: type, level, first bytes. Anything
    that needs searching inside text or pairing markers across nodes
    belongs in the parser, behind a flag. A renderer-only prototype over
    the current CommonMark tree matched Obsidian on 51 of 61 probe cases,
    but was rejected: it rescans every text node, and each adopter would
    have to repeat the pairing and escape rules.

    | Syntax                                | Owner       | Node                                                                                   |
    | ------------------------------------- | ----------- | -------------------------------------------------------------------------------------- |
    | `[[wiki]]`, `![[embed]]`              | parser flag | raw interior slice, target field, parsed display text as children; `level` marks embed |
    | `$math$`, `$$math$$`                  | parser flag | exact raw interior, no parsing inside; `level` marks inline or display                 |
    | `==mark==`                            | parser flag | container with parsed children                                                         |
    | `~~strike~~`                          | parser flag | container with parsed children; single tilde behaviour pending the probe              |
    | `//` lines, `[!note]` callouts        | renderer    | none; check the first bytes or the link label                                          |
    | `%%comment%%`                         | deferred    | Obsidian only; its block form spans blank lines and needs block parsing                |

    **API.** One named `MM_PARSE_*` flag per syntax, in both dialects, so
    `mm_parse` and `mm_parse_dom` keep their signatures. No caller-supplied
    delimiters. New node kinds need an ABI bump and support in the HTML
    renderer, formatter, AST dump, JS, bridge and benchmark adapters.
    `fmt-check` reparses formatted output as Markdown with the other
    flags preserved.

    **Shared rules.** A backslash escapes the opener; `\$` and `\=` must
    work in the default dialect too when their flag is on. Wikilinks and
    math win over emphasis and links; against code spans the leftmost
    opener wins. Table cells still split at every unescaped `|`.

    *   **Wikilinks.** End at the first `]]`, on one line, not empty.
        Obsidian shows the alias raw and iA Writer parses it, so the node
        carries both. The parser splits target from display text at the
        first `|`, or at `\|` in a table cell. Suffix letters
        (`[[link]]s`) stay in the following text. With the flag on,
        `array[[0]]` becomes a wikilink and `[[foo]]` stops being a
        bracketed reference link.
    *   **Math.** No space or tab just inside either single `$`, no
        digit right after the closer. `x$a$` and `$n$th` are math;
        `$5 and $10` is text; `$HOME/$PATH` becomes math, as in Obsidian.
        `\$` does not close. Keep `\|` intact in table cells: both apps
        pass it to the math engine.
    *   **Highlight.** Another delimiter in the emphasis resolver, not a
        run. No whitespace just inside the markers; may cross a soft
        break; `==*one== two*` highlights `*one`; `*one ==two* three==`
        is only emphasis. `a==b and c==d` becomes a highlight, as in both
        apps.

    **Evidence (2026-12-22).** A 61-case probe exported to PDF from both
    apps (`.research/opaque-runs-probe*`, local and uncommitted), plus
    edge cases in comrak 1.4.0, pulldown-cmark 0.13.6 and md4c:

    | Case                         | Obsidian  | iA Writer | Chosen                       |
    | ---------------------------- | --------- | --------- | ---------------------------- |
    | `[[Note\|one *two*]]`        | raw alias | parsed    | both views                   |
    | line break inside `[[ ]]`    | text      | wikilink  | text                         |
    | `[[1, 2], [3, 4]]`           | wikilink  | wikilink  | wikilink                     |
    | `x$a$`, `$a$x`               | math      | text      | math                         |
    | `$ a$`, `$a $`               | text      | math      | text                         |
    | `$a$5`                       | text      | text      | text                         |
    | 14 highlight cases           | same      | same      | same                         |
    | unescaped pipe in a cell     | splits    | splits    | splits                       |
    | `*one [[two* three]]`        | emphasis  | emphasis  | wikilink, as all 3 parsers   |
    | `*one $a* b$`                | emphasis  | emphasis  | math, so `*for $a*b$ we*` works |

    With the flags off, markup can pair across formulas:
    `$A^*$ and $B^*$` becomes emphasis. freeCodeCamp has none of these in
    4,329 CommonMark matches, but its authors may have avoided math that
    breaks. In the default dialect `[[a]] [[b]]` fuses into one reference
    link.

    **Cost gate.** With the flags off, no measurable slowdown on the
    article row or in the win counts; that is the condition for landing
    any of this. `[` is already in the special-byte scan. `$` and `=` are
    not, and need a second set of SIMD tables chosen by flag. Bound the
    search for unclosed openers so it stays linear.

    **Releases:** wikilinks and math in 0.9.0. Parser fixes in 0.9.2.
    Highlight and strikethrough in 0.9.3. See [opt-in syntax](DEVELOPING.md#opt-in-syntax).

    **Empty wikilinks:** `[[|x]]` stays text. `[[Note|]]` keeps its
    target and has no display children; consumers can use the target.

    **Follow-up, December 25:** Obsidian 1.15.1 and iA Writer 8.3.1
    both recognise `$` across soft breaks, even immediately inside a
    delimiter. Both recognise multiline `$$` formulas. Mausmark follows
    Obsidian in preserving blank lines and list markers inside closed
    blocks, and iA Writer in treating an unclosed block opener as text.
    This keeps an unfinished formula from consuming the rest of the
    document. Both apps support `~~strike~~`; only iA Writer treated
    `H~2~O` as subscript.

    **Other renderer work for these apps**, using the existing tree:

    *   Callouts: `[!note]-` at the start of a blockquote is a link
        labelled `!note` followed by the fold marker. `[%customer]` gives
        a `%customer` label for metadata lookup.
    *   Index first, render second: headings for `{{TOC}}` and
        `# Title [id]`; citations from `[p. 23][#Doe]`; footnotes from
        both `REF_DEF` nodes (`[^1]: Note`) and paragraphs starting with
        a labelled link and colon (`[^1]: A *long* note.`).
    *   In the default dialect `- [x] [link](url)` becomes one link
        labelled `link` with text `x`, then literal `(url)`.
    *   Needs source context: iA Writer colspan (`| merged ||` and
        `| merged | |` give the same tree) and front matter.
    *   Not yet examined: tags, trailing `^id`, `+++`, and file paths in
        standalone paragraphs.

### Performance research

-   [ ] **Native x86-64 SIMD.** Native x86 builds use the scalar scan;
    only ARM64 and WASM have SIMD paths. Forcing the scalar code on an
    M3 Pro (2027-01-01) made parsing 1.8–2.3× slower on README,
    DEVELOPING and ROADMAP and 5.6× slower on Moby-Dick. The scan took
    48–61% and 90% of parse time. x86 ratios are unmeasured. This would
    help the Linux and Intel Mac CLI and the Quick Look bridge; npm
    users already get WASM SIMD. Start with one SSE2 version of
    `scan_word`, `find_any4` and the HTML escape scan, without runtime
    dispatch. Compare its masks with the scalar ones for all byte values
    and at block and tail boundaries. No local x86 machine: time scalar
    and SSE2 builds alternately in one manual job on GitHub's x86-64
    runners, and merge only a clear win.

-   [ ] **String input with `encodeInto`.** `parse()` in
    `npm/src/core.ts` encodes to a JS array, then copies it into WASM
    memory. Try encoding straight into WASM memory and copying out the
    source the document keeps. In a quick check (2027-01-01) this changed
    encode plus parse time by −3% to +1% in Node and −1% to −6% in Bun;
    Moby-Dick in Node was the 1% loss. Reserving three bytes per UTF-16
    unit raises peak WASM memory, so measure that too. Confirm with
    paired runs through the public API before adopting.

-   [ ] **Inline code-span performance in Markdown and CommonMark.**
    Profile recognition and shared resolution/node emission separately.
    Check output preservation and measure gains in both dialects,
    distinguishing core parser improvements from adapter-only
    improvements. The stream conversion is done (2026-12-16): every
    Mausmark code span holds one text chunk, which the benchmark adapter
    had joined into scratch and copied twice; writing it from the source
    slice took 7.2% off tldr’s stream batch. The parser side is not yet
    profiled.

-   [ ] **Small-document parsing: `resolve_segs`.** In tldr’s stream
    batch, `resolve_segs` is about a fifth of the time and parsing about
    half (2026-12-16 profile, `sample` with `atos -i`). Mausmark
    spent 15% less time parsing tldr than Ferromark but 9% more time
    converting it (4.24 vs 4.96 ms and 2.50 vs 2.29 ms per batch in
    the December 17 run at `fabc02e`). Conversion is the per-node walk and
    about 340,000 small record writes, with no waste found. Profile
    `resolve_segs` on small documents before changing it.

-   [ ] **Benchmark: per-document timers in native diagnostics.** The
    own-AST diagnostics time each document separately, about 40 ns of
    clock reads per document: roughly 5% of a tldr pass for the fastest
    engines. MD4C’s event diagnostic also times each document, while
    pulldown-cmark times the batch. Timing whole batches needs a policy for
    each engine’s AST teardown, which the per-document timers keep
    outside the measurement.

-   [x] **Benchmark: remeasure the December 5 corpora.** Repeated all
    five extended workloads with seven parsers and nine rounds at
    `fabc02e`. [Stream and HTML results](benchmark/README.md#native-results-pro-git-bible-and-moby-dick).

### Evidence and retained decisions

-   [Contributor guide](DEVELOPING.md): build instructions and design
    decisions.
-   [Release notes](RELEASE-NOTES.md): delivered changes and migration
    notes.
-   [Benchmark notes](benchmark/README.md): measurement methods and
    commands.
-   [Markdown syntax coverage](test/markdown-syntax.md): existing cases
    and the limits of their compatibility claims.

Deferred proposals—including region reparsing, additional syntax, and
extra shipping artifacts—should return when a real integration gives
them a concrete purpose. Preserve useful evidence; do not turn every
experimental possibility into a roadmap commitment.

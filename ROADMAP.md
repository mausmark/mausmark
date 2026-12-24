# Roadmap: Mausmark in real projects

Working direction, not release commitments.

## Direction

Try Mausmark in various real-world use cases. Take a large, established
project, inventory its Markdown tools, and attempt to replace them with
Mausmark. Discover the pain points and what we would need to build to
make the replacement close to drop-in.

Architecture and compliance are broadly settled. They are the baseline
for this work, rather than the next major workstreams. New integrations
may expose specific defects or missing contracts; address those with
concrete evidence rather than reopening the overall design.

The main question is now: what breaks, takes too much glue, or becomes
burdensome when a real project adopts Mausmark?

## Current baseline

-   The v0.6 package includes an AST-only WASM parser, JS/TS bindings, a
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

## 1. Use migrations to drive development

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

### Inventory the existing pipeline

-   Identify every Markdown-related tool and its role: parsing,
    rendering, formatting, linting, transformations, and build
    integration.
-   Record dialects, extensions, custom syntax, configuration, and the
    contracts between tools. Include source positions and diagnostics
    where downstream consumers depend on them.
-   Establish reproducible baseline output, checks, timings, and
    fixtures.

### Attempt replacement end to end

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

### Verify the result

Compare rendered output and extracted data, formatter changes,
diagnostics, integration effort, and performance at the project's actual
boundaries. Prefer exact comparisons where appropriate; record every
accepted output difference and its reason. Preserve meaningful
whitespace and syntax.

**Done when:** the pilot has a reproducible replacement, or a precise
account of its blockers, with measured results and a prioritized list of
what would make adoption closer to drop-in. A useful negative result is
also an outcome.

## 2. Extend tables when use cases justify it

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

-   [ ] A table cannot interrupt a paragraph: `para` / `| a |` / `| - |`
    stays one paragraph. GFM (cmark-gfm) is believed to take the
    paragraph's last line as the header; confirm before deciding.

## 3. Explore formatting and linting through real workflows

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

## 4. Package and explain what the experiments establish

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

-   Publish usable capabilities with entry-point documentation,
    examples, support scope, and release notes. Make source publication
    a bounded task with explicit remaining blockers.

-   Keep fresh-checkout builds and correctness gates reproducible.
    Extend platform coverage when choosing supported integration
    targets.

-   Document subsequent migrations in the same spirit, including failed
    approaches and the amount of custom glue required.

-   Revisit positioning and artifact choices as use cases provide
    evidence. A CLI or application should follow a demonstrated
    workflow.

## Next steps

1.  Review the freeCodeCamp findings for concrete formatter and linter
    opportunities and unresolved integration pain points.
2.  Select the next established project and inventory its Markdown
    tools.
3.  Validate the table subset against real examples from the selected
    corpus and prioritize any demonstrated gaps.
4.  Attempt the migration and prioritize implementation from its
    findings.

## Default dialect versus Gruber's MarkdownTest 1.0

Gruber's official test suite, `MarkdownTest_1.0.zip` (19 input/expected
pairs plus `MarkdownTest.pl`), run 2026-12-05/09 against `./mausmark` in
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
| `MarkdownTest.pl`, exact        | 4/19      | 14/19               |
| whitespace between tags ignored | **12/19** | 19/19               |

Matching after normalization: Auto links, Blockquotes with code blocks,
Horizontal rules, Inline HTML (Advanced), Inline HTML comments, Links
inline style, Markdown Documentation - Basics, Markdown Documentation -
Syntax, Nested blockquotes, Ordered and unordered lists, Strong and em
together, Tabs, Tidyness. The remaining seven are listed below. Every
behaviour in them was rechecked with minimal probes against Markdown.pl.

### Gaps (no recorded decision; fix toward Markdown.pl)

-   [ ] **Quotes inside link titles.** (*Literal quotes in titles*)
    Markdown.pl's title ends at the last matching quote before `)`, or
    before the end of the line in a definition. Mausmark rejects the
    whole construct, so the link or definition stays literal text:

    | Input                                 | Markdown.pl           | mausmark                                     |
    | ------------------------------------- | --------------------- | -------------------------------------------- |
    | `[a](/u "x "y" z")`                   | link, title `x "y" z` | literal `[a](...)`                           |
    | `[a](/u 'x 'y' z')`                   | link, title `x 'y' z` | literal                                      |
    | `[a](/u "x "y" z" )`                  | link, title `x "y" z` | literal                                      |
    | `[a][]` / blank / `[a]: /u "x "y" z"` | link with that title  | `[a][]` text, definition becomes a paragraph |

    Inline links and definitions both need the fix. Escape `"` as
    `&quot;` in the attribute, as Markdown.pl does. Check whether
    CommonMark output changes; CommonMark has its own title grammar and
    should not change.

-   [ ] **Reference link with a line break between text and label.**
    (*Links, reference style*) Markdown.pl allows optional whitespace,
    including one newline, between `]` and `[`. Mausmark only accepts
    spaces:

    | Input                             | Markdown.pl       | mausmark                                                               |
    | --------------------------------- | ----------------- | ---------------------------------------------------------------------- |
    | `Foo [bar]` / `[1].` + `[1]: /u`  | `Foo <a>bar</a>.` | `Foo [bar]` then `<a>1</a>.` (the label alone becomes a shortcut link) |
    | `Foo [bar]` / `[].` + `[bar]: /u` | `Foo <a>bar</a>.` | `<a>bar</a>` then literal `[].`                                        |
    | `Foo [bar] [1].`                  | link              | link (already matches)                                                 |

    The fix spans the soft break between lines, so it must work with
    per-line text nodes and keep source slices valid.

-   [ ] **Nested same-name HTML block tags.** (*Inline HTML (Simple)*)
    Markdown.pl 1.0.2b7 extracts block HTML with `Text::Balanced`,
    counting nested `<div>`s, so the block ends at the balancing close
    tag. In the Markdown dialect, mausmark ends a named block at the
    first line that starts (after whitespace) with the close tag, with
    no nesting count (`line_has_close_tag` in `src/parser.c`). The
    remaining closers fall out of the block:

    | Input                                                             | Markdown.pl    | mausmark                                                                   |
    | ----------------------------------------------------------------- | -------------- | -------------------------------------------------------------------------- |
    | `<div>` / `<div>` / `<div>` / `foo` / `</div>` ×3, unindented     | one HTML block | three HTML blocks; output looks right only because raw HTML passes through |
    | same with closers indented by tabs or 4 spaces (the suite's case) | one HTML block | the leftover indented `</div>` becomes `<pre><code>&lt;/div&gt;`           |
    | two levels deep, any indent                                       | one block      | looks right, but the tree is still split                                   |

    Fix: count opens and closes of the opening tag's name while
    scanning, and keep the `CloseSeek` cache correct when a seek can no
    longer stop at the first close tag. The AST must have one
    `HTML_BLOCK` per balanced region. CommonMark's type-6 rule (ends at
    a blank line) is unaffected.

### Conflicts with existing decisions (revisit with this evidence)

-   [ ] **A bullet or `1.` interrupts a root paragraph.** (*Hard-wrapped
    paragraphs with list-like lines*) Markdown.pl never lets a list
    interrupt a root paragraph. Mausmark lets `-`, `+`, `*` and `1.`
    interrupt, but not `2.`. The test was written to check exactly this
    (`Here's one with a bullet.` / `* criminey.`). This is deliberate
    and pinned by `para_interrupt_markdown` (`test/test.c`). The table
    in the interruption decision below only covers `2.`, so its rows
    were added there. Decide it together with that item.

-   [ ] **`\>` keeps the backslash.** (*Backslash escapes*) This is a
    recorded divergence (`test/markdown-syntax.md`, "Non-escape-set
    punctuation"), because the syntax page's list of escapable
    characters leaves out `>`. Gruber's own suite expects
    `Greater-than: \>` to render `Greater-than: >`, and
    Markdown.pl 1.0.2b7 does that. That is evidence the page's list is
    incomplete rather than authoritative. `\<` keeps its backslash in
    both (`\&lt;`); inside code spans and blocks both keep `\>`. Decide
    whether to adopt `>` into the escape set and update the exception
    note either way.

### Not a defect

-   *Amps and angle encoding*: `6 > 5.` renders as `6 &gt; 5.`, where
    the expected file has a bare `>`. Equivalent HTML; mausmark always
    encodes `>` in text.

## Parser review: links and reference definitions

-   [ ] **Markdown: preserve an existing title.** After
    `[x]: /u "first"`, a line containing `"second"` replaces the title
    and disappears from the document. Only probe a continuation for an
    untitled definition, distinguishing an empty title from an absent
    one.
-   [ ] **Markdown: discard failed title probes.** After `[x]: /u`,
    `"Hello" she said.` stays prose but also sets the title to `Hello`.
    Commit the title only after `parse_title_line` accepts the whole
    line.
-   [ ] **CommonMark: enforce destination and title boundaries.** Reject
    `[x](foo(a b))`, `[x](<a<b>)` and `[x](<u>"title")` as inline links.
    Check the same destination rules in definitions, e.g.
    `[x]: /a(b c)`.
-   [ ] **CommonMark: retry shortcuts after malformed labels.** Given
    `[x]: /u` and a blank line, `[x][unfinished` should resolve `[x]`
    and leave `[unfinished` as text. Also cover `[x][y[z]]`.
-   [ ] **CommonMark: count label characters, not UTF-8 bytes.** A
    definition with 500 `é` characters is rejected. Test the 999/1,000
    code point boundary for definitions and reference uses.

-   [ ] **CommonMark: indented line after a definition.** `[x]: /u`
    followed by a line indented with a tab or four spaces gives a code
    block. cmark gives a paragraph: the line continues the paragraph the
    definition was read from.
-   [ ] **Markdown: blanks before an inline destination.** Markdown.pl
    accepts spaces and tabs after `(`, so `[x]( /u)` is a link. Mausmark
    leaves it as text in the default dialect.

## Open dialect decisions

-   [ ] **Default-dialect paragraph interruption versus
    Markdown.pl 1.0.2b7.** Measured 2026-11-27. Markdown.pl treats root
    paragraphs and blockquote paragraphs alike; mausmark does not, and
    each side matches Markdown.pl in different places:

    | Input                                               | Markdown.pl                                                   | mausmark                                                         |
    | --------------------------------------------------- | ------------------------------------------------------------- | ---------------------------------------------------------------- |
    | `a` / `***`, `a` / `# h`, `a` / `b` / `===` at root | paragraph, then rule / heading                                | one paragraph                                                    |
    | same inside `>`                                     | paragraph, then rule / heading                                | matches Markdown.pl                                              |
    | `a` / `2. b` at root                                | one paragraph                                                 | matches Markdown.pl                                              |
    | `a` / `- b`, `+ b`, `* b`, `1. b` at root           | one paragraph                                                 | paragraph, then list (MarkdownTest 1.0 fails on this; see above) |
    | `> a` / `> 2. b`                                    | one paragraph                                                 | paragraph, then list                                             |
    | `a` / `[x]: /u` at root                             | definition stripped, even mid-paragraph                       | paragraph text                                                   |
    | `> a` / `> [x]: /u`                                 | paragraph text (definitions are stripped from root text only) | definition                                                       |
    | `- a` / `  ***`                                     | list ends, rule after it                                      | rule inside the item                                             |
    | `- a` / `  # h`                                     | item text                                                     | heading inside the item                                          |

    The root-paragraph comment in `parse_doc` calls the root behaviour
    Markdown.pl's; it is not. Questions: (1) should root paragraphs
    yield to headings, rules and setext underlines as Markdown.pl's do
    (needs a corpus diff first, as it changes real output); (2) should a
    container paragraph stop starting lists on `2.` (a container fix
    toward Markdown.pl); (3) definitions: follow Markdown.pl (root only,
    mid-paragraph allowed) or keep the current rule. Markdown.pl's
    list-item results look like its own bugs, not intent. CommonMark
    already follows cmark here.

## Web demo renderer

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
    with the codegen like `js/core.ts` will be.

## Future research

-   [ ] **App syntax behind parser flags: wikilinks, math, highlight.**
    Design settled 2026-12-23, nothing built. Goal: adoption in existing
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
    | `//` lines, `[!note]` callouts        | renderer    | none; check the first bytes or the link label                                          |
    | `%%comment%%`                         | deferred    | Obsidian only; its block form spans blank lines and needs block parsing                |

    **API.** One named `MM_PARSE_*` flag per syntax, in both dialects, so
    `mm_parse` and `mm_parse_dom` keep their signatures. No caller-supplied
    delimiters. New node kinds need an ABI bump and support in the HTML
    renderer, formatter, AST dump, JS, bridge and benchmark adapters.
    `fmt-check` must reparse with the same flags.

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
    *   **Math.** Pandoc's rule: no whitespace just inside either `$`, no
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

    The current tree loses math when markup pairs across formulas:
    `$A^*$ and $B^*$` becomes emphasis. freeCodeCamp has none of these in
    4,329 CommonMark matches, but its authors may have avoided math that
    breaks. In the default dialect `[[a]] [[b]]` fuses into one reference
    link.

    **Cost gate.** With the flags off, no measurable slowdown on the
    article row or in the win counts; that is the condition for landing
    any of this. `[` is already in the special-byte scan. `$` and `=` are
    not, and need a second set of SIMD tables chosen by flag. Bound the
    search for unclosed openers so it stays linear.

    **Order:** wikilinks (proves the flag, node kind and ABI bump), then
    math, then highlight. When starting, reword the "only symbols
    Markdown defines as special" rule in [DEVELOPING.md](DEVELOPING.md):
    it governs the dialects, and named compatibility flags may go beyond
    it.

    **Still open:**

    *   Math across a soft break: all three parsers allow it; the probe
        case was invalid (its `+` line started a list), so the apps are
        untested.
    *   Multi-line `$$` blocks: a line starting with `- ` becomes a list
        today. Decide between inline display math only and a block
        construct; probe the apps first, including a blank line inside.
    *   Empty target or alias (`[[|x]]`, `[[Note|]]`): the apps differ.
    *   `~~strike~~`: probably the same mechanism as highlight; not
        probed.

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
    the December 17 run at `7d5ae52`). Conversion is the per-node walk and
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
    `7d5ae52`. [Stream and HTML results](benchmark/README.md#native-results-pro-git-bible-and-moby-dick).

## Evidence and retained decisions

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

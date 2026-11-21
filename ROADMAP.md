# Roadmap: Mausmark in real projects

Updated 2026-10-22. Working direction, not release commitments.

## Direction

Try Mausmark in various real-world use cases. Take a large, established
project, inventory its Markdown tools, and attempt to replace them with
Mausmark. Discover the pain points and what we would need to build to make
the replacement close to drop-in.

Architecture and compliance are broadly settled. They are the baseline
for this work, rather than the next major workstreams. New integrations
may expose specific defects or missing contracts; address those with
concrete evidence rather than reopening the overall design.

The main question is now: what breaks, takes too much glue, or becomes
burdensome when a real project adopts Mausmark?

## Current baseline

-   The repository is at 0.4.0: an AST-only WASM package, JS/TS bindings,
    a reference-label helper, and a DOM renderer example. Native HTML
    conversion and formatting exist through `build.sh cli`.
-   Preserve the freestanding core, explicit memory ownership, unity
    build, and document tree usable by independent consumers. Prefer
    renderers and small adapters over a general plugin framework.
-   Original Markdown leads; Markdown.pl **1.0.2b7** remains the
    compatibility target for that dialect. Maintain CommonMark support
    and record intentional differences without claiming universal parity.
-   Implement behavior in Mausmark's own style; do not import Markdown
    implementations or derived production tables. Generated Unicode and
    HTML standards data have their own pinned sources and checks.
-   The freeCodeCamp experiment demonstrated replacement of a substantial
    pipeline: 16,718 challenge files produced identical data, and the
    measured English build went from 27.2 s to 3.2 s. These are experiment
    results, not a claim of upstream adoption.
-   Both dialects support header-and-divider pipe tables through
    parsing, native HTML rendering, and Markdown formatting. Formatting and
    linting remain promising follow-ups from the freeCodeCamp investigation.

These are recorded project facts and results, not a fresh validation run.

## 1. Use migrations to drive development

Choose one established project for the next attempt; the target is still
open. Start with its actual repository and build, rather than a synthetic
feature checklist. Over successive attempts, explore different uses of
Markdown, including documentation builds and editor-style applications.

-   [ ] **Adoption-driven development: MostlyText.** Investigate replacing
    its Markdown highlighting parser with Mausmark
    ([issue #18](https://github.com/Joncallim/mostlytext/issues/18)).
    Benchmark their exact fixtures, audit syntax compatibility and
    highlighting ranges, and prototype a native Swift/Neon adapter.
    Use measured integration gaps to prioritize Mausmark development;
    validate whole-editor latency, not just parser speed.

-   [ ] **Adoption-driven development: Foam.** Explore a JS/WASM
    `ResourceParser` adapter for note metadata extraction, informed by
    [issue #1689](https://github.com/foambubble/foam/issues/1689).
    Compare against Foam's existing journal and unbroken-outline benchmarks,
    including 16k- and 72k-line outlines. Verify complete resources and source
    ranges against its parser tests; inventory gaps in wikilinks, embeds,
    YAML frontmatter, tasks, tables, tags, footnotes, block anchors, and
    remark plugin compatibility. Let measured adoption gaps drive reusable
    Mausmark capabilities, especially syntax spans and UTF-16 position
    mapping. Measure adapter-inclusive startup and edit responsiveness.
    Distinguish the remaining parser opportunity from the preview,
    workspace-filtering, and Orphans-panel fixes already reported upstream.

### Inventory the existing pipeline

-   Identify every Markdown-related tool and its role: parsing, rendering,
    formatting, linting, transformations, and build integration.
-   Record dialects, extensions, custom syntax, configuration, and the
    contracts between tools. Include source positions and diagnostics
    where downstream consumers depend on them.
-   Establish reproducible baseline output, checks, timings, and fixtures.

### Attempt replacement end to end

-   Replace the tools incrementally, aiming to cover the whole Markdown
    pipeline. Record what works directly, needs an adapter, needs custom
    consumer code, or cannot yet preserve behavior.
-   Keep a concrete pain-point ledger: failing example, incumbent behavior,
    impact on the project, workaround, and proposed reusable capability.
-   Investigate host friction as it appears: initialization, module and
    bundler support, WASM loading, workers, memory lifetime, and platform
    requirements.
-   Distinguish project-specific glue from functionality that belongs in
    Mausmark. Validate broader needs through further integrations.

### Verify the result

Compare rendered output and extracted data, formatter changes, diagnostics,
integration effort, and performance at the project's actual boundaries.
Prefer exact comparisons where appropriate; record every accepted output
difference and its reason. Preserve meaningful whitespace and syntax.

**Done when:** the pilot has a reproducible replacement, or a precise
account of its blockers, with measured results and a prioritized list of
what would make adoption closer to drop-in. A useful negative result is
also an outcome.

## 2. Extend tables when use cases justify it

The initial pipe-table subset supports a header and matching GFM-style
divider, alignment, inline content, escaped pipes, and Markdown round trips
in both dialects, with `--no-table` to disable recognition. Body rows require a
structural pipe. HTML rendering pads missing cells and ignores excess
cells, while the tree and formatter retain excess source cells.

Pipe tables occur in both GFM and MultiMarkdown, with different feature
sets. Do not treat the initial subset as full support for either dialect.
Consider multiline cells, merged cells, captions, alternative authoring
syntax, and richer consumer examples only with an explicit use case.

## 3. Explore formatting and linting through real workflows

Use the freeCodeCamp findings and subsequent migrations to establish
which capabilities are worth providing.

-   **Formatter:** compare the existing formatter with a project's
    current tool. Identify missing syntax, unwanted source churn,
    configuration expectations, and meaning-preservation requirements.
-   **Linter:** identify useful checks enabled by the tree and source
    information. Determine which existing checks can be replaced and
    which require project-specific knowledge or richer source positions.
-   **Integration:** establish how projects invoke these capabilities—in
    a build, editor, CI check, or command line—and what output and failure
    conventions make replacement straightforward.

Standalone products, new configuration systems, and broad rule catalogs
are not assumed outcomes. Let concrete replacement needs determine the
interface and scope.

**Done when:** a real workflow demonstrates the value and exposes a
bounded implementation scope, or the candidate is deferred with a reason.

## 4. Package and explain what the experiments establish

-   [ ] **Inkdrop parser benchmark contribution.** Explore inclusion in
    [markdown-parser-benchmark](https://github.com/inkdropapp/markdown-parser-benchmark).
    Start with its CommonMark groups and a validated Mausmark-to-MDAST
    adapter, including decoded text, reference semantics, and source
    positions. Measure public string-to-document parsing separately from
    materialized MDAST plus serialization; include adapter costs in comparable
    results. Verify Node and Electron integration, WASM asset loading,
    initialization cost, and bundle size. Defer GFM comparisons until the
    required syntax is supported. Treat upstream inclusion as subject to
    maintainer interest in this Inkdrop-specific experiment. Gap
    inventory: [what is missing for MDAST](docs/mdast-gaps.md).

-   Publish usable capabilities with entry-point documentation, examples,
    support scope, and release notes. Make source publication a bounded
    task with explicit remaining blockers.
-   Keep fresh-checkout builds and correctness gates reproducible. Extend
    platform coverage when choosing supported integration targets.
-   Preserve the freeCodeCamp experiment as a substantial case study:
    pipeline, replacement, equal-output checks, measurements, limitations,
    and reproducible evidence. Check upstream status before making public
    claims about adoption or endorsement.
-   Document subsequent migrations in the same spirit, including failed
    approaches and the amount of custom glue required.
-   Revisit positioning and artifact choices as use cases provide
    evidence. A CLI or application should follow a demonstrated workflow.

## Next steps

1.  Review the freeCodeCamp findings for concrete formatter and linter
    opportunities and unresolved integration pain points.
2.  Select the next established project and inventory its Markdown tools.
3.  Validate the table subset against real examples from the selected
    corpus and prioritize any demonstrated gaps.
4.  Attempt the migration and prioritize implementation from its findings.

## Future research

-   [ ] **Inline code-span performance in Markdown and CommonMark.**
    Profile recognition, shared resolution/node emission, and stream
    conversion separately. Follow up on the tldr backtick-ablation result
    in [the size investigation](benchmark/size-investigation-results.md).
    The ablation changes semantics; it identifies a research target, not
    an achievable speedup. Check output preservation and measure gains in
    both dialects, distinguishing core parser improvements from adapter-only
    improvements.

## Evidence and retained decisions

-   [Contributor guide](DEVELOPING.md) and
    [development notes](docs/development-notes.md): build instructions,
    design rationale, completed reviews, and historical experiments.
-   [Release notes](RELEASE-NOTES.md): changes delivered in 0.4.0.
-   [Benchmark notes](benchmark/README.md): measurement methods and
    experimental evidence. The block-planner experiment was concluded on
    2026-10-19 and is not pursued as a successor to `parse_doc`; retain the
    branch and ledger as evidence.
-   [freeCodeCamp experiment](docs/freecodecamp-experiment.md) and
    [post outline](docs/freecodecamp-post-outline.md): starting material
    for follow-up work and publication.
-   [Markdown syntax coverage](test/markdown-syntax.md): existing cases
    and the limits of their compatibility claims.

Deferred proposals—including block line ranges, region reparsing,
additional syntax, and extra shipping artifacts—should return when a
real integration gives them a concrete purpose. Preserve useful evidence;
do not turn every experimental possibility into a roadmap commitment.

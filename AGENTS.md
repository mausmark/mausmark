# opencode Agent Instructions

## Project: Markdown Parser in C (no stdlib)

### Test
```bash
./build.sh test     # build core + test harness, run markdown_test (default)
```

### Benchmark
```bash
./build.sh bench [input-file]   # build core + bench harness, run markdown_bench
```
Defaults to `test/cases/syntax.text`. Times parse+render and reports throughput
plus the ratio against a libc-memcpy baseline of the same (cache-resident) input.
Monotonic clock; iteration counts calibrated to ~250 ms per rep (calibration =
warmup); median of 5 reps with min..max spread, ratio from medians. Run-to-run
spread is ~2% for parse, more for memcpy (core/frequency migration).
Target: <10x memcpy (see Key Constraints). Informational — always exits 0.
Numbers from sanitized builds are not comparable.

### CLI
```bash
./build.sh cli                       # build core + cli, produces ./mausmark
./mausmark [--full] [file]           # markdown from file arg or stdin -> HTML on stdout
```

### Strict Mode (Lint + Sanitize)
```bash
CC=clang SANITIZE=1 WERROR=1 ./build.sh test
CC=clang SANITIZE=1 WERROR=1 ./build.sh bench
```

---

### Key Constraints
- **No stdlib**: Do not use `malloc`, `printf`, `memcpy`, `strcpy`, etc.
- **String type**: `typedef struct { const char *data; int len; } String;`
- **Memory**: User provides arena buffer; bump-pointer only
- **AST**: Fully exposed for manipulation; supports custom extensions
- **Inline tags**: Unclosed tags implicitly close at block boundaries
- **Performance**: Target <10x memory copy speed

### File Structure
```
.
├── AGENTS.md      # This file
├── build.sh       # Build script
├── markdown.h     # Public API
├── markdown.c     # Core implementation
├── cli.c          # CLI: markdown (file/stdin) -> HTML stdout (`./build.sh cli` -> ./mausmark)
└── test/
    ├── test.h     # Test utilities
    ├── test.c     # Test runner
    ├── bench.c    # Benchmark harness (hosted consumer, links core.o)
    └── cases/      # Test markdown files
```

### Custom Extensions
- Curly braces `{}` are reserved for custom functionality
- AST is mutable - traverse and modify as needed
- Use `NODE_CUSTOM` for extension nodes

---

## Backlog

North-star: make the conformance checks (in `test/test.c`, informational) match the curated
goldens. Two fixtures: `syntax` (the spec) and `tahoe` (a real DF article). Items below drive
toward that.

### Goals / features
- **SmartyPants** (deferred by decision): curly quotes `“ ” ‘ ’`, em/en-dashes, ellipses.
  Now the sole syntax-fixture divergence (every remaining hunk). Decide later: emit in
  engine, or de-SmartyPants the goldens.
- **Footnotes** (`[1]` refs + `<div class="footnotes">`): non-core DF/Extra extension; tahoe
  uses them, rendered as `<sup>` links. Unsupported — dominant tahoe residual now.
- Shortcut reference links (`[text]` with a matching definition) — `[means]`-style refs in
  tahoe still left literal.
- **Whitespace granularity** (deferred strictness): trailing `\n` at document end, internal
  newlines inside `<ul>`/`<blockquote>`. Conformance compares under tag-boundary normalization,
  so this is informational.

Conformance workflow: `./build.sh test` writes normalized, one-token-per-line snapshots per
fixture to `/tmp/mm_<name>_{expected,actual}.txt`; inspect with e.g.
`git diff --no-index /tmp/mm_syntax_expected.txt /tmp/mm_syntax_actual.txt` (or `mm_tahoe_*`).

External reference points (informational, one-off measured 2026-06-18, M3 Pro — NOT goals):
- **Speed vs cmark 0.31.2** (same input, same harness): ~8–18x faster — syntax 8.2x, tahoe 7.9x,
  mobydick 17.6x. Caveat: cmark mallocs+frees its AST/output per call while our bench reuses one
  arena, so cmark's number includes allocation (the mobydick gap is partly allocator, not parsing).
- **CommonMark 0.31.2 spec**: ~45% pass (293/652) via `commonmark-spec` `spec_tests.py --program
  ./mausmark`. We target Markdown.pl 1.0.1, so this only shows distance. Divergence is concentrated,
  not uniform: block skeleton is largely CommonMark-shaped (indented code 92%, paragraphs 88%,
  thematic breaks 79%, block quotes 72%, ATX/setext 67%), while failures cluster in features we
  don't implement (fenced code 10% — not a Markdown.pl construct; a triple-backtick fence parses as
  an inline code span here) and areas CommonMark specs far more richly (links 30%, HTML blocks 30%,
  entities 29%,
  backslash escapes 23%, link ref defs 11%, emphasis flanking 52%).

Live-feed spot check (2026-06-11): ran `<permalink>.text` for the 6 full articles in
`daringfireball.net/feeds/articles` through `./mausmark` vs each entry's feed `<content>`
(tag-boundary normalized). None matched; divergences fall entirely into the known set —
SmartyPants (~⅓ of diffs), unresolved shortcut/reference links (`[text]` left literal,
dominant residual), inline-HTML mis-handling (bug #8 below), footnotes. No new syntax class
surfaced beyond bug #8. Caveat for anyone scripting this into a fixture: the DF `.text`
source is NOT the published body — it prepends a setext title + indented `By / URL / date`
byline block and appends a `★ Tagged: …` footer, neither of which appear in the page/feed
HTML; and some entries ship only a teaser stub (`…enjoy this article on its own webpage`)
in `<content>`, not the article. Strip the preamble/footer and skip teasers before comparing.

Done (2026-06-17): HTML block spans interior blank lines. `parse_html_block` no
longer terminates at the first blank line; a named block element runs through its
matching `</tag>` (Markdown.pl `_HashHTMLBlocks` liberal pass), so the tahoe
footnotes `<div class="footnotes">…</div>` (blank lines between `<ol>`/`<li>`/`<p>`)
passes through verbatim instead of being split into `<p>`-wrapped re-parsed
fragments. Closer is matched anywhere on the opening line (`<h2 …>x</h2>`) but only
at line-start on later lines (skips scanning long content lines); comments (`<!`)
and closeless `<hr>` still terminate at the next blank; unterminated blocks fall
back to first-blank. Tests: `html_block_interior_blank`, `html_comment_blank_terminated`.
Conformance: tahoe residue now SmartyPants + bare `[text]` shortcut refs only
(the latter not a Markdown.pl 1.0.1 feature — confirmed against the upstream
source; out of conformance scope). Perf: tahoe ~+5% (raw slice replaces the inline
re-parse of footnote text), syntax flat (~1028 MB/s). Container-path HTML blocks
(`htmlb`, depth>0) still split on blanks — unexercised by the goldens; TODO.

Done (2026-06-12): autolinks + inline-HTML passthrough / bug #8. Autolinks — `<` is now
an inline special (added to `inline_special` + the arm64 nibble masks: bit 8 in lo[12]/hi[3],
the only byte carrying it in both, so still exact). `parse_inline` matches `<scheme:…>`
(http/https/ftp) → link with the URL as visible text, and `<addr@domain>` → `mailto:` href
(built in the arena) with the literal address as label. No entity obfuscation (the golden's
only live email link is plain; the obfuscated example sits inside a code block). Tests:
`autolink_url`, `autolink_email`. Note: the syntax fixture's email hunk is unreachable — it
renders a *bare* `"address@example.com"` (no angle brackets) as a link, which vanilla
Markdown.pl does not do; golden anomaly. Bug #8 (both sides): `parser_is_html_block` now
gates on Markdown.pl's `$g_block_tags` set (`is_block_html_tag`) + `<!` comments, so a line
led by an inline tag (`<a> <b> <sup> <img>`) is a normal paragraph, not a verbatim block;
and `parse_inline`'s `<` handler passes inline tags/comments through verbatim as a childless
NODE_HTML (content between tags still parsed — Markdown.pl protects only the tag). Fixes the
`> <b>Lead.</b>`-gets-no-`<p>` repro and the mid-paragraph `&lt;sup&gt;` escaping (tahoe now
has zero `&lt;` in output). Tests: `inline_html_passthrough`, `inline_html_lead_in_blockquote`,
`angle_not_tag_escaped`. Review follow-up: the tag scan skips quoted attribute
values (`"…"`/`'…'`), so `>`/`<` inside a quote is content, matching Markdown.pl's
tokenizer; an unclosed quote means not-a-tag (escaped). Tests:
`inline_html_quoted_attr`, `inline_html_unclosed_quote`. Conformance: syntax unchanged (residue is pure SmartyPants now),
tahoe residue down to footnotes + one shortcut-ref link. Perf: syntax ~1038 MB/s (flat),
tahoe ~2014 (-4%, inherent — `parse_inline` now stops at every `<` on a tag-dense doc).

Done (this stream, 2026-06-11): unified container-stack block parser — blockquotes, lists
and items in one stack; per line, prefix scanners (`scan_quote_marker`, `scan_indent_unit`
4sp/1tab, speculative `scan_list_marker`) match against the open containers, deficit =
sibling item / lazy continuation / close, surplus opens. Replaced `parse_list` + the
separate `bq[]` stack. Falls out: hanging-indent + lazy item continuation, blank-separated
items as one list with loose/tight `<p>` wrapping (stamped on list pop), multi-paragraph
items, blockquote/code/HTML blocks inside items, lists/setext/HTML inside blockquotes,
tab-indented code. Quick fixes (each red-first): `<ol>` vs `<ul>` (`list_meta.ordered`),
hard breaks (2+ trailing spaces → ` <br />`, Markdown.pl-style), HTML entity passthrough
(`&copy;`/`&#169;`/`&#xA9;` literal in text/attrs, escaped in code), code-span one-space
delimiter strip, link-def title on next line, paragraph leading-space trim. New rule:
indented line mid-paragraph is a continuation, not code (Markdown.pl needs a blank first).
Conformance: syntax 696 → 450 diff lines (rest is SmartyPants + email autolink), tahoe
178 → 167. Perf: the feature pass alone cost ~2-3% (A/B-measured; setext peek gated on
first/last byte, match_prefix skipped at depth 0); paragraph batching (top level: runs of
non-block-starter lines jump newline-to-newline via the nl bitmap and inline-parse as one
slice; hard-break tails and possible-setext successors excluded) recovered it and more —
syntax ~889 → ~1011 MB/s net (~86x memcpy), tahoe ~2204 → ~2206 (even). Batching verified
byte-identical on both fixtures with the path toggled.

Whole-graf paragraphs (same day, follow-up; per-line inline parsing judged a bug — it
implicitly closed emphasis at each newline): paragraphs now accumulate line slices in a
`Para` accumulator and inline-parse ONCE at close. Adjacent source lines merge into one
slice (the gap byte is exactly the join `\n`), so plain top-level paragraphs — including
the bulk-batched runs — stay zero-copy with bitmap fast paths; only prefix-stripped grafs
(quote/item lines) concatenate into the arena at close (`para_flush`), where parse_inline
and the render escape fall back to their SWAR/word-scan paths. Hard breaks moved to a
post-pass over the inline tree (`para_break_pass`), matching Markdown.pl's order
(emphasis first, then ` {2,}\n` → ` <br />\n`), so a break can sit inside an emphasis
span; trim is graf-level (leading of first line, trailing of last — interior leading
spaces are now content, as in Markdown.pl). Tests: `emphasis_across_lines`,
`emphasis_across_hard_break`. Conformance counts unchanged (450/167), normalized outputs
identical. Perf: syntax ~1014 MB/s (no change), tahoe ~2100 (-3-4% — the graf copy for
quote-heavy text, `para_flush` ~2.4% of profile); possible claw-back: classify copied
grafs into scoped bitmaps.

Earlier: multi-line blockquotes (consecutive `>` lines collected and parsed as
nested blocks, lazy continuation, inner `<p>`s); blockquote marker indent capped at 3 spaces
(4+ stays a code block); second conformance fixture (`tahoe`) + multi-doc harness.

Done (2026-06-17, simplification pass; output byte-identical on both fixtures, ASan+UBSan
clean): made `node_create`/`node_append_child`/`node_create_text` `static` (were extern but
never in the header — internal linkage lets the unity TU inline them); dropped the `parse_hr`
wrapper, a duplicate forward-decl pair, and dead base.h helpers (`arena_reset`, `arena_used`,
`str_ncmp` — `str_starts_with`/`str_ends_with` now compare bytes directly); merged
`html_escape_text`/`html_escape_attr` into one `html_escape(…, quote, …)` (the esc bitmap
already marks `"`, so the slice fast path is shared). Net −40 lines. `Node` 80→56 bytes:
LINK/IMAGE `{url,title}` and the NODE_DOC `{base,len,esc_bits}` render context are boxed into
separate arena allocs (union is now an 8-byte pointer / the inline list flags), NODE_HTML
reuses `raw_text`. Arena demand −12% syntax / −6% tahoe. Throughput flat on both (node alloc
is not the bottleneck and was already vectorized; on link-dense input the per-link box offsets
the smaller node) — this pass is simplification + memory, not speed.

### Performance

#### Done (2026-06-23) — 1-bit classify bitmaps + word-parallel blank scan (resolves Exp 2); SoA AST ruled out
Three landed changes + two ruled-out directions, all A/B'd vs pristine HEAD on a 5-phase
bench (parse-only / render-only / parse+render / memcpy + classify-only isolation), median-of-5,
byte-identical except the one intended semantic change below. New fixture `mobydick-hard.md`
(1.2 MB, 19343 lines ≈ 63 B/line — `mobydick.md` soft-wrapped at ~80 cols, single trailing
space per wrap, so it exercises the per-line scanner ~3x harder than the long-line `.md`).

1. **Classify bitmaps 4-bit → 1-bit packing.** The `nl`/`sp`/`esc` position bitmaps were a
   nibble (4 bits) per byte, one u64 per 16 input bytes. Repacked to 1 bit/byte, one u64 per
   64 bytes: `bits_next` now `>>6`/`&63`/`ctz` (was `>>4`/`<<2`/`ctz>>2`), classify writes 4x
   fewer words, every scan reads 4x fewer. New `neon_bitmask` (vtst→vand bitsel→2×vaddv) packs
   16 lanes→16 bits; `neon_nonzero_mask` (nibble, single vshrn) stays for `html_escape`'s local
   scan. **Bug caught only by the CLI-vs-HEAD output diff, not the test suite:** the first cut
   did `v & bitsel` directly, but `sp`/`esc` lanes come from table-lookup ANDs (arbitrary nonzero,
   not 0x00/0xFF) — must `vtstq_u8` to normalize first (`nl` was fine, it's `vceqq`). A/B: +5-6%
   parse+render broadly, 4x less bitmap memory. Lesson: the flat-vs-flat correctness gate can't
   catch a parse bug (same parse feeds both); diff the CLI against a pristine-HEAD build.
2. **Blank-line-delimited block model + word-parallel scan (this IS Exp 2, now shipped).** The
   top-level bulk-paragraph run no longer interrupts on a glued block starter — a paragraph runs
   to the next blank line (Markdown.pl semantics); a `# h`/list/`>` with no blank line before it
   is paragraph text. Block-leading headers/lists still parse (first line of a block, handled
   before the paragraph opens); single-line setext likewise. The run scan keeps the `nl` bitmap
   word state `(w, m)` across lines (ctz+pop, no per-line `bits_next` call) and does the two rare
   correctness checks INLINE per newline — hard break (`d[e-1]==' ' && d[e-2]==' '`) and
   whitespace-only blank line — exactly the "cheap inline checks at candidate stops" the open Exp 2
   task called for. **Why this paid off where Exp 2a (+0.8%) reverted: the 1-bit packing.** The
   word walk now covers 64 input bytes per nl-word instead of 16, so the per-newline-visit floor
   the conservation-law note hit is 4x cheaper — the inline walk that was net-neutral on 4-bit
   bitmaps is a clear win on 1-bit. A/B vs HEAD (cumulative with #1): mobydick-hard +18%,
   mobydick.text +17%, mobydick.md +4% (long lines barely use the bulk run), syntax flat.
   Semantic change is the only non-byte-identical output: `mobydick.text` scene-break lines
   (`* * *` glued after a paragraph) that HEAD turned into spurious nested `<ul>` now stay text.
   syntax/tahoe byte-identical → conformance counts unchanged.
3. **SoA AST ruled out (measured, NO-GO).** Flattened the pointer tree to struct-of-arrays
   (`type[]` u8, `skip[]` i32 preorder-subtree-end, `text[]`) + an index-walking renderer behind
   `#ifdef MD_FLAT_PROTO`. Render from flat arrays is byte-identical but **1.00x** vs the pointer
   walk on all corpora: node working set is small (mobydick ~8.5k nodes × 56 B ≈ 460 KB, L2-resident)
   and the arena already lays nodes out near-preorder-contiguous, so there are no pointer-chase
   misses for SoA to remove. Render is also only ~18-22% of parse+render. Scaffolding kept gated
   off; do not re-attempt for speed.

**classify is the floor, and it is compute/latency-bound — not the table lookups.** Isolated via a
`md_classify_only` bench phase: classify runs a constant ~8 GB/s (~140 µs on 1.2 MB ≈ 10x memcpy),
~50% of parse on prose. Proven NOT micro-optimizable: swapping the movemask (vaddv ↔ vshrn+scalar
gather) is neutral, and computing only `nl` vs all three classes is neutral (the table lookups and
extra movemasks hide under the per-16-byte load→bitmask→pack latency). This caps parse+render near
~16x memcpy regardless of the rest. The only lever past it is reading the input ONCE (single-pass
fusion of classify into parse — today it's 2-3 full passes: classify, block-scan, inline), which is
the deferred lazy/on-demand-inline-AST rewrite. Bench infra added this pass (kept): parse/render
split, `md_classify_only`, `MAUSMARK_PROF` env-gated tight parse loop for `sample`/`xctrace`.

#### Planned next (block-dispatch compute reduction — branchless/hardware-aware, NO precompute)
Target: block dispatch is the hotspot on prose — ~45% self-time ≈ ~13.5x memcpy on `mobydick.text`
(decomposition by ×memcpy: dispatch ~13.5x, classify ~6.9x, render ~4.2x, inline ~3.9x). It is
NOT a floor: "read input once to find boundaries" is the info floor (~1x), the rest is branchy
scalar compute that is reducible *in place*. Do NOT re-try precomputing block boundaries into a
stored bitmap — `bol` and the `stop` bitmap both lost (the store + extra classify traffic exceeds
the dispatch saving; see the reverted notes below). The 45% splits two ways (measured via a
counter in `parse_blocks`): ~1679 lines hit the full per-line predicate cascade, ~13269 lines go
through the bulk-run line scan.
- **Experiment 1 — branchless first-byte dispatch. DONE (2026-06-18, kept by decision despite
  sub-3%).** Added `line_dispatch[256]`: the link-def/hr/HTML-block/list-marker cascade now sits
  behind one first-byte lookup; a prose line (first byte not a decider) skips the whole cascade.
  Setext + ATX stay outside the gate (setext keys on the *next* line so must run for every first
  byte; ATX self-gates on '#'), preserving order. It is a necessary-condition *gate*, not a
  classifier — decider bytes still run the scalar scanners (the "first bytes" cases: `>`+space vs
  `<tag`, the `1234. ` digit run, full-line hr). Byte-identical on all three fixtures, ASan/UBSan
  clean. Gains: syntax +0.6%, tahoe +1.6%, mobydick +2.6% — real and consistent (new>base every
  paired run) but below the 3% threshold, because the cascade scanners were already first-byte-gated
  and inlined; the table only removes redundant compares on the smaller (~1679-line) share. SIMD
  per-line classify rejected (analysis): prefix is 1-10 bytes, follow-on is data-dependent branchy,
  and it re-reads bytes the classify pre-pass already streamed — the existing SWAR/NEON lives in the
  classify pass and `parse_inline`, where it amortizes; per-line vector setup loses to the scalar gate.
- **Experiment 2 — RESOLVED 2026-06-23 (see Done above).** Shipped as the 1-bit packing + the
  inline-checked word-parallel scan; the 1-bit repack is what made the per-newline floor cheap
  enough. Original analysis kept below for context.
- **Experiment 2 — re-attack the word-parallel blank scan (bigger share).** The bulk-run line scan
  (`bits_next` per line, ~13269 lines) is the larger cost. A word-at-a-time scan of the `nl` bitmap
  for `\n\n` (`next_empty_line`: `nl[w] & (nl[w]<<4)` + word-boundary carry) MEASURED +7.8% on
  mobydick — that scan is the right hardware win. It was reverted only because correctness needs
  two rare quirks handled — (a) whitespace-only blank lines (they must still separate paragraphs;
  the source has 4 in syntax, 2 in mobydick), (b) interior hard breaks (a content line ending in
  two spaces mid-paragraph → `<br/>`; `emphasis_across_hard_break` enforces this) — and paying for
  them with a stored `stop` bitmap cost −8…−11% (classify traffic dominated). The open task: keep
  the word-parallel scan, verify the two quirks with cheap INLINE checks only at the handful of
  candidate stops (~1 per paragraph), NOT a per-byte precomputed bitmap.
  - **Exp 2a tried + REVERTED (2026-06-18): inlining the per-line walk is not the lever.** Replaced
    the per-line `bits_next` call with an inlined nl-bitmap word walk (carry `m` across lines, pop
    each `\n` nibble via ctz, clear the whole nibble), exact same stop conditions → byte-identical.
    Result: mobydick +0.8%, syntax −0.5%, tahoe −1.3% (net-negative; tahoe's short runs pay the
    per-bulk-entry `w`/`m` setup). The call/branch overhead was NOT the cost — the compiler already
    inlines `bits_next`; the **nl-bitmap word traffic to locate every newline is the floor**.
  - **The conflict that blocks the +7.8% (measured this pass).** The +7.8% jump's speed came from
    NOT visiting interior newlines — but `mobydick.text` has **103 real interior hard breaks**
    (`  \n` → `<br/>`, vs 0 in syntax/tahoe; 138 `  +$` lines, ~129 interior, 103 surviving trim).
    Detecting them requires inspecting bytes at each interior newline, so the jump's speed and
    correctness are in direct conflict; the whitespace-blank quirk is genuinely rare (2) but hard
    breaks are not. Only viable path left: relocate hard-break detection out of the bulk run into a
    bitmap-jumping `para_break_pass` (today byte-scans, flag-gated) that always runs on multi-line
    top-level grafs, freeing the bulk run for the pure word-parallel `\n\n` jump. This *relocates*
    the ~13269 per-newline visits rather than removing them; nets only if para_break's per-newline
    cost (2 byte loads) beats the bulk run's (bits_next + block_starter + setext). Uncertain, and
    the family has reverted twice — defer to the lazy/on-demand inline AST (fewer nodes) as the
    realer lever. Dispatch over flat prose looks at its structural floor, per the conservation law.
- Method (both): build separate old/new bench binaries and A/B alternate (run-to-run noise is ~2%+
  and thermal drift is real — single runs mislead); require byte-identical output on `syntax`,
  `tahoe`, and `mobydick` (LF) via `./mausmark <fixture> | diff`; pass `CC=clang SANITIZE=1
  ./build.sh test`; revert any step <3% or that regresses (project discipline). Fixture note:
  `mobydick.text` is LF (CR stripped) — CRLF mis-merges paragraphs because `\r` is not in
  `block_starter`. The hard serial limit: line N+1 depends on line N, and container state
  (lists/quotes) is a sequential state machine; the room is the top-level no-container prose path.

#### Done (2026-06-18) — the big one: `collect_link_defs` was scanning the whole document for nothing
Re-profiling (`sample` on a release+`-g` bench, mobydick) showed `collect_link_defs` (inlined into
`parser_parse`) at **~202 samples — as much as the entire bulk dispatch** — on a fixture with ZERO
link definitions. It walked all 14948 lines via one `bits_next` per line (a full pass over the `nl`
bitmap) just to apply a `[`-at-line-start pre-filter. Fix: a link def must open with `[` at a line
start, and `[` is in `sp_bits`, so jump `[`-to-`[` via the inline-special bitmap instead of per-line.
Outer loop drops from ~14948 line iterations to ~the special count (mobydick: 2734 specials, only 27
of them `[`, 0 at line start — nearly all are one-byte skips). Line-start gate is a backward space-only
scan to a `\n`/BOL (≤4 bytes for real candidates, 1 for mid-line `[`); `parse_link_def` re-validates
the ≤3-space bound, so behaviour is unchanged. Byte-identical on all three fixtures, ASan/UBSan clean.
**A/B: mobydick +14.8%, syntax +5.2%, tahoe +1.4%** (cumulative with Exp 1 vs pristine HEAD: ~+15% /
~+6.8% / ~+2.9%). `collect_link_defs` dropped to **0 samples**. Lesson for the whole codebase: prefer a
bitmap jump (`bits_next` over `sp/nl/esc`) to a per-line/per-byte walk whenever a rare trigger byte
gates the work — the same shape may lurk elsewhere. Post-fix profile (mobydick) is balanced: render
`render_node`+`html_escape` ~230, `parse_blocks` ~290, `para_flush`/`parse_inline` ~178, each now
reading one bitmap (esc/nl/sp ≈450KB) once — no single egregious waste remains; render is near its
traffic floor (read esc_bits + text, write output).

- ~86x slower than cache-resident memcpy on `syntax.text` (≈1011 MB/s parse+render, ~36x /
  ≈2.21 GB/s on `tahoe.text`; memcpy ≈87 GB/s on M3 Pro, median-of-5 harness). Post-rework
  profile (sample, top-of-stack, syntax): `parser_parse` (block dispatch) ~38%,
  `html_escape_text` ~26%, `parse_inline` ~12%, `render_node` ~8%, classify ~7%,
  `match_prefix` ~3%, `parse_link_def` ~2% (the '[' pre-filter removed its per-line cost) —
  numbers predate the batching step, which cut the dispatch share. Memory: 56-byte `Node`
  (LINK/IMAGE url+title and the NODE_DOC render context are boxed off the node; NODE_HTML
  reuses `raw_text`); classify bitmaps add 1.5x input to arena demand; list items add one
  NODE_PARAGRAPH each.
- The <10x target stands as an aspirational stretch goal (kept by decision). Baseline is
  L1-resident memcpy, so <10x means ≈7.8 GB/s — ~9x past today on syntax. Budget math: ~1 node
  per 18.5 input bytes means node create/append/render-dispatch alone (~10 cycles each) exceeds
  the 0.5 cycles/byte budget; getting under ~25x is expected to need fewer inline nodes
  (lazy/on-demand inline AST, deferred by decision — reinterprets "AST fully exposed" as
  block-eager / inline-on-demand).
- Done (2026-06-18, prose pass; output byte-identical on both fixtures): added a third fixture
  `mobydick.text` (~898 KB LF, 14948 hard-wrapped prose lines, assembled from the `/chapter` dir
  of github.com/axoplasm/Moby-Dick; CR stripped — the source is CRLF and `\r` is not a
  block_starter, which mis-merges paragraphs) — baseline ~30x memcpy / ~2.3-2.7 GB/s (noisy).
  Profile (sample, top-of-stack): block dispatch `parser_parse` ~45% (bulk-paragraph fast path
  covers 89% of lines), classify ~23%, render `html_escape` ~14% (near floor — escapes are nearly
  absent, the text is curly-quoted: 0 `<`, 2 `&`), `parse_inline` ~13%. Kept step: `esc`
  classification now derives `&<>"` from a nibble-pair table (2 tbl + AND, like `inline_*_nib`)
  instead of 4 compares + 3 ORs (~+1.8% mobydick, flat syntax).
- UPDATE 2026-06-23: the conclusion below ("structural floor") was for the **4-bit** bitmaps +
  a precomputed `stop` bitmap. With **1-bit** bitmaps the bitmap-free word-parallel scan + inline
  hard-break/whitespace checks shipped at +17-18% on wrapped prose (see Done 2026-06-23). The
  precomputed-`stop`-bitmap path below is still a wall (storing it costs more than scanning); what
  changed is the packing, not the storage verdict.
- Tried and REVERTED twice (do not re-attempt — both are the same wall): turning the per-line
  bulk-paragraph scan into a precomputed-bitmap jump. (1) A `bol` block-starter-line bitmap:
  +0.9% mobydick / −5.4% syntax. (2) Redefining the top-level paragraph as "runs to the next
  blank line, nothing else interrupts; whole-chunk setext at flush" (a deliberate Markdown.pl
  deviation — a mid-paragraph `>`/list/`#`/`<` becomes literal text, needs a blank line to start
  a block) plus a `stop` bitmap (`\n` whose next byte ≤ ' ', or preceded by 2 spaces) to jump
  paragraph-at-a-time. The semantic change alone is correct + byte-identical on all three fixtures
  but PERF-NEUTRAL (the old bulk run already scanned to the blank line via `block_starter['\n']`).
  The bitmap jump works (it drops block dispatch below classify in the profile) but the `stop`
  bitmap's classify cost — 2 extra NEON compares, 2 stores, a derivation pass — nets −8 to −11%
  across all fixtures. The bitmap-free `nl`-only jump was +7.8% but wrong (drops whitespace-only
  blank lines and interior hard breaks; fails `emphasis_across_hard_break`). Conservation law:
  the per-line block-boundary work can be moved into the classify pass, but precomputing + storing
  it there costs more than scanning inline. Block dispatch over prose is at its structural floor;
  the only remaining lever is fewer inline nodes (the deferred lazy-inline-AST).
- Done this pass (2026-06-10, output byte-identical at every step; each step benched, <3%
  steps reverted): run-flushing HTML escape (per-run buf_write, was per-byte; 365→415 MB/s);
  SWAR 8-byte skip in `parse_inline` + NEON 16-byte nibble-classify on arm64 behind
  `#if __aarch64__` with portable SWAR fallback (`load8`/`BCAST`/`HASZERO` in base.h);
  classify pre-pass: one streaming NEON/scalar pass fills three position bitmaps (4 bits/byte,
  u64 per 16 input bytes — `\n`, inline specials, escape candidates `&<>"`), then
  `parser_read_line`/`parser_peek_line`/`collect_link_defs` jump line-to-line via ctz
  (525→777 MB/s, the single largest step), `parse_inline` jumps delimiter-to-delimiter, and
  the renderer jumps escape-to-escape (NODE_DOC carries `src` extent + bitmap; non-input-slice
  strings fall back to word-at-a-time scan). Node 96→80 bytes (dropped unused `ref_def`/
  `ref_id` union members; perf-neutral, less arena). Tried and reverted: extending the previous
  paragraph TEXT slice through the source newline (~1.5-2%, below threshold). Skipped: widening
  `mem_copy` (clang already vectorizes it inlined at buf_write sites — verified in disassembly).

Done: HTML block passthrough; top-level `\n\n` separation; inline-parsed + nested lists with
inline links; reference-style links + link definitions; paragraph line-joining; multi-line
indented code blocks; `"` no longer escaped in body text (only attributes); fixed missing
closing `"` in `<a href>`; arena allocations now aligned (UBSan); golden keeps header ids;
conformance metric is tag-boundary-normalized git diff; arena exhaustion no longer hangs
(sticky `Arena.oom` flag; block dispatch + `parse_list_at` bail, `md_parse` returns NULL);
benchmark split into its own hosted harness (`test/bench.c`, `./build.sh bench`).

### Known bugs (from code review; numbering matches plan Pass 1)
- #7 `md_render_html` truncates silently on a short buffer; no NUL on exact-full buffer
  (`md_to_html` then returns `output_len`, indistinguishable from an exact fit).

(#1 inline-dropped, #2 double-read dispatch, #3 wrong literal lengths fixed in Pass 3.
#4 flanking, #5 blockquote blocks, #6 dead code fixed in the bug-fix pass below.
#8 inline-HTML gap fixed 2026-06-12 — see the Done note above.)

### Limitations / footguns (review findings, not yet addressed)
- Link definitions inside blockquotes are skipped but not collected (refs don't resolve).
- Parser positions are `int`: inputs >= 2GB break (also `str_ncmp`'s truncating cast).
- No URL sanitization (`javascript:` passes through) — fine for trusted input only.
- Nesting caps (degrade to literal text beyond): containers (quotes+lists) 96 combined,
  emphasis 32.
- Mid-paragraph block interruption: REMOVED 2026-06-23. A top-level paragraph runs to the next
  blank line; a glued marker/heading/quote (no blank line before it) is paragraph text, matching
  Markdown.pl's blank-line-delimited model. Block-leading blocks (first line of a block) still parse.

### Done: bug-fix pass (2026-06-09, red-first; one regression test per fix in test/test.c)
- Inline parser rewritten as a single loop with an explicit delimiter stack (no recursion):
  `![alt](url)` image syntax (was `[!alt]`); trailing backslash no longer duplicates the line;
  unmatched `*` stays literal (was deleted + quadratic rescan); `***x***` -> strong+em (was
  deleted); `*`/`_` runs never counted together; flanking checked against the byte before the
  run (#4); inline link/image titles `[a](/u "t")` parsed (was leaking into href);
  `_` added to char_is_punct; dead `StringBuilder`/`ParserInput`/inline-state fields removed (#6).
- Block parser rewritten as one line loop with an explicit blockquote stack (no recursion, no
  per-level content recopy — `>`-markers stripped where the line lies); indented code
  accumulates as child slices of the input (render concatenates; zero copies); iterative
  nested lists; 4-space-indented list markers are code, not lists; setext check moved after
  block checks (`* a\n---` is list+hr); strict link defs (prose like `[w]: rest of sentence`
  no longer swallowed); headers inline-parse their content and ATX strips closing `#` run.
- `md_to_html` arena is now an anonymous mmap reservation (max(64MB, 128x input)); pages
  commit on first touch, so node-dense inputs no longer hit OOM and idle reserve costs
  nothing. Core stays freestanding (mmap lives in os.c).
- `arena_init` aligns the header and rejects too-small buffers (returns NULL);
  `str_slice` clamps negative len.
- Conformance: syntax diff 1027 -> 696 lines; tahoe unchanged (byte-identical output).
- Bench harness made sound (monotonic clock, time-targeted reps, median-of-5; the old
  fixed-200-iteration cpu-clock setup had ~30%+ run-to-run swing in the ratio and
  understated the parser ~60% via cold short runs). Current numbers on M3 Pro,
  syntax.text: ~362 MB/s parse+render median, ~93 GB/s memcpy, ratio ~256x.

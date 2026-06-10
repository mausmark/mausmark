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
  Dominant remaining divergence in both docs. Decide later: emit in engine, or de-SmartyPants
  the goldens.
- **Inline HTML passthrough** (mid-paragraph `<a>…</a>` / `<img>`): currently escaped; should
  pass through like block-level HTML. (tahoe.)
- **Footnotes** (`[1]` refs + `<div class="footnotes">`): non-core DF/Extra extension; tahoe
  uses them, rendered as `<sup>` links. Unsupported.
- **Tab-indented code** (incl. inside blockquotes): `parser_is_code_block` only detects 4
  spaces; a single tab should also start a code block. (tahoe blockquote.)
- Shortcut reference links (`[text]` with a matching definition), automatic links
  (`<http://…>`, `<email>`), images with title attribute, HTML entities, `<ol>` vs `<ul>`,
  multi-paragraph list items.
- **Whitespace granularity** (deferred strictness): trailing `\n` at document end, internal
  newlines inside `<ul>`/`<blockquote>`. Conformance compares under tag-boundary normalization,
  so this is informational.

Conformance workflow: `./build.sh test` writes normalized, one-token-per-line snapshots per
fixture to `/tmp/mm_<name>_{expected,actual}.txt`; inspect with e.g.
`git diff --no-index /tmp/mm_syntax_expected.txt /tmp/mm_syntax_actual.txt` (or `mm_tahoe_*`).

Done (this stream): multi-line blockquotes (consecutive `>` lines collected and parsed as
nested blocks, lazy continuation, inner `<p>`s); blockquote marker indent capped at 3 spaces
(4+ stays a code block); second conformance fixture (`tahoe`) + multi-doc harness.

### Performance
- ~99x slower than cache-resident memcpy on `syntax.text` (≈885 MB/s parse+render, ~35x /
  ≈2.24 GB/s on `tahoe.text`; memcpy ≈90 GB/s on M3 Pro, median-of-5 harness). Profile after
  this pass (sample, top-of-stack): block-line dispatch `parser_parse` ~29%, `html_escape_text`
  ~27%, `parse_inline` ~13%, `parse_link_def` ~13% (runs per line in both the collect pre-pass
  and block dispatch — next candidate), classify pre-pass ~10%, `render_node` ~7%. Memory:
  80-byte `Node`; classify bitmaps add 1.5x input to arena demand.
- The <10x target stands as an aspirational stretch goal (kept by decision). Baseline is
  L1-resident memcpy, so <10x means ≈7.8 GB/s — ~9x past today on syntax. Budget math: ~1 node
  per 18.5 input bytes means node create/append/render-dispatch alone (~10 cycles each) exceeds
  the 0.5 cycles/byte budget; getting under ~25x is expected to need fewer inline nodes
  (lazy/on-demand inline AST, deferred by decision — reinterprets "AST fully exposed" as
  block-eager / inline-on-demand).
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
#4 flanking, #5 blockquote blocks, #6 dead code fixed in the bug-fix pass below.)

### Limitations / footguns (review findings, not yet addressed)
- Lists, HTML blocks and setext headers are recognized at quote depth 0 only; inside
  blockquotes the blocks are paragraphs, indented code, hr, ATX headers.
- Link definitions inside blockquotes are skipped but not collected (refs don't resolve).
- Parser positions are `int`: inputs >= 2GB break (also `str_ncmp`'s truncating cast).
- No URL sanitization (`javascript:` passes through) — fine for trusted input only.
- Nesting caps (degrade to literal text beyond): blockquotes 64, lists 32, emphasis 32.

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

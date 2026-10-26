# Inline parsing investigation — 2026-10-26

## Outcome

**No production optimization retained so far.** The screen-only rejection
language below was premature and is superseded by the
[mechanistic follow-up](inline-followup-results.md). A reproducible gain on an
exercising input shape can justify a candidate even if aggregate gains are small;
layout sensitivity is a question to investigate, not a sufficient explanation.

Initial pass: eight independent alternatives were
implemented, guarded/sanitized, and screened in isolated snapshots. The CM ASCII
LUT advanced to three alternating full-matrix passes on native, Node, and Bun,
plus two native layout controls. Those measurements did not establish which
local operation, caller, placement, or timing effect produced the mixed results.
The follow-up reopens every family, records actual operation replays, repeated
shape-specific results and non-exercising controls, and tests bounded adaptations.
HTML scanning was diagnosed but not optimized. Existing user work is preserved.

## Boundary and reproducibility

Apple M3 Pro, macOS arm64, Node 26.3.1 and Bun 1.4.2; baseline-recorded revision
`bff70be8c6f2d48e64ab07af664df040d21ba6cd`. Native shipping `-O2 -ffreestanding`; AST-only
SIMD WASM uses the unchanged `tools/build-wasm.sh` recipe, `-Os` + LTO.
Compilers: Apple Clang 21.0.0 native; Homebrew Clang/LLD 22.1.7 WASM.
The existing special-byte SIMD classifier is the baseline, not a candidate.
No production source, dialect, arena, ABI, source-borrowing, or freestanding
contract changes are made by this investigation. Existing user files are not
modified, including `benchmark/performance-investigation.md`.

All artifacts are isolated under
`.benchmark-cache/profiles/inline-20261026/`. Each candidate has its complete
source snapshot, native executable, shipping-recipe WASM, native assembly,
SHA-256 metadata, and raw paired measurements. These local ignored artifacts are
not dependencies of a fresh checkout. The article is a local, non-redistributed
fixture; curl/tldr use their complete cached file manifests, not concatenation.
Read `DEVELOPING.md`, `benchmark/README.md`, and the earlier experiments before
interpreting these results. Do not compare these medians to historical medians
to manufacture a speedup.

Reproduce from the repository root, sequentially, into fresh artifact directories
(the generator refuses to overwrite an existing snapshot):

```sh
python3 benchmark/inline-experiments.py baseline
node benchmark/inline-baseline.mjs .benchmark-cache/profiles/inline-20261026/baseline
node benchmark/inline-baseline.mjs .benchmark-cache/profiles/inline-20261026/baseline sample
python3 benchmark/inline-experiments.py diagnostics-v2
python3 benchmark/inline-experiments.py helpers
# Repeat for range, bitset, lut, pair, legacy-lut, run-short, run-wide, run-hybrid.
python3 benchmark/inline-experiments.py lut
python3 benchmark/inline-experiments.py check helpers range bitset lut pair legacy-lut run-short run-wide run-hybrid
python3 benchmark/inline-experiments.py inspect baseline range bitset lut pair legacy-lut run-short run-wide run-hybrid
python3 benchmark/inline-experiments.py layouts lut
python3 benchmark/inline-experiments.py gates baseline lut
clang -O2 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I.benchmark-cache/profiles/inline-20261026/helpers/src \
  benchmark/inline-helper-check.c \
  -o .benchmark-cache/profiles/inline-20261026/helpers/helper-check
.benchmark-cache/profiles/inline-20261026/helpers/helper-check
node benchmark/inline-differential.mjs \
  .benchmark-cache/profiles/inline-20261026/{baseline,range,bitset,lut,pair,legacy-lut,run-short,run-wide,run-hybrid}/core.wasm
node benchmark/inline-differential.mjs --corpora \
  .benchmark-cache/profiles/inline-20261026/{baseline,range,bitset,lut,pair,legacy-lut,run-short,run-wide,run-hybrid}/core.wasm
bun benchmark/inline-differential.mjs --corpora \
  .benchmark-cache/profiles/inline-20261026/{baseline,range,bitset,lut,pair,legacy-lut,run-short,run-wide,run-hybrid}/core.wasm
python3 benchmark/inline-experiments.py hashes range bitset lut pair legacy-lut run-short run-wide run-hybrid
PERF_WORKLOADS=grubs.text,curl,tldr python3 benchmark/inline-measure.py native 1 \
  range bitset lut pair legacy-lut run-short run-wide run-hybrid
PERF_WORKLOADS=grubs.text,curl,tldr python3 benchmark/inline-measure.py node 1 \
  range bitset lut pair legacy-lut
python3 benchmark/inline-measure.py native 3 lut
python3 benchmark/inline-measure.py node 3 lut
python3 benchmark/inline-measure.py bun 3 lut
python3 benchmark/inline-measure.py native-align64 1 lut
python3 benchmark/inline-measure.py native-block16 1 lut
# block16 reverses initial variant order; summary normalizes its ratios.
python3 benchmark/inline-summary.py > .benchmark-cache/profiles/inline-20261026/summary.json
```

Set `INLINE_EXPERIMENT_DIR` to a fresh directory for a repeat of the Python
drivers, and pass its `baseline` path to `inline-baseline.mjs`. The C include and
differential paths in the commands above must follow that directory too.

The first diagnostic generation failed its source-drift assertion before
compilation; its abandoned snapshot is retained as `diagnostics-generation-failed`.
The initial `diagnostics` pass merged HTML and autolinks; use `diagnostics-v2`
for the separated counts and scan eligibility below. Neither diagnostic binary
is used for throughput measurements. All ten diagnostic/native baseline AST
hashes agree.

## Fresh baseline

Microseconds/document, median of five calibrated samples in one process.
These are orientation, not independent repeated estimates. WASM measures resident
input/export-call parsing, not JS string encoding, copying, or owned snapshots.
Node and Bun are separate runs, both with 2,000 ms additional warmup; raw samples
are retained in `baseline/baseline.json`. Tiering/scheduling variability can remain.

| Workload | Dialect | Native | Node WASM | Bun WASM |
|---|---|---:|---:|---:|
| Article | MD | 15.866 | 24.438 | 21.825 |
| Article | CM | 14.902 | 26.540 | 23.728 |
| Moby Dick | MD | 163.231 | 287.102 | 432.116 |
| Moby Dick | CM | 158.249 | 294.809 | 239.677 |
| Wrapped Moby Dick | MD | 197.562 | 412.835 | 305.510 |
| Wrapped Moby Dick | CM | 203.540 | 398.245 | 277.205 |
| curl | MD | 3.881 | 5.655 | 5.428 |
| curl | CM | 2.924 | 4.242 | 3.757 |
| tldr | MD | 0.876 | 1.395 | 1.153 |
| tldr | CM | 0.930 | 1.554 | 1.264 |

Native sampling is refreshed in **both** dialects, five seconds/workload/dialect,
using a separate `-O2 -g -fno-omit-frame-pointer` parse-only driver. Approximate
`scan_inline` shares of displayed core leaf samples: article 10.7% MD / 8.4% CM,
curl 15.3% / 15.8%, tldr 5.2% / 4.2%; books 0.2–0.5%. These are not separate
phase timers: inlining charges work to callers, and functions below the sampler's
display threshold are omitted. In particular, an improvement on wrapped prose,
which never reaches these run-count loops, is not evidence of faster run counting.

## Measured distributions

Counts below are visits to the **actual `scan_inline` loops**, not source-wide
counts or matched-span counts. Whole-code-leaf fast paths intentionally bypass
these loops. Repeated lexer visits/retries count again. Neighbor histograms in
the raw diagnostic distinguish NUL/missing, ASCII whitespace, ASCII punctuation,
other ASCII, and high bytes; the last category is not a Unicode semantic class.
Unicode decoding/classification itself remains unchanged in all candidates.

| Workload/dialect | `*` lengths: count | `_` lengths: count | Backtick lengths: count |
|---|---|---|---|
| Article, either | 1: 58 | 1: 3 | none |
| Moby Dick, either | 1: 45 | 13: 2 | none |
| Wrapped, either | none | none | none |
| curl MD | 1: 5,754; 2: 1,735; 3: 55 | 1: 26,694; 2: 8 | 1: 7,917; 3: 276 |
| curl CM | 1: 2,606; 2: 1,688; 3: 45 | 1: 16,739; 2: 8 | 1: 7,897 |
| tldr MD | 1: 60 | 1: 296; 2: 2 | 1: 12,327 |
| tldr CM | 1: 60 | 1: 297; 2: 2 | 1: 12,327 |

curl's dominant neighbor pair is other-ASCII/other-ASCII: 26,594 MD and 16,642 CM
emphasis runs. This makes legacy word classification a more grounded target than
long-run SWAR. Only **two** observed runs exceed three bytes (both length 13,
unwrapped book); no observed backtick run exceeds three. Any wide-loop speedup
elsewhere cannot be credited to successfully consuming a complete wide block.

### HTML/autolink diagnostics — optimization deferred

| Workload/dialect | Autolink successes | HTML successes | Reject | Truncated |
|---|---:|---:|---:|---:|
| Article MD | 0 | 52 | 14 | 0 |
| Article CM | 0 | 22 | 0 | 0 |
| curl MD | 822 | 836 | 113 | 0 |
| curl CM | 824 | 187 | 35 | 3 |
| tldr MD | 5,286 | 21 | 2 | 0 |
| tldr CM | 5,286 | 18 | 4 | 0 |

Neither book reaches these scanners. Success lengths, rejection cursors, return
sites, and available 8/16-byte windows are in `diagnostics-v2/diagnostics.json`.
The rejection position is the grammar cursor, **not** the end of an earlier
speculative autolink scan. curl MD rejects 112 times at offset 1 and once at 9;
CM rejects 16 times at 1, 11 at 5, and eight times at offsets 4–12. Three CM
truncations reach offsets 1, 1, and 9. Article MD rejects fourteen times at 4.

Separate counters wrap only `find_any4` calls inside the angle grammars, without
replacing or optimizing the scanner. They measure logical distance to first hit,
not SIMD bytes physically loaded or CPU cost:

| Workload/dialect | Scan calls | Bounds allow >=8 B | Bounds allow >=16 B | Hit-free prefixes >=8 / >=16 B | Logical bytes inspected |
|---|---:|---:|---:|---:|---:|
| Article MD | 228 | 156 | 128 | 88 / 56 | 5,956 |
| Article CM | 54 | 54 | 40 | 32 / 14 | 1,856 |
| curl MD | 3,959 | 3,443 | 1,125 | 1,892 / 77 | 38,901 |
| curl CM | 1,051 | 951 | 888 | 884 / 25 | 14,310 |
| tldr MD | 15,898 | 15,890 | 15,833 | 10,582 / 10,528 | 493,859 |
| tldr CM | 5,311 | 5,309 | 5,303 | 5,292 / 5,264 | 233,792 |

tldr's long autolinks justify a future scanner experiment; curl has many bounded
windows but very few 16-byte hit-free prefixes. Eligibility alone is not savings.
No HTML optimization is attempted in this batch.

## Independent candidate mechanisms

- **range / bitset / lut:** specialize CommonMark ASCII neighbor predicates,
  retaining the exact original Unicode path. The LUT has 256 one-byte entries;
  independent bits preserve Markdown whitespace, CommonMark whitespace,
  punctuation, and legacy word membership. CommonMark excludes vertical tab;
  legacy Markdown includes it. NUL remains equivalent to missing input here.
- **pair:** replace CommonMark Boolean flanking decisions with an 18-byte
  marker/class-pair table; preserve original classification and Unicode decoding.
- **legacy-lut:** replace legacy whitespace/word predicates with shared class bits,
  separately from CommonMark changes. Non-ASCII is non-word, not whitespace.
- **run-short:** early returns for lengths one and two, then scalar counting.
- **run-wide:** bounded, unaligned `mem_copy` of eight bytes compared to a repeated
  delimiter word, then scalar completion. No pointer cast, overread, lane-mask
  extraction, or endian assumption is needed.
- **run-hybrid:** retain cheap one/two-byte exits; enter the wide loop only after
  confirming a third byte. This is a threshold screen, not a measured optimal
  threshold search; the observed distribution does not support tuning long runs.

All alternatives are isolated; none are combined. Unused test helpers/tables are
removed by the compiler. Static table footprint and final binary deltas are
reported separately; no candidate adds per-document or heap memory.

## Correctness evidence

The helper gate checks all 256 classifier byte values, every ASCII neighbor pair
for both markers and dialects, actual lexer token flags, all alignments 0–31,
bounded lengths, protected pages at both ends, and ASan/UBSan exact malloc bounds.
The WASM differential checks **38,163 documents per dialect** against baseline for
all eight candidates: exhaustive ASCII pairs, malformed/truncated UTF-8, high
bytes, NUL, delimiter widths, container seams, oversized UTF-8 chunks, and all 652
spec inputs. All 76,326 dialect comparisons agree byte-for-byte across candidates.
Differential agreement preserves baseline behavior; it does not resolve the three
existing CommonMark exceptions or replace the parser/spec/golden/WASM gates.
Additionally, all **6,432 corpus documents per dialect** agree byte-for-byte
against baseline for all eight alternatives in both Node and Bun. Native logical
AST hashes agree for every alternative on all five workloads and both dialects
(`native-corpus-hashes.json`). No candidate is timed with diagnostic counters.

SWAR caution: `HASZERO(v)` is an **existence** predicate, not an exact all-lane
mask. A zero lane can borrow into an adjacent `0x01` lane. `src/base.h`'s current
“and nowhere else” comment is too strong; its renderer use selects the first
match, not all lanes. This batch does not change that unrelated code. The helper
test verifies existence and a separate exact additive zero-lane mask over every
adjacent byte pair at every lane plus 100,000 deterministic mixed words. Wide
run counting uses whole-word equality and therefore needs neither mask.

## Native screen (not confirmation)

One paired pass, article/curl/tldr, both dialects. Positive means throughput gain.
All six corpus AST hashes agree for every candidate. Every pair in this screen
runs baseline first; confirmation must alternate order across independent passes.

| Candidate | Article MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|
| range | +3.83 / +1.05% | −1.64 / +1.35% | −0.27 / +2.10% |
| bitset | +0.05 / +3.40% | −0.32 / +5.17% | −0.56 / +0.11% |
| lut | −0.82 / −0.01% | +1.31 / +2.19% | +1.16 / +2.85% |
| pair | −0.57 / −0.96% | +1.50 / +0.27% | −0.38 / −2.68% |
| legacy-lut | −1.02 / +0.37% | +1.38 / +0.36% | +3.52 / −0.02% |
| run-short | −0.10 / −2.36% | +0.16 / −0.62% | +0.63 / +0.51% |
| run-wide | +0.00 / −0.28% | −0.98 / +2.55% | −0.76 / −2.70% |
| run-hybrid | −0.32 / +0.17% | −0.23 / +0.92% | +1.61 / −14.79% |

The run-hybrid CommonMark tldr loss is a single screen, not an established
14.79% regression. No long runs occur there, so it cannot indicate a poor
long-run throughput threshold. **Correction:** this alone does not explain the
loss or justify dropping the delimiter variants. The follow-up explicitly
checks their local short-run costs, repeatability, callers and placement, and
includes an outlined-cold-tail adaptation. The five classification/flanking
candidates initially advanced to a separate Node screen, not directly to production.

### Size and memory

Baseline native `__text` is 146,388 bytes; AST WASM is 78,030 bytes, SHA-256
`59be20d0f0fe0144e1fe85c90d1fcebdb0119f9da78e4397b8ee4beb55d85607`.
The snapshot with unused helpers is byte-identical WASM to baseline, checking
that the scaffolding is eliminated when unused.

| Candidate | Native `__text` delta | WASM byte delta | Logical table bytes | WASM heap-base delta |
|---|---:|---:|---:|---:|
| range | +168 | +55 | 0 | 0 |
| bitset | +88 | −44 | 0 | 0 |
| lut | +44 | +156 | 256 | +256 |
| pair | −20 | 0 | 18 | +32 |
| legacy-lut | −344 | −75 | 256 | +256 |
| run-short | +44 | +64 | 0 | 0 |
| run-wide | +12 | +71 | 0 | 0 |
| run-hybrid | +136 | +205 | 0 | 0 |

All initial WASM memories remain 131,072 bytes; baseline heap base is 70,048.
Heap-base deltas include alignment, not additional per-document allocation.
Native constants sections change by +256 (lut), +32 (pair), and +240
(legacy-lut, including removal/repacking of existing constants). Page-rounded
Mach-O segment sizes are too coarse to use as a code-size comparison here.

## Node screen and generated code

Same three workloads, one pair/candidate, separate runtime processes and 2,000 ms
warmup. Corpus AST signatures agree in every cell.

| Candidate | Article MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|
| range | +5.37 / −2.14% | +5.59 / −4.22% | −1.79 / −1.20% |
| bitset | +0.63 / +0.78% | −2.11 / −1.38% | −1.07 / +2.17% |
| lut | −1.89 / −0.47% | −0.45 / +2.10% | +0.46 / −0.09% |
| pair | +1.54 / −0.59% | +1.81 / −1.06% | −0.72 / +0.46% |
| legacy-lut | +0.88 / −0.30% | +0.21 / +0.56% | −1.07 / +3.22% |

The range candidate's positive Markdown cells are on the untouched dialect and
do not establish a classifier win. Similarly, legacy-lut's best Node cell is in
CommonMark, which it does not change. The LUT's curl/CommonMark +2.19% native /
+2.10% Node is the only aligned target signal; this earns **confirmation**, not
acceptance. Range/bitset remain mixed, the pair table has no supported advantage,
and the legacy LUT's code-size saving does not establish a performance win.

Native assembly is saved in every snapshot. All native `__text` differences are
localized to `scan_inline`; baseline's symbol span is 4,056 bytes, LUT 4,100,
legacy-lut 3,712. Angle scanner symbol spans remain unchanged. Legacy-lut's
classification lowers to two byte table loads and bit operations; the CM LUT
keeps high-byte decoding and Unicode fallbacks and introduces indexed byte loads
on the ASCII path. A smaller branch expression does not imply less whole-parse
time.

WASM inspection companions remove only `--strip-all`, retain the shipping
optimization/SIMD/LTO recipe, and are **asserted equal in every non-custom WASM
section** to the timed binaries. Their named disassembly is in `wasm.s`.
`scan_inline` encoded symbol spans: baseline 3,629 bytes, range 3,684, bitset
3,585, LUT 3,529, pair 3,597, legacy-lut 3,298, short 3,693, wide 3,700,
hybrid 3,834. LUT loads use the static data offset 66,752, and the wide candidate
contains bounded `i64.load` instructions with byte alignment followed by
`i64.eq`; there is no hidden memcpy call or all-lane mask extraction in that loop.
These are WASM instructions, **not** V8/JSC optimized machine-code profiles.

The refreshed sampler charges angle scanning approximately 5.2% MD / 3.0% CM on
the article, 0.6% / 0.8% on curl, and 1.5% / 2.2% on tldr. This moderates the
temptation to treat half a megabyte of logical tldr scans as a large native
speedup opportunity: these loops already have SIMD acceleration. Classification
and run-count costs are not isolated cycle measurements; event counts and whole
scanner sample shares are context, not additive cost estimates.

### Completed correctness gates

All eight alternatives plus the unchanged helpers snapshot pass the strict
native ASan/UBSan parser suite and the expanded guarded helper test, including
actual lexer flags for every ASCII pair/marker/dialect. Baseline and LUT pass
the fresh spec, golden, and WASM gates: **649/652** CommonMark examples (same three
exceptions), **682** unchanged goldens, **1,785/1,785** scalar/SIMD ASTs per
dialect, plus C-renderer/JS-consumer comparisons. One aggregate sanitizer command
hit the tool's 120-second timeout after six completed variants; the remaining
three were rerun and passed. No failed parser assertion was suppressed.

## LUT confirmation and decision

Full five-workload/two-dialect matrix, three independent passes per runtime.
Variant order alternates each pass; native rows rotate, and WASM dialect order
also alternates. Runtimes and performance runs are sequential, never concurrent
with other experiment timings or compiler work. Each entry is median **paired**
throughput change; parentheses show winning passes out of three. These are not
ratios of independent overall medians.

| Workload | Dialect | Native | Node WASM | Bun WASM |
|---|---|---:|---:|---:|
| Article | MD | −0.80% (1) | −1.11% (1) | −0.03% (1) |
| Article | CM | +0.10% (2) | −1.28% (0) | +0.13% (2) |
| Moby Dick | MD | −0.19% (1) | −0.93% (0) | −0.81% (1) |
| Moby Dick | CM | −0.04% (1) | −0.96% (1) | −0.89% (1) |
| Wrapped | MD | −0.98% (0) | −0.21% (1) | +1.04% (3) |
| Wrapped | CM | +2.20% (2) | −0.68% (1) | +1.33% (2) |
| curl | MD | +0.49% (2) | −0.41% (1) | +0.38% (2) |
| curl | CM | +1.63% (3) | +0.22% (2) | +1.10% (3) |
| tldr | MD | +2.46% (3) | +0.45% (2) | +0.41% (2) |
| tldr | CM | +1.37% (3) | −0.22% (1) | −0.36% (1) |

There is real pass variation: native wrapped MD changes −0.98%, −0.50%, −9.26%;
Node article MD +0.60%, −1.11%, −14.99%; Bun wrapped CM −6.24%, +1.33%, +3.71%.
Do not turn these medians into precise product-performance promises. Node curl
CM's +2.10% screen contracts to −1.46%, +0.25%, +0.22% in confirmation. Native
curl CM wins all three pairs (+4.96%, +1.63%, +0.27%), and Bun also wins all three
(+1.10%, +4.23%, +0.31%), so the initial signal was followed up rather than
discarded merely for being small.

Two full-matrix native layout screens further bound the interpretation. First,
align functions to 64 bytes; second, align non-fallthrough blocks to 16 bytes and
reverse initial candidate order. Both retain native `-O2` and freestanding policy.

| Workload | Dialect | Function alignment 64 | Block alignment 16, reversed |
|---|---|---:|---:|
| Article | MD | +0.03% | +0.43% |
| Article | CM | +0.42% | +3.69% |
| Moby Dick | MD | −0.83% | −1.60% |
| Moby Dick | CM | −0.64% | +2.74% |
| Wrapped | MD | −4.78% | −1.30% |
| Wrapped | CM | −2.87% | −2.28% |
| curl | MD | −0.32% | −0.67% |
| curl | CM | +0.50% | −0.96% |
| tldr | MD | −0.63% | +4.21% |
| tldr | CM | −0.16% | −0.49% |

Wrapped prose has **zero** run-count/flanking visits, yet its sign and magnitude
change materially. tldr MD is also an untouched classifier path, but varies
between a gain and a loss. These are layout/runtime effects, not evidence of
avoiding classified-neighbor work. The curl CM target does not retain its gain
under both layout controls, and Node confirmation is effectively flat there.

**Initial decision: inconclusive target benefit; do not yet promote the LUT.** Its +156 WASM
bytes, +256 static memory bytes, and extra lookup mechanism are not justified by
this cross-runtime/layout evidence. This is not proof that LUTs are always slower
and not an automatic “below 8.5%” rejection. No combined candidate or WASM-only
fork was tried initially. **Correction:** broad advantage is not required and
the earlier screens were insufficient to reject range/bitset, pair, legacy or
delimiter alternatives. All are reopened in the linked follow-up; a simplicity
tie is appropriate only after the relevant exercising shapes are investigated.

## Initial opportunity ranking and limits (follow-up supersedes decisions)

1. **Investigate layout/selective inlining before another equivalent class
   expression.** curl spends about 15–16% of native core leaf samples in the
   whole inline scanner, but predicate-only substitutions have small, unstable
   whole-parse effects. Native `scan_inline` spans 3.7–4.2 KiB across these
   candidates. Current controls expose layout sensitivity directly. Books have
   at most 0.5% in the inline scanner; their dominant block/bitmap/emission work
   is outside this batch, consistent with the earlier PGO investigation.
2. **HTML/autolink scan specialization, deferred.** tldr has 5,286 accepted
   autolinks per dialect and 10,528 MD / 5,264 CM hit-free 16-byte scan prefixes;
   native angle scanner cost is only about 1.5% / 2.2% of sampled core work.
   Article angle cost is higher (5.2% / 3.0%), despite fewer logical bytes. A
   future experiment should distinguish grammar/dispatch costs from already
   SIMD-accelerated scanning, preserve rejection versus truncation, and measure
   Node/Bun separately. curl's mere availability of 16-byte bounds is misleading:
   only 77 MD / 25 CM scan calls actually have 16-byte hit-free prefixes.
3. **Legacy word-class sharing only with new evidence.** curl has 26,594 MD
   other-ASCII/other-ASCII runs, and the isolated table removes 344 native code
   bytes / 331 WASM function-span bytes. Native screen gains do not establish a
   cross-runtime improvement, and adding 256 static bytes is not free. No shared
   legacy/CommonMark classifier or combination is retained.
4. **Wide delimiter runs: low priority on these workloads.** Nearly all visits
   are lengths one or two; only two length-13 runs can consume a complete word.
   There is no measured basis for tuning a long-run threshold or adding an exact
   SWAR lane-mask decoder to this path. Preserve cheap short runs and scalar code.

No hardware-cycle attribution per predicate, WASM JIT machine-code profile,
browser benchmark, other native ISA, retained-document/GC measurement, formatter
gate, or `npm test` is claimed. Only LUT received full runtime confirmation and
spec/golden/scalar-SIMD gates; the other alternatives received exhaustive helper,
sanitizer/parser, synthetic/spec differential, corpus differential, and screens.
All files under `src/`, shipping build configuration, public contracts, existing
tests, and existing user reports remain untouched. This is a completed first
investigation batch, not a claimed completed optimization of inline parsing.

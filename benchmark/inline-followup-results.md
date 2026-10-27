# Inline parser: mechanistic follow-up — 2026-10-26

This supersedes **decisions**, not raw measurements, in
[`inline-parsing-results.md`](inline-parsing-results.md). A screen did not justify
dropping a candidate; a shape-specific gain can matter even when its corpus
average is small. No minimum percentage or requirement to win every runtime is
used here. The [Decision](#decision) section records the October 27 adoption of
the original bitset plus align16 on native ARM64 only; earlier matrices and the
superseded October 26 no-adopt decision remain below as historical evidence.

## Reproduction and boundaries

Baseline remains the frozen `inline-20261026/baseline` snapshot. At continuation,
HEAD was `bff70be`, and the existing dirty/untracked work was preserved. Baseline
and current `src/parser.c` were checked byte-identical before tracing. Native is
Apple Clang 21 `-O2 -ffreestanding`; WASM is the shared shipping `-Os`/LTO/SIMD
recipe with Homebrew LLVM/LLD 22.1.7. Performance work and builds run sequentially.
Artifacts live in `.benchmark-cache/profiles/inline-followup-20261026/`.

```sh
python3 benchmark/inline-followup.py prepare
python3 benchmark/inline-followup.py refine
python3 benchmark/inline-followup.py shape-build
python3 benchmark/inline-followup.py pads
python3 benchmark/inline-followup.py hold-build
python3 benchmark/inline-followup.py shapes
python3 benchmark/inline-followup.py operations-build
python3 benchmark/inline-followup.py source-check
node benchmark/inline-operations.mjs verify
node benchmark/inline-operations.mjs native-inline 3
node benchmark/inline-operations.mjs native-block16-inline 3
node benchmark/inline-operations.mjs node 3
node benchmark/inline-operations.mjs bun 3
python3 benchmark/inline-followup.py pad-shapes
python3 benchmark/inline-followup.py hold-shapes
```

Use a fresh `INLINE_FOLLOWUP_DIR` to repeat; `INLINE_BASELINE_DIR` selects the
original experiment's snapshots. The new generator refuses to overwrite source
snapshots. `refine` accepts explicit variant names for incremental builds.
Raw traces contain local source excerpts, including the private article; they
must **not** be redistributed. No excerpt is required in the report.

### Real-event replay, rather than favorable artificial strings

The trace records every actual scanner visit in the five workloads/both dialects:
marker, run length, bounded remaining bytes, pointer alignment modulo 32, actual
neighbor code points, document index, and up to 64 following bytes. The latter
preserves the first mismatch and wide-load contents, not just a run of equal
bytes. Every captured run fits the window (maximum 13). All ten tracing-build
logical AST hashes match the ordinary native baseline.

| Trace | Events | Length 1 / 2 / 3 / 13 | Wide-load eligible | Hybrid wide-load eligible | Successful full-word advances |
|---|---:|---|---:|---:|---:|
| curl MD | 42,439 | 40,365 / 1,743 / 331 / 0 | 40,137 | 178 | 0 |
| curl CM | 28,983 | 27,242 / 1,696 / 45 / 0 | 26,917 | 35 | 0 |
| tldr CM | 12,686 | 12,684 / 2 / 0 / 0 | 9,330 | 0 | 0 |
| Article MD | 61 | 61 / 0 / 0 / 0 | 60 | 0 | 0 |
| Book MD | 47 | 45 / 0 / 0 / 2 | 32 | 2 | 2 |
| Wrapped | 0 | none | 0 | 0 | 0 |

This distinguishes two mechanisms: **wide** performs thousands of failed word
probes on short tldr runs; **hybrid** does not enter its wide continuation there
at all. This fact alone does **not** explain a whole-parser regression. It tells
us which operations and code-placement controls must be investigated.

The local harness replays 21,086 curl CM emphasis visits, 61 article CM visits,
34,246 curl MD emphasis visits, and the three full run traces above. It separately
measures classification, flanking given classes, legacy flags, and run counting.
Each case has three independent passes with reversed alternative order; the
middle pass deterministically shuffles documents while retaining each document's
internal event order. WASM uses a fresh instance/process per shape/pass and at
least 2,000 ms warmup **per alternative**, in Node and Bun separately.

Native replay disables auto-vectorization only in this isolated scalar-operation
experiment. A second build aligns non-fallthrough blocks to 16 bytes. The parser
timing builds keep normal shipping compiler policy and the existing SIMD scanner.
Five samples each replay about ten million operations. ns/event includes replay
metadata loads, loop and accumulator; it is not a separately additive parser
phase. Replay records have 128-byte stride and preserve alignment modulo 32, not
the original source cache-line residency. UTF-8 neighbor decoding is outside the
isolated classifier interval and remains unchanged in every parser candidate.

**Harness correction checked in assembly:** the first native replay outlined
`op_class`, and some range/bitset helpers, into per-event direct calls. Its source,
binary, assembly and `operations-native.json` are retained as the outlined
control, **not** treated as pure predicate cost. The inline replay explicitly
inlines the operation and primitive helpers; assembly was checked for absence of
calls to `op_class`, `op_flank`, `op_legacy`, `exp_range`, `exp_bitset`,
`cm_flank_space`, and `cm_flank_punct`. Only the intentionally cold wide-tail call
remains in the hybrid-cold alternative. The sanitizer verifies all operations
against baseline on every replayed event before timing.

## Shapes selected before timing

Selection uses trace counts, not observed speed: curl selects the 40 documents
with highest emphasis visits/byte, requiring at least ten visits. tldr selects
128 documents with highest run visits/byte, requiring at least four. Real files
remain whole documents. The opposite dialect is a non-exercising control for
dialect-specific candidates. tldr's 2,709 zero-run documents and wrapped prose are
additional controls where the modified run arm never executes.

| Shape | Documents | Bytes | All run visits |
|---|---:|---:|---:|
| curl CM active | 40 | 236,615 | 8,275 |
| curl MD active | 40 | 152,345 | 6,331 |
| tldr CM active | 128 | 66,774 | 1,996 |
| tldr CM inert | 2,709 | 1,478,122 | 0 |

The native shape driver preserves the existing AST calibration and five samples,
but adds an opt-in early return before the **separate memcpy benchmark**. This
saves wall time, not timed AST work. All variants and baseline use the same new
unity root; this is a different code-layout control from the original binaries.
Do not pool it with old ratios. AST hashes agree for every measured shape/pair.

### Native shape repetitions

Median paired throughput changes, wins/three in parentheses. Inputs and pair
order rotate across passes; the initial order alternates. These measurements
reopen substantial target signals that the initial corpus screens hid.

| Candidate | Exercising shape | Opposite dialect / tldr inert | Wrapped inert |
|---|---:|---:|---:|
| range | +5.18% (3) | −0.54% (1) | +1.20% (2) |
| bitset | +7.82% (3) | +1.86% (3) | −1.14% (1) |
| lut | +4.19% (2) | −1.03% (0) | +2.48% (2) |
| pair | +2.45% (3) | −0.99% (0) | −0.45% (1) |
| legacy-lut | +4.81% (3) | −1.01% (1) | −2.59% (1) |
| run-short | +6.27% (3) | +2.25% (2) | −1.67% (1) |
| run-wide | −0.08% (1) | −2.45% (1) | +1.99% (2) |
| run-hybrid | +5.24% (3) | +2.35% (3) | −0.32% (1) |
| range-once | +0.99% (3) | +1.18% (3) | −3.46% (0) |
| bitset-once | +3.40% (3) | +0.78% (3) | −1.53% (0) |
| lut-once | +10.20% (3) | −0.64% (1) | +0.20% (2) |
| pair-linear | −0.25% (1) | −1.55% (1) | +2.14% (3) |
| legacy-mask | +3.34% (3) | −0.25% (1) | −2.38% (1) |
| run-peel1 | +5.96% (3) | +4.80% (3) | +1.41% (2) |
| hybrid-cold | +7.09% (3) | +4.20% (3) | +2.03% (2) |
| range-split | +2.48% (3) | +0.75% (2) | −0.73% (1) |
| bitset-split | +5.24% (2) | −0.82% (1) | +1.54% (2) |
| lut-split | +2.12% (2) | +0.61% (2) | −3.19% (1) |

Run candidates' whole-tldr CM medians are short +3.08% (3 wins), wide +3.86% (2),
hybrid +2.60% (3), peel1 +3.87% (3), and cold +3.38% (3). The wide candidate's
active/inert results already caution against attributing its aggregate gain to
successful wide counting (there are zero successful word advances).

Controls still matter: an individual wrapped range pair is +15.27%, despite no
visits. These data are not evidence that every positive cell is local work saved,
nor that non-exercising changes are automatically random noise. More focused
placement controls below test one concrete mechanism.

## Checked hot-site mechanisms and adaptations

### ASCII predicates and CommonMark LUT

Original range/bitset parser builds inline their ASCII predicates, retain the
two UTF-8 step sites and Unicode punctuation calls, and retain `scan_inline`'s
272-byte frame and three direct callers from `resolve_segs`. There is no new
hot classifier call in those original alternatives. Native unsigned ranges use
subtract/range comparisons; the bitset form uses 64-bit mask shifts and bit
tests. These differ from the existing whitespace decision tree and punctuation
ranges, but instruction choice alone does not establish a win.

The original WASM LUT has **four indexed byte-load sites**: whitespace for each
neighbor, then a second load per non-whitespace neighbor for punctuation. The
loads are separated by conditional blocks/Unicode fallback; they were not
coalesced by the compiler. `lut-once` loads class bits once per decoded neighbor
and derives both predicates from those bits. Its WASM has **two** table-load
sites, at the same data offset 66,752, and preserves the Unicode classifier.
Native also avoids re-deriving the two classes and uses a 256-byte scanner frame.
This is a concrete surrounding-code adaptation, not another table-size guess.

The same adaptation was tested for ranges and bitsets. Unlike LUT, native Clang
outlines `exp_class_once` into **two calls on every emphasis run** for these two
versions. A split refinement forces only the small ASCII path inline and keeps
Unicode behind a cold function. Assembly confirms the per-run calls disappear;
`exp_class_unicode` is only on the high-code-point path. The split improves the
target relative to the outlined-once versions, but does not simply reproduce all
of the original range/bitset gains. Call overhead is a checked difference, not a
claim that it explains every percentage point.

### Pair flanking table and legacy word bits

The 18-byte pair table replaces Boolean eligibility with class construction,
index arithmetic and one indexed byte load. The original scanner's frame stays
272 bytes. `pair-linear` replaces the nested class selections with arithmetic on
the mutually exclusive class Booleans; the native scanner frame becomes **288**
bytes. Its target result does not improve on the original table. Fewer source
conditionals did not imply lower register pressure.

The original legacy LUT lowers to two byte loads, bit tests/shifts and a
conditional continuation for the whitespace case, reducing the scanner frame
from 272 to **256** bytes. `legacy-mask` replaces logical short-circuit word tests
with normalized bitwise masks. Inspection shows it removes that branch but adds
unconditional `eor`, shifted `tst` and `csel` work to form the flags. Both versions
are retained as experiments and measured on actual legacy visits, not CM's
different word semantics. The native dense-shape results favor the original
table (+4.81%) over the branchless refinement (+3.34%).

### Run counting, short peel and cold continuation

Scalar uses bounded byte loads/comparisons. Short and hybrid add one/two explicit
early exits; wide adds bounded unaligned word equality then scalar completion.
The native and WASM wide loops contain actual word loads/equality, not a memcpy
call or an exact-lane SWAR mask. Real replay includes the word that fails, so the
cost of the 9,330 tldr probes is measured rather than modeled as all-equal bytes.

`run-peel1` tests just the second byte before falling back to the scalar loop;
it avoids the second explicit early-exit test. `hybrid-cold` preserves the first
two cheap tests, but outlines only the wide continuation. Assembly has two cold
call sites (ticks/emphasis), neither executed by the tldr traces. Baseline,
short, wide, hybrid, peel1 and cold keep the same 272-byte scanner frame. All
originals retain the same three `resolve_segs` call sites. The original hybrid
does **not** acquire a new classifier/scanner call or larger frame that would
by itself explain the −14.79% screen.

## Placement controls: actual addresses, not a label

The scanner's start address is identical between baseline and original LUT/
hybrid in a common build. Its changed body length moves **later** hot functions:
`resolve_tokens` and `emit_text_lines`, among others. Thus “scanner start
alignment changed” is not the checked explanation. Early callers also remain at
the same addresses. This matters for wrapped prose: text emission executes even
though delimiter counting does not.

Two control families were built before timing. Never-called padding functions
with 0/8/16/24 NOPs shift the code by known amounts; symbol inspection confirms
scanner start residues 8/40/8/40 modulo 64, with both variants shifting equally.
A stronger control aligns `resolve_tokens` to 4 KiB. This is an investigation
build, not a shipping flag. It pins all of these hot functions to **identical
absolute addresses** across baseline, LUT, LUT-once, hybrid and hybrid-cold:

| Function | Address in hold build |
|---|---|
| `parse_doc` | `0x100002c04` |
| `resolve_segs` | `0x1000123e0` |
| `scan_inline` | `0x100015214` |
| `resolve_tokens` | `0x100017000` |
| `emit_text_lines` | `0x10001b194` |
| `scan_angle` | `0x10001bd28` |

This controls a specific downstream-code-placement difference. It does not pin
read-only table cache residency, dynamic instruction flow within the scanner,
CPU frequency or OS interference. A/A and original-driver hybrid repeats are
separate timing-drift controls, not presumed explanations of an old outlier.

## Correctness before refinement timing

The first ten refinements pass the actual lexer flag exhaustive ASCII-pair test,
guard-page/alignment/bounded-load tests and native strict ASan/UBSan parser suite.
The added peel1 operation is included in the guarded comparison. All refinements
match baseline on 38,163 synthetic/spec inputs per dialect and all 6,432 corpus
documents per dialect before their parser timings. Replay checks every local
alternative on every captured event under ASan/UBSan before operation timing.
No diagnostic counter appears in a parser timing build. Unicode behavior and
the freestanding/source-borrowing/arena/dialect contracts remain unchanged.

## Real-visit operation results

Median ns/event over the three independent passes (each pass has five samples).
These include replay loads and loop overhead, and cannot be added to or
subtracted from whole-parser timings. Native here is the explicitly inlined
replay; the outlined control is not used to rank predicate cost.

| Operation / real trace | Native | Node | Bun |
|---|---:|---:|---:|
| CM predicates / curl | 3.165 | 3.767 | 4.086 |
| CM ranges / curl | 2.836 | 3.816 | 2.772 |
| CM bitsets / curl | 2.017 | 3.155 | 2.001 |
| CM LUT / curl | 1.986 | 2.416 | 1.791 |
| CM LUT-once / curl | 2.297 | 2.912 | 1.892 |
| Boolean flanking / curl | 1.114 | 1.592 | 1.511 |
| Pair-table flanking / curl | 1.147 | 1.296 | 1.267 |
| Legacy predicates / curl | 2.397 | 3.487 | 4.029 |
| Legacy LUT / curl | 1.155 | 1.419 | 1.404 |
| Scalar runs / tldr | 1.113 | 1.145 | 1.147 |
| Short runs / tldr | 1.011 | 1.106 | 1.083 |
| Wide runs / tldr | 2.299 | 2.106 | 2.118 |
| Hybrid runs / tldr | 1.011 | 1.088 | 1.062 |
| Peel-one runs / tldr | 1.010 | 1.085 | 1.090 |
| Cold-wide continuation / tldr | 1.002 | 1.080 | 1.072 |

The second native replay layout retains the key local differences: curl CM
predicates/bitset/LUT are 3.146/1.956/1.975 ns; legacy predicates/LUT are
2.408/1.155 ns; tldr scalar/short/wide/hybrid are 1.106/0.997/2.275/1.014 ns.
These are observed shape-local advantages, not a reason to demand large corpus
averages or universal runtime wins.

Checked interpretations and open questions:

- **Range/bitset:** the bitset's local advantage survives the second replay
  layout in both curl and article traces. Range is target-dependent: flat in
  Node's curl replay, faster in native and Bun. Original predicates are inlined
  in the parser; the slower outlined-once refinements do not disprove the
  original bitset mechanism. Parser/Unicode-path placement still needs control.
- **LUT:** once-per-neighbor is *slower* in the isolated replay despite the
  parser shape's +10.20% result. It fixes repeated WASM load sites and changes
  native frame size, but the large parser difference cannot honestly be
  attributed to lookup count alone. The pinned downstream placement experiment
  is needed before deciding how much is local dataflow versus surrounding code.
- **Pair table:** native replay is slightly slower (also in the second layout),
  while Node and Bun are faster. Do not reject the WASM opportunity from native
  results or promote native from the dense-shape result alone. Class/index
  construction and target code generation are part of this operation's cost.
- **Legacy LUT:** a substantial local reduction appears in all three runtimes
  and the second native layout. Its branchless refinement is not uniformly
  better: it adds unconditional flag work and is slower natively and in Node,
  faster in Bun. The original table remains a live parser candidate.
- **Wide counting:** replay includes actual first mismatches and validates that
  the eager word probes are costly on real short runs, not merely that long
  matches are rare. This supports rejecting *eager wide entry on these short
  shapes*, not abandoning a bounded long-run continuation or short-path gains.
- **Short/hybrid/peel-one:** the local short-run advantage is repeatable, and
  hybrid's wide arm is not entered in tldr. The old −14.79% parser screen is
  therefore unresolved whole-parser evidence, not a demonstrated expensive
  long-run algorithm. Original-driver repeats and inert/pinned-placement
  controls must decide whether there is a maintainable parser gain.

No candidate is dropped on aggregate percentage, source complexity, or a single
screen. A local win is sufficient to advance; retaining production code still
requires repeatable whole-parser benefit on its exercising shapes and checks
that other shapes are not meaningfully harmed. Unexplained differences remain
open rather than being labelled noise or layout by assumption.

## Original-driver repetitions after reopening the screens

Five alternating independent passes on complete curl and tldr, preserving the
original shipping-configuration driver (including its untimed, separate memcpy
benchmark). Median paired throughput change; winning passes out of five in
parentheses. All corpus AST hashes agree. Raw files are
`inline-20261026/<candidate>/native-5-subset.json`.

| Candidate | curl MD | curl CM | tldr MD | tldr CM |
|---|---:|---:|---:|---:|
| range | +2.59% (4) | +0.59% (3) | +0.12% (3) | −2.69% (0) |
| bitset | +0.09% (4) | +2.71% (5) | +3.91% (4) | +0.50% (4) |
| pair | −3.38% (2) | +1.79% (3) | +1.61% (4) | +0.61% (3) |
| legacy-lut | −0.84% (2) | −0.99% (2) | +2.85% (5) | −1.11% (2) |
| run-short | −0.29% (2) | −0.37% (2) | +1.22% (4) | +0.14% (3) |
| run-wide | −2.31% (1) | −0.92% (2) | −3.31% (0) | +3.61% (4) |
| run-hybrid | −0.09% (2) | −2.57% (1) | +0.87% (3) | −0.24% (2) |

The hybrid tldr CM −14.79% screen does not repeat at that magnitude: the five
pairs are +0.26%, −2.20%, −0.24%, −9.08%, +1.98%. This is **not** proof of a
particular timing-noise cause or of harmlessness: curl CM loses four pairs, and
the discrepancy with dense-shape gains remains to be isolated. Other substantial
outliers also remain visible: pair curl CM −25.76% in one pass; short tldr MD
−19.34% in one pass. A/A and pinned-placement measurements are separate controls,
not assumptions used to erase these observations.

Bitset curl CM now wins all five original-driver pairs (+1.37% to +6.78%),
consistent with the dense shape and real-event replay. This is a stronger live
candidate than its initial Node screen suggested. Its untouched Markdown gains
are not credited to faster CommonMark classification. Range tldr CM loses all
five pairs (−0.52% to −3.43%); this is a regression to investigate, not hide in
the curl gain. Legacy LUT's local advantage and dense curl gain do not reproduce
on whole curl, while tldr MD wins all five: input mix, caller/frame and placement
controls were required before selecting or rejecting it, and the final table
records why it was not adopted.

## Pinned downstream placement: measured, not inferred

Three alternating passes using the hold binaries described above. `nm` was
rechecked: all six listed hot-function addresses are exactly equal across these
five executables (`placement-addresses.json`). No recompilation or counters are
involved in these timing runs. Raw samples: `shapes-hold.json`.

| Candidate | Exercising shape | Other dialect / tldr inert | Wrapped inert |
|---|---:|---:|---:|
| LUT | +6.72% (3/3) | −0.96% (1/3) | +0.32% (2/3) |
| LUT-once | +11.50% (3/3) | +0.29% (2/3) | −0.29% (1/3) |
| Hybrid | +0.05% (2/3) | +0.40% (3/3) | +0.23% (2/3) |
| Hybrid-cold | +0.29% (2/3) | +1.44% (2/3) | −0.44% (1/3) |

LUT-once's target pairs are +14.89%, +9.55%, +11.50%. The target advantage
survives removal of this particular downstream-placement difference. It is not
explained away by the earlier mixed layout screens, and now merits full-matrix
confirmation. The original LUT also has a target advantage in this control.
Native frame/dataflow and WASM repeated-load evidence remain relevant; the
isolated LUT-once replay being slower prevents attributing the entire gain just
to table loads.

Hybrid's target pairs are +0.05%, +0.92%, −0.50%, versus +5.24% median in the
unconstrained shape build. Hybrid-cold is +0.54%, +0.29%, −0.23%, versus +7.09%.
Changing downstream placement removes most of those earlier parser advantages
in this control. This supports a **placement contribution**, not proof that
every old loss was layout, that short-run cost is unchanged, or that another
integration cannot preserve the local saving. The independently measured
short-run saving remains real in the replay. Peel-one remains a simpler live
integration candidate; no general SIMD counter is justified by these results.

LUT-once's shipping-recipe WASM is 78,098 B (**+68 B** versus baseline), native
`__text` 146,208 B (**−180 B**), logical table 256 B. Peel-one is 78,027 B
(**−3 B**) and native `__text` 146,368 B (**−20 B**), without a table. These do
not add per-document allocations. The original bitset's footprint remains
−44 WASM bytes / +88 native `__text` bytes, with no new static table.

## A/A control and Node whole-parser shapes

Five original-driver A/A pairs use the **same frozen binary** on both sides.
They measure process/order variability, not candidate cost:

| Workload/dialect | Five paired apparent throughput changes |
|---|---|
| curl MD | +2.54, −0.16, +0.13, +0.35, −0.67% |
| curl CM | −2.00, −0.14, +0.17, −0.55, +1.20% |
| tldr MD | −0.21, −0.11, −1.66, +2.01, +2.53% |
| tldr CM | +0.47, −0.01, −0.63, +0.54, −4.20% |

This establishes measurable variation under the current protocol. It does **not**
reproduce the earlier 14–26% outliers or prove their cause. Neither a fixed
percentage cutoff nor automatic subtraction of A/A variation is used.

A clean A/A rerun on an otherwise idle machine gives five paired apparent
changes of +5.01, −4.96, −1.29, −0.82, +0.49% for curl/Markdown; −1.00, −0.90,
−0.70, −1.06, +0.38% for curl/CommonMark; +3.58, −2.29, −4.76, +0.94, −0.64% for
tldr/Markdown; and −1.16, +2.88, −0.60, +1.11, −0.46% for tldr/CommonMark.
The medians are −0.82%, −0.90%, −0.64%, −0.46%. These observations show large
individual swings and negative medians in this run, not a proven stable
position/order bias. This is a control on interpretation, not a correction
applied to candidate numbers.

A dedicated five-pass A/A on the wrapped-prose document, added because several
candidates show their largest loss there, gives +0.30, −3.44, +1.99, −6.97, −1.76%
for Markdown (median −1.76%) and −2.96, −5.68, +2.13, −2.98, −0.90% for CommonMark
(median −2.96%). Wrapped has more negative medians in this run, without proving
a stable bias or explaining candidate losses. Candidate wrapped figures are reported raw; the control is not
subtracted from them. Raw file: `aa-native-5-wrapped.json`.

Node shape comparisons use the existing shipping-WASM core worker, 2,000-ms
warmup, three alternating independent passes. All AST signatures agree.

| Candidate | Exercising shape | Other dialect / tldr inert | Wrapped inert |
|---|---:|---:|---:|
| range | +0.42% (2/3) | −1.00% (1/3) | −0.20% (1/3) |
| bitset | −1.31% (1/3) | −1.93% (1/3) | −0.94% (0/3) |
| LUT-once | +3.85% (3/3) | −2.33% (0/3) | +0.43% (2/3) |
| pair | +1.38% (3/3) | +0.68% (2/3) | −0.30% (0/3) |
| legacy LUT | +2.94% (3/3) | +0.16% (2/3) | +3.02% (2/3) |
| peel-one | +0.65% (2/3) | −0.47% (1/3) | +1.61% (2/3) |

LUT-once's active pairs are +3.85%, +2.08%, +7.11%; its unchanged Markdown
control is −2.33%, −1.77%, −7.53%. That control loss must be investigated before
shared adoption, even though the target gain repeats. The native A/A control is
not evidence about Node's cause. An optimizing-V8 scanner disassembly diagnostic
is prepared separately from timing; forced-tier inspection must not be confused
with the shipping warmup protocol.

Legacy LUT's target pairs are +2.94%, +2.94%, +3.10%. Pair-table gains are +1.40%,
+0.75%, +1.38%, consistent with its WASM-specific local advantage; these remain
live small-gain candidates. Bitset's native gain does not reproduce in Node's
exercising shape; its target-specific selection remains deferred pending the full
Node/Bun matrix. Peel-one has substantial control outliers (tldr inert −14.81% in
one pass, wrapped +11.92% in another); neither median alone settles its
integration.

Raw evidence: `aa-native-5.json` and `shapes-node-3.json`. The Node pass predates
the added same-dialect zero-run tldr control for classifier candidates; the Bun
follow-up includes it. No missing control is claimed as completed.

## Full native LUT-once confirmation and Bun shapes

LUT-once's full five-workload matrix, three alternating native shipping-driver
passes, median paired throughput changes:

| Workload | Markdown | CommonMark |
|---|---:|---:|
| Article | +0.04% (2/3) | +1.55% (3/3) |
| Prose | −0.30% (1/3) | +0.07% (2/3) |
| Wrapped prose | −2.28% (1/3) | −0.91% (1/3) |
| curl | −4.64% (0/3) | +3.83% (3/3) |
| tldr | +0.35% (2/3) | +0.03% (2/3) |

curl Markdown loses −4.64%, −1.31%, −6.57%; CommonMark gains +3.83%, +0.65%,
+3.94%. This is not an acceptable tradeoff to hide in an average. The full
pinned-address native comparison and full Node/Bun matrices were then required
and are reported below. Raw file: `confirmation-native-3.json`.

Bun's three independent shape passes (2,000-ms warmup) give:

| Candidate | Active | Opposite dialect / tldr inert | Wrapped | Same-dialect tldr inert |
|---|---:|---:|---:|---:|
| range | −2.41% (0/3) | +0.67% (2/3) | −1.07% (1/3) | −3.40% (1/3) |
| bitset | +5.03% (3/3) | +1.36% (2/3) | −1.09% (1/3) | −0.79% (1/3) |
| LUT-once | +0.94% (2/3) | −4.83% (1/3) | −1.20% (1/3) | −1.94% (0/3) |
| pair | −3.49% (0/3) | −2.79% (0/3) | −1.82% (1/3) | −0.17% (1/3) |
| legacy LUT | −0.40% (1/3) | −3.44% (0/3) | −1.16% (1/3) | +0.41% (3/3) |
| peel-one | +0.15% (3/3) | +0.32% (2/3) | −0.34% (1/3) | — |

All signatures match. A Bun LUT-once wrapped-prose pair loses −32.01%; this is
retained in the raw samples and is not treated as evidence of classifier work
on a zero-visit input. Likewise, the much faster local pair-table replay does
not explain its slower whole-parser active shape. These are unresolved runtime/
integration questions, not grounds for pooling Node and Bun into a mean.

LUT-once, peel-one and the original bitset also pass the strict spec, golden and
scalar/SIMD WASM gates: 649/652 CommonMark, unchanged goldens and no differential
increase. Their per-snapshot gate logs are retained. This adds to, not replaces,
their earlier exhaustive/helper/sanitizer and corpus AST checks.

## Further checked code differences

Native baseline `scan_inline` block `LBB49_68` emits **eight save instructions
for nine live values before the ASCII/high-byte test**, even when the neighbors
are ASCII and no Unicode call is taken. LUT-once's ASCII path instead has one
`str x0, [sp,#32]` and corresponding reload before the two byte-table loads.
This is actual surrounding scanner work missing from the isolated predicate
replay. It provides a concrete explanation for why the parser benefit need not
track the isolated once-versus-repeated lookup ranking. It is not a cycle-level
allocation of every percentage point.

There is also a checked adverse change in the **untouched legacy arm**:
LUT-once stores its `next` value to `[sp,#24]`, then reloads it in the word-flag
path (`LBB49_64` / `LBB49_114`). Baseline keeps that value in a register on the
corresponding path. This creates real extra legacy-path work; it is not correct
to assert that all untouched-dialect differences must be placement or noise.
Its contribution to the full curl loss still needs a discriminating control.

Two bounded adaptations are implemented for that control, not yet credited with
any gain: `lut-flag-call` isolates the complete CM decision behind one CM-only
direct call to constrain interference with legacy temporaries; `ascii-guard`
keeps the original predicates and makes the all-ASCII/no-Unicode-call branch
explicit, testing save-context placement without a LUT. Both must pass the
same correctness checks before timing. Call overhead and duplicated code are
costs to measure, not assumed improvements.

Optimizing V8 machine code was captured in **separate diagnostic processes**
with Liftoff disabled, never used for throughput claims. Scanner function index
35 compiles with a 368-byte stack subtraction in both versions; its body shrinks
27,360 → 26,656 B. The inspected `resolve_segs`, `resolve_tokens`, and
`mm_parse_dom` body sizes, instruction counts and stack subtractions are
unchanged. Thus a larger V8 scanner frame is **not** the checked explanation
of the Node legacy loss. Static stack-reference counts are not dynamic cycle
costs, and this forced-tier inspection does not prove tiering was settled in
every timed process. Raw code and extracted function listings are `jit-*.txt`,
`jit-*.asm`, and `jit-summary.json`.

## Quiet-machine reruns

The first rerun after the contention report was not fully isolated: the
`phase-inspect` process ran from 13:06:26 to 13:06:38 while the Node confirmation
was still in progress. Native and Bun later finished with no other measurement
or diagnostic process running. File timestamps are retained; the contaminated
Node pass is reported as raw evidence, not as a quiet confirmation.

Native, three alternating shipping-driver passes, median paired change (wins
out of three in parentheses):

| Candidate | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| LUT-once | +0.22 (2/3) / +1.13 (2/3) | −0.33 (1/3) / +1.20 (2/3) | −0.55 (1/3) / +0.37 (2/3) | −1.15 (1/3) / **+3.81 (3/3)** | +0.61 (2/3) / −0.70 (1/3) |
| CM-decision call | −0.28 (1/3) / +0.47 (2/3) | +0.11 (2/3) / +0.68 (2/3) | +1.65 (2/3) / +1.51 (2/3) | −1.13 (0/3) / +1.37 (3/3) | +1.54 (2/3) / +0.96 (2/3) |

LUT-once's curl/CommonMark pairs are +3.81%, +4.33%, +3.43%; its curl/Markdown
pairs are −1.24%, −1.15%, +0.04%. The target gain survives a much quieter
machine, while the Markdown cost does not disappear. The isolated CM-decision
call has a smaller curl/CommonMark gain (+1.53%, +1.37%, +1.01%) and a smaller
curl/Markdown loss (−1.85%, −1.11%, −1.13%); its tldr gains are positive in
both dialects. Neither is adopted on these native numbers alone.

Bun, same three-pass protocol, kept separate from Node:

| Candidate | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| LUT-once | −2.20 (0/3) / −1.02 (0/3) | +0.65 (2/3) / +0.46 (2/3) | +0.81 (2/3) / +5.66 (2/3) | **−3.16 (0/3)** / −1.28 (2/3) | +0.43 (2/3) / +0.60 (3/3) |

Bun's curl/Markdown loss repeats in every pair (−2.18%, −3.16%, −6.54%) and its
article loss repeats in every pair. This is not the same pattern as native. A
native-only selection would avoid these WASM regressions only if the WASM build
is explicitly kept on the baseline path; that is a target-dependent source
change, not an assumption that the same code is neutral under Bun.

The clean Node rerun (no other benchmark or diagnostic process) does not
reproduce the earlier positive Node screen:

| LUT-once | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Node | −0.03 (1/3) / +0.40 (2/3) | −0.22 (1/3) / +0.32 (2/3) | −0.20 (1/3) / −0.80 (1/3) | +0.26 (2/3) / +1.01 (2/3) | −2.01 (0/3) / +0.81 (3/3) |

Curl/CommonMark pairs are +2.94%, +0.53%, +1.01%; tldr/Markdown pairs are
−3.12%, −1.45%, −2.01%. This is not a repeatable Node target gain. The earlier
contaminated pass is retained separately and is not substituted for this run.
Raw file: `confirmation-node-3-clean.json`.

The contaminated Node pass gave curl MD +0.51%, curl CM +0.90% with one +8.01%
outlier, and prose MD +3.77%; those are recorded in
`confirmation-node-3-quiet.json` but are not used to rank the candidate. A clean
Node rerun is required. The requested five-workload quiet confirmation of the
CM-decision call is recorded below.

## CM-decision call: generated code and WASM status

The `lut-flag-call` snapshot keeps one direct call to `_exp_cm_flags` in native
`scan_inline` and one direct `call` to the same helper in WASM. The helper is
entered only from the CommonMark branch; the legacy Markdown branch bypasses it.
The native scanner frame drops from 272 to 224 bytes and native `__text` from
146,388 to 146,184 bytes. The helper itself has its own 80-byte native frame.
WASM grows from 78,030 to 78,161 bytes (+131 B), and the helper is emitted as a
separate function at `0x10b84`; this is a real call cost, not an inlined table
lookup.

Node and Bun have not shown a gain for this helper. The clean five-workload,
two-dialect confirmation (three alternating passes) gives:

| Runtime | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Node | −0.22 (1/3) / +0.03 (2/3) | +0.05 (2/3) / −0.94 (1/3) | −0.04 (1/3) / +0.76 (2/3) | +0.44 (2/3) / −0.85 (1/3) | −0.39 (1/3) / −2.84 (1/3) |
| Bun | +0.04 (2/3) / +0.22 (2/3) | +0.47 (2/3) / −0.12 (1/3) | −0.13 (1/3) / −0.16 (1/3) | +0.29 (2/3) / +0.95 (2/3) | −0.60 (0/3) / −0.07 (2/3) |

Node's tldr/CommonMark pairs are +0.09%, −2.84%, −3.63%; Bun's curl/CommonMark
pairs are +0.97%, −0.51%, +0.95%. There is no consistent WASM target gain. The
native gain is therefore not evidence for the WASM form. If this mechanism
advances, the production build needs either a native-only guard or a form that
does not add the WASM call; a single unconditional helper would trade a native
gain for a WASM risk that the measurements do not support. Raw files:
`confirmation-node-3-quiet2.json`, `confirmation-bun-3-quiet2.json`.

A later five-pass native confirmation (quiet machine, same shipping driver) is
more informative than the three-pass quiet screen:

| CM-decision call | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Native | −0.07 (1/5) / −0.41 (1/5) | −0.72 (0/5) / +0.34 (4/5) | −0.12 (2/5) / −2.44 (2/5) | −0.04 (2/5) / **+2.05 (5/5)** | +0.82 (4/5) / −1.02 (1/5) |

Curl/CommonMark is the cleanest result in this whole batch: +2.55%, +2.05%,
+2.03%, +1.59%, +2.11%, every pass positive and tightly grouped. Curl/Markdown
is neutral at −0.04%. That is a real native curl gain, not an aggregate artefact.
It is not enough for adoption: prose/Markdown loses every pass (median −0.72%),
tldr/CommonMark loses four of five (−1.02%), and wrapped/CommonMark is unstable
(−8.21%, −9.50%, +4.32%, +2.86%, −2.44%). The three-pass wrapped gains did not
survive the longer run. Raw file: `confirmation-native-5-flag-full.json`.

## Unified table: an integration that also changes the legacy path

LUT-once's adverse native effect was a store/reload on the untouched legacy path
(`LBB49_64`/`LBB49_114`). The unified refinement computes one byte class per
neighbour before the dialect branch. Markdown uses that table's Markdown-space
and word bits; CommonMark uses its space and punctuation bits, with the existing
codepoint fallback only for a non-ASCII neighbour. The Markdown branch never
decodes a codepoint, so high-byte Markdown neighbours remain boundaries exactly
as before. NUL is classified as whitespace in the table, preserving the explicit
start/end-of-line exclusions.

Correctness before timing: the guarded/ASan helper test, native strict
ASan/UBSan parser suite, 38,163 synthetic/spec inputs per dialect, and all 6,432
corpus documents per dialect all agree with baseline. Strict spec/golden/
scalar-SIMD WASM gates remain 649/652 CommonMark with unchanged goldens and no
new differential failure. This is a separate refinement, not a retroactive
claim about the first ten.

The unified native `__text` is 145,888 bytes (500 bytes smaller than baseline);
WASM is 77,767 bytes (263 bytes smaller); the byte table is 256 bytes. The
native scanner frame is 272 bytes, the same as baseline rather than LUT-once's
256. No per-document allocation changes.

Native three-pass screen on curl and tldr only:

| Unified | curl MD | curl CM | tldr MD | tldr CM |
|---|---:|---:|---:|---:|
| Median / wins | +2.10% (2/3) | +1.31% (2/3) | +0.59% (2/3) | +0.50% (2/3) |

The curl/CommonMark target gain is smaller than LUT-once's and one pass loses
−2.01%; the curl/Markdown loss turns into a small gain. This screen was not enough
to select it.

The full confirmation uses five native shipping-driver passes and three
alternating passes per WASM runtime. Native, median paired change (wins in
parentheses):

| Unified | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Native | −0.30 (2/5) / **+1.50 (5/5)** | −0.40 (2/5) / +0.69 (3/5) | −1.94 (2/5) / −0.59 (2/5) | +0.49 (3/5) / **+1.76 (4/5)** | −0.70 (1/5) / **−0.83 (0/5)** |

Native's article/CommonMark pairs are +1.13%, +1.65%, +3.73%, +0.74%, +1.50%;
its tldr/CommonMark pairs are −0.11%, −0.86%, −0.83%, −1.51%, −0.41%. The
mechanism therefore helps the article and curl CommonMark shapes but slows tldr's
short-run CommonMark shape in every pass. Wrapped/Markdown is also negative in
the median but not in every pass (+1.49, −2.46, +1.82, −4.29, −1.94).

WASM results, same three-pass protocol:

| Unified | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Node | +0.76 (3/3) / +0.29 (2/3) | +0.43 (2/3) / **+1.34 (2/3)** | +0.55 (3/3) / +0.69 (2/3) | +0.91 (3/3) / **+2.33 (3/3)** | +0.22 (3/3) / +0.35 (2/3) |
| Bun | −0.78 (0/3) / −0.52 (0/3) | +0.05 (2/3) / +0.32 (3/3) | −3.02 (1/3) / −0.51 (1/3) | **−1.97 (0/3)** / −0.87 (1/3) | −0.05 (1/3) / +1.14 (2/3) |

Node is non-negative in every cell, with curl/CommonMark +2.33%, +2.42%, +1.15%.
Most cells are below 1%, which is inside the clean A/A swings, so uniformity is
not by itself proof of a broad effect. Bun's article and curl Markdown cells are
negative in every pass; its wrapped/Markdown median includes −9.41%, +5.97%,
−3.02%.

Unconditional adoption is not supported: the same source slows native tldr
CommonMark in every pass and Bun's Markdown article/curl in every pass, while the
Node gains are mostly small. A native-only split would avoid the Bun losses but
would still carry native tldr/CommonMark −0.83% and would forfeit Node's
curl/CommonMark gain. The isolated legacy-LUT replay was *faster* in native, Node
and Bun, so the Bun Markdown loss contradicts a direct legacy-classifier cost
explanation. The generated WASM scanner does change (27 → 28 locals; body
73,344 → 63,497 B; start stays at `0xa227`), but that is a checked code
difference, not a proven cause of the Markdown regression. It remains unresolved
and blocks a WASM adoption. Raw files:
`confirmation-native-5-unified-full.json`,
`confirmation-node-3-unified-full.json`,
`confirmation-bun-3-unified-full.json`.

## Bitset full native matrix and placement control

`bitset` was the remaining candidate with a strong native signal but only a
four-workload subset. Its full five-pass native matrix changes the picture:

| Bitset | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Native | +0.74 (3/5) / **+1.89 (5/5)** | +0.63 (3/5) / −0.46 (2/5) | +1.73 (4/5) / **−7.62 (2/5)** | +0.07 (3/5) / **+2.75 (5/5)** | **+2.15 (5/5)** / +0.02 (3/5) |

Curl/CommonMark pairs are +4.32%, +3.33%, +2.23%, +2.75%, +2.24%; article/
CommonMark is positive in every pass; tldr/Markdown is positive in every pass
(+2.15%, +1.07%, +2.60%, +2.47%, +0.98%). Those are the strongest native target
signals in the batch. Wrapped/CommonMark is the problem: +2.61%, −8.00%, +8.11%,
−8.67%, −7.62%. The dedicated wrapped A/A above is −2.96% median. This suggests
caution about variability, but does not establish protocol bias or explain any
part of the candidate loss; the A/A median is not subtracted.

A pinned-address build was used to test whether the wrapped loss is downstream
placement. `resolve_tokens` is aligned to 4 KiB in both the baseline and bitset
hold builds; `scan_inline`, `resolve_tokens` and `emit_text_lines` then have
identical absolute addresses in the two binaries. The scanner body and the
bitset classifier are unchanged. Five passes give:

| Bitset hold | Article MD / CM | Prose MD / CM | Wrapped MD / CM | curl MD / CM | tldr MD / CM |
|---|---:|---:|---:|---:|---:|
| Pinned layout | +1.60 (4/5) / +0.59 (3/5) | −0.10 (2/5) / −0.78 (2/5) | −0.36 (2/5) / **+2.32 (3/5)** | −0.46 (2/5) / +1.78 (4/5) | −0.87 (2/5) / +0.28 (3/5) |

The wrapped/CommonMark loss disappears under the pinned layout (+2.32%), while
curl/CommonMark retains +1.78% (4/5). This is a suggestive placement control,
not proof that downstream placement causes the shipping-layout loss or that
the predicate cannot contribute. The hold numbers use
the shape driver (same AST timing loop, early return before the separate memcpy
benchmark), so they are a layout control and are not pooled with the
shipping-driver table above. It is **not** an adoption result: the 4 KiB alignment
is an investigation build, not a shipping flag; the shipping bitset still slows
wrapped prose; and the hold run has its own large outliers (wrapped MD −13.28%,
tldr MD −15.07%). The report does not subtract A/A observations or substitute the hold
layout for the shipping binary. Raw files:
`confirmation-native-5-bitset-full.json`,
`confirmation-native-5-bitset-hold-full.json`.

## Decision

### Adopted October 27: native ARM64 original bitset + align16

Adopt the original bitset CommonMark emphasis classification and explicit
16-byte `resolve_tokens` alignment (declaration and definition), guarded by
`defined(__aarch64__) && !defined(__wasm__)`. WASM and other native architectures
retain the baseline source paths. This supersedes the earlier no-adopt decision
for this combined candidate only. No LUT, run-counting refinement, diagnostic
helper/counter, allocation or dialect change is included. Masked shifts avoid
shift-width UB; the existing CommonMark Unicode fallback is preserved.

Measured evidence is **reused, not new timing**. The following links point to
local, untracked evidence; the shipping comparison summary is retained here so
this decision remains readable without the benchmark cache:
[balanced October 27 report](../.benchmark-cache/profiles/inline-bitset-balanced-20261027-01/report.md)
and [shipping-baseline October 27 report](../.benchmark-cache/profiles/inline-bitset-shipping-20261027-01/report.md).
The latter compares the exact combined candidate against the default shipping
baseline: curl/CommonMark median +3.209%, 7/8 positive; baseline-first +3.247%
(4/4), bitset-first +2.885% (3/4). No workload/dialect had substantial repeatable
losses across both execution orders in that run. Wrapped losses remain observed,
not explained or tuned: CommonMark median +0.212%, range −8.470% to +11.361%,
4/8 positive; Markdown +2.118%, −2.812% to +24.542%, 5/8 positive. Adoption uses
the authorized deferral of wrapped-prose optimization, not a universal-win claim.
A/A and layout controls are suggestive; neither placement causality nor stable
bias is established. No new long benchmark matrix was run.

Eight balanced rounds against the default shipping baseline, median throughput
change and positive pairs (not an aggregate across workloads):

| Workload | Markdown | CommonMark |
|---|---:|---:|
| Article | +0.449% (5/8) | +1.581% (6/8) |
| Prose | +1.807% (6/8) | +1.173% (5/8) |
| Wrapped prose | +2.118% (5/8) | +0.212% (4/8) |
| curl | +2.434% (7/8) | +3.209% (7/8) |
| tldr | +1.277% (6/8) | +2.540% (7/8) |

All ten medians are positive, but several cells have large swings. In particular,
tldr/CommonMark includes a −22.516% pair; its other seven pairs and both order
medians are positive. Wrapped order medians are +7.295% / −0.498% for Markdown
and −1.433% / +0.746% for CommonMark. These observations support deferring wrapped
optimization, not claiming a reliable wrapped gain. A/A observations are not
subtracted from any figure.

Integration evidence:
[inline-bitset-integration-20261027-01](../.benchmark-cache/profiles/inline-bitset-integration-20261027-01/).
Before modification, production parser bytes matched the frozen baseline
(`76c860577027931a7902652e4c96a1ce50373a1f47d0c019a8812d8b31f42b57`).
The integrated parser SHA-256 is
`63c00a6df41eb622a82aeb7d6bed3ae3024b7079ed2d29768c9aa3da8db08c53`.
The shipping native AST build used Apple clang 21.0.0 on the measured Darwin
ARM64 target, exactly `clang -O2 -ffreestanding -Isrc test/bench_ast_batch.c -o native`
inside an isolated production snapshot. It reproduced the **entire measured
align16-bitset executable byte-for-byte**, SHA-256
`fe030068b80d71a06e1c12846b90c0337949b14a32dd1c809332b23ff4086785`.
Full `__text` bytes match: 146,512 bytes, SHA-256
`281bb9ca0d2b60f270e04b2460f79f2c700f37f00432572b12f2909c6fe49731`.
All linked text-symbol addresses and all segment/section sizes match;
`scan_inline=0x100014754`, `resolve_tokens=0x1000158d0`,
`emit_text_lines=0x100019a64`. See `codegen.json`, symbol listings,
`production-inputs.json`, and `commands.jsonl`.

Fresh correctness gates ran sequentially, with no timing:

- Strict native ASan/UBSan parser suite: all tests passed.
- Authorized evidence-local `inline-helper-check.c`: all 256 byte classes and
  exhaustive actual scanner ASCII-neighbour flags for `*`/`_` in both dialects
  passed under the established ASan/UBSan flags. Expected classifier/lexer
  semantics are unchanged; `helper-adaptation.diff` records removal only of
  unrelated experimental range/LUT/pair/run/SWAR dependencies and checks,
  replacement of `exp_bitset` with the live `emphasis_ascii_class`, and updated
  comments/PASS text. No experimental helper was added to production. Unchanged
  run bounds/guard-page tests were not repeated in this classifier-only gate.
- Established WASM byte-exact AST differential against frozen baseline: 38,163
  synthetic/spec inputs per dialect and all 6,432 corpus documents per dialect
  passed. This established differential is a WASM gate; native coverage is the
  live-helper/scanner gate, sanitizer suite, spec/goldens and corpus signatures.
- All 20 native AST corpus signature invocations (baseline/production, five
  workloads, both dialects) matched.
- Strict spec: unchanged 649/652 CommonMark, zero crashes; golden: 682 entries
  unchanged. Strict WASM scalar/SIMD: 1,785/1,785 ASTs per dialect and DOM/reference
  consumer checks passed.
- Shipping AST-only `core.wasm`, built with existing `compile_wasm core.wasm -Os
  on -msimd128 -DMAUSMARK_AST_ONLY`, is byte-identical to frozen baseline:
  SHA-256 `59be20d0f0fe0144e1fe85c90d1fcebdb0119f9da78e4397b8ee4beb55d85607`.
  The actual shipping WASM compiler defines `__wasm__` and not `__aarch64__`.

Performance evidence remains specific to the measured native ARM64/compiler/build;
the architecture guard is not a performance claim for every ARM64 system or
compiler. Other native architectures were not freshly built or timed. Existing
three CommonMark spec failures remain. All earlier matrices below are retained
without pooling runtimes, layouts or workload/dialect cells.

### Historical October 26 decision (superseded for the combined candidate)

At that point no candidate from the batch was adopted. Production `src/parser.c` remained
byte-identical to the frozen baseline; every measurement above comes from an
isolated snapshot, and all snapshots that reached timing passed the correctness
gates recorded in their own directories. This is not a claim that the mechanisms
are worthless: several have repeatable target-local gains. It is a judgement that
none has a form whose gains survive without a consistent, material loss on a
shipping workload or runtime.

| Candidate | Strongest measured gain | Checked cost or unresolved question | Decision |
|---|---|---|---|
| `range` | native curl MD +2.59% (4/5), CM +0.59% (3/5) | tldr CM −2.69% (0/5); Node flat/negative | Not adopted |
| `bitset` | native 5-workload: curl CM +2.75% (5/5), article CM +1.89% (5/5), tldr MD +2.15% (5/5); pinned hold wrapped CM +2.32% | historical shipping wrapped CM −7.62% (2/5; wrapped A/A −2.96%); Node exercising shape −1.31% (1/3); then-unresolved layout question | Historically deferred; superseded above by native ARM64 bitset+align16 adoption |
| `lut` | native tldr MD +2.46% (3/3), tldr CM +1.37% (3/3), curl CM +1.63% (3/3); dense pinned target +6.72% (3/3) | Node article/prose −1.11%/−0.93% and CM −1.28%/−0.96%; no full native five-pass run; WASM four load sites | Not adopted |
| `lut-once` | native curl CM +3.81% (3/3 quiet), dense pinned target +11.50% (3/3) | native curl MD −1.15% quiet (1/3) and −4.64% full (0/3), Bun curl MD −3.16% (0/3), Node tldr MD −2.01% (0/3) | Not adopted |
| `pair-linear` / pair table | Bun local replay 1.267 vs 1.511 ns/event; Node shape +1.38% (3/3) | native replay slightly slower; Bun active shape −3.49% (0/3) | Not adopted |
| `legacy-lut` | local 1.155 vs 2.397 ns/event native; tldr MD +2.85% (5/5) | whole curl negative; Bun active −0.40%, opposite −3.44% | Not adopted |
| `run-short` | tldr CM shape +3.08% (3/3); local 1.011 vs 1.113 ns/event | original-driver curl negative; tldr whole-parser gain only +0.14% | Not adopted |
| `run-wide` | tldr CM +3.86% (2/3) shape, +3.61% (4/5) original driver | 9,330 failed word probes on tldr and zero successful full-word advances; curl MD −2.31% | Rejected for eager entry |
| `run-hybrid` / `hybrid-cold` | dense shape +5.24% / +7.09% (3/3) | gains mostly absent under pinned downstream placement (+0.05% / +0.29%); original curl CM loses; causality unproven | Not adopted; placement control is suggestive |
| `run-peel1` | tldr CM +5.96% (3/3) exercising shape, +3.87% (3/3) whole-tldr CM; local 1.010 ns/event | Node active +0.65% (2/3), Bun +0.15% (3/3); no original-driver five-workload run; large inert outliers | Deferred, simplest run candidate |
| `ascii-guard` | native curl CM +1.72% (3/3) | native curl MD −0.76%; negligible WASM | Not adopted |
| `lut-flag-call` | native curl CM **+2.05% (5/5, +1.59 to +2.55)**; curl MD −0.04% | prose MD −0.72% (0/5); tldr CM −1.02% (1/5); wrapped CM unstable; WASM flat/small loss | Deferred; native-only split not yet justified |
| `lut-unified` | Node curl CM +2.33% (3/3), all ten Node cells non-negative; native article CM +1.50% (5/5), curl CM +1.76% (4/5) | native tldr CM −0.83% (0/5); Bun curl MD −1.97% (0/3); legacy classifier cost contradicted by local replay | Not adopted |

The decisive cases are the ones where a gain and a loss come from the same
source: `lut-once` and `lut-unified` help curl/CommonMark but lose tldr or Bun
Markdown; `lut-flag-call` has the cleanest curl/CommonMark gain in the batch but
loses prose/Markdown and tldr/CommonMark; `bitset` has the strongest cross-target
local signal but its Node whole-parser control does not reproduce. A target split
is only worth its duplicated emphasis logic if the selected target's gains exceed
its consistent losses; none of the candidates clears that bar here.

Family refinements (`range-split`, `bitset-split`, `lut-split`, `pair-linear`,
`legacy-mask`, `hybrid-cold`) isolated call, frame or branch effects. None
reversed its family's checked whole-parser cost. `bitset-split` belongs with the
deferred bitset question: its dense exercising shape is +5.24% (2/3), but it still
lacks a full native five-workload matrix.

What would reopen the decision:

- a `lut-unified`/`lut-flag-call` integration that keeps the curl/CommonMark and
  article/CommonMark gains without the tldr/CommonMark and prose/Markdown losses,
  or a target split whose WASM path is exactly baseline and whose native path has
  no consistent loss;
- a shipping-layout form of `bitset` (or a validated alignment/padding change)
  that keeps the native curl/CommonMark, article/CommonMark and tldr/Markdown
  gains without the wrapped/CommonMark loss. Its WASM path can remain exactly
  baseline, so Node and Bun would not need a new matrix; a full five-workload
  confirmation of `peel-one` is also still missing;
- a checked explanation and control for the Bun Markdown regression, which is not
  explained by the faster legacy-LUT replay and remains the main obstacle to a
  WASM form.

HTML-inline and autolink work remains deferred to a later batch. Raw traces and
extracted function listings are retained locally; they contain private article
excerpts and are not redistributed.

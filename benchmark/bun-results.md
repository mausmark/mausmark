# Mausmark versus Bun Markdown

Local run on 2026-10-12, Apple M3 Pro (arm64), Bun **1.4.2**
(`744846f844374847c902b5e7fd59b4342a51ef99`). Mausmark source revision:
`3fd49cf01e2393889c3050c784472643d82d2523`.

## Markdown string → HTML string

On November 20, 2026 (`a93ef41`, same machine and Bun version), curl measured
16.07 µs/doc for Bun and 5.79 for Mausmark (2.78×); tldr measured 4.55 and
2.09 µs/doc (2.18×). Output agreement stayed at 908/910 and 5,519/5,519.
The October measurements below are retained for comparison.

Both implementations run in Bun. Mausmark uses its freshly built SIMD WASM
**C HTML renderer**, not the npm package's AST API. Its input UTF-8 encoding and
copy into WASM, parsing, rendering, and output decoding into a JS string are all
timed. Bun uses `Bun.markdown.html()` with tables, strikethrough, task lists,
autolinks, and tag filtering disabled to compare CommonMark rather than GFM.

| Pinned corpus | Documents | Bun µs/doc | Mausmark µs/doc | Mausmark speedup |
|---|---:|---:|---:|---:|
| curl 8.22.0 docs | 910 | 15.84 | 6.37 | 2.49× |
| tldr v2.3 English pages | 5,519 | 4.52 | 2.42 | 1.87× |

Medians of five fresh-process samples per implementation and corpus, with
alternating implementation order. Each process warms up for at least 300 ms
and calibrates a timed batch to approximately 250 ms. Every document is parsed
separately. Source loading, corpus hash verification, module initialization,
and buffer growth are outside timing. Returned string lengths are consumed.

Min–max µs/doc: Bun curl **15.64–16.18**, Mausmark curl **6.30–6.46**;
Bun tldr **4.47–4.57**, Mausmark tldr **2.40–2.50**.

Mausmark reuses caller-owned arena/input/output capacity; Bun manages its own
internal allocations. Outputs are consumed and discarded, not retained as a
whole corpus. This is neither a memory-footprint comparison nor the native
render-stream leaderboard. It does not establish npm AST API performance or
performance in other JS runtimes.

## Correctness and output agreement

Both produce byte-exact expected HTML for **649/652** CommonMark 0.31.2 examples,
but fail different examples:

- Bun: **556** (Links), **587** (Images), **649** (Soft line breaks).
- Mausmark: **523**, **569**, **571** (Links).

Real-corpus HTML is byte-identical for **908/910 curl documents** and
**5,519/5,519 tldr documents**. The differing curl documents are
`docs/cmdline-opts/header.md` and `docs/cmdline-opts/proxy-header.md`; they remain
in timing. Agreement is not itself proof of correctness.

## API boundary

Bun provides built-in HTML, custom-string callback, and React rendering APIs.
Its [Markdown API](https://bun.com/docs/runtime/markdown) is documented as
unstable. It does not expose a public retained parser AST through those APIs.
Mausmark's npm API instead returns independent packed AST snapshots, including
source byte locations and raw unresolved link fields, and leaves rendering to
the caller. The HTML benchmark uses the C renderer to reach a comparable output,
not to suggest the two public APIs are interchangeable.

## Reproduce

```sh
./benchmark/bench.sh setup
./build.sh cli
./build.sh spec
bun benchmark/bun.mjs
```

Use `--corpus=curl` or `--corpus=tldr` for one workload. The harness rebuilds
`web/mausmark.wasm` with the build script's SIMD, `-Os`, and LTO defaults (unless
overridden by the build environment). Raw samples, output hashes, exact failures,
corpus pins, environment, revision, and dirty-worktree metadata are saved to
ignored `benchmark/results/bun.json`; the readable report is `bun.md` beside it.

WASM SHA-256 for this run:
`9cd7b2dd12e628ebd16a2f6ceb189bf06ac6457f5a9904fd318aaa017a016412`.
The pre-existing change to `benchmark/native/mausmark_adapter.c` does not enter
this WASM build or timed path.

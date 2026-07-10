# Mausmark

A fast, dependency-free Markdown parser.
Produces a document tree; output-format decisions (escaping, reference-link
resolution) belong to the renderer.

-   The core has no dependency on the C standard library or the OS: no hidden
    allocations, no I/O. All memory comes from a single caller-provided arena,
    so the caller controls where memory lives and how much is used, and the
    parser runs in any environment that can call a C function.
-   Fast: parses and renders a typical web article (~10 KB) in ~6.9 µs and a book
    (Moby-Dick, 1.2 MB) in ~0.31 ms on an M3 Pro — ~1.5–3.8 GB/s depending on
    syntax density and size; see [Performance](#performance).
-   Single translation unit, no build system or link step. The same source
    compiles to native or `wasm32`.

## Quick start

    ./build.sh cli                 # builds ./mausmark
    ./mausmark README.md           # markdown file -> HTML on stdout
    cat README.md | ./mausmark     # or read stdin
    ./mausmark format file.md      # reformat markdown -> markdown

Default output is an HTML fragment; `--full` emits a complete document.

## Decisions & divergences

The project has started as a simple Markdown tool. It became clear that
there’s no use of the parser that doesn’t recognise some features that are
commonly associated with Markdown.
Currently the project targets some compliance with the CommonMark spec.
Current intentional choices and gaps:

-   **Backslash escapes** use original Markdown’s set (``\ ` * _ { } [ ] ( ) # + - . !``),
    not CommonMark’s full ASCII-punctuation set. A backslash before any other byte
    is a literal backslash.
-   **Fenced code** uses backtick fences only (` ``` `, ≥3) starting at column 0 —
    no `~~~` fences and no leading-space indentation. The info string (language)
    after an opening fence is recognized but discarded.
-   **Reference links are resolved by the renderer, not the parser.** The parser
    emits a link/image node carrying only the reference label and style; the HTML
    renderer looks the label up against the document's definitions and, when there
    is no match, emits the literal source text (`[text]`, `[text][id]`, `[text][]`).
-   **Blockquote marker** consumes `>` plus up to 3 following spaces (so the 4-column
    `>   ` marker round-trips); indented code inside a quote therefore needs
    `>` + 3 + 4 spaces of indent rather than CommonMark's `>` + 1 + 4.
-   **Paragraph continuation lines** are left-trimmed (CommonMark behavior) — leading
    whitespace on wrapped lines is not content.
-   **Whitespace after a block marker** (1–3 spaces) is normalized away in the AST.

## TODO:

-   make `md_render_html` CommonMark-exact and wire the spec suite as a test gate;
-   resolve reference-link labels in the Telegram (`md_render_tgmd`) and WASM DOM
    (`md_flatten_dom`) renderers — only `md_render_html` resolves today, so those
    paths emit an empty url for reference links;
-   support leading whitespace before ordered-list numbers so items align by the
    dot (` 9.` / `10.`);
-   review overall memory usage / arena ownership: the HTML renderer allocates
    scratch (escape bitmap, reference-def list) into the parse arena and caches
    it on the doc, so parse and render share one arena's lifetime and budget;
-   inputs are limited to 4 GB: `Token.off`/`len` are `u32` to keep the token
    at a 16-byte stride. Larger inputs are unsupported (not just untested).

## Embedding

The API is not settled yet; embedding docs will come once it is. For now the
public surface is `parser.h`, and the consumer roots (`mausmark.c`, `wasm.c`,
`test/test.c`) show the include layout.

## Building

`build.sh` is the whole build system. Each target is one `gcc`/`clang`
invocation; there is no library to install.

    ./build.sh test                # build + run the test harness
    ./build.sh bench [input-file]  # build + run the benchmark (default: syntax fixture)
    ./build.sh cli                 # build ./mausmark
    ./build.sh wasm                # build web/mausmark.wasm (browser demo in web/)

The wasm target uses Homebrew `llvm` + `lld` (Apple clang ships no wasm
backend); override with `WASM_CC` / `WASM_LD_DIR`.

Strict mode (lint + Address/UB sanitizers, warnings as errors):

    CC=clang SANITIZE=1 WERROR=1 ./build.sh test

## Performance

The benchmark times parse+render over a cache-resident input and reports
throughput plus the ratio against a libc `memcpy` of the same bytes. Numbers
are informational (single machine, M3 Pro, sanitizer-free builds).

| Input                                    | scan | parse | render | parse+render | vs memcpy |
|------------------------------------------|-----:|------:|-------:|-------------:|----------:|
| `mobydick.md` (1.2 MB, prose ~183 B/line)      | 20.3 GB/s | 5.7 GB/s | 17.9 GB/s | 3.8 GB/s | ~21× |
| `mobydick-hard.md` (1.2 MB, wrapped ~80 B/line) | 19.3 GB/s | 4.3 GB/s | 14.7 GB/s | 2.6 GB/s | ~30× |

A typical web article (~10 KB, link/refdef-dense) runs parse+render at
~1.5 GB/s (~6.9 µs). The aspirational target is parse+render within 10× of
memcpy; the fixtures are currently over it (see the last column).

The scan substrate (newline / special-byte / escape bitmaps) is SIMD on both
targets: NEON on arm64, WebAssembly SIMD128 on `wasm32` (built with `-msimd128`,
sharing the same nibble-pair lookup tables). The SIMD128 path is ~1.1–1.3× the
scalar wasm build on the same inputs.

## Benchmarking & profiling

`./build.sh bench [input-file]` (default: `mobydick.md`) times five
phases — scan only, parse only, render only, parse+render, memcpy baseline —
with calibrated ~250 ms reps and median-of-5 reporting, then prints a node
histogram (by type) and arena use. The two
fixtures play different roles: `test/cases/mobydick-hard.md` (same text
hard-wrapped to ~80 B/line) amplifies per-line and per-token overheads;
`test/cases/mobydick.md` (1.2 MB, ~183 B/line) amortizes them and stresses
raw scanning. Absolute MB/s is the
primary metric — the memcpy denominator jitters run to run on L1-resident
inputs.

Build knobs (env vars, composable):

    PROF=1   ./build.sh bench   # -g -fno-omit-frame-pointer, still -O2
    STATS=1  ./build.sh bench   # -DBENCH_STATS event counters (graf copies,
                                # html_escape paths, buf_write calls); counting
                                # build — do not record throughput from it

Profiling hooks in the bench binary (external sampler drives the loop):

    MAUSMARK_PROF=<phase>[:count] ./markdown_bench <fixture>
    # phase: scan | parse | render | combined; count absent/<=0 = run forever

`sample <pid>` attributes at function level but collapses everything inlined
into the phase entry. For line-level attribution set `MAUSMARK_PCSAMP=1` with
a finite count: a SIGPROF handler records the interrupted PC every ~1 ms of
CPU and dumps a per-PC histogram (with the image load address) to stderr on
exit. Symbolize with `llvm-symbolizer --obj=<bin>.dSYM/...` (inline-aware;
build the dSYM via compile-then-link + `dsymutil`, since a one-step
compile+link discards the DWARF-bearing object).

## Status

Pre-alpha. Actively developed. Project page with demo: https://myshkin.eu/mausmark

## License

MIT. See [LICENSE](LICENSE).


# Developing Mausmark

Internal development notes for the native C implementation and npm artifact.
This file is not included in the npm package.

## Native CLI

```sh
./build.sh cli
./mausmark README.md
cat README.md | ./mausmark
./mausmark format file.md
```

Default output is an HTML fragment; `--full` emits a complete document.

## Build Targets

`build.sh` is the native build system. Each target is one compiler invocation.

```sh
./build.sh test
./build.sh spec
./build.sh bench [input-file]
./build.sh cli
./build.sh wasm
./build.sh wasm-core
./build.sh wasm-check
npm test
```

`wasm` builds the browser demo artifact at `web/mausmark.wasm`.
`wasm-core` builds the AST-only npm artifact at `dist/mausmark.wasm`.

On macOS, the wasm targets use Homebrew `llvm` and `lld`. Elsewhere they use
`clang` and `wasm-ld`; override with `WASM_CC` and `WASM_LD_DIR`.

Strict native test mode:

```sh
CC=clang SANITIZE=1 WERROR=1 ./build.sh test
```

## Embedding

The native API is declared in `src/parser.h`. Consumer roots in
`src/mausmark.c`, `src/wasm.c`, and `test/test.c` demonstrate the unity-build
include layout.

The core is freestanding: it uses no C standard library or OS calls, and all
memory comes from a caller-provided arena.

## Performance

Measured on an M3 Pro over cache-resident inputs, sanitizer-free, median of five
runs:

| Input | To AST | To HTML | vs memcpy |
|---|---:|---:|---:|
| `mobydick.md` (1.2 MB, prose) | 5.2 GB/s | 3.5 GB/s (~0.33 ms) | ~22x |
| `mobydick-hard.md` (1.2 MB, wrapped) | 4.2 GB/s | 2.6 GB/s (~0.44 ms) | ~30x |
| 10 real articles, mean 6.8 KB | 2.3 GB/s | 1.6 GB/s (~4.2 us) | ~51x |

Run `./build.sh bench <file>` to reproduce native measurements. The wasm build
runs at roughly 0.55-0.65x native speed on the tested inputs.

The document uses 16 bytes per node. Moby-Dick's 8,346 nodes occupy about 130
KB, roughly 0.1x its source size.

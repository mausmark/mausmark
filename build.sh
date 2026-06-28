#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -I."

# Optional: Address + Undefined Behavior sanitizers
[ "${SANITIZE:-0}" = "1" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"

# Optional: Treat warnings as errors
[ "${WERROR:-0}" = "1" ] && CFLAGS="$CFLAGS -Werror"

# Unity build: each binary is a single translation unit. The consumer source
# (#includes os.c -> markdown.c -> base.h) is compiled and linked in one step,
# so the core inlines into the consumer instead of crossing an object boundary.
# -ffreestanding keeps the core's codegen identical to the wasm build (no hosted
# libc assumptions in the core); libc is still linked for the consumer's IO.

cmd=${1:-test}
case "$cmd" in
    test)
        # Test harness: hosted consumer; test.c includes os.c (the core).
        $CC $CFLAGS -ffreestanding test/test.c -o markdown_test
        ./markdown_test
        ;;
    bench)
        # Benchmark harness: hosted consumer; reads a workload file and times it.
        $CC $CFLAGS -ffreestanding test/bench.c -o markdown_bench
        ./markdown_bench ${2:+"$2"}
        ;;
    cli)
        # CLI: hosted consumer; markdown (file arg or stdin) -> HTML on stdout.
        $CC $CFLAGS -ffreestanding mausmark.c -o mausmark
        ;;
    debug)
        # Debug build: no optimization, debug symbols for cli.
        CFLAGS="-O0 -g -Wall -Wextra -Wpedantic -Wshadow -Wconversion -I."
        $CC $CFLAGS -ffreestanding mausmark.c -o mausmark_debug
        ;;
    wasm)
        # Browser build: wasm.c is a sibling os-layer (unity TU, no mmap).
        # Apple clang ships no wasm backend; use Homebrew llvm + lld.
        WASM_CC=${WASM_CC:-$(brew --prefix llvm)/bin/clang}
        WASM_LD_DIR=${WASM_LD_DIR:-$(brew --prefix lld)/bin}
        # -mbulk-memory: lower struct/loop mem ops to wasm memory.copy/fill
        # instructions instead of libc memcpy/memset calls (we have no libc).
        # Exports: mm_convert (the entry) + __heap_base (end of static data, so
        # JS knows where free linear memory starts).
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" \
            -O2 -Wall -Wextra -I. \
            --target=wasm32 -nostdlib -ffreestanding -mbulk-memory \
            -Wl,--no-entry -Wl,--export=__heap_base \
            wasm.c -o web/mausmark.wasm
        ls -l web/mausmark.wasm
        ;;
    *)
        echo "usage: $0 [test|bench [input-file]|cli|debug]" >&2
        exit 2
        ;;
esac

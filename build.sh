#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -I."

# Optional: Address + Undefined Behavior sanitizers
[ "${SANITIZE:-0}" = "1" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"

# Optional: Treat warnings as errors
[ "${WERROR:-0}" = "1" ] && CFLAGS="$CFLAGS -Werror"

# Core: single unity translation unit (os.c includes markdown.c includes base.h),
# compiled freestanding — no hosted libc assumptions in the core.
build_core() {
    $CC $CFLAGS -ffreestanding -c os.c -o core.o
}

cmd=${1:-test}
case "$cmd" in
    test)
        build_core
        # Test harness: a hosted consumer (uses libc behind the test boundary).
        $CC $CFLAGS -c test/test.c -o test/test.o
        $CC $CFLAGS core.o test/test.o -o markdown_test
        ./markdown_test
        ;;
    bench)
        build_core
        # Benchmark harness: hosted consumer; reads a workload file and times it.
        $CC $CFLAGS -c test/bench.c -o test/bench.o
        $CC $CFLAGS core.o test/bench.o -o markdown_bench
        ./markdown_bench ${2:+"$2"}
        ;;
    cli)
        build_core
        # CLI: hosted consumer; markdown (file arg or stdin) -> HTML on stdout.
        $CC $CFLAGS -c cli.c -o cli.o
        $CC $CFLAGS core.o cli.o -o mausmark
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
        echo "usage: $0 [test|bench [input-file]|cli]" >&2
        exit 2
        ;;
esac

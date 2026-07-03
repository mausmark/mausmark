#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -I."

# Optional: Address + Undefined Behavior sanitizers
[ "${SANITIZE:-0}" = "1" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"

# Optional: Treat warnings as errors
[ "${WERROR:-0}" = "1" ] && CFLAGS="$CFLAGS -Werror"

# Optional: profiling build — symbols + frame pointers for sample/xctrace,
# still -O2 so attribution matches the shipped code.
[ "${PROF:-0}" = "1" ] && CFLAGS="$CFLAGS -g -fno-omit-frame-pointer"

# Optional: bench-only event counters (see base.h BSTAT). Distorts timings a
# little; use for counting, not for recording throughput numbers.
[ "${STATS:-0}" = "1" ] && CFLAGS="$CFLAGS -DBENCH_STATS"

# Unity build: each binary is a single translation unit. The consumer source
# (#includes base.h, lexer.c, parser.c, render.c, os.c) is compiled and linked
# in one step,
# so the core inlines into the consumer instead of crossing an object boundary.
# -ffreestanding keeps the core's codegen identical to the wasm build (no hosted
# libc assumptions in the core); libc is still linked for the consumer's IO.

cmd=${1:-test}
case "$cmd" in
    test)
        # Test harness: hosted consumer; test.c includes the core + os.c.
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
    lextest)
        # Lexer only: token-level tests against the flat token stream.
        $CC $CFLAGS -ffreestanding test/lexer_test.c -o lexer_test
        ./lexer_test
        ;;
    lexbench)
        # Lexer only: throughput vs memcpy, swept across chunk sizes.
        $CC $CFLAGS -ffreestanding test/lexer_bench.c -o lexer_bench
        ./lexer_bench ${2:+"$2"}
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
        # Exports: mm_convert / mm_to_tgmd / mm_parse_dom (via export_name) +
        # __heap_base (end of static data, so JS knows where free linear
        # memory starts).
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" \
            -O2 -Wall -Wextra -I. \
            --target=wasm32 -nostdlib -ffreestanding -mbulk-memory \
            -Wl,--no-entry -Wl,--export=__heap_base \
            wasm.c -o web/mausmark.wasm
        ls -l web/mausmark.wasm
        ;;
    *)
        echo "usage: $0 [test|bench [input-file]|cli|lextest|lexbench [input-file]|debug|wasm]" >&2
        exit 2
        ;;
esac

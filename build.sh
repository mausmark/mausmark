#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Isrc"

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
# (#includes base.h, parser.c, render.c, os.c) is compiled and linked in one
# step, so the core inlines into the consumer instead of crossing an object
# boundary.
# -ffreestanding keeps the core's codegen identical to the wasm build (no hosted
# libc assumptions in the core); libc is still linked for the consumer's IO.

# No-libc check: the only undefined symbols allowed are libSystem's syscall
# wrappers (os.c), errno (EINTR), the compiler's memcpy/memset lowerings, and
# the stack protector runtime.
check_nolibc() {
    [ "${SANITIZE:-0}" = "1" ] && return 0 # sanitizer runtimes pull in libc
    bad=$(nm -u "$1" | grep -vE '^_(read|write|open|close|mmap|munmap|madvise|memcpy|memset|bzero)$|^___(error|stack_chk_fail|stack_chk_guard)$') || true
    if [ -n "$bad" ]; then
        echo "$1: unexpected libc symbols:" >&2
        echo "$bad" >&2
        exit 1
    fi
}

cmd=${1:-test}
case "$cmd" in
    test)
        # Test harness: hosted consumer; test.c includes the core + os.c.
        $CC $CFLAGS -ffreestanding test/test.c -o mausmark_test
        check_nolibc mausmark_test
        ./mausmark_test
        ;;
    bench)
        # Benchmark harness: hosted consumer; reads a workload file and times it.
        $CC $CFLAGS -ffreestanding test/bench.c -o mausmark_bench
        ./mausmark_bench ${2:+"$2"}
        ;;
    cli)
        # CLI: hosted consumer; markdown (file arg or stdin) -> HTML on stdout.
        $CC $CFLAGS -ffreestanding src/mausmark.c -o mausmark
        check_nolibc mausmark
        ;;
    debug)
        # Debug build: no optimization, debug symbols for cli.
        CFLAGS="-O0 -g -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Isrc"
        $CC $CFLAGS -ffreestanding src/mausmark.c -o mausmark_debug
        ;;
    wasm)
        # Browser build: wasm.c is a sibling os-layer (unity TU, no mmap).
        # Apple clang ships no wasm backend; use Homebrew llvm + lld.
        WASM_CC=${WASM_CC:-$(brew --prefix llvm)/bin/clang}
        WASM_LD_DIR=${WASM_LD_DIR:-$(brew --prefix lld)/bin}
        # -mbulk-memory: lower struct/loop mem ops to wasm memory.copy/fill
        # instructions instead of libc memcpy/memset calls (we have no libc).
        # -msimd128: enables the wasm_simd128 scan paths (defines __wasm_simd128__);
        # the nl/special/escape bitmap builds vectorize via i8x16 swizzle+bitmask,
        # mirroring the NEON substrate. Supported by all current browsers.
        # Exports: mm_parse_dom (via export_name) + __heap_base (end of static
        # data, so JS knows where free linear memory starts).
        # -O2: ~1.3x the throughput of -Oz for ~13 KB more (40 KB vs 27 KB);
        # worth it over download size at this binary size. --strip-all still
        # drops the name section, so wasm frames in devtools show indices,
        # not function names.
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" \
            -O2 -Wall -Wextra -Isrc \
            --target=wasm32 -nostdlib -ffreestanding -mbulk-memory -msimd128 \
            -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all \
            src/wasm.c -o web/mausmark.wasm
        ls -l web/mausmark.wasm
        ;;
    wasm-check)
        # Build the SIMD and scalar wasm variants and diff their flattened DOM
        # over a set of inputs (the SIMD scan must classify exactly as scalar),
        # then report simd-vs-scalar throughput. Requires node.
        WASM_CC=${WASM_CC:-$(brew --prefix llvm)/bin/clang}
        WASM_LD_DIR=${WASM_LD_DIR:-$(brew --prefix lld)/bin}
        COMMON="-O2 -Wall -Wextra -Isrc --target=wasm32 -nostdlib -ffreestanding -mbulk-memory -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all"
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" $COMMON            src/wasm.c -o web/mausmark-nosimd.wasm
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" $COMMON -msimd128 src/wasm.c -o web/mausmark-simd.wasm
        node test/wasm_simd_check.mjs
        node test/dom_equiv.mjs
        ;;
    *)
        echo "usage: $0 [test|bench [input-file]|cli|debug|wasm|wasm-check]" >&2
        exit 2
        ;;
esac

#!/bin/sh
set -e

CC=${CC:-gcc}
CFLAGS="-O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Isrc"

setup_wasm_tools() {
    if [ -z "${WASM_CC:-}" ]; then
        if command -v brew >/dev/null 2>&1; then
            WASM_CC=$(brew --prefix llvm)/bin/clang
        else
            WASM_CC=clang
        fi
    fi
    if [ -z "${WASM_LD_DIR:-}" ]; then
        if command -v brew >/dev/null 2>&1; then
            WASM_LD_DIR=$(brew --prefix lld)/bin
        else
            wasm_ld=$(command -v wasm-ld || true)
            [ -n "$wasm_ld" ] || {
                echo "wasm-ld not found; install lld or set WASM_LD_DIR" >&2
                exit 1
            }
            WASM_LD_DIR=$(dirname "$wasm_ld")
        fi
    fi
}

# Every WASM target shares the same compiler and linker flags; only SIMD, the
# AST-only define, and (for the build benchmark) optimization/LTO differ.
compile_wasm() {
    output=$1
    shift
    setup_wasm_tools
    wasm_lto_flag=
    case "${WASM_LTO:-1}" in
        1) wasm_lto_flag=-flto ;;
        0) ;;
        *) echo 'WASM_LTO must be 0 or 1' >&2; exit 2 ;;
    esac
    PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" "${WASM_OPT:--Os}" $wasm_lto_flag $WASM_WARN -Isrc \
        --target=wasm32 -nostdlib -ffreestanding -mbulk-memory \
        -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all \
        "$@" src/wasm.c -o "$output"
}

# The scalar/SIMD variant pair that wasm-check diffs and bench-wasm times.
build_wasm_variants() {
    compile_wasm web/mausmark-nosimd.wasm
    compile_wasm web/mausmark-simd.wasm -msimd128
}

# Optional: Address + Undefined Behavior sanitizers
[ "${SANITIZE:-0}" = "1" ] && CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"

# Optional: Treat warnings as errors
[ "${WERROR:-0}" = "1" ] && CFLAGS="$CFLAGS -Werror"
WASM_WARN="-Wall -Wextra"
[ "${WERROR:-0}" = "1" ] && WASM_WARN="$WASM_WARN -Werror"

# Optional: profiling build — symbols + frame pointers for sample/xctrace,
# still -O2 so attribution matches the shipped code.
[ "${PROF:-0}" = "1" ] && CFLAGS="$CFLAGS -g -fno-omit-frame-pointer"

# Optional: bench-only event counters (see base.h BSTAT). Distorts timings a
# little; use for counting, not for recording throughput numbers.
[ "${STATS:-0}" = "1" ] && CFLAGS="$CFLAGS -DBENCH_STATS"

# Unity build: each binary is a single translation unit. The consumer source
# (#includes base.h, parser.h, document.c, parser.c, formatter.c, render.c,
# os.c) is compiled and linked in one step, so the core inlines into the
# consumer instead of crossing an object boundary.
# -ffreestanding keeps the core's codegen identical to the wasm build (no hosted
# libc assumptions in the core); libc is still linked for the consumer's IO.

# No-libc check: allow the hosted executable's startup symbols, os.c's syscall
# wrappers, errno (EINTR), compiler memcpy/memset lowerings, and stack protector
# runtime. `nm -j` keeps the symbol list consistent between Mach-O and ELF.
check_nolibc() {
    [ "${SANITIZE:-0}" = "1" ] && return 0 # sanitizer runtimes pull in libc
    bad=$(nm -u -j "$1" | grep -vE '^(_?(read|write|open|close|fstat|mmap|munmap|madvise|memcpy|memset|bzero)|___error|__errno_location|_{2,3}stack_chk_(fail|guard)|_ITM_(deregister|register)TMCloneTable|__cxa_finalize|__gmon_start__|__libc_start_main)(@.*)?$') || true
    if [ -n "$bad" ]; then
        echo "$1: unexpected libc symbols:" >&2
        echo "$bad" >&2
        exit 1
    fi
}

cmd=${1:-test}
case "$cmd" in
    codegen|codegen-check)
        # Build the host generator; C definitions and sizeof(MmNode) are the
        # single source for the package, demo and equivalence tests.
        $CC -std=c11 -Wall -Wextra -Werror -Isrc src/codegen.c -o mausmark_codegen
        ./mausmark_codegen ts > js/abi.ts.tmp
        ./mausmark_codegen js > web/abi.js.tmp
        if [ "$cmd" = codegen-check ]; then
            cmp -s js/abi.ts.tmp js/abi.ts && cmp -s web/abi.js.tmp web/abi.js || {
                rm js/abi.ts.tmp web/abi.js.tmp
                echo 'generated ABI files are stale; run ./build.sh codegen' >&2
                exit 1
            }
            rm js/abi.ts.tmp web/abi.js.tmp
        else
            cmp -s js/abi.ts.tmp js/abi.ts && rm js/abi.ts.tmp || mv js/abi.ts.tmp js/abi.ts
            cmp -s web/abi.js.tmp web/abi.js && rm web/abi.js.tmp || mv web/abi.js.tmp web/abi.js
        fi
        ;;
    test)
        # Test harness: hosted consumer; test.c includes the core + os.c.
        awk -f tools/check-test-registration.awk test/test.c test/markdown-syntax.h
        $CC $CFLAGS -ffreestanding test/test.c -o mausmark_test
        check_nolibc mausmark_test
        ./mausmark_test
        ;;
    bench)
        # Benchmark harness: hosted consumer; reads a workload file and times it.
        # Every remaining argument is forwarded, so `bench --cm <file>` works in
        # either order -- the harness takes the dialect flag and the path apart.
        shift
        $CC $CFLAGS -ffreestanding test/bench.c -o mausmark_bench
        ./mausmark_bench "$@"
        ;;
    bench-ast-batch)
        shift
        $CC $CFLAGS -ffreestanding test/bench_ast_batch.c -o mausmark_bench_ast_batch
        ./mausmark_bench_ast_batch "$@"
        ;;
    bench-wasm)
        # WASM benchmark harness: the shipping path's throughput, scalar vs SIMD.
        # Builds the variant pair fresh, so the numbers cannot come from a stale
        # web/*.wasm left behind by an earlier revision.
        #
        #   ./build.sh bench-wasm [--scalar|--simd|--both] [file.md|dir ...]
        #
        # Arguments pass through to the harness; it defaults to --simd over
        # test/cases, and a directory argument expands to its .md files.
        # Requires node.
        shift
        "$0" codegen
        build_wasm_variants
        node test/bench_wasm.mjs "$@"
        ;;
    bench-wasm-build)
        # Compare shipping AST-only SIMD compiler and optional Binaryen settings.
        # Keep transient binaries outside dist/ and web/; a trap removes them.
        shift
        bench_dir=$(mktemp -d "${TMPDIR:-/tmp}/mausmark-wasm-bench.XXXXXX")
        trap 'rm -rf "$bench_dir"' EXIT
        for opt in O2 Os Oz O3; do
            WASM_OPT="-$opt" WASM_LTO=0 compile_wasm "$bench_dir/$opt.wasm" -msimd128 -DMAUSMARK_AST_ONLY
        done
        for opt in O2 Os Oz; do
            WASM_OPT="-$opt" WASM_LTO=1 compile_wasm "$bench_dir/$opt-lto.wasm" -msimd128 -DMAUSMARK_AST_ONLY
        done
        if command -v "${WASM_OPT_BIN:-wasm-opt}" >/dev/null 2>&1; then
            for opt in O2 Os Oz; do
                "${WASM_OPT_BIN:-wasm-opt}" --enable-simd --enable-bulk-memory "-$opt" \
                    "$bench_dir/O2.wasm" -o "$bench_dir/O2-binaryen-$opt.wasm"
            done
        else
            echo 'wasm-opt not found; skipping Binaryen candidates' >&2
        fi
        WASM_BENCH_CC="$WASM_CC" WASM_BENCH_LD="$WASM_LD_DIR/wasm-ld" \
            WASM_BENCH_OPT_BIN="${WASM_OPT_BIN:-wasm-opt}" \
            node benchmark/wasm-build.mjs "$bench_dir" "$@"
        ;;
    bench-layout)
        shift
        CC="$CC" CFLAGS="$CFLAGS" ./benchmark/bench-layout.sh "$@"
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
    spec)
        # CommonMark conformance: pipes every spec example through the CLI and
        # gates on the recorded baseline. Requires node; fetches (and caches)
        # spec.json on first run.
        $CC $CFLAGS -ffreestanding src/mausmark.c -o mausmark
        check_nolibc mausmark
        shift
        node test/spec.mjs "$@"
        ;;
    golden)
        # Dialect regression guard: records mausmark's own output per spec example
        # per mode and compares byte for byte, which is what the spec baseline's
        # pass *counts* cannot see. Reuses the spec fixture, so run `spec` once
        # first to fetch it. --update re-records (bless a deliberate change).
        $CC $CFLAGS -ffreestanding src/mausmark.c -o mausmark
        check_nolibc mausmark
        shift
        node test/golden.mjs "$@"
        ;;
    fmt-check)
        # Canonical-format gate: `format` over the spec examples, test/cases,
        # the fetched bench corpora and any extra paths; the CLI checks meaning
        # and stability itself. Reuses the spec fixture, so run `spec` once
        # first to fetch it. Requires node.
        $CC $CFLAGS -ffreestanding src/mausmark.c -o mausmark
        check_nolibc mausmark
        shift
        node test/fmt_check.mjs "$@"
        ;;
    wasm)
        # Browser build: wasm.c is a sibling os-layer (unity TU, no mmap).
        # Apple clang ships no wasm backend; use Homebrew llvm + lld.
        "$0" codegen
        # -mbulk-memory: lower struct/loop mem ops to wasm memory.copy/fill
        # instructions instead of libc memcpy/memset calls (we have no libc).
        # -msimd128: enables the wasm_simd128 scan paths (defines __wasm_simd128__);
        # the nl/special/escape bitmap builds vectorize via i8x16 swizzle+bitmask,
        # mirroring the NEON substrate. Supported by all current browsers.
        # Exports: mm_parse_dom + mm_abi_version (via export_name) + __heap_base
        # (end of static data, so JS knows where free linear memory starts).
        # -Os + LTO is the shipping default; bench-wasm-build measures the current
        # speed/download-size tradeoff (including gzip/Brotli). --strip-all still
        # drops the name section, so wasm frames in devtools show indices,
        # not function names.
        compile_wasm web/mausmark.wasm -msimd128
        ls -l web/mausmark.wasm
        ;;
    wasm-core)
        # npm package build: SIMD AST parser only. The JS wrapper owns loading,
        # memory layout, and copying the packed document out of wasm memory.
        "$0" codegen
        mkdir -p dist
        compile_wasm dist/mausmark.wasm -msimd128 -DMAUSMARK_AST_ONLY
        ls -l dist/mausmark.wasm
        ;;
    wasm-check)
        # Build the SIMD and scalar wasm variants and diff their node arrays over a
        # set of inputs (the SIMD scan must classify exactly as scalar), then check
        # the JS-built DOM against the C renderer's HTML. Correctness only --
        # throughput on the same two binaries is `./build.sh bench-wasm`.
        # Requires node.
        "$0" codegen
        build_wasm_variants
        node test/wasm_simd_check.mjs
        node test/dom_equiv.mjs
        ;;
    *)
        echo "usage: $0 [test|bench [--cm] [input-file]|bench-ast-batch [files|--list=file]|bench-wasm [--scalar|--simd|--both] [file|dir ...]|bench-wasm-build [file|dir ...]|bench-layout <ref-dir> <fixture>...|spec [--failures] [--section=NAME]|golden [--update]|fmt-check [file|dir ...]|cli|debug|wasm|wasm-core|wasm-check|codegen|codegen-check]" >&2
        exit 2
        ;;
esac

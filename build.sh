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

# The scalar/SIMD variant pair that wasm-check diffs and bench-wasm times. One
# definition so the timed binaries are the ones the check validated -- flags
# drifting between the two would benchmark a build nothing verified.
build_wasm_variants() {
    setup_wasm_tools
    COMMON="-O2 $WASM_WARN -Isrc --target=wasm32 -nostdlib -ffreestanding -mbulk-memory -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all"
    PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" $COMMON            src/wasm.c -o web/mausmark-nosimd.wasm
    PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" $COMMON -msimd128 src/wasm.c -o web/mausmark-simd.wasm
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
# (#includes base.h, parser.c, render.c, os.c) is compiled and linked in one
# step, so the core inlines into the consumer instead of crossing an object
# boundary.
# -ffreestanding keeps the core's codegen identical to the wasm build (no hosted
# libc assumptions in the core); libc is still linked for the consumer's IO.

# No-libc check: allow the hosted executable's startup symbols, os.c's syscall
# wrappers, errno (EINTR), compiler memcpy/memset lowerings, and stack protector
# runtime. `nm -j` keeps the symbol list consistent between Mach-O and ELF.
check_nolibc() {
    [ "${SANITIZE:-0}" = "1" ] && return 0 # sanitizer runtimes pull in libc
    bad=$(nm -u -j "$1" | grep -vE '^(_?(read|write|open|close|mmap|munmap|madvise|memcpy|memset|bzero)|___error|__errno_location|_{2,3}stack_chk_(fail|guard)|_ITM_(deregister|register)TMCloneTable|__cxa_finalize|__gmon_start__|__libc_start_main)(@.*)?$') || true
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
        build_wasm_variants
        node test/bench_wasm.mjs "$@"
        ;;
    bench-layout)
        # Layout-ensemble A/B: is a few-percent delta real, or one draw from the
        # code-layout distribution?
        #
        # A single build cannot resolve a few percent on the megabyte fixtures.
        # Building the *same source* ten ways with only semantics-preserving
        # alignment flags moves mobydick-hard's end-to-end number by ~8.5%, so
        # comparing two revisions one-build-each puts the delta anywhere in an
        # ~12-point span. This builds both revisions under each layout, pairs
        # them, and reports the median delta together with how many of the ten
        # pairs the working tree won. Treat under 8/10 as unproven — the median
        # alone is not a result.
        #
        #   ./build.sh bench-layout <ref-dir> [--cm|--cm-html] <fixture> [fixture...]
        #
        # <ref-dir> is a source tree at the revision to compare against (a git
        # worktree), not a binary: the sign test needs both sides built with the
        # same flags, which a prebuilt reference cannot provide.
        #
        # Harness flags are forwarded to every invocation on both sides, so an
        # ensemble can be run on the CommonMark output path -- which is a
        # different amount of renderer work, and the only path some changes
        # touch at all.
        shift
        ref_dir=$1
        [ -d "$ref_dir/src" ] || { echo "bench-layout: <ref-dir> must be a source tree (got '$ref_dir')" >&2; exit 2; }
        shift
        bflags=""
        while [ $# -gt 0 ]; do
            case "$1" in
                --*) bflags="$bflags $1"; shift ;;
                *) break ;;
            esac
        done
        [ $# -gt 0 ] || { echo "bench-layout: need at least one fixture" >&2; exit 2; }
        out_dir=$(pwd)

        # Semantics-preserving only: these perturb function and block alignment,
        # not function order, so the spread they show is a lower bound on true
        # layout sensitivity.
        i=0
        for fl in "" "-falign-functions=16" "-falign-functions=32" \
                  "-falign-functions=64" "-falign-functions=128" \
                  "-mllvm -align-all-functions=4" "-mllvm -align-all-functions=5" \
                  "-mllvm -align-all-functions=6" \
                  "-mllvm -align-all-nofallthru-blocks=4" \
                  "-mllvm -align-all-nofallthru-blocks=5"; do
            i=$((i + 1))
            # $fl must word-split, so it is deliberately unquoted. Abort on a
            # failed build rather than silently re-measuring the previous
            # layout's binary, which is how a bogus 10/10 gets manufactured.
            $CC $CFLAGS $fl -ffreestanding test/bench.c -o mausmark_bench_layout \
                || { echo "bench-layout: layout $i failed to build (flags: $fl)" >&2; exit 1; }
            ( cd "$ref_dir" && $CC $CFLAGS $fl -ffreestanding test/bench.c \
                -o "$out_dir/mausmark_bench_layout_ref" ) \
                || { echo "bench-layout: layout $i failed to build in $ref_dir (flags: $fl)" >&2; exit 1; }
            for f in "$@"; do
                for w in cur ref; do
                    [ "$w" = cur ] && b=./mausmark_bench_layout || b=./mausmark_bench_layout_ref
                    # $bflags must word-split, so it is deliberately unquoted.
                    "$b" $bflags "$f" | awk -v i="$i" -v f="$f" -v w="$w" '
                        /source -> AST/  { print i"\t"f"\t"w"\tAST\t"$4 }
                        /source -> HTML/ { print i"\t"f"\t"w"\tHTML\t"$4 }
                        /^ *render /     { print i"\t"f"\t"w"\trender\t"$2 }'
                done
            done
        done > mausmark_bench_layout.tsv

        awk -F'\t' '
            { v[$2 SUBSEP $4 SUBSEP $3 SUBSEP $1] = $5
              if (!(($2 SUBSEP $4) in seen)) { seen[$2 SUBSEP $4] = 1; ord[++nk] = $2 SUBSEP $4 }
              if ($1 > nl) nl = $1 }
            function med(f, m, w,   a, c, j, k, t) {
                c = 0
                for (j = 1; j <= nl; j++) if ((f SUBSEP m SUBSEP w SUBSEP j) in v) a[++c] = v[f SUBSEP m SUBSEP w SUBSEP j] + 0
                for (j = 1; j <= c; j++) for (k = j + 1; k <= c; k++) if (a[k] < a[j]) { t = a[j]; a[j] = a[k]; a[k] = t }
                return c ? a[int((c + 1) / 2)] : 0
            }
            function lo(f, m, w,   j, r, x) { r = 0
                for (j = 1; j <= nl; j++) if ((f SUBSEP m SUBSEP w SUBSEP j) in v) { x = v[f SUBSEP m SUBSEP w SUBSEP j] + 0; if (!r || x < r) r = x }
                return r }
            function hi(f, m, w,   j, r, x) { r = 0
                for (j = 1; j <= nl; j++) if ((f SUBSEP m SUBSEP w SUBSEP j) in v) { x = v[f SUBSEP m SUBSEP w SUBSEP j] + 0; if (x > r) r = x }
                return r }
            END {
                printf "\n%-24s %-7s %19s %19s %8s %7s\n", \
                       "fixture", "metric", "cur  min..max (med)", "ref  min..max (med)", "delta", "won"
                for (n = 1; n <= nk; n++) {
                    split(ord[n], p, SUBSEP); f = p[1]; m = p[2]
                    c = med(f, m, "cur"); r = med(f, m, "ref")
                    won = 0; pairs = 0
                    for (j = 1; j <= nl; j++) {
                        if (!((f SUBSEP m SUBSEP "cur" SUBSEP j) in v)) continue
                        if (!((f SUBSEP m SUBSEP "ref" SUBSEP j) in v)) continue
                        pairs++
                        if (v[f SUBSEP m SUBSEP "cur" SUBSEP j] + 0 > v[f SUBSEP m SUBSEP "ref" SUBSEP j] + 0) won++
                    }
                    b = f; sub(/.*\//, "", b)
                    printf "%-24s %-7s %6.0f..%-6.0f (%5.0f) %6.0f..%-6.0f (%5.0f) %+7.1f%% %4d/%-2d%s\n", \
                           b, m, lo(f,m,"cur"), hi(f,m,"cur"), c, lo(f,m,"ref"), hi(f,m,"ref"), r, \
                           r ? 100 * (c - r) / r : 0, won, pairs, \
                           (won >= 8 || pairs - won >= 8) ? "" : "  (unproven)"
                }
                printf "\nMB/s, higher is better. Raw pairs in mausmark_bench_layout.tsv.\n"
            }' mausmark_bench_layout.tsv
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
    wasm)
        # Browser build: wasm.c is a sibling os-layer (unity TU, no mmap).
        # Apple clang ships no wasm backend; use Homebrew llvm + lld.
        setup_wasm_tools
        # -mbulk-memory: lower struct/loop mem ops to wasm memory.copy/fill
        # instructions instead of libc memcpy/memset calls (we have no libc).
        # -msimd128: enables the wasm_simd128 scan paths (defines __wasm_simd128__);
        # the nl/special/escape bitmap builds vectorize via i8x16 swizzle+bitmask,
        # mirroring the NEON substrate. Supported by all current browsers.
        # Exports: mm_parse_dom + mm_abi_version (via export_name) + __heap_base
        # (end of static data, so JS knows where free linear memory starts).
        # -O2: ~1.3x the throughput of -Oz for ~13 KB more (40 KB vs 27 KB);
        # worth it over download size at this binary size. --strip-all still
        # drops the name section, so wasm frames in devtools show indices,
        # not function names.
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" \
            -O2 $WASM_WARN -Isrc \
            --target=wasm32 -nostdlib -ffreestanding -mbulk-memory -msimd128 \
            -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all \
            src/wasm.c -o web/mausmark.wasm
        ls -l web/mausmark.wasm
        ;;
    wasm-core)
        # npm package build: SIMD AST parser only. The JS wrapper owns loading,
        # memory layout, and copying the packed document out of wasm memory.
        setup_wasm_tools
        mkdir -p dist
        PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" \
            -O2 $WASM_WARN -Isrc \
            --target=wasm32 -nostdlib -ffreestanding -mbulk-memory -msimd128 \
            -DMAUSMARK_AST_ONLY \
            -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all \
            src/wasm.c -o dist/mausmark.wasm
        ls -l dist/mausmark.wasm
        ;;
    wasm-check)
        # Build the SIMD and scalar wasm variants and diff their node arrays over a
        # set of inputs (the SIMD scan must classify exactly as scalar), then check
        # the JS-built DOM against the C renderer's HTML. Correctness only --
        # throughput on the same two binaries is `./build.sh bench-wasm`.
        # Requires node.
        build_wasm_variants
        node test/wasm_simd_check.mjs
        node test/dom_equiv.mjs
        ;;
    *)
        echo "usage: $0 [test|bench [--cm] [input-file]|bench-wasm [--scalar|--simd|--both] [file|dir ...]|bench-layout <ref-dir> <fixture>...|spec [--failures] [--section=NAME]|golden [--update]|cli|debug|wasm|wasm-core|wasm-check]" >&2
        exit 2
        ;;
esac

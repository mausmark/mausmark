#!/bin/sh
set -e
# Build-matrix experiment. Run from the project root, directly or through
# ./build.sh bench-wasm-build -- [EXPERIMENT_OPTIONS] [WORKLOADS...].
wasm_warn='-Wall -Wextra'
optimizations='O2 Os Oz O3'
lto=both
binaryen=auto
while [ $# -gt 0 ]; do
    case "$1" in
        --strict) wasm_warn="$wasm_warn -Werror" ;;
        --opt=O2|--opt=Os|--opt=Oz|--opt=O3) optimizations=${1#--opt=} ;;
        --lto=on|--lto=off|--lto=both) lto=${1#--lto=} ;;
        --binaryen=auto|--binaryen=off) binaryen=${1#--binaryen=} ;;
        --opt=*|--lto=*|--binaryen=*) echo "invalid experiment option: $1" >&2; exit 2 ;;
        --) shift; break ;;
        *) break ;;
    esac
    shift
done
. ./tools/build-wasm.sh
bench_dir=$(mktemp -d "${TMPDIR:-/tmp}/mausmark-wasm-bench.XXXXXX")
trap 'rm -rf "$bench_dir"' 0
trap 'exit 130' INT
trap 'exit 143' HUP TERM
# The harness always compares against O2 without LTO, even for a selected subset.
compile_wasm "$bench_dir/O2.wasm" -O2 off -msimd128 -DMAUSMARK_AST_ONLY
for opt in $optimizations; do
    if [ "$lto" != on ] && [ "$opt" != O2 ]; then
        compile_wasm "$bench_dir/$opt.wasm" "-$opt" off -msimd128 -DMAUSMARK_AST_ONLY
    fi
    # Preserve the original default matrix (no O3+LTO), but allow an explicit
    # --opt=O3 --lto=on experiment.
    if [ "$lto" != off ] && { [ "$opt" != O3 ] || [ "$optimizations" = O3 ]; }; then
        compile_wasm "$bench_dir/$opt-lto.wasm" "-$opt" on -msimd128 -DMAUSMARK_AST_ONLY
    fi
done
if [ "$binaryen" = auto ]; then
    if command -v "${WASM_OPT_BIN:-wasm-opt}" >/dev/null 2>&1; then
        for opt in O2 Os Oz; do
            "${WASM_OPT_BIN:-wasm-opt}" --enable-simd --enable-bulk-memory "-$opt" \
                "$bench_dir/O2.wasm" -o "$bench_dir/O2-binaryen-$opt.wasm"
        done
    else
        echo 'wasm-opt not found; skipping Binaryen candidates' >&2
    fi
fi
WASM_BENCH_CC="$WASM_CC" WASM_BENCH_LD="$WASM_LD_DIR/wasm-ld" \
    WASM_BENCH_OPT_BIN="${WASM_OPT_BIN:-wasm-opt}" \
    node benchmark/wasm-build.mjs "$bench_dir" "$@"

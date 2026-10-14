# Shared WASM compiler recipe. Sourced by build.sh and the build experiment;
# no command dispatch, builds or compiler discovery happen at source time.
setup_wasm_tools() {
    if [ -z "${WASM_CC:-}" ]; then
        # Prefer Homebrew LLVM when installed (Apple clang lacks wasm32), but
        # brew's mere presence is not evidence that the llvm formula exists.
        if command -v brew >/dev/null 2>&1 && llvm_prefix=$(brew --prefix llvm 2>/dev/null) && [ -x "$llvm_prefix/bin/clang" ]; then
            WASM_CC=$llvm_prefix/bin/clang
        else
            WASM_CC=clang
        fi
    fi
    command -v "$WASM_CC" >/dev/null 2>&1 || { echo "WASM compiler not found: $WASM_CC" >&2; exit 1; }
    if [ -z "${WASM_LD_DIR:-}" ]; then
        if command -v brew >/dev/null 2>&1 && lld_prefix=$(brew --prefix lld 2>/dev/null) && [ -x "$lld_prefix/bin/wasm-ld" ]; then
            WASM_LD_DIR=$lld_prefix/bin
        else
            wasm_ld=$(command -v wasm-ld) || { echo 'wasm-ld not found; install lld or set WASM_LD_DIR' >&2; exit 1; }
            WASM_LD_DIR=$(dirname "$wasm_ld")
        fi
    fi
    [ -x "$WASM_LD_DIR/wasm-ld" ] || { echo "wasm-ld not found in $WASM_LD_DIR" >&2; exit 1; }
}

# Arguments: output, optimization flag, LTO on/off, additional compiler arguments.
# Normal builds pass fixed shipping defaults; only experiments vary these inputs.
compile_wasm() {
    wasm_output=$1 wasm_optimization=$2 wasm_lto=$3
    shift 3
    setup_wasm_tools
    case "$wasm_lto" in
        on) set -- -flto "$@" ;;
        off) ;;
        *) echo "invalid LTO setting: $wasm_lto" >&2; exit 2 ;;
    esac
    PATH="$WASM_LD_DIR:$PATH" "$WASM_CC" "$wasm_optimization" "$@" ${wasm_warn:--Wall -Wextra} -Isrc \
        --target=wasm32 -nostdlib -ffreestanding -mbulk-memory \
        -Wl,--no-entry -Wl,--export=__heap_base -Wl,--strip-all \
        src/wasm.c -o "$wasm_output"
}

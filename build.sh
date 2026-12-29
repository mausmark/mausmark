#!/bin/sh
set -e

fail() { echo "build.sh: $*" >&2; exit 2; }
usage() {
    cat <<'EOF'
usage: ./build.sh TARGET [MODIFIERS] [-- DRIVER_ARGUMENTS...]

targets:
  test, cli, vim-helper, macos-bridge, spec, golden, fmt-check, codegen, codegen-check
  wasm, wasm-check, bench, bench-ast-batch, bench-layout
  bench-wasm, bench-wasm-build

modifiers:
  --debug       native -O0 with debug symbols
  --profile     native -O2 with symbols and frame pointers
  --sanitize    native ASan + UBSan, symbols and frame pointers
  --strict      warnings as errors
  --stats       native benchmark event counters (not timing builds)
  --ast-only    wasm: npm AST artifact instead of the browser artifact

Default target: test. Compiler/tool selection: CC, WASM_CC, WASM_LD_DIR.
Examples:
  ./build.sh test --sanitize --strict
  ./build.sh wasm --ast-only
  ./build.sh bench --profile -- --cm README.md
  ./build.sh spec --strict -- --failures
EOF
}

cmd=${1:-test}
[ $# -eq 0 ] || shift
case "$cmd" in
    --help|help) usage; exit 0 ;;
    debug) fail 'use cli --debug' ;;
    wasm-core) fail 'use wasm --ast-only' ;;
    test|cli|vim-helper|macos-bridge|spec|golden|fmt-check|codegen|codegen-check|wasm|wasm-check|bench|bench-ast-batch|bench-layout|bench-wasm|bench-wasm-build) ;;
    *) fail "unknown target '$cmd' (see --help)" ;;
esac

debug=0 profile=0 sanitize=0 strict=0 stats=0 ast_only=0
while [ $# -gt 0 ]; do
    case "$1" in
        --debug) debug=1 ;;
        --profile) profile=1 ;;
        --sanitize) sanitize=1 ;;
        --strict) strict=1 ;;
        --stats) stats=1 ;;
        --ast-only) ast_only=1 ;;
        --help) usage; exit 0 ;;
        --) shift; break ;;
        *) fail "unknown modifier '$1'; put driver arguments after --" ;;
    esac
    shift
done
[ "$debug$profile" != 11 ] || fail '--debug and --profile are mutually exclusive'
case "$cmd" in
    test|cli|vim-helper|wasm|wasm-check|codegen|codegen-check)
        [ $# -eq 0 ] || fail "$cmd takes no driver arguments" ;;
esac
case "$cmd" in
    macos-bridge) [ $# -le 1 ] || fail 'macos-bridge takes one optional output directory' ;;
esac
case "$cmd" in
    wasm|wasm-check|bench-wasm|bench-wasm-build|codegen|codegen-check|macos-bridge)
        [ "$debug$profile$sanitize$stats" = 0000 ] || fail "$cmd does not support native instrumentation modifiers" ;;
esac
case "$cmd" in
    bench|bench-ast-batch|bench-layout) ;;
    *) [ "$stats" = 0 ] || fail '--stats is for native benchmark targets only' ;;
esac
[ "$ast_only" = 0 ] || [ "$cmd" = wasm ] || fail '--ast-only is for wasm only'
if [ -n "${SANITIZE-}${WERROR-}${PROF-}${STATS-}${WASM_OPT-}${WASM_LTO-}${CFLAGS-}" ]; then
    fail 'build settings are arguments now; use --help (custom flags require a compiler wrapper)'
fi

CC=${CC:-clang}
native_opt=-O2
[ "$debug" = 0 ] || native_opt=-O0
native_flags="$native_opt -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Isrc"
[ "$debug$profile$sanitize" = 000 ] || native_flags="$native_flags -g"
[ "$profile$sanitize" = 00 ] || native_flags="$native_flags -fno-omit-frame-pointer"
[ "$sanitize" = 0 ] || native_flags="$native_flags -fsanitize=address,undefined"
[ "$strict" = 0 ] || native_flags="$native_flags -Werror"
[ "$stats" = 0 ] || native_flags="$native_flags -DBENCH_STATS"
wasm_warn='-Wall -Wextra'
[ "$strict" = 0 ] || wasm_warn="$wasm_warn -Werror"
. ./tools/build-wasm.sh

# One root, one translation unit. Freestanding compilation forbids hosted libc
# assumptions in the core; the native adapter still links OS/startup services.
compile_native() {
    "$CC" $native_flags -ffreestanding "$1" -o "$2"
}

# Inspect our object before linking: glibc's AArch64 _start calls abort.
compile_checked() {
    if [ "$sanitize" = 1 ]; then
        compile_native "$1" "$2"
        return
    fi
    mkdir -p build
    obj="build/$2.o"
    "$CC" $native_flags -ffreestanding -c "$1" -o "$obj"
    # Separate nm from filtering so a failed inspection cannot pass the gate.
    symbols=$(nm -u -j "$obj") || { echo "symbol inspection failed: $obj" >&2; exit 1; }
    # Only the native test harness sets deadlines on individual parses.
    if [ "$2" = mausmark_test ]; then
        symbols=$(printf '%s\n' "$symbols" | sed -E '/^_?alarm(@.*)?$/d')
    fi
    bad=$(printf '%s\n' "$symbols" | grep -vE '^$|^(_?(read|write|open|close|fstat|mmap|munmap|madvise|memcpy|memset|bzero)|___error|__errno_location|_{2,3}stack_chk_(fail|guard))(@.*)?$') || [ "$?" -eq 1 ]
    [ -z "$bad" ] || { echo "$2: unexpected libc symbols:" >&2; echo "$bad" >&2; exit 1; }
    "$CC" "$obj" -o "$2"
}

build_cli() {
    compile_checked src/mausmark.c mausmark
}

generate_abi() (
    # Private executable and outputs; failed/concurrent generation cannot reuse
    # another invocation's files. Stage beside destinations for atomic renames.
    codegen_dir=$(mktemp -d ./.codegen.XXXXXX)
    trap 'rm -rf "$codegen_dir"' 0
    trap 'exit 130' INT
    trap 'exit 143' HUP TERM
    "$CC" -std=c11 -Wall -Wextra -Werror -Isrc src/codegen.c -o "$codegen_dir/generator"
    "$codegen_dir/generator" ts > "$codegen_dir/abi.ts"
    "$codegen_dir/generator" js > "$codegen_dir/abi.js"
    if [ "$cmd" = codegen-check ]; then
        cmp -s "$codegen_dir/abi.ts" npm/src/abi.ts && cmp -s "$codegen_dir/abi.js" web/abi.js || {
            echo 'generated ABI files are stale; run ./build.sh codegen' >&2; exit 1;
        }
    else
        if ! cmp -s "$codegen_dir/abi.ts" npm/src/abi.ts; then mv "$codegen_dir/abi.ts" npm/src/abi.ts; fi
        if ! cmp -s "$codegen_dir/abi.js" web/abi.js; then mv "$codegen_dir/abi.js" web/abi.js; fi
    fi
)

# Static library for the Quick Look extension (a separate repository). Hosted
# libc, both macOS architectures, only mb_* symbols left global or named.
build_macos_bridge() (
    out=${1:-build/macos-bridge}
    tmp=$(mktemp -d ./.macos-bridge.XXXXXX)
    trap 'rm -rf "$tmp"' 0
    trap 'exit 130' INT
    trap 'exit 143' HUP TERM
    mkdir "$tmp/include"
    cp src/mausmark_bridge.h src/abi.h "$tmp/include/"
    "$CC" -arch arm64 -arch x86_64 -mmacosx-version-min=14.0 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
        $([ "$strict" = 0 ] || echo -Werror) -Isrc -r -nostdlib -Wl,-x -Wl,-exported_symbol,'_mb_*' \
        src/mausmark_bridge.c -o "$tmp/mausmark_bridge.o"
    libtool -static -o "$tmp/libMausmarkBridge.a" "$tmp/mausmark_bridge.o"
    mkdir -p "$out"
    rm -rf "$out/MausmarkBridge.xcframework"
    xcodebuild -create-xcframework -library "$tmp/libMausmarkBridge.a" -headers "$tmp/include" \
        -output "$out/MausmarkBridge.xcframework" >/dev/null
    cp LICENSE HTML-LICENSE.txt UNICODE-LICENSE.txt "$out/MausmarkBridge.xcframework/"
    git rev-parse HEAD > "$out/MausmarkBridge.xcframework/REVISION"
    [ -z "$(git status --porcelain -- src)" ] || echo 'dirty' >> "$out/MausmarkBridge.xcframework/REVISION"
)

build_wasm_variants() {
    compile_wasm web/mausmark-nosimd.wasm -Os on
    compile_wasm web/mausmark-simd.wasm -Os on -msimd128
}

case "$cmd" in
    codegen|codegen-check) generate_abi ;;
    test)
        awk -f tools/check-test-registration.awk test/test.c test/markdown-syntax.h
        compile_checked test/test.c mausmark_test
        ./mausmark_test
        mkdir -p build
        "$CC" $native_flags test/bridge.c src/mausmark_bridge.c -o build/bridge_test
        ./build/bridge_test ;;
    cli) build_cli ;;
    macos-bridge) build_macos_bridge "$@" ;;
    vim-helper)
        compile_checked src/vim_helper.c mausmark_vim ;;
    spec|golden|fmt-check)
        build_cli
        [ "$cmd" != fmt-check ] || compile_native test/fmt_check.c mausmark_fmt_check
        case "$cmd" in fmt-check) driver=fmt_check ;; *) driver=$cmd ;; esac
        node "test/$driver.mjs" "$@" ;;
    bench|bench-ast-batch)
        case "$cmd" in bench) source=bench ;; *) source=bench_ast_batch ;; esac
        compile_native "benchmark/$source.c" "mausmark_$source"
        "./mausmark_$source" "$@" ;;
    bench-layout)
        CC="$CC" CFLAGS="$native_flags" sh ./benchmark/bench-layout.sh "$@" ;;
    wasm)
        generate_abi
        if [ "$ast_only" = 1 ]; then
            mkdir -p npm/dist
            compile_wasm npm/dist/mausmark.wasm -Os on -msimd128 -DMAUSMARK_AST_ONLY -Wl,--compress-relocations
        else
            compile_wasm web/mausmark.wasm -Os on -msimd128
        fi ;;
    wasm-check|bench-wasm)
        generate_abi
        build_wasm_variants
        if [ "$cmd" = wasm-check ]; then
            node test/wasm_simd_check.mjs
            node test/dom_equiv.mjs
        else
            node benchmark/bench_wasm.mjs "$@"
        fi ;;
    bench-wasm-build)
        # The experiment owns its matrix; it shares the shipping compiler recipe.
        if [ "$strict" = 1 ]; then set -- --strict "$@"; fi
        sh ./benchmark/wasm-build.sh "$@" ;;
esac

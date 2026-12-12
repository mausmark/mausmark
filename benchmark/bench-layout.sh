#!/bin/sh
set -e

# Paired source-tree comparison under ten semantics-preserving code layouts.
# Invoked by build.sh with CC and CFLAGS; run from the project root.
CC=${CC:-clang}
CFLAGS=${CFLAGS:--O2 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Isrc}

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
ref_source=benchmark/bench.c
# Reference revisions before the driver move kept their benchmark under test/.
[ -f "$ref_dir/$ref_source" ] || ref_source=test/bench.c
rows=$(mktemp ./mausmark_bench_layout.tsv.XXXXXX)
trap 'rm -f "$rows"' 0
trap 'exit 1' HUP INT TERM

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
    "$CC" $CFLAGS $fl -ffreestanding benchmark/bench.c -o mausmark_bench_layout \
        || { echo "bench-layout: layout $i failed to build (flags: $fl)" >&2; exit 1; }
    ( cd "$ref_dir" && "$CC" $CFLAGS $fl -ffreestanding "$ref_source" \
        -o "$out_dir/mausmark_bench_layout_ref" ) \
        || { echo "bench-layout: layout $i failed to build in $ref_dir (flags: $fl)" >&2; exit 1; }
    for f in "$@"; do
        for w in cur ref; do
            [ "$w" = cur ] && b=./mausmark_bench_layout || b=./mausmark_bench_layout_ref
            # $bflags must word-split, so it is deliberately unquoted.
            # Each side runs its own bench.c, so read both table formats:
            # current rows carry MiB/s in field 9 (label, p50, min, mean, p99,
            # max); before 2026-10-20 rows carried it in field 4, followed by
            # "MB/s", and render had a row of its own.
            output=$("$b" $bflags "$f") || {
                echo "bench-layout: layout $i $w failed for $f" >&2
                exit 1
            }
            printf '%s\n' "$output" | awk -v i="$i" -v f="$f" -v w="$w" '
                function rate() { return $5 == "MB/s" ? $4 : $9 }
                function record(metric, value) {
                    if (++seen[metric] != 1 || value !~ /^[0-9]+([.][0-9]+)?$/ || value + 0 <= 0) bad = 1
                    print i "\t" f "\t" w "\t" metric "\t" value
                }
                /^  source -> AST /  { record("AST", rate()) }
                /^  source -> HTML / { record("HTML", rate()) }
                /^  AST -> HTML /    { record("render", $9) }
                /^ *render .*MB\/s/  { record("render", $2) }
                END { if (bad || !seen["AST"] || !seen["HTML"] || !seen["render"]) exit 1 }' || {
                echo "bench-layout: layout $i $w invalid or incomplete rates for $f" >&2
                exit 1
            }
        done
    done
done > "$rows"

summary=$(awk -F'\t' -v fixtures="$#" '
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
        if (nl != 10 || nk != fixtures * 3 || NR != nk * 20) exit 1
        printf "\n%-24s %-7s %19s %19s %8s %7s\n", \
               "fixture", "metric", "cur  min..max (med)", "ref  min..max (med)", "delta", "won"
        for (n = 1; n <= nk; n++) {
            split(ord[n], p, SUBSEP); f = p[1]; m = p[2]
            c = med(f, m, "cur"); r = med(f, m, "ref")
            won = 0; pairs = 0
            for (j = 1; j <= nl; j++) {
                if (!((f SUBSEP m SUBSEP "cur" SUBSEP j) in v)) exit 1
                if (!((f SUBSEP m SUBSEP "ref" SUBSEP j) in v)) exit 1
                pairs++
                if (v[f SUBSEP m SUBSEP "cur" SUBSEP j] + 0 > v[f SUBSEP m SUBSEP "ref" SUBSEP j] + 0) won++
            }
            b = f; sub(/.*\//, "", b)
            printf "%-24s %-7s %6.0f..%-6.0f (%5.0f) %6.0f..%-6.0f (%5.0f) %+7.1f%% %4d/%-2d%s\n", \
                   b, m, lo(f,m,"cur"), hi(f,m,"cur"), c, lo(f,m,"ref"), hi(f,m,"ref"), r, \
                   r ? 100 * (c - r) / r : 0, won, pairs, \
                   (won >= 8 || pairs - won >= 8) ? "" : "  (unproven)"
        }
        printf "\nMiB/s, higher is better. Raw pairs in mausmark_bench_layout.tsv.\n"
    }' "$rows") || { echo "bench-layout: expected ten pairs per metric and distinct fixture" >&2; exit 1; }
mv "$rows" mausmark_bench_layout.tsv
printf '%s\n' "$summary"

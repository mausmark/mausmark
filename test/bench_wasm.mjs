// WASM benchmark harness — the shipping path's throughput.
//
//   ./build.sh bench-wasm -- [--scalar|--simd|--both] [file.md|dir ...]
//
// Run it through build.sh rather than node directly: this file times whatever
// web/mausmark-{simd,nosimd}.wasm happen to be on disk, and the target rebuilds
// them first. Invoking node by hand is fine once they are current.
//
// Defaults to --simd over test/cases, the variant that ships; --both adds the
// scalar run and the simd-gain ratio. Pass a directory to sweep it, which is how
// the df corpus gets measured:
//
//   ./build.sh bench-wasm -- ~/projects/mausmark-corpora/df
//
// Reported per fixture, mirroring test/bench.c so wasm and native numbers read the
// same way: each phase is calibrated to ~250 ms, then the median of 5 reps with the
// min..max spread. ops/s is whole-fixture parses per second, derived from that same
// sample (the reciprocal of the us column), so it compares only against runs on the
// same input.
//
// Two things this harness exists to get right, both of which the version before it
// got wrong:
//
//   - Warmup. V8 runs wasm through a baseline tier before optimizing it, and three
//     or five iterations do not escape it -- the same fixtures read 40-70% low.
//     Calibration doubles as warmup, floored at WARMUP_MIN iterations.
//   - Timing only mm_parse_dom. Reading the node array back into JS (to hash or
//     unpack it) costs more than the parse itself on a large fixture, so nothing
//     but the export call is inside the timed loop.
//
// It also reports bytes/node, the variable that predicts both the SIMD gain and the
// wasm/native ratio: the SIMD scan pays off on byte-dense prose (~3.4x at 145
// B/node) and much less on node-dense reference-heavy articles (~1.3x at 34
// B/node), because those are branch-bound rather than scan-bound.
import { readFileSync, readdirSync, statSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve, join, basename } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const enc = new TextEncoder();
const align = n => (n + 15) & ~15;

const TARGET_SEC = 0.25;
const REPS = 5;
const WARMUP_MIN = 20;
const WARM_SEC = 0.3;   // per module, before any timing (see warm())

const argv = process.argv.slice(2);
// SIMD is the shipping path, so it is the default; --both adds the scalar
// variant and the simd-gain ratio. --both must be tested first: it used to be
// the default and worked by falling through to it.
const want = argv.includes('--both') ? ['scalar', 'simd']
           : argv.includes('--scalar') ? ['scalar']
           : ['simd'];
const paths = argv.filter(a => !a.startsWith('--'));

// A directory argument expands to its .md files, so a whole corpus is one argument.
function expand(p) {
    const abs = resolve(p);
    if (statSync(abs).isDirectory()) {
        return readdirSync(abs).filter(f => f.endsWith('.md')).sort().map(f => join(abs, f));
    }
    return [abs];
}
const files = paths.length ? paths.flatMap(expand) : expand(resolve(__dirname, 'cases'));

const MODULES = { scalar: '../web/mausmark-nosimd.wasm', simd: '../web/mausmark-simd.wasm' };

async function load(rel) {
    const p = resolve(__dirname, rel);
    const { instance } = await WebAssembly.instantiate(readFileSync(p), {});
    return instance.exports;
}
// Deliberately NOT instantiated up front. Two live modules mean two 64 MB+ linear
// memories in one process and background compilation of one while the other is
// timed; that showed up as +-16% spread on whichever went first, against +-0.7%
// for the same module alone. Each module gets the process to itself for its pass
// (see below), and results are buffered so the report still reads per fixture.

// Lay the input and arena out in linear memory once per (module, fixture), so the
// timed loop below is the parse and nothing else.
function setup(mod, bytes) {
    const inLen = bytes.length;
    const inPtr = align(mod.__heap_base.value);
    const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
    const pPtr = align(inPtr + inLen);
    const need = pPtr + pSize, have = mod.memory.buffer.byteLength;
    if (need > have) mod.memory.grow(Math.ceil((need - have) / 65536));
    new Uint8Array(mod.memory.buffer, inPtr, inLen).set(bytes);
    return { inPtr, inLen, pPtr, pSize };
}

// Node count for the bytes/node column: one parse, read outside any timing. The
// MmDoc header is two i32 on wasm32 (nodes pointer, node count) and that is all.
function nodeCount(mod, s) {
    const h = mod.mm_parse_dom(s.inPtr, s.inLen, s.pPtr, s.pSize, 0);
    return h < 0 ? -1 : new Int32Array(mod.memory.buffer, h, 2)[1];
}

const median = xs => { const a = [...xs].sort((x, y) => x - y); return a[a.length >> 1]; };

const runner = (mod, s) => n => {
    const t0 = performance.now();
    for (let i = 0; i < n; i++) mod.mm_parse_dom(s.inPtr, s.inLen, s.pPtr, s.pSize, 0);
    return (performance.now() - t0) / 1000;
};

// Calibrate iterations to ~TARGET_SEC (which also tiers the module up), spend a
// further WARM_SEC there, then time REPS reps of that count.
function timePhase(mod, s) {
    const run = runner(mod, s);
    let iters = 1, dt = 0;
    while ((dt = run(iters)) < TARGET_SEC && iters < (1 << 28)) iters *= 2;
    iters = Math.max(WARMUP_MIN, Math.ceil(iters * TARGET_SEC / Math.max(dt, 1e-6)));
    const w0 = performance.now();
    do { run(iters); } while (performance.now() - w0 < WARM_SEC * 1000);
    const mb = s.inLen / (1024 * 1024), runs = [];
    for (let r = 0; r < REPS; r++) runs.push(mb * iters / run(iters));
    return { med: median(runs), lo: Math.min(...runs), hi: Math.max(...runs) };
}

// One module at a time, all fixtures, then drop it before loading the next.
const res = new Map();   // file -> { bytes, nodes, <variant>: timing }
for (const k of want) {
    const mod = await load(MODULES[k]);
    for (const f of files) {
        const bytes = enc.encode(readFileSync(f, 'utf8'));
        const s = setup(mod, bytes);
        const n = nodeCount(mod, s);
        if (!res.has(f)) res.set(f, { bytes: bytes.length, nodes: n });
        if (n < 0) continue;
        res.get(f)[k] = timePhase(mod, s);
    }
}

for (const [f, r] of res) {
    if (r.nodes < 0) { console.log(`${f}\nparse failed\n`); continue; }
    console.log(`${f}\n${r.bytes} bytes, ${r.nodes} nodes, ${(r.bytes / r.nodes).toFixed(1)} B/node, ` +
                `${REPS} reps ~${TARGET_SEC * 1000} ms each\n`);
    for (const k of want) {
        const t = r[k];
        if (!t) continue;
        console.log(`  parse ${k.padEnd(7)} ${t.med.toFixed(0).padStart(8)} MB/s ` +
                    `${(r.bytes / (t.med * 1.048576)).toFixed(1).padStart(9)} us ` +
                    `${(t.med * 1048576 / r.bytes).toFixed(0).padStart(8)} ops/s` +
                    `  +-${((t.hi - t.lo) / t.med * 100).toFixed(1)}%`);
    }
    if (r.scalar && r.simd) console.log(`  simd gain  ${(r.simd.med / r.scalar.med).toFixed(2)}x`);
    console.log();
}

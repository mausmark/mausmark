// WASM benchmark harness — the shipping path's throughput.
//
//   ./build.sh bench-wasm -- [--scalar|--simd|--both] [--cm] [--cm-html] [--svg=PATH] [file.md|dir ...]
//
// Run it through build.sh rather than node directly: this file times whatever
// web/mausmark-{simd,nosimd}.wasm happen to be on disk, and the target rebuilds
// them first. Invoking node (or bun) by hand is fine once they are current.
//
// Defaults to --simd over test/cases, the variant that ships; --both adds the
// scalar module and the simd gain (the "x scalar" column). Pass a directory to
// sweep it, which is how the df corpus gets measured:
//
//   ./build.sh bench-wasm -- ~/projects/mausmark-corpora/df
//
// --input measures JS string preparation and UTF-8 parsing separately.
// Add --input-kib=100 for synthetic text, --quick for exploratory runs.
//
// Output mirrors benchmark/bench.c: per fixture, rows source -> AST (mm_parse_dom)
// and source -> HTML (mm_to_html, parse plus render), each with p50 first, then
// min, mean, p99, max of microseconds per call over SAMPLES batches of
// ~BATCH_SEC; MiB/s and ops/s (whole-fixture calls per second) come from p50.
// `--cm` parses the CommonMark dialect and `--cm-html` renders the CommonMark
// output convention, separately, as in benchmark/bench.c. `--svg=PATH` also writes
// every row's distribution, each relative to its own p50.
//
// Two things this harness exists to get right:
//
//   - Warmup. V8 runs wasm through a baseline tier before optimizing it, and three
//     or five iterations do not escape it -- the same fixtures read 40-70% low.
//     Each row first calibrates to ~WARM_CALIBRATE seconds, floored at WARMUP_MIN
//     iterations, then spends WARM_SEC more before any sample is taken.
//   - Timing only the export call. Reading the node array back into JS (to hash or
//     unpack it) costs more than the parse itself on a large fixture, so nothing
//     but the export call is inside the timed loop.
//
// The header reports bytes/node, the variable that predicts both the SIMD gain and
// the wasm/native ratio: the SIMD scan pays off on byte-dense prose (~3.4x at 145
// B/node) and much less on node-dense reference-heavy articles (~1.3x at 34
// B/node), because those are branch-bound rather than scan-bound.
import { readFileSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve, join, basename } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const enc = new TextEncoder();
const align = n => (n + 15) & ~15;

const quick = process.argv.includes('--quick');
const SAMPLES = quick ? 100 : 200;
const BATCH_SEC = quick ? 0.001 : 0.005;
const WARM_CALIBRATE = quick ? 0.025 : 0.25;
const WARMUP_MIN = 20;
const WARM_SEC = quick ? 0.05 : 0.3;
const HTML_FRAGMENT = 1, HTML_COMMONMARK = 2; // MmHtmlMode

const argv = process.argv.slice(2);
// SIMD is the shipping path, so it is the default; --both adds the scalar
// variant and the simd-gain ratio. --both must be tested first: it used to be
// the default and worked by falling through to it.
const want = argv.includes('--both') ? ['scalar', 'simd']
           : argv.includes('--scalar') ? ['scalar']
           : ['simd'];
const dialect = argv.includes('--cm') ? 1 : 0;
const htmlMode = HTML_FRAGMENT | (argv.includes('--cm-html') ? HTML_COMMONMARK : 0);
const svgPath = argv.find(a => a.startsWith('--svg='))?.slice(6);
const paths = argv.filter(a => !a.startsWith('--'));
const runtime = process.versions.bun ? `Bun ${process.versions.bun}` : `Node ${process.version}`;

// A directory argument expands to its .md files, so a whole corpus is one argument.
function expand(p) {
    const abs = resolve(p);
    if (statSync(abs).isDirectory()) {
        return readdirSync(abs).filter(f => f.endsWith('.md')).sort().map(f => join(abs, f));
    }
    return [abs];
}
const inputSizes = argv.filter(a => a.startsWith('--input-kib=')).map(a => Number(a.split('=')[1]));
const files = paths.length || inputSizes.length ? paths.flatMap(expand) : expand(resolve(__dirname, '../test/cases'));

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

// Lay the input, arena and HTML output out in linear memory once per (module,
// fixture), so the timed loops below are the export call and nothing else.
function setup(mod, bytes) {
    const inLen = bytes.length;
    const inPtr = align(mod.__heap_base.value);
    const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
    const pPtr = align(inPtr + inLen);
    const outLen = inLen * 8 + 4096;
    const outPtr = align(pPtr + pSize);
    const need = outPtr + outLen, have = mod.memory.buffer.byteLength;
    if (need > have) mod.memory.grow(Math.ceil((need - have) / 65536));
    new Uint8Array(mod.memory.buffer, inPtr, inLen).set(bytes);
    return { inPtr, inLen, pPtr, pSize, outPtr, outLen };
}

// Node count for the bytes/node figure: one parse, read outside any timing. The
// MmDoc header is two i32 on wasm32 (nodes pointer, node count) and that is all.
function nodeCount(mod, s) {
    const h = mod.mm_parse_dom(s.inPtr, s.inLen, s.pPtr, s.pSize, dialect);
    return h < 0 ? -1 : new Int32Array(mod.memory.buffer, h, 2)[1];
}

const STAGES = {
    'source -> AST': (mod, s) => () => mod.mm_parse_dom(s.inPtr, s.inLen, s.pPtr, s.pSize, dialect),
    'source -> HTML': (mod, s) => () => mod.mm_to_html(s.inPtr, s.inLen, s.pPtr, s.pSize, s.outPtr, s.outLen, htmlMode, dialect),
};

const pct = (sorted, p) => sorted[Math.ceil(SAMPLES * p / 100) - 1];

// Warm up (calibration to ~WARM_CALIBRATE tiers the module up, then WARM_SEC
// more), then time SAMPLES batches of ~BATCH_SEC. A sample is microseconds per call.
function timeStage(call) {
    const run = n => {
        const t0 = performance.now();
        for (let i = 0; i < n; i++) call();
        return (performance.now() - t0) / 1000;
    };
    let iters = 1;
    while (run(iters) < WARM_CALIBRATE && iters < (1 << 28)) iters *= 2;
    iters = Math.max(WARMUP_MIN, iters);
    const w0 = performance.now();
    do { run(iters); } while (performance.now() - w0 < WARM_SEC * 1000);
    // Size the batch from a warmed run, not from calibration's slower early tiers.
    const perCall = Math.max(run(iters), 1e-9) / iters;
    const batch = Math.max(1, Math.round(BATCH_SEC / perCall));
    const us = [];
    for (let r = 0; r < SAMPLES; r++) us.push(run(batch) / batch * 1e6);
    const sorted = [...us].sort((a, b) => a - b);
    return {
        us: sorted, min: sorted[0], max: sorted[SAMPLES - 1],
        mean: us.reduce((a, b) => a + b, 0) / SAMPLES,
        p25: pct(sorted, 25), p50: pct(sorted, 50), p75: pct(sorted, 75), p99: pct(sorted, 99),
    };
}

function measureInput(mod, name, text) {
    const bytes = enc.encode(text);
    const s = setup(mod, bytes);
    const parse = STAGES['source -> AST'](mod, s);
    if (parse() < 0) throw Error(`parse failed: ${name}`);
    const parser = timeStage(parse);
    // Reuse views for every method. The parser arena is idle during copies,
    // so its first bytes can accommodate the worst-case UTF-8 destination.
    const u8 = new Uint8Array(mod.memory.buffer, s.inPtr, text.length * 3);
    const u16 = new Uint16Array(mod.memory.buffer, s.inPtr, text.length);
    const current = () => u8.set(enc.encode(text));
    const into = () => enc.encodeInto(text, u8);
    const copy = () => {
        for (let i = 0; i < text.length; i++) u16[i] = text.charCodeAt(i);
    };
    for (const prepare of [current, into]) {
        u8.fill(0);
        const result = prepare();
        if ((result && (result.read !== text.length || result.written !== bytes.length)) ||
            bytes.some((b, i) => b !== u8[i])) throw Error(`UTF-8 mismatch: ${name}`);
    }
    const buffer = Buffer.from(mod.memory.buffer, s.inPtr, u16.byteLength);
    const nativeCopy = () => buffer.write(text, 'utf16le');
    for (const prepare of [copy, nativeCopy]) {
        u16.fill(0);
        const written = prepare();
        if ((written !== undefined && written !== u16.byteLength) ||
            u16.some((c, i) => c !== text.charCodeAt(i))) throw Error(`UTF-16 mismatch: ${name}`);
    }
    const stages = {current: timeStage(current), into: timeStage(into), copy: timeStage(copy),
                    nativeCopy: timeStage(nativeCopy), parser};
    const fastest = Math.min(stages.current.p50, stages.into.p50);
    const budget = t => +(100 * (fastest - t.p50) / parser.p50).toFixed(2);
    const times = p => Object.fromEntries(Object.entries(stages).map(([k, t]) => [k, +t[p].toFixed(3)]));
    console.log(JSON.stringify({
        name, runtime, variant: want[0], dialect, bytes: bytes.length, units: text.length, samples: SAMPLES,
        p50_us: times('p50'), p99_us: times('p99'),
        budget_pct: {copy: budget(stages.copy), nativeCopy: budget(stages.nativeCopy)},
    }));
}

const dialectName = dialect ? 'CommonMark' : 'Markdown';
const htmlName = htmlMode & HTML_COMMONMARK ? 'CommonMark HTML' : 'Markdown HTML';
function benchmarkInput(mod) {
    console.error('budget_pct: affordable UTF-16 parser slowdown vs fastest UTF-8 preparation');
    for (const f of files) measureInput(mod, basename(f), readFileSync(f, 'utf8'));
    for (const kib of inputSizes) {
        if (!Number.isSafeInteger(kib) || kib < 1) throw Error('Expected positive integer KiB');
        for (const [label, word] of Object.entries({
            ascii: 'summer', latin1: 'résumé', cyrillic: 'привет', cjk: '日本語の文章',
            emoji: '🌿🌱🌳', mixed: 'aé日б🌿',
        })) {
            const line = `A **${word}** and ${word} [link](url) ${word}.\n\n`;
            const text = line.repeat(Math.ceil(kib * 1024 / enc.encode(line).length));
            measureInput(mod, `${label}-${kib}KiB`, text);
        }
    }
}

const input = argv.includes('--input') || inputSizes.length > 0;
if (input && (want.length !== 1 || svgPath)) throw Error('Input benchmark requires one variant and no SVG');
// One module at a time, all fixtures, then drop it before loading the next.
const res = new Map();   // file -> { bytes, nodes, rows: Map(stage -> Map(variant -> timing)) }
for (const k of want) {
    const mod = await load(MODULES[k]);
    if (input) {
        benchmarkInput(mod);
        continue;
    }
    for (const f of files) {
        const bytes = enc.encode(readFileSync(f, 'utf8'));
        const s = setup(mod, bytes);
        const n = nodeCount(mod, s);
        if (!res.has(f)) res.set(f, { bytes: bytes.length, nodes: n, rows: new Map() });
        if (n < 0) continue;
        if (mod.mm_to_html(s.inPtr, s.inLen, s.pPtr, s.pSize, s.outPtr, s.outLen, htmlMode, dialect) < 0) {
            console.error(`${f}: mm_to_html failed`);
            process.exit(1);
        }
        const rows = res.get(f).rows;
        for (const [stage, make] of Object.entries(STAGES)) {
            if (!rows.has(stage)) rows.set(stage, new Map());
            rows.get(stage).set(k, timeStage(make(mod, s)));
        }
    }
}

const col = (v, w, d = 2) => v.toFixed(d).padStart(w);
const svgRows = [];
for (const [f, r] of res) {
    if (r.nodes < 0) { console.log(`${f}\nparse failed\n`); continue; }
    console.log(`${f}\n${r.bytes} bytes, ${r.nodes} nodes, ${(r.bytes / r.nodes).toFixed(1)} B/node, ` +
                `${dialectName} -> ${htmlName}, ${runtime}, ${SAMPLES} samples of ~${BATCH_SEC * 1000} ms per row\n`);
    // One header, one width per column: the columns line up by construction.
    console.log(`  ${'us per call'.padEnd(23)} ${'p50'.padStart(8)}   ${'min'.padStart(8)} ${'mean'.padStart(8)} ` +
                `${'p99'.padStart(8)} ${'max'.padStart(8)} ${'MiB/s'.padStart(9)} ${'ops/s'.padStart(10)} ${'x scalar'.padStart(9)}`);
    svgRows.push({ section: basename(f), bytes: r.bytes });
    for (const [stage, byVariant] of r.rows) {
        for (const k of [...want].reverse()) {
            const t = byVariant.get(k);
            const gain = byVariant.get('scalar') ? (byVariant.get('scalar').p50 / t.p50).toFixed(2) : '';
            const label = `${stage}  ${k}`;
            console.log(`  ${label.padEnd(23)} ${col(t.p50, 8)}   ${col(t.min, 8)} ${col(t.mean, 8)} ${col(t.p99, 8)} ` +
                        `${col(t.max, 8)} ${col(r.bytes / 1048576 / (t.p50 * 1e-6), 9, 0)} ${col(1e6 / t.p50, 10, 0)} ${gain.padStart(9)}`);
            svgRows.push({ name: `${stage.replace('->', '→')} ${k}`, ...t });
        }
    }
    console.log();
}

if (svgPath) {
    writeFileSync(svgPath, svg(svgRows));
    console.log(`distributions written to ${svgPath}`);
}

// Same chart as benchmark/bench.c's write_svg: each row on a scale relative to its own
// p50, shared across rows, every sample drawn; the axis ends past the largest p99
// and a max beyond it gets an arrow. Section rows name the fixture.
function svg(rows) {
    const timed = rows.filter(r => r.name);
    const rel = (r, v) => (v / r.p50 - 1) * 100;
    let lo = 0, hi = 0;
    for (const r of timed) { lo = Math.min(lo, rel(r, r.min)); hi = Math.max(hi, rel(r, r.p99)); }
    hi = hi * 1.15 + 1; lo -= 1;
    const left = 320, right = 720, row = 38, width = 920;
    const height = 60 + row * timed.length + 26 * (rows.length - timed.length) + 60;
    const X = v => left + (Math.min(Math.max(v, lo), hi) - lo) / (hi - lo) * (right - left);
    const esc = s => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;');
    let b = `<text x="20" y="26" class="title">WASM · ${dialectName} → ${htmlName} · ${esc(runtime)} · ${SAMPLES} samples per row</text>\n`;
    b += `<text x="${left - 20}" y="50" class="head end">p50</text><text x="${left}" y="50" class="head">time relative to the row's p50</text>` +
         `<text x="${right + 90}" y="50" class="head end">p99</text><text x="${right + 170}" y="50" class="head end">max (µs)</text>\n`;
    let y = 60;
    for (const r of rows) {
        if (!r.name) {
            b += `<text x="20" y="${y + 18}" class="section">${esc(r.section)} · ${r.bytes} bytes</text>\n`;
            y += 26;
            continue;
        }
        const m = y + row / 2;
        b += `<text x="20" y="${m + 4}">${esc(r.name)}</text><text x="${left - 20}" y="${m + 4}" class="p50v">${r.p50.toFixed(2)} µs</text>\n`;
        b += `<line x1="${X(rel(r, r.min))}" x2="${X(rel(r, r.max))}" y1="${m}" y2="${m}" class="wick"/>\n`;
        if (rel(r, r.max) > hi) b += `<path d="M${right + 2} ${m - 4} L${right + 8} ${m} L${right + 2} ${m + 4}" class="wick"/>\n`;
        const x1 = X(rel(r, r.p25)), x3 = X(rel(r, r.p75));
        b += `<rect x="${x1}" y="${y + 9}" width="${Math.max(1, x3 - x1)}" height="${row - 18}" class="box"/>\n`;
        b += `<line x1="${X(0)}" x2="${X(0)}" y1="${y + 6}" y2="${y + row - 6}" class="p50"/>\n`;
        b += `<line x1="${X(rel(r, r.p99))}" x2="${X(rel(r, r.p99))}" y1="${y + 10}" y2="${y + row - 10}" class="p99"/>\n`;
        b += `<circle cx="${X(rel(r, r.mean))}" cy="${m}" r="2.5" class="mean"/>\n`;
        b += r.us.map(v => `<circle cx="${X(rel(r, v)).toFixed(1)}" cy="${y + row - 3}" r="0.9" class="dot"/>`).join('') + '\n';
        b += `<text x="${right + 90}" y="${m + 4}" class="end">${r.p99.toFixed(2)}</text><text x="${right + 170}" y="${m + 4}" class="end">${r.max.toFixed(2)}</text>\n`;
        y += row;
    }
    const range = hi - lo, step = range > 120 ? 50 : range > 40 ? 20 : range > 15 ? 5 : 2;
    b += `<line x1="${left}" x2="${right}" y1="${y + 4}" y2="${y + 4}" class="axis"/>\n`;
    for (let t = Math.ceil(lo / step) * step; t <= hi; t += step) {
        b += `<line x1="${X(t)}" x2="${X(t)}" y1="${y + 4}" y2="${y + 8}" class="axis"/>` +
             `<text x="${X(t)}" y="${y + 20}" class="tick">${t > 0 ? '+' : ''}${t + 0}%</text>\n`;
    }
    b += `<text x="20" y="${y + 44}" class="legend">wick min..max (arrow: max beyond axis) · box p25..p75 · bar p50 · red tick p99 · circle mean · dots: every sample</text>\n`;
    return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${width} ${height}" width="${width}" height="${height}" ` +
        `font-family="ui-monospace, SFMono-Regular, Menlo, monospace" font-size="12">\n` +
        `<style>svg{background:#fff;color:#1c1c1e} text{fill:currentColor} .title{font-weight:600} .section{font-weight:600} ` +
        `.head,.legend,.tick{fill:#6e6e73} .tick{text-anchor:middle;font-size:10px} .end{text-anchor:end} ` +
        `.p50v{text-anchor:end;font-weight:600} .axis{stroke:#8e8e93} .wick{stroke:#3a6ea5;stroke-width:1.5;fill:none} ` +
        `.box{fill:#3a6ea5;fill-opacity:.35;stroke:#3a6ea5} .p50{stroke:#1c1c1e;stroke-width:2} ` +
        `.p99{stroke:#c0392b;stroke-width:2} .mean{fill:#fff;stroke:#1c1c1e} .dot{fill:#3a6ea5;fill-opacity:.5} ` +
        `@media (prefers-color-scheme:dark){svg{background:#1c1c1e;color:#f2f2f7} .p50{stroke:#f2f2f7} ` +
        `.mean{fill:#1c1c1e;stroke:#f2f2f7}}</style>\n${b}</svg>\n`;
}

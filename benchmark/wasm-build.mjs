// Isolated WASM export benchmark. The parent runs under Node and launches one
// fresh Node/Bun process per (binary, dialect); the child times only mm_parse_dom.
// Run via ./build.sh bench-wasm-build [file.md|dir ...], which builds the binaries.
import { createHash } from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { readFileSync, readdirSync, statSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const opts = ['Oz', 'O2', 'O3'];
const dialects = { md: 0, cm: 1 };
const targetMs = 250, warmMs = 300, reps = 5;
const align = n => (n + 15) & ~15;
const median = values => [...values].sort((a, b) => a - b)[values.length >> 1];

function filesFor(paths) {
    return (paths.length ? paths : ['test/cases/mobydick.md', 'test/cases/mobydick-hard.md'])
        .flatMap(path => {
            const p = resolve(path);
            return statSync(p).isDirectory()
                ? readdirSync(p).filter(f => f.endsWith('.md')).sort().map(f => join(p, f))
                : [p];
        });
}

async function measure(binary, dialect, files) {
    const { instance } = await WebAssembly.instantiate(readFileSync(binary), {});
    const ex = instance.exports;
    const results = [];
    for (const file of files) {
        const bytes = readFileSync(file);
        if (!bytes.length) throw new Error(`${file}: empty fixture`);
        const inPtr = align(ex.__heap_base.value);
        const arenaPtr = align(inPtr + bytes.length);
        const arenaSize = Math.max(bytes.length * 128 + 65536, 64 * 1024 * 1024);
        const need = arenaPtr + arenaSize - ex.memory.buffer.byteLength;
        if (need > 0) ex.memory.grow(Math.ceil(need / 65536));
        new Uint8Array(ex.memory.buffer, inPtr, bytes.length).set(bytes);

        // Correctness preflight and a signature to detect differences between
        // optimization levels/engines. This read is never part of the timing.
        const header = ex.mm_parse_dom(inPtr, bytes.length, arenaPtr, arenaSize, dialect);
        if (header < 0) throw new Error(`${file}: parse failed (${binary}, dialect ${dialect})`);
        const [nodesPtr, nodes] = new Int32Array(ex.memory.buffer, header, 2);
        if (nodes <= 0) throw new Error(`${file}: invalid node count`);
        const signature = createHash('sha256')
            .update(new Uint8Array(ex.memory.buffer, nodesPtr, nodes * 16)).digest('hex');
        const run = n => {
            const start = performance.now();
            for (let i = 0; i < n; i++) ex.mm_parse_dom(inPtr, bytes.length, arenaPtr, arenaSize, dialect);
            return performance.now() - start;
        };
        let n = 1, elapsed;
        do { elapsed = run(n); n *= 2; } while (elapsed < targetMs && n < (1 << 28));
        n = Math.max(20, Math.ceil(n / 2 * targetMs / Math.max(elapsed, 0.001)));
        const warmStart = performance.now();
        do { run(n); } while (performance.now() - warmStart < warmMs);
        const speeds = Array.from({ length: reps }, () => bytes.length / 1048576 * n / (run(n) / 1000));
        results.push({ file, bytes: bytes.length, nodes, signature,
            mibPerSecond: median(speeds), min: Math.min(...speeds), max: Math.max(...speeds) });
    }
    return results;
}

function invoke(engine, args) {
    const result = spawnSync(engine, args, { encoding: 'utf8', maxBuffer: 16 * 1024 * 1024 });
    if (result.error || result.status !== 0)
        throw new Error(`${engine} ${args.join(' ')}: ${result.error?.message || result.stderr || `exit ${result.status}`}`);
    return result.stdout.trim();
}

const [mode, ...args] = process.argv.slice(2);
if (mode === '--measure') {
    const [binary, dialect, ...fixtures] = args;
    if (!(dialect in dialects) || !fixtures.length) throw new Error('expected dialect and fixtures');
    console.log(JSON.stringify(await measure(binary, dialects[dialect], fixtures)));
} else {
    const dir = mode, paths = args;
    if (!dir) throw new Error('run via ./build.sh bench-wasm-build [file.md|dir ...]');
    const files = filesFor(paths);
    if (!files.length) throw new Error('no .md fixtures found');
    const engines = [['node', process.execPath]];
    const bun = spawnSync('bun', ['--version'], { encoding: 'utf8' });
    if (!bun.error && bun.status === 0) engines.push(['bun', 'bun']);
    const script = fileURLToPath(import.meta.url);
    const sizes = Object.fromEntries(opts.map(opt => [opt, statSync(join(dir, `${opt}.wasm`)).size]));
    const versions = Object.fromEntries(engines.map(([name, exe]) =>
        [name, invoke(exe, ['--version'])]));
    const results = {};
    for (const [engine, exe] of engines) {
        results[engine] = {};
        for (const opt of opts) {
            results[engine][opt] = {};
            for (const dialect of Object.keys(dialects)) {
                const stdout = invoke(exe, [script, '--measure', join(dir, `${opt}.wasm`), dialect, ...files]);
                results[engine][opt][dialect] = JSON.parse(stdout);
            }
        }
    }
    // Parsing must yield the same AST across builds and runtimes for each dialect.
    for (let i = 0; i < files.length; i++) for (const dialect of Object.keys(dialects)) {
        const expected = results.node.O2[dialect][i].signature;
        for (const [engine] of engines) for (const opt of opts) {
            if (results[engine][opt][dialect][i].signature !== expected)
                throw new Error(`AST mismatch: ${files[i]} (${engine}, ${opt}, ${dialect})`);
        }
    }
    console.log(`WASM SIMD AST-only, mm_parse_dom only; ${reps} × ~${targetMs} ms per cell`);
    console.log(`Runtime: ${engines.map(([name]) => `${name} ${versions[name]}`).join(', ')}`);
    if (engines.length === 1) console.log('Bun not found; Node results only.');
    console.log(`Binary size: ${opts.map(opt => `${opt} ${sizes[opt]} B (${(sizes[opt] / sizes.O2).toFixed(2)}× O2)`).join('  ')}\n`);
    for (let i = 0; i < files.length; i++) {
        console.log(`${files[i]} (${results.node.O2.md[i].bytes} bytes)`);
        for (const [engine] of engines) {
            console.log(`  ${engine}  opt   md MiB/s   cm MiB/s   cm/md   md/O2   cm/O2   spread md/cm`);
            for (const opt of opts) {
                const md = results[engine][opt].md[i], cm = results[engine][opt].cm[i];
                const base = results[engine].O2;
                const spread = r => ((r.max - r.min) / (2 * r.mibPerSecond) * 100).toFixed(1);
                console.log(`  ${engine.padEnd(5)} ${opt.padEnd(3)} ${md.mibPerSecond.toFixed(1).padStart(10)} ${cm.mibPerSecond.toFixed(1).padStart(10)}` +
                    `   ${(cm.mibPerSecond / md.mibPerSecond).toFixed(2)}×   ${(md.mibPerSecond / base.md[i].mibPerSecond).toFixed(2)}×   ${(cm.mibPerSecond / base.cm[i].mibPerSecond).toFixed(2)}×   ±${spread(md)}/±${spread(cm)}%`);
            }
        }
        if (results.bun) {
            console.log('  Bun/Node     md       cm');
            for (const opt of opts) {
                const ratio = dialect => (results.bun[opt][dialect][i].mibPerSecond /
                    results.node[opt][dialect][i].mibPerSecond).toFixed(2);
                console.log(`  ${opt.padEnd(3)}       ${ratio('md')}×    ${ratio('cm')}×`);
            }
        }
        console.log();
    }
}

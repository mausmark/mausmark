// Isolated SIMD AST-only build comparison; run via ./build.sh bench-wasm-build.
// Fresh processes, rotating/alternating order, prepared inputs and reused arenas.
import { createHash } from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { readFileSync, readdirSync, statSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { gzipSync, brotliCompressSync, constants } from 'node:zlib';

const dialects = { md: 0, cm: 1 };
const targetMs = 250, warmMs = Number(process.env.WASM_BENCH_WARM_MS || 300), reps = 5;
if (!Number.isFinite(warmMs) || warmMs < 0) throw new Error('invalid WASM_BENCH_WARM_MS');
const align = n => (n + 15) & ~15;
const median = values => {
    const sorted = [...values].sort((a, b) => a - b), mid = sorted.length >> 1;
    return sorted.length % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
};
const hash = bytes => createHash('sha256').update(bytes).digest('hex');

function expand(path) {
    const p = resolve(path);
    return statSync(p).isDirectory()
        ? readdirSync(p).filter(f => f.endsWith('.md')).sort().map(f => join(p, f))
        : [p];
}

function workloadsFor(paths) {
    const workloads = [];
    for (const path of paths.length ? paths : ['test/cases/mobydick.md', 'test/cases/mobydick-hard.md']) {
        if (path.startsWith('--batch=') || path.startsWith('--list=')) {
            const [flag, ...parts] = path.split('='), value = parts.join('=');
            const files = flag === '--list'
                ? readFileSync(value, 'utf8').split(/\r?\n/).filter(Boolean).map(p => resolve(p))
                : expand(value);
            workloads.push({ name: path, files });
        } else if (path.startsWith('--')) {
            throw new Error(`unknown option: ${path}`);
        } else {
            workloads.push(...expand(path).map(file => ({ name: file, files: [file] })));
        }
    }
    if (!workloads.length || workloads.some(w => !w.files.length)) throw new Error('empty workload');
    return workloads;
}

async function measure(binary, dialect, workloads) {
    const { instance } = await WebAssembly.instantiate(readFileSync(binary), {});
    const ex = instance.exports, results = [];
    for (const workload of workloads) {
        const inputs = workload.files.map(file => ({ file, bytes: readFileSync(file) }));
        let cursor = align(ex.__heap_base.value);
        for (const input of inputs) {
            if (!input.bytes.length) throw new Error(`${input.file}: empty fixture`);
            input.ptr = cursor;
            cursor = align(cursor + input.bytes.length);
        }
        const arenaPtr = cursor;
        const arenaSize = Math.max(...inputs.map(i => i.bytes.length)) * 128 + 65536;
        const need = arenaPtr + arenaSize - ex.memory.buffer.byteLength;
        if (need > 0) ex.memory.grow(Math.ceil(need / 65536));
        const signature = createHash('sha256');
        let bytes = 0, nodes = 0;
        for (const input of inputs) {
            new Uint8Array(ex.memory.buffer, input.ptr, input.bytes.length).set(input.bytes);
            const header = ex.mm_parse_dom(input.ptr, input.bytes.length, arenaPtr, arenaSize, dialect);
            if (header < 0) throw new Error(`${input.file}: parse failed (${binary}, dialect ${dialect})`);
            const [nodesPtr, count] = new Int32Array(ex.memory.buffer, header, 2);
            if (count <= 0) throw new Error(`${input.file}: invalid node count`);
            // Include boundaries, input hashes and node bytes, outside timing.
            signature.update(`${input.bytes.length}:${count}:${hash(input.bytes)}:`);
            signature.update(new Uint8Array(ex.memory.buffer, nodesPtr, count * 16));
            bytes += input.bytes.length;
            nodes += count;
        }
        const run = n => {
            const start = performance.now();
            for (let i = 0; i < n; i++) for (const input of inputs)
                ex.mm_parse_dom(input.ptr, input.bytes.length, arenaPtr, arenaSize, dialect);
            return performance.now() - start;
        };
        let n = 1, elapsed;
        do { elapsed = run(n); n *= 2; } while (elapsed < targetMs && n < (1 << 28));
        n = Math.max(1, Math.ceil(n / 2 * targetMs / Math.max(elapsed, 0.001)));
        const warmStart = performance.now();
        do { run(n); } while (performance.now() - warmStart < warmMs);
        const samples = Array.from({ length: reps }, () => run(n) / n * 1000 / inputs.length);
        results.push({ name: workload.name, documents: inputs.length, bytes, nodes,
            signature: signature.digest('hex'), usPerDocument: median(samples), samples });
    }
    return results;
}

function invoke(engine, args, input) {
    const result = spawnSync(engine, args, { input, encoding: 'utf8', maxBuffer: 32 * 1024 * 1024 });
    if (result.error || result.status !== 0)
        throw new Error(`${engine}: ${result.error?.message || result.stderr || `exit ${result.status}`}`);
    return result.stdout.trim();
}

const [mode, ...args] = process.argv.slice(2);
if (mode === '--measure') {
    const [binary, dialect] = args;
    if (!(dialect in dialects)) throw new Error('expected dialect');
    console.log(JSON.stringify(await measure(binary, dialects[dialect], JSON.parse(readFileSync(0, 'utf8')))));
} else {
    const dir = mode;
    if (!dir) throw new Error('run via ./build.sh bench-wasm-build -- [file|dir|--batch=dir|--list=file ...]');
    const workloads = workloadsFor(args);
    const passes = Number(process.env.WASM_BENCH_PASSES || 3);
    if (!Number.isInteger(passes) || passes < 1) throw new Error('WASM_BENCH_PASSES must be a positive integer');
    const engines = [['node', process.execPath]];
    const bun = spawnSync('bun', ['--version'], { encoding: 'utf8' });
    if (!bun.error && bun.status === 0) engines.push(['bun', 'bun']);
    const script = fileURLToPath(import.meta.url);
    const opts = readdirSync(dir).filter(f => f.endsWith('.wasm')).map(f => f.slice(0, -5)).sort();
    if (!opts.includes('O2')) throw new Error('missing O2 reference');
    const sizes = {}, aliases = {}, seen = new Map();
    for (const opt of ['O2', ...opts.filter(o => o !== 'O2')]) {
        const bytes = readFileSync(join(dir, `${opt}.wasm`)), sha256 = hash(bytes);
        sizes[opt] = { raw: bytes.length, gzip: gzipSync(bytes, { level: 9 }).length,
            brotli: brotliCompressSync(bytes, { params: {
                [constants.BROTLI_PARAM_QUALITY]: 11,
                [constants.BROTLI_PARAM_MODE]: constants.BROTLI_MODE_GENERIC,
            } }).length, sha256 };
        if (seen.has(sha256)) aliases[opt] = seen.get(sha256);
        else seen.set(sha256, opt);
    }
    const unique = opts.filter(opt => !aliases[opt]);
    const versions = Object.fromEntries(engines.map(([name, exe]) => [name, invoke(exe, ['--version'])]));
    const toolchain = {};
    for (const [name, variable] of [['compiler', 'WASM_BENCH_CC'], ['linker', 'WASM_BENCH_LD'],
        ['binaryen', 'WASM_BENCH_OPT_BIN']]) {
        const exe = process.env[variable];
        if (!exe || (name === 'binaryen' && !opts.some(o => o.includes('binaryen')))) continue;
        toolchain[name] = invoke(exe, ['--version']);
    }
    const results = Object.fromEntries(engines.map(([name]) => [name,
        Object.fromEntries(unique.map(opt => [opt, { md: [], cm: [] }]))]));
    for (let pass = 0; pass < passes; pass++) {
        const rotated = [...unique.slice(pass % unique.length), ...unique.slice(0, pass % unique.length)];
        const order = pass % 2 ? rotated.reverse() : rotated;
        for (const [engine, exe] of pass % 2 ? [...engines].reverse() : engines) {
            for (const opt of order) for (const dialect of pass % 2 ? ['cm', 'md'] : ['md', 'cm']) {
                console.error(`pass ${pass + 1}/${passes}: ${engine} ${opt} ${dialect}`);
                results[engine][opt][dialect].push(JSON.parse(invoke(exe,
                    [script, '--measure', join(dir, `${opt}.wasm`), dialect], JSON.stringify(workloads))));
            }
        }
    }
    for (let i = 0; i < workloads.length; i++) for (const dialect of Object.keys(dialects)) {
        const expected = results.node.O2[dialect][0][i].signature;
        for (const [engine] of engines) for (const opt of unique)
            for (const pass of results[engine][opt][dialect]) {
                if (pass[i].signature !== expected)
                    throw new Error(`AST mismatch: ${workloads[i].name} (${engine}, ${opt}, ${dialect})`);
            }
    }
    const summary = {};
    console.log(`SIMD AST-only; parse/export-call timing, no loading/copying/AST reads; ${passes} passes × ${reps} reps`);
    console.log(`Runtimes: ${engines.map(([name]) => `${name} ${versions[name]}`).join(', ')}`);
    console.log('Size in bytes (gzip -9 / Brotli quality 11, offline precompression):');
    for (const opt of opts) console.log(`  ${opt.padEnd(20)} ${sizes[opt].raw} raw  ${sizes[opt].gzip} gzip  ${sizes[opt].brotli} br${aliases[opt] ? `  identical to ${aliases[opt]}` : ''}`);
    for (const [engine] of engines) {
        summary[engine] = {};
        for (let i = 0; i < workloads.length; i++) {
            console.log(`\n${engine}: ${workloads[i].name} (µs/document; throughput change vs O2; winning passes)`);
            for (const opt of opts) {
                const actual = aliases[opt] || opt;
                const row = Object.fromEntries(Object.keys(dialects).map(dialect => {
                    const times = results[engine][actual][dialect].map(p => p[i].usPerDocument);
                    const ratios = times.map((time, pass) => results[engine].O2[dialect][pass][i].usPerDocument / time);
                    return [dialect, { usPerDocument: median(times), throughputChangePercent: (median(ratios) - 1) * 100,
                        wins: ratios.filter(r => r > 1).length }];
                }));
                (summary[engine][opt] ||= []).push({ name: workloads[i].name, ...row });
                const cell = r => `${r.usPerDocument.toFixed(3)} µs, ${r.throughputChangePercent.toFixed(2)}%, ${r.wins}/${passes}`;
                console.log(`  ${opt.padEnd(20)} MD ${cell(row.md)}; CM ${cell(row.cm)}`);
            }
        }
    }
    if (process.env.WASM_BENCH_JSON) {
        const inputs = Object.fromEntries([...new Set(workloads.flatMap(w => w.files))].map(file => {
            const bytes = readFileSync(file);
            return [file, { bytes: bytes.length, sha256: hash(bytes) }];
        }));
        writeFileSync(process.env.WASM_BENCH_JSON, JSON.stringify({ versions, toolchain, passes, targetMs, warmMs, reps,
            workloads, inputs, sizes, aliases, summary, results }, null, 2) + '\n');
        console.log(`\nRaw results: ${process.env.WASM_BENCH_JSON}`);
    }
}

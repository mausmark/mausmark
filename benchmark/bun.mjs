// Bun API comparison, deliberately separate from the native render-stream benchmark.
// Run: bun benchmark/bun.mjs [--corpus=curl|tldr]
import { createHash } from 'node:crypto';
import { spawnSync } from 'node:child_process';
import { readFileSync, mkdirSync, writeFileSync } from 'node:fs';
import { cpus, platform, release } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { ParseMode, HtmlMode } from '../npm/src/abi.ts';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const cache = process.env.MAUSMARK_BENCH_CACHE || join(root, '.benchmark-cache');
const manifest = JSON.parse(readFileSync(join(root, 'benchmark/manifest.json'), 'utf8'));
const options = { tables: false, strikethrough: false, tasklists: false, autolinks: false, tagFilter: false };
const targetMs = 250, warmMs = 300, repetitions = 5;
const hash = bytes => createHash('sha256').update(bytes).digest('hex');
const median = xs => [...xs].sort((a, b) => a - b)[xs.length >> 1];
const align = n => Math.ceil(n / 16) * 16;

function invoke(command, args) {
    const result = spawnSync(command, args, { cwd: root, encoding: 'utf8', maxBuffer: 32 * 1024 * 1024 });
    if (result.error || result.status !== 0)
        throw new Error(result.error?.message || result.stderr || `${command} exited ${result.status}`);
    return result.stdout;
}

function loadCorpus(name) {
    const pin = manifest.corpora[name];
    const selection = readFileSync(join(root, `benchmark/manifests/${name}.txt`));
    if (hash(selection) !== pin.manifestSha256) throw new Error(`${name}: selection manifest changed`);
    const inputs = selection.toString().trimEnd().split('\n').map(line => {
        const match = /^([a-f0-9]{64})  (\d+)  (.+)$/.exec(line);
        if (!match) throw new Error(`Invalid manifest line: ${line}`);
        const bytes = readFileSync(join(cache, 'sources', pin.root, match[3]));
        if (bytes.length !== Number(match[2]) || hash(bytes) !== match[1])
            throw new Error(`${name}: changed input ${match[3]}`);
        const source = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bytes);
        return { name: match[3], source, byteLength: bytes.length };
    });
    if (inputs.length !== pin.fileCount || inputs.reduce((n, i) => n + i.byteLength, 0) !== pin.bytes)
        throw new Error(`${name}: corpus totals differ`);
    return inputs;
}

async function renderer(implementation, maxBytes) {
    if (implementation === 'bun-html') return source => Bun.markdown.html(source, options);
    if (implementation !== 'mausmark-wasm-html') throw new Error(`Unknown implementation: ${implementation}`);
    const { instance } = await WebAssembly.instantiate(readFileSync(join(root, 'web/mausmark.wasm')), {});
    const ex = instance.exports;
    const inputPtr = align(ex.__heap_base.value);
    const arenaPtr = align(inputPtr + maxBytes);
    const arenaSize = Math.max(64 * 1024 * 1024, maxBytes * 128 + 65536);
    const outputPtr = align(arenaPtr + arenaSize);
    const outputSize = Math.max(65536, maxBytes * 16 + 65536);
    const need = outputPtr + outputSize - ex.memory.buffer.byteLength;
    if (need > 0) ex.memory.grow(Math.ceil(need / 65536));
    const input = new Uint8Array(ex.memory.buffer, inputPtr, maxBytes);
    const encoder = new TextEncoder(), decoder = new TextDecoder('utf-8', { ignoreBOM: true });
    return source => {
        const { read, written } = encoder.encodeInto(source, input);
        if (read !== source.length) throw new Error('Input buffer too small');
        const length = ex.mm_to_html(inputPtr, written, arenaPtr, arenaSize, outputPtr, outputSize,
            HtmlMode.FRAGMENT | HtmlMode.COMMONMARK, ParseMode.COMMONMARK | ParseMode.NO_TABLE);
        if (length < 0) throw new Error('Mausmark parse/output buffer failure');
        return decoder.decode(new Uint8Array(ex.memory.buffer, outputPtr, length));
    };
}

if (!globalThis.Bun?.markdown?.html) throw new Error('Run with Bun supporting Bun.markdown.html');
const args = process.argv.slice(2);
if (args[0] === '--measure') {
    const [, implementation, corpus] = args;
    const inputs = loadCorpus(corpus);
    const render = await renderer(implementation, Math.max(...inputs.map(i => i.byteLength)));
    const signature = createHash('sha256');
    for (const input of inputs) {
        const output = render(input.source);
        if (output !== render(input.source)) throw new Error('Non-deterministic output');
        signature.update(JSON.stringify([input.name, output]));
    }
    let sink = 0;
    const run = n => {
        const start = performance.now();
        for (let i = 0; i < n; i++) for (const input of inputs) sink += render(input.source).length;
        return performance.now() - start;
    };
    const warmStart = performance.now();
    do { run(1); } while (performance.now() - warmStart < warmMs);
    let n = 1, elapsed;
    do { elapsed = run(n); if (elapsed < targetMs) n *= 2; } while (elapsed < targetMs);
    n = Math.max(1, Math.ceil(n * targetMs / elapsed));
    const usPerDocument = run(n) * 1000 / n / inputs.length;
    console.log(JSON.stringify({ usPerDocument, iterations: n, sink, signature: signature.digest('hex') }));
} else {
    const corpusArg = args.find(a => a.startsWith('--corpus='));
    if (args.some(a => a !== corpusArg) || (corpusArg && !['curl', 'tldr'].includes(corpusArg.slice(9))))
        throw new Error('Usage: bun benchmark/bun.mjs [--corpus=curl|tldr]');
    const corpora = corpusArg ? [corpusArg.slice(9)] : ['curl', 'tldr'];
    for (const corpus of corpora) loadCorpus(corpus); // Fail before rebuilding if setup is absent.
    process.stderr.write('Building SIMD WASM with the C HTML renderer…\n');
    invoke('./build.sh', ['wasm']);
    const implementations = ['bun-html', 'mausmark-wasm-html'];
    const specBytes = readFileSync(join(root, 'test/spec-0.31.2.json'));
    const examples = JSON.parse(specBytes);
    const correctness = {};
    for (const implementation of implementations) {
        const render = await renderer(implementation, Math.max(...examples.map(e => Buffer.byteLength(e.markdown))));
        if (render('# Hello\n') !== '<h1>Hello</h1>\n') throw new Error(`${implementation}: HTML mode smoke test failed`);
        const failures = examples.filter(e => render(e.markdown) !== e.html).map(e => ({ example: e.example, section: e.section }));
        correctness[implementation] = { exact: examples.length - failures.length, total: examples.length, failures };
    }
    const agreement = {};
    const results = [];
    for (const corpus of corpora) {
        const inputs = loadCorpus(corpus);
        const renderers = await Promise.all(implementations.map(i => renderer(i, Math.max(...inputs.map(input => input.byteLength)))));
        const mismatches = inputs.filter(input => renderers[0](input.source) !== renderers[1](input.source)).map(input => input.name);
        agreement[corpus] = { exact: inputs.length - mismatches.length, total: inputs.length, mismatches };
        const samples = Object.fromEntries(implementations.map(i => [i, []]));
        for (let repetition = 0; repetition < repetitions; repetition++) {
            const order = repetition % 2 ? [...implementations].reverse() : implementations;
            for (const implementation of order) {
                process.stderr.write(`${corpus}: ${implementation}, sample ${repetition + 1}/${repetitions}\n`);
                samples[implementation].push(JSON.parse(invoke(process.execPath,
                    [fileURLToPath(import.meta.url), '--measure', implementation, corpus])));
            }
        }
        for (const implementation of implementations) {
            const raw = samples[implementation], times = raw.map(s => s.usPerDocument);
            if (raw.some(s => s.signature !== raw[0].signature)) throw new Error('Output changed between samples');
            results.push({ corpus, implementation, documents: inputs.length,
                bytes: inputs.reduce((n, i) => n + i.byteLength, 0),
                medianUs: median(times), minUs: Math.min(...times), maxUs: Math.max(...times), samples: raw });
        }
    }
    const report = { date: new Date().toISOString(), bun: Bun.version, bunRevision: Bun.revision,
        environment: { platform: platform(), release: release(), arch: process.arch, cpu: cpus()[0]?.model },
        revision: invoke('git', ['rev-parse', 'HEAD']).trim(), dirty: invoke('git', ['status', '--short']),
        wasmSha256: hash(readFileSync(join(root, 'web/mausmark.wasm'))), specSha256: hash(specBytes),
        options, targetMs, warmMs, repetitions, pins: Object.fromEntries(corpora.map(c => [c, manifest.corpora[c]])),
        boundary: 'JS Markdown string → HTML string; WASM input encoding/copy and output decoding included; reused arena/output capacity; no npm AST snapshot',
        correctness, agreement, results };
    const lines = ['# Bun Markdown comparison', '', `Bun ${Bun.version}; ${report.environment.cpu}; ${report.environment.arch}.`, '',
        report.boundary, '', 'CommonMark extensions disabled for Bun. Not the native render-stream leaderboard.', '',
        '| Implementation | CommonMark 0.31.2 exact HTML |', '|---|---:|',
        ...implementations.map(i => `| ${i} | ${correctness[i].exact}/${correctness[i].total} |`), '',
        '| Corpus | Implementation | Documents | Median µs/doc | Min–max µs/doc |', '|---|---|---:|---:|---:|',
        ...results.map(r => `| ${r.corpus} | ${r.implementation} | ${r.documents} | ${r.medianUs.toFixed(2)} | ${r.minUs.toFixed(2)}–${r.maxUs.toFixed(2)} |`), '',
        ...corpora.map(c => `${c}: byte-identical HTML for ${agreement[c].exact}/${agreement[c].total} documents.`), '',
        'Corpus HTML hashes and failing specification example numbers are in the JSON. Different hashes mean outputs are not byte-identical.',
        'Warmup and calibration precede each sample in a fresh process; implementation order alternates. Source loading and validation are not timed.',
        'Bun owns its internal allocation policy; Mausmark reuses caller-owned buffers. This is not a memory-footprint comparison.', ''];
    const resultDir = join(root, 'benchmark/results');
    mkdirSync(resultDir, { recursive: true });
    writeFileSync(join(resultDir, 'bun.json'), JSON.stringify(report, null, 2) + '\n');
    writeFileSync(join(resultDir, 'bun.md'), lines.join('\n'));
    console.log(lines.join('\n'));
}

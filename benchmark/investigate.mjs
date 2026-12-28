// Parser investigation: independent processes per workload/dialect, shipping
// artifacts, real document boundaries. Build artifacts sequentially before use.
// --native / --stats use the corresponding bench-ast-batch build; --wasm uses
// npm's built AST artifact. Timings of component microbenchmarks are diagnostic,
// not an additive decomposition of the public API (allocation/GC differ).
import { readFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { cpus, release } from 'node:os';
import { selectWorkloads } from './workloads.mjs';

const median = xs => [...xs].sort((a, b) => a - b)[xs.length >> 1];
let sink = 0;
function measure(run, documents) {
  const batch = n => {
    const start = performance.now();
    for (let i = 0; i < n; ++i) run();
    return performance.now() - start;
  };
  let n = 1, elapsed;
  do { elapsed = batch(n); if (elapsed < 100) n *= 2; } while (elapsed < 100);
  n = Math.max(1, Math.ceil(n * 250 / elapsed));
  batch(n);
  const samples = Array.from({ length: 5 }, () => batch(n) * 1000 / n / documents);
  return { usPerDocument: median(samples), samples, iterations: n };
}

async function worker(name, dialect, phase) {
  const [{ files }] = selectWorkloads(name);
  const inputs = files.map(file => {
    const bytes = readFileSync(file);
    return { file, bytes, text: bytes.toString('utf8') };
  });
  if (phase === 'api') {
    const { createParser } = await import('../npm/dist/node.js');
    const start = performance.now();
    const parser = await createParser();
    const initializationMs = performance.now() - start;
    const first = performance.now();
    for (const input of inputs) parser.parse(input.text, dialect);
    const firstBatchMs = performance.now() - first;
    const api = measure(() => {
      for (const input of inputs) sink += parser.parse(input.text, dialect).nodeCount;
    }, inputs.length);
    return { name, dialect, initializationMs, firstBatchMs, api };
  }
  if (phase !== 'core') throw new Error('expected api or core worker phase');
  const { parserFromInstance } = await import('../npm/dist/core.js');
  const { instance } = await WebAssembly.instantiate(readFileSync('npm/dist/mausmark.wasm'), {});
  const ex = instance.exports;
  const align = n => Math.ceil(n / 16) * 16;
  let cursor = align(ex.__heap_base.value);
  for (const input of inputs) { input.ptr = cursor; cursor = align(cursor + input.bytes.length); }
  const arena = cursor, arenaSize = Math.max(...inputs.map(i => i.bytes.length)) * 128 + 65536;
  const required = arena + arenaSize;
  if (required > ex.memory.buffer.byteLength) ex.memory.grow(Math.ceil((required - ex.memory.buffer.byteLength) / 65536));
  const signature = createHash('sha256');
  let nodes = 0;
  for (const input of inputs) {
    new Uint8Array(ex.memory.buffer, input.ptr, input.bytes.length).set(input.bytes);
    const header = ex.mm_parse_dom(input.ptr, input.bytes.length, arena, arenaSize, dialect);
    if (header < 0) throw new Error(`parse failed: ${input.file}`);
    const [ptr, count] = new Int32Array(ex.memory.buffer, header, 2);
    input.nodesPtr = ptr;
    input.nodeBytes = count * 16;
    nodes += count;
    signature.update(`${input.bytes.length}:${count}:`);
    signature.update(input.bytes);
    signature.update(new Uint8Array(ex.memory.buffer, ptr, count * 16));
  }
  const core = measure(() => {
    for (const input of inputs) sink += ex.mm_parse_dom(input.ptr, input.bytes.length, arena, arenaSize, dialect);
  }, inputs.length);
  const encoder = new TextEncoder();
  const encoding = measure(() => {
    for (const input of inputs) sink += encoder.encode(input.text).length;
  }, inputs.length);
  const inputCopy = measure(() => {
    for (const input of inputs) new Uint8Array(ex.memory.buffer, input.ptr, input.bytes.length).set(input.bytes);
  }, inputs.length);
  // Only copy volume/allocation cost: earlier ASTs have been overwritten by
  // arena reuse. No document traversal or semantic claim is made here.
  const snapshotCopy = measure(() => {
    for (const input of inputs) sink += new Uint8Array(ex.memory.buffer, input.nodesPtr, input.nodeBytes).slice().length;
  }, inputs.length);
  // Separate untimed diagnostic pass through the real adapter, not the headline
  // loop: observe failed parse attempts and arena sizing without timer overhead.
  const attempts = [];
  const diagnostic = parserFromInstance({ exports: { ...ex, mm_parse_dom(...args) {
    const header = ex.mm_parse_dom(...args);
    attempts.push({ arenaSize: args[3], failed: header < 0 });
    return header;
  } } });
  for (const input of inputs) diagnostic.parse(input.text, dialect);
  return { name, dialect, documents: inputs.length, bytes: inputs.reduce((n, i) => n + i.bytes.length, 0),
    nodes, signature: signature.digest('hex'), core, encoding, inputCopy, snapshotCopy,
    adapterAttempts: attempts.length, adapterFailures: attempts.filter(a => a.failed).length,
    maxAdapterArenaBytes: Math.max(...attempts.map(a => a.arenaSize)),
    memoryBytes: ex.memory.buffer.byteLength, sink };
}

if (process.argv[2] === '--worker') {
  console.log(JSON.stringify(await worker(process.argv[3], Number(process.argv[4]), process.argv[5])));
} else {
  const mode = process.argv[2] || '--wasm';
  if (!['--wasm', '--native', '--stats', '--html', '--render-first', '--render-repeat'].includes(mode)) throw new Error('unknown investigation mode');
  const rows = [];
  for (const { name, files, args: inputs } of selectWorkloads()) for (const dialect of [0, 1]) {
    console.error(`${mode}: ${name} ${dialect ? 'CM' : 'MD'}`);
    if (mode === '--wasm') {
      const parts = ['api', 'core'].map(phase => {
        const run = spawnSync(process.execPath, [fileURLToPath(import.meta.url), '--worker', name, String(dialect), phase],
          { encoding: 'utf8', maxBuffer: 16 * 1024 * 1024 });
        if (run.error || run.status !== 0) throw new Error(run.error?.message || run.stderr);
        return JSON.parse(run.stdout);
      });
      rows.push(Object.assign({}, ...parts));
      continue;
    }
    const args = [...(dialect ? ['--cm'] : []), ...(mode === '--stats' ? ['--stats'] : ['--samples']),
      ...(mode.startsWith('--render-') || mode === '--html' ? [mode] : []), ...inputs];
    const command = resolve('mausmark_bench_ast_batch');
    const result = spawnSync(command, args, { encoding: 'utf8', maxBuffer: 16 * 1024 * 1024 });
    if (result.error || result.status !== 0) throw new Error(result.error?.message || result.stderr);
    let astHash;
    if (mode === '--native') {
      const checked = spawnSync(command, [...(dialect ? ['--cm'] : []), '--hash', ...inputs], { encoding: 'utf8' });
      if (checked.error || checked.status !== 0) throw new Error(checked.error?.message || checked.stderr);
      astHash = checked.stdout.trim();
    }
    const row = { name, dialect, output: result.stdout, astHash };
    if (mode === '--native' || mode === '--html') {
      const us = median(result.stdout.match(/(?:AST|HTML) samples \(us\/doc\):([^\n]+)/)[1].trim().split(/\s+/).map(Number));
      const bytes = Number(result.stdout.match(/\d+ docs, (\d+) bytes:/)[1]);
      row.mibPerSecond = bytes * 1e6 / (1024 * 1024 * files.length * us);
    }
    rows.push(row);
  }
  const handbook = [];
  for (const dialect of [0, 1]) {
    const parts = rows.filter(r => r.dialect === dialect && r.name.startsWith('handbook') && r.mibPerSecond);
    if (parts.length !== 3) continue;
    const mibPerSecond = 3 / parts.reduce((sum, r) => sum + 1 / r.mibPerSecond, 0);
    handbook.push({ dialect, mibPerSecond });
    console.error(`${dialect ? 'CM' : 'MD'} ${mode} MiB/s: ${parts.map(r => `${r.name} ${r.mibPerSecond.toFixed(1)}`).join(', ')}, combined ${mibPerSecond.toFixed(1)}`);
  }
  const artifacts = mode === '--wasm' ? ['npm/src/core.ts', 'npm/dist/mausmark.wasm'] : ['src/render.c', 'mausmark_bench_ast_batch'];
  const hashes = Object.fromEntries(['src/parser.c', 'src/base.h', ...artifacts].map(file =>
    [file, createHash('sha256').update(readFileSync(file)).digest('hex')]));
  const revision = spawnSync('git', ['rev-parse', 'HEAD'], { encoding: 'utf8' }).stdout.trim();
  console.log(JSON.stringify({ mode, revision, hashes, runtime: process.version, versions: process.versions,
    platform: process.platform, arch: process.arch, osRelease: release(), cpu: cpus()[0]?.model,
    ...(handbook.length ? { handbook } : {}), rows }, null, 2));
}

// test/bench_wasm.mjs - WASM benchmark harness
// Run: node test/bench_wasm.mjs [file.md] [reps]
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const path = process.argv[2] ? resolve(__dirname, '..', process.argv[2]) : resolve(__dirname, '../test/cases/mobydick.md');
const reps = parseInt(process.argv[3] || '100');
const warmup = 5;

const wasmPath = resolve(__dirname, '../web/mausmark.wasm');
const wasm = readFileSync(wasmPath);
const { instance } = await WebAssembly.instantiate(wasm, {});
const ex = instance.exports;
const mem = ex.memory;
const heapBase = ex.__heap_base.value;

const enc = new TextEncoder();
const align = n => (n + 15) & ~15;

const input = readFileSync(path, 'utf8');
const bytes = enc.encode(input);
const inLen = bytes.length;

// Layout memory: input + parse arena + flatten arena
const inPtr = align(heapBase);
const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
const pPtr = align(inPtr + inLen);
const fSize = inLen * 64 + 65536;
const fPtr = align(pPtr + pSize);
const needed = fPtr + fSize;
const have = mem.buffer.byteLength;
if (needed > have) ex.memory.grow(Math.ceil((needed - have) / 65536));

// Copy input into WASM memory
new Uint8Array(mem.buffer, inPtr, inLen).set(bytes);

// Warmup
for (let i = 0; i < warmup; i++) {
    ex.mm_parse_dom(inPtr, inLen, pPtr, pSize, fPtr, fSize);
}

// Benchmark
const start = performance.now();
for (let i = 0; i < reps; i++) {
    ex.mm_parse_dom(inPtr, inLen, pPtr, pSize, fPtr, fSize);
}
const end = performance.now();

const totalMs = end - start;
const perRunMs = totalMs / reps;
const mb = inLen / (1024 * 1024);
const mbps = mb * reps * 1000 / totalMs;

console.log(`File: ${path} (${(inLen / 1024 / 1024).toFixed(2)} MB)`);
console.log(`Reps: ${reps}, Warmup: ${warmup}`);
console.log(`Total: ${totalMs.toFixed(2)} ms`);
console.log(`Per run: ${perRunMs.toFixed(4)} ms`);
console.log(`Throughput: ${mbps.toFixed(2)} MB/s`);

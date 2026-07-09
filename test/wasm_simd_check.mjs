// Correctness + throughput check: wasm SIMD128 vs scalar wasm.
// Parses each input through both modules and asserts the flattened DOM columns
// are byte-identical (the SIMD scan must classify exactly as the scalar path),
// then reports median MB/s for each. Run: node test/wasm_simd_check.mjs
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const align = n => (n + 15) & ~15;
const enc = new TextEncoder();

async function load(p) {
    const { instance } = await WebAssembly.instantiate(readFileSync(p), {});
    return instance.exports;
}

function parse(ex, bytes) {
    const inLen = bytes.length;
    const inPtr = align(ex.__heap_base.value);
    const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
    const pPtr = align(inPtr + inLen);
    const fSize = inLen * 64 + 65536;
    const fPtr = align(pPtr + pSize);
    const need = fPtr + fSize, have = ex.memory.buffer.byteLength;
    if (need > have) ex.memory.grow(Math.ceil((need - have) / 65536));
    new Uint8Array(ex.memory.buffer, inPtr, inLen).set(bytes);
    const h = ex.mm_parse_dom(inPtr, inLen, pPtr, pSize, fPtr, fSize);
    if (h < 0) throw new Error('parse failed');
    const buf = ex.memory.buffer;
    const hdr = new Int32Array(buf, h, 10);
    const n = hdr[0];
    const col = (p, T) => Array.from(new T(buf, p, n));
    // Compare structure + per-node lengths (pointers differ by arena base, so
    // compare the resolved slice bytes, not the raw offsets).
    const i32 = p => col(p, Int32Array);
    const u8 = p => col(p, Uint8Array);
    const inBase = inPtr;
    const slice = (ptr, len) => {
        if (len <= 0) return '';
        return Buffer.from(new Uint8Array(buf, ptr, len)).toString('latin1');
    };
    const text = i32(hdr[4]), textLen = i32(hdr[5]);
    const url = i32(hdr[6]), urlLen = i32(hdr[7]);
    const title = i32(hdr[8]), titleLen = i32(hdr[9]);
    const texts = text.map((p, i) => slice(p, textLen[i]));
    const urls = url.map((p, i) => slice(p, urlLen[i]));
    const titles = title.map((p, i) => slice(p, titleLen[i]));
    return { n, type: u8(hdr[1]), skip: i32(hdr[2]), aux: i32(hdr[3]), texts, urls, titles };
}

function sig(d) {
    return JSON.stringify([d.n, d.type, d.skip, d.aux, d.texts, d.urls, d.titles]);
}

function median(xs) { xs.sort((a, b) => a - b); return xs[xs.length >> 1]; }

const scalar = await load(resolve(__dirname, '../web/mausmark-nosimd.wasm'));
const simd = await load(resolve(__dirname, '../web/mausmark-simd.wasm'));

const files = process.argv.slice(2);
if (files.length === 0) {
    files.push('test/cases/mobydick.md', 'test/cases/mobydick-hard.md');
}

let allOk = true;
for (const f of files) {
    const bytes = enc.encode(readFileSync(resolve(__dirname, '..', f), 'utf8'));
    const a = parse(scalar, bytes), b = parse(simd, bytes);
    const ok = sig(a) === sig(b);
    allOk &&= ok;
    // timing: median MB/s over reps sized to ~0.25s
    const timeit = ex => {
        for (let i = 0; i < 3; i++) parse(ex, bytes); // warmup
        const runs = [];
        for (let r = 0; r < 5; r++) {
            const reps = Math.max(1, Math.floor(20_000_000 / bytes.length));
            const t0 = performance.now();
            for (let i = 0; i < reps; i++) parse(ex, bytes);
            const dt = (performance.now() - t0) / 1000;
            runs.push(bytes.length * reps / dt / 1e6);
        }
        return median(runs);
    };
    const ms = timeit(scalar), msi = timeit(simd);
    console.log(
        `${f.padEnd(30)} n=${a.n}  DOM ${ok ? 'MATCH' : 'MISMATCH'}  ` +
        `scalar ${ms.toFixed(0)} MB/s  simd ${msi.toFixed(0)} MB/s  (${(msi / ms).toFixed(2)}x)`
    );
}
process.exit(allOk ? 0 : 1);

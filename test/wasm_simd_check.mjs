// Correctness check: wasm SIMD128 vs scalar wasm. Parses each input through both
// modules and asserts the node arrays are byte-identical -- the SIMD scan must
// classify exactly as the scalar path. Run: node test/wasm_simd_check.mjs
//
// Throughput lives in test/bench_wasm.mjs, not here: this file's `parse` copies
// and stringifies the whole node array to hash it, which dominates any timing
// taken around it, and it warmed up for only three iterations -- far short of
// V8's optimizing tier, which reads 40-70% low.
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
    const need = pPtr + pSize, have = ex.memory.buffer.byteLength;
    if (need > have) ex.memory.grow(Math.ceil((need - have) / 65536));
    new Uint8Array(ex.memory.buffer, inPtr, inLen).set(bytes);
    const h = ex.mm_parse_dom(inPtr, inLen, pPtr, pSize);
    if (h < 0) throw new Error('parse failed');
    const buf = ex.memory.buffer;
    // MmDoc header: nodes ptr, node count (i32 each on wasm32), and that is all JS
    // reads -- a link's url/title/label are child nodes, so the node array carries
    // the whole document. Reading a third or fourth field here lands on doc->base
    // and doc->len, which is what this did until the two-field cutover: it hashed
    // ~29 MB of arena bytes per call and still compared equal, because both builds
    // produced the same garbage.
    //
    // MmNode records are position-independent -- every text field is a document
    // offset, not a pointer -- so the raw bytes are directly comparable between the
    // two builds, with no arena base to normalize away. Hash them instead of
    // unpacking per column.
    const hdr = new Int32Array(buf, h, 2);
    const nodesPtr = hdr[0], n = hdr[1];
    const nodeBytes = Buffer.from(new Uint8Array(buf, nodesPtr, n * 16));
    return { n, nodeBytes: nodeBytes.toString('latin1') };
}

function sig(d) {
    return JSON.stringify([d.n, d.nodeBytes]);
}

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
    console.log(`${f.padEnd(30)} n=${a.n}  nodes ${ok ? 'MATCH' : 'MISMATCH'}`);
}
process.exit(allOk ? 0 : 1);

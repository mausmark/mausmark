// Byte-exact AST differential, including arbitrary bytes (no JS UTF-8 encoding).
// Usage: node benchmark/inline-differential.mjs baseline.wasm candidate.wasm ...
import { readFileSync } from 'node:fs';
const corpora = process.argv.includes('--corpora');
const paths = process.argv.slice(2).filter(p => p !== '--corpora');
if (paths.length < 2) throw Error('expected baseline and candidates');
const engines = [];
for (const path of paths) {
  const { instance: { exports: ex } } = await WebAssembly.instantiate(readFileSync(path), {});
  const ptr = (ex.__heap_base.value + 15) & ~15, arena = ptr + 2 * 1024 * 1024, cap = 192 * 1024 * 1024;
  ex.memory.grow(Math.max(0, Math.ceil((arena + cap - ex.memory.buffer.byteLength) / 65536)));
  engines.push({ path, ex, ptr, arena, cap });
}
let comparisons = 0;
function check(bytes, label) {
  if (bytes.length > 2 * 1024 * 1024) throw Error('input exceeds differential source reservation');
  for (const dialect of [0, 1]) {
    let expected;
    for (const e of engines) {
      new Uint8Array(e.ex.memory.buffer, e.ptr, bytes.length).set(bytes);
      const h = e.ex.mm_parse_dom(e.ptr, bytes.length, e.arena, e.cap, dialect);
      if (h < 0) throw Error(`parse failure ${label}: ${e.path}`);
      const [p, n] = new Int32Array(e.ex.memory.buffer, h, 2);
      const actual = Buffer.from(new Uint8Array(e.ex.memory.buffer, p, n * 16));
      if (!expected) expected = actual;
      else if (!actual.equals(expected)) throw Error(`AST mismatch ${label}, dialect ${dialect}: ${e.path}`);
    }
    ++comparisons;
  }
}
if (corpora) {
  const files = ['grubs.text', 'test/cases/mobydick.md', 'test/cases/mobydick-hard.md',
    ...['curl', 'tldr'].flatMap(n => readFileSync(`.benchmark-cache/corpora/${n}/files.txt`, 'utf8').trim().split(/\r?\n/))];
  for (const file of files) check(readFileSync(file), file);
} else {
  for (let p = 0; p < 128; ++p) for (let n = 0; n < 128; ++n) for (const m of [42, 95])
    check(Uint8Array.from([97,p,m,120,m,n,98]), `ASCII ${p}/${n}/${m}`);
  const neighbors = [[0], [0x80], [0xc0,0xaf], [0xed,0xa0,0x80], [0xf4,0x90,0x80,0x80], [0xe2,0x80], [0xc2,0xa0], [0xe2,0x80,0x94], [0xe4,0xb8,0xad], [11], [10]];
  for (const p of neighbors) for (const n of neighbors) for (const m of [42,95,96]) for (const len of [1,2,3,7,8,9,15,16,17,63,64,65,257])
    check(Uint8Array.from([62,32,97,...p,...Array(len).fill(m),120,...Array(len).fill(m),...n,10,62,32,m,121,m,10]), `bytes/runs/seam ${p}/${n}/${m}/${len}`);
  for (const m of ['*','_','`']) for (const size of [8190,8191,8192,8193,16383,16384,16385,65535])
    check(Buffer.from(`> ${m}${'é'.repeat(size)}${m}\n> ${m}next${m}\n`), `chunk ${m}/${size}`);
  const spec = JSON.parse(readFileSync('test/spec-0.31.2.json', 'utf8'));
  for (const c of spec) check(Buffer.from(c.markdown), `spec ${c.example}`);
}
console.log(JSON.stringify({ paths, mode: corpora ? 'corpora' : 'synthetic/spec', documentsPerDialect: comparisons / 2, dialectComparisons: comparisons, result: 'PASS' }));

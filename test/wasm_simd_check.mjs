// Correctness check: wasm SIMD128 vs scalar wasm. Parses each input through both
// modules and asserts the node arrays are byte-identical -- the SIMD scan must
// classify exactly as the scalar path. Run: node test/wasm_simd_check.mjs
//
// Throughput lives in benchmark/bench_wasm.mjs: this file's `parse` copies
// and stringifies the whole node array to hash it, which dominates any timing
// taken around it, and it warmed up for only three iterations -- far short of
// V8's optimizing tier, which reads 40-70% low.
import { existsSync, readFileSync } from 'node:fs';
import { ABI_VERSION, Dialect, NODE_SIZE } from '../web/abi.js';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const align = n => (n + 15) & ~15;
const enc = new TextEncoder();

async function load(p) {
    const { instance } = await WebAssembly.instantiate(readFileSync(p), {});
    if (instance.exports.mm_abi_version() !== ABI_VERSION) throw new Error('unsupported WASM ABI');
    return instance.exports;
}

function parse(ex, bytes, dialect, poison = false) {
    const inLen = bytes.length;
    const inPtr = align(ex.__heap_base.value);
    const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
    const pPtr = align(inPtr + inLen);
    const need = pPtr + pSize, have = ex.memory.buffer.byteLength;
    if (need > have) ex.memory.grow(Math.ceil((need - have) / 65536));
    // Scan bitmaps are tail allocations in the main three-quarter arena.
    // Nonzero reused memory catches missing initialization of a partial word.
    if (poison) new Uint8Array(ex.memory.buffer, pPtr + pSize * 3 / 4 - 4096, 4096).fill(0xff);
    new Uint8Array(ex.memory.buffer, inPtr, inLen).set(bytes);
    const h = ex.mm_parse_dom(inPtr, inLen, pPtr, pSize, dialect);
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
    const nodeBytes = Buffer.from(new Uint8Array(buf, nodesPtr, n * NODE_SIZE));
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
const inputs = files.map(f => ({ name: f, bytes: enc.encode(readFileSync(resolve(__dirname, '..', f), 'utf8')) }));
inputs.push({name: 'pipe table across chunk and bitmap boundaries', poison: true, bytes: enc.encode(
    '| value | text |\n| --: | :--- |\n| ' + '界'.repeat(22000) +
    ' | `a\\|b` |\n| [x](a\\|b) | plain | excess |\nprose\\|continues\n')});
for (const source of [
    '`{{arg}} [x](/u) *em* <b>`', '`a\\`', '`a\nb`', '`a` *b* `c`', '``a`b``',
    '`a'.padEnd(65538, 'a') + '`', '`' + '😀'.repeat(17000) + '`',
    '[a](/u`x) outside`', '![`a](/u) outside`', '<a title="`">x</a>`',
]) {
    inputs.push({ name: `whole-leaf code ${JSON.stringify(source.slice(0, 80))}`, bytes: enc.encode(source) });
}
for (const pattern of ['a', '\n', 'a \n> *b* &x; [c](d)\n', '`x`\n\t_é_\n']) {
    const bytes = enc.encode(pattern.repeat(200));
    for (let n = 0; n <= 193; ++n) {
        inputs.push({ name: `scan boundary ${JSON.stringify(pattern)}/${n}`, bytes: bytes.subarray(0, n), poison: true });
    }
}
const neighbors = ['é', '界', '٣', '—', '€', '😀', '\u{1FAE8}', '\u{1FAE9}', '\u00A0', '\u2003', '\u202F', '\u000B', '\uD800'];
for (const neighbor of neighbors) {
    for (const marker of ['*', '_']) {
        for (const source of [`a${marker}${neighbor}${marker}b`, `${neighbor}${marker}word${marker}${neighbor}`, `${marker}${neighbor}word${neighbor}${marker}`]) {
            inputs.push({ name: `Unicode ${JSON.stringify(source)}`, bytes: enc.encode(source) });
        }
    }
}
for (const invalid of [[0x80], [0xC2], [0xC0, 0xAF], [0xED, 0xA0, 0x80], [0xF4, 0x90, 0x80, 0x80], [0xF0, 0x9F, 0x98]]) {
    inputs.push({ name: `invalid UTF-8 ${invalid}`, bytes: Uint8Array.from([42, ...invalid, 42]) });
}
for (const character of ['é', '世', '😀']) {
    for (let before = 65531; before <= 65536; before++) {
        const text = 'a'.repeat(before) + character + 'tail';
        inputs.push({ name: `UTF-8 chunk seam ${character}/${before}`, bytes: enc.encode(text) });
        inputs.push({ name: `UTF-8 code seam ${character}/${before}`, bytes: enc.encode('`' + text + '`') });
    }
}
inputs.push({ name: 'repeated UTF-8 chunks', bytes: enc.encode('😀'.repeat(50000)) });
const longUrl = '/' + 'a'.repeat(65533) + '😀tail';
const longTitle = 'b'.repeat(65534) + '😀tail';
for (const source of [`[x](${longUrl} "${longTitle}")`, `![x](${longUrl} "${longTitle}")`, `[long]: ${longUrl} "${longTitle}"\n\n[x][long]`]) {
    inputs.push({ name: 'oversized link metadata', bytes: enc.encode(source) });
}
inputs.push({ name: 'malformed UTF-8 chunk seam', bytes: Uint8Array.from([...enc.encode('a'.repeat(65534)), 0xF0, 0x80, 0x80, 0x80, 42]) });
for (const source of [
    'hello {my **dudes** and} buy',
    '{a {**b**} c} {}',
    '{a \\} `}` &amp; {nested} b}',
    '{<span title="}">hello</span>}',
    '{[hello](/u/{id} "}")}',
    '[hello {my **dudes**}](/u)',
    '{[hello {**world**}](/u)}',
    '> [a\n> b](/u) {**世界**} {} tail',
]) {
    const bytes = enc.encode(source);
    for (let n = 0; n <= bytes.length; n++) {
        inputs.push({ name: `brace prefix ${JSON.stringify(source)}/${n}`, bytes: bytes.subarray(0, n) });
    }
}
for (const source of [
    '{' + 'a'.repeat(65535) + '}',
    '{' + 'a'.repeat(65536) + '}',
    '[a {x] y' + '{'.repeat(31) + 'z' + '}'.repeat(31) + '}](/u)',
    '{'.repeat(1000),
]) {
    inputs.push({ name: 'brace resource limit', bytes: enc.encode(source) });
}
const specPath = resolve(__dirname, 'spec-0.31.2.json');
if (existsSync(specPath)) {
    for (const example of JSON.parse(readFileSync(specPath, 'utf8'))) {
        inputs.push({ name: `spec #${example.example}`, bytes: enc.encode(example.markdown) });
    }
}
const extensions = [
    '[[note|*alias*]] ![[image]] $x_1$ $$y$$\n\n$$\na\n\n- b\n$$',
    '| [[target\\|alias]] | $a\\|b$ |\n| --- | --- |\n| ![[x]] | `$x$` |',
    '> $a\n> b$ and [[x]]\n\n- $$\n  x\n  $$\n',
    '\\$5 and $10, `[[a]]` [[b|$c$]] $[[d]]$ and [[unclosed\n',
    ...[15, 16, 63, 64, 65535, 65536].map(n => 'a'.repeat(n) + '$x$ [[y]]\n$$\nz\n$$'),
].map((source, i) => ({ name: `extensions ${i}`, bytes: enc.encode(source), poison: true }));
for (let dialect = 0; dialect < 16; ++dialect) {
    const cases = dialect <= Dialect.COMMONMARK ? inputs.concat(extensions) : extensions;
    let matched = 0;
    for (const { name, bytes, poison } of cases) {
        const a = parse(scalar, bytes, dialect, poison), b = parse(simd, bytes, dialect, poison);
        const ok = sig(a) === sig(b);
        allOk &&= ok;
        if (ok) matched++;
        else console.error(`${name}: dialect=${dialect} MISMATCH`);
    }
    console.log(`mode=${dialect}: ${matched}/${cases.length} scalar/SIMD ASTs match`);
}
process.exit(allOk ? 0 : 1);

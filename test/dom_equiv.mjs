// SoA-column equivalence check: walk mm_parse_dom's columns to re-emit the HTML
// string exactly as render_node would, then compare byte-for-byte to mm_to_html.
// Validates the JS-DOM wire format (column data + tree structure) without a DOM.
// Run: node test/dom_equiv.mjs
import { readFileSync } from 'node:fs';

const wasm = readFileSync(new URL('../web/mausmark-simd.wasm', import.meta.url));
const ex = (await WebAssembly.instantiate(wasm, {})).instance.exports;
const heapBase = ex.__heap_base.value;
const enc = new TextEncoder(), dec = new TextDecoder();
const align = n => (n + 15) & ~15;

const T = { DOC:0,PARAGRAPH:1,HEADER:2,BLOCKQUOTE:3,LIST:4,LIST_ITEM:5,CODE_BLOCK:6,
  HR:7,TEXT:8,EMPH:9,STRONG:10,CODE_SPAN:11,LINK:12,IMAGE:13,HTML:14,LINE_BREAK:15,SPAN:16,CUSTOM:17 };

function layout(inLen) {
  const inPtr = align(heapBase);
  const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
  const pPtr = align(inPtr + inLen);
  const fSize = inLen * 64 + 65536;
  const fPtr = align(pPtr + pSize);
  const needed = fPtr + fSize, have = ex.memory.buffer.byteLength;
  if (needed > have) ex.memory.grow(Math.ceil((needed - have) / 65536));
  return { inPtr, pPtr, pSize, fPtr, fSize };
}

function dom(md) {
  const bytes = enc.encode(md), inLen = bytes.length;
  const L = layout(inLen);
  new Uint8Array(ex.memory.buffer, L.inPtr, inLen).set(bytes);
  const h = ex.mm_parse_dom(L.inPtr, inLen, L.pPtr, L.pSize, L.fPtr, L.fSize);
  if (h < 0) return null;
  const buf = ex.memory.buffer, hdr = new Int32Array(buf, h, 10), n = hdr[0];
  const i32 = p => new Int32Array(buf, p, n);
  return { n, type: new Uint8Array(buf, hdr[1], n), skip: i32(hdr[2]), aux: i32(hdr[3]),
    text: i32(hdr[4]), textLen: i32(hdr[5]), url: i32(hdr[6]), urlLen: i32(hdr[7]),
    title: i32(hdr[8]), titleLen: i32(hdr[9]) };
}
const sl = (p, l) => l > 0 ? dec.decode(new Uint8Array(ex.memory.buffer, p, l)) : '';
const esc = (s, q) => { let r = s.replace(/&(?![#a-zA-Z0-9]+;)/g,'&amp;').replace(/&([#a-zA-Z0-9]+;)/g,'&$1')
  .replace(/</g,'&lt;').replace(/>/g,'&gt;'); return q ? r.replace(/"/g,'&quot;') : r; };
// keep_entities=0 escaping (code/raw url contexts): escape every &
const escCode = s => s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');
// Mirrors render.c href_write: percent-encode the raw UTF-8 bytes, then apply
// the normal attribute escaping to each safe run (per run, not to the joined
// string, so an entity can never be read across a %XX boundary). A JS consumer
// building real DOM nodes would skip this and assign the raw url; this file
// re-emits the HTML *string*, so it has to match.
const HREF_SAFE = new Set([...`-_.+!*'(),%#@?=;:/$&~`]);
const escHref = s => {
  let out = '', run = '';
  for (const b of enc.encode(s)) {
    const c = String.fromCharCode(b);
    if (/[a-zA-Z0-9]/.test(c) || HREF_SAFE.has(c)) { run += c; continue; }
    if (run) { out += esc(run, true); run = ''; }
    out += '%' + b.toString(16).toUpperCase().padStart(2, '0');
  }
  return run ? out + esc(run, true) : out;
};

// Re-emit HTML from columns, mirroring render_node (fragment mode).
function emit(d, i, out) {
  const t = d.type[i], kids = (p) => { for (let j = i+1; j < d.skip[i]; j = d.skip[j]) emit(d, j, p); };
  switch (t) {
    case T.DOC: { let first = 1; for (let j = i+1; j < d.skip[i]; j = d.skip[j]) { if (!first) out.push('\n\n'); first = 0; emit(d, j, out); } return; }
    case T.PARAGRAPH: out.push('<p>'); kids(out); out.push('</p>'); return;
    case T.HEADER: out.push('<h'+d.aux[i]+'>'); kids(out); out.push('</h'+d.aux[i]+'>'); return;
    case T.TEXT: out.push(esc(sl(d.text[i], d.textLen[i]), false)); return;
    case T.EMPH: out.push('<em>'); kids(out); out.push('</em>'); return;
    case T.STRONG: out.push('<strong>'); kids(out); out.push('</strong>'); return;
    case T.CODE_SPAN: out.push('<code>'+escCode(sl(d.text[i], d.textLen[i]))+'</code>'); return;
    case T.LINK: { if (d.aux[i] & 0x100) { out.push('['); kids(out); out.push(']'); const style=d.aux[i]>>9; if(style===1) out.push('['+esc(sl(d.title[i],d.titleLen[i]),false)+']'); else if(style===2) out.push('[]'); return; } out.push('<a href="'+escHref(sl(d.url[i],d.urlLen[i]))+'"');
      if (d.titleLen[i] > 0) out.push(' title="'+esc(sl(d.title[i],d.titleLen[i]),true)+'"');
      out.push('>'); kids(out); out.push('</a>'); return; }
    case T.IMAGE: { if (d.aux[i] & 0x100) { out.push('!['+esc(sl(d.text[i],d.textLen[i]),false)+']'); const style=d.aux[i]>>9; if(style===1) out.push('['+esc(sl(d.title[i],d.titleLen[i]),false)+']'); else if(style===2) out.push('[]'); return; } out.push('<img src="'+escHref(sl(d.url[i],d.urlLen[i]))+'" alt="'+esc(sl(d.text[i],d.textLen[i]),true));
      if (d.titleLen[i] > 0) out.push(' title="'+esc(sl(d.title[i],d.titleLen[i]),true));
      out.push('" />'); return; }
    case T.HR: out.push('<hr />'); return;
    case T.CODE_BLOCK: { out.push('<pre><code>'); let txt='';
      if (d.skip[i] > i+1) for (let j=i+1;j<d.skip[i];j=d.skip[j]) txt += sl(d.text[j],d.textLen[j]);
      else txt = sl(d.text[i],d.textLen[i]); out.push(escCode(txt)); out.push('</code></pre>'); return; }
    case T.BLOCKQUOTE: out.push('<blockquote>'); kids(out); out.push('</blockquote>'); return;
    case T.LIST: out.push((d.aux[i]&2)?'<ol>':'<ul>'); kids(out); out.push((d.aux[i]&2)?'</ol>':'</ul>'); return;
    case T.LIST_ITEM: { out.push('<li>');
      if (d.aux[i]&1) kids(out);
      else for (let j=i+1;j<d.skip[i];j=d.skip[j]) { if (d.type[j]===T.PARAGRAPH) { for (let k=j+1;k<d.skip[j];k=d.skip[k]) emit(d,k,out); } else emit(d,j,out); }
      out.push('</li>'); return; }
    case T.HTML: { if (d.skip[i] > i+1) for (let j=i+1;j<d.skip[i];j=d.skip[j]) out.push(sl(d.text[j],d.textLen[j])); else out.push(sl(d.text[i],d.textLen[i])); return; }
    case T.LINE_BREAK: out.push('<br />'); return;
    case T.SPAN: kids(out); return;
    case T.CUSTOM: if (d.textLen[i] > 0) out.push(sl(d.text[i],d.textLen[i])); return;
  }
}

function mmConvert(md) {
  const bytes = enc.encode(md), inLen = bytes.length;
  const inPtr = align(heapBase);
  const outCap = inLen * 8 + 65536, outPtr = align(inPtr + inLen);
  const aSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024), aPtr = align(outPtr + outCap);
  const needed = aPtr + aSize, have = ex.memory.buffer.byteLength;
  if (needed > have) ex.memory.grow(Math.ceil((needed - have) / 65536));
  new Uint8Array(ex.memory.buffer, inPtr, inLen).set(bytes);
  const n = ex.mm_to_html(inPtr, inLen, aPtr, aSize, outPtr, outCap, 1);
  return n < 0 ? null : dec.decode(new Uint8Array(ex.memory.buffer, outPtr, n));
}

let fail = 0;
for (const [name, md] of [
  ...['mobydick', 'mobydick-hard'].map(name => [name, readFileSync(new URL(`../test/cases/${name}.md`, import.meta.url), 'utf8')]),
  ['unresolved-reference', 'x [missing][nope] y'],
  ['entities', '[x](/a&amp;b "t&amp;q") &amp;'],
  ['pct-encoded-url', '[a](/föö "t") ![b](/x%20y) [c](/a$b&c) [d](/u)'],
]) {
  const want = mmConvert(md);          // reference HTML string
  const d = dom(md);                   // SoA columns (separate call, fresh layout)
  const out = []; emit(d, 0, out);
  const got = out.join('');
  if (got === want) { console.log(`${name}: PASS (${d.n} nodes)`); }
  else {
    fail++;
    let k = 0; while (k < got.length && k < want.length && got[k] === want[k]) k++;
    console.log(`${name}: FAIL at byte ${k}`);
    console.log('  want: …' + JSON.stringify(want.slice(Math.max(0,k-30), k+40)));
    console.log('  got : …' + JSON.stringify(got.slice(Math.max(0,k-30), k+40)));
  }
}
process.exit(fail ? 1 : 0);

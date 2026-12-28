// Flat-AST equivalence check: walk mm_parse_dom's node array to re-emit the HTML
// string exactly as render_node would, then compare byte-for-byte to mm_to_html.
// Validates the JS wire format (record layout + tree structure) without a DOM,
// including the work the C side no longer does for JS: reference resolution,
// "mailto:" for email autolinks, and destination unescaping.
// Run: node test/dom_equiv.mjs
import { readFileSync } from 'node:fs';
import { ABI_VERSION, Join, NODE_SIZE, NodeLayout, NodeType as T, ParseMode, ReferenceStyle as REF, TableAlignment } from '../web/abi.js';
import { referenceTable as buildReferenceTable } from '../web/refs.js';
import { normalizeReferenceLabel } from '../npm/reference-matching.js';

const referenceTable = d => buildReferenceTable(d, d.referenceMatching);

const wasm = readFileSync(new URL('../web/mausmark-simd.wasm', import.meta.url));
const ex = (await WebAssembly.instantiate(wasm, {})).instance.exports;
if (ex.mm_abi_version() !== ABI_VERSION) throw new Error('mausmark: unsupported WASM ABI version');
const heapBase = ex.__heap_base.value;
const enc = new TextEncoder(), dec = new TextDecoder();
const align = n => (n + 15) & ~15;

// A link's parts are the leading children of its LINK / IMAGE / REF_DEF node, so
// every walk that wants content children starts past them (fieldsEnd).
const isField = t => t === T.URL || t === T.TITLE || t === T.LABEL;
// Node.level on a LINK/IMAGE is its reference style (REF_* in parser.c).

function layout(inLen) {
  const inPtr = align(heapBase);
  const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024);
  const pPtr = align(inPtr + inLen);
  const needed = pPtr + pSize, have = ex.memory.buffer.byteLength;
  if (needed > have) ex.memory.grow(Math.ceil((needed - have) / 65536));
  return { inPtr, pPtr, pSize };
}

// MmDoc header: two i32 on wasm32 (nodes, node_count). There is no second array
// -- a link's url/title/label are child nodes. MmNode is a packed 16-byte record;
// read each field with a strided typed-array view rather than unpacking into
// columns.
//   0 u8 type | 1 u8 level | 2 i16 aux | 4 i32 skip | 8 u32 text_off | 12 u32 text_len
function dom(md, dialect = 0, referenceMatching = 'markdown') {
  const bytes = enc.encode(md), inLen = bytes.length;
  const L = layout(inLen);
  new Uint8Array(ex.memory.buffer, L.inPtr, inLen).set(bytes);
  const h = ex.mm_parse_dom(L.inPtr, inLen, L.pPtr, L.pSize, dialect);
  if (h < 0) return null;
  const buf = ex.memory.buffer;
  const hdr = new Int32Array(buf, h, 2);
  const nodesPtr = hdr[0], n = hdr[1];
  const b  = new Uint8Array(buf, nodesPtr, n * NODE_SIZE);
  const i16 = new Int16Array(buf, nodesPtr, n * NODE_SIZE / 2);
  const i32 = new Int32Array(buf, nodesPtr, n * NODE_SIZE / 4);
  const u32 = new Uint32Array(buf, nodesPtr, n * NODE_SIZE / 4);
  const d = {
    n, inPtr: L.inPtr, inLen, referenceMatching,
    type: i => b[i * NODE_SIZE + NodeLayout.TYPE], level: i => b[i * NODE_SIZE + NodeLayout.LEVEL],
    aux:  i => i16[i * NODE_SIZE / 2 + NodeLayout.FLAGS / 2], skip: i => i32[i * NODE_SIZE / 4 + NodeLayout.SUBTREE_END / 4],
    off: i => {
      const off = u32[i * NODE_SIZE / 4 + NodeLayout.OFFSET / 4];
      if (d.type(i) !== T.HTML_BLOCK) return off;
      const aux = d.aux(i);
      return aux < 0 ? 0 : off + aux;
    },
    len:  i => {
      const type = d.type(i);
      if (type === T.HTML_BLOCK) {
        const aux = d.aux(i);
        return aux < 0 ? 0 : u32[i * NODE_SIZE / 4 + NodeLayout.BLOCK_END / 4] - d.off(i); // off skips the indent
      }
      if (type === T.LIST) return d.aux(i) >>> 2;
      if ((type >= T.PARAGRAPH && type <= T.REF_DEF) || type === T.CUSTOM || type === T.MATH_BLOCK || type === T.TABLE || type === T.TABLE_ROW || type === T.TABLE_CELL) return 0;
      return u32[i * NODE_SIZE / 4 + NodeLayout.LENGTH / 4];
    },
  };
  d.txt = i => sl(L.inPtr + d.off(i), d.len(i));
  d.fieldText = i => {
    if (d.skip(i) === i + 1) return d.txt(i);
    let text = '';
    for (let j = i + 1; j < d.skip(i); j = d.skip(j)) {
      text += d.level(j) === Join.NL ? '\n' : d.level(j) === Join.SPACE ? ' ' : '';
      text += d.txt(j);
    }
    return text;
  };
  // One past the leading link-field children: where content children begin.
  // Mirrors render.c's link_fields_end.
  d.fieldsEnd = i => { let j = i + 1; while (j < d.skip(i) && isField(d.type(j))) j = d.skip(j); return j; };
  // A link's parts, off those children. Absent part -> '', which is what every
  // caller tests for. Mirrors render.c's node_link.
  d.link = i => {
    const r = { url: '', title: '', label: '', titlePresent: false };
    for (let j = i + 1; j < d.skip(i); j = d.skip(j)) {
      const t = d.type(j);
      if (t === T.URL) r.url = d.fieldText(j);
      else if (t === T.TITLE) { r.title = d.fieldText(j); r.titlePresent = true; }
      else if (t === T.LABEL) r.label = d.fieldText(j);
      else break;
    }
    return r;
  };
  return d;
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

// Concatenate a run of chunk children, honouring each chunk's join code (JOIN_*
// in parser.c, carried in `level` on TEXT): the byte a run renders that the
// document does not contain -- a code span's hard-wrap space, a code block's
// blank interior line.
const JOIN = ['', ' ', '\n'];
const chunks = (d, i) => {
  let t = '';
  for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) t += JOIN[d.level(j)] + d.txt(j);
  return t;
};
// Mirrors render.c's image_text in CommonMark output: TEXT chunks get the text
// rules, LITERAL_TEXT (code span, inline HTML, an escaped '&') escapes every '&'.
const imageText = (d, i, refs) => {
  let t = '', run = '', end = -1;
  const flush = () => { t += esc(run, true); run = ''; };
  for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) {
    if (d.type(j) === T.LINK || d.type(j) === T.IMAGE) {
      flush(); end = -1;
      const content = imageText(d, j, refs);
      if (resolve(d, j, refs)) t += content;
      else {
        t += (d.type(j) === T.IMAGE ? '![' : '[') + content + ']';
        if (d.level(j) === REF.FULL) t += '[' + esc(referenceLabelText(d.link(j).label), true) + ']';
        else if (d.level(j) === REF.COLLAPSED) t += '[]';
      }
      continue;
    }
    const txt = d.txt(j);
    if (d.type(j) === T.TEXT) {
      if (d.level(j) !== Join.NONE || d.off(j) !== end) flush();
      run += JOIN[d.level(j)] + txt;
      end = d.off(j) + d.len(j);
    } else {
      flush(); end = -1;
      t += JOIN[d.level(j)] + escCode(txt).replace(/"/g, '&quot;');
    }
  }
  flush();
  return t;
};

// Backslash unescaping for a link destination/title, mirroring render.c's
// destination_unescape: the flat AST stores the raw source slice.
const ESCAPEE = new Set([...`\\\`*_{}[]()#+-.!>`]);
const unescape = s => {
  let out = '';
  for (let i = 0; i < s.length; i += 1) {
    if (s[i] === '\\' && i + 1 < s.length && ESCAPEE.has(s[i + 1])) { out += s[++i]; continue; }
    out += s[i];
  }
  return out;
};
const referenceLabelText = s => s.replace(/\\([!-/:-@[-`{-~])/g, '$1');

// Resolve a LINK/IMAGE to {url, title}, or null when a reference has no
// definition (the caller then re-emits the literal source text).
function resolve(d, i, refs) {
  const style = d.level(i), l = d.link(i);
  let url = l.url, title = l.title, titlePresent = l.titlePresent;
  if (style === REF.AUTOLINK_EMAIL) return { url: 'mailto:' + url, title, titlePresent };
  // Both autolink spellings carry their own url; only a reference style needs
  // the label lookup (mirrors mm_ref_needs_lookup in parser.h).
  if (style !== REF.INLINE && style !== REF.AUTOLINK_URI) {
    const key = normalizeReferenceLabel(l.label, d.referenceMatching);
    const r = key === null ? undefined : refs.get(key);
    if (!r) return null;
    url = r.url; title = r.title; titlePresent = r.titlePresent;
  }
  return { url: unescape(url), title, titlePresent };
}

// The literal source text of an unresolved reference: the bracketed content plus
// the style-specific tail (mirrors render.c's render_ref_literal).
function refLiteral(d, i, out, emitKids, refs) {
  if (d.type(i) === T.IMAGE) out.push('![' + imageText(d, i, refs));
  else { out.push('['); emitKids(); }
  out.push(']' + ' '.repeat(d.aux(i)));
  const style = d.level(i);
  if (style === REF.FULL) out.push('[' + esc(referenceLabelText(d.link(i).label), true) + ']');
  else if (style === REF.COLLAPSED) out.push('[]');
}

// Mirrors render.c's blk_cr: a newline before a block's open tag unless one is
// already there, then that block's nesting indent. `out` is a push-list, so the
// "already there" test walks back to the last emitted character.
const lastChar = (out) => {
  for (let k = out.length - 1; k >= 0; k -= 1) if (out[k].length) return out[k][out[k].length - 1];
  return ''; // empty buffer: buf_cr's `b->len > 0` guard
};
const blkCr = (out, depth) => {
  const c = lastChar(out);
  if (c !== '' && c !== '\n') out.push('\n');
  if (depth) out.push('  '.repeat(depth));
};

const alignment = {
  [TableAlignment.DEFAULT]: '',
  [TableAlignment.LEFT]: ' align="left"',
  [TableAlignment.CENTER]: ' align="center"',
  [TableAlignment.RIGHT]: ' align="right"',
};

function emitTable(d, i, out, refs, depth) {
  const head = i + 1, columns = [];
  for (let cell = head + 1; cell < d.skip(head); cell = d.skip(cell)) {
    columns.push(alignment[d.level(cell)]);
  }
  const indent = '  '.repeat(depth);
  const line = tag => out.push(indent, tag, '\n');
  function row(index, tag) {
    if (d.type(index) !== T.TABLE_ROW) throw new Error('expected table row');
    line('<tr>');
    let cell = index + 1;
    for (const align of columns) {
      out.push(indent, `<${tag}${align}>`);
      if (cell < d.skip(index)) {
        if (d.type(cell) !== T.TABLE_CELL) throw new Error('expected table cell');
        for (let j = cell + 1; j < d.skip(cell); j = d.skip(j)) emit(d, j, out, refs, depth);
        cell = d.skip(cell);
      }
      out.push(`</${tag}>\n`);
    }
    line('</tr>');
  }
  blkCr(out, depth);
  out.push('<table>\n');
  line('<thead>');
  row(head, 'th');
  line('</thead>');
  if (d.skip(head) < d.skip(i)) {
    line('<tbody>');
    for (let j = d.skip(head); j < d.skip(i); j = d.skip(j)) row(j, 'td');
    line('</tbody>');
  }
  out.push(indent, '</table>');
}

const wikiHref = target => encodeURIComponent(target)
  .replace(/[!'()*]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase())
  .replace(/%2F/g, '/').replace(/%23/g, '#').replace(/^\/\//, '/%2F');

// Re-emit HTML from the flat AST, mirroring render_node (fragment mode).
// `depth` is the block nesting level; inline cases pass it through untouched.
function emit(d, i, out, refs, depth = 0) {
  const t = d.type(i);
  const kids = (p, dep = depth) => {
    for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) emit(d, j, p, refs, dep);
  };
  switch (t) {
    case T.DOC: { let first = 1;
      for (let j = i + 1; j < d.skip(i); j = d.skip(j)) {
        if (d.type(j) === T.REF_DEFS) continue; // non-visual
        if (!first) out.push('\n\n'); first = 0; emit(d, j, out, refs, depth);
      } return; }
    case T.PARAGRAPH: blkCr(out, depth); out.push('<p>'); kids(out); out.push('</p>'); return;
    case T.TABLE: return emitTable(d, i, out, refs, depth);
    case T.HEADING: blkCr(out, depth);
      out.push('<h'+d.level(i)+'>'); kids(out); out.push('</h'+d.level(i)+'>'); return;
    // The join is content the document does not hold: a soft line break is
    // JOIN_NL on the chunk that follows it, so the newline comes from the tree
    // rather than from a '\n' inside the slice.
    case T.TEXT: out.push(JOIN[d.level(i)] + esc(d.txt(i), false)); return;
    case T.LITERAL_TEXT: out.push(escCode(d.txt(i))); return;
    case T.EMPH: out.push('<em>'); kids(out); out.push('</em>'); return;
    case T.STRONG: out.push('<strong>'); kids(out); out.push('</strong>'); return;
    case T.CODE_SPAN: out.push('<code>'+escCode(chunks(d,i))+'</code>'); return;
    case T.LINK: {
      const r = resolve(d, i, refs);
      if (!r) { refLiteral(d, i, out, () => kids(out), refs); return; }
      out.push('<a href="'+escHref(r.url)+'"');
      if (r.titlePresent) out.push(' title="'+esc(r.title,true)+'"');
      out.push('>'); kids(out); out.push('</a>'); return; }
    case T.IMAGE: {
      const r = resolve(d, i, refs);
      if (!r) { refLiteral(d, i, out, () => kids(out), refs); return; }
      out.push('<img src="'+escHref(r.url)+'" alt="'+imageText(d,i,refs));
      if (r.titlePresent) out.push('" title="'+esc(r.title,true));
      out.push('" />'); return; }
    case T.MATH: out.push(`<span class="math ${d.level(i) ? 'display' : 'inline'}">`, escCode(chunks(d,i)), '</span>'); return;
    case T.MATH_BLOCK: blkCr(out, depth); out.push('<div class="math display">', escCode(chunks(d,i)), '</div>'); return;
    case T.WIKILINK: {
      const target = d.link(i).url;
      out.push(`<a class="wikilink${d.level(i) ? ' embed' : ''}" href="${wikiHref(target)}">`);
      if (d.fieldsEnd(i) === d.skip(i)) out.push(escCode(target)); else kids(out);
      out.push('</a>'); return; }
    case T.THEMATIC_BREAK: blkCr(out, depth); out.push('<hr />'); return;
    case T.CODE_BLOCK: { const txt = d.skip(i) > d.fieldsEnd(i) ? chunks(d,i) + '\n' : '';
      blkCr(out, depth); // open tag only: the body is verbatim
      out.push('<pre><code>'+escCode(txt)+'</code></pre>'); return; }
    case T.BLOCKQUOTE: blkCr(out, depth);
      out.push('<blockquote>\n'); // unconditional: HTML/CUSTOM children emit no blkCr
      kids(out, depth + 1); blkCr(out, depth); out.push('</blockquote>'); return;
    case T.LIST: { const ol = (d.aux(i) & 1) !== 0; // bit0 ordered, bit1 loose
      blkCr(out, depth); out.push(ol?'<ol>':'<ul>'); out.push('\n');
      kids(out, depth + 1); blkCr(out, depth); out.push(ol?'</ol>':'</ul>'); return; }
    case T.LIST_ITEM: { blkCr(out, depth); out.push('<li>');
      const loose = d.aux(i) & 2;
      let blockChild = 0; // did a child start its own line? decides </li>
      for (let j=i+1;j<d.skip(i);j=d.skip(j)) {
        const kt = d.type(j);
        if (kt===T.REF_DEFS || kt===T.REF_DEF) continue; // emits nothing
        if (!loose && kt===T.PARAGRAPH) { // tight: no <p> tags
          for (let k=j+1;k<d.skip(j);k=d.skip(k)) emit(d,k,out,refs,depth+1);
          continue;
        }
        emit(d,j,out,refs,depth+1); blockChild = 1;
      }
      if (blockChild) blkCr(out, depth);
      out.push('</li>'); return; }
    case T.HTML_INLINE: case T.HTML_BLOCK: { if (d.skip(i) > i+1) out.push(chunks(d,i));
      else out.push(JOIN[d.level(i)] + d.txt(i)); return; }
    case T.HARD_BREAK: out.push('<br />'); return;
    case T.SPAN: kids(out); return;
    case T.BRACE_SPAN: out.push('{'); kids(out); out.push('}'); return;
    case T.CUSTOM: if (d.skip(i) > i+1) out.push(chunks(d,i) + '\n'); return;
    case T.REF_DEFS: case T.REF_DEF: return; // produce no HTML
    default: throw new Error(`unhandled node type ${t} at ${i}`);
  }
}

function mmConvert(md, mode = 1, dialect = 0) {
  const bytes = enc.encode(md), inLen = bytes.length;
  const inPtr = align(heapBase);
  const outCap = inLen * 8 + 65536, outPtr = align(inPtr + inLen);
  const aSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024), aPtr = align(outPtr + outCap);
  const needed = aPtr + aSize, have = ex.memory.buffer.byteLength;
  if (needed > have) ex.memory.grow(Math.ceil((needed - have) / 65536));
  new Uint8Array(ex.memory.buffer, inPtr, inLen).set(bytes);
  const n = ex.mm_to_html(inPtr, inLen, aPtr, aSize, outPtr, outCap, mode, dialect);
  return n < 0 ? null : dec.decode(new Uint8Array(ex.memory.buffer, outPtr, n));
}

let fail = 0;
const tables = [
  ['header-only', '| a | b |\n| --- | --- |'],
  ['ragged', '| a | b | c | d |\n| :-- | :-: | --: | --- |\n| **bold** | |\n| x | y | z | w | excess |'],
  ['escaped-pipes', '| a | b |\r\n| --- | --- |\r\n| `a\\|b` | [é](x\\|y) |'],
  ['quote', '> a | b\n> --- | ---\n> x | y\n'],
  ['list', '- a | b\n  --- | ---\n  x | y\n'],
];
for (const [name, md, mode = ParseMode.MARKDOWN, expectTable] of [
  ...[ParseMode.MARKDOWN, ParseMode.COMMONMARK].flatMap(mode => [
    ...tables.map(([name, md]) => [`table-${name} mode=${mode}`, md, mode, true]),
    [`table-disabled mode=${mode}`, tables[0][1], mode | ParseMode.NO_TABLE, false],
  ]),
  ...['mobydick', 'mobydick-hard'].map(name => [name, readFileSync(new URL(`../test/cases/${name}.md`, import.meta.url), 'utf8')]),
  ...[ParseMode.WIKILINK, ParseMode.WIKILINK | ParseMode.COMMONMARK].map(mode => [`wikilinks mode=${mode}`,
    '[[Note]] ![[a b.png]] [[n|one *two* &amp;]]s [[n|]] [[//h/é?x#y%20&"|q]] [[|t]] [[javascript:x]]\n\n' +
    '[a [[b]] c](/u) ![a [[b|c]] d](/u) `[[x` y]]\n\n| [[a\\|b]] | [[c\\|]] |\n|-|-|', mode, true]),
  ...[ParseMode.MATH, ParseMode.MATH | ParseMode.COMMONMARK].map(mode => [`math mode=${mode}`,
    '$x_1 * y_2 < z$ $5 and $10 \\$ $$ a\\\\b & c $$\n\n> $a\n>  b$ $$\n> c\n> $$\n\n![p $x$](/u) [q $]$](/u)\n\n> $$\n> a < b\n>\n>   - c\n> $$\n\n- $$ x $$\n\n$$\n$$\n\n| $a\\|b$ |\n|-|', mode, true]),
  ['unresolved-reference', 'x [missing][nope] y'],
  // Duplicate label: referenceTable must pick the same definition collect_refs does
  // (the first), or the two resolution policies have drifted apart.
  ['duplicate-ref-def', '[foo]\n\n[foo]: /first\n[foo]: /second'],
  ['entities', '[x](/a&amp;b "t&amp;q") &amp;'],
  ['pct-encoded-url', '[a](/föö "t") ![b](/x%20y) [c](/a$b&c) [d](/u)'],
  // Content held by chunk children rather than one raw_text slice: the seam
  // cases are the reason for that shape, so cover them over the wire.
  ['code-span-seam', 'a `one\ntwo\nthree` b'],
  ['code-span-seam-quoted', '> a `code\n> b` end'],
  ['image-alt-seam', 'x ![alt\ntext](/u) y'],
  ['entity-seam', 'a &amp;\n&amp;amp; b'],
  ['rich-brace-span', 'hello {my **dudes** and} buy'],
  ['nested-brace-spans', '{a {**b**} c} {}'],
  ['brace-protected-content', '{a \\} `}` [x](/u/{id} "}") <span title="}">x</span>}'],
  ['brace-copy-path', '> [a\n> b](/u) {**世界**} {} tail'],
  ['brace-boundaries', '**a {b} c** {a **b} c** {a {b}'],
]) {
  const want = mmConvert(md, 1, mode);
  const d = dom(md, mode);
  if (!d || want === null) throw new Error(`${name}: parse or conversion failed`);
  if (expectTable !== undefined && want.includes('<table>') !== expectTable)
    throw new Error(`${name}: expected table=${expectTable}`);
  const out = []; emit(d, 0, out, referenceTable(d));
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

for (const [name, md, want] of [
  ['cm-entities', '&copy; &#35;', '<p>© #</p>\n'],
  ['cm-link-fields', '[x](/f&ouml; "t&ouml;")', '<p><a href="/f%C3%B6" title="tö">x</a></p>\n'],
  ['cm-reference-fold', '[SS]: /u\n\n[ẞ]', '<p><a href="/u">ẞ</a></p>\n'],
  ['cm-whitespace', 'foo  \nbar', '<p>foo<br />\nbar</p>\n'],
  ['cm-block-html', '<div>x</div>', '<div>x</div>\n'],
]) {
  const got = mmConvert(md, 3);
  if (got === want) console.log(`${name}: PASS`);
  else {
    fail++;
    console.log(`${name}: FAIL`);
    console.log('  want: ' + JSON.stringify(want));
    console.log('  got : ' + JSON.stringify(got));
  }
}
for (const [name, md, want] of [
  ['cm-escaped-entity', '\\&ouml;', '<p>&amp;ouml;</p>\n'],
  ['cm-escaped-entity-alt', '![\\&ouml;](/u)', '<p><img src="/u" alt="&amp;ouml;" /></p>\n'],
]) {
  const d = dom(md, 1);
  const out = []; emit(d, 0, out, referenceTable(d));
  const actual = mmConvert(md, 3, 1);
  const raw = [...Array(d.n).keys()].filter(i => d.type(i) === T.LITERAL_TEXT);
  const provenance = raw.length === 1 && d.txt(raw[0]) === '&';
  if (actual === want && out.join('') + '\n' === want && provenance)
    console.log(`${name}: PASS`);
  else { fail++; console.log(`${name}: FAIL`, { actual, emitted: out.join(''), raw }); }
}
{
  // A block inside a container is one HTML_BLOCK node whose children are
  // source-backed lines with the container prefix removed (not inline HTML).
  const d = dom('>   <div>\n> foo\n> </div>\n', 1);
  const ok = d && d.type(1) === T.BLOCKQUOTE && d.type(2) === T.HTML_BLOCK &&
    d.skip(2) === 6 && d.txt(3) === '  <div>' && d.level(3) === Join.NONE &&
    d.txt(4) === 'foo' && d.level(4) === Join.NL && d.txt(5) === '</div>' && d.level(5) === Join.NL;
  if (ok) console.log('cm-container-html-slices: PASS');
  else { fail++; console.log('cm-container-html-slices: FAIL'); }
}
{
  const d = dom('> [Foo\n>  bar]: /url "a\n> b"\n>\n> [Foo bar]\n', 1);
  let def = -1;
  for (let i = 0; i < d.n; i += 1) if (d.type(i) === T.REF_DEF) { def = i; break; }
  const got = def >= 0 && d.link(def);
  if (got && got.label === 'Foo\n bar' && got.url === '/url' && got.title === 'a\nb') {
    console.log('cm-chunked-ref-fields: PASS');
  } else {
    fail++;
    console.log('cm-chunked-ref-fields: FAIL', got);
  }
}
for (const [md, title, label] of [
  ['> [x](/u "a\n> b")\n', 'a\nb', ''],
  ['> [x][a\n> b]\n>\n> [a b]: /u\n', '', 'a\nb'],
]) {
  const d = dom(md, 1);
  let link = -1;
  for (let i = 0; i < d.n; i += 1) if (d.type(i) === T.LINK) { link = i; break; }
  const got = link >= 0 && d.link(link);
  if (got && got.title === title && got.label === label) console.log('cm-chunked-inline-fields: PASS');
  else { fail++; console.log('cm-chunked-inline-fields: FAIL', got); }
}
for (const dialect of [0, 1]) {
  for (const [md, want] of [
    ['![[foo]](/u)\n', '<p><img src="/u" alt="[foo]" /></p>\n'],
    ['![[foo][id] ![bar][]](/u)\n', '<p><img src="/u" alt="[foo][id] ![bar][]" /></p>\n'],
    ['![[foo][id] ![bar][]](/u)\n\n[id]: /v\n[bar]: /w\n', dialect
      ? '<p><img src="/u" alt="foo bar" /></p>\n'
      : '<p><img src="/u" alt="[foo][id] ![bar][]" /></p>\n'],
    ['[x](/u "")\n', '<p><a href="/u" title="">x</a></p>\n'],
    ['![x](/u "")\n', '<p><img src="/u" alt="x" title="" /></p>\n'],
    ['[x][id]\n\n[id]: /u ""\n[id]: /v "later"\n', '<p><a href="/u" title="">x</a></p>\n'],
    ['![x][id]\n\n[id]: /u ""\n', '<p><img src="/u" alt="x" title="" /></p>\n'],
    ['[x][id]\n\n[id]: /u\n[id]: /v ""\n', '<p><a href="/u">x</a></p>\n'],
  ]) {
    const d = dom(md, dialect), out = [];
    emit(d, 0, out, referenceTable(d));
    const native = mmConvert(md, 3, dialect);
    if (native === want && out.join('') + '\n' === want) console.log(`empty-title dialect=${dialect}: PASS`);
    else { fail++; console.log(`empty-title dialect=${dialect}: FAIL`, {native, dom: out.join(''), want}); }
  }
}
for (const dialect of [0, 1]) {
  for (const [md, want] of [
    ['[*x*][missing\\!]\n', '<p>[<em>x</em>][missing!]</p>\n'],
    // CommonMark output decodes TEXT entities; a CommonMark parse drops markup.
    ['![*x* &amp; <b>][missing\\!]\n', dialect ? '<p>![x &amp; &lt;b&gt;][missing!]</p>\n'
                                               : '<p>![*x* &amp; &lt;b&gt;][missing!]</p>\n'],
    // Only Markdown has the blank inside the reference; either way it survives.
    ['[*x*] [y] ![z]  [y] [x] []\n', '<p>[<em>x</em>] [y] ![z]  [y] [x] []</p>\n'],
    ['[x][mis\nsing]\n', '<p>[x][mis\nsing]</p>\n'],
  ]) {
    const d = dom(md, dialect), out = [];
    emit(d, 0, out, referenceTable(d));
    const native = mmConvert(md, 3, dialect);
    if (native === want && out.join('') + '\n' === want) console.log(`unresolved-reference dialect=${dialect}: PASS`);
    else { fail++; console.log(`unresolved-reference dialect=${dialect}: FAIL`, {native, dom: out.join(''), want}); }
  }
}
for (const referenceMatching of ['markdown','commonmark']) {
  for (const dialect of [0,1]) {
    for (const md of [
      '[A  B]: /first ""\n[a b]: /second\n\n[a b]\n',
      '[SS]: /u\n\n[ẞ]\n', '[Σ]: /u\n\n[ς]\n',
      '[𐐀]: /u\n\n[𐐨]\n', '[a\u00a0b]: /u\n\n[a b]\n',
      '[a&amp;b]: /u\n\n[x][a&b]\n', '[a\\!b]: /u\n\n[x][a!b]\n',
    ]) {
      const d = dom(md,dialect,referenceMatching), out = [];
      emit(d,0,out,referenceTable(d));
      const cm = referenceMatching==='commonmark';
      const native = mmConvert(md,cm ? 3 : 1,dialect);
      const rendered = out.join('') + (cm ? '\n' : '');
      if (native!==rendered) {
        fail++;
        console.log('reference-policy: FAIL',{referenceMatching,dialect,md,native,rendered});
      }
    }
  }
}
if (!fail) console.log('reference-policy cross-consumer matrix: PASS');
process.exit(fail ? 1 : 0);

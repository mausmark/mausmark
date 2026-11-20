import { ABI_VERSION, Join, ListFlags, NODE_SIZE, NodeLayout, NodeType as T, ReferenceStyle as REF } from './abi.js';
import { referenceTable } from './refs.js';
import { normalizeReferenceLabel } from '../reference-matching.js';

// Documents borrow this instance's WASM memory and expire on the next parse.
// Supplying editor elements enables the same update path used by the demo.
export async function createWebRenderer({
  wasmURL = new URL('./mausmark.wasm', import.meta.url),
  input: inEl = null, output: outEl = null, stat: statEl = null,
  matching: matchingEl = null,
} = {}) {
// The wasm module parses to a flat index AST in linear memory (mm_parse_dom):
// one packed 16-byte record per node, every text field a (offset, length) pair
// into the input buffer rather than a pointer. JS reads the records with strided
// typed-array views and builds the DOM with createElement/appendChild — no HTML
// string crosses the boundary. The AST is lossless, so this side owns reference
// resolution, "mailto:" for email autolinks, and destination unescaping.
//
// The module owns no allocator: JS lays out the input and two arenas
// (input / parse arena) above __heap_base, mirroring the "caller provides the buffer"
// design. instantiateStreaming needs an application/wasm MIME; fall back to a
// buffer instantiate so this works under any static file server.
async function load() {
  try { return (await WebAssembly.instantiateStreaming(fetch(wasmURL), {})).instance; }
  catch {
    const buf = await (await fetch(wasmURL)).arrayBuffer();
    return (await WebAssembly.instantiate(buf, {})).instance;
  }
}
const ex = (await load()).exports;
if (ex.mm_abi_version() !== ABI_VERSION) throw new Error('mausmark: unsupported WASM ABI version');
const heapBase = ex.__heap_base.value;
const enc = new TextEncoder();
const dec = new TextDecoder();
const align = n => (n + 15) & ~15;

// The ABI vocabulary is generated from the C definitions by build.sh codegen.
// A link's parts are the leading children of its LINK / IMAGE / REF_DEF node, so
// every walk that wants content children starts past them (d.fieldsEnd).
const isField = t => t === T.URL || t === T.TITLE || t === T.LABEL;

// Parse `md` and return accessors over the flat AST, or null on failure.
//
// MmDoc header: two i32 (nodes ptr, node count). There is no second array -- a
// link's url/title/label are child nodes. MmNode is a packed 16-byte record:
//   0 u8 type | 1 u8 level | 2 i16 aux | 4 i32 skip | 8 u32 text_off | 12 u16 text_len
// Offsets are relative to the input buffer, so they survive any arena move and
// need no base subtraction to become source positions.
function parse(md, referenceMatching = 'markdown', dialect = 0) {
  const bytes = enc.encode(md);
  const inLen = bytes.length;
  const inPtr = align(heapBase);
  const pSize = Math.max(inLen * 128 + 65536, 64 * 1024 * 1024); // parse arena
  const pPtr = align(inPtr + inLen);
  const needed = pPtr + pSize;
  const have = ex.memory.buffer.byteLength;
  if (needed > have) ex.memory.grow(Math.ceil((needed - have) / 65536));

  new Uint8Array(ex.memory.buffer, inPtr, inLen).set(bytes);
  const h = ex.mm_parse_dom(inPtr, inLen, pPtr, pSize, dialect);
  if (h < 0) return null;

  const buf = ex.memory.buffer;
  const hdr = new Int32Array(buf, h, 2);
  const nodesPtr = hdr[0], n = hdr[1];
  const b8  = new Uint8Array(buf, nodesPtr, n * NODE_SIZE);
  const b16 = new Int16Array(buf, nodesPtr, n * NODE_SIZE / 2);
  const b32 = new Int32Array(buf, nodesPtr, n * NODE_SIZE / 4);
  const u32 = new Uint32Array(buf, nodesPtr, n * NODE_SIZE / 4);
  const u16 = new Uint16Array(buf, nodesPtr, n * NODE_SIZE / 2);

  const d = {
    n, inPtr, inLen, referenceMatching,
    src: bytes,  // UTF-8 source bytes (JS-side copy), for line-start scans
    type: i => b8[i * NODE_SIZE + NodeLayout.TYPE],
    level: i => b8[i * NODE_SIZE + NodeLayout.LEVEL],
    aux:  i => b16[i * NODE_SIZE / 2 + NodeLayout.FLAGS / 2],
    skip: i => b32[i * NODE_SIZE / 4 + NodeLayout.SUBTREE_END / 4],
    off:  i => u32[i * NODE_SIZE / 4 + NodeLayout.OFFSET / 4],
    len:  i => u16[i * NODE_SIZE / 2 + NodeLayout.LENGTH / 2],
  };
  d.txt = i => slice(inPtr + d.off(i), d.len(i));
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
  // Raw fields plus title presence: an empty TITLE differs from no TITLE.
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
  d.refs = referenceTable(d, referenceMatching);
  return d;
}

// Backslash unescaping for a Markdown destination/title.
const ESCAPEE = new Set([...`\\\`*_{}[]()#+-.!`]);
function unescapeDest(s) {
  if (!s.includes('\\')) return s;
  let out = '';
  for (let i = 0; i < s.length; i += 1) {
    if (s[i] === '\\' && i + 1 < s.length && ESCAPEE.has(s[i + 1])) { out += s[++i]; continue; }
    out += s[i];
  }
  return out;
}
const referenceLabelText = s => semanticText(s).replace(/\\([!-/:-@[-`{-~])/g, '$1');

// Resolve to {url, title, titlePresent}, or null for an undefined reference
// (the caller then re-emits the literal source text).
function resolveLink(d, i) {
  const style = d.level(i), l = d.link(i);
  let url = l.url, title = l.title, titlePresent = l.titlePresent;
  if (style === REF.AUTOLINK_EMAIL) return { url: 'mailto:' + url, title, titlePresent };
  // Both autolink spellings carry their own url; only a reference style needs
  // the label lookup (mirrors mm_ref_needs_lookup in parser.h).
  if (style !== REF.INLINE && style !== REF.AUTOLINK_URI) {
    const key = normalizeReferenceLabel(l.label, d.referenceMatching);
    const r = key === null ? undefined : d.refs.get(key);
    if (!r) return null;
    url = r.url; title = r.title; titlePresent = r.titlePresent;
  }
  return { url: unescapeDest(url), title, titlePresent };
}

// Decode a slice column entry (ptr/len) to a string. Re-fetch the buffer view
// each call: a prior memory.grow() would have detached an older view.
function slice(ptr, len) {
  return len > 0 ? dec.decode(new Uint8Array(ex.memory.buffer, ptr, len)) : '';
}
function semanticText(s) {
  if (!s.includes('&')) return s;
  const t = document.createElement('textarea'); t.innerHTML = s;
  return t.value;
}

// Concatenate a run of chunk children, honouring each chunk's join code (JOIN_*
// in parser.c, carried in `level` on TEXT): the byte a run renders that the
// source does not contain -- a code span's hard-wrap space, a code block's
// blank interior line.
const JOIN = { [Join.NONE]: '', [Join.SPACE]: ' ', [Join.NL]: '\n' };
function chunkText(d, i) {
  let t = '';
  for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) t += JOIN[d.level(j)] + d.txt(j);
  return t;
}

// An image's alt text: its chunks under the text rules (TEXT decodes entities,
// LITERAL_TEXT does not).
function altText(d, i) {
  let t = '', run = '', end = -1;
  const flush = () => { t += semanticText(run); run = ''; };
  for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) {
    const type = d.type(j);
    if (type === T.TEXT) {
      if (d.level(j) !== Join.NONE || d.off(j) !== end) flush();
      run += JOIN[d.level(j)] + d.txt(j);
      end = d.off(j) + d.len(j);
    } else {
      flush(); end = -1;
      if (type === T.LINK || type === T.IMAGE) {
        const content = altText(d, j);
        if (resolveLink(d, j)) t += content;
        else {
          const l = d.link(j), style = d.level(j);
          t += (type === T.IMAGE ? '![' : '[') + content + ']';
          if (style === REF.FULL) t += '[' + referenceLabelText(l.label) + ']';
          else if (style === REF.COLLAPSED) t += '[]';
        }
      } else t += JOIN[d.level(j)] + d.txt(j);
    }
  }
  flush();
  return t;
}


// Void elements: an open tag never takes children.
const VOID = new Set(['area','base','br','col','embed','hr','img','input','link','meta','param','source','track','wbr']);

// Append the children of node i (preorder span (i, skip[i])) into `parent`.
// Inline raw HTML arrives as separate open/close tag nodes; the HTML string
// renderer nests them by concatenation, but a per-node <template> would emit
// an auto-closed empty element. Track lone open tags as an insertion-point
// stack so `blah<sup>[1]</sup>` nests the link inside the <sup>.
function children(d, i, parent) {
  const stack = [parent];
  for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) {
    const top = stack[stack.length - 1];
    if ((d.type(j) === T.HTML_INLINE || d.type(j) === T.HTML_BLOCK) && d.skip(j) === j + 1) {
      const raw = d.txt(j);
      let m;
      if ((m = /^<\/([a-zA-Z][a-zA-Z0-9-]*)\s*>$/.exec(raw))) {
        // Pop only a matching open; a stray close tag is dropped (as innerHTML would).
        if (stack.length > 1 && top.tagName.toLowerCase() === m[1].toLowerCase()) stack.pop();
        continue;
      }
      if ((m = /^<([a-zA-Z][a-zA-Z0-9-]*)(\s[^>]*)?>$/.exec(raw))
          && !raw.endsWith('/>') && !VOID.has(m[1].toLowerCase())) {
        const tpl = document.createElement('template');
        tpl.innerHTML = raw;
        const el = tpl.content.firstElementChild;
        if (el) {
          el.dataset.nodeIndex = j;
          top.appendChild(el);
          stack.push(el);
          continue;
        }
      }
    }
    build(d, j, top);
  }
}

const tableAlign = ['', 'left', 'center', 'right'];

function tableCellContent(d, i, parent) {
  if (d.skip(i) > i + 1) children(d, i, parent);
  else parent.appendChild(document.createTextNode(semanticText(d.txt(i))));
}

// Build node i and append it to `parent`. Mirrors render_node's element mapping.
function build(d, i, parent) {
  const t = d.type(i);
  switch (t) {
    case T.DOC:
    case T.SPAN: // inline container: no wrapper element
      children(d, i, parent);
      return;
    case T.BRACE_SPAN:
      parent.appendChild(document.createTextNode('{'));
      children(d, i, parent);
      parent.appendChild(document.createTextNode('}'));
      return;
    case T.TEXT:
      // A soft line break is JOIN_NL on the chunk that follows it, so the
      // newline comes from the tree rather than from a '\n' inside the slice.
      parent.appendChild(document.createTextNode(JOIN[d.level(i)] + semanticText(d.txt(i))));
      return;
    case T.LITERAL_TEXT:
      parent.appendChild(document.createTextNode(d.txt(i)));
      return;
    case T.CODE_SPAN: {
      // Content is the concatenation of chunk children (same shape as
      // CODE_BLOCK below); a span whose source wrapped arrives as >1 chunk.
      const code = document.createElement('code');
      code.dataset.nodeIndex = i;
      code.appendChild(document.createTextNode(chunkText(d, i)));
      parent.appendChild(code);
      return;
    }
    case T.THEMATIC_BREAK:         { const el = document.createElement('hr'); el.dataset.nodeIndex = i; parent.appendChild(el); return; }
    case T.HARD_BREAK: { const el = document.createElement('br'); el.dataset.nodeIndex = i; parent.appendChild(el); return; }
    case T.LINK: {
      const r = resolveLink(d, i);
      if (!r) { // unresolved reference: re-emit the literal source text
        parent.append('['); children(d, i, parent); parent.append(']');
        const style = d.level(i);
        if (style === REF.FULL) parent.append('[' + referenceLabelText(d.link(i).label) + ']');
        else if (style === REF.COLLAPSED) parent.append('[]');
        return;
      }
      const a = document.createElement('a');
      a.dataset.nodeIndex = i;
      a.setAttribute('href', semanticText(r.url));
      if (r.titlePresent) a.setAttribute('title', semanticText(r.title));
      children(d, i, a);
      parent.appendChild(a);
      return;
    }
    case T.IMAGE: {
      const alt = altText(d, i);
      const r = resolveLink(d, i);
      if (!r) {
        let lit = '![' + alt + ']';
        const style = d.level(i);
        if (style === REF.FULL) lit += '[' + referenceLabelText(d.link(i).label) + ']';
        else if (style === REF.COLLAPSED) lit += '[]';
        parent.append(lit);
        return;
      }
      const img = document.createElement('img');
      img.dataset.nodeIndex = i;
      img.setAttribute('src', semanticText(r.url));
      img.setAttribute('alt', alt);
      if (r.titlePresent) img.setAttribute('title', semanticText(r.title));
      parent.appendChild(img);
      return;
    }
    case T.CODE_BLOCK: {
      const pre = document.createElement('pre');
      pre.dataset.nodeIndex = i;
      const code = document.createElement('code');
      code.appendChild(document.createTextNode(d.skip(i) > i + 1 ? chunkText(d, i) : d.txt(i)));
      pre.appendChild(code);
      parent.appendChild(pre);
      return;
    }
    case T.TABLE: {
      const table = document.createElement('table');
      table.dataset.nodeIndex = i;
      const head = i + 1;
      if (head < d.skip(i)) {
        const columns = [];
        for (let c = head + 1; c < d.skip(head); c = d.skip(c)) columns.push(c);
        const section = document.createElement('thead');
        const row = document.createElement('tr');
        row.dataset.nodeIndex = head;
        for (const c of columns) {
          const cell = document.createElement('th');
          cell.dataset.nodeIndex = c;
          const align = tableAlign[d.level(c)];
          if (align) cell.setAttribute('align', align);
          tableCellContent(d, c, cell);
          row.appendChild(cell);
        }
        section.appendChild(row);
        table.appendChild(section);
        let r = d.skip(head);
        if (r < d.skip(i)) {
          const body = document.createElement('tbody');
          for (; r < d.skip(i); r = d.skip(r)) {
            const tr = document.createElement('tr');
            tr.dataset.nodeIndex = r;
            let c = r + 1;
            for (const column of columns) {
              const cell = document.createElement('td');
              const align = tableAlign[d.level(column)];
              if (align) cell.setAttribute('align', align);
              if (c < d.skip(r)) {
                cell.dataset.nodeIndex = c;
                tableCellContent(d, c, cell);
                c = d.skip(c);
              }
              tr.appendChild(cell);
            }
            body.appendChild(tr);
          }
          table.appendChild(body);
        }
      }
      parent.appendChild(table);
      return;
    }
    case T.HTML_INLINE:
    case T.HTML_BLOCK: {
      const raw = d.skip(i) > i + 1 ? chunkText(d, i) : d.txt(i);
      const tpl = document.createElement('template');
      tpl.innerHTML = raw;
      parent.append(...tpl.content.childNodes);
      return;
    }
    case T.REF_DEFS:
    case T.REF_DEF:
      return; // non-visual: definitions produce no output
    case T.CUSTOM:
      if (d.len(i) > 0) parent.appendChild(document.createTextNode(d.txt(i)));
      return;
  }
  // Container elements with a wrapping tag.
  let el;
  if (t === T.PARAGRAPH)       el = document.createElement('p');
  else if (t === T.HEADING)     el = document.createElement('h' + d.level(i));
  else if (t === T.BLOCKQUOTE) el = document.createElement('blockquote');
  // MmNode.aux packs list flags bit0 = ordered, bit1 = loose (parser.h).
  else if (t === T.LIST)       el = document.createElement((d.aux(i) & ListFlags.ORDERED) ? 'ol' : 'ul');
  else if (t === T.EMPH)       el = document.createElement('em');
  else if (t === T.STRONG)     el = document.createElement('strong');
  else if (t === T.LIST_ITEM) {
    el = document.createElement('li');
    el.dataset.nodeIndex = i;
    if (d.aux(i) & ListFlags.LOOSE) {
      children(d, i, el); // loose: render item content as-is (paragraphs kept)
    } else {
      // Tight item: a child paragraph's content renders without a <p> wrapper.
      for (let j = i + 1; j < d.skip(i); j = d.skip(j)) {
        if (d.type(j) === T.PARAGRAPH) children(d, j, el);
        else build(d, j, el);
      }
    }
    parent.appendChild(el);
    return;
  } else {
    return; // unknown type: skip
  }
  el.dataset.nodeIndex = i;
  children(d, i, el);
  parent.appendChild(el);
}

// Block-level nodes whose range is extended left to the start of their first
// line, so the line-leading marker/indent is highlighted too (header '# ',
// blockquote '> ', list bullet/number, code-block indentation) — and, for a
// paragraph, any inline delimiter that opens it (a leading '[', '*' or '`',
// which would otherwise sit before the first content byte). A mid-line delimiter
// is already covered as interior bare text inside the block's span. Inline nodes
// (emph/strong/code/link) stay content-only.
const BLOCK_PREFIX = new Set([T.PARAGRAPH, T.HEADING, T.BLOCKQUOTE, T.LIST_ITEM, T.CODE_BLOCK]);

// Per-node source byte ranges [off, off+len) into the input, plus each node's
// parent index. A node's range is its own text slice (leaf) unioned with its
// children's ranges; block nodes are then extended to their first line's start.
// Content-only otherwise, so ranges still nest. Copy-path leaves (raw_text points
// into the parse arena, not the input: multi-line code spans / links) fall outside
// [0,inLen) and get no range (-1) — they can't be highlighted. TODO: to cover
// them, track explicit source offsets in the C flatten step.
function buildRanges(d) {
  const rangeOff = new Int32Array(d.n).fill(-1);
  const rangeLen = new Int32Array(d.n).fill(-1);
  const parent   = new Int32Array(d.n).fill(-1);
  function walk(i) {
    let lo = Infinity, hi = -Infinity;
    // text_off is already a source offset, for every node: the parser resolves
    // its multi-line copy buffer back to document coordinates at emit time. The
    // old columns held raw pointers, some into the parse arena, and those leaves
    // (multi-line code spans and links) had to be dropped from the ranges --
    // which is why they could not be highlighted.
    if (d.len(i) > 0) { lo = d.off(i); hi = lo + d.len(i); }
    // Field children are skipped, so a link's range stays its text rather than
    // widening over its destination -- the same ranges as before they were nodes.
    for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) {
      parent[j] = i;
      const r = walk(j);
      if (r) { if (r[0] < lo) lo = r[0]; if (r[1] > hi) hi = r[1]; }
    }
    if (lo === Infinity) return null;
    if (BLOCK_PREFIX.has(d.type(i))) {          // extend to start of the first line
      while (lo > 0 && d.src[lo - 1] !== 10) lo--;
    }
    rangeOff[i] = lo; rangeLen[i] = hi - lo;
    return [lo, hi];
  }
  walk(0);
  return { rangeOff, rangeLen, parent };
}

// Text node for source bytes [off, off+len) (UTF-8 decoded via slice()).
function srcText(d, off, len) {
  return document.createTextNode(slice(d.inPtr + off, len));
}

// Input span for each node, indexed by node index (dense 0..n-1) for O(1) lookup
// on hover. Rebuilt per parse; stale elements are dropped with the old DOM.
let inputSpans = [];

// Emit source bytes [from,to) into `parent`, wrapping each ranged child of node i
// in a <span> (recorded in inputSpans[j]) and recursing. Nesting is well-defined
// because content-only ranges nest; bytes between/around children stay bare.
function emitChildren(d, r, i, from, to, parent) {
  let cur = from;
  for (let j = d.fieldsEnd(i); j < d.skip(i); j = d.skip(j)) {
    const off = r.rangeOff[j];
    if (off < 0 || off < cur) continue;
    const len = r.rangeLen[j];
    if (off > cur) parent.appendChild(srcText(d, cur, off - cur));
    const span = document.createElement('span');
    inputSpans[j] = span;
    emitChildren(d, r, j, off, off + len, span);
    parent.appendChild(span);
    cur = off + len;
  }
  if (to > cur) parent.appendChild(srcText(d, cur, to - cur));
}

function buildInput(d, r) {
  inputSpans = new Array(d.n);
  const frag = document.createDocumentFragment();
  emitChildren(d, r, 0, 0, d.inLen, frag); // DOC (0): no wrapper, spans [0,inLen)
  inEl.replaceChildren(frag);
}

let hlSpans = [];
function clearHighlight() {
  for (const s of hlSpans) s.classList.remove('src-hl');
  hlSpans = [];
}
// Highlight node i's source span and all its ancestors' (stop before DOC = 0).
function highlight(i, r) {
  clearHighlight();
  for (let c = i; c > 0 && c !== -1; c = r.parent[c]) {
    const s = inputSpans[c];
    if (s) { s.classList.add('src-hl'); hlSpans.push(s); }
  }
}

// Caret as a character offset within #in (UTF-16, textContent units).
function saveCaret() {
  const sel = getSelection();
  if (!sel.rangeCount) return null;
  const rg = sel.getRangeAt(0);
  if (!inEl.contains(rg.startContainer)) return null;
  const pre = rg.cloneRange();
  pre.selectNodeContents(inEl);
  pre.setEnd(rg.startContainer, rg.startOffset);
  return pre.toString().length;
}
function restoreCaret(pos) {
  if (pos == null) return;
  let off = pos, node = null, t;
  const w = document.createTreeWalker(inEl, NodeFilter.SHOW_TEXT);
  while ((t = w.nextNode())) {
    if (off <= t.length) { node = t; break; }
    off -= t.length;
  }
  const rg = document.createRange();
  if (node) rg.setStart(node, off);
  else { rg.selectNodeContents(inEl); rg.collapse(false); }
  rg.collapse(true);
  const sel = getSelection();
  sel.removeAllRanges();
  sel.addRange(rg);
}

let ranges = null;

function render() {
  const src = inEl.innerText; // block-safe read: Enter/paste land as real newlines
  const t = performance.now();
  const d = parse(src, matchingEl?.value || 'markdown');
  if (!d) { outEl.textContent = '(parse failed)'; if (statEl) statEl.textContent = ''; ranges = null; return; }
  ranges = buildRanges(d);
  const frag = document.createDocumentFragment();
  build(d, 0, frag); // node 0 is the DOC root
  outEl.replaceChildren(frag);
  const caret = saveCaret();
  buildInput(d, ranges);
  restoreCaret(caret);
  const ms = (performance.now() - t).toFixed(2);
  if (statEl) statEl.textContent = `${src.length} B · ${d.n} nodes · ${ms} ms`;
}

if (inEl && outEl) {
outEl.addEventListener('mouseover', e => {
  const el = e.target.closest && e.target.closest('[data-node-index]');
  if (el && ranges) highlight(+el.dataset.nodeIndex, ranges);
});
outEl.addEventListener('mouseout', e => {
  if (!e.relatedTarget || !outEl.contains(e.relatedTarget)) clearHighlight();
});

inEl.addEventListener('input', render);
matchingEl?.addEventListener('change', render);
}
return {parse, build, render, buildRanges};
}

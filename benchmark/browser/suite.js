import {createParser} from 'mausmark';
import {renderToDom} from '/npm/dom-example.js';
import {createWebRenderer} from '/web/renderer.js';

const sharedHTML = '<h1>Browser rendering</h1><p>Ordinary paragraphs with <em>emphasis</em>, <strong>strong text</strong>, and <code>inline code</code>.\nAnother line with a <a href="https://example.invalid/docs" title="Documentation">link</a>.</p><h2>A small list</h2><ul><li>First item</li><li>Second item with <strong>bold text</strong></li><li>Third item</li></ul><blockquote><p>A quotation with a <a href="https://example.invalid/guide" title="Guide">reference</a>.</p></blockquote><pre><code>const answer = 42;\nconsole.log(answer);\n</code></pre><hr>';

function canonicalHTML(parent) {
  const clone = parent.cloneNode(true);
  for (const el of clone.querySelectorAll('[data-node-index]')) el.removeAttribute('data-node-index');
  return clone.innerHTML;
}

// Not a cryptographic identity: the host also records SHA-256 of all inputs.
function signature(text) {
  let hash = 2166136261;
  for (let i = 0; i < text.length; i++) hash = Math.imul(hash ^ text.charCodeAt(i), 16777619);
  return (hash >>> 0).toString(16).padStart(8, '0');
}

const yieldToBrowser = () => new Promise(resolve => setTimeout(resolve, 0));

export async function run({target, workload, dialect, samples = 7, warmupMs = 300, batchMs = 30, modes}) {
  if (document.visibilityState !== 'visible') throw new Error('Benchmark tab must be visible');
  const input = document.getElementById('input');
  const output = document.getElementById('output');
  const sourceURL = workload === 'mobydick' ? '/test/cases/mobydick.md' : '/benchmark/fixtures/browser.md';
  const response = await fetch(sourceURL);
  if (!response.ok) throw new Error(`Cannot load ${sourceURL}: ${response.status}`);
  const fixture = await response.text();
  const source = workload === 'medium' ? fixture.repeat(64) : fixture;
  const bytes = new TextEncoder().encode(source).length;

  const started = performance.now();
  const parser = target === 'web' ? await createWebRenderer({input, output, stat: document.getElementById('stat')}) : await createParser();
  const initializationMs = performance.now() - started;
  const parse = () => target === 'web' ? parser.parse(source, 'markdown', dialect) : parser.parse(source, dialect);
  const draw = (doc, parent) => target === 'web' ? parser.build(doc, 0, parent) : renderToDom(doc, parent);
  const firstStart = performance.now();
  let doc = parse();
  const firstParseMs = performance.now() - firstStart;
  if (!doc) throw new Error('Parse failed');
  const nodeCount = target === 'web' ? doc.n : doc.nodeCount;

  // Shared-subset golden, not an assumption that these renderers are equivalent
  // on entities, raw HTML, reference matching, ordered starts or fenced info.
  if (workload !== 'mobydick') {
    const smallDoc = target === 'web' ? parser.parse(fixture, 'markdown', dialect) : parser.parse(fixture, dialect);
    const check = document.createElement('div');
    draw(smallDoc, check);
    if (canonicalHTML(check) !== sharedHTML) throw new Error(`${target}: shared-subset golden mismatch: ${canonicalHTML(check)}`);
  }
  doc = parse(); // Web documents expire at the next parse.
  const check = document.createElement('div');
  draw(doc, check);
  const html = canonicalHTML(check);
  const renderedNodes = check.querySelectorAll('*').length;
  check.replaceChildren();
  draw(doc, check);
  if (canonicalHTML(check) !== html) throw new Error('Repeated DOM output changed');
  check.replaceChildren();

  const available = ['parse', 'dom', 'attached', 'layout', ...(target === 'web' && dialect === 0 ? ['demo'] : [])];
  const selected = modes || available;
  const results = [];
  let sink = 0;
  for (const mode of selected) {
    if (!available.includes(mode)) continue;
    doc = parse();
    output.replaceChildren();
    input.textContent = mode === 'demo' ? source : '';
    if (mode === 'demo') {
      input.focus();
      const range = document.createRange();
      range.selectNodeContents(input);
      range.collapse(true);
      getSelection().removeAllRanges();
      getSelection().addRange(range);
    }
    const operation = () => {
      if (mode === 'parse') {
        const parsed = parse();
        if (!parsed) throw new Error('Parse failed');
        sink += target === 'web' ? parsed.n : parsed.nodeCount;
      } else if (mode === 'demo') {
        parser.render();
      } else {
        const fragment = document.createDocumentFragment();
        draw(mode === 'dom' ? doc : parse(), fragment);
        sink += fragment.childNodes.length;
        if (mode !== 'dom') {
          output.replaceChildren(fragment);
          if (mode === 'layout') sink += output.offsetHeight;
        }
      }
    };
    const batch = count => {
      const start = performance.now();
      for (let i = 0; i < count; i++) operation();
      return performance.now() - start;
    };
    const warmStart = performance.now();
    do { batch(1); } while (performance.now() - warmStart < warmupMs);
    // Calibration is outside recorded samples. Bound transient DOM volume;
    // parsing needs larger batches to get above browser timer resolution.
    const maxIterations = mode === 'parse' ? 65536 :
      2 ** Math.floor(Math.log2(Math.max(1, Math.min(4096, 8 * 1024 * 1024 / bytes))));
    let iterations = 1;
    while (iterations < maxIterations && batch(iterations) < batchMs) iterations *= 2;
    const raw = [];
    for (let i = 0; i < samples; i++) {
      await yieldToBrowser();
      if (document.visibilityState !== 'visible') throw new Error('Benchmark tab became hidden');
      const elapsedMs = batch(iterations);
      raw.push({iterations, elapsedMs, msPerDocument: elapsedMs / iterations});
    }
    const sorted = raw.map(s => s.msPerDocument).sort((a, b) => a - b);
    const middle = Math.floor(sorted.length / 2);
    const medianMs = sorted.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2;
    if (mode === 'demo' && input.textContent !== source) throw new Error('Demo update changed source text');
    if (mode !== 'parse' && mode !== 'dom' && canonicalHTML(output) !== html) {
      throw new Error(`${mode} output differs from detached rendering`);
    }
    results.push({mode, medianMs, minMs: sorted[0], maxMs: sorted.at(-1),
      mibPerSecond: bytes / (1024 * 1024) / (medianMs / 1000), raw});
  }
  return {target, workload, dialect, initializationMs, firstParseMs, nodeCount, renderedNodes,
    bytes, outputSignature: signature(html),
    userAgent: navigator.userAgent, viewport: {width: innerWidth, height: innerHeight, devicePixelRatio},
    warmupMs, batchMs, sink, results};
}

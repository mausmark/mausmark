// CommonMark spec-suite conformance harness.
//
// Pipes each example's markdown to ./mausmark on stdin and compares stdout to
// the example's expected html, in both output modes. Two verdicts per example:
//
//   exact — byte-identical. This is what the official cmark runner measures.
//   norm  — identical after stripping whitespace that hugs a tag, never inside
//           <pre>. Measures parse correctness independently of the renderer's
//           block-separation convention.
//
// norm used to read the same in both modes, because the only mode difference was
// whitespace and the normalizer strips it. That stopped being true when body-text
// " -> &quot; landed on the CM bit: &quot; is not whitespace, so the two norm
// columns now differ by those 8 examples. Both are gated independently below.
//
// norm necessarily also erases whitespace *between* two inline tags, which is
// real content ("<em>a</em> <em>b</em>"). That is inherent: the same rule that
// hides a blank line between blocks hides that space. exact is the primary
// number for this reason; norm exists to separate parse gaps from renderer
// convention when triaging.
//
// The suite is a gate, not a report: the counts below are the recorded baseline
// and the process exits non-zero if any of them regresses. Raise them when a
// conformance item lands. See cmark-todo.md for the per-item breakdown.
//
// Run: ./build.sh spec  [--failures] [--section=NAME]
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { execFile } from 'node:child_process';

const SPEC_VERSION = '0.31.2';
const SPEC_URL = `https://spec.commonmark.org/${SPEC_VERSION}/spec.json`;
const SPEC_PATH = new URL(`spec-${SPEC_VERSION}.json`, import.meta.url);
const CLI = new URL('../mausmark', import.meta.url).pathname;

// Recorded conformance floor. A count below these is a regression; raise the
// relevant values whenever a conformance improvement lands.
const BASELINE = {
  'default.exact': 1,   'default.norm': 423,
  'cm.exact':    407,   'cm.norm':      431,
};

const args = process.argv.slice(2);
const showFailures = args.includes('--failures');
const sectionFilter = args.find(a => a.startsWith('--section='))?.slice(10);

// -----------------------------------------------------------------------------
// Spec fixture: cached next to this file (gitignored), fetched on first run.
// -----------------------------------------------------------------------------
if (!existsSync(SPEC_PATH)) {
  process.stderr.write(`fetching ${SPEC_URL}\n`);
  const res = await fetch(SPEC_URL);
  if (!res.ok) {
    process.stderr.write(`spec: fetch failed (${res.status})\n`);
    process.exit(1);
  }
  writeFileSync(SPEC_PATH, Buffer.from(await res.arrayBuffer()));
}
let examples = JSON.parse(readFileSync(SPEC_PATH, 'utf8'));
if (sectionFilter) examples = examples.filter(e => e.section === sectionFilter);
if (!examples.length) {
  process.stderr.write(`spec: no examples${sectionFilter ? ` in section "${sectionFilter}"` : ''}\n`);
  process.exit(1);
}

// -----------------------------------------------------------------------------
// Normalization: strip whitespace adjacent to a tag, but never touch the inside
// of a <pre> block, where whitespace is content. Interior text whitespace is
// left alone ("a  b" stays "a  b") -- only runs hugging a '<' or '>' go, which
// is what makes the two output modes compare equal.
// -----------------------------------------------------------------------------
function norm(s) {
  const strip = t => t.replace(/>\s+/g, '>').replace(/\s+</g, '<');
  let out = '', i = 0;
  for (;;) {
    const a = s.indexOf('<pre', i);
    if (a < 0) { out += strip(s.slice(i)); break; }
    const b = s.indexOf('</pre>', a);
    out += strip(s.slice(i, a));
    if (b < 0) { out += s.slice(a); break; }   // unterminated: keep verbatim
    out += s.slice(a, b + 6);
    i = b + 6;
  }
  return out.trim();
}

// -----------------------------------------------------------------------------
// Runner: one CLI process per example per mode, a bounded number in flight.
// -----------------------------------------------------------------------------
function run(mode, markdown) {
  return new Promise(resolve => {
    const child = execFile(CLI, mode === 'cm' ? ['--cm'] : [], { encoding: 'buffer', maxBuffer: 1 << 24 },
      (err, stdout) => resolve({ out: stdout.toString(), crashed: !!(err && err.signal) }));
    child.stdin.end(markdown);
  });
}

async function pool(items, limit, fn) {
  const results = new Array(items.length);
  let next = 0;
  await Promise.all(Array.from({ length: Math.min(limit, items.length) }, async () => {
    for (let i = next++; i < items.length; i = next++) results[i] = await fn(items[i], i);
  }));
  return results;
}

if (!existsSync(CLI)) {
  process.stderr.write('spec: ./mausmark not built (run ./build.sh cli)\n');
  process.exit(1);
}

const MODES = ['default', 'cm'];
const stats = {};       // mode -> {exact, norm, crashes, failures:[]}
for (const mode of MODES) {
  const got = await pool(examples, 16, e => run(mode, e.markdown));
  const s = { exact: 0, norm: 0, crashes: 0, failures: [] };
  examples.forEach((e, i) => {
    if (got[i].crashed) s.crashes += 1;
    const exact = got[i].out === e.html;
    const normOk = exact || norm(got[i].out) === norm(e.html);
    if (exact) s.exact += 1;
    if (normOk) s.norm += 1;
    else s.failures.push(e);
  });
  stats[mode] = s;
}

// -----------------------------------------------------------------------------
// Report
// -----------------------------------------------------------------------------
const total = examples.length;
const pct = n => `${(n / total * 100).toFixed(1)}%`;
const pad = (n, w) => String(n).padStart(w);

process.stdout.write(`CommonMark ${SPEC_VERSION} — ${total} examples`);
process.stdout.write(sectionFilter ? ` in "${sectionFilter}"\n\n` : '\n\n');
process.stdout.write('    MD_HTML_FRAGMENT (default)      MD_HTML_FRAGMENT | MD_HTML_CM\n');
for (const k of ['exact', 'norm']) {
  const d = stats.default[k], c = stats.cm[k];
  process.stdout.write(`    ${k.padEnd(6)}: ${pad(d, 3)} / ${total}  (${pad(pct(d), 5)})`);
  process.stdout.write(`      ${k.padEnd(6)}: ${pad(c, 3)} / ${total}  (${pad(pct(c), 5)})\n`);
}
process.stdout.write(`    crashes: ${stats.default.crashes}`);
process.stdout.write(`                       crashes: ${stats.cm.crashes}\n\n`);

// Per-section normalized pass counts under the CM bit (the mode the remaining
// cmark-todo items target), worst first — the same ordering cmark-todo uses.
const bySection = new Map();
for (const e of examples) {
  const r = bySection.get(e.section) ?? { total: 0, fail: 0 };
  r.total += 1;
  bySection.set(e.section, r);
}
for (const e of stats.cm.failures) bySection.get(e.section).fail += 1;
const rows = [...bySection].map(([name, r]) => ({ name, ...r, pass: r.total - r.fail }))
  .sort((a, b) => (a.pass / a.total) - (b.pass / b.total));

const NAMEW = Math.max(...rows.map(r => r.name.length));
process.stdout.write(`    ${'section'.padEnd(NAMEW)} total  pass  fail   pass%\n`);
for (const r of rows) {
  process.stdout.write(`    ${r.name.padEnd(NAMEW)}${pad(r.total, 6)}${pad(r.pass, 6)}${pad(r.fail, 6)}${pad((r.pass / r.total * 100).toFixed(1) + '%', 8)}\n`);
}

if (showFailures) {
  process.stdout.write('\n    normalized failures under MD_HTML_CM, by section\n');
  const grouped = new Map();
  for (const e of stats.cm.failures) {
    if (!grouped.has(e.section)) grouped.set(e.section, []);
    grouped.get(e.section).push(e.example);
  }
  for (const [section, nums] of grouped) {
    process.stdout.write(`    ${section}\n`);
    for (let i = 0; i < nums.length; i += 18) {
      process.stdout.write(`      ${nums.slice(i, i + 18).join(' ')}\n`);
    }
  }
}

// -----------------------------------------------------------------------------
// Gate. Skipped for a filtered run, whose counts are not comparable.
// -----------------------------------------------------------------------------
if (sectionFilter) {
  process.stdout.write('\n    (filtered run: baseline gate skipped)\n');
  process.exit(0);
}

let regressed = false;
for (const [key, want] of Object.entries(BASELINE)) {
  const [mode, kind] = key.split('.');
  const got = stats[mode][kind];
  if (got < want) {
    process.stdout.write(`\n    REGRESSION ${key}: ${got} < ${want} (baseline)\n`);
    regressed = true;
  } else if (got > want) {
    process.stdout.write(`\n    improved ${key}: ${got} > ${want} — raise the baseline in test/spec.mjs\n`);
  }
}
for (const mode of MODES) {
  if (stats[mode].crashes) {
    process.stdout.write(`\n    REGRESSION ${mode}: ${stats[mode].crashes} crashes (baseline 0)\n`);
    regressed = true;
  }
}
process.exit(regressed ? 1 : 0);

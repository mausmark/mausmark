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
// norm differs between modes because MD_HTML_CM also selects CommonMark text,
// entity, link-field and reference-label serialization. Both are gated
// independently below.
//
// norm necessarily also erases whitespace *between* two inline tags, which is
// real content ("<em>a</em> <em>b</em>"). That is inherent: the same rule that
// hides a blank line between blocks hides that space. exact is the primary
// number for this reason; norm exists to separate parse gaps from renderer
// convention when triaging.
//
// The per-section table and --failures are therefore keyed on exact, with norm
// shown beside it. A `n` suffix on a failure number means it passes normalized:
// a renderer-side difference rather than a parse gap. Reporting sections by norm
// misattributes that spread to the sections that have one.
//
// The suite is a gate, not a report: the counts below are the recorded baseline
// and the process exits non-zero if any of them regresses. Raise them when a
// conformance item lands. See DEVELOPING.md for the remaining exceptions.
//
// Run: ./build.sh spec -- [--failures] [--section=NAME]
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { execFile } from 'node:child_process';

const SPEC_VERSION = '0.31.2';
const SPEC_URL = `https://spec.commonmark.org/${SPEC_VERSION}/spec.json`;
const SPEC_PATH = new URL(`spec-${SPEC_VERSION}.json`, import.meta.url);
const CLI = new URL('../mausmark', import.meta.url).pathname;

// Recorded conformance floor. A count below these is a regression; raise the
// relevant values whenever a conformance improvement lands.
// The three rows answer to different references, so they do not move together
// and only `cm` is a conformance score. `markdown` and `render` are both the
// Markdown dialect, whose reference is Markdown.pl 1.0.2b7 and whose guard is
// ./build.sh golden -- a falling count there can be the correct outcome, and
// lowering one is a deliberate act: state why.
//
// `render` and `cm` share CommonMark HTML serialization, so their gap isolates
// parse behavior. The CommonMark floor is 649/652; #523/#569/#571 remain open.
const BASELINE = {
  'markdown.exact':  1, 'markdown.norm': 411,
  'render.exact':  433, 'render.norm':   440,
  'cm.exact':      649, 'cm.norm':       649,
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
// The three combos MODES names, as CLI flags. Parse dialect and render
// convention are separate axes, so `render` is the middle one: Markdown parse,
// CommonMark HTML out.
const FLAGS = { markdown: [], render: ['--cm-render'], cm: ['--cm', '--no-table'] };

function run(mode, markdown) {
  return new Promise(resolve => {
    const child = execFile(CLI, FLAGS[mode], { encoding: 'buffer', maxBuffer: 1 << 24 },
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

// Three of the four parse x render combos. The fourth (CommonMark parse,
// Markdown render) is not gated: nothing targets it, and its numbers would answer
// to neither reference.
//
// `render` exists to keep one specific confusion impossible. It is the Markdown
// dialect with CommonMark's HTML serialization -- what `cm` meant before the
// parse dialect existed -- so a gain in `cm` that does NOT appear in `render` is
// parse work, and one that appears in both is the renderer. Without it a change
// to the output convention reads as conformance.
const MODES = ['markdown', 'render', 'cm'];
// failExact and failNorm are tracked separately: exact is the headline number, so
// a report built from norm failures misattributes the spread between them (6
// examples at the 443/449 baseline, all in HTML blocks and Code spans).
const stats = {};       // mode -> {exact, norm, crashes, failExact:[], failNorm:[]}
// Line endings: CRLF and bare CR inputs must render exactly like LF, whatever
// the conformance verdict on the LF run.
const EOLS = { crlf: '\r\n', cr: '\r' };
const eolFail = {};     // `${mode}.${eol}` -> [example numbers]
for (const mode of MODES) {
  const got = await pool(examples, 16, e => run(mode, e.markdown));
  const s = { exact: 0, norm: 0, crashes: 0, failExact: [], failNorm: [] };
  examples.forEach((e, i) => {
    if (got[i].crashed) s.crashes += 1;
    const exact = got[i].out === e.html;
    const normOk = exact || norm(got[i].out) === norm(e.html);
    if (exact) s.exact += 1; else s.failExact.push(e);
    if (normOk) s.norm += 1; else s.failNorm.push(e);
  });
  for (const [eol, sep] of Object.entries(EOLS)) {
    const alt = await pool(examples, 16, e => run(mode, e.markdown.replaceAll('\n', sep)));
    eolFail[`${mode}.${eol}`] = examples.filter((e, i) => {
      if (alt[i].crashed) s.crashes += 1;
      return alt[i].out !== got[i].out;
    }).map(e => e.example);
  }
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
const LABEL = {
  markdown: 'Markdown parse, .pl HTML',
  render:   'Markdown parse, CM HTML',
  cm:       'CommonMark parse, CM HTML',
};
process.stdout.write(`    ${'combo'.padEnd(27)}${'exact'.padStart(13)}${'norm'.padStart(13)}  crashes\n`);
for (const mode of MODES) {
  const s = stats[mode];
  process.stdout.write(`    ${LABEL[mode].padEnd(27)}`);
  process.stdout.write(`${pad(`${s.exact} (${pct(s.exact)})`, 13)}${pad(`${s.norm} (${pct(s.norm)})`, 13)}`);
  process.stdout.write(`${pad(s.crashes, 9)}\n`);
}
process.stdout.write('\n');
process.stdout.write(`    line endings differing from LF:\n`);
for (const [key, nums] of Object.entries(eolFail)) {
  process.stdout.write(`      ${key.padEnd(14)}${pad(nums.length, 4)}`);
  process.stdout.write(showFailures && nums.length ? `  ${nums.join(' ')}\n` : '\n');
}
process.stdout.write('\n');

// Per-section pass counts under the CM bit, worst exact first. Both columns
// are shown; `fail` is the exact count. Norm alone hides the renderer
// spread in exactly the sections that have one.
const bySection = new Map();
for (const e of examples) {
  const r = bySection.get(e.section) ?? { total: 0, failExact: 0, failNorm: 0 };
  r.total += 1;
  bySection.set(e.section, r);
}
for (const e of stats.cm.failExact) bySection.get(e.section).failExact += 1;
for (const e of stats.cm.failNorm) bySection.get(e.section).failNorm += 1;
const rows = [...bySection]
  .map(([name, r]) => ({ name, ...r, exact: r.total - r.failExact, norm: r.total - r.failNorm }))
  .sort((a, b) => (a.exact / a.total) - (b.exact / b.total));

const NAMEW = Math.max(...rows.map(r => r.name.length));
process.stdout.write(`    ${'section'.padEnd(NAMEW)} total exact  norm  fail  exact%\n`);
for (const r of rows) {
  process.stdout.write(`    ${r.name.padEnd(NAMEW)}${pad(r.total, 6)}${pad(r.exact, 6)}${pad(r.norm, 6)}${pad(r.failExact, 6)}${pad((r.exact / r.total * 100).toFixed(1) + '%', 8)}\n`);
}

if (showFailures) {
  // Exact failures, since that is what the work items are measured against. A
  // number marked `n` fails exact but passes normalized: a renderer-side
  // difference, not a parse gap.
  process.stdout.write('\n    exact failures under MD_HTML_CM, by section (n = passes normalized)\n');
  const normOk = new Set(examples.map(e => e.example));
  for (const e of stats.cm.failNorm) normOk.delete(e.example);
  const grouped = new Map();
  for (const e of stats.cm.failExact) {
    if (!grouped.has(e.section)) grouped.set(e.section, []);
    grouped.get(e.section).push(normOk.has(e.example) ? `${e.example}n` : String(e.example));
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
for (const [key, nums] of Object.entries(eolFail)) {
  if (nums.length) {
    process.stdout.write(`\n    REGRESSION ${key}: ${nums.length} examples differ from LF (baseline 0)\n`);
    regressed = true;
  }
}
for (const mode of MODES) {
  if (stats[mode].crashes) {
    process.stdout.write(`\n    REGRESSION ${mode}: ${stats[mode].crashes} crashes (baseline 0)\n`);
    regressed = true;
  }
}
process.exit(regressed ? 1 : 0);

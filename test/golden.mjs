// Dialect regression guard.
//
// The spec harness proves "no exactness regression", not "no dialect
// regression": shapes where mausmark agrees with Markdown.pl may fail the
// CommonMark suite already, so changing them does not lower its pass count.
// Two blind spots it has, both covered here:
//
//   1. Deliberate divergences. mausmark fails those spec examples on purpose, so
//      changing them moves a number the baseline gate is not watching.
//   2. Offsetting changes. BASELINE gates *counts*: a change that fixes three
//      examples and breaks three passes the gate silently.
//
// So this records mausmark's own output per example per mode and compares byte
// for byte. It asserts nothing about CommonMark — the recorded value is whatever
// mausmark did when the file was written. A diff is not a failure, it is a
// question: bless it with --update, or revert.
//
// Outputs are stored as truncated SHA-256 rather than verbatim HTML: the guard
// only needs to know *which* example moved (re-run the CLI to see how), and the
// spec markdown is CC BY-SA, read from the fetched fixture and never committed.
// The hand-written shapes below are the project's own and are stored in full,
// since they are the documented dialect decisions and worth reading in a diff.
//
// Run: ./build.sh golden -- [--update]
import { readFileSync, writeFileSync, existsSync } from 'node:fs';
import { execFile } from 'node:child_process';
import { createHash } from 'node:crypto';

const SPEC_VERSION = '0.31.2';
const SPEC_PATH = new URL(`spec-${SPEC_VERSION}.json`, import.meta.url);
const GOLDEN_PATH = new URL('golden-default.json', import.meta.url);
const CLI = new URL('../mausmark', import.meta.url).pathname;

// Shapes the spec suite cannot see, checked against cmark and Markdown.pl.
// Each records where mausmark sits relative to those references, so a parser
// change cannot quietly
// undo it. The `note` is why the shape is pinned, not what the output should be.
const SHAPES = [
  { name: 'quote-setext-underline',  markdown: '> Foo\n===\n',      note: 'lazy continuation; = cmark. .pl leaks the marker via _DoHeaders' },
  { name: 'quote-then-bullet',       markdown: '> a\n- b\n',        note: 'literal "- b" inside the quote; = .pl, cmark puts the ul outside' },
  { name: 'quote-then-tilde-fence',  markdown: '> a\n~~~\n',        note: 'Markdown: literal, no fences. CommonMark: the fence breaks the lazy continuation' },
  { name: 'quote-lazy-continuation', markdown: '> a\nb\n',          note: 'quote(a b); all three agree' },
  { name: 'quote-then-atx',          markdown: '> a\n# h\n',        note: 'Markdown keeps the marker inside the quote (= .pl); CommonMark starts a heading outside it' },
  { name: 'intraword-emphasis',      markdown: 'foo_bar_ baz\n',    note: 'Markdown emphasises (= .pl); CommonMark forbids intraword _' },
  { name: 'punct-flanked-span',      markdown: 'a*"foo"*\n',        note: 'Markdown has no punctuation-flanking clause (= .pl); CommonMark does' },
  { name: 'triple-emphasis-order',   markdown: '***foo***\n',       note: 'Markdown is strong-outer/em-inner (= .pl); CommonMark pairs from the inner end, so em-outer/strong-inner. Both render identically' },
  { name: 'para-swallows-atx',       markdown: 'Foo bar\n# baz\nBar foo\n', note: 'Markdown-only: a depth-0 paragraph is blank-delimited (.pl) and swallows a glued block starter. CommonMark lets it interrupt' },
  { name: 'para-swallows-hr',        markdown: 'Foo\n***\nbar\n',   note: 'same swallow loop' },
  { name: 'para-swallows-quote',     markdown: 'foo\n> bar\n',      note: 'same, for the one interrupter Markdown.pl also rejects' },
  { name: 'para-keeps-indented-code', markdown: 'foo\n    bar\n',   note: 'both dialects: indented code does NOT interrupt a paragraph, so this stays one <p> either way' },
  { name: 'tilde-fence',             markdown: '~~~\ncode\n~~~\n',  note: 'fenced code is CommonMark-only; Markdown leaves it prose' },
  { name: 'indented-fence',          markdown: ' ```\ncode\n ```\n', note: 'CommonMark allows 0-3 spaces before the opener; Markdown has no fence' },
  { name: 'fence-info-string',       markdown: '```python\nx = 1\n```\n', note: 'retained as a leading NODE_LABEL; the renderer names the class' },
  { name: 'backtick-fence-markdown',  markdown: '```\ncode\n```\n',  note: 'Markdown has no fenced code at all: the runs are an inline code span' },
  { name: 'list-marker-change',      markdown: '- a\n* b\n',        note: 'Markdown-only: any marker continues the list (.pl). CommonMark treats a changed bullet char or ordered delimiter as a new list' },
  { name: 'ordered-start-ignored',   markdown: '3. a\n4. b\n',      note: 'Markdown-only: no <ol start>, per Gruber -- "the actual numbers you use to mark the list have no effect on the HTML output". CommonMark retains it' },
  { name: 'item-indented-code',      markdown: '* a\n\n        c\n', note: 'marker whitespace normalized away, so the content-column residue is lost. cmark keeps two spaces' },
  { name: 'nested-list-third-level', markdown: '* a\n  * b\n    * c\n', note: 'third level flattens (item 3a tail); cmark nests it' },
  { name: 'custom-span',             markdown: 'a {b} c\n',         note: 'Markdown only: rich brace container with verbatim interior and parsed children. CommonMark treats braces as text' },
  { name: 'rich-brace-span',         markdown: 'hello {my **dudes** and} buy\n', note: 'Brace fallback retains delimiters and renders Markdown children' },
  { name: 'nested-brace-spans',      markdown: '{a {**b**} c} {}\n', note: 'Nested and empty containers own their inline subtrees' },
  { name: 'brace-boundaries',        markdown: '**a {b} c** {a **b} c**\n', note: 'Formatting can wrap a whole container but cannot pair across its boundary' },
  { name: 'custom-block',            markdown: '{\nraw *stuff*\n}\n', note: 'block form of the same extension; likewise Markdown only' },
  { name: 'escape-set-original',     markdown: '\\* \\_ \\# \\> \\$\n', note: 'original-Markdown escape set: \\* \\_ \\# consume the backslash, \\> \\$ keep it. CommonMark escapes all ASCII punctuation' },
  { name: 'hard-break-two-space',    markdown: 'foo  \nbar\n',      note: 'both dialects: the hard-break spelling Markdown.pl has' },
  { name: 'hard-break-backslash',    markdown: 'foo\\\nbar\n',      note: 'CommonMark-only second spelling (2026-09-16): a break under --cm, a literal backslash in the default dialect, which Markdown.pl has no such rule for' },
  { name: 'hard-break-backslash-parity', markdown: 'foo\\\\\nbar\n', note: 'an escaped backslash is not a break: the pair collapses and nothing is left at the line ending' },
  { name: 'hard-break-backslash-eof', markdown: 'foo\\\n',           note: 'a trailing backslash at the paragraph end is literal, not a break (spec 644) -- the segment-has-next test, not a byte test' },
];

const args = process.argv.slice(2);
const update = args.includes('--update');
const h = s => createHash('sha256').update(s).digest('hex').slice(0, 16);

if (!existsSync(CLI)) {
  process.stderr.write('golden: ./mausmark not built (run ./build.sh cli)\n');
  process.exit(1);
}
if (!existsSync(SPEC_PATH)) {
  process.stderr.write('golden: spec fixture missing (run ./build.sh spec once to fetch it)\n');
  process.exit(1);
}

function run(mode, markdown) {
  return new Promise(resolve => {
    const child = execFile(CLI, mode === 'cm' ? ['--cm'] : [], { encoding: 'buffer', maxBuffer: 1 << 24 },
      (err, stdout) => resolve(err && err.signal ? null : stdout.toString()));
    child.stdin.end(markdown);
  });
}

async function pool(items, limit, fn) {
  const out = new Array(items.length);
  let next = 0;
  await Promise.all(Array.from({ length: Math.min(limit, items.length) }, async () => {
    for (let i = next++; i < items.length; i = next++) out[i] = await fn(items[i]);
  }));
  return out;
}

const spec = JSON.parse(readFileSync(SPEC_PATH, 'utf8'));
const jobs = [
  ...spec.map(e => ({ key: String(e.example), markdown: e.markdown, verbatim: false })),
  ...SHAPES.map(s => ({ key: s.name, markdown: s.markdown, verbatim: true, note: s.note })),
];

const got = await pool(jobs, 16, async j => ({
  ...j,
  default: await run('default', j.markdown),
  cm: await run('cm', j.markdown),
}));

const crashed = got.filter(g => g.default === null || g.cm === null);
const record = {
  specVersion: SPEC_VERSION,
  note: 'Recorded mausmark output, not a CommonMark expectation. See test/golden.mjs.',
  examples: Object.fromEntries(got.filter(g => !g.verbatim && !crashed.includes(g))
    .map(g => [g.key, { default: h(g.default), cm: h(g.cm) }])),
  shapes: Object.fromEntries(got.filter(g => g.verbatim && !crashed.includes(g))
    .map(g => [g.key, { note: g.note, markdown: g.markdown, default: g.default, cm: g.cm }])),
};

if (crashed.length) {
  for (const c of crashed) process.stderr.write(`golden: CRASH on ${c.key}\n`);
  process.exit(1);
}

if (update || !existsSync(GOLDEN_PATH)) {
  writeFileSync(GOLDEN_PATH, JSON.stringify(record, null, 2) + '\n');
  const n = Object.keys(record.examples).length + Object.keys(record.shapes).length;
  process.stdout.write(`golden: recorded ${n} entries (${Object.keys(record.shapes).length} verbatim shapes)\n`);
  if (!update) process.stdout.write('golden: no prior record existed — commit this as the baseline\n');
  process.exit(0);
}

// -----------------------------------------------------------------------------
// Compare. Every drift is reported, then the process fails: a moved dialect is
// a decision, so it has to be blessed with --update rather than tolerated.
// -----------------------------------------------------------------------------
const prev = JSON.parse(readFileSync(GOLDEN_PATH, 'utf8'));
if (prev.specVersion !== SPEC_VERSION) {
  process.stderr.write(`golden: record is for spec ${prev.specVersion}, running ${SPEC_VERSION}\n`);
  process.exit(1);
}

const drift = [];
for (const [key, cur] of Object.entries(record.examples)) {
  const old = prev.examples?.[key];
  if (!old) { drift.push(`example ${key}: not in record`); continue; }
  for (const mode of ['default', 'cm']) {
    if (old[mode] !== cur[mode]) drift.push(`example ${key} (${mode}): ${old[mode]} -> ${cur[mode]}`);
  }
}
for (const [key, cur] of Object.entries(record.shapes)) {
  const old = prev.shapes?.[key];
  if (!old) { drift.push(`shape ${key}: not in record`); continue; }
  for (const mode of ['default', 'cm']) {
    if (old[mode] !== cur[mode]) {
      drift.push(`shape ${key} (${mode}): ${JSON.stringify(old[mode])} -> ${JSON.stringify(cur[mode])}\n      why pinned: ${old.note}`);
    }
  }
}
const gone = [
  ...Object.keys(prev.examples ?? {}).filter(k => !record.examples[k]).map(k => `example ${k}`),
  ...Object.keys(prev.shapes ?? {}).filter(k => !record.shapes[k]).map(k => `shape ${k}`),
];

const counted = Object.keys(record.examples).length + Object.keys(record.shapes).length;
if (!drift.length && !gone.length) {
  process.stdout.write(`golden: ${counted} entries unchanged\n`);
  process.exit(0);
}
process.stdout.write(`golden: ${drift.length + gone.length} of ${counted} entries moved\n\n`);
for (const d of drift) process.stdout.write(`    ${d}\n`);
for (const g of gone) process.stdout.write(`    ${g}: dropped from this run\n`);
process.stdout.write('\n    Reproduce one:  printf \'…\' | ./mausmark [--cm]\n');
process.stdout.write('    Bless the move: ./build.sh golden -- --update\n');
process.exit(1);

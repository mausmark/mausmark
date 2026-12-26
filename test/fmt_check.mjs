// Canonical-format gate.
//
// Runs ./mausmark_fmt_check (test/fmt_check.c) over every input it can find:
// re-parsed, the formatted output must mean the same (mm_ast_dump) and
// formatted again it must come back byte for byte, or it exits 1 with the
// first difference on stderr. So a failure here is an input the formatter has
// no correct spelling for yet.
//
// Inputs:
//   - every CommonMark spec example, read as Markdown (the fixture ./build.sh
//     spec fetches) -- adversarial shapes the corpora rarely have;
//   - test/cases/*.md;
//   - the spec examples, WIKILINKS and MATH below, with that syntax on;
//   - the pinned corpora in .benchmark-cache/corpora/*/files.txt, when
//     ./benchmark/bench.sh setup has fetched them;
//   - the Pro Git bulk file, which ./benchmark/bench.sh setup --with-progit
//     generates without a files.txt;
//   - any file or directory given as an argument (a directory contributes its
//     .md files).
//
// Run: ./build.sh fmt-check -- [file|dir ...]
import { readFileSync, readdirSync, existsSync, statSync } from 'node:fs';
import { execFile } from 'node:child_process';
import { join } from 'node:path';
import { ParseMode } from '../web/abi.js';

const SPEC_PATH = new URL('spec-0.31.2.json', import.meta.url);
const CHECK = new URL('../mausmark_fmt_check', import.meta.url).pathname;
const ROOT = new URL('..', import.meta.url).pathname;

if (!existsSync(CHECK)) {
  process.stderr.write('fmt-check: ./mausmark_fmt_check not built (run ./build.sh fmt-check)\n');
  process.exit(1);
}
if (!existsSync(SPEC_PATH)) {
  process.stderr.write('fmt-check: spec fixture missing (run ./build.sh spec once to fetch it)\n');
  process.exit(1);
}

const mdFiles = dir => readdirSync(dir).filter(f => f.endsWith('.md')).sort().map(f => join(dir, f));

const groups = [];
const spec = JSON.parse(readFileSync(SPEC_PATH, 'utf8'));
groups.push({ name: 'spec examples', jobs: spec.map(e => ({ key: `#${e.example}`, markdown: e.markdown })) });
groups.push({ name: 'test/cases', jobs: mdFiles(join(ROOT, 'test/cases')).map(p => ({ key: p, path: p })) });
const WIKILINKS = [
  '[[Note]] ![[a b.png|one *two*]]s [[n|]] [[|x]] [[]] [[ ]]',
  '\\[[a]] \\![[a]] !\\[[a]] ![\\[a]] !![[a]] \\[[[a]] [[[a]]]',
  '[a [[b]] c](/u) ![a [[b|*q*]] c](/u) [x][[a]] [x] [[a]] [[a]][x] [[a]](/u)\n\n[x]: /x\n[a]: /a',
  '`[[a` b]] [[a ` b]] `x` [[a <b]] *c* d> *one [[two* three]] {a [[b}]] c} {[[q]]}',
  '| [[a\\|b]] | [[c|d]] | [[\\|e]] | [[g\\|]] | ![[a\\|b\\|*c*]] |\n|-|-|-|-|-|-|',
  '[[foo]]: bar\n\n> x [[a|b\n> c]] [[d]]\n\n1.[[a]] 1\\. [[b]]\n\n# [[a]] #\n\n- [[a]]\n- [[- b]]',
  `${'word '.repeat(12)}[[a long target|with a long display text]] ${'word '.repeat(12)}[[x]]: y`,
];
groups.push({ name: 'wikilinks', jobs: [...WIKILINKS, ...spec.map(e => e.markdown)]
  .map((markdown, i) => ({ key: i < WIKILINKS.length ? `wikilinks[${i}]` : `#${spec[i - WIKILINKS.length].example}`,
    markdown, mode: ParseMode.WIKILINK })) });
const MATH = [
  '$x_1 * y$ $$ a $$ $$x$$5 $5 and $10 $a$5 $ a$ \\$x$ \\$$x$ $$$$ $$$x$$$ $a$$b$ $$a$$$b$',
  '> $a\n> b$ $$c\n> % d\n> e$$ $f\n> g\n\n- $\n  x\n  $ $5\n- $$y$$',
  '$a `b$ c` `d $e` f$ $<b$ *q* c> *a $b* c$ [a $]$ b](/u$v) ![$x$](/u) {a $}$ b} [$x$]\n\n[$x$]: /u',
  '| $a\\|b$ | $c|d$ |\n|-|-|\n\n# $x$ $5 #\n\n$5. a\n\n1. $x$',
  `${'word '.repeat(13)}$a + b + c$ $5 $6 ${'word '.repeat(12)}$$- a\n+ b$$ x`,
  '$$\n\na\n- b\n\n===\n    c\n$$\ntext\n$$\nd\n$$\ntext $$e\nf$$\n$$x$$\n\n$$ x $$\n\n$$a\nb$$\n\n$$\n$$\n\n$$\nunclosed\n\n$ $$x$$ y',
  '> $$\n> a\n>\n>   b\n> $$\n> c\n\n> $$\nlazy\n$$\n\n- $$\n  a\n\n      b\n  $$\n- c\n  $$\n  d\n  $$\n- $$\nlazy\n$$\n\n1. $$x$$\n\n   $$y$$',
  `${'word '.repeat(13)}$$\na\n$$\n\n$$x$$ ${'w'.repeat(80)}\n\n${'word '.repeat(13)}$$a\nb$$ ${'w'.repeat(80)}`,
];
groups.push({ name: 'math', jobs: [...MATH, ...spec.map(e => e.markdown)]
  .map((markdown, i) => ({ key: i < MATH.length ? `math[${i}]` : `#${spec[i - MATH.length].example}`,
    markdown, mode: ParseMode.MATH })) });
const corpora = join(ROOT, '.benchmark-cache/corpora');
if (existsSync(corpora)) {
  for (const c of readdirSync(corpora).sort()) {
    const list = join(corpora, c, 'files.txt');
    if (!existsSync(list)) continue;
    const paths = readFileSync(list, 'utf8').split('\n').filter(Boolean);
    groups.push({ name: `corpus ${c}`, jobs: paths.map(p => ({ key: p, path: p })) });
  }
  const progit = join(corpora, 'progit/bulk.md');
  if (existsSync(progit)) groups.push({ name: 'corpus progit', jobs: [{ key: progit, path: progit }] });
}
for (const arg of process.argv.slice(2)) {
  const paths = statSync(arg).isDirectory() ? mdFiles(arg) : [arg];
  groups.push({ name: arg, jobs: paths.map(p => ({ key: p, path: p })) });
}

function run(job) {
  return new Promise(resolve => {
    const child = execFile(CHECK, [String(job.mode ?? ParseMode.MARKDOWN)], { encoding: 'buffer', maxBuffer: 1 << 26 },
      (err, _stdout, stderr) => resolve(err ? { crashed: !!err.signal, stderr: stderr.toString() } : null));
    child.stdin.end(job.path ? readFileSync(job.path) : job.markdown);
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

let failed = 0, total = 0;
for (const g of groups) {
  const res = await pool(g.jobs, 16, run);
  const bad = g.jobs.map((j, i) => ({ j, r: res[i] })).filter(x => x.r);
  total += g.jobs.length;
  failed += bad.length;
  process.stdout.write(`  ${g.name.padEnd(40)} ${String(g.jobs.length - bad.length).padStart(6)} / ${g.jobs.length}\n`);
  for (const { j, r } of bad) {
    process.stdout.write(`    ${r.crashed ? 'CRASH' : 'FAIL '} ${j.key}\n`);
    for (const line of r.stderr.split('\n').slice(0, 6)) if (line) process.stdout.write(`        ${line}\n`);
  }
}
process.stdout.write(`fmt-check: ${total - failed} / ${total} pass\n`);
process.exit(failed ? 1 : 0);

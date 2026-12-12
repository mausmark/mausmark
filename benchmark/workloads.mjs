import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';

const fixtures = new Map([
  ['mobydick', 'test/cases/mobydick.md'],
  ['mobydick-hard', 'test/cases/mobydick-hard.md'],
  ['grubs', 'grubs.text'],
]);
const corpora = ['curl', 'tldr'];

export function selectWorkloads(selection = process.env.PERF_WORKLOADS ?? 'mobydick,mobydick-hard') {
  const selected = new Set();
  for (const token of selection.split(',')) {
    const key = token.trim();
    // The paired drivers historically used fixture paths as names.
    const name = [...fixtures].find(([, file]) => file === key)?.[0] ?? key;
    if (!fixtures.has(name) && !corpora.includes(name))
      throw new Error(`Unknown PERF_WORKLOADS entry "${key}"; choose from ${[...fixtures.keys(), ...corpora].join(', ')}`);
    selected.add(name);
  }
  return [...selected].map(name => {
    const file = fixtures.get(name);
    if (file) {
      if (!existsSync(file)) throw new Error(`${name}: missing ${file}${name === 'grubs' ? ' (local article, not distributed)' : ''}`);
      return { name, files: [file], args: [file] };
    }
    const cache = process.env.MAUSMARK_BENCH_CACHE || '.benchmark-cache';
    const list = join(cache, 'corpora', name, 'files.txt');
    if (!existsSync(list)) throw new Error(`${name}: missing ${list}; run ./benchmark/bench.sh setup`);
    const files = readFileSync(list, 'utf8').split(/\r?\n/).filter(Boolean);
    const manifest = JSON.parse(readFileSync(new URL('./manifest.json', import.meta.url), 'utf8'));
    const expected = manifest.corpora[name].fileCount;
    if (files.length !== expected || new Set(files).size !== expected)
      throw new Error(`${name}: expected ${expected} distinct files in ${list}; run ./benchmark/bench.sh setup`);
    return { name, files, args: [`--list=${list}`] };
  });
}

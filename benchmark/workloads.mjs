import { existsSync, readFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { join } from 'node:path';

const fixtures = new Map([
  ['mobydick', 'test/cases/mobydick.md'],
  ['mobydick-hard', 'test/cases/mobydick-hard.md'],
  ['grubs', 'grubs.text'],
]);
// Include document boundaries: changing the split changes the workload.
const handbook = new Map([
  ['handbook', '512960dbd39bcf575b34acf3b47f5880aa5d916584a616a47c86f290fe9bb519'],
  ['handbook-chapters', '1b6c76d47daf49edf293d705897c4fbf3362c4cd5747f58b9ab0aa90e5a83b7a'],
  ['handbook-snippets', '8717e1222be32c3c18ddcfc2d8a1d2113b0c7f1f99972b42d4ce6778e7b76122'],
]);
const corpora = ['curl', 'tldr', ...handbook.keys()];

export function selectWorkloads(selection = process.env.PERF_WORKLOADS ?? 'mobydick,mobydick-hard') {
  const selected = new Set();
  for (const token of selection.split(',')) {
    const key = token.trim();
    if (key === 'handbook-all') {
      for (const name of handbook.keys()) selected.add(name);
      continue;
    }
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
    if (handbook.has(name)) {
      const files = existsSync(list) ? readFileSync(list, 'utf8').trimEnd().split(/\r?\n/) : [];
      const hash = createHash('sha256');
      for (const file of files) hash.update(readFileSync(file)).update('\0');
      if (hash.digest('hex') !== handbook.get(name))
        throw new Error(`Missing or stale ${name}: run node benchmark/handbook.mjs`);
      return { name, files, args: [`--list=${list}`] };
    }
    if (!existsSync(list)) throw new Error(`${name}: missing ${list}; run ./benchmark/bench.sh setup`);
    const files = readFileSync(list, 'utf8').split(/\r?\n/).filter(Boolean);
    const manifest = JSON.parse(readFileSync(new URL('./manifest.json', import.meta.url), 'utf8'));
    const expected = manifest.corpora[name].fileCount;
    if (files.length !== expected || new Set(files).size !== expected)
      throw new Error(`${name}: expected ${expected} distinct files in ${list}; run ./benchmark/bench.sh setup`);
    return { name, files, args: [`--list=${list}`] };
  });
}

// Paired core-only comparison using the existing calibrated WASM worker.
// Usage: node (or bun) benchmark/compare-wasm.mjs baseline.wasm candidate.wasm
import { readFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
const binaries = process.argv.slice(2);
if (binaries.length !== 2) throw new Error('expected baseline.wasm candidate.wasm');
const workloads = [
  ...['grubs.text', 'test/cases/mobydick.md', 'test/cases/mobydick-hard.md'].map(file => ({ name: file, files: [file] })),
  ...['curl', 'tldr'].map(name => ({ name, files: readFileSync(`.benchmark-cache/corpora/${name}/files.txt`, 'utf8').trim().split(/\r?\n/) })),
].filter(w => !process.env.PERF_WORKLOADS || process.env.PERF_WORKLOADS.split(',').includes(w.name));
if (!workloads.length) throw new Error('no selected workloads');
const passes = Number(process.env.PERF_PASSES || 3);
if (!Number.isInteger(passes) || passes < 1) throw new Error('invalid PERF_PASSES');
const results = [];
for (let pass = 0; pass < passes; ++pass) {
  const row = { pass, measurements: [[], []] };
  for (const variant of pass % 2 ? [1, 0] : [0, 1]) for (const dialect of pass % 2 ? ['cm', 'md'] : ['md', 'cm']) {
    console.error(`pass ${pass + 1}: ${variant ? 'candidate' : 'baseline'} ${dialect}`);
    const run = spawnSync(process.execPath, ['benchmark/wasm-build.mjs', '--measure', binaries[variant], dialect],
      { input: JSON.stringify(workloads), encoding: 'utf8', maxBuffer: 16 * 1024 * 1024 });
    if (run.error || run.status !== 0) throw new Error(run.error?.message || run.stderr);
    row.measurements[variant].push({ dialect, workloads: JSON.parse(run.stdout) });
  }
  for (const dialect of ['md', 'cm']) {
    const a = row.measurements[0].find(m => m.dialect === dialect).workloads;
    const b = row.measurements[1].find(m => m.dialect === dialect).workloads;
    for (let i = 0; i < a.length; ++i) if (a[i].signature !== b[i].signature) throw new Error(`AST mismatch: ${a[i].name}`);
  }
  results.push(row);
}
console.log(JSON.stringify({ runtime: process.version, versions: process.versions, executable: process.execPath,
  warmMs: Number(process.env.WASM_BENCH_WARM_MS || 300),
  binaries: binaries.map(path => ({ path, sha256: createHash('sha256').update(readFileSync(path)).digest('hex') })), results }, null, 2));

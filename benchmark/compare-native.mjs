// Paired AST-only comparison. Both binaries must be non-instrumented builds.
import { readFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { resolve } from 'node:path';
const binaries = process.argv.slice(2).map(p => resolve(p));
if (binaries.length !== 2) throw new Error('expected baseline candidate');
const workloads = [
  ...['grubs.text', 'test/cases/mobydick.md', 'test/cases/mobydick-hard.md'].map(file => ({ name: file, args: [file] })),
  ...['curl', 'tldr'].map(name => ({ name, args: [`--list=.benchmark-cache/corpora/${name}/files.txt`] })),
].filter(w => !process.env.PERF_WORKLOADS || process.env.PERF_WORKLOADS.split(',').includes(w.name));
if (!workloads.length) throw new Error('no selected workloads');
const passes = Number(process.env.PERF_PASSES || 3);
if (!Number.isInteger(passes) || passes < 1) throw new Error('invalid PERF_PASSES');
function invoke(binary, args) {
  const run = spawnSync(binary, args, { encoding: 'utf8' });
  if (run.error || run.status !== 0) throw new Error(run.error?.message || run.stderr);
  return run.stdout;
}
const rows = [];
for (const workload of workloads) for (const dialect of [0, 1]) {
  const args = [...(dialect ? ['--cm'] : []), ...workload.args];
  const hashes = binaries.map(binary => invoke(binary, ['--hash', ...args]).trim());
  if (hashes[0] !== hashes[1]) throw new Error(`AST mismatch: ${workload.name}`);
  rows.push({ name: workload.name, dialect, astHash: hashes[0], args, measurements: [] });
}
for (let pass = 0; pass < passes; ++pass) {
  const rotated = [...rows.slice(pass % rows.length), ...rows.slice(0, pass % rows.length)];
  for (const row of rotated) {
    console.error(`pass ${pass + 1}: ${row.name} ${row.dialect ? 'CM' : 'MD'}`);
    const outputs = [];
    for (const variant of pass % 2 ? [1, 0] : [0, 1]) outputs[variant] = invoke(binaries[variant], ['--samples', ...row.args]);
    const samples = outputs.map(output => output.match(/AST samples \(us\/doc\):([^\n]+)/)[1].trim().split(/\s+/).map(Number));
    const medians = samples.map(xs => [...xs].sort((a, b) => a - b)[xs.length >> 1]);
    row.measurements.push({ pass, outputs, samples, medians, throughputChangePercent: (medians[0] / medians[1] - 1) * 100 });
  }
}
console.log(JSON.stringify({ binaries: binaries.map(path => ({ path,
  sha256: createHash('sha256').update(readFileSync(path)).digest('hex') })), rows }, null, 2));

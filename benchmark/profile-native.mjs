// macOS sampling of realistic parse batches. Pass a --profile bench-ast-batch
// binary. Sampling results are diagnostic, never throughput measurements.
import { mkdirSync } from 'node:fs';
import { spawn, spawnSync } from 'node:child_process';
import { resolve, join } from 'node:path';
if (process.platform !== 'darwin') throw new Error('this driver uses macOS sample');
const [binary, output] = process.argv.slice(2);
if (!binary || !output) throw new Error('expected binary output-directory');
mkdirSync(output, { recursive: true });
const workloads = [
  ['grubs', ['grubs.text'], '2000000'],
  ['mobydick', ['test/cases/mobydick.md'], '200000'],
  ['mobydick-hard', ['test/cases/mobydick-hard.md'], '200000'],
  ...['curl', 'tldr'].map(name => [name, [`--list=.benchmark-cache/corpora/${name}/files.txt`], '20000']),
];
for (const [name, args, batches] of workloads) {
  console.error(`sampling ${name} Markdown`);
  const child = spawn(resolve(binary), args, { env: { ...process.env, MAUSMARK_PROF_BATCH: batches }, stdio: 'ignore' });
  const exited = new Promise((accept, reject) => { child.on('exit', accept); child.on('error', reject); });
  try {
    const sample = spawnSync('sample', [String(child.pid), '5', '1', '-mayDie', '-fullPaths', '-file', join(resolve(output), `${name}.txt`)],
      { encoding: 'utf8', maxBuffer: 16 * 1024 * 1024 });
    if (sample.error || sample.status !== 0) throw new Error(sample.error?.message || sample.stderr);
  } finally {
    child.kill('SIGTERM');
    await exited;
  }
}

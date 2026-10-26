// Fresh shipping-core measurements and optional macOS samples. Sequential only.
// First create artifacts with inline-experiments.py baseline.
import { readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { spawnSync, spawn } from 'node:child_process';
import { resolve, join } from 'node:path';
import { createHash } from 'node:crypto';
import { cpus, release } from 'node:os';
const [directory, mode = 'timing'] = process.argv.slice(2);
if (!directory || !['timing', 'sample'].includes(mode)) throw Error('expected artifact-directory [timing|sample]');
const dir = resolve(directory);
mkdirSync(dir, { recursive: true });
const workloads = [
  ...['grubs.text', 'test/cases/mobydick.md', 'test/cases/mobydick-hard.md'].map(file => ({ name: file, files: [file], args: [file] })),
  ...['curl', 'tldr'].map(name => ({ name, files: readFileSync(`.benchmark-cache/corpora/${name}/files.txt`, 'utf8').trim().split(/\r?\n/), args: [`--list=.benchmark-cache/corpora/${name}/files.txt`] })),
];
function run(exe, args, options = {}) {
  const p = spawnSync(exe, args, { encoding: 'utf8', maxBuffer: 32 * 1024 * 1024, ...options });
  if (p.error || p.status !== 0) throw Error(p.error?.message || p.stderr || p.stdout);
  return p.stdout;
}
if (mode === 'sample') {
  if (process.platform !== 'darwin') throw Error('macOS sample required');
  for (const w of workloads) for (const cm of [false, true]) {
    console.error(`sample ${w.name} ${cm ? 'CM' : 'MD'}`);
    const child = spawn(join(dir, 'profile'), [...(cm ? ['--cm'] : []), ...w.args], { env: { ...process.env, MAUSMARK_PROF_BATCH: '2000000' }, stdio: 'ignore' });
    const ended = new Promise((yes, no) => { child.on('exit', yes); child.on('error', no); });
    try { run('sample', [String(child.pid), '5', '1', '-mayDie', '-fullPaths', '-file', join(dir, `sample-${w.name.replaceAll('/', '-')}-${cm ? 'cm' : 'md'}.txt`)]); }
    finally { child.kill('SIGTERM'); await ended; }
  }
} else {
  const native = [], wasm = [];
  for (const w of workloads) for (const cm of [false, true]) {
    console.error(`native baseline ${w.name} ${cm ? 'CM' : 'MD'}`);
    const args = [...(cm ? ['--cm'] : []), ...w.args];
    native.push({ name: w.name, dialect: cm ? 'cm' : 'md', hash: run(join(dir, 'native'), ['--hash', ...args]).trim(), output: run(join(dir, 'native'), ['--samples', ...args]) });
  }
  for (const engine of ['node', 'bun']) for (const dialect of ['md', 'cm']) {
    console.error(`${engine} WASM baseline ${dialect}, warmup 2000 ms`);
    wasm.push({ engine, version: run(engine, ['--version']).trim(), dialect, workloads: JSON.parse(run(engine, ['benchmark/wasm-build.mjs', '--measure', join(dir, 'core.wasm'), dialect], { input: JSON.stringify(workloads), env: { ...process.env, WASM_BENCH_WARM_MS: '2000' } })) });
  }
  const hashes = Object.fromEntries(['src/parser.c', 'src/base.h', join(dir, 'native'), join(dir, 'core.wasm')].map(p => [p, createHash('sha256').update(readFileSync(p)).digest('hex')]));
  writeFileSync(join(dir, 'baseline.json'), JSON.stringify({ revision: run('git', ['rev-parse', 'HEAD']).trim(), cpu: cpus()[0]?.model, os: release(), hashes, warmMs: 2000, native, wasm }, null, 2) + '\n');
}

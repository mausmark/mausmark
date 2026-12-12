// Build a held-out native PGO experiment, without changing shipping flags.
// Requires the optional cached Pro Git English manifest. Timing is separate:
// node benchmark/compare-native.mjs <printed baseline> <printed candidate>
import { existsSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { resolve, join } from 'node:path';
import { createHash } from 'node:crypto';
const dir = resolve('.benchmark-cache/profiles/investigation-pgo');
const trainingList = '.benchmark-cache/corpora/progit/english-files.txt';
if (!existsSync(trainingList)) throw new Error('cache optional Pro Git first: ./benchmark/bench.sh setup --with-progit');
mkdirSync(dir, { recursive: true });
const cc = process.env.CC || 'clang';
function invoke(command, args, env = process.env) {
  const run = spawnSync(command, args, { env, encoding: 'utf8', maxBuffer: 32 * 1024 * 1024 });
  if (run.error || run.status !== 0) throw new Error(run.error?.message || run.stderr);
  return run;
}
const profdata = process.env.LLVM_PROFDATA || (process.platform === 'darwin'
  ? invoke('xcrun', ['--find', 'llvm-profdata']).stdout.trim() : 'llvm-profdata');
const common = ['-O2', '-Wall', '-Wextra', '-Wpedantic', '-Wshadow', '-Wconversion', '-Werror', '-Isrc', '-ffreestanding'];
const commands = [];
function build(name, flags) {
  const args = [...common, ...flags, 'benchmark/bench_ast_batch.c', '-o', join(dir, name)];
  commands.push([cc, ...args]);
  const run = invoke(cc, args);
  writeFileSync(join(dir, `${name}-remarks.txt`), run.stderr);
}
build('baseline', ['-Rpass=inline']);
build('training', ['-fprofile-instr-generate']);
const trainingArgs = ['--hash', `--list=${trainingList}`, 'README.md', 'DEVELOPING.md'];
const raw = [];
for (const dialect of ['md', 'cm']) {
  const path = join(dir, `${dialect}.profraw`);
  raw.push(path);
  invoke(join(dir, 'training'), [...(dialect === 'cm' ? ['--cm'] : []), ...trainingArgs],
    { ...process.env, LLVM_PROFILE_FILE: path });
}
const profile = join(dir, 'held-out.profdata');
invoke(profdata, ['merge', '-o', profile, ...raw]);
build('candidate', [`-fprofile-instr-use=${profile}`, '-Rpass=inline']);
const trainingFiles = [...readFileSync(trainingList, 'utf8').trim().split(/\r?\n/), 'README.md', 'DEVELOPING.md'];
const hash = path => createHash('sha256').update(readFileSync(path)).digest('hex');
writeFileSync(join(dir, 'metadata.json'), JSON.stringify({ commands,
  trainingArgs, trainingDialects: ['md', 'cm'],
  compiler: invoke(cc, ['--version']).stdout, profdata: invoke(profdata, ['--version']).stdout,
  training: Object.fromEntries(trainingFiles.map(path => [path, hash(path)])),
  sources: Object.fromEntries(['src/parser.c', 'src/base.h', 'benchmark/bench_ast_batch.c'].map(path => [path, hash(path)])),
}, null, 2));
console.log(JSON.stringify({ baseline: join(dir, 'baseline'), candidate: join(dir, 'candidate'), metadata: join(dir, 'metadata.json') }));

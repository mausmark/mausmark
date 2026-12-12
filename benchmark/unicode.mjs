// AST-only WASM screen: old revision vs independently generated range/bitmap
// lookups. Inputs, encoding and arena allocation are outside timed regions.
// Usage: node benchmark/unicode.mjs <reference-tree> [--native [--validate]] [file.md ...]
// Optional UNICODE_BENCH_JSON saves all samples, sizes and toolchain metadata.
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { cp, mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { cpus, tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { performance } from 'node:perf_hooks';
import { brotliCompressSync, constants, gzipSync } from 'node:zlib';
import { classifyData, generate, loadUnicodeData, UNICODE_SHA256, UNICODE_VERSION } from '../tools/unicode.mjs';

const [reference, ...args] = process.argv.slice(2);
if (!reference) throw new Error('Usage: node benchmark/unicode.mjs <reference-tree> [--native [--validate]] [file.md ...]');
const native = args.includes('--native');
const validate = args.includes('--validate');
if (validate && !native) throw new Error('--validate requires --native');
const paths = args.filter(arg => !['--native', '--validate'].includes(arg));
const passCount = native && validate ? 10 : 3;
const cc = native ? process.env.CC || 'clang' : process.env.WASM_CC || (process.platform === 'darwin'
  ? join(execFileSync('brew', ['--prefix', 'llvm'], { encoding: 'utf8' }).trim(), 'bin/clang') : 'clang');
const ld = native ? '' : process.env.WASM_LD_DIR || (process.platform === 'darwin'
  ? join(execFileSync('brew', ['--prefix', 'lld'], { encoding: 'utf8' }).trim(), 'bin') : '');
const classes = classifyData(await loadUnicodeData());
const inputs = [];
for (const path of paths.length ? paths : ['test/cases/mobydick.md', 'test/cases/mobydick-hard.md', 'README.md']) {
  inputs.push({ name: path, bytes: await readFile(path) });
}
inputs.push({ name: 'unicode-emphasis (synthetic)', bytes: Buffer.from(
  'é*word*界 —*word*— €*word*😀 a_é_b *\u00A0text\u00A0* 🫨*word*🫨\n'.repeat(2048)) });
const hash = bytes => createHash('sha256').update(bytes).digest('hex');
const median = values => {
  const sorted = [...values].sort((a, b) => a - b);
  const middle = Math.floor(sorted.length / 2);
  return sorted.length % 2 ? sorted[middle] : (sorted[middle - 1] + sorted[middle]) / 2;
};
const report = {
  runtime: process.version, platform: process.platform, arch: process.arch,
  cpu: cpus()[0]?.model,
  revision: execFileSync('git', ['rev-parse', 'HEAD'], { encoding: 'utf8' }).trim(),
  workingTree: execFileSync('git', ['status', '--short'], { encoding: 'utf8' }),
  compiler: execFileSync(cc, ['--version'], { encoding: 'utf8' }).split('\n')[0],
  flags: native ? `-O2 -ffreestanding; ${passCount} paired layouts` : '-Os -flto -msimd128 -mbulk-memory -DMAUSMARK_AST_ONLY',
  reference: resolve(reference),
  unicode: { version: UNICODE_VERSION, sha256: UNICODE_SHA256 },
  inputs: inputs.map(({ name, bytes }) => ({ name, bytes: bytes.length, sha256: hash(bytes) })),
  builds: {}, samples: [],
};
const dir = await mkdtemp(join(tmpdir(), 'mausmark-unicode-bench-'));
try {
  const builds = new Map();
  for (const name of ['reference', 'ranges', 'bitmap']) {
    const tree = join(dir, name);
    await cp(name === 'reference' ? join(reference, 'src') : 'src', join(tree, 'src'), { recursive: true });
    if (name !== 'reference') await writeFile(join(tree, 'src/unicode_classification.inc'), generate(classes, name));
    const sourceHash = createHash('sha256');
    for (const file of (await readdir(join(tree, 'src'))).sort()) {
      sourceHash.update(file + '\0').update(await readFile(join(tree, 'src', file))).update('\0');
    }
    report.builds[name] = { sourceSha256: sourceHash.digest('hex') };
    if (native) continue;
    const binary = join(tree, 'parser.wasm');
    execFileSync(cc, ['-Os', '-flto', '-Wall', '-Wextra', '-Werror', '-Isrc', '--target=wasm32',
      '-nostdlib', '-ffreestanding', '-mbulk-memory', '-msimd128', '-DMAUSMARK_AST_ONLY',
      '-Wl,--no-entry', '-Wl,--export=__heap_base', '-Wl,--strip-all', 'src/wasm.c', '-o', binary], {
      cwd: tree, env: { ...process.env, PATH: `${ld}:${process.env.PATH}` },
    });
    const bytes = await readFile(binary);
    report.builds[name] = { ...report.builds[name], sha256: hash(bytes), raw: bytes.length,
      gzip: gzipSync(bytes, { level: 9 }).length,
      brotli: brotliCompressSync(bytes, { params: { [constants.BROTLI_PARAM_QUALITY]: 11 } }).length };
    builds.set(name, bytes);
  }
  if (native) {
    for (let i = 0; i < inputs.length; i++) await writeFile(join(dir, `input-${i}.md`), inputs[i].bytes);
    const layouts = [[], ['-falign-functions=32'], ['-mllvm', '-align-all-nofallthru-blocks=4'],
      ['-falign-functions=16'], ['-falign-functions=64'], ['-falign-functions=128'],
      ['-mllvm', '-align-all-functions=4'], ['-mllvm', '-align-all-functions=5'],
      ['-mllvm', '-align-all-functions=6'], ['-mllvm', '-align-all-nofallthru-blocks=5']].slice(0, passCount);
    for (let pass = 0; pass < layouts.length; pass++) {
      for (const name of ['reference', 'ranges']) {
        execFileSync(cc, ['-O2', '-ffreestanding', '-Wall', '-Wextra', '-Werror', ...layouts[pass],
          `-I${join(dir, name, 'src')}`, 'benchmark/bench_ast_batch.c', '-o', join(dir, name, 'native')]);
      }
      for (const dialect of pass % 2 ? [1, 0] : [0, 1]) for (let i = 0; i < inputs.length; i++) {
        let signature;
        for (const name of pass % 2 ? ['ranges', 'reference'] : ['reference', 'ranges']) {
          const binary = join(dir, name, 'native');
          const flags = [...(dialect ? ['--cm'] : []), join(dir, `input-${i}.md`)];
          const ast = execFileSync(binary, ['--hash', ...flags], { encoding: 'utf8' }).trim();
          if (signature && signature !== ast) throw new Error(`${name}: native AST differs for ${inputs[i].name}`);
          signature = ast;
          const stdout = execFileSync(binary, flags, { encoding: 'utf8' });
          const match = /AST [\d.]+ ms\/batch \(([\d.]+) us\/doc\)/.exec(stdout);
          if (!match) throw new Error(`Unrecognized native timing: ${stdout}`);
          report.samples.push({ pass, layout: layouts[pass], dialect, input: inputs[i].name, build: name, ast, us: [Number(match[1])], stdout });
        }
      }
    }
  } else for (let pass = 0; pass < 3; pass++) {
    const order = pass % 2 ? ['bitmap', 'ranges', 'reference'] : ['reference', 'ranges', 'bitmap'];
    const dialects = pass % 2 ? [1, 0] : [0, 1];
    for (const dialect of dialects) for (const input of inputs) {
      let signature;
      for (const name of order) {
        // New instance per cell avoids cross-build/dialect memory/JIT state.
        const ex = (await WebAssembly.instantiate(builds.get(name), {})).instance.exports;
        const ptr = (ex.__heap_base.value + 15) & ~15;
        const arena = (ptr + input.bytes.length + 15) & ~15;
        const size = Math.max(65536, input.bytes.length * 128 + 65536);
        const needed = arena + size;
        if (needed > ex.memory.buffer.byteLength) ex.memory.grow(Math.ceil((needed - ex.memory.buffer.byteLength) / 65536));
        new Uint8Array(ex.memory.buffer, ptr, input.bytes.length).set(input.bytes);
        const parse = () => ex.mm_parse_dom(ptr, input.bytes.length, arena, size, dialect);
        const header = parse();
        if (header < 0) throw new Error(`${name}: parse failed`);
        const view = new DataView(ex.memory.buffer, header, 8);
        const ast = hash(new Uint8Array(ex.memory.buffer, view.getInt32(0, true), view.getInt32(4, true) * 16));
        if (signature && ast !== signature) throw new Error(`${name}: AST differs for ${input.name}, dialect ${dialect}`);
        signature = ast;
        let count = 1;
        while (true) {
          const start = performance.now();
          for (let i = 0; i < count; i++) parse();
          if (performance.now() - start >= 25) break;
          count *= 2;
        }
        const warmUntil = performance.now() + 300;
        while (performance.now() < warmUntil) for (let i = 0; i < count; i++) parse();
        const us = [];
        for (let sample = 0; sample < 5; sample++) {
          const start = performance.now();
          for (let i = 0; i < count * 4; i++) parse();
          us.push((performance.now() - start) * 1000 / (count * 4));
        }
        report.samples.push({ pass, dialect, input: input.name, build: name, ast, us });
      }
    }
  }
  if (!native) console.log(JSON.stringify(report.builds, null, 2));
  for (const input of inputs) for (const dialect of [0, 1]) {
    const rows = report.samples.filter(row => row.input === input.name && row.dialect === dialect);
    const paired = name => Array.from({ length: passCount }, (_, pass) => {
      const ref = rows.find(row => row.pass === pass && row.build === 'reference');
      const candidate = rows.find(row => row.pass === pass && row.build === name);
      return median(ref.us) / median(candidate.us) - 1;
    });
    const cell = name => {
      const deltas = paired(name);
      return `${name}: ${(median(deltas) * 100).toFixed(2)}% (${deltas.filter(v => v > 0).length}/${passCount})`;
    };
    console.log(`${input.name}, dialect=${dialect}: ${cell('ranges')}${native ? '' : `; ${cell('bitmap')}`}`);
  }
  console.log(`${validate ? 'Ten paired layouts' : 'Screening only'}: percentages are throughput changes, not established universal gains.`);
  if (process.env.UNICODE_BENCH_JSON) await writeFile(process.env.UNICODE_BENCH_JSON, JSON.stringify(report, null, 2) + '\n');
} finally {
  await rm(dir, { recursive: true, force: true });
}

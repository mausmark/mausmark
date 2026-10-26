// Replays real visits, not synthetic favorable strings. Performance runs must
// be sequential. ns/event includes replay loads/loop; do not add to parser time.
import { readFileSync, writeFileSync } from 'node:fs';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
const dir = process.env.INLINE_FOLLOWUP_DIR || '.benchmark-cache/profiles/inline-followup-20261026';
const datasets = [
  ['class-curl', 'curl-cm', e => e.readUInt32LE(12) !== 96, [1,2,3,4,16,17,18]],
  ['class-article', 'article-cm', e => e.readUInt32LE(12) !== 96, [1,2,3,4,16,17,18]],
  ['flank-curl', 'curl-cm', e => e.readUInt32LE(12) !== 96, [5,6,7]],
  ['legacy-curl', 'curl-md', e => e.readUInt32LE(12) !== 96, [8,9,10]],
  ['runs-tldr', 'tldr-cm', () => true, [11,12,13,14,15,19]],
  ['runs-curl', 'curl-md', () => true, [11,12,13,14,15,19]],
  ['runs-book', 'book-md', () => true, [11,12,13,14,15,19]],
];
function invoke(exe, args) {
  const p = spawnSync(exe, args, { encoding: 'utf8', maxBuffer: 8 * 1024 * 1024 });
  if (p.error || p.status) throw Error(p.error?.message || p.stderr || `exit ${p.status}`);
  return JSON.parse(p.stdout);
}
function ordered(bytes, pass) {
  // Preserve each document's operation order; deterministic document shuffle
  // on odd passes checks predictor/order dependence without inventing events.
  if (!(pass & 1)) return bytes;
  const docs = new Map();
  for (let i = 0; i < bytes.length; i += 128) {
    const e = bytes.subarray(i, i+128), id = e.readUInt32LE(28);
    if (!docs.has(id)) docs.set(id, []);
    docs.get(id).push(e);
  }
  let seed = 0x12345678;
  const groups = [...docs.values()];
  for (let i = groups.length-1; i > 0; --i) {
    seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5;
    const j = (seed >>> 0) % (i+1); [groups[i], groups[j]] = [groups[j], groups[i]];
  }
  return Buffer.concat(groups.flat());
}
async function worker(file, ids) {
  const raw = readFileSync(file), n = raw.length / 128;
  const { instance: { exports: ex } } = await WebAssembly.instantiate(readFileSync(`${dir}/operations-inline.wasm`), {});
  new Uint8Array(ex.memory.buffer, ex.ops_buffer(), raw.length).set(raw);
  if (ex.ops_verify(n) !== n) throw Error('verification failed');
  const repetitions = Math.max(1, Math.ceil(10_000_000 / n)), rows = [];
  let sink = 0;
  for (const id of ids) {
    const start = performance.now();
    do { sink ^= ex.ops_kernel(id, n, repetitions); } while (performance.now() - start < 2000);
    const samples = [];
    for (let s = 0; s < 5; ++s) {
      const t = performance.now(); sink ^= ex.ops_kernel(id, n, repetitions);
      samples.push((performance.now()-t) * 1e6 / n / repetitions);
    }
    rows.push({ id, count: n, samples, sink });
  }
  return rows;
}
if (process.argv[2] === '--worker') {
  console.log(JSON.stringify(await worker(process.argv[3], JSON.parse(process.argv[4]))));
} else {
  const engine = process.argv[2], passes = Number(process.argv[3] || 3);
  if (!['verify', 'native-inline', 'native-block16-inline', 'node', 'bun'].includes(engine)) throw Error('expected verify|native-inline|native-block16-inline|node|bun [passes]');
  const result = { engine, passes, warmMs: engine === 'node' || engine === 'bun' ? 2000 : null, rows: [] };
  for (let pass = 0; pass < (engine === 'verify' ? 1 : passes); ++pass) for (const [name, source, select, ids0] of datasets) {
    const original = readFileSync(`${dir}/${source}.trace`), selected = [];
    for (let i = 0; i < original.length; i += 128) if (select(original.subarray(i,i+128))) selected.push(original.subarray(i,i+128));
    const bytes = ordered(Buffer.concat(selected), pass);
    const file = `${dir}/${name}-${pass}.ops`;
    writeFileSync(file, bytes);
    const count = bytes.length/128, repetitions = Math.max(1, Math.ceil(10_000_000/count));
    const ids = pass & 1 ? [...ids0].reverse() : ids0;
    console.error(`${engine} pass ${pass+1}: ${name} ${count} actual visits`);
    if (engine === 'verify') {
      // ops_verify checks every alternative for every captured event before
      // timing any family. Sanitizer process, repetitions=1 and sample=1.
      invoke(`${dir}/operations-sanitize-inline`, [file, '0', '1', '1']);
      continue;
    }
    let rows;
    if (engine.startsWith('native')) rows = ids.map(id => ({ id, ...invoke(`${dir}/operations-${engine.slice(7)}`, [file, String(id), String(repetitions), '5']) }));
    else rows = invoke(engine, ['benchmark/inline-operations.mjs', '--worker', file, JSON.stringify(ids)]);
    result.rows.push({ name, pass, sha256: createHash('sha256').update(bytes).digest('hex'), rows });
  }
  if (engine !== 'verify') writeFileSync(`${dir}/operations-${engine}.json`, JSON.stringify(result, null, 2)+'\n');
}

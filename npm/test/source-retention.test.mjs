import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import test from 'node:test';

// Isolate heap measurements from the test runner and other package tests.
async function measureRetention(moduleUrl, scenario) {
  const { createParser, NodeType } = await import(moduleUrl);
  const parser = await createParser();
  const MiB = 1024 * 1024;

  function retain(i) {
    const size = scenario === 'input slice' ? 4 * MiB : MiB;
    const prefix = `# A heading long enough to expose substring retention ${i}\n\n`;
    // Ordinary JS strings, not Buffer-backed strings: those can put retained
    // storage outside heapUsed and obscure the regression being checked here.
    const parent = prefix + 'a'.repeat(size - prefix.length);
    const document = parser.parse(scenario === 'input slice' ? parent.slice(0, 4096) : parent);
    if (scenario === 'input slice') return document;
    for (let index = 0; index < document.nodeCount; index++) {
      if (document.type(index) === NodeType.TEXT) return document.text(index);
    }
    throw new Error('missing heading text');
  }

  function collect() {
    for (let i = 0; i < 5; i++) global.gc();
    return process.memoryUsage().heapUsed;
  }

  // Warm the parser, WASM memory, and the measurement path before taking a
  // baseline. Eight retained strings would pin 32 MiB / 8 MiB with slice().
  for (let i = 0; i < 30; i++) retain(i);
  collect();
  const before = collect();
  const retained = Array.from({ length: 8 }, (_, i) => retain(i));
  const growth = collect() - before;
  // Access after GC to ensure the measured values remain live.
  const lengths = retained.map(value => typeof value === 'string' ? value.length : value.nodeCount);
  console.log(JSON.stringify({ growth, lengths }));
}

for (const scenario of ['input slice', 'text result']) {
  test(`${scenario} does not retain a larger source string`, () => {
    const moduleUrl = new URL('../dist/node.js', import.meta.url).href;
    const script = `(${measureRetention.toString()})(${JSON.stringify(moduleUrl)}, ${JSON.stringify(scenario)})`;
    const result = JSON.parse(execFileSync(process.execPath, [
      '--expose-gc', '--input-type=module', '-e', script,
    ], { encoding: 'utf8', timeout: 30_000 }));
    assert.equal(result.lengths.length, 8);
    assert.ok(result.lengths.every(length => length > 0));
    // Allow ample heap/JIT noise while rejecting whole-source retention.
    assert.ok(result.growth < 4 * 1024 * 1024,
      `${scenario} retained ${(result.growth / 1024 / 1024).toFixed(2)} MiB of heap`);
  });
}

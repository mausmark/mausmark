import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import test from 'node:test';
import { classifyData, generate, loadUnicodeData } from '../tools/unicode.mjs';

const root = fileURLToPath(new URL('../', import.meta.url));

test('generator handles UnicodeData ranges and rejects malformed records', () => {
  const row = (cp, name, category) => [cp, name, category, ...Array(12).fill('')].join(';');
  const data = [row('0080', '<test, First>', 'So'), row('0082', '<test, Last>', 'So')].join('\n');
  assert.deepEqual([...classifyData(data).slice(0x80, 0x84)], [2, 2, 2, 0]);
  assert.throws(() => classifyData(row('0080', '<test, Last>', 'So')), /Invalid UnicodeData range/);
  assert.throws(() => classifyData(row('0080', '<test, First>', 'So')), /Unclosed/);
  assert.throws(() => classifyData([row('0080', '<test, First>', 'So'), row('0082', '<other, Last>', 'So')].join('\n')), /Invalid UnicodeData range/);
  assert.throws(() => classifyData(data + '\n' + row('0081', 'test', 'Lo')), /ordering/);
  assert.throws(() => classifyData('bad'), /Malformed/);
  const classes = classifyData(row('0020', 'SPACE', 'Zs'));
  assert.equal(classes[0x20], 1);
  assert.equal(classes[0x0B], 0);
  assert.equal(classes[0x09], 1);
  assert.equal(classes[0x5F], 2); // ASCII punctuation rule, regardless of category.
  assert.throws(() => generate(classes, 'unknown'), /Unknown Unicode layout/);
});

test('both C lookup layouts agree with authoritative data for every code point', async () => {
  const data = await loadUnicodeData(); // Network access must be explicit, outside tests.
  // Separate oracle: expand UCD records into category sets, without classifyData
  // or the generator's range/page construction.
  const expected = Buffer.alloc(0x110000);
  let start;
  for (const line of data.trim().split('\n')) {
    const [hex, name, category] = line.split(';');
    const cp = parseInt(hex, 16);
    if (name.includes(', First>')) { start = cp; continue; }
    const from = name.includes(', Last>') ? start : cp;
    for (let value = from; value <= cp; value++) {
      expected[value] = category === 'Zs' ? 1 : ['Pc', 'Pd', 'Pe', 'Pf', 'Pi', 'Po', 'Ps', 'Sc', 'Sk', 'Sm', 'So'].includes(category) ? 2 : 0;
    }
  }
  for (const cp of [9, 10, 12, 13]) expected[cp] = 1;
  for (const character of '!"#$%&\'()*+,-./:;<=>?@[\\]^_`{|}~') expected[character.codePointAt(0)] = 2;

  const dir = await mkdtemp(join(tmpdir(), 'mausmark-unicode-test-'));
  try {
    const classes = classifyData(data);
    assert.equal(await readFile(new URL('../src/unicode_classification.inc', import.meta.url), 'utf8'), generate(classes));
    for (const layout of ['ranges', 'bitmap']) {
      const header = join(dir, `${layout}.inc`);
      const binary = join(dir, layout);
      await writeFile(header, generate(classes, layout));
      execFileSync(process.env.CC || 'clang', ['-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
        `-DMM_UNICODE_HEADER="${header}"`, 'test/unicode-classify.c', '-o', binary], { cwd: root });
      const actual = execFileSync(binary, [], { maxBuffer: 2 * 1024 * 1024 });
      assert.equal(actual.length, expected.length);
      const mismatch = actual.findIndex((value, cp) => value !== expected[cp]);
      assert.equal(mismatch, -1, `${layout}: mismatch at U+${mismatch.toString(16)}`);
    }
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

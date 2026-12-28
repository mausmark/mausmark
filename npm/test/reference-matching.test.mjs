import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';
import { normalizeReferenceLabel } from 'mausmark/references';
import { referenceTable } from '../../web/refs.js';
import { NodeType } from '../../web/abi.js';

test('CommonMark reference folding matches the runtime Unicode version for every scalar', async () => {
  const source = await readFile(new URL('../../src/unicode_fold.inc', import.meta.url), 'utf8');
  const rows = name => [...source.match(new RegExp(`${name}\\[\\] = \\{([\\s\\S]*?)\\};`))[1]
    .matchAll(/\{([^}]+)\}/g)].map(match=>match[1].split(',').map(value=>Number(value.trim())));
  const bytes = Uint8Array.from([...source.match(/unicode_fold_bytes\[\] = \{([\s\S]*?)\};/)[1]
    .matchAll(/0x([0-9A-F]+)/g)].map(match=>Number.parseInt(match[1],16)));
  const decoder = new TextDecoder();
  const folds = new Map();
  for (const [first,last,delta,step] of rows('unicode_fold_ranges')) {
    for (let cp=first; cp<=last; cp+=step) folds.set(cp,String.fromCodePoint(cp+delta));
  }
  for (const [cp,start,len] of rows('unicode_fold_expansions')) {
    folds.set(cp,decoder.decode(bytes.subarray(start,start+len)));
  }
  // Default full CaseFolding.txt (C/F) differences from the native Unicode 17 table.
  const version = Number.parseInt(process.versions.unicode, 10);
  if (version === 16) {
    for (const cp of [0xA7CE, 0xA7D2, 0xA7D4]) folds.delete(cp);
    for (let cp = 0x16EA0; cp <= 0x16EB8; cp++) folds.delete(cp);
  }
  if (version >= 18) {
    folds.set(0xA7DD, '\u0277');
    folds.set(0xA7E2, '\u027C');
    folds.set(0xAB6C, '\uAB4B');
    folds.set(0xAB6D, '\uAB4C');
    folds.set(0x1DF95, 'ss');
    for (const cp of [
      0x1DF40, 0x1DF48, 0x1DF4A, 0x1DF4D, 0x1DF51, 0x1DF68, 0x1DF6A, 0x1DF6C,
      0x1DF6E, 0x1DF72, 0x1DF74, 0x1DF76, 0x1DF78, 0x1DF7A, 0x1DF7C, 0x1DF7E,
    ]) folds.set(cp, String.fromCodePoint(cp + 1));
  }
  for (let cp=0; cp<=0x10FFFF; cp++) {
    if (cp>=0xD800 && cp<=0xDFFF) continue;
    const char = String.fromCodePoint(cp);
    const expected = (cp>=9 && cp<=13) || cp===32 ? null
      : folds.get(cp) ?? char;
    assert.equal(normalizeReferenceLabel(char,'commonmark'),expected,`Unicode ${process.versions.unicode} U+${cp.toString(16)}`);
  }
});

test('Markdown reference keys fold ASCII only, preserving raw spelling and whitespace', () => {
  assert.equal(normalizeReferenceLabel(' A  B\tÄ '), ' a  b\tÄ ');
  assert.notEqual(normalizeReferenceLabel('Ä'), normalizeReferenceLabel('ä'));
  assert.notEqual(normalizeReferenceLabel('a  b'), normalizeReferenceLabel('a b'));
  assert.notEqual(normalizeReferenceLabel('a&amp;b'), normalizeReferenceLabel('a&b'));
  assert.notEqual(normalizeReferenceLabel('a\\!b'), normalizeReferenceLabel('a!b'));
});

test('CommonMark reference keys use our Unicode folding and ASCII whitespace only', () => {
  const key = label => normalizeReferenceLabel(label, 'commonmark');
  assert.equal(key(' \tFOO\n\v\f\r bar\t '), 'foo bar');
  assert.equal(key('ẞ'), 'ss');
  assert.equal(key('ß'), 'ss');
  assert.equal(key('Σςσ'), 'σσσ');
  assert.equal(key('İ'), 'i\u0307');
  assert.equal(key('ı'), 'ı'); // upper/lower round-tripping would incorrectly change this
  assert.equal(key('K'), 'k');
  assert.equal(key('ﬃ'), 'ffi');
  assert.equal(key('𐐀'), '𐐨');
  assert.equal(key('Ꭰ'), key('ꭰ')); // Cherokee folds to uppercase, not lowercase
  assert.notEqual(key('a\u00a0b'), key('a b'));
  assert.notEqual(key('a\u2028b'), key('a b'));
  assert.notEqual(key('Ä'), key('A\u0308')); // no NFC normalization
  assert.notEqual(key('a&amp;b'), key('a&b'));
  assert.notEqual(key('a\\!b'), key('a!b'));
  assert.equal(key(' \t\n\v\f\r'), null);
  assert.throws(() => normalizeReferenceLabel('x', 'invalid'), RangeError);
});

test('web reference table honors the explicit matching policy and first definition', () => {
  const definitions = [
    {label:'A  B', url:'/first', title:'', titlePresent:true},
    {label:'a b', url:'/second', title:'second', titlePresent:true},
    {label:'SS', url:'/ss', title:''},
    {label:'ẞ', url:'/sharp', title:''},
  ];
  const document = {n:definitions.length, type:()=>NodeType.REF_DEF, link:i=>definitions[i]};
  const md = referenceTable(document);
  assert.equal(md.get('a  b').url, '/first');
  assert.equal(md.get('a b').url, '/second');
  assert.equal(md.get('ss').url, '/ss');
  assert.equal(md.get('ẞ').url, '/sharp');
  const cm = referenceTable(document, 'commonmark');
  assert.deepEqual(cm.get('a b'), {url:'/first', title:'', titlePresent:true});
  assert.equal(cm.get('ss').url, '/ss');
});

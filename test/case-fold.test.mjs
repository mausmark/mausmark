import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { loadCaseFolding, parseFolds, generateFolds } from '../tools/case-fold.mjs';

test('case-fold parser selects default full rules and rejects malformed input', () => {
  const folds=parseFolds('0041; C; 0061;\n0130; F; 0069 0307;\n0049; T; 0131;\n1E9E; S; 00DF;');
  assert.deepEqual([...folds],[[65,[97]],[0x130,[105,0x307]]]);
  for (const text of ['0041; X; 0061;', 'D800; C; 0061;', '110000; C; 0061;',
    '0041; C; 0061;\n0041; F; 0062;', '0041; C; z;', '0041; C; 0061; extra']) {
    assert.throws(()=>parseFolds(text));
  }
});

test('compiled lookup matches authoritative Unicode folding for every code point', async () => {
  const data=await loadCaseFolding(); // Fetch explicitly before tests, never inside them.
  assert.equal(await readFile(new URL('../src/unicode_fold.inc',import.meta.url),'utf8'),generateFolds(parseFolds(data)));
  // Independent oracle: parse source records without the generator's parser.
  const expected=new Map();
  for (const line of data.split('\n')) {
    const [cp,status,to]=line.split('#')[0].split(';').map(field=>field.trim());
    if (status==='C' || status==='F') expected.set(parseInt(cp,16),to.split(' ').map(value=>parseInt(value,16)));
  }
  const dir=await mkdtemp(join(tmpdir(),'mausmark-fold-'));
  try {
    const binary=join(dir,'fold');
    execFileSync(process.env.CC || 'clang',['-std=c11','-O2','-Wall','-Wextra','-Werror',
      'test/unicode-fold.c','-o',binary],{cwd:new URL('../',import.meta.url)});
    const actual=execFileSync(binary,[],{maxBuffer:16*1024*1024});
    assert.equal(actual.length,0x110000*12);
    for (let cp=0; cp<=0x10FFFF; cp++) {
      const to=expected.get(cp) ?? [cp], at=cp*12;
      const scalar=actual[at] | actual[at+1]<<8 | actual[at+2]<<16;
      const len=actual[at+3];
      assert.equal(scalar,to.length===1 ? to[0] : cp,`scalar U+${cp.toString(16)}`);
      const bytes=to.length===1 ? Buffer.alloc(0) : Buffer.from(String.fromCodePoint(...to));
      assert.equal(len,bytes.length,`length U+${cp.toString(16)}`);
      assert.deepEqual(actual.subarray(at+4,at+4+len),bytes,`expansion U+${cp.toString(16)}`);
    }
  } finally { await rm(dir,{recursive:true,force:true}); }
});

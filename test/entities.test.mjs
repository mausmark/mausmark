import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { loadEntities, parseEntities, generateEntities } from '../tools/entities.mjs';

test('entity generator validates records and excludes semicolonless spellings', () => {
  const record={codepoints:[38],characters:'&'};
  assert.deepEqual(parseEntities(JSON.stringify({'&amp':record,'&amp;':record})),[['amp','&']]);
  for (const data of [ {'amp;':record}, {'&amp;':{codepoints:[39],characters:'&'}},
    {'&amp;':{codepoints:[0xD800],characters:'x'}}, {'&amp;':{codepoints:[],characters:''}} ]) {
    assert.throws(()=>parseEntities(JSON.stringify(data)));
  }
  assert.throws(()=>generateEntities([]));
});

test('native entity decoder agrees with WHATWG data and retains Markdown boundaries', async () => {
  const data=await loadEntities(); // Explicit downloads only, outside tests.
  assert.equal(await readFile(new URL('../src/html_entities.inc',import.meta.url),'utf8'),generateEntities(parseEntities(data)));
  // Independent oracle: raw JSON spellings, not generator output/layout.
  const source=JSON.parse(data);
  const spellings=new Set();
  for (const name of Object.keys(source).filter(name=>name.endsWith(';'))) {
    spellings.add(name);
    spellings.add(name.slice(0,-1));
    spellings.add(name.slice(0,-1)+'x;');
    spellings.add(name.toUpperCase());
  }
  for (const name of ['&;', '&madeup;', '&a;', '&'+ 'a'.repeat(33)+';',
    '&#0;', '&#xD800;', '&#1114112;', '&#128;', '&#12345678;', '&#x1234567;', '&#;', '&#x;']) spellings.add(name);
  const cases=[...spellings];
  const dir=await mkdtemp(join(tmpdir(),'mausmark-entities-'));
  try {
    const binary=join(dir,'decode');
    execFileSync(process.env.CC || 'clang',['-std=c11','-O2','-Wall','-Wextra','-Werror','-Wno-unused-function',
      '-Isrc','test/entities-decode.c','-o',binary],{cwd:new URL('../',import.meta.url)});
    const actual=execFileSync(binary,[],{input:cases.join('\n')+'\n',maxBuffer:2*1024*1024});
    assert.equal(actual.length,cases.length*16);
    const numeric=new Map([['&#0;','�'],['&#xD800;','�'],['&#1114112;','�'],['&#128;','\x80']]);
    for (const [i,name] of cases.entries()) {
      const replacement=name.endsWith(';') ? source[name]?.characters ?? numeric.get(name) : undefined;
      const bytes=Buffer.from(replacement ?? '');
      assert.equal(actual[i*16],replacement===undefined ? 0 : name.length,`consumed ${name}`);
      assert.equal(actual[i*16+1],bytes.length,`length ${name}`);
      assert.deepEqual(actual.subarray(i*16+2,i*16+2+bytes.length),bytes,`replacement ${name}`);
    }
  } finally { await rm(dir,{recursive:true,force:true}); }
});

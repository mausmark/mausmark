import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { chmod, copyFile, mkdir, mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

// Stub tools record argv, not shell strings. These tests never build into the
// real checkout and can check error paths without a particular host toolchain.
async function fixture(t) {
  const dir = await mkdtemp(join(tmpdir(), 'mausmark-build-'));
  t.after(() => rm(dir, {recursive:true, force:true}));
  for (const folder of ['bin','tools','benchmark','test','src','npm','npm/src','web']) await mkdir(join(dir,folder));
  for (const file of ['build.sh','tools/build-wasm.sh','benchmark/wasm-build.sh','benchmark/bench-layout.sh']) {
    await copyFile(new URL(`../${file}`,import.meta.url),join(dir,file));
  }
  for (const file of ['tools/check-test-registration.awk','test/test.c','test/markdown-syntax.h']) await writeFile(join(dir,file),'');
  await writeFile(join(dir,'npm/src/abi.ts'),'old ts\n');
  await writeFile(join(dir,'web/abi.js'),'old js\n');
  const generator = `#!${process.execPath}
import {appendFileSync} from 'node:fs';
appendFileSync(process.env.BUILD_LOG,JSON.stringify({tool:'generator',args:process.argv.slice(2)})+'\\n');
if(process.env.FAIL_GENERATOR===process.argv[2])process.exit(1);
process.stdout.write('generated '+process.argv[2]+'\\n');
`;
  const runtime = `#!${process.execPath}
import {appendFileSync} from 'node:fs';
import {basename} from 'node:path';
appendFileSync(process.env.BUILD_LOG,JSON.stringify({tool:basename(process.argv[1]),args:process.argv.slice(2)})+'\\n');
`;
  const stub = `#!${process.execPath}
import {appendFileSync,writeFileSync,chmodSync} from 'node:fs';
import {basename} from 'node:path';
const tool=basename(process.argv[1]), args=process.argv.slice(2);
appendFileSync(process.env.BUILD_LOG,JSON.stringify({tool,args})+'\\n');
if(tool==='brew')process.exit(1);
if(tool==='nm') {
  if(process.env.FAIL_NM)process.exit(1);
  process.stdout.write(process.env.SYMBOLS ?? '_read\\n_memcpy\\n');
} else if(tool==='generator') {
  if(process.env.FAIL_GENERATOR===args[0])process.exit(1);
  process.stdout.write('generated '+args[0]+'\\n');
} else if(!['node','wasm-ld'].includes(tool)) {
  if(process.env.FAIL_CC)process.exit(1);
  const output=args[args.indexOf('-o')+1];
  if(!output)process.exit(1);
  writeFileSync(output,args.includes('src/codegen.c') ? ${JSON.stringify(generator)} : ${JSON.stringify(runtime)});
  chmodSync(output,0o755);
}
`;
  await writeFile(join(dir,'package.json'),'{"type":"module"}');
  for (const name of ['native compiler','clang','node','nm','brew','wasm-ld','wasm-opt']) {
    await writeFile(join(dir,'bin',name),stub);
    await chmod(join(dir,'bin',name),0o755);
  }
  const env={...process.env, PATH:join(dir,'bin')+':'+process.env.PATH,
    CC:join(dir,'bin','native compiler'),WASM_CC:join(dir,'bin','clang'),WASM_LD_DIR:join(dir,'bin'),
    BUILD_LOG:join(dir,'log'),TMPDIR:dir};
  for (const name of ['SANITIZE','WERROR','PROF','STATS','WASM_OPT','WASM_LTO','CFLAGS']) delete env[name];
  return {
    dir, env,
    run: (args,extra={}) => spawnSync('sh',['build.sh',...args],{cwd:dir,env:{...env,...extra},encoding:'utf8'}),
    async calls() {
      try { return (await readFile(join(dir,'log'),'utf8')).trim().split('\n').filter(Boolean).map(line=>JSON.parse(line)); }
      catch(error) { if(error.code==='ENOENT')return []; throw error; }
    },
  };
}

test('native modifiers compose without changing ordinary optimization', async t => {
  const f=await fixture(t);
  const result=f.run(['cli','--debug','--sanitize','--strict']);
  assert.equal(result.status,0,result.stderr);
  const [compile]=await f.calls();
  for(const flag of ['-O0','-g','-Werror','-fsanitize=address,undefined','-fno-omit-frame-pointer','-ffreestanding']) assert.ok(compile.args.includes(flag),flag);
  assert.ok(!compile.args.includes('-O2'));
  assert.equal((await f.calls()).some(call=>call.tool==='nm'),false); // sanitizer runtime is exempt
});

test('native builds default to clang and retain explicit compiler overrides', async t => {
  const f=await fixture(t);
  const result=f.run(['cli'],{CC:''});
  assert.equal(result.status,0,result.stderr);
  assert.equal((await f.calls())[0].tool,'clang');
  assert.equal(f.run(['cli']).status,0);
  assert.ok((await f.calls()).some(call=>call.tool==='native compiler'));
});

test('profile and stats are build modifiers; driver arguments retain boundaries', async t => {
  const f=await fixture(t);
  const result=f.run(['bench-ast-batch','--profile','--stats','--','--stats','a file.md']);
  assert.equal(result.status,0,result.stderr);
  const [compile]=await f.calls();
  for(const flag of ['-O2','-g','-fno-omit-frame-pointer','-DBENCH_STATS']) assert.ok(compile.args.includes(flag),flag);
  assert.ok(!compile.args.includes('a file.md'));
  assert.deepEqual((await f.calls()).find(call=>call.tool==='mausmark_bench_ast_batch').args,['--stats','a file.md']);
  const spec=f.run(['spec','--strict','--','--section=Code spans']);
  assert.equal(spec.status,0,spec.stderr);
  assert.deepEqual((await f.calls()).find(call=>call.tool==='node').args,['test/spec.mjs','--section=Code spans']);
});

test('layout comparisons publish only complete pairs, including legacy reference rows', async t => {
  const f = await fixture(t);
  await mkdir(join(f.dir, 'legacy/src'), {recursive:true});
  await mkdir(join(f.dir, 'legacy/test'));
  await writeFile(join(f.dir, 'legacy/test/bench.c'), '');
  await writeFile(join(f.dir, 'benchmark/bench.c'), '');
  const cc = join(f.dir, 'layout-cc');
  await writeFile(cc, `#!/bin/sh
while [ "$1" != -o ]; do
  case "$1" in */bench.c) [ -f "$1" ] || exit 1 ;; esac
  shift
done
cp "$(dirname "$0")/bench-stub" "$2"
`, {mode:0o755});
  await writeFile(join(f.dir, 'bench-stub'), `#!/bin/sh
case "$0" in
  *_ref)
    echo '  source -> AST  200 MB/s'
    echo '  source -> HTML 100 MB/s'
    [ "$FAULT" = missing ] || echo '    render 300 MB/s'
    [ "$FAULT" != duplicate ] || echo '    render 300 MB/s'
    [ "$FAULT" != exit ] || exit 7 ;;
  *)
    echo "  source -> AST  1 1 1 1 1 \${RATE-210} 1000 2.0"
    echo '  AST -> HTML    1 1 1 1 1 310 1000'
    echo '  source -> HTML 1 1 1 1 1 110 1000 3.0' ;;
esac
`, {mode:0o755});
  const run = extra => f.run(['bench-layout','--','legacy','a file.md'], {CC:cc, ...extra});
  const result = run({});
  assert.equal(result.status, 0, result.stderr);
  assert.equal(result.stdout.match(/10\/10/g)?.length, 3);
  const path = join(f.dir, 'mausmark_bench_layout.tsv');
  const previous = await readFile(path, 'utf8');
  assert.equal(previous.trim().split('\n').length, 60);
  for (const fault of [{FAULT:'exit'}, {FAULT:'missing'}, {FAULT:'duplicate'}, {RATE:'nan'}, {RATE:'0'}]) {
    const failed = run(fault);
    assert.equal(failed.status, 1, JSON.stringify(fault));
    assert.match(failed.stderr, /layout 1 (cur|ref).*a file\.md/);
    assert.equal(failed.stdout, '');
    assert.equal(await readFile(path, 'utf8'), previous);
  }
});

test('invalid modifiers and retired settings fail before invoking tools', async t => {
  const f=await fixture(t);
  for(const args of [ ['cli','--debug','--profile'],['wasm','--sanitize'],['test','--stats'],
    ['test','--ast-only'],['cli','--','file.md'],['spec','--failures'],['cli','--typo'],['debug'],['wasm-core'] ]) {
    const result=f.run(args);
    assert.equal(result.status,2,args.join(' ')+': '+result.stderr);
  }
  assert.equal(f.run(['cli'],{WERROR:'1'}).status,2);
  assert.deepEqual(await f.calls(),[]);
});

test('symbol inspection failures and unexpected symbols cannot pass the gate', async t => {
  const f=await fixture(t);
  assert.equal(f.run(['cli'],{FAIL_NM:'1'}).status,1);
  assert.equal(f.run(['cli'],{SYMBOLS:'_malloc\n'}).status,1);
  assert.equal(f.run(['cli'],{SYMBOLS:'abort\n'}).status,1);
  assert.equal(f.run(['cli'],{SYMBOLS:'read@GLIBC_2.2.5\n'}).status,0);
  assert.equal(f.run(['cli'],{SYMBOLS:''}).status,0);
});

test('native symbol checks inspect the object before startup code is linked', async t => {
  const f=await fixture(t);
  assert.equal(f.run(['spec','--strict']).status,0);
  const [compile,inspect,link]=await f.calls();
  assert.ok(compile.args.includes('-c'));
  const object=compile.args.at(-1);
  assert.equal(inspect.tool,'nm');
  assert.equal(inspect.args.at(-1),object);
  assert.ok(link.args.includes(object));
  assert.equal(link.args.at(-1),'mausmark');
});

test('codegen is staged, checked and cleaned up on success or failure', async t => {
  const f=await fixture(t);
  assert.equal(f.run(['codegen-check']).status,1);
  assert.equal(f.run(['codegen'],{FAIL_GENERATOR:'js'}).status,1);
  assert.equal(await readFile(join(f.dir,'npm/src/abi.ts'),'utf8'),'old ts\n');
  assert.equal(await readFile(join(f.dir,'web/abi.js'),'utf8'),'old js\n');
  assert.equal(f.run(['codegen']).status,0);
  assert.equal(f.run(['codegen-check']).status,0);
  assert.equal(await readFile(join(f.dir,'npm/src/abi.ts'),'utf8'),'generated ts\n');
  assert.deepEqual((await readdir(f.dir)).filter(name=>name.startsWith('.codegen.')),[]);
});

test('concurrent codegen invocations have private temporary files', async t => {
  const f=await fixture(t);
  const generate = () => new Promise((resolve,reject) => {
    const child=spawn('sh',['build.sh','codegen'],{cwd:f.dir,env:f.env,stdio:'ignore'});
    child.on('error',reject);
    child.on('exit',code=>resolve(code));
  });
  assert.deepEqual(await Promise.all([generate(),generate()]),[0,0]);
  const outputs=(await f.calls()).filter(call=>call.tool==='native compiler').map(call=>call.args.at(-1));
  assert.equal(new Set(outputs).size,2);
  assert.equal(f.run(['codegen-check']).status,0);
  assert.deepEqual((await readdir(f.dir)).filter(name=>name.startsWith('.codegen.')),[]);
});

test('help never invokes tools and failed compilation never runs an old artifact', async t => {
  const f=await fixture(t);
  assert.equal(f.run(['--help']).status,0);
  assert.deepEqual(await f.calls(),[]);
  await writeFile(join(f.dir,'mausmark'),'#!/bin/sh\necho stale >&2\nexit 99\n');
  await chmod(join(f.dir,'mausmark'),0o755);
  const result=f.run(['cli'],{FAIL_CC:'1'});
  assert.equal(result.status,1);
  assert.doesNotMatch(result.stderr,/stale/);
  assert.equal((await f.calls()).some(call=>call.tool==='nm'),false);
});

test('shipping WASM defaults and strict mode are independent of native settings', async t => {
  const f=await fixture(t);
  const result=f.run(['wasm','--ast-only','--strict']);
  assert.equal(result.status,0,result.stderr);
  const compile=(await f.calls()).find(call=>call.tool==='clang');
  for(const flag of ['-Os','-flto','-msimd128','-DMAUSMARK_AST_ONLY','-Werror','--target=wasm32','-nostdlib']) assert.ok(compile.args.includes(flag),flag);
  assert.equal(compile.args.at(-1),'npm/dist/mausmark.wasm');
});

test('missing Homebrew formulas fall back to tools on PATH', async t => {
  const f=await fixture(t);
  const result=f.run(['wasm'],{WASM_CC:'',WASM_LD_DIR:''});
  assert.equal(result.status,0,result.stderr);
  assert.ok((await f.calls()).some(call=>call.tool==='brew'));
  assert.ok((await f.calls()).some(call=>call.tool==='clang'));
});

test('the build experiment owns optimization/LTO choices and cleans its binaries', async t => {
  const f=await fixture(t);
  const result=f.run(['bench-wasm-build','--strict','--','--opt=Os','--lto=on','--binaryen=off','--','a file.md']);
  assert.equal(result.status,0,result.stderr);
  const calls=await f.calls(), compiles=calls.filter(call=>call.tool==='clang');
  assert.equal(compiles.length,2); // O2 reference plus the selected candidate
  assert.ok(compiles[0].args.includes('-O2'));
  assert.ok(!compiles[0].args.includes('-flto'));
  assert.ok(compiles[1].args.includes('-Os'));
  assert.ok(compiles[1].args.includes('-flto'));
  assert.ok(compiles.every(call=>call.args.includes('-Werror')));
  assert.deepEqual(calls.find(call=>call.tool==='node').args.slice(-1),['a file.md']);
  assert.deepEqual((await readdir(f.dir)).filter(name=>name.startsWith('mausmark-wasm-bench.')),[]);
});

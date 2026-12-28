import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import test from 'node:test';
import {browserConfigurations, parseBrowserNames, runtimeFiles} from './browser/harness.mjs';

const run = args => spawnSync(process.execPath, ['benchmark/browser/run.mjs', ...args], {
  cwd: new URL('../', import.meta.url), encoding: 'utf8',
});

test('browser benchmark help does not launch a driver or require builds', () => {
  const result = run(['--help']);
  assert.equal(result.status, 0, result.stderr);
  assert.match(result.stdout, /--browsers=chrome,safari,firefox/);
});

for (const args of [['--wat'], ['--samples=0'], ['--samples=NaN'], ['--samples=101'],
  ['--browsers=chromium'], ['--workloads=unknown'], ['--targets=other'], ['--modes=paint'],
  ['--targets=example', '--modes=demo']]) {
  test(`browser benchmark rejects invalid options: ${args.join(' ')}`, () => {
    const result = run(args);
    assert.notEqual(result.status, 0);
    assert.doesNotMatch(result.stdout, /Chrome:|Safari:|Firefox:/);
  });
}

test('shared browser harness has unique explicit routes for runtime and regression cases', () => {
  const routes = new Map(runtimeFiles);
  assert.equal(routes.size, runtimeFiles.length);
  assert.equal(routes.get('/web/renderer.js'), 'web/renderer.js');
  assert.equal(routes.get('/test/browser/web-cases.js'), 'test/browser/web-cases.js');
  assert.equal(routes.has('/package.json'), false);
  assert.equal(routes.has('/npm/package.json'), false);
});

test('STP is a distinct opt-in browser with its own bundled driver and capability', () => {
  const stp = browserConfigurations.find(browser => browser.id === 'stp');
  assert.equal(stp.name, 'Safari Technology Preview');
  assert.equal(stp.executable, '/Applications/Safari Technology Preview.app/Contents/MacOS/safaridriver');
  assert.equal(stp.env, 'STPDRIVER');
  assert.equal(stp.capabilities.browserName, 'Safari Technology Preview');
  assert.equal(stp.optIn, true);
  assert.deepEqual(parseBrowserNames('chrome,stp'), ['chrome', 'stp']);
  assert.throws(() => parseBrowserNames('chrome,other'), /Invalid --browsers/);
});

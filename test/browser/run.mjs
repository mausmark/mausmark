import {parseBrowserNames, runBrowsers} from './harness.mjs';

const requireBrowser = process.argv.includes('--require-browser');
let names;
for (const arg of process.argv.slice(2)) {
  if (arg.startsWith('--browsers=')) names = parseBrowserNames(arg.slice('--browsers='.length));
  else if (arg !== '--require-browser') throw new Error('Usage: node test/browser/run.mjs [--require-browser] [--browsers=chrome,safari,firefox,stp]');
}
const result = await runBrowsers({names, requireBrowser, async runPage(driver, name) {
  const result = await driver.executeAsync(`
    const done = arguments[arguments.length - 1];
    if (!window.browserTests) { done({error: 'browser test page did not initialize'}); return; }
    window.browserTests.then(done, error => done({error: String(error)}));
  `);
  if (result?.error) throw new Error(result.error);
  if (!Array.isArray(result?.results) || !result.results.length) throw new Error('browser returned no test results');
  for (const test of result.results) {
    if (test.passed === true) console.log(`  PASS ${test.name}`);
    else console.error(`  FAIL ${test.name}\n    ${test.error}`);
  }
  const passed = result.results.filter(test => test.passed === true).length;
  console.log(`${name}: ${passed} passed, ${result.results.length - passed} failed`);
  if (passed !== result.results.length) throw new Error('browser tests failed');
}});
process.exitCode = result.ok ? 0 : 1;

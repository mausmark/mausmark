import {createHash} from 'node:crypto';
import {execFileSync} from 'node:child_process';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {dirname, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {cpus, release} from 'node:os';
import {parseBrowserNames, runBrowsers, runtimeFiles} from '../../test/browser/harness.mjs';

const root = fileURLToPath(new URL('../../', import.meta.url));
const options = {browsers: undefined, workloads: ['small', 'medium', 'mobydick'], targets: ['web', 'example'],
  samples: 7, modes: undefined, output: 'benchmark/results/browser.json'};
for (const arg of process.argv.slice(2)) {
  if (arg === '--help') {
    console.log('Usage: node benchmark/browser/run.mjs [--browsers=chrome,safari,firefox,stp] [--workloads=small,medium,mobydick] [--targets=web,example] [--modes=parse,dom,attached,layout,demo] [--samples=7] [--output=path]');
    process.exit(0);
  }
  const match = /^--(browsers|workloads|targets|modes|samples|output)=(.+)$/.exec(arg);
  if (!match) throw new Error(`Unknown option: ${arg} (see --help)`);
  const [, key, value] = match;
  options[key] = key === 'samples' ? Number(value) : key === 'output' ? value : value.split(',');
}
if (options.browsers) options.browsers = parseBrowserNames(options.browsers.join(','));
for (const [key, allowed] of Object.entries({workloads: ['small', 'medium', 'mobydick'],
  targets: ['web', 'example'], modes: ['parse', 'dom', 'attached', 'layout', 'demo']})) {
  if (options[key]?.some(value => !allowed.includes(value))) throw new Error(`Invalid --${key}`);
}
if (!Number.isSafeInteger(options.samples) || options.samples < 1 || options.samples > 100) throw new Error('--samples must be 1–100');
if (options.modes?.every(mode => mode === 'demo') && !options.targets.includes('web')) {
  throw new Error('The demo mode requires --targets=web');
}

const paths = ['benchmark/browser/index.html', 'benchmark/browser/suite.js', 'benchmark/fixtures/browser.md',
  'test/cases/mobydick.md', 'web/renderer.js', 'web/refs.js', 'web/abi.js', 'web/mausmark.wasm'];
const files = [...runtimeFiles.filter(([route]) => route !== '/'),
  ['/', 'benchmark/browser/index.html'], ...paths.map(path => [`/${path}`, path])];
const hashes = {};
for (const path of new Set([...files.map(([, path]) => path), 'benchmark/browser/run.mjs',
  'test/browser/harness.mjs', 'test/browser/webdriver.mjs'])) {
  hashes[path] = createHash('sha256').update(await readFile(resolve(root, path))).digest('hex');
}
const git = args => execFileSync('git', args, {cwd: root, encoding: 'utf8'}).trim();
const report = {schemaVersion: 1, timestamp: new Date().toISOString(), revision: git(['rev-parse', 'HEAD']),
  gitStatus: git(['status', '--short']), environment: {platform: process.platform, arch: process.arch,
    os: release(), cpu: cpus()[0]?.model, node: process.version}, options, hashes, browsers: []};
const result = await runBrowsers({files, names: options.browsers, requireBrowser: true,
  async runPage(driver, name, capabilities, pageURL) {
    await driver.command('POST', '/timeouts', {script: 180000});
    const browser = {name, headless: !name.startsWith('Safari'), capabilities, cases: []};
    report.browsers.push(browser);
    for (const workload of options.workloads) for (const dialect of [0, 1]) for (const target of options.targets) {
      if (options.modes?.every(mode => mode === 'demo') && (target !== 'web' || dialect !== 0)) continue;
      // Fresh page/instance for each workload, dialect and target. No concurrent timing.
      await driver.navigate(pageURL);
      const data = await driver.executeAsync(`
        const config = arguments[0], done = arguments[arguments.length - 1];
        window.browserBench.then(module => module.run(config)).then(done, error => done({error: String(error), stack: error.stack}));
      `, [{target, workload, dialect, samples: options.samples, modes: options.modes}], 185000);
      if (data?.error) {
        browser.error = `${target}/${workload}/${dialect}: ${data.error}`;
        throw new Error(`${browser.error}\n${data.stack || ''}`);
      }
      if (!data?.results?.length) throw new Error('Browser returned no benchmark results');
      browser.cases.push(data);
      for (const row of data.results) console.log(`  ${target}/${workload}/${dialect === 0 ? 'markdown' : 'commonmark'}/${row.mode}: ${row.medianMs.toFixed(3)} ms/doc (${row.minMs.toFixed(3)}–${row.maxMs.toFixed(3)})`);
    }
  },
});
report.status = result;
const output = resolve(root, options.output);
await mkdir(dirname(output), {recursive: true});
await writeFile(output, JSON.stringify(report, null, 2) + '\n');
console.log(`Results: ${output}`);
process.exitCode = result.ok ? 0 : 1;

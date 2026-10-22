import {spawn} from 'node:child_process';
import {constants} from 'node:fs';
import {access, readFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {createServer as createSocketServer} from 'node:net';
import {delimiter, join} from 'node:path';
import {setTimeout as delay} from 'node:timers/promises';
import {WebDriver} from './webdriver.mjs';
import {cachedChrome} from './chrome.mjs';

const requireBrowser = process.argv.includes('--require-browser');
if (process.argv.slice(2).some(arg => arg !== '--require-browser')) {
  throw new Error('Usage: node test/browser/run.mjs [--require-browser]');
}

const browsers = [
  {name: 'Chrome', executable: 'chromedriver', env: 'CHROMEDRIVER', capabilities: {
    browserName: 'chrome', 'goog:chromeOptions': {args: ['--headless=new', '--disable-dev-shm-usage']},
  }},
  {name: 'Safari', executable: 'safaridriver', env: 'SAFARIDRIVER', capabilities: {browserName: 'safari'}},
  {name: 'Firefox', executable: 'geckodriver', env: 'GECKODRIVER', capabilities: {
    browserName: 'firefox', 'moz:firefoxOptions': {args: ['-headless']},
  }},
];

async function executable(browser) {
  if (browser.name === 'Chrome') {
    const options = browser.capabilities['goog:chromeOptions'];
    if (process.env.CHROME_BINARY) {
      await access(process.env.CHROME_BINARY, constants.X_OK);
      options.binary = process.env.CHROME_BINARY;
    } else if (!process.env.CHROMEDRIVER) {
      const cached = await cachedChrome();
      if (cached) {
        options.binary = cached.binary;
        return cached.driver;
      }
    }
  }
  const override = process.env[browser.env];
  const candidates = override ? [override] : (process.env.PATH || '').split(delimiter).map(dir => join(dir, browser.executable));
  if (!override && process.platform === 'darwin' && browser.name === 'Safari') candidates.push('/usr/bin/safaridriver');
  for (const candidate of candidates) {
    try {
      await access(candidate, constants.X_OK);
      return candidate;
    } catch {}
  }
  if (override) throw new Error(`${browser.env} is not executable: ${override}`);
  return null;
}

function listen(server) {
  return new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(0, '127.0.0.1', () => {
      server.removeListener('error', reject);
      resolve(server.address().port);
    });
  });
}

function close(server) {
  return new Promise((resolve, reject) => server.close(error => error ? reject(error) : resolve()));
}

// Explicit routes keep the server limited to this harness and shipped runtime.
const files = new Map([
  ['/','test/browser/index.html'],
  ...['test/browser/suite.js', 'test/browser/source-cases.js', 'test/browser/dom-cases.js', 'dom-example.js',
    'reference-matching.js', 'dist/browser.js', 'dist/core.js', 'dist/abi.js', 'dist/mausmark.wasm']
    .map(path => [`/${path}`, path]),
]);
const root = new URL('../../', import.meta.url);
const server = createServer(async (req, res) => {
  const file = files.get(req.url);
  if (req.method !== 'GET' || !file) {
    res.writeHead(404).end();
    return;
  }
  try {
    const bytes = await readFile(new URL(file, root));
    const type = file.endsWith('.wasm') ? 'application/wasm' : file.endsWith('.html') ? 'text/html' : 'text/javascript';
    res.writeHead(200, {'Content-Type': type, 'Cache-Control': 'no-store'}).end(bytes);
  } catch (error) {
    res.writeHead(500).end(String(error));
  }
});

async function run(browser, path, pageURL) {
  // Drivers require a port argument; reserve an ephemeral port until launch.
  const socket = createSocketServer();
  const port = await listen(socket);
  await close(socket);
  const args = browser.name === 'Chrome' ? [`--port=${port}`] : ['--port', String(port)];
  const child = spawn(path, args, {stdio: ['ignore', 'pipe', 'pipe']});
  let log = '', spawnError;
  const record = data => { log = (log + data).slice(-8000); };
  child.stdout.on('data', record);
  child.stderr.on('data', record);
  child.on('error', error => { spawnError = error; });
  const exited = new Promise(resolve => child.once('close', resolve));
  const driver = new WebDriver(`http://127.0.0.1:${port}`);
  let failed = false;
  try {
    const deadline = Date.now() + 15000;
    while (true) {
      if (spawnError) throw spawnError;
      if (child.exitCode !== null || child.signalCode !== null) throw new Error('driver exited before becoming ready');
      try {
        if ((await driver.status()).ready) break;
      } catch {}
      if (Date.now() >= deadline) throw new Error('driver did not become ready within 15 seconds');
      await delay(100);
    }
    await driver.start(browser.capabilities);
    await driver.navigate(pageURL);
    const result = await driver.executeAsync(`
      const done = arguments[arguments.length - 1];
      if (!window.browserTests) { done({error: 'browser test page did not initialize'}); return; }
      window.browserTests.then(done, error => done({error: String(error)}));
    `);
    if (result?.error) throw new Error(result.error);
    if (!Array.isArray(result?.results) || result.results.length === 0) throw new Error('browser returned no test results');
    for (const test of result.results) {
      if (test.passed === true) console.log(`  PASS ${test.name}`);
      else {
        failed = true;
        console.error(`  FAIL ${test.name}\n    ${test.error}`);
      }
    }
    const passed = result.results.filter(test => test.passed === true).length;
    console.log(`${browser.name}: ${passed} passed, ${result.results.length - passed} failed`);
  } catch (error) {
    failed = true;
    console.error(`${browser.name}: ERROR ${error.message}\n${log.trim()}`);
  } finally {
    try {
      await driver.close();
    } catch (error) {
      failed = true;
      console.error(`${browser.name}: session cleanup failed: ${error.message}`);
    }
    child.kill('SIGTERM');
    const timer = setTimeout(() => child.kill('SIGKILL'), 2000);
    try { await exited; } finally { clearTimeout(timer); }
  }
  return !failed;
}

let found = 0, failed = 0;
try {
  const port = await listen(server);
  for (const browser of browsers) {
    try {
      const path = await executable(browser);
      if (!path) {
        console.log(`${browser.name}: SKIP (${browser.executable} not found)`);
        continue;
      }
      found++;
      console.log(`${browser.name}: ${path}`);
      if (!await run(browser, path, `http://127.0.0.1:${port}/`)) failed++;
    } catch (error) {
      failed++;
      console.error(`${browser.name}: ERROR ${error.message}`);
    }
  }
} finally {
  await close(server);
}
if (found === 0) console.log('No WebDriver executables found. Install a driver or set CHROMEDRIVER, SAFARIDRIVER, or GECKODRIVER.');
process.exitCode = failed > 0 || (requireBrowser && found === 0) ? 1 : 0;

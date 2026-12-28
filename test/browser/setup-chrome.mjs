import {execFile} from 'node:child_process';
import {constants, createWriteStream} from 'node:fs';
import {access, mkdir, mkdtemp, rename, rm} from 'node:fs/promises';
import {dirname, join} from 'node:path';
import {Readable} from 'node:stream';
import {pipeline} from 'node:stream/promises';
import {promisify} from 'node:util';
import {chromeInstallation} from './chrome.mjs';

const exec = promisify(execFile);
if (process.argv.length !== 2) throw new Error('Usage: npm --prefix npm run setup:chrome (version is pinned in test/browser/chrome-version.json)');
const installation = await chromeInstallation();
const {version, platform, directory, chrome, driver} = installation;

async function verify(directory) {
  for (const relative of [chrome, driver]) {
    const path = join(directory, relative);
    await access(path, constants.X_OK);
    const {stdout} = await exec(path, ['--version'], {timeout: 15000});
    if (stdout.match(/\d+\.\d+\.\d+\.\d+/)?.[0] !== version) {
      throw new Error(`Expected ${version} from ${path}, got ${stdout.trim()}`);
    }
  }
}

async function install() {
  try {
    await access(directory);
    await verify(directory);
    console.log(`Using cached Chrome + ChromeDriver ${version} (${platform})`);
    return;
  } catch (error) {
    if (error.code !== 'ENOENT') throw error;
  }

  const response = await fetch(`https://googlechromelabs.github.io/chrome-for-testing/${version}.json`, {
    signal: AbortSignal.timeout(30000),
  });
  if (!response.ok) throw new Error(`Chrome for Testing metadata: HTTP ${response.status}`);
  const metadata = await response.json();
  if (metadata.version !== version) throw new Error('Chrome for Testing metadata version mismatch');
  // Resolve both archives from the same exact-version manifest before downloading.
  const downloads = ['chrome', 'chromedriver'].map(name => {
    const entry = metadata.downloads?.[name]?.find(entry => entry.platform === platform);
    if (!entry) throw new Error(`No ${name} ${version} download for ${platform}`);
    return {name, url: entry.url};
  });
  await mkdir(dirname(directory), {recursive: true});
  const stage = await mkdtemp(join(dirname(directory), '.download-'));
  try {
    for (const {name, url} of downloads) {
      console.log(`Downloading ${name} ${version} (${platform})`);
      const response = await fetch(url, {signal: AbortSignal.timeout(300000)});
      if (!response.ok) throw new Error(`${name} download: HTTP ${response.status}`);
      const archive = join(stage, `${name}.zip`);
      await pipeline(Readable.fromWeb(response.body), createWriteStream(archive));
      await exec('unzip', ['-q', archive, '-d', stage], {timeout: 120000});
      await rm(archive);
    }
    await verify(stage);
    try {
      await rename(stage, directory);
    } catch (error) {
      // A concurrent setup may have finished the same pair first.
      if (!['EEXIST', 'ENOTEMPTY'].includes(error.code)) throw error;
      await verify(directory);
    }
    console.log(`Installed Chrome + ChromeDriver ${version} in ${directory}`);
  } finally {
    await rm(stage, {recursive: true, force: true});
  }
}

await install();

import {constants} from 'node:fs';
import {access, readFile} from 'node:fs/promises';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

export async function chromeInstallation() {
  const platforms = {darwin: {arm64: 'mac-arm64', x64: 'mac-x64'}, linux: {arm64: 'linux-arm64', x64: 'linux64'}};
  const platform = platforms[process.platform]?.[process.arch];
  if (!platform) throw new Error(`Chrome for Testing setup does not support ${process.platform}/${process.arch}`);
  const {version} = JSON.parse(await readFile(new URL('./chrome-version.json', import.meta.url), 'utf8'));
  if (!/^\d+\.\d+\.\d+\.\d+$/.test(version)) throw new Error('Invalid pinned Chrome version');
  const directory = fileURLToPath(new URL(`../../.browser-cache/chrome/${version}/${platform}`, import.meta.url));
  const chrome = process.platform === 'darwin'
    ? `chrome-${platform}/Google Chrome for Testing.app/Contents/MacOS/Google Chrome for Testing`
    : `chrome-${platform}/chrome`;
  return {version, platform, directory, chrome, driver: `chromedriver-${platform}/chromedriver`};
}

export async function cachedChrome() {
  const installation = await chromeInstallation();
  const binary = join(installation.directory, installation.chrome);
  const driver = join(installation.directory, installation.driver);
  try {
    await access(binary, constants.X_OK);
    await access(driver, constants.X_OK);
  } catch (error) {
    if (error.code === 'ENOENT') return null;
    throw error;
  }
  return {binary, driver};
}

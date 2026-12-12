import { execFile } from 'node:child_process';
import { fileURLToPath } from 'node:url';

const cli = fileURLToPath(new URL('../mausmark', import.meta.url));

export function runCli(label, flags, markdown) {
  return new Promise((resolve, reject) => {
    let inputError;
    const child = execFile(cli, flags, { encoding: 'buffer', maxBuffer: 1 << 24 },
      (err, stdout, stderr) => {
        const failure = err ?? inputError;
        if (!failure) return resolve(stdout.toString());
        const reason = failure.signal ?? (typeof failure.code === 'number' ? `exit ${failure.code}` : failure.code);
        const detail = stderr?.toString().trim() || failure.message;
        reject(new Error(`${label}: mausmark failed (${reason}): ${detail}`));
      });
    // An early CLI exit can also break the pipe. Prefer the process diagnostic.
    child.stdin.on('error', err => { inputError = err; });
    child.stdin.end(markdown);
  });
}

export async function pool(items, limit, fn) {
  const results = new Array(items.length);
  let next = 0;
  await Promise.all(Array.from({ length: Math.min(limit, items.length) }, async () => {
    for (let i = next++; i < items.length; i = next++) results[i] = await fn(items[i]);
  }));
  return results;
}

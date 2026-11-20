import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import test from 'node:test';

const root = fileURLToPath(new URL('../', import.meta.url));

test('layers link as minimal unity roots without unrelated implementations', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'mausmark-layers-'));
  const roots = {
    base: [],
    contract: ['parser.h'],
    document: ['parser.h', 'document.c'],
    parser: ['parser.h', 'document.c', 'parser.c'],
    html: ['parser.h', 'document.c', 'render.c'],
    formatter: ['parser.h', 'document.c', 'formatter.c'],
    os: ['os.h', 'os.c'],
  };
  try {
    for (const [name, includes] of Object.entries(roots)) {
      const source = join(dir, `root-${name}.c`);
      await writeFile(source, ['base.h', ...includes].map(file => `#include "${file}"\n`).join('') +
        '\nint main(void) { return 0; }\n');
      // OS services use the platform's GNU/POSIX feature declarations on Linux.
      execFileSync(process.env.CC || 'clang', [name === 'os' ? '-std=gnu11' : '-std=c11', '-ffreestanding', '-Wall', '-Wextra',
        '-Werror', '-Wno-unused-function', '-Isrc', source, '-o', join(dir, name)], {cwd: root});
    }
  } finally {
    await rm(dir, {recursive: true, force: true});
  }
});

test('core includes only its own lower layers and freestanding headers', async () => {
  const allowed = {
    'base.h': ['stdint.h', 'stddef.h', 'arm_neon.h', 'wasm_simd128.h'],
    'abi.h': [],
    'parser.h': ['abi.h'],
    'document.c': [],
    'parser.c': ['unicode_classification.inc'],
    'render.c': ['html_entities.inc', 'unicode_fold.inc'],
    'formatter.c': ['unicode_width.inc'],
    'os.h': [],
    'os.c': ['sys/mman.h', 'sys/stat.h', 'fcntl.h', 'unistd.h', 'errno.h'],
  };
  for (const [file, headers] of Object.entries(allowed)) {
    const source = await readFile(new URL(`../src/${file}`, import.meta.url), 'utf8');
    for (const match of source.matchAll(/^\s*#\s*include\s*[<"]([^>"]+)[>"]/gm)) {
      assert.ok(headers.includes(match[1]), `${file}: unexpected dependency ${match[1]}`);
    }
  }
});

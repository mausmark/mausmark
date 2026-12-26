// Gate the actual npm WASM artifact, using reproducible offline compression.
import { readFileSync } from 'node:fs';
import { createHash } from 'node:crypto';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { gzipSync, brotliCompressSync, constants } from 'node:zlib';

export function checkWasmSize(bytes, budget) {
    if (!WebAssembly.validate(bytes)) throw new Error('artifact is not valid WebAssembly');
    for (const kind of ['raw', 'gzip', 'brotli']) {
        if (!Number.isSafeInteger(budget[kind]) || budget[kind] <= 0)
            throw new Error(`invalid ${kind} size budget`);
    }
    const sizes = {
        raw: bytes.length,
        gzip: gzipSync(bytes, { level: 9 }).length,
        brotli: brotliCompressSync(bytes, { params: {
            [constants.BROTLI_PARAM_QUALITY]: 11,
            [constants.BROTLI_PARAM_MODE]: constants.BROTLI_MODE_GENERIC,
        } }).length,
    };
    const exceeded = Object.keys(sizes).filter(kind => sizes[kind] > budget[kind]);
    return { sizes, exceeded };
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    try {
        const artifact = readFileSync(new URL('../dist/mausmark.wasm', import.meta.url));
        const budget = JSON.parse(readFileSync(new URL('./wasm-size-budget.json', import.meta.url), 'utf8'));
        const { sizes, exceeded } = checkWasmSize(artifact, budget);
        console.log(`dist/mausmark.wasm SHA-256: ${createHash('sha256').update(artifact).digest('hex')}`);
        console.log(`Node ${process.version}, zlib ${process.versions.zlib}, Brotli ${process.versions.brotli}`);
        console.log('Size in bytes (gzip level 9 / Brotli quality 11):');
        for (const [kind, size] of Object.entries(sizes))
            console.log(`  ${kind}: ${size} / ${budget[kind]}${exceeded.includes(kind) ? ' EXCEEDED' : ''}`);
        if (exceeded.length) {
            console.error('WASM size budget exceeded. Investigate the build before changing test/wasm-size-budget.json.');
            process.exitCode = 1;
        }
    } catch (error) {
        console.error(`WASM size check failed: ${error.message}`);
        process.exitCode = 1;
    }
}

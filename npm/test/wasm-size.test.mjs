import test from 'node:test';
import assert from 'node:assert/strict';
import { checkWasmSize } from './wasm_size.mjs';

const wasm = Uint8Array.from([0, 97, 115, 109, 1, 0, 0, 0]);
const generous = { raw: 1000, gzip: 1000, brotli: 1000 };

test('WASM size check reports deterministic compression sizes', () => {
    const result = checkWasmSize(wasm, generous);
    assert.equal(result.sizes.raw, wasm.length);
    assert.ok(result.sizes.gzip > 0);
    assert.ok(result.sizes.brotli > 0);
    assert.deepEqual(result.exceeded, []);
    assert.deepEqual(checkWasmSize(wasm, generous), result);
});

test('each size budget is enforced, with exact equality allowed', () => {
    const { sizes } = checkWasmSize(wasm, generous);
    assert.deepEqual(checkWasmSize(wasm, sizes).exceeded, []);
    for (const kind of Object.keys(sizes)) {
        const budget = { ...sizes, [kind]: sizes[kind] - 1 };
        assert.deepEqual(checkWasmSize(wasm, budget).exceeded, [kind]);
    }
    assert.deepEqual(checkWasmSize(wasm, { raw: 1, gzip: 1, brotli: 1 }).exceeded,
        ['raw', 'gzip', 'brotli']);
});

test('invalid WASM and invalid budgets fail closed', () => {
    assert.throws(() => checkWasmSize(new Uint8Array(), generous), /not valid WebAssembly/);
    for (const value of [undefined, 0, -1, 1.5, '1000', Infinity]) {
        assert.throws(() => checkWasmSize(wasm, { ...generous, gzip: value }), /invalid gzip size budget/);
    }
});

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import test from 'node:test';

const root = new URL('../', import.meta.url);
const script = 'tools/check-test-registration.awk';
const audit = input => spawnSync('awk', ['-f', script], {
  cwd: root, input, encoding: 'utf8',
});

test('native test declarations are all registered, including the syntax header', () => {
  const result = spawnSync('awk', ['-f', script, 'test/test.c', 'test/markdown-syntax.h'], {
    cwd: root, encoding: 'utf8',
  });
  assert.equal(result.status, 0, result.stdout + result.stderr);
});

test('registration audit accepts TEST macros and hand-written test functions', () => {
  const result = audit('TEST(first) {\n}\nstatic int test_second(void) {\n}\n' +
    '    failed += test_first();\n    failed += test_second();\n');
  assert.equal(result.status, 0, result.stdout + result.stderr);
});

for (const [name, input, message] of [
  ['missing', 'TEST(first) {\n}\n', /missing: first/],
  ['duplicate call', 'TEST(first) {\n}\nfailed += test_first();\nfailed += test_first();\n', /duplicate call: first/],
  ['duplicate declaration', 'TEST(first) {\n}\nTEST(first) {\n}\nfailed += test_first();\n', /duplicate declaration: first/],
  ['unknown', 'TEST(first) {\n}\nfailed += test_first();\nfailed += test_other();\n', /unknown: other/],
  ['empty', '', /empty declarations or registrations/],
]) {
  test(`registration audit rejects ${name}`, () => {
    const result = audit(input);
    assert.equal(result.status, 1, result.stdout + result.stderr);
    assert.match(result.stdout, message);
  });
}

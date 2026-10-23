import {createParser} from 'mausmark';
import {sourceCases} from './source-cases.js';
import {domCases} from './dom-cases.js';
import {webCases} from './web-cases.js';

export async function run() {
  const parser = await createParser();
  const results = [];
  const assert = {
    equal(actual, expected) {
      if (actual !== expected) throw new Error(`expected ${JSON.stringify(expected)}, got ${JSON.stringify(actual)}`);
    },
    deepEqual(actual, expected) {
      this.equal(JSON.stringify(actual), JSON.stringify(expected));
    },
  };
  function test(name, body) {
    try {
      body();
      results.push({name, passed: true});
    } catch (error) {
      results.push({name, passed: false, error: String(error)});
    }
  }
  sourceCases(test, assert, parser);
  domCases(test, assert, parser);
  await webCases(test, assert);
  return results;
}

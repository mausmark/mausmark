import assert from 'node:assert/strict';
import {createServer} from 'node:http';
import test from 'node:test';
import {WebDriver} from './browser/webdriver.mjs';

async function endpoint(t, handler) {
  const server = createServer(async (req, res) => {
    let body = '';
    for await (const chunk of req) body += chunk;
    const reply = handler(req.method, req.url, body ? JSON.parse(body) : undefined);
    res.writeHead(reply.status || 200, {'Content-Type': 'application/json'});
    res.end(JSON.stringify({value: reply.value}));
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => new Promise(resolve => server.close(resolve)));
  return new WebDriver(`http://127.0.0.1:${server.address().port}`);
}

test('WebDriver sends the W3C session, navigation, script and cleanup commands', async t => {
  const calls = [];
  const driver = await endpoint(t, (method, path, body) => {
    calls.push({method, path, body});
    if (path === '/status') return {value: {ready: true}};
    if (path === '/session') return {value: {sessionId: 'test-session', capabilities: {browserName: 'chrome'}}};
    // Script results are arbitrary JSON, even an object with an "error" field.
    if (path.endsWith('/execute/async')) return {value: {error: 'test fixture failure'}};
    return {value: null};
  });
  assert.deepEqual(await driver.status(), {ready: true});
  assert.deepEqual(await driver.start({browserName: 'chrome'}), {browserName: 'chrome'});
  await driver.navigate('http://127.0.0.1:1234/');
  assert.deepEqual(await driver.executeAsync('arguments[1](arguments[0])', ['value']), {error: 'test fixture failure'});
  await driver.close();
  await driver.close(); // no second DELETE
  assert.deepEqual(calls, [
    {method: 'GET', path: '/status', body: undefined},
    {method: 'POST', path: '/session', body: {capabilities: {alwaysMatch: {browserName: 'chrome'}}}},
    {method: 'POST', path: '/session/test-session/timeouts', body: {script: 30000, pageLoad: 30000, implicit: 0}},
    {method: 'POST', path: '/session/test-session/url', body: {url: 'http://127.0.0.1:1234/'}},
    {method: 'POST', path: '/session/test-session/execute/async', body: {script: 'arguments[1](arguments[0])', args: ['value']}},
    {method: 'DELETE', path: '/session/test-session', body: undefined},
  ]);
});

test('WebDriver reports protocol errors with the command and driver message', async t => {
  const driver = await endpoint(t, () => ({status: 500, value: {
    error: 'session not created', message: 'browser executable not found',
  }}));
  await assert.rejects(driver.start({browserName: 'firefox'}), /POST \/session: session not created: browser executable not found/);
  await driver.close();
  assert.throws(() => driver.navigate('http://localhost/'), /session has not started/);
});

test('a session can still be deleted if timeout configuration fails', async t => {
  let deleted = false;
  const driver = await endpoint(t, (method, path) => {
    if (path === '/session') return {value: {sessionId: 'partial'}};
    if (path.endsWith('/timeouts')) return {status: 500, value: {error: 'unknown error', message: 'timeout setup failed'}};
    if (method === 'DELETE') deleted = true;
    return {value: null};
  });
  await assert.rejects(driver.start({browserName: 'safari'}), /timeout setup failed/);
  await driver.close();
  assert.equal(deleted, true);
  assert.equal(driver.sessionId, null);
});

test('long-running benchmark scripts can override the HTTP timeout', async () => {
  const driver = new WebDriver('http://localhost');
  driver.sessionId = 'benchmark';
  let observed;
  driver.request = async (...args) => { observed = args; return 'result'; };
  assert.equal(await driver.executeAsync('script', ['config'], 185000), 'result');
  assert.deepEqual(observed, ['POST', '/session/benchmark/execute/async', {script: 'script', args: ['config']}, 185000]);
});

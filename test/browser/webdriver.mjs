// The W3C WebDriver subset needed by the browser suite. No element lookup,
// actions, Selenium server, or third-party client is required.
export class WebDriver {
  constructor(url) {
    this.url = url;
    this.sessionId = null;
  }

  async request(method, path, body, timeout = 65000) {
    const response = await fetch(new URL(path, this.url), {
      method,
      headers: {'Content-Type': 'application/json'},
      body: body === undefined ? undefined : JSON.stringify(body),
      signal: AbortSignal.timeout(timeout),
    });
    const {value} = await response.json();
    if (!response.ok) {
      throw new Error(`WebDriver ${method} ${path}: ${value?.error || response.status}: ${value?.message || response.statusText}`);
    }
    return value;
  }

  status() {
    return this.request('GET', '/status', undefined, 1000);
  }

  async start(capabilities) {
    const value = await this.request('POST', '/session', {capabilities: {alwaysMatch: capabilities}});
    this.sessionId = value.sessionId;
    if (!this.sessionId) throw new Error('WebDriver did not return a session ID');
    await this.command('POST', '/timeouts', {script: 30000, pageLoad: 30000, implicit: 0});
    return value.capabilities;
  }

  command(method, path, body, timeout) {
    if (!this.sessionId) throw new Error('WebDriver session has not started');
    return this.request(method, `/session/${encodeURIComponent(this.sessionId)}${path}`, body, timeout);
  }

  navigate(url) {
    return this.command('POST', '/url', {url});
  }

  executeAsync(script, args = [], timeout) {
    return this.command('POST', '/execute/async', {script, args}, timeout);
  }

  async close() {
    if (!this.sessionId) return;
    try {
      await this.command('DELETE', '');
    } finally {
      this.sessionId = null;
    }
  }
}

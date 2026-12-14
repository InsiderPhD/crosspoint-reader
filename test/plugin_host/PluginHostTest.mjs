// Node test for the shared browser plugin host (src/network/html/js/plugin-host.js),
// adapted from CrossInk's test/plugin_host. Run test/run_plugin_host_test.sh.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';

const context = vm.createContext({ setInterval: () => 1, confirm: () => true });
context.window = context;
vm.runInContext(
  fs.readFileSync(new URL('../../src/network/html/js/plugin-host.js', import.meta.url), 'utf8'),
  context
);
const host = context.CrossPoint;
let calls = [];
let replies = [];
context.fetch = async (url, init) => {
  calls.push({ url, body: init?.body && init.headers?.['Content-Type'] === 'application/json' ? JSON.parse(init.body) : init?.body });
  const reply = replies.shift();
  return { ok: !(reply && reply.httpError), status: (reply && reply.httpError) || 200, json: async () => reply };
};

// Staged GET fetch: a HEAD probe (no total), then 2MB segments resumed at the
// device's byte count until complete.
replies = [{ total: 0 }, { status: 200, bytes: 5, complete: false }, { status: 206, bytes: 8, complete: true }];
assert.equal((await host.fetchToSd('fixture', 'https://example.test/book', '/book')).bytes, 8);
assert.equal(calls[0].body.probe, true);
assert.equal(calls[1].body.offset, 0);
assert.equal(calls[2].body.offset, 5);

// A segment that makes no progress fails instead of looping.
replies = [{ total: 0 }, { status: 200, bytes: 0, complete: false }];
await assert.rejects(() => host.fetchToSd('fixture', 'https://example.test/book', '/book'));

// A device error status rejects with the device's message.
replies = [{ httpError: 403, error: 'plugin system disabled' }];
await assert.rejects(() => host.relay('fixture', 'GET', 'https://example.test/', {}, ''), /403: plugin system disabled/);

// A POST fetch is sent once, and a failure carries the device's result.
calls = [];
replies = [{ status: 500, complete: false, error: 'http', bytes: 0 }];
await assert.rejects(
  () => host.fetchToSd('fixture', 'https://example.test/api', '/out.json', {}, { method: 'post', body: '{}' }),
  (err) => err.result && err.result.status === 500
);
assert.equal(calls.length, 1);
assert.equal(calls[0].body.method, 'POST');

// Plugin and action names never resolve inherited Object.prototype members.
host.registerAction('__proto__', 'refresh', () => ({ updated: true }));
assert.equal(Object.getPrototypeOf(host._actions), null);
assert.equal(Object.getPrototypeOf(host._actions.__proto__), null);
replies = [{ id: 3, action: 'toString', args: {} }, { ok: true }];
calls = [];
await host._pollJobs();
assert.equal(calls.at(-1).url, '/api/plugin-jobs/complete');
assert.equal(calls.at(-1).body.ok, false);
assert.match(calls.at(-1).body.result.error, /unknown action/);

// Cookies from a relay response merge into an existing Cookie header.
assert.equal(
  host.cookiesFrom({ headers: [['Set-Cookie', 'a=1; Path=/'], ['set-cookie', 'b=2']] }, 'a=0; c=3'),
  'a=1; c=3; b=2'
);

// An async renderer failure shows the error card, not an unhandled rejection.
const container = { appendChild() {}, replaceChildren(...children) { this.children = children; } };
context.document = {
  getElementById: () => container,
  createElement: (kind) => (kind === 'script' ? {} : { style: {}, replaceChildren: container.replaceChildren }),
  body: {
    appendChild(script) {
      host.registerPlugin(async () => {
        throw new Error('fixture rejection');
      });
      script.onload();
    }
  }
};
let rendered;
container.appendChild = (value) => {
  rendered = value;
};
replies = [[{ name: 'fixture', title: 'Fixture' }]];
assert.equal(await context.loadPlugins(null), true);
assert.equal(rendered.children[1].textContent, 'Failed to load plugin.');

// loadPlugins resolves to false when the list is not a list, and runs
// beforeLoad once, before the first plugin that matches the mount.
replies = [{ error: 'out of memory' }];
assert.equal(await context.loadPlugins(null), false);
let preloads = 0;
replies = [[{ name: 'a', mount: 'files' }, { name: 'b', mount: 'settings' }, { name: 'c', mount: 'files' }]];
assert.equal(await context.loadPlugins('files', async () => { preloads++; }), true);
assert.equal(preloads, 1);
replies = [[{ name: 'b', mount: 'settings' }]];
await context.loadPlugins('files', async () => { preloads++; });
assert.equal(preloads, 1);

// A device error carries its status and JSON answer, with upstream's message.
// The Plugin Hub falls back to /api/fetch on "/api/relay 502" or "large bodies
// need /api/fetch"; other plugins test err.status.
replies = [{ httpError: 502, error: 'relay failed; large bodies need /api/fetch' }];
await assert.rejects(
  () => host.relay('fixture', 'GET', 'https://example.test/catalog.json', {}, ''),
  (err) =>
    err.status === 502 &&
    err.result.error === 'relay failed; large bodies need /api/fetch' &&
    err.message === '/api/relay 502: relay failed; large bodies need /api/fetch'
);
replies = [{ httpError: 403, error: 'this feature is built into the firmware; the plugin is not needed' }];
await assert.rejects(() => host.writeFile('fixture', '/x', ''), (err) => err.status === 403 && /^\/api\/plugin-fs 403: /.test(err.message));

// A completion the device rejects for good (4xx: the job was recycled) is
// dropped; a 5xx or a transport error is kept and sent again on the next poll.
host._pendingCompletion = { id: 9, ok: true, result: {} };
replies = [{ httpError: 404, error: 'no such running job' }];
assert.equal(await host._sendCompletion(), true);
assert.equal(host._pendingCompletion, null);
host._pendingCompletion = { id: 10, ok: true, result: {} };
replies = [{ httpError: 503, error: 'busy' }];
assert.equal(await host._sendCompletion(), false);
assert.deepEqual(host._pendingCompletion, { id: 10, ok: true, result: {} });
host._pendingCompletion = null;

console.log(
  'Plugin host tests passed: staged fetch, POST fetch, errors, action isolation, cookies, async render failure, ' +
    'loader result, error status, completion retry.'
);

import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';

const coreSource = fs.readFileSync(new URL('../userscript/15-core.js', import.meta.url), 'utf8');
const apiSource = fs.readFileSync(new URL('../userscript/20-api.js', import.meta.url), 'utf8');

function load(overrides = {}) {
  const context = { console, Promise, URL, setTimeout, clearTimeout, ...overrides };
  context.globalThis = context;
  vm.runInNewContext(coreSource, context, { filename: '15-core.js' });
  vm.runInNewContext(apiSource, context, { filename: '20-api.js' });
  return { api: context.SorceryParaTranz.api, context };
}

test('core and API attach through globalThis and expose the reduced surface', () => {
  const { api, context } = load();
  assert.equal(context.SorceryParaTranz.api, api);
  assert.equal(typeof api.createClient, 'function');
  for (const name of ['request', 'listStrings', 'iterStrings', 'searchByKey', 'updateString', 'updateStrings']) {
    assert.equal(api[name], undefined, name);
  }
});

test('createClient binds the project and keeps native numeric row IDs and fields', async () => {
  const { client, calls } = nativeEditor();
  const result = await client.saveStringAsCurrentUser(12, '新');
  assert.equal(client.projectId, 14173);
  assert.deepEqual(calls.map(call => [call.path, call.method]), [
    ['/projects/14173/strings/12', 'GET'], ['/projects/14173/strings/12', 'PUT'],
  ]);
  assert.deepEqual(JSON.parse(JSON.stringify(calls[1].body)), { translation: '新' });
  assert.equal('key' in calls[1].body, false);
  assert.equal('original' in calls[1].body, false);
  assert.equal('context' in calls[1].body, false);
  assert.equal(result.uid, 42);
  assert.equal(result.writebackReceipt.user.id, 42);
  assert.equal(result.writebackReceipt.accountName, 'reviewer');
});

function nativeEditor({ before, after, failure } = {}) {
  const calls = [];
  const vm = { user: { id: 42, username: 'reviewer' }, $req: {
    async get(path) {
      calls.push({ method: 'GET', path });
      return { id: 12, translation: '旧', stage: 1, key: 'story.root', original: 'Source', context: 'Context', ...before };
    },
    async put(path, body) {
      calls.push({ method: 'PUT', path, body });
      if (failure) throw failure;
      return { id: 12, translation: '新', uid: 42, user: vm.user, ...after };
    },
  } };
  const page = {
    location: new URL('https://paratranz.cn/projects/14173/strings'),
    document: { querySelector: selector => selector === '.string-editor' ? { __vue__: vm } : null },
  };
  const { api } = load({ unsafeWindow: page, GM_getValue: () => 'other-account-token',
    fetch: () => assert.fail('Token fetch used during native save'),
    GM_xmlhttpRequest: () => assert.fail('Token GM request used during native save'),
  });
  return { client: api.createClient(14173), calls, vm, page };
}

test('fileStrings preserves the online key, original, context and native ID', async () => {
  const rows = [{ id: 12, key: 'story.root', original: 'Source', context: 'Context', translation: '旧' }];
  const files = [{ id: 9, name: 'Sorcery2/Sorcery2.csv.json' }];
  const { api } = load({ GM_getValue: () => 'test-token', fetch: async (url, init) => {
    assert.equal(init.headers.Authorization, 'Bearer test-token');
    assert.equal(init.method, 'GET');
    assert.equal(init.redirect, 'error');
    if (url === 'https://paratranz.cn/api/projects/14173/files') return { ok: true, json: async () => files };
    assert.equal(url, 'https://paratranz.cn/api/projects/14173/files/9/translation');
    return { ok: true, json: async () => ({ data: rows }) };
  } });
  const client = api.createClient(14173);
  assert.equal(await client.files(), files);
  const result = await client.fileStrings(9);
  assert.equal(result[0].id, 12);
  assert.equal(typeof result[0].id, 'number');
  assert.deepEqual(result[0], rows[0]);
});

test('token storage uses the original GM key and core owns normalization', () => {
  const stored = new Map([['sorcery-paratranz-token', 'Bearer saved-token']]);
  const { context } = load({
    GM_getValue: (key, fallback) => stored.has(key) ? stored.get(key) : fallback,
    GM_setValue: (key, value) => stored.set(key, value),
  });
  const { core } = context.SorceryParaTranz;
  assert.equal(core.readToken(), 'saved-token');
  core.writeToken('  Bearer new-token  ');
  assert.equal(stored.get('sorcery-paratranz-token'), 'new-token');
  assert.equal(core.readToken(), 'new-token');
});

test('native save requires the ParaTranz project and account and reads reviewed rows without writing', async () => {
  const { client, page, vm, calls } = nativeEditor({ before: { stage: 5 } });
  page.location = new URL('https://example.invalid/projects/14173/strings');
  await assert.rejects(() => client.saveStringAsCurrentUser(12, '新'), /登录 ParaTranz/);
  page.location = new URL('https://paratranz.cn/projects/14174/strings');
  await assert.rejects(() => client.saveStringAsCurrentUser(12, '新'), /登录 ParaTranz/);
  page.location.pathname = '/projects/14173/strings';
  const account = vm.user;
  vm.user = null;
  await assert.rejects(() => client.saveStringAsCurrentUser(12, '新'), /登录 ParaTranz/);
  assert.deepEqual(calls, []);
  vm.user = account;
  await assert.rejects(() => client.saveStringAsCurrentUser(12, '新'), /已审核/);
  assert.deepEqual(calls.map(call => call.method), ['GET']);
});

test('native save checks attribution and never retries an uncertain PUT', async () => {
  for (const after of [{ uid: null, user: null }, { uid: 43 }, { operation: 'import' }, { translation: '别的译文' }]) {
    const { client, calls } = nativeEditor({ after });
    await assert.rejects(() => client.saveStringAsCurrentUser(12, '新'), { code: 'attribution-unverified', uncertain: true });
    assert.deepEqual(calls.map(call => call.method), ['GET', 'PUT']);
  }
  const { client, calls } = nativeEditor({ failure: new TypeError('connection lost') });
  await assert.rejects(() => client.saveStringAsCurrentUser(12, '新'), { code: 'uncertain-result', uncertain: true });
  assert.deepEqual(calls.map(call => call.method), ['GET', 'PUT']);
});

test('GM transport remains pinned to ParaTranz when fetch is unavailable', async () => {
  let request;
  const { api } = load({ GM_xmlhttpRequest: options => {
    request = options;
    options.onload({ status: 200, response: [{ id: 7, key: 'x' }] });
  } });
  const rows = await api.createClient(14173).fileStrings(4);
  assert.deepEqual(JSON.parse(JSON.stringify(rows)), [{ id: 7, key: 'x' }]);
  assert.equal(typeof rows[0].id, 'number');
  assert.equal(request.url, 'https://paratranz.cn/api/projects/14173/files/4/translation');
  assert.equal(request.redirect, 'error');
  assert.equal(request.responseType, 'json');
});

test('HTTP and response format errors are retained without retrying via GM', async () => {
  let response = { ok: false, status: 401 };
  const { api } = load({ fetch: async () => response, GM_xmlhttpRequest: () => assert.fail('unexpected GM retry') });
  const client = api.createClient(14173);
  await assert.rejects(() => client.fileStrings(9), { status: 401, message: /填写 ParaTranz Token/ });
  response = { ok: true, json: async () => ({ unexpected: [] }) };
  await assert.rejects(() => client.fileStrings(9), /列表格式有误/);
});

test('network failure uses GM for reads and cancellation aborts that transport', async () => {
  let aborted = 0;
  const started = Promise.withResolvers();
  const controller = new AbortController();
  const { api } = load({ fetch: async () => { throw new TypeError('network failure'); }, GM_xmlhttpRequest: init => {
    started.resolve(init);
    return { abort: () => { aborted++; init.onabort(); } };
  }, GM_getValue: () => 'token' });
  const client = api.createClient(14173);
  const read = client.fileStrings(9, { signal: controller.signal });
  const options = await started.promise;
  assert.equal(options.headers.Authorization, 'Bearer token');
  controller.abort();
  options.onload({ status: 200, response: [] });
  await assert.rejects(read, { name: 'AbortError' });
  await assert.rejects(client.fileStrings(9, { signal: controller.signal }), { name: 'AbortError' });
  assert.equal(aborted, 1);
});

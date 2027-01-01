import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';

const source = fs.readFileSync(new URL('../userscript/20-api.js', import.meta.url), 'utf8');
const coreSource = fs.readFileSync(new URL('../userscript/15-core.js', import.meta.url), 'utf8');

const endpoint = 'https://paratranz.cn/api/projects/14173';
const response = value => ({ ok: true, json: async () => value });
function load(overrides = {}) {
  const context = { console, URL, Promise, setTimeout, clearTimeout, location: { pathname: '/projects/14173/strings' }, ...overrides };
  context.window = context;
  vm.runInNewContext(coreSource, context);
  vm.runInNewContext(source, context);
  return context.SorceryParaTranz.api;
}

test('native session verifies ordinary edits and sends each PUT once, even on uncertain results', async () => {
  const user = { id: 42, username: 'reviewer', nickname: '校对者' };
  for (const override of [{}, { user: undefined, uid: undefined }, { user: { id: 99 }, uid: 99 }, { operation: 'import' }, null]) {
    const calls = [];
    const api = load({ fetch: assert.fail, GM_xmlhttpRequest: assert.fail });
    api.setToken('different-account-token');
    const session = {
      currentUserIdentity: () => user,
      async requestAsCurrentUser(path, init) {
        calls.push([init.method, path, init.body]);
        if (init.method === 'GET') return { id: 12, translation: '旧译文', stage: 1 };
        if (!override) throw new TypeError('network failure');
        return { id: 12, translation: '新译文', uid: user.id, user, operation: 'edit', ...override };
      },
    };
    if (override && !Object.keys(override).length) {
      const item = { id: 12, original: 'Source', context: 'Context', translation: '新译文' };
      const result = await api.saveStringAsCurrentUser(item, undefined, session);
      assert.partialDeepStrictEqual(result.writebackReceipt, { user: { id: 42 }, accountName: 'reviewer' });
    } else {
      const code = override ? 'attribution-unverified' : 'uncertain-result';
      await assert.rejects(api.saveStringAsCurrentUser(12, '新译文', session), { code, uncertain: true });
    }
    const path = '/projects/14173/strings/12';
    assert.deepEqual(structuredClone(calls), [['GET', path, undefined], ['PUT', path, { translation: '新译文' }]]);
  }
});

test('native and GM reads follow the SPA project and use the saved token on ParaTranz only', async t => {
  for (const fallback of [false, true]) {
    const location = { pathname: '/projects/999/files' };
    const rows = [{ id: 12, key: 'native', original: 'Source', translation: '译文', stage: 3 }];
    const page = { getItem: () => 'page-token' };
    const gm = t.mock.fn(options => options.onload({ status: 200, responseText: JSON.stringify(rows) }));
    const fetch = t.mock.fn(async () => {
      if (fallback) throw new TypeError('Failed to fetch');
      return response(rows);
    });
    const api = load({ location, fetch, GM_xmlhttpRequest: gm, sessionStorage: page, localStorage: page,
      baseUrl: 'https://example.test/api', GM_getValue: key => key === 'sorcery-paratranz-token' ? 'Bearer gm-token' : '' });
    location.pathname = '/projects/14173/strings';
    assert.equal(api.projectId, 14173);
    const result = fallback ? await api.listStrings(9, { page: 1, pageSize: 10 }) : await api.fileStrings(9);
    assert.deepEqual(structuredClone(result), rows);
    await assert.rejects(api.request('https://example.test/steal'), /Only ParaTranz API URLs are allowed/);
    assert.equal(fetch.mock.callCount(), 1);
    assert.equal(gm.mock.callCount(), Number(fallback));
    const [url, init] = fetch.mock.calls[0].arguments;
    const expected = { url: endpoint + '/files/9/translation', method: 'GET', headers: { Authorization: 'Bearer gm-token' } };
    assert.partialDeepStrictEqual({ url, ...init }, expected);
    if (fallback) assert.partialDeepStrictEqual(gm.mock.calls[0].arguments[0], expected);
  }
});

test('only remembered tokens persist after Bearer normalization', () => {
  const stored = new Map([['sorcery-paratranz-token', 'old']]);
  const api = load({ GM_setValue: stored.set.bind(stored), GM_deleteValue: stored.delete.bind(stored) });
  api.setToken('Bearer session-token', false);
  assert.equal(api.token, 'session-token');
  assert.equal(stored.size, 0);
  api.setToken('Bearer remembered-token', true);
  assert.equal(api.token, 'remembered-token');
  assert.deepEqual([...stored], [['sorcery-paratranz-token', 'remembered-token']]);
});

test('missing and expired tokens have distinct project-specific errors', async () => {
  for (const [token, message] of [['', /未保存.*Token/], ['expired', /Token 无效或已过期/]]) {
    const api = load({ fetch: async (_, init) => {
      if (token) assert.equal(init.headers.Authorization, 'Bearer expired');
      return { ok: false, status: 401, text: async () => '{"message":"Unauthorized"}' };
    } });
    assert.equal(api.token, '');
    if (token) api.setToken(token);
    await assert.rejects(api.fileStrings(9), error => error.status === 401 && /项目 14173/.test(error.message) && message.test(error.message));
  }
});

test('editor and batch PUT preserve identity fields, empty translations and stage-only reviews', async () => {
  const calls = [];
  const api = load({ fetch: async (url, init) => {
    const body = JSON.parse(init.body);
    assert.equal(init.method, 'PUT');
    assert.equal(init.headers['Content-Type'], 'application/json');
    calls.push([url, body]);
    return response(body.items ? body.items.map(item => item.id) : { id: Number(url.split('/').pop()), ...body });
  } });
  api.setToken('save-token');
  const fields = { key: 'fight.ogre', original: 'the Ogre', context: 'scene', translation: '叶' };
  assert.deepEqual(await api.updateString(12, '完整句子'), { id: 12, translation: '完整句子' });
  await api.updateString({ stringId: 13, translation: '叶' });
  await api.updateString({ id: 14, fileId: 77, ...fields });
  await api.reviewString({ rowId: 21, translation: '审核句' }, 2);
  await api.updateString({ csv_id: 23 }, '');
  await api.reviewString({ string_id: 24 }, 0);
  await api.updateStrings([{ stringId: 21, translation: '叶一' }, { id: 22, translation: '叶二', stage: 3 }]);
  const path = endpoint + '/strings';
  assert.deepEqual(calls, [
    [path + '/12', { translation: '完整句子' }], [path + '/13', { translation: '叶' }], [path + '/14', fields],
    [path + '/21', { translation: '审核句', stage: 2 }], [path + '/23', { translation: '' }], [path + '/24', { stage: 0 }],
    [path, { op: 'edit', items: [{ id: 21, translation: '叶一' }, { id: 22, translation: '叶二', stage: 3 }] }],
  ]);
});

test('partial and malformed approvals report exact successful and failed occurrences', async () => {
  const items = [{ id: 31, translation: '甲' }, { id: 32, translation: '乙' }];
  const api = load({ fetch: async () => response([32, 31]) });
  assert.deepEqual(await api.updateStrings(items), [32, 31]);
  await assert.rejects(load({ fetch: assert.fail }).updateStrings([{ id: 31 }, { stringId: '31' }]), /duplicate string IDs/);
  for (const batch of [true, false]) {
    for (const value of batch ? [[31], []] : [null, {}, { ids: [31] }, [999], ['31'], [31, 31]]) {
      const client = load({ fetch: async () => response(value) });
      const request = batch ? client.updateStrings(items) : client.updateString(31, '甲');
      await assert.rejects(request, error => {
        assert.ok(error instanceof client.ParaTranzWritebackError);
        assert.equal(error.code, batch ? 'partial-success' : 'invalid-response');
        assert.equal(error.uncertain, !batch);
        assert.deepEqual([...error.successfulIds], batch ? value : []);
        assert.deepEqual([...error.failedIds], batch ? [31, 32].slice(value.length) : [31]);
        return true;
      });
    }
  }
});

test('network failure and GM timeout leave writes uncertain without retries', async t => {
  for (const timeout of [false, true]) {
    const fetch = t.mock.fn(async () => { throw new TypeError('Failed to fetch'); });
    const gm = t.mock.fn(options => options.ontimeout());
    const api = load({ fetch: timeout ? undefined : fetch, GM_xmlhttpRequest: gm });
    const pending = timeout ? api.reviewString(31, 2) : api.updateString(31, '甲');
    await assert.rejects(pending, error => {
      assert.partialDeepStrictEqual(error, { code: 'uncertain-result', uncertain: true });
      assert.deepEqual([...error.failedIds], [31]);
      assert.match(error.message, /可能已经保存/);
      return true;
    });
    assert.deepEqual([fetch.mock.callCount(), gm.mock.callCount()], timeout ? [0, 1] : [1, 0]);
  }
});

for (const phase of ['before', 'fetch', 'fetch parse', 'GM', 'GM parse']) {
  test('read cancellation at ' + phase + ' suppresses retries and deferred parsing', async () => {
    const controller = new AbortController();
    const { signal } = controller;
    const scheduled = [];
    const calls = [];
    const payload = { status: 200, responseText: '[{"id":1}]' };
    let request;
    const api = load({
      setTimeout: callback => scheduled.push(callback),
      JSON: { parse: assert.fail, stringify: JSON.stringify },
      fetch: phase.startsWith('GM') ? undefined : async (_, init) => {
        calls.push('fetch');
        assert.equal(init.signal, signal);
        if (phase === 'fetch') {
          controller.abort();
          throw Object.assign(new Error('aborted'), { name: 'AbortError' });
        }
        return { ok: true, text: async () => payload.responseText, json: assert.fail };
      },
      GM_xmlhttpRequest(options) {
        calls.push('GM');
        request = options;
        if (phase === 'GM parse') options.onload(payload);
        return { abort: () => calls.push('abort') };
      },
    });
    if (phase === 'before') controller.abort();
    const pending = api.fileStrings(9, { signal });
    if (phase.endsWith('parse')) {
      for (let i = 0; i < 20 && !scheduled.length; i++) await Promise.resolve();
      assert.equal(scheduled.length, 1);
    }
    controller.abort();
    if (phase === 'GM') request.onload(payload);
    scheduled.forEach(callback => callback());
    await assert.rejects(pending, { name: 'AbortError' });
    if (phase === 'GM') assert.deepEqual(calls, ['GM', 'abort']);
    if (phase === 'before') assert.deepEqual(calls, []);
    if (phase.startsWith('fetch')) assert.deepEqual(calls, ['fetch']);
  });
}

test('search resolves API wrappers and iteration pages once per file until cancelled', async t => {
  const controller = new AbortController();
  const rows = Array.from({ length: 11 }, (_, id) => ({ id, key: 'dialogue.' + id }));
  const fetch = t.mock.fn(async (url, init) => {
    if (url.endsWith('/files')) return response({ results: [{ id: 7, name: 'a.csv' }] });
    if (init.signal) assert.equal(init.signal, controller.signal);
    return response({ data: rows });
  });
  const api = load({ fetch });
  const found = await api.searchByKey('DIALOGUE.5');
  assert.deepEqual(Array.from(found, hit => hit.file.name), ['a.csv']);
  const ids = [];
  for await (const row of api.iterStrings(9, { page: 2, pageSize: 3, maxPages: 2 })) ids.push(row.id);
  assert.deepEqual(ids, [3, 4, 5, 6, 7, 8]);
  assert.equal(fetch.mock.callCount(), 3);
  const iterator = api.iterStrings(10, { signal: controller.signal });
  assert.equal((await iterator.next()).value.id, 0);
  controller.abort();
  await assert.rejects(iterator.next(), { name: 'AbortError' });
  assert.equal(fetch.mock.callCount(), 4);
});

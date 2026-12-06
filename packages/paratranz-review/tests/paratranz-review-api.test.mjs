import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';

const source = fs.readFileSync(new URL('../userscript/20-api.js', import.meta.url), 'utf8');
const coreSource = fs.readFileSync(new URL('../userscript/15-core.js', import.meta.url), 'utf8');

function load(overrides = {}) {
  const calls = [];
  const context = {
    console,
    URL,
    Promise,
    setTimeout,
    clearTimeout,
    location: { pathname: '/projects/14173/strings' },
    ...overrides,
  };
  context.window = context;
  context.globalThis = context;
  vm.runInNewContext(coreSource, context, { filename: '15-core.js' });
  vm.runInNewContext(source, context, { filename: '20-api.js' });
  return { api: context.SorceryParaTranz.api, calls, context };
}

function sessionFixture({ putResponse, networkFailure } = {}) {
  const calls = [];
  const user = { id: 42, username: 'reviewer', nickname: '校对者' };
  const session = {
    currentUserIdentity: () => user,
    async requestAsCurrentUser(path, init) {
      calls.push({ path, ...init });
      if (init.method === 'PUT') {
        if (networkFailure) throw new TypeError('network failure');
        return { id: 12, translation: '新译文', uid: user.id, user, operation: 'edit', ...putResponse };
      }
      return { id: 12, translation: '旧译文', stage: 1 };
    },
  };
  const { api } = load({
    fetch: () => { throw new Error('token transport must not be used'); },
    GM_xmlhttpRequest: () => { throw new Error('GM transport must not be used'); },
  });
  api.setToken('different-account-token');
  return { api, calls, user, session };
}

test('API reads native rows without SOURCE proof loaders, callbacks or extra requests', async () => {
  let reads = 0;
  const rows = [{ id: 12, key: 'native', original: 'Source', translation: '译文', stage: 3 }];
  const { api } = load({
    SorceryParaTranzReviewProof: { createLoader() { throw new Error('obsolete proof path called'); } },
    fetch: async () => { reads += 1; return { ok: true, status: 200, json: async () => rows }; },
  });
  assert.equal(JSON.stringify(await api.fileStrings(17)), JSON.stringify(rows));
  assert.equal(reads, 1);
  for (const method of ['importReviewProof', 'clearReviewProof', 'getReviewProofStatus',
    'onReviewProofChange', 'getReviewProofRowStatus', 'sourceAdmissionQuery', 'refreshSourceAdmission']) {
    assert.equal(api[method], undefined, method);
  }
});

test('current-user writeback uses the native session and verifies a new attributed ordinary edit', async () => {
  const { api, calls, user, session } = sessionFixture();
  const result = await api.saveStringAsCurrentUser({ id: 12, translation: '新译文', original: 'Source', context: 'Context' }, undefined, session);
  assert.deepEqual(calls.map(({ method, path }) => [method, path]), [
    ['GET', '/projects/14173/strings/12'],
    ['PUT', '/projects/14173/strings/12'],
  ]);
  assert.equal(JSON.stringify(calls[1].body), JSON.stringify({ translation: '新译文' }));
  assert.equal(result.writebackReceipt.user.id, user.id);
  assert.equal(result.writebackReceipt.accountName, 'reviewer');
});

test('current-user writeback rejects missing, foreign and import authorship', async () => {
  for (const putResponse of [
    { user: undefined, uid: undefined },
    { user: { id: 99, username: 'someone-else' }, uid: 99 },
    { operation: 'import' },
  ]) {
    const { api, calls, session } = sessionFixture({ putResponse });
    await assert.rejects(() => api.saveStringAsCurrentUser(12, '新译文', session), error => error.uncertain && error.code === 'attribution-unverified');
    assert.equal(calls.filter(call => call.method === 'PUT').length, 1);
  }
});

test('current-user writeback never resends an uncertain session PUT', async () => {
  const { api, calls, session } = sessionFixture({ networkFailure: true });
  await assert.rejects(() => api.saveStringAsCurrentUser(12, '新译文', session), error => error.uncertain && error.code === 'uncertain-result');
  assert.equal(calls.filter(call => call.method === 'PUT').length, 1);
});

test('default API project follows a SPA transition from another project', async () => {
  const location = { pathname: '/projects/999/files' };
  let request;
  const { api } = load({ location, fetch: async url => {
    request = url;
    return { ok: true, json: async () => [] };
  } });
  location.pathname = '/projects/14173/strings';
  await api.fileStrings(9);
  assert.equal(api.projectId, 14173);
  assert.equal(request, 'https://paratranz.cn/api/projects/14173/files/9/translation');
});

test('detects project id from ParaTranz URL without a token', () => {
  const { api } = load();
  assert.equal(api.projectId, 14173);
  assert.equal(api.token, '');
});

test('uses same-origin-capable fetch and the translation endpoint', async () => {
  const { api } = load({
    fetch: async (url, init) => {
      assert.equal(url, 'https://paratranz.cn/api/projects/14173/files/9/translation');
      assert.equal(init.method, 'GET');
      assert.equal(init.headers.Authorization, 'Bearer test-token');
      return { ok: true, json: async () => ({ data: [{ id: 1, key: 'hello', translation: '你好' }] }) };
    },
  });
  api.setToken('Bearer test-token');
  const rows = await api.fileStrings(9);
  assert.deepEqual(rows, [{ id: 1, key: 'hello', translation: '你好' }]);
});

test('fileStrings forwards AbortController signal without retrying an aborted fetch through GM', async () => {
  const controller = new AbortController();
  let gmCalls = 0;
  const { api } = load({
    fetch: async (_url, init) => {
      assert.equal(init.signal, controller.signal);
      controller.abort();
      throw Object.assign(new Error('aborted'), { name: 'AbortError' });
    },
    GM_xmlhttpRequest: () => { gmCalls += 1; },
  });

  await assert.rejects(() => api.fileStrings(9, { signal: controller.signal }), error => error?.name === 'AbortError');
  assert.equal(gmCalls, 0);
});

test('falls back to GM_xmlhttpRequest for cross-origin/network failures', async () => {
  let gmCall;
  const { api } = load({
    fetch: async () => { throw new TypeError('Failed to fetch'); },
    GM_xmlhttpRequest: options => {
      gmCall = options;
      options.onload({ status: 200, responseText: JSON.stringify([{ id: 3, key: 'x' }]) });
    },
  });
  api.setToken('gm-token');
  const rows = await api.listStrings(4, { page: 1, pageSize: 10 });
  assert.equal(gmCall.method, 'GET');
  assert.match(gmCall.url, /\/projects\/14173\/files\/4\/translation$/);
  assert.equal(gmCall.headers.Authorization, 'Bearer gm-token');
  assert.equal(JSON.stringify(rows), JSON.stringify([{ id: 3, key: 'x' }]));
});

test('reads token from GM_getValue only, never page storage', async () => {
  const { api } = load({
    sessionStorage: { getItem: () => 'page-token' },
    localStorage: { getItem: () => 'page-token' },
    GM_getValue: key => key === 'sorcery-paratranz-token' ? 'Bearer gm-token' : '',
    fetch: async (_url, init) => {
      assert.equal(init.headers.Authorization, 'Bearer gm-token');
      return { ok: true, json: async () => [] };
    },
  });
  await api.listStrings(1);
});

test('setToken respects remember false and true while normalizing Bearer', () => {
  const stored = [];
  const deleted = [];
  const { api } = load({
    GM_setValue: (key, value) => stored.push([key, value]),
    GM_deleteValue: key => deleted.push(key),
  });
  api.setToken('Bearer session-token', false);
  assert.equal(api.token, 'session-token');
  assert.deepEqual(stored, []);
  assert.deepEqual(deleted, ['sorcery-paratranz-token']);

  api.setToken('Bearer remembered-token', true);
  assert.equal(api.token, 'remembered-token');
  assert.deepEqual(stored, [['sorcery-paratranz-token', 'remembered-token']]);
});

test('reports a missing token visibly for project 14173 when ParaTranz rejects the request', async () => {
  const { api } = load({
    fetch: async () => ({ ok: false, status: 401, text: async () => JSON.stringify({ message: 'Unauthorized' }) }),
  });
  await assert.rejects(
    () => api.fileStrings(9),
    error => error?.status === 401 && /项目 14173/.test(error.message) && /未保存.*Token/.test(error.message),
  );
});

test('reports an invalid or expired token visibly for project 14173', async () => {
  const { api } = load({
    fetch: async (_url, init) => {
      assert.equal(init.headers.Authorization, 'Bearer expired-token');
      return { ok: false, status: 401, text: async () => JSON.stringify({ message: 'Unauthorized' }) };
    },
  });
  api.setToken('expired-token');
  await assert.rejects(
    () => api.fileStrings(9),
    error => error?.status === 401 && /项目 14173/.test(error.message) && /Token 无效或已过期/.test(error.message),
  );
});

test('updates one translation with the per-string editor PUT', async () => {
  let request;
  const { api } = load({
    fetch: async (url, init) => {
      request = { url, init };
      return { ok: true, json: async () => ({ id: 12, translation: '完整句子' }) };
    },
  });
  api.setToken('save-token');
  const result = await api.updateString(12, '完整句子');
  assert.equal(request.url, 'https://paratranz.cn/api/projects/14173/strings/12');
  assert.equal(request.init.method, 'PUT');
  assert.equal(request.init.headers['Content-Type'], 'application/json');
  assert.deepEqual(JSON.parse(request.init.body), { translation: '完整句子' });
  assert.deepEqual(result, { id: 12, translation: '完整句子' });
});

test('accepts stringId aliases when saving a mapped occurrence', async () => {
  let request;
  const { api } = load({
    fetch: async (url, init) => {
      request = { url, init };
      return { ok: true, json: async () => ({ id: 13, translation: '叶' }) };
    },
  });
  await api.updateString({ stringId: 13, translation: '叶' });
  assert.equal(request.url, 'https://paratranz.cn/api/projects/14173/strings/13');
  assert.deepEqual(JSON.parse(request.init.body), { translation: '叶' });
});

test('per-string editor PUT preserves StringItem identity fields when supplied', async () => {
  let request;
  const { api } = load({
    fetch: async (url, init) => {
      request = { url, init };
      return { ok: true, json: async () => ({ id: 14, translation: '叶' }) };
    },
  });
  await api.updateString({ id: 14, key: 'fight.ogre', original: 'the Ogre', fileId: 77, context: 'scene', translation: '叶' });
  assert.deepEqual(JSON.parse(request.init.body), {
    key: 'fight.ogre', original: 'the Ogre', translation: '叶', context: 'scene',
  });
});

test('review uses the per-string editor PUT while explicit batch remains available', async () => {
  const requests = [];
  const { api } = load({
    fetch: async (url, init) => {
      requests.push({ url, init });
      const body = JSON.parse(init.body);
      if (url.endsWith('/strings')) return { ok: true, json: async () => body.items.map(item => item.id) };
      return { ok: true, json: async () => ({ id: Number(url.split('/').pop()), ...body }) };
    },
  });
  await api.reviewString({ rowId: 21, translation: '审核句' }, 2);
  await api.updateStrings([
    { stringId: 21, translation: '叶一' },
    { id: 22, translation: '叶二', stage: 3 },
  ]);
  assert.equal(requests[0].url, 'https://paratranz.cn/api/projects/14173/strings/21');
  assert.deepEqual(JSON.parse(requests[0].init.body), { translation: '审核句', stage: 2 });
  assert.equal(requests[1].url, 'https://paratranz.cn/api/projects/14173/strings');
  assert.deepEqual(JSON.parse(requests[1].init.body), {
    op: 'edit', items: [{ id: 21, translation: '叶一' }, { id: 22, translation: '叶二', stage: 3 }],
  });
});

test('single-item updates preserve empty translations and stage-only reviews', async () => {
  const requests = [];
  const { api } = load({
    fetch: async (url, init) => {
      requests.push({ url, init });
      const body = JSON.parse(init.body);
      return { ok: true, json: async () => ({ id: Number(url.split('/').pop()), ...body }) };
    },
  });
  await api.updateString({ csv_id: 23 }, '');
  await api.reviewString({ string_id: 24 }, 0);
  assert.deepEqual(requests.map(request => request.url), [
    'https://paratranz.cn/api/projects/14173/strings/23',
    'https://paratranz.cn/api/projects/14173/strings/24',
  ]);
  assert.deepEqual(requests.map(request => JSON.parse(request.init.body)), [
    { translation: '' },
    { stage: 0 },
  ]);
});

test('rejects absolute URLs outside the ParaTranz API origin', async () => {
  const { api } = load({ fetch: async () => ({ ok: true, json: async () => [] }) });
  await assert.rejects(() => api.request('https://example.test/steal'), /Only ParaTranz API URLs are allowed/);
});

test('edit response must confirm every requested occurrence including empty success responses', async () => {
  for (const successIds of [[31], []]) {
    const { api } = load({ fetch: async () => ({ ok: true, json: async () => successIds }) });
    await assert.rejects(() => api.updateStrings([{ id: 31, translation: '甲' }, { id: 32, translation: '乙' }]), error => {
      assert.ok(error instanceof api.ParaTranzWritebackError);
      assert.equal(error.code, 'partial-success');
      assert.equal(error.uncertain, false);
      assert.deepEqual(Array.from(error.successfulIds), successIds);
      assert.deepEqual(Array.from(error.failedIds), successIds.length ? [32] : [31, 32]);
      return true;
    });
  }
});

test('per-string edit rejects malformed success responses and does not call them successful', async () => {
  for (const response of [null, {}, { ids: [31] }, [999], ['31'], [31, 31]]) {
    const { api } = load({ fetch: async () => ({ ok: true, json: async () => response }) });
    await assert.rejects(() => api.updateString(31, '甲'), error => {
      assert.equal(error.code, 'invalid-response');
      assert.equal(error.uncertain, true);
      assert.deepEqual(Array.from(error.successfulIds), []);
      assert.deepEqual(Array.from(error.failedIds), [31]);
      return true;
    });
  }
});

test('edit rejects duplicate target aliases before sending a request', async () => {
  let calls = 0;
  const { api } = load({ fetch: async () => { calls += 1; } });
  await assert.rejects(() => api.updateStrings([{ id: 31 }, { stringId: '31' }]), /duplicate string IDs/);
  assert.equal(calls, 0);
});

test('edit accepts an unordered complete success ID response', async () => {
  const { api } = load({ fetch: async () => ({ ok: true, json: async () => [32, 31] }) });
  assert.deepEqual(await api.updateStrings([{ id: 31 }, { id: 32 }]), [32, 31]);
});

test('network failure marks PUT outcome uncertain and never retries through GM', async () => {
  let fetchCalls = 0;
  let gmCalls = 0;
  const { api } = load({
    fetch: async () => { fetchCalls += 1; throw new TypeError('Failed to fetch'); },
    GM_xmlhttpRequest: () => { gmCalls += 1; },
  });
  await assert.rejects(() => api.updateString(31, '甲'), error => {
    assert.equal(error.code, 'uncertain-result');
    assert.equal(error.uncertain, true);
    assert.deepEqual(Array.from(error.failedIds), [31]);
    assert.match(error.message, /可能已经保存/);
    return true;
  });
  assert.equal(fetchCalls, 1);
  assert.equal(gmCalls, 0);
});

test('GM-only write timeout is uncertain and never retried', async () => {
  let calls = 0;
  const { api } = load({ GM_xmlhttpRequest: options => { calls += 1; options.ontimeout(); } });
  await assert.rejects(() => api.reviewString(31, 2), error => error.code === 'uncertain-result' && error.uncertain);
  assert.equal(calls, 1);
});

test('ignores a caller-supplied base URL so bearer tokens stay on ParaTranz', async () => {
  const { api } = load({
    baseUrl: 'https://example.test/api',
    fetch: async url => {
      assert.equal(url, 'https://paratranz.cn/api/projects/14173/files/1/translation');
      return { ok: true, json: async () => [] };
    },
  });
  await api.listStrings(1);
});

test('searchByKey traverses files and accepts data/results wrappers', async () => {
  const { api } = load({
    fetch: async url => {
      if (url.endsWith('/files')) return { ok: true, json: async () => ({ results: [{ id: 7, name: 'a.csv' }] }) };
      return { ok: true, json: async () => ({ data: [{ id: 5, key: 'dialogue.start', translation: '开场' }] }) };
    },
  });
  const found = await api.searchByKey('DIALOGUE');
  assert.equal(found.length, 1);
  assert.equal(found[0].file.name, 'a.csv');
});


test('GM file request aborts its transport and never parses a response delivered after cancellation', async () => {
  const controller = new AbortController();
  let requestOptions;
  let aborts = 0;
  let parses = 0;
  const { api } = load({
    fetch: undefined,
    JSON: { parse: value => { parses += 1; return JSON.parse(value); }, stringify: JSON.stringify },
    GM_xmlhttpRequest: options => {
      requestOptions = options;
      return { abort() { aborts += 1; options.onabort?.(); } };
    },
  });
  const pending = api.fileStrings(9, { signal: controller.signal });
  controller.abort();
  requestOptions.onload({ status: 200, responseText: '[{"id":1}]' });
  await assert.rejects(pending, error => error?.name === 'AbortError');
  await new Promise(resolve => setTimeout(resolve, 0));
  assert.equal(aborts, 1);
  assert.equal(parses, 0);
});

test('cancellation after GM onload but before deferred JSON parse skips parsing', async () => {
  const scheduled = [];
  const controller = new AbortController();
  let parses = 0;
  const { api } = load({
    fetch: undefined,
    setTimeout: callback => { scheduled.push(callback); return scheduled.length; },
    JSON: { parse: value => { parses += 1; return JSON.parse(value); }, stringify: JSON.stringify },
    GM_xmlhttpRequest: options => {
      options.onload({ status: 200, responseText: '[{"id":1}]' });
      return { abort() {} };
    },
  });
  const pending = api.fileStrings(9, { signal: controller.signal });
  controller.abort();
  scheduled.forEach(callback => callback());
  await assert.rejects(pending, error => error?.name === 'AbortError');
  assert.equal(parses, 0);
});

test('a pre-aborted read starts neither fetch nor GM transport', async () => {
  const controller = new AbortController();
  controller.abort();
  let calls = 0;
  const { api } = load({
    fetch: async () => { calls += 1; return { ok: true, json: async () => [] }; },
    GM_xmlhttpRequest: () => { calls += 1; },
  });
  await assert.rejects(api.fileStrings(9, { signal: controller.signal }), error => error?.name === 'AbortError');
  assert.equal(calls, 0);
});

test('iterStrings fetches a file once while respecting starting page and maxPages', async () => {
  let reads = 0;
  const { api } = load({ fetch: async () => {
    reads += 1;
    return { ok: true, json: async () => Array.from({ length: 11 }, (_, id) => ({ id })) };
  } });
  const ids = [];
  for await (const row of api.iterStrings(9, { page: 2, pageSize: 3, maxPages: 2 })) ids.push(row.id);
  assert.deepEqual(ids, [3, 4, 5, 6, 7, 8]);
  assert.equal(reads, 1);
});

test('iterStrings stops yielding cached rows when its signal is cancelled', async () => {
  const controller = new AbortController();
  const { api } = load({ fetch: async (_url, init) => {
    assert.equal(init.signal, controller.signal);
    return { ok: true, json: async () => [{ id: 1 }, { id: 2 }] };
  } });
  const iterator = api.iterStrings(9, { signal: controller.signal });
  assert.equal((await iterator.next()).value.id, 1);
  controller.abort();
  await assert.rejects(iterator.next(), error => error?.name === 'AbortError');
});


test('fetch cancellation before deferred parsing neither parses nor falls back to response.json', async () => {
  const scheduled = [];
  const controller = new AbortController();
  let parses = 0;
  let fallbackReads = 0;
  const { api } = load({
    setTimeout: callback => { scheduled.push(callback); return scheduled.length; },
    JSON: { parse: value => { parses += 1; return JSON.parse(value); }, stringify: JSON.stringify },
    fetch: async () => ({ ok: true, text: async () => '[{"id":1}]', json: async () => { fallbackReads += 1; return []; } }),
  });
  const pending = api.fileStrings(9, { signal: controller.signal });
  for (let i = 0; i < 20 && !scheduled.length; i += 1) await Promise.resolve();
  assert.equal(scheduled.length, 1, 'response text reached the deferred parse boundary');
  controller.abort();
  scheduled.forEach(callback => callback());
  await assert.rejects(pending, error => error?.name === 'AbortError');
  assert.equal(parses, 0);
  assert.equal(fallbackReads, 0);
});

// sorcery-paratranz-review:module=20-api
(function installParaTranzApi() {
  'use strict';

  const core = globalThis.SorceryParaTranz?.core
    || (typeof require === 'function' ? require('./15-core.js') : null);
  const ORIGIN = 'https://paratranz.cn';

  function positiveId(value, name) {
    const id = Number(value);
    if (!Number.isSafeInteger(id) || id < 1) throw new TypeError(`${name} must be a positive integer`);
    return id;
  }

  class ParaTranzApiError extends Error {
    constructor(message, status) {
      super(message);
      this.name = 'ParaTranzApiError';
      this.status = status;
    }
  }

  class ParaTranzWritebackError extends ParaTranzApiError {
    constructor(message, code, id, cause) {
      super(message);
      this.name = 'ParaTranzWritebackError';
      this.code = code;
      this.failedIds = [id];
      this.uncertain = true;
      this.cause = cause;
    }
  }

  function readError(status, token) {
    const message = status === 401 ? (token ? 'ParaTranz Token 无效或已过期。' : '请在设置中填写 ParaTranz Token。')
      : status === 403 ? 'ParaTranz Token 无权访问当前项目。' : `ParaTranz HTTP ${status}`;
    return new ParaTranzApiError(message, status);
  }

  function gmRead(gm, url, headers, signal) {
    return new Promise((resolve, reject) => {
      signal?.throwIfAborted();
      let request;
      const abort = () => {
        reject(signal.reason);
        request?.abort?.();
      };
      const finish = callback => value => {
        signal?.removeEventListener('abort', abort);
        if (!signal?.aborted) callback(value);
      };
      const fail = finish(reject);
      const done = finish(resolve);
      signal?.addEventListener('abort', abort, { once: true });
      try {
        request = gm({
          method: 'GET', url, headers, timeout: 30000, redirect: 'error', responseType: 'json',
          onload: response => {
            if (response.status >= 200 && response.status < 300) done(response.response);
            else fail(readError(response.status, headers.Authorization));
          },
          onerror: () => fail(new ParaTranzApiError('ParaTranz 请求失败。')),
          ontimeout: () => fail(new ParaTranzApiError('ParaTranz 请求超时。')),
          onabort: () => fail(new ParaTranzApiError('ParaTranz 请求已取消。')),
        });
      } catch (error) {
        fail(error);
      }
    });
  }

  function createClient(boundProjectId) {
    const project = positiveId(boundProjectId, 'projectId');
    const projectPath = `/projects/${project}`;
    const gm = typeof GM_xmlhttpRequest === 'function' ? GM_xmlhttpRequest : null;

    async function readRows(path, field, signal) {
      signal?.throwIfAborted();
      const url = ORIGIN + '/api' + projectPath + path;
      const headers = { Accept: 'application/json' };
      const token = core.readToken();
      if (token) headers.Authorization = `Bearer ${token}`;
      let response;
      if (typeof globalThis.fetch === 'function') {
        try {
          response = await globalThis.fetch(url, { method: 'GET', headers, signal, redirect: 'error' });
        } catch (error) {
          signal?.throwIfAborted();
          if (!gm || error?.name === 'AbortError') throw error;
        }
      }
      signal?.throwIfAborted();
      if (!response && !gm) throw new ParaTranzApiError('没有可用的 ParaTranz 请求通道。');
      if (response && !response.ok) throw readError(response.status, token);
      const data = response ? await response.json() : await gmRead(gm, url, headers, signal);
      signal?.throwIfAborted();
      const rows = Array.isArray(data) ? data : data?.[field] ?? data?.data;
      if (!Array.isArray(rows)) throw new ParaTranzApiError('ParaTranz 返回的列表格式有误。');
      return rows;
    }

    async function saveStringAsCurrentUser(id, translation) {
      const stringId = positiveId(id, 'stringId');
      if (typeof translation !== 'string') throw new TypeError('translation must be a string');
      const path = projectPath + '/strings/' + stringId;
      const page = typeof unsafeWindow === 'undefined' ? globalThis : unsafeWindow;
      const editor = () => page.document?.querySelector('.string-editor')?.__vue__;
      const user = vm => vm?.user || vm?.$store?.state?.user;
      const onProject = () => page.location?.origin === ORIGIN
        && page.location.pathname.startsWith(projectPath + '/');
      const vm = editor();
      const account = user(vm);
      const accountId = Number(account?.id);
      const request = vm?.$req;
      if (!onProject() || !Number.isSafeInteger(accountId) || accountId < 1
        || typeof request?.get !== 'function' || typeof request?.put !== 'function') {
        throw new ParaTranzApiError('请在当前项目登录 ParaTranz 并打开一个词条。');
      }
      const before = await request.get(path);
      if (Number(before?.id) !== stringId || typeof before.translation !== 'string') {
        throw new ParaTranzApiError('无法读取当前词条，未提交译文。');
      }
      if (Number(before.stage) === 5) throw new ParaTranzApiError('词条已审核，未提交译文。');
      if (before.translation === translation) throw new ParaTranzApiError('服务器译文已与本次草稿相同。');
      if (!onProject() || Number(user(editor())?.id) !== accountId) {
        throw new ParaTranzApiError('当前项目或网页登录账号已变化，未提交译文。');
      }
      let response;
      try {
        // The native editor client carries the site's session and XSRF settings.
        response = await request.put(path, { translation });
      } catch (error) {
        const status = error?.response?.status ?? error?.status;
        if (status >= 400 && status < 500) throw new ParaTranzApiError(`ParaTranz HTTP ${status}`, status);
        throw new ParaTranzWritebackError('提交结果待核实，请刷新词条核对。', 'uncertain-result', stringId, error);
      }
      if (!response || Number(response.id) !== stringId || response.translation !== translation || !onProject()
        || Number(user(editor())?.id) !== accountId || (response.uid == null && response.user?.id == null)
        || (response.uid != null && Number(response.uid) !== accountId)
        || (response.user?.id != null && Number(response.user.id) !== accountId)
        || response.operation === 'import' || response.op === 'import') {
        throw new ParaTranzWritebackError('服务器未确认本次译文修改，请刷新词条核对。', 'attribution-unverified', stringId);
      }
      return { ...response, writebackReceipt: { user: account, accountName: account.username || account.nickname } };
    }

    return Object.freeze({
      projectId: project,
      files: () => readRows('/files', 'files'),
      fileStrings: (id, { signal } = {}) => readRows('/files/' + positiveId(id, 'fileId') + '/translation', 'translation', signal),
      saveStringAsCurrentUser,
    });
  }

  const api = {
    createClient,
    ParaTranzApiError,
    ParaTranzWritebackError,
  };
  globalThis.SorceryParaTranz ||= {};
  globalThis.SorceryParaTranz.api = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})();

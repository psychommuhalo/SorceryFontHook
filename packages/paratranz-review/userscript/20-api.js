// sorcery-paratranz-review:module=20-api
// ParaTranz API adapter used by the review userscript.
(function installParaTranzApi(root) {
  'use strict';

  var host = root || {};
  var namespace = host.SorceryParaTranz = host.SorceryParaTranz || {};
  var { rowIdentity } = namespace.core || require('./15-core.js');

  var DEFAULT_BASE_URL = 'https://paratranz.cn/api';
  var TOKEN_KEY = 'sorcery-paratranz-token';

  function stripBearer(value) {
    var text = String(value == null ? '' : value).trim();
    return /^bearer\s+/i.test(text) ? text.replace(/^bearer\s+/i, '') : text;
  }

  function projectIdFromLocation(locationLike) {
    var location = locationLike || host.location;
    if (!location) return null;
    var pathname = String(location.pathname || location.href || '');
    var match = pathname.match(/\/projects\/(\d+)(?:\/|$)/i);
    if (match) return Number(match[1]);
    try {
      var query = new URL(location.href || pathname, 'https://paratranz.cn/').searchParams;
      var value = query.get('project') || query.get('projectId') || query.get('project_id');
      return value && /^\d+$/.test(value) ? Number(value) : null;
    } catch (_error) {
      return null;
    }
  }

  function positiveId(value, label) {
    var number = Number(value);
    if (!Number.isInteger(number) || number < 1) {
      throw new TypeError(label + ' must be a positive integer');
    }
    return number;
  }

  function stageValue(value, label) {
    var number = Number(value);
    if (!Number.isInteger(number) || number < 0) {
      throw new TypeError(label + ' must be a non-negative integer');
    }
    return number;
  }

  function queryString(params) {
    var parts = [];
    Object.keys(params || {}).forEach(function (key) {
      var value = params[key];
      if (value === undefined || value === null || value === '') return;
      parts.push(encodeURIComponent(key) + '=' + encodeURIComponent(String(value)));
    });
    return parts.length ? '?' + parts.join('&') : '';
  }

  function payloadRows(payload, preferredKeys) {
    if (Array.isArray(payload)) return payload;
    if (!payload || typeof payload !== 'object') return [];
    var keys = (preferredKeys || []).concat(['data', 'results', 'items', 'strings', 'files', 'translation']);
    for (var i = 0; i < keys.length; i += 1) {
      if (Array.isArray(payload[keys[i]])) return payload[keys[i]];
    }
    return [];
  }

  function parseJson(text) {
    if (text == null || text === '') return null;
    if (typeof text === 'object') return text;
    try {
      return JSON.parse(text);
    } catch (_error) {
      return text;
    }
  }

  // Parsing a large translation payload is a long main-thread task.  Defer
  // it to a timer so the click handler can return and the review panel can
  // paint its loading state before JSON.parse runs.
  function abortError() {
    var error = new Error('ParaTranz request was cancelled');
    error.name = 'AbortError';
    return error;
  }

  function checkAbort(signal) {
    if (signal && signal.aborted) throw abortError();
  }

  function parseJsonDeferred(value, signal) {
    return new Promise(function (resolve, reject) {
      var schedule = typeof host.setTimeout === 'function' ? host.setTimeout : setTimeout;
      schedule(function () {
        try { checkAbort(signal); resolve(parseJson(value)); }
        catch (error) { reject(error); }
      }, 0);
    });
  }

  function errorMessage(payload) {
    if (typeof payload === 'string') return payload;
    try { return JSON.stringify(payload); } catch (_error) { return String(payload); }
  }

  function ParaTranzApiError(message, details) {
    this.name = 'ParaTranzApiError';
    this.message = message;
    this.status = details && details.status;
    this.url = details && details.url;
    this.body = details && details.body;
    if (Error.captureStackTrace) Error.captureStackTrace(this, ParaTranzApiError);
  }
  ParaTranzApiError.prototype = Object.create(Error.prototype);
  ParaTranzApiError.prototype.constructor = ParaTranzApiError;

  function ParaTranzWritebackError(message, details) {
    ParaTranzApiError.call(this, message, details);
    this.name = 'ParaTranzWritebackError';
    this.code = details.code;
    this.successfulIds = details.successfulIds || [];
    this.failedIds = details.failedIds || [];
    this.uncertain = Boolean(details.uncertain);
    if (details.cause) this.cause = details.cause;
  }
  ParaTranzWritebackError.prototype = Object.create(ParaTranzApiError.prototype);
  ParaTranzWritebackError.prototype.constructor = ParaTranzWritebackError;

  function createApi(options) {
    options = options || {};
    var fetchImpl = options.fetch || host.fetch;
    // GM_xmlhttpRequest is normally exposed in the userscript sandbox rather
    // than on unsafeWindow.  Check both locations without touching it when the
    // API is evaluated in a regular page or a test VM.
    var sandboxGm = typeof GM_xmlhttpRequest !== 'undefined' ? GM_xmlhttpRequest : null;
    var gmImpl = options.gmXmlhttpRequest || host.GM_xmlhttpRequest || sandboxGm;
    // The client is deliberately pinned to the ParaTranz API origin.  A
    // caller cannot redirect a bearer token by passing a custom base URL.
    var baseUrl = DEFAULT_BASE_URL;
    var project = options.projectId != null ? positiveId(options.projectId, 'projectId') : null;
    var explicitToken = options.token == null ? '' : stripBearer(options.token);
    var gmGetValue = options.gmGetValue || (typeof GM_getValue !== 'undefined' ? GM_getValue : host.GM_getValue);
    var gmSetValue = options.gmSetValue || (typeof GM_setValue !== 'undefined' ? GM_setValue : host.GM_setValue);
    var gmDeleteValue = options.gmDeleteValue || (typeof GM_deleteValue !== 'undefined' ? GM_deleteValue : host.GM_deleteValue);
    var timeout = options.timeout == null ? 30000 : Number(options.timeout);
    var fileCache = new Map();
    var cacheToken;

    function currentProject(value) {
      var candidate = value != null ? value : project;
      if (candidate == null) candidate = projectIdFromLocation(options.location);
      return positiveId(candidate, 'projectId');
    }

    function token() {
      if (explicitToken) return explicitToken;
      if (typeof gmGetValue === 'function') {
        try { return stripBearer(gmGetValue(options.tokenStorageKey || TOKEN_KEY, '')); } catch (_error) { /* ignore */ }
      }
      return '';
    }

    function setToken(value, persist) {
      fileCache.clear();
      explicitToken = stripBearer(value);
      if (persist === true && typeof gmSetValue === 'function') {
        gmSetValue(options.tokenStorageKey || TOKEN_KEY, explicitToken);
      } else if (persist !== true && typeof gmDeleteValue === 'function') {
        try { gmDeleteValue(options.tokenStorageKey || TOKEN_KEY); } catch (_error) { /* ignore */ }
      }
      return explicitToken;
    }

    function clearToken() {
      fileCache.clear();
      explicitToken = '';
      if (typeof gmDeleteValue === 'function') {
        try { gmDeleteValue(options.tokenStorageKey || TOKEN_KEY); } catch (_error) { /* ignore */ }
      }
    }

    function makeUrl(path) {
      if (/^https?:\/\//i.test(path)) {
        if (path.indexOf(baseUrl + '/') !== 0 && path !== baseUrl) throw new ParaTranzApiError('Only ParaTranz API URLs are allowed', { url: path });
        return path;
      }
      return baseUrl + (path.charAt(0) === '/' ? path : '/' + path);
    }

    function headers(extra) {
      var result = { Accept: 'application/json' };
      var auth = token();
      if (auth) result.Authorization = 'Bearer ' + auth;
      Object.keys(extra || {}).forEach(function (key) { result[key] = extra[key]; });
      return result;
    }

    function httpError(status, url, body) {
      var projectId = currentProject();
      var message = 'ParaTranz HTTP ' + status;
      if (status === 401) {
        message = token()
          ? 'ParaTranz Token 无效或已过期，无法读取项目 ' + projectId + ' 的当前译文。请重新保存 Token。'
          : '未保存 ParaTranz Token，无法读取项目 ' + projectId + ' 的当前译文。请在设置中填写并保存 Token。';
      } else if (status === 403) {
        message = 'ParaTranz Token 无权读取项目 ' + projectId + ' 的当前译文。请确认账号项目权限。';
      }
      return new ParaTranzApiError(message, { status: status, url: url, body: body });
    }

    async function fetchRequest(url, requestOptions) {
      checkAbort(requestOptions.signal);
      var response = await fetchImpl(url, requestOptions);
      checkAbort(requestOptions.signal);
      if (response && response.ok === false) {
        var failedBody = await responseBody(response, requestOptions.signal);
        throw httpError(Number(response.status), url, failedBody);
      }
      return responseBody(response, requestOptions.signal);
    }

    function responseBody(response, signal) {
      checkAbort(signal);
      if (response == null) return null;
      // Prefer text() over response.json(): browsers perform JSON.parse inside
      // response.json() before resolving its promise, which blocks the click
      // task for 27MB files.  Deferring parse gives the UI one paint first.
      if (typeof response.text === 'function') {
        return Promise.resolve().then(function () { checkAbort(signal); return response.text(); })
          .then(function (value) { return parseJsonDeferred(value, signal); }).catch(function (error) {
            if (error && error.name === 'AbortError') throw error;
            checkAbort(signal);
            return typeof response.json === 'function' ? Promise.resolve().then(function () { return response.json(); }) : null;
          }).then(function (value) { checkAbort(signal); return value; });
      }
      if (typeof response.json === 'function') return Promise.resolve().then(function () {
        checkAbort(signal); return response.json();
      }).then(function (value) { checkAbort(signal); return value; });
      if (Object.prototype.hasOwnProperty.call(response, 'responseText')) return parseJson(response.responseText);
      return response;
    }

    function gmRequest(url, requestOptions) {
      return new Promise(function (resolve, reject) {
        if (typeof gmImpl !== 'function') {
          reject(new ParaTranzApiError('No fetch or GM_xmlhttpRequest implementation available', { url: url }));
          return;
        }
        var settled = false;
        var signal = requestOptions.signal;
        var handle = null;
        var transportAborted = false;
        function finish(fn, value) {
          if (settled) return;
          settled = true;
          if (signal && typeof signal.removeEventListener === 'function') signal.removeEventListener('abort', onAbort);
          fn(value);
        }
        function abortTransport() {
          if (transportAborted || !handle || typeof handle.abort !== 'function') return;
          transportAborted = true;
          try { handle.abort(); } catch (_) { /* cancellation has already settled the read */ }
        }
        function onAbort() {
          finish(reject, abortError());
          abortTransport();
        }
        if (signal && signal.aborted) { onAbort(); return; }
        if (signal && typeof signal.addEventListener === 'function') signal.addEventListener('abort', onAbort, { once: true });
        var gmOptions = {
          method: requestOptions.method,
          url: url,
          headers: requestOptions.headers,
          data: requestOptions.body,
          timeout: timeout,
          onload: function (response) {
            if (settled) return;
            if (signal && signal.aborted) { onAbort(); return; }
            var status = Number(response && response.status) || 200;
            var raw = response && (response.responseText != null ? response.responseText : response.response);
            parseJsonDeferred(raw, signal).then(function (body) {
              if (status < 200 || status >= 300) finish(reject, httpError(status, url, body));
              else finish(resolve, body);
            }, function (error) { finish(reject, error); });
          },
          onerror: function (error) { finish(reject, new ParaTranzApiError('ParaTranz GM request failed', { url: url, body: error })); },
          ontimeout: function () { finish(reject, new ParaTranzApiError('ParaTranz request timed out', { url: url })); },
          onabort: function () { finish(reject, abortError()); }
        };
        try {
          handle = gmImpl(gmOptions);
          if (signal && signal.aborted) abortTransport();
        } catch (error) { finish(reject, error); }
      });
    }

    async function request(path, requestOptions) {
      requestOptions = requestOptions || {};
      checkAbort(requestOptions.signal);
      var url = makeUrl(path);
      var method = String(requestOptions.method || 'GET').toUpperCase();
      var body = requestOptions.body;
      var requestHeaders = headers(requestOptions.headers);
      if (body !== undefined && body !== null && typeof body !== 'string') {
        body = JSON.stringify(body);
        requestHeaders['Content-Type'] = 'application/json';
      }
      var init = { method: method, headers: requestHeaders };
      if (body !== undefined && body !== null) init.body = body;
      if (requestOptions.signal) init.signal = requestOptions.signal;
      if (typeof fetchImpl === 'function') {
        try { return await fetchRequest(url, init); }
        catch (error) {
          // Reads may fall back to GM. A failed write may already have reached
          // the server, so never repeat it through another transport.
          if (method !== 'GET' && method !== 'HEAD') throw error;
          if (error && error.status != null) throw error;
          if (requestOptions.signal && requestOptions.signal.aborted) throw error;
          if (error && error.name === 'AbortError') throw error;
          if (typeof gmImpl !== 'function') throw error;
        }
      }
      return gmRequest(url, init);
    }

    async function files(projectId) {
      var rows = payloadRows(await request('/projects/' + currentProject(projectId) + '/files'), ['files']);
      return rows;
    }

    async function listStrings(fileId, paging) {
      paging = paging || {};
      var id = positiveId(fileId, 'fileId');
      var page = paging.page == null ? 1 : positiveId(paging.page, 'page');
      var pageSize = paging.pageSize == null ? 100 : positiveId(paging.pageSize, 'pageSize');
      var rows = await fileStrings(id, { signal: paging.signal, force: paging.force });
      return rows.slice((page - 1) * pageSize, page * pageSize);
    }

    async function fileStrings(fileId, paging) {
      paging = paging || {};
      var id = positiveId(fileId, 'fileId');
      if (paging.page != null || paging.pageSize != null) return listStrings(id, paging);
      var path = '/projects/' + currentProject() + '/files/' + id + '/translation';
      checkAbort(paging.signal);
      var auth = token();
      if (cacheToken !== auth) {
        fileCache.clear();
        cacheToken = auth;
      }
      var cached = fileCache.get(path);
      fileCache.delete(path);
      if (!paging.force && cached && (cached.rows || cached.signal === paging.signal)) {
        fileCache.set(path, cached);
        return cached.rows || cached.read;
      }
      var entry = { signal: paging.signal };
      fileCache.set(path, entry);
      if (fileCache.size > 6) fileCache.delete(fileCache.keys().next().value);
      entry.read = request(path, { signal: paging.signal }).then(function (payload) {
        entry.rows = payloadRows(payload, ['translation', 'strings']);
        entry.signal = undefined;
        return entry.rows;
      }).catch(function (error) {
        if (fileCache.get(path) === entry) fileCache.delete(path);
        throw error;
      });
      return entry.read;
    }

    async function* iterStrings(fileId, paging) {
      paging = paging || {};
      var size = paging.pageSize == null ? 100 : positiveId(paging.pageSize, 'pageSize');
      var page = paging.page == null ? 1 : positiveId(paging.page, 'page');
      var maxPages = paging.maxPages == null ? Infinity : positiveId(paging.maxPages, 'maxPages');
      // The translation endpoint returns the entire file. Download it once
      // for this iterator rather than repeating the same file read per page.
      var rows = await fileStrings(fileId, { signal: paging.signal, force: paging.force });
      var start = (page - 1) * size;
      var end = Math.min(rows.length, start + maxPages * size);
      for (var i = start; i < end; i += 1) {
        checkAbort(paging.signal);
        yield rows[i];
      }
    }

    async function searchByKey(key, searchOptions) {
      searchOptions = searchOptions || {};
      var needle = String(key == null ? '' : key);
      var caseSensitive = Boolean(searchOptions.caseSensitive);
      var compareNeedle = caseSensitive ? needle : needle.toLowerCase();
      var fileRows = searchOptions.fileId != null ? [{ id: positiveId(searchOptions.fileId, 'fileId') }] : await files(searchOptions.projectId);
      var found = [];
      for (var f = 0; f < fileRows.length; f += 1) {
        var file = fileRows[f];
        var fileId = file.id != null ? file.id : file.fileId;
        if (fileId == null) continue;
        var rows = await fileStrings(fileId);
        for (var r = 0; r < rows.length; r += 1) {
          var row = rows[r] || {};
          var candidate = row.key != null ? row.key : (row.source != null ? row.source : (row.original != null ? row.original : row.id));
          var text = String(candidate == null ? '' : candidate);
          var comparable = caseSensitive ? text : text.toLowerCase();
          if (comparable.indexOf(compareNeedle) !== -1) found.push(Object.assign({}, row, { file: file }));
          if (searchOptions.limit && found.length >= positiveId(searchOptions.limit, 'limit')) return found;
        }
      }
      return found;
    }

    async function sessionRequest(requestAsCurrentUser, path, init) {
      try { return await requestAsCurrentUser(path, init); }
      catch (error) {
        var status = error?.response?.status ?? error?.status;
        if (status === 401 || status === 403) {
          throw new ParaTranzApiError(status === 401 ? '网页登录已失效，请重新登录。' : '当前网页登录账号无权修改此词条。', { status: status });
        }
        throw error;
      }
    }

    async function saveStringAsCurrentUser(stringOrId, translation, { requestAsCurrentUser, currentUserIdentity } = {}) {
      var parts = stringUpdateParts(stringOrId, translation);
      if (typeof parts.body.translation !== 'string') throw new TypeError('translation must be a string');
      if (typeof requestAsCurrentUser !== 'function' || typeof currentUserIdentity !== 'function') {
        throw new ParaTranzApiError('原生网页登录写回不可用，请刷新页面后重试。');
      }
      var account = currentUserIdentity();
      var accountName = account?.username || account?.name || account?.nickname;
      if (!accountName || !/^\d+$/.test(String(account?.id)) || Number(account.id) <= 0) {
        throw new ParaTranzApiError('无法确认当前网页登录账号，请登录并打开一个词条后重试。');
      }
      var path = '/projects/' + currentProject() + '/strings/' + parts.id;
      // Recheck the current review state and the preview baseline before PUT.
      var before = await sessionRequest(requestAsCurrentUser, path, { method: 'GET' });
      if (Number(before && before.id) !== parts.id || typeof before.translation !== 'string') {
        throw new ParaTranzApiError('无法读取当前词条，未提交译文。');
      }
      if (Number(before.stage) === 5) throw new ParaTranzApiError('词条已审核，未提交译文。');
      if (typeof stringOrId?.baseline === 'string' && before.translation !== stringOrId.baseline) {
        throw new ParaTranzApiError('服务器译文已变化，请刷新后重新预览。');
      }
      if (before.translation === parts.body.translation) throw new ParaTranzApiError('服务器译文已与本次草稿相同，请刷新后重新预览。');
      if (String(currentUserIdentity()?.id) !== String(account.id)) {
        throw new ParaTranzApiError('网页登录账号已变化，未提交译文。');
      }
      var response;
      try {
        response = await sessionRequest(requestAsCurrentUser, path, { method: 'PUT', body: { translation: parts.body.translation } });
      } catch (error) {
        var status = error?.response?.status ?? error?.status;
        if (status >= 400 && status < 500) throw error;
        throw new ParaTranzWritebackError('提交结果待核实：网页请求未取得有效响应，请刷新核对后再操作。', {
          code: 'uncertain-result', uncertain: true, failedIds: [parts.id], cause: error,
        });
      } finally {
        fileCache.clear();
      }
      if (!response || Number(response.id) !== parts.id || response.translation !== parts.body.translation
        || String(currentUserIdentity()?.id) !== String(account.id)
        || (response.uid == null && response.user?.id == null)
        || response.operation === 'import' || response.op === 'import'
        || (response.uid != null && String(response.uid) !== String(account.id))
        || (response.user?.id != null && String(response.user.id) !== String(account.id))) {
        throw new ParaTranzWritebackError('服务器未确认本次译文修改，请刷新词条以核对结果。', {
          code: 'attribution-unverified', uncertain: true, failedIds: [parts.id],
        });
      }
      return { ...response, writebackReceipt: { user: account, accountName: accountName } };
    }

    function stringUpdateParts(stringOrId, translation, stage) {
      var isRow = stringOrId && typeof stringOrId === 'object';
      var source = isRow ? stringOrId : {};
      var id = isRow ? rowIdentity(source).id : stringOrId;
      var value = isRow && translation === undefined ? source.translation : translation;
      id = positiveId(id, 'stringId');
      if (value !== undefined && typeof value !== 'string') throw new TypeError('translation must be a string');
      // Use the documented per-string update so the server can attach one
      // ordinary edit history entry to this exact string.
      var body = {};
      if (value !== undefined) body.translation = value;
      // The public OpenAPI example models this as a StringItem update.  The
      // fields are optional for callers that only have an id, but preserving
      // them when the UI has them avoids a server accepting the request while
      // dropping the edit because the row identity is incomplete.
      ['key', 'original', 'context'].forEach(function (field) {
        if (source[field] !== undefined && source[field] !== null) body[field] = String(source[field]);
      });
      if (stage !== undefined && stage !== null && stage !== '') body.stage = stageValue(stage, 'stage');
      return { id: id, body: body };
    }

    async function saveStringParts(parts) {
      var response;
      var path = '/projects/' + currentProject() + '/strings/' + parts.id;
      try {
        response = await request(path, { method: 'PUT', body: parts.body });
      } catch (error) {
        if (error && error.status != null) throw error;
        throw new ParaTranzWritebackError('写回结果不确定：网络请求未取得有效响应，可能已经保存。请刷新核对后再操作。', {
          code: 'uncertain-result', successfulIds: [], failedIds: [parts.id], uncertain: true, cause: error,
        });
      } finally {
        fileCache.clear();
      }
      if (!response || Array.isArray(response) || typeof response !== 'object'
        || Number(response.id) !== parts.id) {
        throw new ParaTranzWritebackError('写回结果不确定：服务器未返回有效的词条对象。请刷新核对后再操作。', {
          code: 'invalid-response', successfulIds: [], failedIds: [parts.id], uncertain: true,
        });
      }
      if (parts.body.translation !== undefined && response.translation !== undefined
        && String(response.translation) !== String(parts.body.translation)) {
        throw new ParaTranzWritebackError('写回结果不一致：服务器返回的译文不是本次提交内容。请刷新核对后再操作。', {
          code: 'translation-mismatch', successfulIds: [], failedIds: [parts.id], uncertain: true,
        });
      }
      return response;
    }

    async function saveString(stringOrId, translation) {
      var parts = stringUpdateParts(stringOrId, translation);
      if (parts.body.translation === undefined) throw new TypeError('translation must be a string');
      return saveStringParts(parts);
    }

    // Explicit review writes use the same per-string endpoint with a stage
    // field. Keep this separate from updateString so an ordinary translation
    // save never changes review state.
    async function reviewString(stringOrId, stage, translation) {
      return saveStringParts(stringUpdateParts(stringOrId, translation, stage));
    }

    // Keep the project-scoped batch operation available for explicit API
    // callers. The review UI deliberately prefers the per-string path so a
    // partial result identifies the exact occurrence that was accepted.
    async function updateStrings(items) {
      if (!Array.isArray(items) || !items.length) throw new TypeError('items must be a non-empty array');
      var payloadItems = items.map(function (item, index) {
        var source = item && typeof item === 'object' ? item : { id: item };
        var value = source.translation !== undefined ? source.translation : source.value;
        var result = { id: positiveId(rowIdentity(source).id, 'items[' + index + '].id') };
        if (value !== undefined && value !== null) {
          if (typeof value !== 'string') throw new TypeError('items[' + index + '].translation must be a string');
          result.translation = value;
        }
        if (source.stage !== undefined && source.stage !== null && source.stage !== '') {
          result.stage = stageValue(source.stage, 'items[' + index + '].stage');
        }
        return result;
      });
      var requestedIds = payloadItems.map(function (item) { return item.id; });
      if (new Set(requestedIds).size !== requestedIds.length) {
        throw new TypeError('items must not contain duplicate string IDs');
      }
      var response;
      var path = '/projects/' + currentProject() + '/strings';
      try {
        response = await request(path, {
          method: 'PUT', body: { op: 'edit', items: payloadItems },
        });
      } catch (error) {
        if (error && error.status != null) throw error;
        throw new ParaTranzWritebackError('写回结果不确定：网络请求未取得有效响应，可能已经保存。请刷新核对后再操作。', {
          code: 'uncertain-result', successfulIds: [], failedIds: requestedIds, uncertain: true, cause: error,
        });
      } finally {
        fileCache.clear();
      }
      if (!Array.isArray(response) || response.some(function (id) {
        return !Number.isInteger(id) || requestedIds.indexOf(id) === -1;
      }) || new Set(response).size !== response.length) {
        throw new ParaTranzWritebackError('写回结果不确定：服务器未返回有效的成功 ID 数组。请刷新核对后再操作。', {
          code: 'invalid-response', successfulIds: [], failedIds: requestedIds, uncertain: true,
        });
      }
      var failedIds = requestedIds.filter(function (id) { return response.indexOf(id) === -1; });
      if (failedIds.length) {
        throw new ParaTranzWritebackError('写回未全部成功：已成功 ' + response.length + ' 条，未成功 ' + failedIds.length
          + ' 条（ID：' + failedIds.join(', ') + '）。请刷新核对后再操作。', {
          code: 'partial-success', successfulIds: response.slice(), failedIds: failedIds, uncertain: false,
        });
      }
      return response;
    }

    var api = {
      get projectId() { return project != null ? project : projectIdFromLocation(options.location); },
      set projectId(value) { project = positiveId(value, 'projectId'); },
      get token() { return token(); },
      setToken: setToken,
      clearToken: clearToken,
      request: request,
      files: files,
      fileStrings: fileStrings,
      listStrings: listStrings,
      iterStrings: iterStrings,
      searchByKey: searchByKey,
      saveStringAsCurrentUser: saveStringAsCurrentUser,
      updateString: saveString,
      reviewString: reviewString,
      updateStrings: updateStrings,
    };
    return api;
  }

  namespace.api = Object.assign(createApi({}), { createApi, projectIdFromLocation, ParaTranzApiError, ParaTranzWritebackError });
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

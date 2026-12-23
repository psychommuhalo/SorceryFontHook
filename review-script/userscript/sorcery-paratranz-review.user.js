// ==UserScript==
// @name         Sorcery ParaTranz 校对工具 (bundled)
// @namespace    https://paratranz.cn/projects/14173
// @version      0.4.24
// @description  ParaTranz 在线逐句校对、完整句预览与流程分支辅助工具
// @homepageURL  https://paratranz.cn/projects/14173/files
// @supportURL   https://paratranz.cn/docs
// @match        https://paratranz.cn/*
// @grant        GM_getValue
// @grant        GM_setValue
// @grant        GM_deleteValue
// @grant        GM_xmlhttpRequest
// @grant        unsafeWindow
// @connect      paratranz.cn
// @run-at       document-idle
// ==/UserScript==

/* ---- bundle entry ---- */
(function installSorceryParaTranzReviewBundle(root) {
  'use strict';
  const TOKEN_KEY = 'sorcery-paratranz-token';
  let memoryToken = '';
  const VERSION = '0.4.24';
  const UPDATE_URL = 'https://paratranz.cn/projects/14173/files';
  const MODULE_FILES = ["15-core.js", "20-api.js", "25-routes.js", "30-sentences.js", "40-flow.js", "45-site.js", "46-layout.js", "47-popout.js", "48-export.js", "49-owner.js", "49-assignment-ui.js", "49-writeback.js", "50-ui-panel.js", "51-ui-writeback.js", "52-ui-settings.js"];
  function gm(name) {
    try {
      if (typeof root[name] === 'function') return root[name];
      if (root.GM && typeof root.GM[name] === 'function') return root.GM[name];
    } catch (_) { /* private mode */ }
    return null;
  }
  function readToken() {
    const get = gm('GM_getValue');
    if (!get) return memoryToken;
    try { return String(get(TOKEN_KEY, '') || memoryToken || '').replace(/^Bearer\s+/i, '').trim(); } catch (_) { return memoryToken; }
  }
  function writeToken(value) {
    const token = String(value || '').replace(/^Bearer\s+/i, '').trim();
    memoryToken = token;
    try {
      const set = gm('GM_setValue'); const del = gm('GM_deleteValue');
      if (token && set) set(TOKEN_KEY, token); else if (!token && del) del(TOKEN_KEY);
    } catch (_) { /* private mode */ }
    return token;
  }
  function mount(options) {
    const ui = root.SorceryParaTranz?.ui;
    if (ui && typeof ui.autoMount === 'function') return ui.autoMount(options || {});
    return null;
  }
  function loadModules() { return Promise.resolve(MODULE_FILES.slice()); }
  const namespace = root.SorceryParaTranz ||= {};
  namespace.bundle = { VERSION, UPDATE_URL, MODULE_FILES, mount, loadModules, readToken, writeToken };
  // Keep a conspicuous runtime marker so an installed userscript can be
  // distinguished from a stale Tampermonkey copy without opening the source.
  try {
    root.__SORCERY_PARATRANZ_REVIEW_RUNTIME__ = { version: VERSION, loadedAt: new Date().toISOString() };
    if (root.console && typeof root.console.info === 'function') {
      root.console.info('[Sorcery ParaTranz] userscript loaded', VERSION);
    }
  } catch (_) { /* diagnostics must never block installation */ }
  if (typeof module === 'object' && module.exports) module.exports = namespace.bundle;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis));

/* ---- 15-core.js ---- */
// sorcery-paratranz-review:module=15-core
(function installCore(root) {
  'use strict';

  const text = value => String(value ?? '');
  const field = (row, names) => {
    for (const name of names) if (row?.[name] != null && row[name] !== '') return row[name];
    return '';
  };
  const SHARD_RE = /^(.+)\.__ptpart-(\d+)-of-(\d+)\.json$/i;
  const physicalRoute = value => text(value).trim().replace(/\\/g, '/');
  function normalizeRoute(value) {
    const route = physicalRoute(value);
    const part = route.match(SHARD_RE);
    return part ? `${part[1]}.json` : route;
  }
  const routeKey = value => normalizeRoute(text(value).replace(/[?#].*$/, '')).toLowerCase();

  function compositeKey(...parts) {
    return parts.map(part => text(part).replace(/[\u0000\u0001]/g, value => '\u0001' + value)).join('\u0000');
  }

  function rowIdentity(row) {
    const position = field(row, ['rowIndex', '__rowIndex', 'row_index', 'occurrence', 'occurrenceIndex',
      'occurrence_index', 'rootRowIndex', 'root_row_index', 'index']);
    const file = row?.file;
    const path = physicalRoute(field(row, ['physicalRoute', 'physical_route', '__file', 'relative_path',
      'relativePath', 'path']) || (typeof file === 'object'
      ? field(file, ['relative_path', 'relativePath', 'path', 'filename', 'name']) : file)
      || text(row?.provenance).replace(/#\d+$/, ''));
    const physical = path || text(field(row, ['fileId', 'file_id', '__fileId']) || file?.id);
    const logical = field(row, ['logicalRoute', 'logical_route', 'logicalFile', 'logical_file', 'sourceRoute', 'source_route']);
    return {
      key: text(field(row, ['key', 'stringKey', 'string_key', 'relativeKey', 'sentenceKey', 'rootKey'])).trim(),
      id: text(field(row, ['id', 'stringId', 'string_id', 'rowId', 'csv_id'])).trim(),
      index: position !== '' && Number.isFinite(Number(position)) ? Number(position) : null,
      physical,
      route: normalizeRoute(logical || path),
      original: text(field(row, ['original', 'source', 'english', 'sourceText'])),
    };
  }

  function sourcePointer(row) {
    return text(field(row, ['sourcePointer', 'source_pointer', 'pointer'])
      || field(row?.__ptContext, ['sourcePointer', 'source_pointer'])
      || text(row?.context).match(/(?:^|\n)\s*Source pointer\s*[:：]\s*([^\n]*)/i)?.[1]).trim();
  }

  function rowIdentityKey(row, mode) {
    const { key, id, index, physical, route, original } = rowIdentity(row);
    if (mode === 'draft') return compositeKey(route, index, key, id, original);
    if (mode === 'writeback') {
      const pointer = sourcePointer(row);
      return physical || key || id || index !== null || pointer
        ? compositeKey(physical, key, index, pointer, index === null && !pointer ? id : '') : '';
    }
    if (key) {
      const routeIdentity = routeKey(route);
      if (id) return compositeKey('key', routeIdentity, key, 'id', id);
      if (index !== null) return compositeKey('key', routeIdentity, key, 'row', physical.toLowerCase(), index);
      return compositeKey('key', routeIdentity, key, 'source', normalizedSource(original));
    }
    if (id) return compositeKey('id', id);
    return index === null ? row : compositeKey('row', physical.toLowerCase(), index);
  }

  const normalizedSource = value => value.replace(/\r\n?/g, '\n').trim();
  function sameRow(left, right, options = {}) {
    if (!left || !right) return false;
    if (left === right) return true;
    const a = rowIdentity(left);
    const b = rowIdentity(right);
    if (a.route && b.route && routeKey(a.route) !== routeKey(b.route)) return false;
    if (a.key !== b.key || (a.index !== null && b.index !== null && a.index !== b.index)) return false;
    if (options.writeback || options.owner) {
      const leftPointer = sourcePointer(left);
      const rightPointer = sourcePointer(right);
      if ((leftPointer && rightPointer && leftPointer !== rightPointer)
        || (a.original && b.original && normalizedSource(a.original) !== normalizedSource(b.original))) return false;
      if (options.writeback) {
        if (a.id || b.id) return Boolean(a.id && a.id === b.id
          && (a.index !== null || b.index !== null || leftPointer === rightPointer));
        if (a.index !== null || b.index !== null) return a.index === b.index;
        return Boolean(leftPointer && leftPointer === rightPointer);
      }
    }
    if (options.requireSource && (!a.key || !a.original || normalizedSource(a.original) !== normalizedSource(b.original))) return false;
    if (!a.key) return a.id || b.id ? Boolean(a.id && a.id === b.id) : a.index !== null && a.index === b.index;
    if (a.original && b.original && a.original !== b.original && options.exactSource?.(left, right)) return false;
    const universe = options.universe;
    if (Array.isArray(universe)) {
      const count = options.count || ((row, identity) => universe.filter(candidate => {
        const other = rowIdentity(candidate);
        return other.key === identity.key && (!identity.route || !other.route || routeKey(identity.route) === routeKey(other.route));
      }).length);
      if (count(left, a) > 1 || count(right, b) > 1) {
        if (options.owner && (sourcePointer(left) || sourcePointer(right)))
          return Boolean(sourcePointer(left) && sourcePointer(left) === sourcePointer(right));
        if (a.id || b.id) return Boolean(a.id && a.id === b.id);
        return !options.owner && a.index !== null && a.index === b.index;
      }
      return true;
    }
    if (a.id && b.id) return a.id === b.id;
    return options.requireSource || Boolean(a.id || b.id || a.index !== null || b.index !== null
      || normalizedSource(a.original) === normalizedSource(b.original));
  }

  const entities = { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'", nbsp: '\u00a0' };
  function decodeHtmlEntities(value) {
    return text(value).replace(/&(?:amp|lt|gt|quot|apos|nbsp|#x[0-9a-f]+|#[0-9]+);/gi, match => {
      const name = match.slice(1, -1).toLowerCase();
      if (name[0] !== '#') return entities[name];
      const code = name[1] === 'x' ? parseInt(name.slice(2), 16) : parseInt(name.slice(1), 10);
      return code >= 0 && code <= 0x10ffff ? String.fromCodePoint(code) : match;
    });
  }

  function matchingBrace(source, start = 0) {
    if (source[start] !== '{') return -1;
    let depth = 0;
    for (let index = start; index < source.length; index++) {
      if (source[index] === '{') depth++;
      else if (source[index] === '}' && --depth === 0) return index;
    }
    return -1;
  }

  function isBranchOpening(source, index) {
    if (!source.startsWith('{{', index)) return false;
    const close = matchingBrace(source, index + 1);
    return close >= 0 && source[close + 1] === '}';
  }

  function parseBraceExpr(source) {
    if (typeof source !== 'string') throw new TypeError('sentence source must be a string');
    let position = 0;

    function parseSequence(stop, opening) {
      const children = [];
      let literal = '';
      const flush = () => {
        if (literal) children.push({ type: 'text', value: literal, fixed: true });
        literal = '';
      };
      while (position < source.length) {
        const character = source[position];
        if (stop && (character === '|' || (stop === 'choice' ? character === '}' : source.startsWith('}}', position)))) break;
        if (character === '⟦') {
          flush();
          const end = source.indexOf('⟧', position + 1);
          if (end < 0) throw new SyntaxError(`Unbalanced token at position ${position}`);
          children.push({ type: 'token', value: source.slice(position + 1, end), raw: source.slice(position, end + 1) });
          position = end + 1;
        } else if (character === '{') {
          flush();
          const reference = source.slice(position).match(/^\{BuildingBlock:[^{}]+\}/);
          if (reference) {
            children.push({ type: 'text', value: reference[0], fixed: true, opaqueReference: true, templateRows: [] });
            position += reference[0].length;
          } else {
            children.push(parseDelimited(isBranchOpening(source, position) ? 'branch' : 'choice', position));
          }
        } else {
          if (character === '}' && !stop) throw new SyntaxError(`Unbalanced "}" at position ${position}`);
          literal += character;
          position++;
        }
      }
      if (stop && position >= source.length) throw new SyntaxError(`Unbalanced "{" at position ${opening}`);
      flush();
      return { type: 'sequence', children };
    }

    function parseDelimited(kind, opening) {
      const options = [];
      const width = kind === 'branch' ? 2 : 1;
      position += width;
      do {
        options.push(parseSequence(kind, opening));
      } while (source[position] === '|' && ++position);
      position += width;
      return { type: kind, options };
    }

    return parseSequence(null, -1);
  }

  function serializeBraceExpr(ast) {
    if (!ast || typeof ast !== 'object') throw new TypeError('AST node is required');
    if (ast.type === 'sequence') return (ast.children || []).map(serializeBraceExpr).join('');
    if (ast.type === 'text') return text(ast.value);
    if (ast.type === 'token') return `⟦${text(ast.value)}⟧`;
    if (ast.type === 'choice') return `{${(ast.options || []).map(serializeBraceExpr).join('|')}}`;
    if (ast.type === 'branch') return `{{${(ast.options || []).map(serializeBraceExpr).join('|')}}}`;
    throw new TypeError(`Unknown AST node type: ${ast.type}`);
  }

  const api = { rowIdentity, rowIdentityKey, sameRow, sourcePointer, decodeHtmlEntities, normalizeRoute, physicalRoute, routeKey,
    compositeKey, SHARD_RE, matchingBrace, isBranchOpening, parseBraceExpr, serializeBraceExpr };
  (root.SorceryParaTranz ||= {}).core = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

/* ---- 20-api.js ---- */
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

/* ---- 25-routes.js ---- */
// sorcery-paratranz-review:module=25-routes
// Route helpers shared by sentence reconstruction and the ParaTranz UI.  A
// sharded upload has one logical translation route, but every physical part
// remains a separate API file.  Keep both names available so route matching
// can join the parts without making their string ids interchangeable.
(function installRoutes(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.routes = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createRoutes(root) {
  'use strict';

  const { SHARD_RE, physicalRoute, normalizeRoute: logicalRoute, routeKey } = root.SorceryParaTranz?.core || require('./15-core.js');

  function routeInfo(value) {
    const physical = physicalRoute(value);
    const logical = logicalRoute(physical);
    return { physical, logical, sharded: physical !== logical };
  }

  const filePath = file => physicalRoute(file?.relative_path || file?.relativePath || file?.path || file?.filePath || file?.filename || file?.name);
  const fileId = file => file?.id ?? file?.file_id ?? file?.fileId;
  const now = () => globalThis.performance?.now() ?? Date.now();
  const scheduled = [];
  let channel;

  function scheduleTask(callback) {
    if (typeof MessageChannel !== 'function') return setTimeout(callback, 0);
    if (!channel) {
      channel = new MessageChannel();
      channel.port1.onmessage = () => {
        scheduled.shift()();
        if (!scheduled.length) channel.port1.unref?.();
      };
    }
    scheduled.push(callback);
    channel.port1.ref?.();
    channel.port2.postMessage(null);
  }

  function siblingFiles(files, selectedId) {
    const list = Array.isArray(files) ? files : [];
    const selected = list.find(file => String(fileId(file)) === String(selectedId));
    if (!selected) return [];
    const selectedPart = SHARD_RE.exec(filePath(selected));
    if (!selectedPart) return [selected];
    const total = Number(selectedPart[3]);
    const selectedRoute = routeKey(filePath(selected));
    const siblings = list.filter(file => {
      const path = filePath(file);
      const match = SHARD_RE.exec(path);
      return match && routeKey(path) === selectedRoute && Number(match[3]) === total;
    }).sort((a, b) => Number(SHARD_RE.exec(filePath(a))[2]) - Number(SHARD_RE.exec(filePath(b))[2]));
    const numbers = siblings.map(file => Number(SHARD_RE.exec(filePath(file))[2]));
    // A ParaTranz merge retains the destination file name. The old part
    // count describes upload packaging, not how many files still exist.
    // Read the surviving files; sentence membership is checked on the rows.
    if (!Number.isSafeInteger(total) || total < 1
      || new Set(siblings.map(file => String(fileId(file)))).size !== siblings.length
      || new Set(numbers).size !== numbers.length
      || numbers.some(number => !Number.isSafeInteger(number) || number < 1 || number > total)) {
      throw new Error('文件分片编号冲突');
    }
    return siblings;
  }

  // Combine transport parts only. Each row keeps its physical occurrence and
  // API target; a logical reading group never changes writeback ownership.
  async function loadFileGroup(api, selectedId, selectedRows, files, options = {}) {
    const { signal, schedule: overrideSchedule, siblings = siblingFiles(files, selectedId) } = options;
    const group = siblings.length ? siblings : [{ id: selectedId }];
    const checkCancelled = () => {
      if (signal?.aborted) throw Object.assign(new Error('读取已取消'), { name: 'AbortError' });
    };
    const customSchedule = typeof overrideSchedule === 'function';
    const schedule = customSchedule ? overrideSchedule : scheduleTask;
    const yieldToInput = () => new Promise(resolve => schedule(resolve));
    checkCancelled();
    // Start all transports before annotating a response already in memory.
    const readPart = async id => api.fileStrings(id, options);
    const reads = group.map(file => {
      const id = fileId(file);
      return String(id) === String(selectedId) ? selectedRows : readPart(id);
    });
    const parts = await Promise.all(group.map(async (file, part) => {
      const id = fileId(file);
      const pending = reads[part];
      const rows = Array.isArray(pending) ? pending : await pending;
      if (!Array.isArray(rows)) throw new Error('无法读取文件分片');
      checkCancelled();
      const physical = filePath(file);
      const logical = logicalRoute(physical);
      const annotated = new Array(rows.length);
      const batch = customSchedule ? 256 : 1024;
      let sliceStart = customSchedule ? 0 : now();
      for (let index = 0; index < rows.length; index += 1) {
        if (index % batch === 0) {
          checkCancelled();
          if (customSchedule ? rows.length > batch : now() - sliceStart >= 12) {
            await yieldToInput();
            checkCancelled();
            if (!customSchedule) sliceStart = now();
          }
        }
        const row = rows[index];
        const rowPath = physical || physicalRoute(row.__file || filePath(row.file) || row.relative_path
          || row.relativePath || row.path || (typeof row.file === 'string' ? row.file : ''));
        annotated[index] = { ...row, __fileId: id, __file: rowPath, logicalRoute: physical ? logical : row.logicalRoute || logicalRoute(rowPath),
          __rowIndex: row.__rowIndex ?? row.rowIndex ?? row.row_index ?? index };
      }
      return annotated;
    }));
    checkCancelled();
    return parts.length === 1 ? parts[0] : [].concat(...parts);
  }

  return { SHARD_RE, physicalRoute, logicalRoute, routeInfo, siblingFiles, loadFileGroup };
});

/* ---- 30-sentences.js ---- */
// sorcery-paratranz-review:module=30-sentences
// Pure sentence/template reconstruction.  This module deliberately has no
// network, DOM, or userscript-manager dependencies.

(function (root, factory) {
  const api = factory(root);
  if (typeof module === 'object' && module.exports) module.exports = api;
  if (root) {
    root.SorceryParaTranzSentences = api;
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.sentences = api;
  }
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function (host) {
  'use strict';

  const { normalizeRoute, physicalRoute, decodeHtmlEntities, matchingBrace, isBranchOpening, compositeKey,
    parseBraceExpr, serializeBraceExpr, rowIdentity: identityOf, rowIdentityKey, sameRow: compareRows } =
    host.SorceryParaTranz?.core || require('./15-core.js');
  const canonicalLogicalRoute = value => normalizeRoute(value).toLowerCase();
  const TOKEN_PATTERN = /⟦[^⟦⟧]+⟧/;
  const TOKEN_RE = new RegExp(TOKEN_PATTERN.source, 'g');
  const TOKEN_EXACT_RE = new RegExp(`^${TOKEN_PATTERN.source}$`);
  const TOKEN_ONE_RE = new RegExp(`^\\s*(${TOKEN_PATTERN.source})\\s*$`);
  const SLOT_PREFIX = `(${TOKEN_PATTERN.source})\\s*(?:=>|=|:)`;
  const SLOT_PREFIX_RE = new RegExp(`^${SLOT_PREFIX}`);
  const SLOT_LINE_RE = new RegExp(`^${SLOT_PREFIX}\\s*(.*?)\\s*$`);
  const COMPLETE_PREFIXES = ['完整句子：', '完整句子:'];
  const SOURCE_PREFIXES = ['Source expression:', 'Source expression：'];
  const EXAMPLE_PREFIXES = ['例句：', '例句:'];
  const EMPTY_EXAMPLE_PREFIXES = ['空值例句：', '空值例句:'];
  // One contract vocabulary serves metadata recognition and prose boundaries.
  // The Python producer exports the same read-only heading vocabulary; extra
  // provenance headings are boundaries, not added review-index schema fields.
  const CONTEXT_MACHINE_HEADERS = ['Source owner', 'Source pointer', 'Source window', 'Source execution path',
    'Source expression', 'Source ordinal', 'Source slots', 'Source literal', 'Source statement effects', 'Source frame', 'Template members',
    'Template owners', 'Template slot sources', 'Source fingerprint', 'Source guards', 'Source pointers', 'sourceWindow'];
  const CONTEXT_MACHINE_HEADER_RE = new RegExp('^(?:' + CONTEXT_MACHINE_HEADERS.join('|') + ')\\s*[:：]', 'i');
  const CONTEXT_DISPLAY_HEADERS = new Set(['legacy seed', 'parent template', 'slots', '槽位', '例句', '空值例句',
    '包含', '包含叶子', '包含槽位', '上文', '下文', '所属槽位', '所属块']);

  function isContextMachineHeader(line) {
    const initial = line.charCodeAt(0) | 32;
    return (initial === 115 || initial === 116) && CONTEXT_MACHINE_HEADER_RE.test(line);
  }

  function contextSourceField(lines, index, prefix) {
    let value = lines[index].trimStart().slice(prefix.length).replace(/^ +/, '');
    let hasContent = !!value;
    let separator = lines[index + 1] || '';
    for (let offset = index + 2; offset < lines.length; offset += 2) {
      const line = lines[offset];
      if (!line && offset === lines.length - 1) break;
      const candidate = line.trim();
      const colon = candidate.search(/[:：]/u);
      if ((colon >= 0 && CONTEXT_DISPLAY_HEADERS.has(candidate.slice(0, colon).trimEnd().toLowerCase()))
        || isContextMachineHeader(candidate)
        || (candidate[0] === '完' && COMPLETE_PREFIXES.some(marker => candidate.startsWith(marker)))
        || (candidate[0] === '⟦' && SLOT_PREFIX_RE.test(candidate))) break;
      if (hasCjkOutsideTokens(line)) return '';
      if (hasContent) value += separator;
      value += line;
      hasContent = hasContent || !!line;
      separator = lines[offset + 1] || '';
    }
    return value;
  }
  // Source expressions are English source metadata.  Ignore CJK inside an
  // occurrence marker (labels may be localized), but reject any CJK text in
  // the prose around markers.  A contaminated source expression cannot be
  // repaired by guessing the missing fixed text; callers must use the row's
  // current source instead.
  const CJK_OUTSIDE_TOKEN_RE = /[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]/u;

  function text(value) {
    return typeof value === 'string' ? value : value == null ? '' : String(value);
  }

  // Context records contain two kinds of strings: identity-bearing values
  // copied from the API and display/source values copied from the exporter.
  // Decode the latter once, but keep the former byte-for-byte stable so an
  // entity in a key/token/pointer cannot silently change row ownership.
  const METADATA_IDENTITY_FIELDS = new Set(['key', 'token', 'source_pointer']);

  function decodeMetadataRecord(value, fieldName = '') {
    if (Array.isArray(value)) return value.map(item => decodeMetadataRecord(item, fieldName));
    if (!value || typeof value !== 'object') {
      if (typeof value !== 'string' || METADATA_IDENTITY_FIELDS.has(fieldName)) return value;
      return decodeHtmlEntities(value);
    }
    return Object.fromEntries(Object.entries(value).map(([key, item]) => [key, decodeMetadataRecord(item, key)]));
  }

  function parseMetadataRecords(value) {
    const raw = text(value).trim();
    // Exported context lines may HTML-escape the JSON punctuation itself.
    // Normalize only quote entities before JSON.parse; record payload strings
    // remain encoded until decodeMetadataRecord applies their field policy.
    const candidates = [raw, raw.replace(/&(?:quot|#34);/gi, decodeHtmlEntities)];
    for (const candidate of [...new Set(candidates)]) {
      try {
        const parsed = JSON.parse(candidate);
        return Array.isArray(parsed) ? decodeMetadataRecord(parsed) : [];
      } catch (_) { /* try the next representation */ }
    }
    return [];
  }

  function field(row, names, fallback = '') {
    if (!row || typeof row !== 'object') return fallback;
    for (const name of names) {
      if (row[name] !== undefined && row[name] !== null) return row[name];
    }
    return fallback;
  }

  function tokenList(value) {
    const source = text(value);
    return source.includes('⟦') ? source.match(TOKEN_RE) || [] : [];
  }

  function withoutEmptyBranchMarkers(value) {
    // `∅` is an explicit physical empty branch in published source.  The
    // current-row UI omits only the standalone marker; literal `∅` elsewhere
    // remains untouched so it cannot be mistaken for an empty branch.
    const source = text(value);
    return source.includes('∅') ? source.replace(/([{|])∅(?=[|}])/g, '$1') : source;
  }

  function sourceShapeForRaw(value) {
    return withoutEmptyBranchMarkers(value).replace(/\|}/g, '}').replace(/\s+/g, ' ').trim();
  }

  function contextRawFullSentence(context, fallback = '') {
    const ui = text(fallback || context?.fullSentence).trim();
    const raw = text(context?.rawFullSentence).trim();
    if (!raw || hasCjkOutsideTokens(raw)) return ui;
    if (raw === ui || !ui || sourceShapeForRaw(raw) === sourceShapeForRaw(ui)) return raw;
    return ui;
  }

  function hasCjkOutsideTokens(value) {
    const source = text(value);
    if (!source.includes('⟦')) return CJK_OUTSIDE_TOKEN_RE.test(source);
    let end = 0;
    for (const match of source.matchAll(TOKEN_RE)) {
      if (CJK_OUTSIDE_TOKEN_RE.test(source.slice(end, match.index))) return true;
      end = match.index + match[0].length;
    }
    return CJK_OUTSIDE_TOKEN_RE.test(source.slice(end));
  }

  function safeSourceExpression(value, fallback = '') {
    const candidate = text(value).trim();
    if (candidate && !hasCjkOutsideTokens(candidate)) return candidate;
    const safeFallback = text(fallback).trim();
    return safeFallback && !hasCjkOutsideTokens(safeFallback) ? safeFallback : '';
  }

  function contextSourceExpression(context, fallback = '') {
    const candidate = text(context && context.sourceExpression).trim();
    return candidate ? safeSourceExpression(candidate, fallback) : '';
  }

  function contextFullSentence(context, fallback = '') {
    return safeSourceExpression(context && context.fullSentence, fallback);
  }

  function parseSlotLine(line, allowCjk = false) {
    const match = text(line).trim().match(SLOT_LINE_RE);
    if (!match) return null;
    if (match[2] === '〔动态片段〕') return { token: match[1], expression: match[1], dynamicPlaceholder: true };
    const expression = match[2].trim() === '' ? match[1] : sourceMetadataText(match[2]).replace(/∅/g, '').trim();
    // A copied Chinese rendering in slot metadata is not a source expression.
    // Keep CJK labels inside ⟦…⟧ legal, but reject prose outside the marker so
    // no later positional reconstruction can turn it into an English leaf.
    if (!allowCjk && hasCjkOutsideTokens(expression)) return null;
    return { token: match[1], expression };
  }

  function choiceBounds(source, unwrapBranch = true) {
    if (source[0] !== '{' || matchingBrace(source) !== source.length - 1) return null;
    const branch = isBranchOpening(source, 0);
    const start = branch && unwrapBranch ? 2 : 1;
    return { start, end: source.length - start, branch };
  }

  function alternativeRanges(value, unwrapBranch = true, literalRanges = []) {
    const source = text(value);
    const bounds = choiceBounds(source, unwrapBranch);
    if (!bounds) return [{ start: 0, end: source.length, value: source }];
    const result = [];
    let depth = 0, start = bounds.start;
    for (let index = start; index < bounds.end; index++) {
      const literal = literalRanges.find(range => range.start === index);
      if (literal) { index = literal.end - 1; continue; }
      if (source[index] === '{') depth++;
      else if (source[index] === '}') depth--;
      else if (source[index] === '|' && depth === 0) {
        result.push({ start, end: index, value: source.slice(start, index) });
        start = index + 1;
      }
    }
    result.push({ start, end: bounds.end, value: source.slice(start, bounds.end) });
    return result;
  }

  function splitAlternatives(value, unwrapBranch = true) {
    return alternativeRanges(text(value).trim(), unwrapBranch).map(range => range.value);
  }

  function outerBraceExpressions(value) {
    const result = [];
    const opening = text(value).indexOf('{');
    if (opening < 0) return result;
    let depth = 0;
    let start = -1;
    let quoted = false;
    let escaped = false;
    let json = false;
    for (let index = opening; index < value.length; index += 1) {
      const character = value[index];
      if (json && quoted) {
        if (escaped) escaped = false;
        else if (character === '\\') escaped = true;
        else if (character === '"') quoted = false;
        continue;
      }
      if (json && character === '"') { quoted = true; continue; }
      if (character === '{') {
        if (depth === 0) { start = index; json = /^\{\s*"/.test(value.slice(index)); }
        depth += 1;
      } else if (character === '}' && depth > 0) {
        depth -= 1;
        if (depth === 0 && start >= 0) {
          result.push(value.slice(start, index + 1));
          start = -1;
          json = false;
        }
      }
    }
    return result;
  }

  // Some contexts serialize a condition as JSON. Interpret only its render
  // branches, never its predicate or executable functions. Unknown nodes are
  // left untouched so they cannot silently turn into an empty branch.
  function opaqueSourceCall(node) {
    const params = node.params;
    const argument = value => JSON.stringify(value).replace(/[{}]/g,
      character => character === '{' ? '\\u007b' : '\\u007d');
    const args = params && typeof params === 'object' && !Array.isArray(params)
      ? Object.entries(params).map(([key, value]) => key + '=' + argument(value)).join(', ')
      : params === undefined ? '' : argument(params);
    return '{BuildingBlock:' + node.buildingBlock + (args ? '(' + args + ')' : '') + '}';
  }

  function symbolicSourceNode(node) {
    if (typeof node === 'string') return node;
    if (Array.isArray(node)) return node.map(symbolicSourceNode).join('');
    if (!node || typeof node !== 'object') return '';
    if (owns(node, 'condition')) return '{' + symbolicSourceNode(node.then || []) + '|'
      + symbolicSourceNode(node.otherwise || []) + '}';
    const kind = ['sequence', 'cycle', 'random', 'tag'].find(name => Array.isArray(node[name]));
    if (kind) return (kind === 'tag' ? '[' : '{') + node[kind].map(symbolicSourceNode).join('|')
      + (kind === 'tag' ? ']' : '}');
    if (typeof node.buildingBlock === 'string') return opaqueSourceCall(node);
    if (Object.keys(node).some(key => ['divert', 'set', 'action', 'doFuncs', 'comment', 'illustration', 'option', 'debugOnlyOption', 'userInfo'].includes(key))) return '';
    throw new Error('unsupported source metadata');
  }

  function sourceMetadataText(value, opaque = false) {
    let source = text(value);
    if (!opaque && source.includes('&')) source = decodeHtmlEntities(source);
    if (!source.includes('{') || !/\{\s*"/.test(source)) return source;
    const render = opaque ? symbolicSourceNode : node => {
      if (typeof node === 'string') return node;
      if (Array.isArray(node)) return node.map(render).join('');
      if (node && typeof node === 'object' && owns(node, 'condition')
        && Object.keys(node).every(key => ['condition', 'then', 'otherwise'].includes(key))
        && (!owns(node, 'then') || Array.isArray(node.then))
        && (!owns(node, 'otherwise') || Array.isArray(node.otherwise)))
        return '{' + render(node.then || []) + '|' + render(node.otherwise || []) + '}';
      throw new Error('unsupported source metadata');
    };
    // Decode exactly one HTML layer before parsing optional JSON branch
    // metadata. A second pass would turn an original `&amp;lt;` into `<`.
    if (opaque) {
      let result = '', cursor = 0;
      for (let offset = 0; offset < source.length; offset++) {
        if (!/^\{\s*"/.test(source.slice(offset))) continue;
        const expression = outerBraceExpressions(source.slice(offset))[0];
        if (!expression) continue;
        try {
          const replacement = render(JSON.parse(expression));
          result += source.slice(cursor, offset) + replacement;
          offset += expression.length - 1;
          cursor = offset + 1;
        } catch (_) { /* unknown payload remains evidence */ }
      }
      return result + source.slice(cursor);
    }
    for (const expression of outerBraceExpressions(source)) {
      if (!/^\{\s*"/.test(expression)) continue;
      try { source = source.replace(expression, render(JSON.parse(expression))); } catch (_) { /* retain evidence */ }
    }
    return source;
  }

  const owns = (value, key) => Object.prototype.hasOwnProperty.call(value, key);
  const hasSourceLocation = proof => proof && typeof proof.source_pointer === 'string' && proof.source_pointer
    && typeof proof.source_owner === 'string' && proof.source_owner;

  /**
   * Parse the machine-readable context attached to one ParaTranz row.
   *
   * `slots` is an ordered array so a preview can display source order, while
   * `slotMap` is convenient for identity-preserving token replacement.
   */
  const rowContexts = new WeakMap();

  function readContextProof(line, metadata) {
    if (line.startsWith('Template ')) {
      const header = line.match(/^Template (members|owners|slot sources):\s*(.*)$/);
      if (!header) return false;
      const name = { members: 'templateMembers', owners: 'templateOwners', 'slot sources': 'templateSlotSources' }[header[1]];
      metadata[name] = parseMetadataRecords(header[2]);
      return true;
    }
    if (line.startsWith('Source pointer:')) {
      metadata.sourcePointer = line.slice('Source pointer:'.length).trim();
      return true;
    }
    if (line.startsWith('Source window:')) {
      try {
        const window = JSON.parse(line.slice('Source window:'.length));
        if (Array.isArray(window) && window.length === 2 && window.every(Number.isInteger)
          && window[0] >= 0 && window[1] > window[0]) metadata.sourceWindow = window;
      } catch (_) { /* invalid metadata cannot authorize an edge */ }
      return true;
    }
    const proof = line.match(/^Source (slots|literal):\s*(.*)$/);
    if (!proof) return false;
    try {
      const value = JSON.parse(proof[2]);
      if (proof[1] === 'literal') {
        if (hasSourceLocation(value)) metadata.sourceLiteral = value;
      } else if (Array.isArray(value)
        && value.every(slot => hasSourceLocation(slot) && typeof slot.token === 'string' && owns(slot, 'source_node'))
        && new Set(value.map(slot => slot.token)).size === value.length) metadata.sourceSlots = value;
    } catch (_) { /* malformed evidence cannot authorize an occurrence */ }
    return true;
  }

  function repairSourceSlots(slots, source, original) {
    const tokens = tokenList(original);
    const expressions = outerBraceExpressions(source);
    if (!tokens.length || tokens.length !== expressions.length) return;
    let skeleton = source.trim();
    expressions.forEach((expression, offset) => { skeleton = skeleton.replace(expression, tokens[offset]); });
    if (skeleton === original && !expressions.some(hasCjkOutsideTokens)) {
      slots.splice(0, slots.length, ...expressions.map((expression, index) => ({
        token: tokens[index], expression: expression.replace(/∅/g, '').trim(),
      })));
    }
  }

  function parseRowContext(rowOrContext) {
    const row = rowOrContext && typeof rowOrContext === 'object' && !Array.isArray(rowOrContext)
      ? rowOrContext : { context: rowOrContext };
    const contextValue = row.context ?? row.rowContext;
    // Reconstruction also passes sentence-shaped rows whose context is the
    // parsed object. Its raw text remains the source of context metadata.
    const raw = contextValue && typeof contextValue === 'object' && typeof contextValue.raw === 'string'
      ? contextValue.raw : text(contextValue);
    const original = rowOriginal(row);
    const key = rowKey(row);
    const cached = rowContexts.get(row);
    if (cached?.raw === raw && cached.original === original && cached.key === key) return cached.parsed;
    const physicalLines = raw.split(/(\r\n|\r|\n)/);
    let fullSentence = '';
    let fullSentenceDecoded = false;
    let sourceExpression = '';
    let example = '';
    let emptyExample = '';
    let inSlots = false;
    let sourceExpressionRejected = false;
    let slotExpressionRejected = false;
    const slots = [];
    // Older body-template exports put the *translated* leaf alternatives in
    // Slots while leaving the body source in `original`.  These values must
    // never become source expressions, but retaining their token identity lets
    // the legacy target-only compatibility path pair them with the following
    // complete sentence without falling back to a mixed legacy leaf view.
    const targetSlots = [];
    const ownerTokens = [];
    const metadata = { templateMembers: null, templateOwners: null, templateSlotSources: [], sourcePointer: '', sourceWindow: null };
    for (let index = 0; index < physicalLines.length; index += 2) {
      const line = physicalLines[index];
      const trimmed = line.trim();
      if (!trimmed) continue;
      const sourceHeader = trimmed.startsWith('Source ');
      if (inSlots && isContextMachineHeader(trimmed)) inSlots = false;
      if ((sourceHeader || trimmed.startsWith('Template ')) && readContextProof(trimmed, metadata)) continue;
      if (trimmed[0] === '例' || trimmed[0] === '空') {
        const isEmpty = trimmed[0] === '空';
        const prefix = (isEmpty ? EMPTY_EXAMPLE_PREFIXES : EXAMPLE_PREFIXES).find(value => trimmed.startsWith(value));
        if (prefix) {
          const value = trimmed.slice(prefix.length).trim();
          const display = value.includes('&') ? decodeHtmlEntities(value) : value;
          if (isEmpty) emptyExample = display;
          else example = display;
          continue;
        }
      }
      const completePrefix = trimmed[0] === '完' && COMPLETE_PREFIXES.find(prefix => trimmed.startsWith(prefix));
      if (completePrefix) {
        const complete = contextSourceField(physicalLines, index, completePrefix);
        if (complete) {
          fullSentence = complete;
          fullSentenceDecoded = false;
        }
        continue;
      }
      const sourcePrefix = sourceHeader && SOURCE_PREFIXES.find(prefix => trimmed.startsWith(prefix));
      if (sourcePrefix) {
        const candidate = sourceMetadataText(contextSourceField(physicalLines, index, sourcePrefix));
        if (hasCjkOutsideTokens(candidate)) {
          // Keep the marker's slot labels available, but never let a copied
          // Chinese rendering become the sentence source.
          sourceExpression = '';
          sourceExpressionRejected = true;
          continue;
        }
        sourceExpression = candidate;
        sourceExpressionRejected = false;
        if (!fullSentence) {
          fullSentence = sourceExpression;
          fullSentenceDecoded = true;
        }
        continue;
      }
      // Compact uploads retain the visible slot expressions under 包含槽位;
      // older exports use Slots or 包含叶子 for the same source-only field.
      if (/^(?:Slots|包含叶子|包含槽位)\s*[:：]/i.test(trimmed)) {
        inSlots = true;
        continue;
      }
      if (inSlots) {
        const parsed = parseSlotLine(line);
        if (parsed) {
          if (!slots.some(slot => slot.token === parsed.token)) slots.push(parsed);
        } else if (SLOT_PREFIX_RE.test(trimmed)) {
          slotExpressionRejected = true;
          const target = parseSlotLine(line, true);
          if (target && !targetSlots.some(slot => slot.token === target.token)) targetSlots.push(target);
        }
      }
      if (trimmed.includes('所属槽位')) {
        for (const match of trimmed.matchAll(/所属槽位\s*[:：]\s*(⟦[^⟦⟧]+⟧)/g)) {
          if (!ownerTokens.includes(match[1])) ownerTokens.push(match[1]);
        }
      }
    }
    fullSentence = safeSourceExpression(fullSentence || field(row, ['fullSentence', 'full_sentence', 'completeSentence', 'sentence'], ''));
    if (!fullSentence && sourceExpression) {
      fullSentence = safeSourceExpression(sourceExpression);
      fullSentenceDecoded = true;
    }
    if (fullSentence && !fullSentenceDecoded) fullSentence = sourceMetadataText(fullSentence);
    // Multiline physical literals own every line; the legacy context parser
    // cannot replace them with the first line of a human-readable section.
    const sourceValue = field(row, ['original', 'source'], '');
    const physicalSource = text(sourceValue);
    const originalTokens = tokenList(original);
    const template = key.endsWith('__') && TEMPLATE_SUFFIX_RE.test(key);
    if (!template && !originalTokens.length
      && !metadata.sourceWindow && !Array.isArray(metadata.templateMembers)
      && !Array.isArray(metadata.templateOwners)
      && (/[\r\n]/u.test(physicalSource)
        || metadata.sourceLiteral?.source_node === physicalSource
        || (metadata.sourcePointer && sourceKey(sourceExpression) === sourceKey(physicalSource)))) {
      fullSentence = physicalSource;
      fullSentenceDecoded = true;
    }
    const parsedFullSentence = fullSentence;
    // Some exports retain the complete physical expression (including `∅`)
    // only in `Source expression:` while the human-readable complete sentence
    // has already flattened those branches.  Keep that raw expression only
    // when it has the same fixed skeleton; a token skeleton must never replace
    // a wider complete context.
    const rawCandidate = safeSourceExpression(sourceExpression);
    const rawFullSentence = rawCandidate && parsedFullSentence
      && sourceShapeForRaw(rawCandidate) === sourceShapeForRaw(parsedFullSentence)
      && rawCandidate.length >= parsedFullSentence.length
      ? rawCandidate : parsedFullSentence;
    fullSentence = !originalTokens.length && parsedFullSentence === original
      ? parsedFullSentence : withoutEmptyBranchMarkers(parsedFullSentence);
    if (!fullSentence) {
      fullSentence = safeSourceExpression(physicalSource);
      fullSentenceDecoded = false;
    }
    if (sourceExpressionRejected) {
      // The row's current source is the only lossless fallback.  Prefer it
      // over the rejected context line even when the context had no complete
      // sentence section of its own.
      const currentSource = physicalSource.trim();
      if (currentSource && !hasCjkOutsideTokens(currentSource)) {
        sourceExpression = currentSource;
        if (!fullSentence || hasCjkOutsideTokens(fullSentence)) fullSentence = currentSource;
      }
    }
    // Older exports had a complete sentence with inline {a|b} choices but no
    // explicit Slots section.  Pair those choices with the direct ⟦Name:NN⟧
    // markers positionally so the newer template row remains reconstructable.
    if (!slots.length && !slotExpressionRejected && fullSentence) {
      const directTokens = sourceValue ? originalTokens : tokenList(fullSentence);
      const expressions = directTokens.length ? outerBraceExpressions(fullSentence) : [];
      for (let index = 0; index < Math.min(directTokens.length, expressions.length); index += 1) {
        if (!hasCjkOutsideTokens(expressions[index])) {
          slots.push({ token: directTokens[index], expression: expressions[index] });
        }
      }
    }
    // Keep supplied source-slot evidence before the legacy display repair.
    // An exact child binding must not erase known contradictory call params.
    const suppliedSourceSlots = slots.map(slot => ({ ...slot }));
    // The complete source expression can repair lossy slot metadata only if
    // substituting its outer expressions recreates this exact fixed skeleton.
    // Count alone or matching prose is insufficient to bind a slot.
    if (sourceExpression) repairSourceSlots(slots, sourceExpression, original);
    const slotMap = Object.create(null);
    for (const slot of slots) slotMap[slot.token] = slot.expression;
    const parsed = {
      ...metadata,
      templateMetadataVersion: 1,
      raw,
      example,
      emptyExample,
      fullSentence,
      rawFullSentence: rawFullSentence || fullSentence,
      sourceExpression,
      source: fullSentence,
      sentence: fullSentence,
      slots,
      ownerTokens,
      slotMap,
      suppliedSourceSlots,
      tokens: slots.map(slot => slot.token),
      targetSlots,
      isBodyTemplate: Boolean(sourceExpression || slots.length
        || (template && (targetSlots.length || metadata.sourcePointer || Array.isArray(metadata.templateOwners)))),
    };
    if (row === rowOrContext) rowContexts.set(row, { raw, original, key, parsed });
    return parsed;
  }

  function currentRowContext(rowOrContext) {
    return parseRowContext(rowOrContext);
  }

  function hasChinese(value) {
    return /[\u3400-\u9fff]/u.test(value);
  }

  function usefulTranslation(value, original) {
    const translation = text(value).trim();
    // Punctuation is a real translation for punctuation-only source rows.
    // Removing tokens first still rejects empty/token-only skeletons, while
    // allowing values such as `，` to participate in the exact row binding.
    if (!translation || !translation.replace(TOKEN_RE, '').trim()) return false;
    const source = text(original).trim();
    // Empty/token-only rows and copied source skeletons are not translations.
    if (TOKEN_ONE_RE.test(translation) || translation === source) return false;
    return true;
  }

  function replaceFirst(value, fragment, replacement) {
    if (!fragment) return value;
    const index = value.indexOf(fragment);
    return index < 0 ? value : value.slice(0, index) + replacement + value.slice(index + fragment.length);
  }

  function replaceTokenIdentity(value, tokenValues) {
    return value.replace(TOKEN_RE, token => tokenValues[token] === undefined ? token : tokenValues[token]);
  }

  function sourceKey(value) {
    return text(value).replace(/\r\n?/g, '\n').trim();
  }

  // Same whitespace set as packager/core.py and template_compiler.py.
  const DELETE_WHITESPACE = '[\\t-\\r \\u0085\\u00a0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000]';
  const onlyDeleteWhitespace = new RegExp(`^${DELETE_WHITESPACE}*$`);
  const draftEdges = new RegExp(`^${DELETE_WHITESPACE}+|${DELETE_WHITESPACE}+$`, 'g');
  const suppliedTranslation = row => field(row, ['translation', 'translated'], null);

  function effectiveStage(row) {
    const stage = Number(row?.stage ?? 0);
    return stage === 0 && suppliedTranslation(row) === ' ' ? 1 : stage;
  }

  function normalizeTargetText(row) {
    const value = text(suppliedTranslation(row));
    return effectiveStage(row) > 0 && onlyDeleteWhitespace.test(value) ? '' : value;
  }

  function rowUsesTranslation(row) {
    const stage = effectiveStage(row);
    const supplied = suppliedTranslation(row);
    if (typeof supplied !== 'string' || !(stage >= 0)) return false;
    if (stage > 0) return true;
    const draft = supplied.replace(draftEdges, '');
    return draft !== '' && draft !== text(field(row, ['original', 'source'], '')).replace(draftEdges, '');
  }

  function rowTranslation(row) {
    return effectiveStage(row) >= 0 ? normalizeTargetText(row).trim() : '';
  }

  function rowOriginal(row) {
    return text(row?.original ?? row?.source).trim();
  }

  function rowIsActive(row) {
    return rowUsesTranslation(row) && !approvedEmpty(row);
  }

  function approvedEmpty(row) {
    return effectiveStage(row) > 0 && typeof suppliedTranslation(row) === 'string' && normalizeTargetText(row) === '';
  }

  const TEMPLATE_SUFFIX_RE = /(?:^|\.)__(template|postpositive_template|body(?:_template)?)__$/i;

  function isCanonicalTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1].toLowerCase() === 'template';
  }

  function isPostpositiveTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1].toLowerCase() === 'postpositive_template';
  }

  function isTemplateRow(row) {
    return TEMPLATE_SUFFIX_RE.test(rowKey(row));
  }

  function translatedTemplate(row, allowFixed = false) {
    if (!rowUsesTranslation(row)) return '';
    const value = rowTranslation(row);
    if (!value) return '';
    const context = row && (row.__ptContext || currentRowContext(row));
    const actual = tokenList(value);
    if (!validTargetTokens(row, context, tokenList(rowOriginal(row)), actual)) return '';
    return actual.length || allowFixed || isTemplateRow(row) ? value : '';
  }

  function validTargetTokens(row, context, expected, actual) {
    if (new Set(actual).size !== actual.length || actual.some(token => !expected.includes(token))) return false;
    if (actual.length === expected.length) return true;
    if (!(effectiveStage(row) > 0) || !isTemplateRow(row)) return false;
    if (!context.sourcePointer && !Array.isArray(context.templateMembers)
      && (templateAddress(row) || /(?:^|\n)\s*包含槽位[：:]/.test(context.raw))) return true;
    return authoredParentOmission(row, context, expected, actual);
  }

  function authoredParentOmission(row, context, expected, actual) {
    // Approval binds the author's complete current window, not one leaf or
    // arbitrary stale context. Never infer shared selectors from English.
    if (!(Number(row?.stage) > 0) || !isTemplateRow(row) || !context?.sourcePointer
      || !Array.isArray(context.sourceWindow) || !Array.isArray(context.templateMembers)
      || !usefulTranslation(rowTranslation(row), rowOriginal(row))
      || actual.some(token => !expected.includes(token))
      || new Set(actual).size !== actual.length) return false;
    const missing = expected.filter(token => !actual.includes(token));
    if (!missing.length) return false;
    const sources = context.templateSlotSources || [];
    if (sources.length !== expected.length || expected.some(token =>
      sources.filter(slot => slot.token === token).length !== 1)) return false;
    const nodes = new Map((context.sourceSlots || []).map(slot => [slot.token, slot]));
    const selector = token => {
      const proof = nodes.get(token), pointer = sources.find(slot => slot.token === token)?.source_pointer;
      if (!proof || proof.source_pointer !== pointer
        || !pointer.startsWith(context.sourcePointer.replace(/\/$/u,'') + '/')) return null;
      const ordinal = Number(pointer.slice(context.sourcePointer.length + 1).split('/')[0]);
      if (!Number.isInteger(ordinal) || ordinal < context.sourceWindow[0]
        || ordinal >= context.sourceWindow[1]) return null;
      const node=proof.source_node;
      if (!node || Array.isArray(node) || typeof node !== 'object' || !node.condition
        || Object.keys(node).some(key => !['condition','then','otherwise'].includes(key))) return null;
      const literal=branch => typeof branch === 'string' ? branch
        : Array.isArray(branch) && branch.every(part=>typeof part==='string') ? branch.join('') : null;
      const yes=literal(node.then), no=literal(node.otherwise);
      return yes !== null && no !== null ? {proof,condition:JSON.stringify(node.condition),yes,no} : null;
    };
    for (const token of missing) {
      const omitted=selector(token);
      if (!omitted) return false;
      if (!actual.length && [omitted.yes.trim().toLowerCase(),omitted.no.trim().toLowerCase()]
        .join('|') === 'anyone|any man') continue;
      const pronouns=/^(?:she|he|her|him|his|hers)$/iu;
      if (!pronouns.test(omitted.yes.trim()) || !pronouns.test(omitted.no.trim())) return false;
      if (!actual.some(keptToken => {
        const kept=selector(keptToken);
        return kept && kept.condition===omitted.condition
          && kept.proof.source_owner===omitted.proof.source_owner
          && kept.yes.toLowerCase()===omitted.yes.toLowerCase()
          && kept.no.toLowerCase()===omitted.no.toLowerCase();
      })) return false;
    }
    return true;
  }

  function authorTargetIssue(row) {
    const context=row.__ptContext || currentRowContext(row), target=rowTranslation(row);
    if (approvedEmpty(row)) return null;
    const expected=tokenList(rowOriginal(row)), actual=tokenList(target);
    if (!(effectiveStage(row)>0) || !rowUsesTranslation(row) || !isTemplateRow(row) || !expected.length
      || validTargetTokens(row,context,expected,actual)) return null;
    return {key:rowKey(row),translation:text(field(row,['translation','translated'],'')),
      missingTokens:expected.filter(token=>!actual.includes(token)),
      reason:context.sourceSlots?.length ? 'unproven-dynamic-omission' : 'source-proof-required'};
  }

  function hasUntranslatedWords(source, value) {
    if (!/[A-Za-z]/.test(value)) return false;
    // Symbolic calls retain source names/argument identity, not untranslated
    // prose. Compare only displayed literal text on both sides.
    const prose = input => sourceMetadataText(text(input), true)
      .replace(/\{BuildingBlock:[^{}]+\}/g, '').replace(/<[^>]*>/g, '');
    const words = prose(source).match(/[A-Za-z][A-Za-z']*/g) || [];
    const translated = prose(value);
    return words.some(word => word.length > 2 && word.toLowerCase() !== 'br' && translated.includes(word));
  }

  function sourceVariants(value) {
    const source = sourceKey(value);
    const variants = [source];
    // Include nested choice leaves as well as the outer alternatives.  A slot
    // may contain a choice such as `{{hit|force} you {staggering|backward}|…}`;
    // indexing only the first level leaves `hit`/`staggering` rows unowned.
    const visit = expression => {
      for (const brace of outerBraceExpressions(expression)) {
        variants.push(brace);
        for (const alternative of splitAlternatives(brace)) {
          const normalized = sourceKey(alternative);
          if (normalized) variants.push(normalized);
          visit(alternative);
        }
      }
    };
    visit(source);
    return [...new Set(variants.filter(Boolean))];
  }

  function translatedLeaf(source, scope) {
    const exact = sourceKey(source);
    const rows = scope?.rowsByOriginal instanceof Map
      ? (scope.rowsByOriginal.get(exact) || [])
      : (scope?.rows || []).filter(row => sourceKey(rowOriginal(row)) === exact);
    if (!rows.length) return { found: false, value: '' };
    if (scope?.exactContract && rows.length !== 1) return { found: false, value: '' };
    const occurrence = scope.cursors.get(exact) || 0;
    if (occurrence >= rows.length) return { found: false, value: '' };
    const row = rows[occurrence];
    scope.cursors.set(exact, occurrence + 1);
    return { found: true, value: rowIsActive(row) ? rowTranslation(row) : '', row };
  }

  function noteFallback(fallback, source) {
    if (!fallback) return;
    fallback.used = true;
    const value = sourceKey(source);
    if (value && !fallback.leaves.includes(value)) fallback.leaves.push(value);
  }

  function renderOnlyEdges(value) {
    const source = sourceKey(value);
    if (!source.includes('<')) return { prefix: '', content: source, suffix: '' };
    const prefix = source.match(/^(?:<br\s*\/?>\s*)+/i)?.[0] || '';
    const rest = source.slice(prefix.length);
    const suffix = rest.match(/(?:\s*<br\s*\/?>)+$/i)?.[0] || '';
    return { prefix, content: rest.slice(0, rest.length - suffix.length), suffix };
  }

  function resolveExpression(expression, index, stack, fallback, scope, preserveOptionSpacing = false) {
    const source = text(expression).trim();
    if (source === '∅') return '';
    if (!source) return '';
    const seen = stack || new Set();
    if (seen.has(source)) {
      if (fallback?.bodyDisplays) fallback.bodyDisplays = null;
      return '';
    }
    seen.add(source);

    const child = scope?.childByExpanded instanceof Map
      ? (scope.childByExpanded.get(sourceKey(source)) || [])[0]
      : (scope?.childBodies || []).find(row => sourceKey(expandedBodySource(row)) === sourceKey(source));
    if (child && scope?.preferChildBodies) {
      // The child's own slot may have this exact expanded expression. It is
      // a new body scope, not expression recursion; resolveBody keeps the
      // occurrence-identity guard that still rejects actual body cycles.
      seen.delete(source);
      if (approvedEmpty(child)) return '';
      const nested = resolveBody(child, index, new Set(seen), fallback, true);
      return nested || (fallback ? source : '');
    }


    let direct = translatedLeaf(source, scope);
    const edges = !direct.found && source.includes('<') ? renderOnlyEdges(source) : null;
    const wrapped = edges && (edges.prefix || edges.suffix);
    if (wrapped) direct = translatedLeaf(edges.content, scope);
    if (direct.found && approvedEmpty(direct.row)) {
      seen.delete(source);
      return wrapped ? edges.prefix + edges.suffix : '';
    }
    if (direct.found && direct.value && !tokenList(direct.value).length) {
      seen.delete(source);
      return wrapped ? edges.prefix + direct.value + edges.suffix : direct.value;
    }
    if (direct.found && !direct.value) {
      seen.delete(source);
      noteFallback(fallback, source);
      return fallback ? source : '';
    }

    if (child) {
      seen.delete(source);
      if (approvedEmpty(child)) return '';
      const nested = resolveBody(child, index, new Set(seen), fallback, true);
      return nested || (fallback ? source : '');
    }

    if (choiceBounds(source)) {
      let complete = true;
      // Match an exact owned scalar before treating its literal pipe as syntax.
      const literalRanges = (scope?.rows || []).flatMap(row => {
        const original = rowOriginal(row);
        if (!original.includes('|') || /[{}]/.test(original)) return [];
        const start = source.indexOf(original);
        if (start < 1 || source.indexOf(original, start + 1) >= 0
          || !/[{|]$/.test(source.slice(0, start).trimEnd())
          || !/^[}|]/.test(source.slice(start + original.length).trimStart())) return [];
        return [{ start, end: start + original.length }];
      });
      const rendered = alternativeRanges(source, true, literalRanges).map(({ value: alternative }) => {
        if (!alternative.trim()) return '';
        const nested = resolveExpression(alternative, index, new Set(seen), fallback, scope);
        if (!nested) {
          const key = sourceKey(alternative);
          const leaves = scope?.rowsByOriginal?.get(key) || [];
          const occurrence = Math.max(0, (scope?.cursors?.get(key) || 1) - 1);
          if (approvedEmpty(leaves[occurrence])) return '';
          complete = false;
          noteFallback(fallback, alternative);
          return alternative;
        }
        // An untranslated branch retains its source boundary whitespace;
        // trimming it here can join a missing leaf directly to fixed prose.
        return nested === alternative.trim() || preserveOptionSpacing
          ? alternative.replace(alternative.trim(), () => nested) : nested;
      });
      // Preserve every choice, including an intentionally empty final branch.
      if (complete || fallback) {
        seen.delete(source);
        return '{' + rendered.join('|') + '}';
      }
    }
    const rendered = resolveMixedExpression(source, index, seen, fallback, scope);
    seen.delete(source);
    return rendered;
  }

  function resolveMixedExpression(source, index, seen, fallback, scope) {
    let rendered = '';
    let changed = false;
    let cursor = 0;
    for (const nested of outerBraceExpressions(source)) {
      const start = source.indexOf(nested, cursor);
      const end = start + nested.length;
      const adjacent = source[start - 1] === '}' || source[end] === '{';
      const replacement = resolveExpression(nested, index, new Set(seen), fallback, scope, adjacent);
      rendered += source.slice(cursor, start) + (replacement || nested);
      cursor = end;
      if (replacement) changed = true;
    }
    rendered += source.slice(cursor);
    if (scope?.exactContract) {
      if (changed) return rendered;
      noteFallback(fallback, source);
      return fallback ? source : '';
    }
    const leafRows = scope?.activeLeafRows || (scope?.rows || [])
      .filter(row => rowIsActive(row) && !tokenList(rowTranslation(row)).length)
      .sort((left, right) => rowOriginal(right).length - rowOriginal(left).length);
    for (const row of leafRows) {
      const original = rowOriginal(row);
      if (!original || rendered.indexOf(original) < 0) continue;
      rendered = rendered.split(original).join(rowTranslation(row));
      changed = true;
    }
    if (changed && (!hasUntranslatedWords(source, rendered) || fallback)) return rendered;
    if (fallback) {
      noteFallback(fallback, source);
      return source;
    }
    return '';
  }

  // A resolver is local to one rebuild. Its source index is complete before
  // body rendering starts, so a cached lexical lookup cannot outlive that
  // snapshot or borrow the candidates of another file/rebuild.
  const completeBranchSourcesByIndex = new WeakMap();
  function completeBranchCandidateRows(index, expression, members) {
    if (members) return members;
    const choices = outerBraceExpressions(expression).filter(choice => splitAlternatives(choice).length > 1);
    if (!choices.length) return index.byOriginal.get(expression) || [];
    const prefix = expression.slice(0, expression.indexOf(choices[0]));
    // A leading choice supplies no fixed prefix. Retain the exact full scan
    // in that case; the branch proof below still decides admission.
    if (!prefix) return index.rows;
    let sources = completeBranchSourcesByIndex.get(index);
    if (!sources) {
      sources = [...index.byOriginal.keys()].sort();
      completeBranchSourcesByIndex.set(index, sources);
    }
    let lower = 0, upper = sources.length;
    while (lower < upper) {
      const middle = (lower + upper) >>> 1;
      if (sources[middle] < prefix) lower = middle + 1;
      else upper = middle;
    }
    const candidates = [];
    for (let position = lower; position < sources.length && sources[position].startsWith(prefix); position++)
      candidates.push(...index.byOriginal.get(sources[position]));
    return candidates;
  }

  function completeBranchFallbackRow(index, body, source) {
    const members = index.membersByBody.get(body);
    const approved = row => {
      return row !== body && rowIsActive(row) && !index.bodySet.has(row)
        && sameIndexedFile(index, body, row)
        && (index.exactOccurrences.get(exactOccurrenceKey(row)) || []).length === 1
        && (!members || members.includes(row))
        && /[\u3400-\u9fff]/u.test(rowTranslation(row));
    };
    const normalizedSource = sourceKey(source);
    const choicesByExpression = new Map();
    const matchesBranch = candidate => {
      const target = sourceKey(rowOriginal(candidate));
      const memo = new Map();
      // Follow only positions in the candidate, preserving fixed text and
      // admitting nested choices through their declared options.
      const match = (expression, offset) => {
        const key = compositeKey(expression, offset);
        if (memo.has(key)) return memo.get(key);
        const ends = new Set();
        memo.set(key, ends);
        if (target.startsWith(expression, offset)) ends.add(offset + expression.length);
        let choices = choicesByExpression.get(expression);
        if (!choices) {
          choices = outerBraceExpressions(expression).filter(choice => splitAlternatives(choice).length > 1);
          choicesByExpression.set(expression, choices);
        }
        if (!choices.length) return ends;
        let positions = new Set([offset]);
        let cursor = 0;
        for (const choice of choices) {
          const start = expression.indexOf(choice, cursor);
          const literal = expression.slice(cursor, start);
          const next = new Set();
          for (const position of positions) {
            if (!target.startsWith(literal, position)) continue;
            const at = position + literal.length;
            if (target.startsWith(choice, at)) next.add(at + choice.length);
            for (const option of splitAlternatives(choice))
              for (const end of match(option === '∅' ? '' : option, at)) next.add(end);
          }
          positions = next;
          if (!positions.size) break;
          cursor = start + choice.length;
        }
        const tail = expression.slice(cursor);
        for (const position of positions)
          if (target.startsWith(tail, position)) ends.add(position + tail.length);
        return ends;
      };
      return match(normalizedSource, 0).has(target.length);
    };
    const candidates = completeBranchCandidateRows(index, normalizedSource, members).filter(approved).filter(matchesBranch);
    return candidates.length === 1 ? candidates[0] : null;
  }

  function fallbackBodyTemplate(body, index, context, values, bindings, fallback) {
    const original = rowOriginal(body);
    if (isCanonicalTemplateRow(body) || Array.isArray(context.templateMembers)
      || (isTemplateRow(body) && bindings.length && (!rowUsesTranslation(body) || rowTranslation(body) === original))) {
      if (fallback) {
        fallback.used = true;
        fallback.targetTemplate = true;
      }
      if (original) return original;
    }
    const fullSentence = contextFullSentence(context, original);
    const source = contextSourceExpression(context, original) || fullSentence || original;
    let template = source;
    for (const token of tokenList(template)) {
      if (values[token] !== undefined) template = template.split(token).join(values[token]);
    }
    if (template && !tokenList(template).length && !hasUntranslatedWords(source, template)) return template;
    if (!rowIsActive(body)) return '';
    // An authored but invalid root may have a unique translated complete branch.
    const slots = context.slots.length ? context.slots : context.targetSlots;
    const expanded = slots.reduce((value, slot) => value.split(slot.token).join(slot.expression), source);
    return rowTranslation(completeBranchFallbackRow(index, body, fullSentence && fullSentence !== source ? fullSentence : expanded));
  }

  function displayTemplate(body, index, template) {
    const members = fastRows(index.compactMembers, body).filter(row =>
      !row.__ptContext.ownerTokens.length && rowUsesTranslation(row) && !index.bodySet.has(row)
      && !tokenList(rowTranslation(row)).length);
    if (!members.length) return template;
    const source = rowOriginal(body);
    const tokens = tokenList(source);
    const targetTokens = tokenList(template);
    const parts = template.split(TOKEN_RE);
    const fixed = source.split(TOKEN_RE);
    for (const row of members) {
      const position = fixed.findIndex(part => part.trim() === rowOriginal(row));
      if (position < 0 || !rowOriginal(row)) continue;
      // A fixed leaf may replace only its unchanged gap between the same two slots.
      const gap = position ? targetTokens.indexOf(tokens[position - 1]) + 1 : 0;
      if ((position && !gap) || tokens[position] !== targetTokens[gap]
        || parts[gap].trim() !== rowOriginal(row)) continue;
      parts[gap] = normalizeTargetText(row);
    }
    return parts.map((part, i) => part + (targetTokens[i] || '')).join('');
  }

  function resolveBody(body, index, stack, fallback, preserveEdges = false, target) {
    if (!body || approvedEmpty(body)) return '';
    const context = body.__ptContext || currentRowContext(body);
    const seen = stack || new Set();
    if (seen.has(body)) {
      if (fallback?.bodyDisplays) fallback.bodyDisplays = null;
      return '';
    }
    seen.add(body);
    const values = Object.create(null);
    const bindings = bindingsForBody(index, body);
    const authoredTargetTemplate = target ?? translatedTemplate(body, true);
    const authoredHasFixedTranslation = authoredTargetTemplate && hasCjkOutsideTokens(authoredTargetTemplate);
    const authoredTargetTokens = new Set(tokenList(authoredTargetTemplate));
    for (const binding of bindings) {
      // Legacy target-only body rows keep translated alternatives in
      // `targetSlots`, while the source expressions are supplied by the
      // adjacent complete-sentence row.  Bind through the resolved binding,
      // not the source context array, so the two layouts share one path.
      const slot = context.slots[binding.sourceIndex]
        || context.targetSlots?.[binding.sourceIndex] || binding;
      const token = slot?.token || binding.token;
      if (!binding.sourceKey || binding.sourceKey === '∅') {
        values[token] = '';
        continue;
      }
      const directRows = binding.rowsByOriginal.get(sourceKey(token)) || [];
      let replacement = '';
      let resolvedEmpty = false;
      for (const row of directRows) {
        if (approvedEmpty(row)) { resolvedEmpty = true; break; }
        const value = rowIsActive(row) ? rowTranslation(row) : '';
        if (value && !tokenList(value).length) { replacement = value; break; }
      }
      const scope = {
        rows: binding.rows,
        rowsByOriginal: binding.rowsByOriginal,
        childBodies: binding.childBodies,
        childByExpanded: binding.childByExpanded,
        activeLeafRows: binding.activeLeafRows,
        preferChildBodies: binding.preferChildBodies,
        strictOccurrence: (context.templateSlotSources || []).some(item => item.token === binding.token),
        exactContract: Array.isArray(context.templateMembers),
        cursors: new Map(),
      };
      const fixedReference = !binding.rows.length && !binding.childBodies.length
        && /^\s*\[[^\[\]]+\]\s*$/u.test(binding.sourceExpression)
        && binding.sourceKey !== binding.tokenKey && !outerBraceExpressions(binding.sourceExpression).length;
      if (!replacement && !resolvedEmpty && !(fixedReference && authoredTargetTemplate && authoredHasFixedTranslation)) {
        replacement = binding.sourceSlot || binding.childBodyPaths.size || binding.childWindows?.size || binding.literalBranches?.length
          || scope.strictOccurrence || /^\s*\{\s*"/.test(binding.sourceExpression)
          ? resolveLiteralBranches(binding, index, seen, fallback, scope)
          : resolveExpression(binding.sourceExpression, index, new Set(seen), fallback, scope);
      }
      resolvedEmpty ||= replacement === '' && (Boolean(binding.sourceSlot) || binding.rows.some(row =>
        index.originalKey.get(row) === binding.sourceKey && approvedEmpty(row))
        || binding.childBodies.some(child => !binding.childBodyPaths.get(child)?.length && approvedEmpty(child)));
      if (!replacement && !resolvedEmpty && binding.targetFallbackExpression
          && !(fixedReference && authoredTargetTemplate && authoredHasFixedTranslation)) replacement = binding.targetFallbackExpression;
      const authoredKeepsToken = authoredTargetTokens.has(token);
      if (fixedReference && authoredTargetTemplate && authoredHasFixedTranslation
          && !replacement && !isCanonicalTemplateRow(body)) {
        // A translated root may intentionally omit a runtime reference after
        // replacing it with surrounding Chinese.  If the authored target
        // still retains the token, however, preserve its source bracket so
        // the complete sentence cannot silently lose the runtime reference.
        binding.targetExpression = '';
        values[token] = '';
      } else {
        const fixedTarget = fixedReference && authoredKeepsToken
          ? text(binding.sourceExpression) : '';
        binding.targetExpression = replacement || fixedTarget;
        if (replacement || fixedTarget || resolvedEmpty) values[token] = resolvedEmpty ? '' : replacement || fixedTarget;
      }
    }
    const targetTemplate = authoredTargetTemplate;
    const template = targetTemplate || fallbackBodyTemplate(body, index, context, values, bindings, fallback);
    if (!template) {
      seen.delete(body);
      return '';
    }
    let rendered = replaceTokenIdentity(displayTemplate(body, index, template), values);
    for (const token of tokenList(rendered)) {
      if (values[token] !== undefined) rendered = rendered.split(token).join(values[token]);
    }
    // A canonical row may have been overwritten with one translated leaf.
    // Its source-template fallback then leaves English fixed text around the
    // correctly translated leaf. Reuse a translated complete branch whenever
    // one is present, preserving the fixed Chinese skeleton and all leaves.
    // English inside a missing slot is already the legitimate partial
    // fallback. Do not replace a valid translated skeleton with one branch.
    if (!targetTemplate && rowIsActive(body)) {
      const fullSentence = contextFullSentence(context, rowOriginal(body));
      if (fullSentence && hasUntranslatedWords(fullSentence, rendered)) {
        const candidate = completeBranchFallbackRow(index, body, fullSentence);
        if (candidate) rendered = rowTranslation(candidate);
      }
    }
    seen.delete(body);
    if (preserveEdges && isTemplateRow(body)) {
      // Lookup/template validation is trimmed; the admitted child row's
      // actual skeleton still owns its fixed boundary whitespace.
      const rawTemplate = targetTemplate
        ? text(field(body, ['translation', 'translated'], ''))
        : text(field(body, ['original', 'source'], ''));
      if (rawTemplate.trim() !== rawTemplate) {
        rendered = (rawTemplate.match(/^\s*/)?.[0] || '') + rendered + (rawTemplate.match(/\s*$/)?.[0] || '');
      }
    }
    if (preserveEdges) fallback?.bodyDisplays?.set(body, rendered);
    return rendered;
  }

  function expandedBodySource(body, displayCalls = false) {
    const context = body.context && typeof body.context === 'object'
      ? body.context : (body.__ptContext || currentRowContext(body));
    const sourceExpression = contextSourceExpression(context, rowOriginal(body));
    let source = sourceExpression || (isTemplateRow(body) ? rowOriginal(body) : contextFullSentence(context, rowOriginal(body))) || rowOriginal(body);
    for (const slot of context.slots) {
      // Compact body slots label opaque calls as name(…) in the child
      // and {BuildingBlock:name} in the surrounding branch.
      const call = displayCalls && slot.expression.match(/^([\w-]+)\((?:…)?\)$/u);
      if (source.includes(slot.token)) source = source.split(slot.token).join(call ? `{BuildingBlock:${call[1]}}` : slot.expression);
    }
    return source.replace(/∅/g, '');
  }

  function isLegacyTargetOnlyBody(body, context) {
    const key = text(field(body, ['key'], '')).toLowerCase();
    const targetSlots = Array.isArray(context?.targetSlots) ? context.targetSlots : [];
    const slots = context?.slots?.length ? context.slots : targetSlots;
    return key.match(TEMPLATE_SUFFIX_RE)?.[1] === 'body_template'
      && !sourceKey(contextSourceExpression(context))
      && slots.length > 0
      && slots.some(slot => hasChinese(slot.expression));
  }

  function legacyBodyCompatibility(index, body) {
    const context = body.__ptContext || currentRowContext(body);
    if (!context.targetSlots.length && !context.slots.length) return null;
    if (index.compatibilityByBody.has(body)) return index.compatibilityByBody.get(body);
    if (!isLegacyTargetOnlyBody(body, context)) {
      index.compatibilityByBody.set(body, null);
      return null;
    }
    const sourceRow = index.nextContentRow.get(body);
    const completeSource = sourceKey(sourceRow?.__ptContext?.fullSentence);
    const template = rowOriginal(body);
    const targetSlots = context.slots?.length ? context.slots : (context.targetSlots || []);
    const tokens = targetSlots.map(slot => slot.token).filter(Boolean);
    const expressions = outerBraceExpressions(completeSource);
    if (!completeSource || tokens.length !== targetSlots.length || expressions.length !== tokens.length) {
      index.compatibilityByBody.set(body, null);
      return null;
    }
    let expanded = template;
    const slots = targetSlots.map((slot, slotIndex) => {
      let expression = expressions[slotIndex];
      const targetOptions = splitAlternatives(slot.expression, false);
      if (splitAlternatives(expression, false).length === 1 && choiceBounds(expression)
        && targetOptions.length === 2 && targetOptions[1] === '') expression = expression.slice(0, -1) + '|}';
      expanded = expanded.replace(tokens[slotIndex], expression);
      return {
        token: slot.token,
        sourceExpression: expression,
        targetExpression: '',
      };
    });
    // Legacy contexts may retain a leading source call that is outside this
    // body's render window. Remove only explicit leading references, never
    // prose or another branch. A one-option legacy conditional omitted its
    // empty arm; the declared slot supplies that arm without supplying English.
    const sourceWindow = completeSource.replace(/^(?:\[[^\[\]]+\]\s*)+/, '');
    const compatibility = legacySourceShape(expanded) === legacySourceShape(sourceWindow)
      ? { completeSource: expanded.replace(/∅/g, ''), sourceRow, slots }
      : null;
    index.compatibilityByBody.set(body, compatibility);
    return compatibility;
  }

  function buildResolverIndex(rows, compactOwners, compactChildren) {
    const index = {
      rows,
      byOriginal: new Map(),
      byOwnerToken: new Map(),
      bodies: [],
      bodySet: new Set(),
      bodyOrdinal: new Map(),
      bodyBoundary: new Map(),
      position: new Map(),
      fileIdentity: new Map(),
      originalKey: new Map(),
      expandedBodyKey: new Map(),
      bodyAddresses: new Map(),
      bindingsByBody: new Map(),
      compactOwners, compactChildren, compactMembers: new Map(),
      nextContentRow: new Map(),
      compatibilityByBody: new Map(),
      exactOccurrences: new Map(), membersByBody: new Map(), ownersByMember: new Map(),
    };
    const add = (map, key, row) => {
      const value = sourceKey(key);
      if (!value) return;
      if (!map.has(value)) map.set(value, []);
      map.get(value).push(row);
    };
    let pendingBodies = [];
    for (let position = 0; position < rows.length; position += 1) {
      const row = rows[position];
      const context = row.__ptContext;
      index.position.set(row, position);
      const original = sourceKey(rowOriginal(row));
      index.originalKey.set(row, original);
      index.fileIdentity.set(row, rowFileIdentity(row));
      addExactOccurrence(index, row);
      for (const owner of compactOwners.get(row) || []) addFastRow(index.compactMembers, owner, row);
      add(index.byOriginal, original, row);
      for (const ownerToken of context.ownerTokens || []) add(index.byOwnerToken, ownerToken, row);
      if (context.isBodyTemplate && isTemplateRow(row)) {
        index.bodyAddresses.set(row, templateAddress(row));
        index.bodyOrdinal.set(row, index.bodies.length);
        index.bodies.push(row);
        index.bodySet.add(row);
        let expanded = contextSourceExpression(context, original) || rowOriginal(row);
        for (const slot of context.slots) expanded = expanded.split(slot.token).join(slot.expression);
        index.expandedBodyKey.set(row, sourceKey(expanded.replace(/∅/g, '')));
        pendingBodies.push(row);
      } else if (pendingBodies.length && context.fullSentence) {
        for (const body of pendingBodies) index.nextContentRow.set(body, row);
        pendingBodies = [];
      }
    }
    index.uniqueOccurrences = new Set();
    for (const matches of index.exactOccurrences.values()) {
      if (matches.length === 1) index.uniqueOccurrences.add(matches[0]);
    }
    for (const body of index.bodies) {
      const compatibility = legacyBodyCompatibility(index, body);
      if (!compatibility) continue;
      index.expandedBodyKey.set(body, sourceKey(compatibility.completeSource));
    }
    if (index.bodies.some(body => body.__ptContext.sourcePointer || Array.isArray(body.__ptContext.templateMembers))) {
      indexTemplateMembers(index);
    }
    return index;
  }

  // Export identity spans the known transport parts of one source file. API
  // IDs and physical file IDs stay on each row for selection and writeback.
  // Duplicates across parts remain ambiguous; joining is not deduplication.
  function physicalRowFile(row) {
    const path = physicalRoute(field(row, ['__file', 'relative_path', 'path', 'relativePath'], ''));
    if (path) return path;
    const file = field(row, ['file'], '');
    if (file && typeof file === 'object') return selectedFile(file) || text(file.id);
    return text(file || field(row, ['fileId', 'file_id'], ''));
  }

  function exactOccurrenceKey(row, reference = row) {
    const { key, original } = reference || {};
    return compositeKey(rowFileIdentity(row), typeof key, key, typeof original, original);
  }

  function addExactOccurrence(index, row) {
    const key = exactOccurrenceKey(row);
    if (!index.exactOccurrences.has(key)) index.exactOccurrences.set(key, []);
    index.exactOccurrences.get(key).push(row);
  }

  function pointerMatchesMember(index, row, pointer) {
    const context = row.__ptContext || currentRowContext(row);
    if (!pointer || !context.sourcePointer) return false;
    if (context.sourcePointer === pointer) return true;
    const windowStart = context.sourceWindow?.[0];
    return index.bodySet.has(row) && windowStart !== undefined
      && pointer === `${context.sourcePointer}/${windowStart}`;
  }

  function isNavigationMember(ownerPointer, memberPointer) {
    const parts = text(memberPointer).split('/');
    const property = parts.lastIndexOf('option');
    if (property < 0) return false;
    const optionPointer = parts.slice(0, property + 1).join('/');
    // The UI label's own children are inline; its enclosing story is not.
    return ownerPointer !== optionPointer && !text(ownerPointer).startsWith(optionPointer + '/');
  }

  function memberForReference(index, body, reference) {
    const matches = index.exactOccurrences.get(exactOccurrenceKey(body, reference)) || [];
    const pointerMatches = matches.filter(row => pointerMatchesMember(index, row, reference?.source_pointer || ''));
    if (pointerMatches.length === 1) return pointerMatches[0];
    return matches.length === 1 ? matches[0] : null;
  }

  function referenceForMember(context, row, index) {
    const references = (context.templateMembers || []).filter(item =>
      item?.key === row.key && item?.original === row.original);
    const pointerMatches = references.filter(reference =>
      pointerMatchesMember(index, row, reference?.source_pointer || ''));
    if (pointerMatches.length === 1) return pointerMatches[0];
    return references.length === 1 ? references[0] : null;
  }

  function indexTemplateMembers(index) {
    for (const body of index.bodies) {
      const context = body.__ptContext || currentRowContext(body);
      if (!Array.isArray(context.templateMembers)) continue;
      index.membersByBody.set(body, []);
      const own = index.exactOccurrences.get(exactOccurrenceKey(body)) || [];
      if (own.length !== 1) continue;
      const members = [];
      for (const reference of context.templateMembers) {
        if (typeof reference?.key !== 'string' || typeof reference?.original !== 'string') continue;
        // Key and source text alone do not identify repeated occurrences. A
        // source pointer may disambiguate them; otherwise keep the member
        // unresolved instead of letting API row order select one.
        const member = memberForReference(index, body, reference);
        if (!member || member === body) continue;
        const memberContext = member.__ptContext || currentRowContext(member);
        if (isNavigationMember(context.sourcePointer, reference.source_pointer || memberContext.sourcePointer)) continue;
        if (reference.source_pointer && memberContext.sourcePointer
          && reference.source_pointer !== memberContext.sourcePointer) {
          const windowStart = memberContext.sourceWindow?.[0];
          if (!index.bodySet.has(member) || windowStart === undefined
            || reference.source_pointer !== `${memberContext.sourcePointer}/${windowStart}`) continue;
        }
        const owners = memberContext.templateOwners;
        if (!Array.isArray(owners)) continue;
        const reciprocal = owners.filter(owner => owner?.key === body.key && owner?.original === body.original);
        if (reciprocal.length !== 1) continue;
        const ownerPointer = reciprocal[0].source_pointer;
        const ownerPointers = [context.sourcePointer];
        if (context.sourcePointer && context.sourceWindow?.[0] !== undefined) {
          ownerPointers.push(`${context.sourcePointer}/${context.sourceWindow[0]}`);
        }
        if (ownerPointer && context.sourcePointer && !ownerPointers.includes(ownerPointer)) continue;
        members.push(member);
        if (!index.ownersByMember.has(member)) index.ownersByMember.set(member, []);
        index.ownersByMember.get(member).push(body);
      }
      index.membersByBody.set(body, members);
    }
    inheritSourceWindowContracts(index);
  }

  // A nested window may deliberately omit a second copy of its ancestor's
  // AST proof.  Rebind that proof by lexical pointer, never by English, key
  // prefix, source-call name, or physical adjacency.  The derived contract is
  // resolver-local; author rows and the public/index metadata stay unchanged.
  function inheritSourceWindowContracts(index) {
    const anchors = new Map();
    const pointedLeaves = new Map();
    const anchorKey = (row, pointer) => compositeKey(index.fileIdentity.get(row), pointer);
    for (const body of index.bodies) {
      for (const slot of body.__ptContext.sourceSlots || []) {
        if (!sourceWindowContainsPointer(body.__ptContext, slot.source_pointer)) continue;
        const key = anchorKey(body, slot.source_pointer);
        if (!anchors.has(key)) anchors.set(key, []);
        anchors.get(key).push({ body, slot });
      }
    }
    for (const row of index.rows) {
      if (index.bodySet.has(row)) continue;
      const pointer = row.__ptContext.sourcePointer;
      for (let prefix = pointer; prefix;) {
        const key = anchorKey(row, prefix);
        if (!pointedLeaves.has(key)) pointedLeaves.set(key, []);
        pointedLeaves.get(key).push(row);
        prefix = prefix.slice(0, prefix.lastIndexOf('/'));
      }
    }
    const candidates = (body, pointer) => {
      const result = [];
      for (let prefix = pointer; prefix;) {
        result.push(...(anchors.get(anchorKey(body, prefix)) || []));
        prefix = prefix.slice(0, prefix.lastIndexOf('/'));
      }
      return result;
    };
    const sameProof = (left, right) => left.source_owner === right.source_owner
      && JSON.stringify(left.source_node) === JSON.stringify(right.source_node);
    for (const body of index.bodies) {
      const context = body.__ptContext;
      if (!context.sourcePointer || !Array.isArray(context.sourceWindow)) continue;
      const slots = [...(context.sourceSlots || [])];
      let conflict = false;
      for (const declared of context.templateSlotSources || []) {
        const matches = candidates(body, declared.source_pointer).map(({slot}) => {
          const proof = sourceSlotValue(slot, declared.source_pointer);
          return proof.found && proof.value !== undefined ? {
            ...slot, token: declared.token, source_pointer: declared.source_pointer,
            source_node: proof.value,
          } : null;
        }).filter(Boolean);
        if (!matches.length) continue;
        if (matches.some(proof => !sameProof(matches[0], proof))) { conflict = true; break; }
        const displayed = (context.suppliedSourceSlots || context.slots || [])
          .find(slot => slot.token === declared.token)?.expression;
        if (displayed && !sourceProofDisplayMatches(matches[0].source_node, displayed)) {
          conflict = true; break;
        }
        const own = slots.find(slot => slot.token === declared.token);
        if (own && (own.source_pointer !== declared.source_pointer || !sameProof(own, matches[0]))) {
          conflict = true; break;
        }
        if (!own) slots.push(matches[0]);
      }
      if (!conflict && slots.length !== (context.sourceSlots || []).length)
        body.__ptContext = { ...context, sourceSlots: slots, sourceContractDerived:true };
    }
    // Old canonical Fight windows omit members/owners, but still declare
    // exact slot pointers. Bind an independent pointed scalar only when its
    // literal equals that exact AST/display branch. Ambiguous repeated rows
    // at one pointer are not an invitation to choose an occurrence.
    for (const body of index.bodies) {
      const context = body.__ptContext;
      if (!context.sourcePointer || !context.sourceWindow) continue;
      const members = [...(index.membersByBody.get(body) || [])];
      const existingReferences = context.templateMembers || [];
      for (const declared of context.templateSlotSources || []) {
        const expression = context.slots.find(slot => slot.token === declared.token)?.expression;
        const proof = (context.sourceSlots || []).find(slot => slot.token === declared.token);
        for (const row of pointedLeaves.get(anchorKey(body, declared.source_pointer)) || []) {
          const pointer = row.__ptContext.sourcePointer;
          // A contradictory supplied occurrence is not a missing redundant
          // edge. Keep it rejected instead of repairing a wrong member proof.
          if (existingReferences.some(ref => ref.key === row.key && ref.original === row.original)) continue;
          const owners = row.__ptContext.templateOwners;
          if (Array.isArray(owners) && owners.length && !owners.some(owner =>
            owner.key === body.key && owner.original === body.original)) continue;
          if ((pointedLeaves.get(anchorKey(body, pointer)) || []).filter(value =>
            value.__ptContext.sourcePointer === pointer).length !== 1) continue;
          const actual = sourceRenderSlotValue(proof, pointer);
          const literal = actual.found ? actual.value : sourceDisplayLiteralAt(expression,
            pointer.slice(declared.source_pointer.length));
          if (typeof literal !== 'string' || literal !== text(field(row, ['original','source'], ''))) continue;
          if (!members.includes(row)) members.push(row);
        }
      }
      const added = members.filter(row => !(index.membersByBody.get(body) || []).includes(row));
      if (!added.length) continue;
      body.__ptContext = { ...context, sourceContractDerived:true, templateMembers:[...existingReferences, ...added.map(row => ({
        key:row.key, original:row.original, source_pointer:row.__ptContext.sourcePointer,
      }))] };
      index.membersByBody.set(body, members);
      for (const member of members) {
        if (!index.ownersByMember.has(member)) index.ownersByMember.set(member, []);
        index.ownersByMember.get(member).push(body);
      }
    }
    // An ancestor can declare the same exact child via its first source item,
    // or omit a redundant child edge while still capturing its whole AST.
    // Only a complete, proved lexical slice may supply that edge.
    for (const child of index.bodies) {
      const context = child.__ptContext;
      if (!context.sourcePointer || !Array.isArray(context.sourceWindow)) continue;
      for (const {body, slot} of candidates(child, context.sourcePointer)) {
        if (body === child || !sourceWindowMemberMatches({sourceSlot:slot,ownerBody:body}, child)) continue;
        const parent = body.__ptContext;
        const members = index.membersByBody.get(body);
        if (!Array.isArray(members)) continue;
        if (!members.includes(child)) {
          const reference = { key:child.key, original:child.original,
            source_pointer:context.sourcePointer + '/' + context.sourceWindow[0] };
          body.__ptContext = { ...parent, sourceContractDerived:true, templateMembers:[...(parent.templateMembers || []), reference] };
          members.push(child);
        }
        if (!index.ownersByMember.has(child)) index.ownersByMember.set(child, []);
        const owners = index.ownersByMember.get(child);
        if (!owners.includes(body)) owners.push(body);
      }
    }
    // Compact fight projections have exact reciprocal occurrence contracts
    // but no native SourceSlotProof.  Their already-declared descendant rows
    // can pass through a child scope only when that child's entire pointed
    // branch is an exact subtree of the parent's declared source expression.
    for (const child of index.bodies) {
      let context = child.__ptContext;
      if (!context.sourcePointer || !context.sourceWindow) continue;
      const inherited = [...(index.membersByBody.get(child) || [])];
      const existingReferences = context.templateMembers || [];
      for (const owner of index.ownersByMember.get(child) || []) {
        const parent = owner.__ptContext;
        const expanded = rowOriginal(child).replace(TOKEN_RE, token =>
          (context.slots || []).find(slot => slot.token === token)?.expression ?? token);
        const nativeQualified = (parent.sourceSlots || []).some(slot =>
          sourceWindowMemberMatches({sourceSlot:slot,ownerBody:owner}, child));
        const qualified = nativeQualified || (parent.templateSlotSources || []).some(declared => {
          const source = parent.slots.find(slot => slot.token === declared.token);
          return source && exactChildBranchPath(source.expression, sourceKey(expanded),
            context.sourcePointer, declared.source_pointer, false, parent.templateMembers, expanded) !== null;
        });
        if (!qualified) continue;
        for (const member of index.membersByBody.get(owner) || []) {
          if (member === child) continue;
          const pointed = member.__ptContext.sourcePointer;
          if (!pointed?.startsWith(context.sourcePointer + '/')) continue;
          const first = pointed.slice(context.sourcePointer.length + 1).split('/')[0];
          if (!/^(0|[1-9]\d*)$/.test(first) || Number(first) < context.sourceWindow?.[0]
            || Number(first) >= context.sourceWindow?.[1]) continue;
          // Missing redundant child edges may inherit an ancestor's exact
          // render occurrence; contradictory supplied pointers still reject.
          if (existingReferences.some(ref => ref.key === member.key && ref.original === member.original
            && ref.source_pointer && ref.source_pointer !== pointed)) continue;
          if (!inherited.includes(member)) inherited.push(member);
        }
      }
      if (inherited.length === (index.membersByBody.get(child) || []).length) continue;
      const references = [...existingReferences];
      for (const row of inherited) if (!references.some(ref => ref.key === row.key && ref.original === row.original))
        references.push({ key:row.key, original:row.original, source_pointer:row.__ptContext.sourcePointer });
      context = { ...context, sourceContractDerived:true, templateMembers:references };
      child.__ptContext = context;
      index.membersByBody.set(child, inherited);
    }
  }

  // Legacy exports predate Template members/owners metadata.  Their rows are
  // still structurally identifiable: a child body expands to one of the
  // parent's declared source slots, while its leaves expand to the child's
  // own slots.  Build that relation over the whole physical row set so API
  // response order cannot decide whether a row belongs to a parent.
  function sameIndexedFile(index, left, right) {
    const leftFile = index.fileIdentity.get(left) || '';
    const rightFile = index.fileIdentity.get(right) || '';
    return !leftFile || !rightFile || leftFile === rightFile;
  }

  function prepareBindingScope(index, binding) {
    // An exact key/original occurrence shared by multiple rows cannot be
    // safely attributed to this slot.  Keep the assignment fail-closed even
    // when one duplicate happens to carry a translated value.
    binding.rows = binding.rows.filter(row => index.uniqueOccurrences.has(row));
    binding.rowsByOriginal = new Map();
    for (const row of binding.rows) {
      if (binding.literalBranchRows?.has(row)) continue;
      const original = index.originalKey.get(row) || sourceKey(rowOriginal(row));
      if (!binding.rowsByOriginal.has(original)) binding.rowsByOriginal.set(original, []);
      binding.rowsByOriginal.get(original).push(row);
    }
    // A compact export can name the outer owner even when the scalar is
    // inside a child selector. Share only the proved occurrence for display.
    const body = binding.ownerBody;
    let inherited = index.inheritedCompactLeaves?.get(body);
    if (!inherited) {
      index.inheritedCompactLeaves ??= new WeakMap();
      index.inheritedCompactLeaves.set(body, inherited = []);
      const address = index.bodyAddresses.get(body);
      if (address && !body.__ptContext.sourcePointer && !body.__ptContext.templateMembers) {
        const ancestors = new Set();
        for (const owner of index.compactMembers.keys()) {
          const parent = index.bodyAddresses.has(owner) ? index.bodyAddresses.get(owner) : templateAddress(owner);
          if (addressContains(parent, address)) ancestors.add(owner);
        }
        if (ancestors.size) {
          for (const [row, owners] of index.compactOwners) {
            if (owners.has(body) || index.bodySet.has(row)) continue;
            let inheritedOwner = false;
            for (const owner of owners) if (ancestors.has(owner)) { inheritedOwner = true; break; }
            if (!inheritedOwner || !compactOwnerContains(body, row)) continue;
            const [ordinal, ...path] = compactMemberPath(body, row);
            if (!/^\d+$/.test(ordinal) || !path.length) continue;
            inherited.push({ row, path: path.join('/') });
          }
        }
      }
    }
    const slots = index.bindingsByBody.get(body);
    for (const { row, path } of inherited) {
      const key = index.originalKey.get(row);
      if (binding.rowsByOriginal.has(key) || sourceDisplayLiteralAt(binding.sourceExpression, path, index) !== row.original
        || slots.some(slot => slot !== binding && sourceDisplayLiteralAt(slot.sourceExpression, path, index) === row.original)) continue;
      if (legacyOccurrenceCandidates(binding.sourceExpression, rowOriginal(row)).length === 1) binding.rowsByOriginal.set(key, [row]);
    }
    binding.childByExpanded = new Map();
    for (const row of binding.childBodies) {
      const expanded = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
      if (!binding.childByExpanded.has(expanded)) binding.childByExpanded.set(expanded, []);
      binding.childByExpanded.get(expanded).push(row);
    }
    binding.activeLeafRows = binding.rows
      .filter(row => !binding.literalBranchRows?.has(row) && rowIsActive(row)
        && !tokenList(rowTranslation(row)).length)
      .sort((left, right) => rowOriginal(right).length - rowOriginal(left).length);
  }

  function sourceAstExpression(expression) {
    const source = text(expression).trim();
    if (!/^\{\s*"/.test(source)) return null;
    try {
      const node = JSON.parse(source);
      return node && !Array.isArray(node) && typeof node === 'object'
        && ['condition', 'sequence', 'cycle', 'random', 'tag'].some(name => owns(node, name)) ? node : null;
    } catch (_) { return null; }
  }

  function sourceSlotValue(slot, pointer) {
    if (!slot || !(pointer === slot.source_pointer || pointer.startsWith(slot.source_pointer + '/'))) return { found: false };
    let value = slot.source_node;
    for (const encoded of pointer.slice(slot.source_pointer.length).split('/').slice(1)) {
      const part = encoded.replace(/~1/g, '/').replace(/~0/g, '~');
      if (value == null || typeof value !== 'object' || !owns(value, part)) return { found: true, value: undefined };
      value = value[part];
    }
    return { found: true, value };
  }

  function sourceWindowContainsPointer(context, pointer) {
    if (!context.sourcePointer || !Array.isArray(context.sourceWindow)
      || !pointer?.startsWith(context.sourcePointer + '/')) return false;
    const first = pointer.slice(context.sourcePointer.length + 1).split('/')[0];
    return /^(0|[1-9]\d*)$/.test(first) && Number(first) >= context.sourceWindow[0]
      && Number(first) < context.sourceWindow[1];
  }

  function sourceRenderSlotValue(slot, pointer) {
    if (!slot || !(pointer === slot.source_pointer || pointer.startsWith(slot.source_pointer + '/'))) return {found:false};
    let value = slot.source_node;
    for (const encoded of pointer.slice(slot.source_pointer.length).split('/').slice(1)) {
      const part = encoded.replace(/~1/g,'/').replace(/~0/g,'~');
      if (!Array.isArray(value)) {
        const selector = value && ['sequence','cycle','random','tag'].find(name => Array.isArray(value[name]));
        const fields = value && owns(value,'condition') ? ['then','otherwise'] : selector ? [selector] : [];
        if (!fields.includes(part)) return {found:false};
      }
      if (value == null || !owns(value,part)) return {found:true,value:undefined};
      value = value[part];
    }
    return {found:true,value};
  }

  function sourceDisplayLiteralAt(expression, relative, index) {
    if (!expression) return undefined;
    const trees = index && (index.sourceDisplayTrees ??= new Map());
    let tree = trees?.get(expression);
    if (!tree) {
      try { tree = { root: parseBraceExpr(expression), literals: new Map() }; }
      catch (_) { return undefined; }
      trees?.set(expression, tree);
    }
    if (!tree.literals.has(relative)) tree.literals.set(relative, displayLiteralAtPath(tree.root, relative));
    return tree.literals.get(relative);
  }

  function displayLiteralAtPath(node, relative) {
    const parts = relative.split('/').filter(Boolean);
    for (let offset = 0; offset < parts.length;) {
      const field = parts[offset++];
      if (field === 'then' || field === 'otherwise' || ['sequence','cycle','random','tag'].includes(field)) {
        const option = field === 'then' ? 0 : field === 'otherwise' ? 1 : Number(parts[offset++]);
        const choices = node?.type === 'sequence' ? node.children.filter(child =>
          child.type === 'choice' || child.type === 'branch') : [node];
        if (choices.length !== 1 || !Number.isInteger(option) || option < 0
          || !choices[0]?.options?.[option]) return undefined;
        node = choices[0].options[option];
      } else if (/^(0|[1-9]\d*)$/.test(field) && node?.type === 'sequence') {
        node = node.children?.[Number(field)];
      } else return undefined;
    }
    if (node?.type === 'sequence' && node.children?.length === 1) node = node.children[0];
    return node?.type === 'text' && !node.opaqueReference ? node.value : undefined;
  }

  function opaqueSourceEvidenceMatches(node, expression) {
    if (!node || typeof node.buildingBlock !== 'string') return true;
    const displayed = text(expression).trim();
    if (displayed === opaqueSourceCall(node) || displayed === '{BuildingBlock:' + node.buildingBlock + '}'
      || displayed === '[' + node.buildingBlock + ']') return true;
    try { return JSON.stringify(JSON.parse(displayed)) === JSON.stringify(node); }
    catch (_) { return false; }
  }

  function sourceProofDisplayMatches(node, expression) {
    if (node && typeof node.buildingBlock === 'string') return opaqueSourceEvidenceMatches(node,expression);
    const shape = value => {
      let result=withoutEmptyBranchMarkers(value).replace(/\s+/g,' ').trim(),previous;
      do { previous=result;result=result.replace(/\{(?:\s*\|)+\s*\}/g,''); } while(result!==previous);
      return result;
    };
    try {
      // Legacy public expressions abbreviate captured calls, including calls
      // nested inside a selector. Qualify each display position against its
      // already pointer-bound AST; never strip arbitrary parameters or use a
      // callee name to merge separate occurrences. The complete renderer still
      // uses the captured node (and therefore publishes all original args).
      const calls=[];
      const escapeRegExp=value=>value.replace(/[.*+?^${}()|[\]\\]/g,'\\$&');
      const render = value => {
        if (typeof value==='string') return value;
        if (Array.isArray(value)) return value.map(render).join('');
        if (!value || typeof value!=='object') return '';
        if (owns(value,'condition')) return '{' + render(value.then || []) + '|' + render(value.otherwise || []) + '}';
        const kind=['sequence','cycle','random','tag'].find(name=>Array.isArray(value[name]));
        if (kind) return (kind==='tag'?'[':'{') + value[kind].map(render).join('|') + (kind==='tag'?']':'}');
        if (typeof value.buildingBlock==='string') {
          const marker='\u0000source-call-' + calls.length + '\u0000';
          calls.push({marker,node:value});return marker;
        }
        return symbolicSourceNode(value);
      };
      let pattern=escapeRegExp(shape(render(node)));
      for (const call of calls) pattern=pattern.replace(call.marker,'(?:' + [opaqueSourceCall(call.node),
        '{BuildingBlock:' + call.node.buildingBlock + '}', '[' + call.node.buildingBlock + ']']
        .map(value=>escapeRegExp(shape(value))).join('|') + ')');
      return new RegExp('^' + pattern + '$','u').test(shape(sourceMetadataText(expression,true)));
    }
    catch (_) { return false; }
  }

  function compatibleSourceExecution(parent,child) {
    const beforeContext=parent.__ptContext || currentRowContext(parent);
    const afterContext=child.__ptContext || currentRowContext(child);
    const execution = row => {
      const raw=(row.__ptContext || currentRowContext(row)).raw;
      return text(raw).match(/(?:^|[\r\n])Source execution path:\s*([^\r\n]*)/)?.[1]?.trim() || '';
    };
    const before=execution(parent),after=execution(child);
    if (!before || !after || !afterContext.sourcePointer?.startsWith(beforeContext.sourcePointer + '/')) return true;
    // A nested array can use its own execution root. The source pointer and
    // reciprocal member still identify the enclosing branch.
    if (after === 'root'
      && /^\/(?:buildingBlocks|stitches)\/[^/]+(?:\/|$)/.test(beforeContext.sourcePointer)
      && Array.isArray(beforeContext.sourceWindow) && Array.isArray(afterContext.sourceWindow)) return true;
    const parts=afterContext.sourcePointer.slice(beforeContext.sourcePointer.length + 1).split('/');
    const selectors=['cycle','sequence','random','tag'];
    const branch=parts.filter((part,index)=>['then','otherwise',...selectors].includes(part)
      || index>0 && selectors.includes(parts[index-1]));
    return after === before + (branch.length ? '/' + branch.join('/') : '');
  }

  function sourceWindowMemberMatches(binding, child) {
    const context = child.__ptContext || currentRowContext(child);
    if (!binding.sourceSlot || !context.sourcePointer || !Array.isArray(context.sourceWindow)
      || binding.ownerBody && !compatibleSourceExecution(binding.ownerBody,child)) return false;
    const proof = sourceSlotValue(binding.sourceSlot, context.sourcePointer);
    if (!proof.found || !Array.isArray(proof.value)) return false;
    const [start, end] = context.sourceWindow;
    if (!Number.isInteger(start) || !Number.isInteger(end) || start < 0 || end <= start || end > proof.value.length) return false;
    if ((context.sourceSlots || []).some(slot => {
      const actual = sourceSlotValue(binding.sourceSlot, slot.source_pointer);
      return slot.source_owner !== binding.sourceSlot.source_owner
        || !actual.found
        || JSON.stringify(actual.value) !== JSON.stringify(slot.source_node)
        || !sourceProofDisplayMatches(slot.source_node, (context.suppliedSourceSlots || context.slots || [])
          .find(item=>item.token===slot.token)?.expression || '');
    })) return false;
    const shape = value => {
      let result = withoutEmptyBranchMarkers(value).replace(/\s+/g, ' ').trim(), previous;
      do { previous = result; result = result.replace(/\{(?:\s*\|)+\s*\}/g, ''); } while (result !== previous);
      return result;
    };
    try {
      const slots = new Map((context.sourceSlots || []).map(slot => [slot.token, slot]));
      const expressions = new Map((context.slots || []).map(slot => [slot.token, slot.expression]));
      const expanded = rowOriginal(child).replace(TOKEN_RE, token => slots.has(token)
        ? symbolicSourceNode(slots.get(token).source_node) : expressions.get(token) ?? token);
      return shape(symbolicSourceNode(proof.value.slice(start, end)))
        === shape(sourceMetadataText(expanded, true));
    } catch (_) { return false; }
  }

  function scalarTargetChangesCapturedChoice(slot, pointer, source, target) {
    if (!target.includes('|') || source.includes('|')) return false;
    if (!pointer.startsWith(slot.source_pointer + '/')) return false;
    let node = slot.source_node;
    let choice = false;
    for (const encoded of pointer.slice(slot.source_pointer.length + 1).split('/')) {
      if (node && !Array.isArray(node) && typeof node === 'object'
        && (owns(node, 'condition') || ['sequence', 'cycle', 'random', 'tag'].some(name => Array.isArray(node[name])))) choice = true;
      if (node == null) return false;
      node = node[encoded.replace(/~1/g, '/').replace(/~0/g, '~')];
    }
    return choice && node === source;
  }

  function resolveSourceNode(binding, node, index, seen, fallback, scope, sourceOnly = false) {
    const body = binding.ownerBody;
    const context = body?.__ptContext || (body ? currentRowContext(body) : {});
    const pointer = binding.sourceSlot?.source_pointer
      || (context.templateSlotSources || []).find(slot => slot.token === binding.token)?.source_pointer || '';
    if (!pointer) return null;
    const sourceSlot = binding.sourceSlot || { source_pointer: pointer, source_node: node };
    const displayedReference = reference => {
      let value = sourceSlot.source_node;
      const parts = reference.source_pointer.slice(pointer.length).split('/').slice(1)
        .map(encoded => encoded.replace(/~1/g, '/').replace(/~0/g, '~'));
      for (let offset = 0; offset < parts.length; offset++) {
        const part = parts[offset];
        // Invalid display-path evidence must still participate and fail closed;
        // only an existing captured non-display field is independent navigation.
        if (!value || typeof value !== 'object' || !owns(value, part)) return true;
        if (!Array.isArray(value)) {
          const selector = value && ['sequence', 'cycle', 'random', 'tag'].find(name => Array.isArray(value[name]));
          const displayFields = value && owns(value, 'condition') ? ['then', 'otherwise'] : selector ? [selector] : [];
          // Option labels, predicates and action parameters are independent
          // source occurrences, not prose in this complete display window.
          if (!displayFields.includes(part)) {
            // Only captured navigation labels are independent display rows.
            // Unknown effects, call arguments and invalid prose paths remain
            // supplied evidence and therefore still reject this prose slot.
            if (offset === parts.length - 1 && ['option', 'debugOnlyOption'].includes(part)
                && typeof value[part] === 'string' && value[part] === reference.original) return false;
            // Map's userInfo/options labels are the same independent navigation
            // role, not all userInfo/action fields or unknown control effects.
            const mapPath = parts.slice(offset).join('/').match(/^userInfo\/options\/(0|[1-9][0-9]*)\/option$/);
            if (part === 'userInfo' && value.action === 'Map' && mapPath
                && Array.isArray(value.userInfo?.options)) {
              const label = value.userInfo.options[Number(mapPath[1])]?.option;
              if (typeof label === 'string' && label === reference.original) return false;
            }
            return true;
          }
        }
        value = value[part];
      }
      // sourceRenderSlotValue intentionally excludes options/predicates. That
      // exclusion is not invalid source evidence for the surrounding prose slot.
      const proof = sourceRenderSlotValue(sourceSlot, reference.source_pointer);
      if (!proof.found) return true;
      return true;
    };
    const references = (context.templateMembers || []).filter(reference =>
      (reference.source_pointer === pointer || reference.source_pointer?.startsWith(pointer + '/'))
      && displayedReference(reference));
    const memberValid = reference => {
      const row = memberForReference(index, body, reference);
      if (!row || !index.membersByBody.get(body)?.includes(row)) return false;
      if (index.bodySet.has(row)) return sourceWindowMemberMatches(binding, row);
      const proof = sourceSlotValue(sourceSlot, reference.source_pointer);
      return proof.found && proof.value === reference.original && text(field(row, ['original', 'source'], '')) === reference.original
        && literalMemberPointerMatches(body, row.__ptContext || currentRowContext(row), reference, context);
    };
    const render = (value, current, sourceFallback) => {
      const localRefs = references.filter(reference => reference.source_pointer === current
        || reference.source_pointer?.startsWith(current + '/'));
      const reject = sourceFallback || localRefs.some(reference => !memberValid(reference));
      const exact = localRefs.filter(reference => reference.source_pointer === current);
      if (!reject && exact.length === 1) {
        const row = memberForReference(index, body, exact[0]);
        if (!sourceOnly && index.bodySet.has(row) && row !== body && (row.__ptContext || currentRowContext(row)).sourcePointer === current)
          return resolveBody(row, index, new Set(seen), fallback, true);
        if (!sourceOnly && typeof value === 'string' && value === exact[0].original) {
          const target = rowUsesTranslation(row) ? normalizeTargetText(row) : '';
          // A scalar author's literal pipe cannot invent a selector arm.
          // Keep the original row/stage editable, but fail closed only here.
          if (scalarTargetChangesCapturedChoice(sourceSlot, current, value, target)) {
            noteFallback(fallback, value);
            return value;
          }
          if (target || approvedEmpty(row)) {
            if (!binding.rows.includes(row)) binding.rows.push(row);
            return target;
          }
        }
      }
      if (typeof value === 'string') return value;
      if (Array.isArray(value)) {
        const children = localRefs.map(reference => memberForReference(index, body, reference))
          .filter(row => index.bodySet.has(row) && row !== body);
        let result = '';
        for (let offset = 0; offset < value.length;) {
          const child = !sourceOnly && !reject && children.find(row => {
            const childContext = row.__ptContext || currentRowContext(row);
            return childContext.sourcePointer === current && childContext.sourceWindow?.[0] === offset
              && childContext.sourceWindow[1] > offset && childContext.sourceWindow[1] <= value.length;
          });
          if (child) {
            result += resolveBody(child, index, new Set(seen), fallback, true);
            offset = (child.__ptContext || currentRowContext(child)).sourceWindow[1];
          } else { result += render(value[offset], current + '/' + offset, reject); offset++; }
        }
        return result;
      }
      if (!value || typeof value !== 'object') return '';
      if (owns(value, 'condition')) return '{' + ['then', 'otherwise'].map(name =>
        render(value[name] ?? [], current + '/' + name, reject)).join('|') + '}';
      const kind = ['sequence', 'cycle', 'random', 'tag'].find(name => Array.isArray(value[name]));
      if (kind) return (kind === 'tag' ? '[' : '{') + value[kind].map((item, offset) =>
        render(item, current + '/' + kind + '/' + offset, reject)).join('|') + (kind === 'tag' ? ']' : '}');
      if (typeof value.buildingBlock === 'string') return opaqueSourceCall(value);
      // Predicates/actions/diverts are control evidence, not display prose.
      return '';
    };
    return render(node, pointer, sourceOnly);
  }

  const samePath = (left, right) => left.length === right.length && left.every((part, index) => part === right[index]);

  function resolveLiteralBranches(binding, index, seen, fallback, scope) {
    const sourceNode = binding.sourceSlot?.source_node ?? sourceAstExpression(binding.sourceExpression);
    if (sourceNode) return resolveSourceNode(binding, sourceNode, index, seen, fallback, scope);
    const branches = binding.literalBranches || EMPTY_ROWS;
    const unresolved = source => {
      if (!scope?.strictOccurrence) return resolveExpression(source, index, new Set(seen), fallback, scope);
      noteFallback(fallback, source);
      return fallback ? source : '';
    };
    if (!branches.length && !binding.childBodyPaths?.size && !binding.childWindows?.size) return unresolved(binding.sourceExpression);
    const root = binding.literalPathTree ??= (() => {
      const root = {};
      const at = path => {
        let current = root;
        for (const part of path) {
          current.next ??= new Map();
          if (!current.next.has(part)) current.next.set(part, {});
          current = current.next.get(part);
        }
        return current;
      };
      const addChild = (child, path) => {
        const node = at(path);
        (node.bodies ??= []).push(child);
      };
      for (const [child, path] of binding.childBodyPaths || []) addChild(child, path);
      for (const [child, { path }] of binding.childWindows || []) addChild(child, path);
      for (const branch of branches) at(branch.path).branch ??= branch;
      return root;
    })();
    const visit = (node, proof, insideOption = false) => {
      if (!proof) return unresolved(serializeBraceExpr(node));
      if (proof.bodies?.length === 1) {
        const child = proof.bodies[0];
        const window = binding.childWindows?.get(child);
        const prefix = window ? unresolved(window.prefix) : '';
        if (approvedEmpty(child)) return prefix;
        const nested = resolveBody(child, index, new Set(seen), fallback, true);
        return nested ? prefix + nested : fallback ? serializeBraceExpr(node) : '';
      }
      if (proof.bodies?.length > 1) {
        noteFallback(fallback, serializeBraceExpr(node));
        return fallback ? serializeBraceExpr(node) : '';
      }
      const { branch } = proof;
      if (branch) {
        let cursor = 0;
        let result = '';
        for (const segment of branch.segments) {
          result += branch.source.slice(cursor, segment.start);
          const value = rowIsActive(segment.row) ? normalizeTargetText(segment.row) : '';
          // This segment already has an exact occurrence and source pointer.
          // Authored translations may retain names or spell codes (FOG/DOP);
          // shared English words do not make that exact leaf untranslated.
          if ((value || approvedEmpty(segment.row)) && !tokenList(value).length
            && !(insideOption && value.includes('|') && !rowOriginal(segment.row).includes('|'))) result += value;
          else { noteFallback(fallback, rowOriginal(segment.row)); result += branch.source.slice(segment.start, segment.end); }
          cursor = segment.end;
        }
        return result + branch.source.slice(cursor);
      }
      if (node.type === 'sequence') {
        const children = proof.next?.get('children')?.next;
        return node.children.map((child, offset) => visit(child, children?.get(offset), insideOption)).join('');
      }
      const children = proof.next?.get('options')?.next;
      const options = node.options.map((child, offset) => visit(child, children?.get(offset), true));
      return node.type === 'branch' ? '{{' + options.join('|') + '}}' : '{' + options.join('|') + '}';
    };
    return visit(binding.literalSourceTree ??= parseBraceExpr(binding.sourceExpression), root);
  }

  function literalMemberPointerMatches(body, rowContext, reference, context) {
    if (rowContext.sourcePointer) return rowContext.sourcePointer === reference.source_pointer;
    // Exact memberForReference + reciprocal owner pointer admit old compact
    // leaf rows without inventing metadata or matching leaves by English.
    const owners = (rowContext.templateOwners || []).filter(owner =>
      owner.key === body.key && owner.original === body.original);
    if (owners.length !== 1) return false;
    if (context.sourcePointer) return owners[0].source_pointer === context.sourcePointer
      || context.sourceWindow?.[0] !== undefined
        && owners[0].source_pointer === `${context.sourcePointer}/${context.sourceWindow[0]}`;
    // Canonical compact templates identify the owning array with their slot
    // pointers and its first item (/0) with reciprocal owners. They have no
    // Source pointer field; absence of that redundant field is not absence of
    // occurrence proof. Contradictory owner/slot pointers must still fail shut.
    const pointers = (context.templateSlotSources || []).map(slot => slot.source_pointer || '');
    const arrayPointer = pointers[0]?.replace(/\/(0|[1-9]\d*)$/, '');
    return isCanonicalTemplateRow(body) && pointers.length > 0
      && pointers.every(pointer => pointer !== arrayPointer
        && pointer.replace(/\/(0|[1-9]\d*)$/, '') === arrayPointer)
      && owners[0].source_pointer === `${arrayPointer}/0`
      && reference.source_pointer?.startsWith(`${arrayPointer}/`);
  }

  function compactTemplateOwner(index, body, row) {
    return Boolean(index.compactOwners.get(row)?.has(body));
  }

  function bindBracketBlock(index, body, binding, root) {
    const compatibility = legacyBodyCompatibility(index, body);
    const block = compatibility && rowKey(body).match(/^[^.]+\.(buildingBlocks\.[^.]+)\.(\d+)-(\d+)\.root\.__body_template__$/);
    if (!block || !rowKey(compatibility.sourceRow).startsWith(block[1] + '[') || binding.childBodies.length) return false;
    const skeleton = parseBraceExpr(rowOriginal(body)).children;
    const ordinal = skeleton?.findIndex(part => part.type === 'token' && part.raw === binding.token);
    if (!(ordinal >= 0) || skeleton.length !== Number(block[3]) - Number(block[2])) return false;
    const slotKey = `${block[1]}[${Number(block[2]) + ordinal}]`;
    const fullSource = contextFullSentence(compatibility.sourceRow.__ptContext);
    const visit = (node, key, path) => {
      if (node.type === 'sequence') {
        node.children.forEach((child, offset) => visit(child, `${key}[${offset}]`, [...path, 'children', offset]));
      } else if (node.type === 'choice' && node.options.length <= 2) {
        node.options.forEach((option, offset) => visit(option, key + (offset ? '.otherwise' : '.then'), [...path, 'options', offset]));
      } else if (node.type === 'text' && !node.opaqueReference) {
        const candidates = index.exactOccurrences.get(exactOccurrenceKey(body, { key, original: node.value })) || [];
        if (candidates.length !== 1) return;
        const [row] = candidates;
        if (physicalRowFile(row) !== physicalRowFile(body) || contextFullSentence(row.__ptContext) !== fullSource
          || row.__ptContext?.templateOwners || row.__ptContext?.sourcePointer) return;
        binding.rows.push(row);
        binding.literalBranchRows.add(row);
        binding.literalBranches.push({ path, source: node.value, segments: [{ row, start: 0, end: node.value.length }] });
      }
    };
    if (root.children?.length !== 1 || root.children[0].type !== 'choice') return false;
    binding.rows = [];
    visit(root.children[0], slotKey, ['children', 0]);
    return true;
  }

  function bindLiteralBranches(index, body, binding, context) {
    binding.sourceSlot = (context.sourceSlots || []).find(slot => slot.token === binding.token);
    binding.ownerBody = body;
    binding.rejectedLiteralPointers = new Set();
    binding.literalBranches = [];
    binding.literalBranchRows = new Set();
    const sources = (context.templateSlotSources || []).filter(item => item?.token === binding.token);
    let slotPointer = sources.length === 1 ? sources[0].source_pointer : '';
    if (!sources.length && !context.templateSlotSources?.length && context.slots.length === 1
      && context.sourcePointer && Array.isArray(context.sourceWindow) && context.templateMembers?.length
      && rowOriginal(body).startsWith(binding.token)
      && /^(?:\s|<br\s*\/?>)*$/i.test(rowOriginal(body).slice(binding.token.length))) {
      const first = `${context.sourcePointer}/${context.sourceWindow[0]}`;
      if (context.templateMembers.every(member => member.source_pointer?.startsWith(first + '/sequence/'))) slotPointer = first;
    }
    let root;
    try { root = binding.literalSourceTree = parseBraceExpr(binding.sourceExpression); } catch (_) { return; }
    if (!slotPointer?.startsWith('/') || !Array.isArray(context.templateMembers)) {
      if (!slotPointer && !context.templateMembers && bindBracketBlock(index, body, binding, root)) return;
      const rows = binding.rows.filter(row => compactTemplateOwner(index, body, row))
        .map(row => ({ row, original: rowOriginal(row) })).filter(item => item.original);
      if (rows.length < 2) return;
      const uniqueOccurrences = new Map();
      const path = [];
      const visit = node => {
        if (node.type === 'text' && !node.opaqueReference) {
          const segments = [];
          for (const { row, original } of rows) {
            const start = node.value.indexOf(original);
            if (start < 0) continue;
            if (!uniqueOccurrences.has(original))
              uniqueOccurrences.set(original, legacyOccurrenceCandidates(binding.sourceExpression, original).length === 1);
            if (uniqueOccurrences.get(original)) segments.push({ row, start, end: start + original.length });
          }
          if (segments.length < 2) return;
          segments.sort((left, right) => left.start - right.start);
          let cursor = 0;
          for (const segment of segments) {
            if (segment.start < cursor || !/^(?:\s|<br\s*\/?>)*$/i.test(node.value.slice(cursor, segment.start))) return;
            cursor = segment.end;
          }
          if (/^(?:\s|<br\s*\/?>)*$/i.test(node.value.slice(cursor))) {
            binding.literalBranches.push({ path: path.slice(), source: node.value, segments });
            segments.forEach(segment => binding.literalBranchRows.add(segment.row));
          }
        }
        const field = node.type === 'sequence' ? 'children' : 'options';
        node[field]?.forEach((child, offset) => {
          path.push(field, offset);
          visit(child);
          path.length -= 2;
        });
      };
      visit(root);
      return;
    }
    const groups = new Map();
    const references = context.templateMembers.map(reference => {
      const member = memberForReference(index, body, reference);
      return reference.source_pointer || !member ? reference : {
        ...reference, source_pointer:member.__ptContext.sourcePointer,
      };
    });
    for (const reference of references) {
      const pointer = reference.source_pointer || '';
      if (pointer !== slotPointer && !pointer.startsWith(slotPointer + '/')) continue;
      const match = pointer.match(/^(.*)\/(0|[1-9]\d*)$/);
      // A scalar conditional branch is the literal occurrence itself. It
      // does not have the list-only /0 component used by older descriptors.
      const scalar = pointer === slotPointer || /\/(?:then|otherwise|(?:sequence|cycle|random)\/\d+)$/.test(pointer);
      if (!match && !scalar) continue;
      const branchPointer = scalar ? pointer : match[1];
      if (!groups.has(branchPointer)) groups.set(branchPointer, []);
      groups.get(branchPointer).push({ reference, position: scalar ? null : Number(match[2]) });
    }
    for (const [pointer, members] of groups) {
      if (!members.length) continue;
      if (members.some(member => member.position === null) && (members.length !== 1 || members[0].position !== null)) continue;
      let node = root;
      const path = [];
      const parts = pointer.slice(slotPointer.length).split('/').slice(1);
      let valid = true;
      for (let offset = 0; offset < parts.length;) {
        const field = parts[offset++];
        let option;
        if (field === 'then' || field === 'otherwise') option = field === 'then' ? 0 : 1;
        else if (['sequence', 'cycle', 'random'].includes(field) && /^(0|[1-9]\d*)$/.test(parts[offset] || '')) option = Number(parts[offset++]);
        else { valid = false; break; }
        const children = node.type === 'sequence' ? node.children.map((child, index) => ({ child, index }))
          .filter(({ child }) => child.type !== 'text' || child.value.trim()) : [];
        if (children.length !== 1 || !['choice', 'branch'].includes(children[0].child.type)
          || ((field === 'then' || field === 'otherwise') && children[0].child.options.length !== 2)
          || !children[0].child.options[option]) { valid = false; break; }
        path.push('children', children[0].index, 'options', option);
        node = children[0].child.options[option];
        if (offset < parts.length) {
          const listIndex = parts[offset++];
          const choices = node.type === 'sequence' ? node.children.map((child, index) => ({child,index}))
            .filter(({child}) => child.type !== 'text' || child.value.trim()) : [];
          if (!/^(0|[1-9]\d*)$/.test(listIndex) || offset === parts.length
            || choices.length !== 1 || !['choice','branch'].includes(choices[0].child.type)) { valid = false; break; }
        }
      }
      if (!valid || node.type !== 'sequence') continue;
      // Source list indexes are not display-child indexes: controls vanish,
      // adjacent strings coalesce, and nested choices split text children.
      // Bind only the exact pointed literals in this sequence, never inside
      // another choice, and retain one segment for each physical occurrence.
      const literals = [];
      for (const member of members.sort((left, right) => left.position - right.position)) {
        const row = memberForReference(index, body, member.reference);
        if (row && index.bodySet.has(row)) continue;
        if (!row || !index.membersByBody.get(body)?.includes(row)) { valid = false; break; }
        const rowContext = row.__ptContext || currentRowContext(row);
        if (!literalMemberPointerMatches(body, rowContext, member.reference, context)) { valid = false; break; }
        const original = rowOriginal(row);
        if (!original || tokenList(original).length || /[{}]/.test(original)) { valid = false; break; }
        const sourceProof = sourceSlotValue(binding.sourceSlot, member.reference.source_pointer);
        if (sourceProof.found && sourceProof.value !== member.reference.original) { valid = false; break; }
        const compactProjection = sourceProof.found || !!context.raw?.includes('Template members:')
          && !!rowContext.raw?.includes('Template owners:')
          && !/(?:^|\n)Source pointer:/.test(rowContext.raw || '');
        literals.push({ row, original, position: member.position, strictIndex: !!rowContext.sourcePointer && !compactProjection });
      }
      if (!valid || !literals.length) { binding.rejectedLiteralPointers.add(pointer); continue; }
      const locations = new Map();
      for (const { original } of literals) {
        if (locations.has(original)) continue;
        const matches = [];
        node.children.forEach((child, childIndex) => {
          if (child.type !== 'text' || child.opaqueReference) return;
          for (let start = child.value.indexOf(original); start >= 0; start = child.value.indexOf(original, start + original.length)) {
            matches.push({ childIndex, start });
          }
        });
        if (matches.length !== literals.filter(item => item.original === original).length) { valid = false; break; }
        locations.set(original, matches);
      }
      if (!valid) { binding.rejectedLiteralPointers.add(pointer); continue; }
      const byChild = new Map();
      let previous = [-1, -1];
      let previousPosition = -1;
      for (const { row, original, position, strictIndex } of literals) {
        const location = locations.get(original).shift();
        if (location.childIndex < previous[0] || location.childIndex === previous[0] && location.start < previous[1]) { valid = false; break; }
        const glue = node.children[location.childIndex].value.slice(location.childIndex === previous[0] ? previous[1] : 0, location.start);
        const choices = node.children.slice(previous[0] + 1, location.childIndex)
          .filter(child => child.type === 'choice' || child.type === 'branch').length;
        if (position !== null && (position <= previousPosition || strictIndex
          && position !== previousPosition + choices + (/<br\s*\/?>/i.test(glue) ? 2 : 1))) { valid = false; break; }
        previousPosition = position ?? 0;
        previous = [location.childIndex, location.start + original.length];
        if (!byChild.has(location.childIndex)) byChild.set(location.childIndex, []);
        byChild.get(location.childIndex).push({ row, start: location.start, end: location.start + original.length });
      }
      if (!valid) { binding.rejectedLiteralPointers.add(pointer); continue; }
      for (const [childIndex, segments] of byChild) {
        binding.literalBranches.push({ path: [...path, 'children', childIndex], source: node.children[childIndex].value, segments });
        for (const { row } of segments) {
          binding.literalBranchRows.add(row);
          if (!binding.rows.includes(row)) binding.rows.push(row);
        }
      }
    }

    // Newer exports retain the complete execution path for every literal,
    // including literals next to a nested choice/cycle.  The old grouping
    // above intentionally handled only an all-text sequence.  Bind each
    // pointed text node separately as well; this keeps the nested choice
    // available to resolveLiteralBranches while replacing only the exact
    // occurrence proven by its pointer.
    const locate = (expression, relative) => {
      let node;
      try { node = parseBraceExpr(expression); } catch (_) { return null; }
      const parts = relative.split('/').filter(Boolean);
      let path = [];
      for (let offset = 0; offset < parts.length;) {
        const field = parts[offset++];
        if (field === 'then' || field === 'otherwise' || ['sequence', 'cycle', 'random'].includes(field)) {
          const option = field === 'then' ? 0 : field === 'otherwise' ? 1 : Number(parts[offset++]);
          if (!Number.isInteger(option) || option < 0) return null;
          let choice = node;
          let choicePath = path;
          if (choice?.type === 'sequence') {
            // A render array may contain fixed text beside its nested choice;
            // the pointer identifies that unique choice by structure, never
            // by a display-text ordinal.
            const choices = (choice.children || []).map((child, index) => ({ child, index }))
              .filter(item => item.child.type === 'choice' || item.child.type === 'branch');
            if (choices.length !== 1) return null;
            choice = choices[0].child;
            choicePath = [...path, 'children', choices[0].index];
          }
          if (choice?.type !== 'choice' && choice?.type !== 'branch') return null;
          if (option >= choice.options.length) return null;
          path.splice(0, path.length, ...choicePath, 'options', option);
          node = choice.options[option];
          continue;
        }
        if (!/^(0|[1-9]\d*)$/.test(field) || node?.type !== 'sequence') return null;
        const childIndex = Number(field);
        if (!node.children?.[childIndex]) return null;
        path.push('children', childIndex);
        node = node.children[childIndex];
      }
      return { node, path };
    };
    for (const reference of references) {
      const pointer = reference?.source_pointer || '';
      if (!pointer.startsWith(slotPointer + '/')) continue;
      if ([...binding.rejectedLiteralPointers].some(rejected => pointer === rejected || pointer.startsWith(rejected + '/'))) continue;
      const match = pointer.match(/^(.*)\/(0|[1-9]\d*)$/);
      const row = memberForReference(index, body, reference);
      if (!row || index.bodySet.has(row) || !index.membersByBody.get(body)?.includes(row)) continue;
      const rowContext = row.__ptContext || currentRowContext(row);
      if (!literalMemberPointerMatches(body, rowContext, reference, context) || !rowOriginal(row)) continue;
      const relative = pointer.slice(slotPointer.length);
      if (!match) {
        const located = locate(binding.sourceExpression, relative);
        const textNode = located?.node?.type === 'sequence' && located.node.children?.length === 1
          ? located.node.children[0] : located?.node;
        const path = located?.node?.type === 'sequence' ? [...located.path, 'children', 0] : located?.path;
        if (!textNode || textNode.type !== 'text' || textNode.value !== text(field(row, ['original','source'], ''))) continue;
        if (binding.literalBranches.some(item => samePath(item.path, path))) continue;
        binding.literalBranches.push({path, source:textNode.value,
          segments:[{row,start:0,end:textNode.value.length}]});
        binding.literalBranchRows.add(row);
        if (!binding.rows.includes(row)) binding.rows.push(row);
        continue;
      }
      const located = locate(binding.sourceExpression, relative.slice(0, relative.lastIndexOf('/')));
      if (!located || located.node?.type !== 'sequence') continue;
      const childIndex = Number(match[2]);
      const child = located.node.children?.[childIndex];
      if (!child || child.type !== 'text' || sourceKey(child.value) !== sourceKey(rowOriginal(row))) continue;
      const path = [...located.path, 'children', childIndex];
      if (binding.literalBranches.some(item => samePath(item.path, path))) continue;
      binding.literalBranches.push({
        path,
        source: child.value,
        segments: [{ row, start: 0, end: child.value.length }],
      });
      binding.literalBranchRows.add(row);
      if (!binding.rows.includes(row)) binding.rows.push(row);
    }
  }

  function exactChildBranchPath(expression, childSource, pointer, slotPointer, allowUnpointed = false, members = [], childSlotSource = '', trees) {
    const unpointed = allowUnpointed && !pointer && !slotPointer;
    if (!unpointed && (!pointer || !slotPointer || !slotPointer.startsWith('/'))) return null;
    if (!unpointed && pointer !== slotPointer && !pointer.startsWith(slotPointer + '/')) return null;
    const display = value => {
      if (!/\{(?:\s*"|BuildingBlock:)/.test(value)) return { value, calls: EMPTY_ROWS };
      let result = ''; const calls = [];
      for (let offset = 0; offset < value.length;) {
        if (/^\{\s*"/.test(value.slice(offset))) {
          const block = outerBraceExpressions(value.slice(offset))[0];
          let node;
          try { node = block ? JSON.parse(block) : null; } catch (_) { node = null; }
          if (node && typeof node === 'object' && !Array.isArray(node)
            && Object.keys(node).every(key => ['buildingBlock', 'params'].includes(key))
            && typeof node.buildingBlock === 'string' && node.buildingBlock
            && !/[{}]/.test(node.buildingBlock)) {
            result += '{BuildingBlock:' + node.buildingBlock + '}';
            calls.push(node);
            offset += block.length;
            continue;
          }
        }
        const macro = value.slice(offset).match(/^\{BuildingBlock:[^{}]+\}/);
        if (macro) {
          result += macro[0]; calls.push(null); offset += macro[0].length;
          continue;
        }
        result += value[offset++];
      }
      return { value: result, calls };
    };
    const relative = unpointed ? '' : pointer.slice(slotPointer.length);
    const steps = [];
    const parts = relative.split('/').slice(1);
    let sourcePrefix = slotPointer;
    let branchPrefix = '';
    let sourceItem = null;
    for (let index = 0; index < parts.length;) {
      const field = parts[index++];
      if (field === 'then' || field === 'otherwise') {
        steps.push({ option: field === 'then' ? 0 : 1, conditional: true, branchPrefix, sourceItem });
        sourcePrefix += '/' + field;
      } else if (['sequence', 'cycle', 'random'].includes(field) && /^(0|[1-9]\d*)$/.test(parts[index] || '')) {
        const option = Number(parts[index++]);
        steps.push({ option, conditional: false, branchPrefix, sourceItem });
        sourcePrefix += '/' + field + '/' + option;
      } else return null;
      if (index < parts.length) {
        const item = parts[index++];
        if (!/^(0|[1-9]\d*)$/.test(item) || index === parts.length) return null;
        branchPrefix = sourcePrefix;
        sourceItem = Number(item);
        sourcePrefix += '/' + item;
      }
    }
    // Only complete sequence subtrees count as
    // occurrences. A sibling's longer phrase may share a prefix, but it is
    // not another occurrence of this child's complete branch.
    // Only the already exact pointer-bound case may compare these two source
    // display forms. Raw invocation/parameter metadata is never rewritten.
    const childView = display(childSource);
    const stable = value => JSON.stringify(value, (_key, node) => node && typeof node === 'object'
      && !Array.isArray(node) ? Object.fromEntries(Object.keys(node).sort().map(key => [key, node[key]])) : node);
    const proofView = display(childSlotSource);
    if (!unpointed && proofView.calls.some(call => call != null) && childView.calls.some(call => call != null)
      && (sourceKey(proofView.value).replace(/∅/g, '') !== sourceKey(childView.value).replace(/∅/g, '') || proofView.calls.length !== childView.calls.length
        || proofView.calls.some((call, index) => call != null && childView.calls[index] != null
          && stable(call) !== stable(childView.calls[index])))) return null;
    const source = sourceKey(unpointed ? childSource : childView.value).replace(/∅/g, '');
    const treeKey = unpointed ? `raw:${expression}` : expression;
    let tree = trees?.get(treeKey);
    if (!tree) {
      const parentView = display(expression);
      let root;
      try { root = parseBraceExpr(unpointed ? expression : parentView.value); } catch (_) { return null; }
      const paths = new Map();
      // Retain canonical calls, including their parameters, at each occurrence.
      let callIndex = 0;
      const visit = (node, path) => {
        if (!unpointed && node.opaqueReference) node.sourceInvocation = parentView.calls[callIndex++];
        if (node.type === 'sequence') addFastRow(paths, sourceKey(serializeBraceExpr(node)), { path });
        const field = node.type === 'sequence' ? 'children' : 'options';
        node[field]?.forEach((child, index) => visit(child, [...path, field, index]));
      };
      visit(root, []);
      tree = { root, paths };
      trees?.set(treeKey, tree);
    }
    const { root } = tree;
    const matches = fastRows(tree.paths, source).map(match => match.path);
    if (unpointed) return matches.length === 1 ? matches[0] : null;
    // Identical child source trees may occur under different explicit owner
    // pointers. In that case the pointer steps below disambiguate the AST path.
    if (!matches.length) return null;
    if (matches.length > 1) {
      const occurrences = members.filter(ref => sourceKey(ref?.original) === source && ref?.source_pointer)
        .map(ref => ref.source_pointer);
      if (new Set(occurrences).size !== matches.length) return null;
    }
    let node = root;
    const path = [];
    for (const step of steps) {
      if (node.type !== 'sequence') return null;
      const children = (node.children || []).map((child, index) => ({ child, index }))
        .filter(({ child }) => ['choice', 'branch'].includes(child.type));
      let choice = children.length === 1 && (step.sourceItem == null || step.sourceItem === 0
        || (!members.length && matches.length === 1 && node.children.length === 1)) ? children[0] : null;
      if (!choice && step.branchPrefix) {
        // Fixed strings may coalesce in the display grammar. The complete
        // member pointers still give the ordered dynamic AST item positions.
        const positions = [...new Set(members.flatMap(ref => {
          const prefix = step.branchPrefix + '/';
          if (!ref.source_pointer?.startsWith(prefix)) return [];
          const suffix = ref.source_pointer.slice(prefix.length);
          const match = suffix.match(/^(0|[1-9]\d*)\/(?:then|otherwise|cycle|sequence|random)\//);
          return match ? [Number(match[1])] : [];
        }))].sort((a, b) => a - b);
        if (positions.length === children.length) choice = children[positions.indexOf(step.sourceItem)];
      }
      if (!choice) return null;
      if (step.conditional && choice.child.options.length !== 2) return null;
      const option = step.option;
      if (option >= choice.child.options.length) return null;
      path.push('children', choice.index, 'options', option);
      node = choice.child.options[option];
    }
    if (!matches.some(match => samePath(path, match))) return null;
    const calls = [];
    const collect = subtree => {
      if (subtree.opaqueReference) calls.push(subtree.sourceInvocation);
      for (const child of subtree.children || subtree.options || []) collect(child);
    };
    collect(node);
    if (calls.length !== childView.calls.length || calls.some((call, index) =>
      call != null && childView.calls[index] != null && stable(call) !== stable(childView.calls[index]))) return null;
    return path;
  }

  function bindExactChildPath(index, body, row, binding, context, rowContext) {
    if (!compatibleSourceExecution(body, row)) return false;
    if (sourceWindowMemberMatches(binding, row)) {
      binding.childBodyPaths.set(row, []);
      return true;
    }
    if (binding.sourceSlot) return false;
    let pointer = rowContext.sourcePointer;
    const sources = context.templateSlotSources.filter(item => item?.token === binding.token);
    const expanded = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
    const reference = referenceForMember(context, row, index);
    // A reciprocal edge may identify an older child's array through its first
    // item and slot pointers. Supplied pointers stay authoritative.
    if (!pointer && reference?.source_pointer) {
      const arrayPointer = reference.source_pointer.replace(/\/0$/, '');
      const childSources = rowContext.templateSlotSources;
      if (arrayPointer !== reference.source_pointer && childSources.length
        && childSources.every(item => item.source_pointer?.startsWith(arrayPointer + '/'))) pointer = arrayPointer;
    }
    const unpointed = isCanonicalTemplateRow(body) && isCanonicalTemplateRow(row)
      && !pointer && !context.sourcePointer && !reference?.source_pointer && !context.templateSlotSources.length;
    const path = expanded && (sources.length === 1 || unpointed)
      ? exactChildBranchPath(binding.sourceExpression, expanded, pointer, sources[0]?.source_pointer, unpointed,
        context.templateMembers, rowOriginal(row).replace(TOKEN_RE, token =>
          (rowContext.suppliedSourceSlots || rowContext.slots).find(slot => slot.token === token)?.expression ?? token)) : null;
    if (path === null) return false;
    binding.childBodyPaths.set(row, path);
    return true;
  }

  function bindRowsByDeclaredTokens(index, body, context, bindings) {
    if (index.bodies.length !== 1 || index.compactOwners.size || context.sourcePointer
      || context.templateMembers || context.templateOwners || context.templateSlotSources.length) return false;
    const source = contextFullSentence(context);
    if (!source) return false;
    const byToken = new Map(bindings.map(binding => [binding.token, binding]));
    if (byToken.size !== bindings.length) return false;
    const matches = [];
    for (const row of index.rows) {
      if (row === body) continue;
      const leaf = row.__ptContext;
      const binding = byToken.get(leaf.ownerTokens[0]);
      if (!binding || leaf.ownerTokens.length !== 1 || leaf.sourcePointer || leaf.templateOwners
        || leaf.raw.includes('所属模板') || opaqueCall.test(binding.sourceExpression.trim())
        || leaf.fullSentence !== source || rowOriginal(row) === source
        || !sameIndexedFile(index, body, row)) return false;
      matches.push([binding, row]);
    }
    for (const [binding, row] of matches) binding.rows.push(row);
    return true;
  }

  function compactMemberPath(body, row) {
    const key = rowKey(body);
    const window = BODY_WINDOW.exec(key);
    const stem = compactOwnerKey(window ? key.slice(0, window.index) : key.replace(TEMPLATE_SUFFIX_RE, ''));
    const member = compactOwnerKey(rowKey(row));
    return member.startsWith(stem + '.') ? member.slice(stem.length + 1).split('.') : [];
  }

  function bindCompactChild(index, body, child, bindings) {
    const parent = index.bodyAddresses.get(body);
    const address = index.bodyAddresses.has(child) ? index.bodyAddresses.get(child) : templateAddress(child);
    if (!addressContains(parent, address)) return;
    const relative = address.path.slice(parent.path.length);
    const ordinal = relative[0];
    const pointer = '/' + address.path.join('/');
    const slotPointer = '/' + address.path.slice(0, parent.path.length + 1).join('/');
    const expanded = index.expandedBodyKey.get(child) || sourceKey(expandedBodySource(child));
    if (!expanded) return;
    const childContext = child.__ptContext;
    const opaqueExpanded = !childContext.sourcePointer && !childContext.templateSlotSources.length
      ? sourceKey(expandedBodySource(child, true)) : '';
    const ownedOrdinal = binding => binding.rows.some(row => compactTemplateOwner(index, body, row)
      && compactMemberPath(body, row)[0] === ordinal);
    const candidates = bindings.flatMap(binding => {
      if (binding.dynamicPlaceholder && binding.sourceExpression === binding.token) return [];
      const trees = index.compactChildTrees ??= new Map();
      const path = exactChildBranchPath(binding.sourceExpression, expanded, pointer, slotPointer, false, undefined, '', trees)
        ?? (opaqueExpanded && opaqueExpanded !== expanded
          ? exactChildBranchPath(binding.sourceExpression, opaqueExpanded, pointer, slotPointer, false, undefined, '', trees) : null);
      if (path !== null) return [{ binding, path }];
      return [];
    });
    const pointed = candidates.filter(({ binding }) => ownedOrdinal(binding));
    const match = pointed.length === 1 ? pointed[0] : candidates.length === 1 ? candidates[0] : null;
    if (match) {
      match.binding.childBodyPaths.set(child, match.path);
      match.binding.childBodies.push(child);
      return;
    }
    if (candidates.length || !/^\d+$/.test(ordinal)) return;

    // A window may occupy only the tail of a branch. Keep the preceding
    // siblings in their own scope and reserve childBodyPaths for whole arms.
    if (address.window?.[0] > 0 && relative.length === 2 && ['then', 'otherwise'].includes(relative[1])) {
      const arm = relative[1] === 'then' ? 0 : 1;
      const windows = bindings.flatMap(binding => {
        if (!binding.sourceExpression.includes(expanded)) return [];
        const root = parseBraceExpr(binding.sourceExpression);
        const choice = root.children.length === 1 && root.children[0];
        if (choice?.options?.length !== 2) return [];
        const branch = serializeBraceExpr(choice.options[arm]);
        if (!branch.endsWith(expanded) || branch.indexOf(expanded) !== branch.length - expanded.length) return [];
        const prefix = branch.slice(0, -expanded.length);
        if (!prefix || !ownedOrdinal(binding) && /[^{}|]/.test(prefix)) return [];
        return [{ binding, prefix }];
      });
      if (windows.length === 1) {
        const { binding, prefix } = windows[0];
        (binding.childWindows ||= new Map()).set(child, { path: ['children', 0, 'options', arm], prefix });
        binding.childBodies.push(child);
        return;
      }
    }

    // Placeholder slots have no displayed branch. Reconstruct the immediate
    // options from child addresses and same-slot scalar rows where available.
    const dynamic = bindings.filter(binding => binding.dynamicPlaceholder && binding.sourceExpression === binding.token);
    const byOrdinal = dynamic.filter(binding => ownedOrdinal(binding) || binding.dynamicOrdinal === ordinal);
    const label = expanded.replace(/<[^>]*>/g, '').replace(/[^\p{L}\p{N}]/gu, '').toLowerCase();
    const byLabel = dynamic.filter(binding => !binding.rows.length && binding.dynamicOrdinal === undefined
      && label.startsWith(binding.token.slice(1).split(':')[0].toLowerCase()));
    const binding = byOrdinal.length === 1 ? byOrdinal[0] : byLabel.length === 1 ? byLabel[0] : null;
    if (!binding || relative.length % 2 || !relative.every((part, i) =>
      i % 2 ? ['then', 'otherwise'].includes(part) : /^\d+$/.test(part))) return;
    binding.dynamicOrdinal = ordinal;
    (binding.dynamicChildren ||= []).push({ child, relative, expanded });
    binding.childBodies.push(child);
  }

  function resolveDynamicSource(body, binding) {
    if (!binding.dynamicPlaceholder || binding.sourceExpression !== binding.token) return;
    const items = [...(binding.dynamicChildren || [])];
    for (const row of binding.rows) {
      const relative = compactMemberPath(body, row);
      if (relative.length < 2 || !relative.every((part, i) =>
        i % 2 ? ['then', 'otherwise'].includes(part) : /^\d+$/.test(part))) continue;
      if (relative.length % 2) relative.pop();
      items.push({ relative, expanded: rowOriginal(row) });
    }
    if (new Set(items.map(item => item.relative[0])).size !== 1) return;
    // Compact contexts omit the expression. Recover its conditional arms from
    // the original array addresses, including nested otherwise/then chains.
    const render = (members, depth, path) => {
      const options = ['then', 'otherwise'].map((arm, offset) => {
        const branch = members.filter(item => item.relative[depth + 1] === arm);
        const branchPath = [...path, 'children', 0, 'options', offset];
        const direct = branch.filter(item => item.relative.length === depth + 2);
        if (direct.length) {
          if (direct.length === 1 && direct[0].child) binding.childBodyPaths.set(direct[0].child, branchPath);
          return direct.map(item => item.expanded).join('');
        }
        return branch.length ? render(branch, depth + 2, branchPath) : '';
      });
      return '{' + options.join('|') + '}';
    };
    binding.sourceExpression = render(items, 0, []);
    binding.sourceKey = sourceKey(binding.sourceExpression);
  }

  function bindingsForBody(index, body) {
    if (index.bindingsByBody.has(body)) return index.bindingsByBody.get(body);
    const context = body.__ptContext || currentRowContext(body);
    const compatibility = legacyBodyCompatibility(index, body);
    const effectiveSlots = compatibility?.slots || context.slots.map(slot => ({
      token: slot.token,
      sourceExpression: slot.expression,
      targetExpression: '',
      dynamicPlaceholder: slot.dynamicPlaceholder,
    }));
    const bindings = effectiveSlots.map((slot, sourceIndex) => ({
      token: slot.token,
      tokenKey: sourceKey(slot.token),
      sourceIndex,
      sourceSlot: (context.sourceSlots || []).find(item => item.token === slot.token),
      ownerBody: body,
      sourceExpression: slot.sourceExpression,
      sourceKey: sourceKey(slot.sourceExpression),
      sourceVariants: new Set(sourceVariants(slot.sourceExpression).flatMap(variant =>
        (compatibility || Array.isArray(context.templateMembers))
          ? [sourceKey(variant), sourceKey(renderOnlyEdges(variant).content)] : [sourceKey(variant)])),
      targetExpression: slot.targetExpression || '',
      targetFallbackExpression: slot.targetExpression || '',
      preferChildBodies: Boolean(compatibility || Array.isArray(context.templateMembers) || index.bodyAddresses.get(body)),
      dynamicPlaceholder: slot.dynamicPlaceholder,
      rows: [],
      childBodies: [],
      childBodyPaths: new Map(),
    }));
    index.bindingsByBody.set(body, bindings);
    if (!compatibility && bindRowsByDeclaredTokens(index, body, context, bindings)) {
      for (const binding of bindings) prepareBindingScope(index, binding);
    } else {
      bindBodyCandidates(index, body, context, bindings, compatibility);
    }
    return bindings;
  }

  function bindBodyCandidates(index, body, context, bindings, compatibility) {
    const exactMembers = index.membersByBody.get(body);
    const start = index.position.get(body) ?? -1;
    let end = index.bodyBoundary.get(body);
    if (end === undefined) {
      end = index.rows.length;
      const ordinal = index.bodyOrdinal.get(body) ?? -1;
      for (let candidateOrdinal = ordinal + 1; candidateOrdinal < index.bodies.length; candidateOrdinal += 1) {
        const candidate = index.bodies[candidateOrdinal];
        const position = index.position.get(candidate) ?? -1;
        if (position <= start || !sameIndexedFile(index, body, candidate)) continue;
        const child = index.expandedBodyKey.get(candidate) || sourceKey(expandedBodySource(candidate));
        if (bindings.some(binding => binding.sourceKey && child && (binding.sourceKey === child || binding.sourceKey.includes(child)))) continue;
        end = position;
        break;
      }
      index.bodyBoundary.set(body, end);
    }
    const ambiguous = new Map();
    const candidates = new Set();
    if (exactMembers) exactMembers.forEach(row => candidates.add(row));
    fastRows(index.compactMembers, body).forEach(row => candidates.add(row));
    const addressChildren = index.compactChildren.get(body) || [];
    for (const binding of bindings) {
      for (const row of index.byOriginal.get(binding.tokenKey) || []) candidates.add(row);
      for (const variant of binding.sourceVariants) {
        for (const row of index.byOriginal.get(variant) || []) candidates.add(row);
      }
      for (const row of index.byOwnerToken.get(binding.tokenKey) || []) candidates.add(row);
    }
    const ordinal = index.bodyOrdinal.get(body) ?? -1;
    for (let candidateOrdinal = ordinal + 1; candidateOrdinal < index.bodies.length; candidateOrdinal += 1) {
      const candidate = index.bodies[candidateOrdinal];
      if ((index.position.get(candidate) ?? end) >= end) break;
      candidates.add(candidate);
    }
    const bodyFullSource = contextFullSentence(context);
    const stem = rowKey(body).replace(TEMPLATE_SUFFIX_RE, '');
    const windowRows = [...candidates]
      .filter(row => {
        if (row === body) return false;
        const position = index.position.get(row) ?? -1;
        if (exactMembers) return exactMembers.includes(row);
        if (context.sourcePointer) return false;
        if (compactTemplateOwner(index, body, row)) return true;
        if (index.compactOwners.has(row)) return false;
        if (index.bodyAddresses.get(body) && index.bodyAddresses.get(row)) return false;
        const rowContext = row.__ptContext;
        if (rowContext.sourcePointer || Array.isArray(rowContext.templateOwners)) return false;
        const memberKey = rowKey(row);
        if (stem && memberKey.startsWith(stem + '.')) {
          const nearer = index.bodies.some(child => child !== body && child !== row
            && rowKey(child).replace(TEMPLATE_SUFFIX_RE, '').startsWith(stem + '.')
            && memberKey.startsWith(rowKey(child).replace(TEMPLATE_SUFFIX_RE, '') + '.'));
          if (!nearer) return true;
          if (rowContext.ownerTokens.length || index.bodySet.has(row)) return false;
        }
        const leafFullSource = contextFullSentence(rowContext);
        if ((leafFullSource === bodyFullSource || sourceKey(bodyFullSource) === sourceKey(leafFullSource))
          && leafFullSource !== rowOriginal(row)) return true;
        if (windowContainsKey(body, row)) return true;
        return position > start && position < end && (!rowContext.raw || index.bodySet.has(row));
      })
      .sort((left, right) => index.position.get(left) - index.position.get(right));
    for (const row of windowRows) {
      if (!sameIndexedFile(index, body, row)) continue;
      const rowContext = row.__ptContext || currentRowContext(row);
      const owners = Array.isArray(rowContext.ownerTokens) ? rowContext.ownerTokens : [];
      const original = index.originalKey.get(row) || sourceKey(rowOriginal(row));
      const isBody = index.bodySet.has(row);
      const eligible = bindings.map((binding, bindingIndex) => {
        if (/^\{BuildingBlock:[^{}]+\}$/.test(binding.sourceExpression.trim())) return -1;
        if (isBody && exactMembers) return bindExactChildPath(index, body, row, binding, context, rowContext) ? bindingIndex : -1;
        if (owners.length) return owners.includes(binding.token) ? bindingIndex : -1;
        if (original === binding.tokenKey) return bindingIndex;
        if (isBody) {
          const child = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
          return binding.sourceKey && child && (binding.sourceKey === child || binding.sourceKey.includes(child)) ? bindingIndex : -1;
        }
        return binding.sourceVariants.has(original) ? bindingIndex : -1;
      }).filter(bindingIndex => bindingIndex >= 0).filter(bindingIndex => {
        // A legacy token label identifies a slot, not a repeated occurrence
        // inside it. A different flattened complete expression cannot prove
        // which nested branch owns that leaf; keep it independently visible.
        const leafFullSource = contextFullSentence(rowContext);
        if (exactMembers || isBody || !leafFullSource || leafFullSource === bodyFullSource || compactTemplateOwner(index, body, row)
          || sourceKey(leafFullSource) === sourceKey(rowOriginal(row))
          || sourceShapeForRaw(leafFullSource) === sourceShapeForRaw(bodyFullSource)) return true;
        return legacyOccurrenceCandidates(bindings[bindingIndex].sourceExpression, rowOriginal(row)).length <= 1;
      });
      if (!eligible.length) continue;
      if (isBody) {
        if (exactMembers && eligible.length !== 1) {
          eligible.forEach(bindingIndex => bindings[bindingIndex].childBodyPaths.delete(row));
          continue;
        }
        eligible.forEach(bindingIndex => bindings[bindingIndex].childBodies.push(row));
        continue;
      }
      if (eligible.length === 1 || owners.length) {
        eligible.forEach(bindingIndex => bindings[bindingIndex].rows.push(row));
        continue;
      }
      const signature = `${original}\u0000${eligible.join(',')}`;
      if (!ambiguous.has(signature)) ambiguous.set(signature, { eligible, rows: [] });
      ambiguous.get(signature).rows.push(row);
    }
    ambiguous.forEach(group => {
      // Multiple slots may share identical source wording. Physical row order
      // does not prove slot ownership, even when the row and slot counts match.
      // Leave these rows unbound so writeback cannot draft into a guessed slot.
      group.eligible.forEach(bindingIndex => {
        bindings[bindingIndex].ambiguousRows = [
          ...(bindings[bindingIndex].ambiguousRows || []), ...group.rows,
        ];
      });
    });
    for (const child of addressChildren) bindCompactChild(index, body, child, bindings);
    bindings.forEach(binding => {
      resolveDynamicSource(body, binding);
      const compact = binding.rows.some(row => compactTemplateOwner(index, body, row));
      if (compact) {
        const family = legacyTemplateFamily(body);
        const paths = new Map(binding.rows.map(row => {
          const suffix = family && rowKey(row).startsWith(family.root + '.')
            ? rowKey(row).slice(family.root.length + 1).replace(/^\d+\./, '') : '';
          const path = '/' + suffix.split('.').map(part => ({ cyc: 'cycle', seq: 'sequence', rnd: 'random' })[part] || part).join('/');
          return [row, suffix && compactTemplateOwner(index, body, row)
            && sourceDisplayLiteralAt(binding.sourceExpression, path, index) === rowOriginal(row) ? path : null];
        }));
        if (paths.size > 1 && [...paths.values()].every(Boolean)) {
          const order = index.compactPathOrder ??= new Intl.Collator('en', { numeric: true });
          binding.rows.sort((left, right) => order.compare(paths.get(left), paths.get(right)));
        }
      }
      if (compact || compatibility || context.templateSlotSources.length || (context.sourcePointer && exactMembers)) {
        bindLiteralBranches(index, body, binding, context);
      }
      prepareBindingScope(index, binding);
    });
  }

  const opaqueCall = /^\{BuildingBlock:[^{}]+\}$/;

  function hasOpaqueSlot(bindings) {
    return bindings.some(binding => opaqueCall.test(binding.sourceExpression.trim())
      || binding.childViews?.some(child => hasOpaqueSlot(child.slotBindings)));
  }

  function renderOpaqueTemplate(sentence, target, rendered = new Map()) {
    if (rendered.has(sentence)) return rendered.get(sentence);
    if (target && approvedEmpty(sentence.row)) return { type: 'sequence', children: [] };
    const bindings = new Map(sentence.slotBindings.map(binding => [binding.token, binding]));
    const valid = (candidate, omissions = false) => {
      const tokens = tokenList(candidate);
      return candidate && (omissions || tokens.length === bindings.size) && new Set(tokens).size === tokens.length
        && tokens.every(token => bindings.has(token));
    };
    const source = [sentence.context?.sourceExpression, sentence.sourceTemplate, sentence.row?.original]
      .map(safeSourceExpression).find(candidate => valid(candidate));
    if (!source) return null;
    const translation = target && [sentence.displayTemplate, sentence.targetTemplate, sentence.templateTranslation]
      .find(candidate => valid(candidate, effectiveStage(sentence.row) > 0));
    const template = translation || source;
    const expand = (node, active) => {
      if (node.type === 'token' && !node.opaqueReference) {
        const binding = bindings.get(node.raw);
        if (!binding) return node;
        const source = binding.sourceExpression.trim();
        if (source === binding.token || opaqueCall.test(source)) return { ...node, opaqueReference: true };
        const expression = target ? binding.targetExpression : binding.sourceExpression;
        if (!expression || expression.trim() === '∅' || active.has(binding)) return { type: 'sequence', children: [] };
        let root = parseBraceExpr(expression);
        const paths = target && binding.childTargetBodyPaths instanceof Map ? binding.childTargetBodyPaths : binding.childBodyPaths;
        const children = (binding.childViews || []).map(child => ({ child, path: paths?.get(child.row) }))
          .filter(item => Array.isArray(item.path)).sort((a, b) => a.path.length - b.path.length);
        const replaced = [];
        for (const { child, path } of children) {
          if (replaced.some(parent => parent.every((part, index) => part === path[index]))) continue;
          let parent = root;
          for (const part of path.slice(0, -1)) parent = parent?.[part];
          if (path.length && !parent?.[path.at(-1)]) continue;
          const nested = renderOpaqueTemplate(child, target, rendered);
          if (!nested) continue;
          replaced.push(path);
          if (path.length) parent[path.at(-1)] = nested;
          else root = nested;
        }
        return expand(root, new Set([...active, binding]));
      }
      if (node.type === 'sequence') return { ...node, children: node.children.map(child => expand(child, active)) };
      if (node.options) return { ...node, options: node.options.map(child => expand(child, active)) };
      return node;
    };
    const display = expand(parseBraceExpr(template), new Set());
    rendered.set(sentence, display);
    return display;
  }

  function provedBodySource(body, context) {
    if (!context.sourcePointer || !context.sourceWindow) return '';
    const original = text(field(body, ['original', 'source'], ''));
    const tokens = tokenList(original);
    const slots = new Map(context.sourceSlots.map(slot => [slot.token, slot]));
    if (!tokens.length || !tokens.every(token => slots.has(token))) return '';
    try {
      return original.replace(TOKEN_RE, token => symbolicSourceNode(slots.get(token).source_node));
    } catch (_) { return ''; }
  }

  function expandBodyDisplaySource(body, index, source, typed) {
    let result = typed ? text(field(body, ['original', 'source'], '')) : source;
    for (const binding of bindingsForBody(index, body)) {
      const node = binding.sourceSlot?.source_node ?? sourceAstExpression(binding.sourceExpression);
      const display = node ? resolveSourceNode(binding, node, index, new Set(), null, null, true) : binding.sourceExpression;
      result = result.split(binding.token).join(display ?? binding.sourceExpression);
      if (node && binding.sourceExpression) result = result.split(binding.sourceExpression).join(display ?? binding.sourceExpression);
    }
    return result;
  }

  function preserveBodyCalls(sentence, index, source, reviewOnly, opaqueTargets) {
    const { row: body, context, slotBindings } = sentence;
    const fields = ['englishComplete', 'chineseComplete', 'rawCompleteSource'];
    const typed = context.sourceSlots?.length;
    if (!reviewOnly) {
      const calls = new Map();
      const visited = new Set();
      const collect = current => {
        if (visited.has(current)) return;
        visited.add(current);
        for (const slot of current.__ptContext.slots) {
          const expression = sourceMetadataText(slot.expression, true);
          if (opaqueCall.test(expression.trim())) calls.set(slot.token, expression);
        }
        for (const child of index.membersByBody.get(current) || []) if (index.bodySet.has(child)) collect(child);
      };
      collect(body);
      for (const [token, expression] of calls) {
        for (const key of typed ? fields : ['rawCompleteSource'])
          sentence[key] = sentence[key].split(token).join(expression);
      }
    }
    for (const key of fields) sentence[key] = sourceMetadataText(sentence[key], true);
    if (!typed && hasOpaqueSlot(slotBindings)
      && (source.includes('{BuildingBlock:') || sentence.translation.includes('{BuildingBlock:'))) {
      const english = renderOpaqueTemplate(sentence, false);
      const chinese = renderOpaqueTemplate(sentence, true, opaqueTargets);
      if (english && chinese) {
        sentence.opaqueDisplay = true;
        sentence.englishComplete = serializeBraceExpr(english);
        sentence.chineseComplete = serializeBraceExpr(chinese);
      }
    }
  }

  function displayChildPaths(index, binding, childViews, context) {
    let paths = binding.childBodyPaths;
    if (binding.sourceSlot) for (const view of childViews) {
      const supplied = paths.get(view.row);
      if (!Array.isArray(supplied) || supplied.length || !view.context.sourcePointer
        || !Array.isArray(view.context.sourceWindow)) continue;
      // A captured window may cover only part of the display subtree.
      const expanded = index.expandedBodyKey.get(view.row) || sourceKey(expandedBodySource(view.row));
      const source = view.sourceTemplate.replace(TOKEN_RE, token =>
        (view.context.suppliedSourceSlots || view.context.slots).find(slot => slot.token === token)?.expression ?? token);
      const path = expanded ? exactChildBranchPath(binding.sourceExpression, expanded,
        view.context.sourcePointer, binding.sourceSlot.source_pointer, false, context.templateMembers, source) : null;
      if (paths === binding.childBodyPaths) paths = new Map(paths);
      if (path === null) paths.delete(view.row);
      else paths.set(view.row, path);
    }
    if (!context.sourcePointer && !Array.isArray(context.templateMembers) && !context.templateSlotSources.length) {
      for (const view of childViews) {
        if (paths.has(view.row) || binding.childWindows?.has(view.row) || view.context.sourcePointer || view.context.templateSlotSources.length) continue;
        // An unpointed child needs one complete and unique subtree match.
        const expanded = index.expandedBodyKey.get(view.row) || sourceKey(expandedBodySource(view.row));
        const path = expanded ? exactChildBranchPath(binding.sourceExpression, expanded, '', '', true) : null;
        if (path === null) continue;
        if (paths === binding.childBodyPaths) paths = new Map(paths);
        paths.set(view.row, path);
      }
    }
    return paths;
  }

  function reconstructBodyGroup(body, index) {
    const context = body.__ptContext || currentRowContext(body);
    const fullSentence = contextFullSentence(context, rowOriginal(body));
    // Reuse child displays produced while resolving the parent. Any recursion
    // guard discards these because standalone child resolution has a new stack.
    const fallback = { used: false, targetTemplate: false, leaves: [], bodyDisplays: new Map() };
    const deleted = approvedEmpty(body);
    const targetTemplate = translatedTemplate(body, true);
    let rendered = resolveBody(body, index, new Set(), fallback, true, targetTemplate);
    const bodyDisplays = fallback.bodyDisplays;
    delete fallback.bodyDisplays;
    // Postpositive/body-review-only roots are source-only rows: unlike normal
    // runtime bodies they intentionally have no leaf rows in ParaTranz. Keep
    // the root visible and editable by exposing its token skeleton instead of
    // dropping the sentence when no runtime translation can be resolved.
    const reviewOnlyRoot = isPostpositiveTemplateRow(body);
    if (!deleted && reviewOnlyRoot && (!rendered || tokenList(rendered).length)) {
      rendered = targetTemplate
        || (rowUsesTranslation(body) && rowTranslation(body))
        || rowOriginal(body)
        || contextSourceExpression(context, rowOriginal(body))
        || contextFullSentence(context, rowOriginal(body));
      if (rendered) {
        fallback.used = true;
        fallback.targetTemplate = true;
      }
    }
    // A direct self-binding is an exported opaque call, not a missing leaf.
    // Keep only that explicitly declared token; unknown references and
    // cross-token cycles must still prevent an ordinary body from resolving.
    const remainingTokens = tokenList(rendered);
    const unresolvedTokens = remainingTokens.length && !reviewOnlyRoot && remainingTokens.some(token =>
      !context.slots.some(slot => slot.token === token && slot.expression.trim() === token)
      || tokenList(rowOriginal(body)).filter(value => value === token).length !== 1
      || remainingTokens.filter(value => value === token).length !== 1);
    if (!deleted && (
      !rendered
      || unresolvedTokens
      || (!fallback.used && !targetTemplate && hasUntranslatedWords(fullSentence, rendered))
      || (!fallback.used && !targetTemplate && !usefulTranslation(rendered, fullSentence))
    )) return null;
    const compatibility = legacyBodyCompatibility(index, body);
    // The complete-sentence view must retain the expanded topology.  The
    // source-expression token skeleton is only the writeback/template form;
    // preferring it here collapses the view to a single leaf when the target
    // template was malformed or copied from a leaf row.
    const typed = Boolean(context.sourceSlots?.length);
    const proofSource = typed ? provedBodySource(body, context) : '';
    const source = proofSource || compatibility?.completeSource || fullSentence
      || contextSourceExpression(context, rowOriginal(body)) || rowOriginal(body);
    // The exact current template owns its fixed literals; the human full
    // sentence may flatten calls and omit their parameters or empty controls.
    const completeSource = typed || source.includes('⟦') || /\{\s*"/.test(source)
      ? expandBodyDisplaySource(body, index, source, typed) : source;
    const rawContextSource = contextRawFullSentence(context, source);
    let rawCompleteSource = rawContextSource
      && (rawContextSource === completeSource
        || sourceShapeForRaw(sourceMetadataText(rawContextSource, true)) === sourceShapeForRaw(sourceMetadataText(completeSource, true)))
      ? rawContextSource : completeSource;
    if (typed) {
      // Metadata may retain an explicit empty-arm marker, but the current
      // SOURCE expansion owns its literal boundary bytes, not display trim.
      rawCompleteSource = (completeSource.match(/^\s*/)?.[0] || '') + rawCompleteSource.trim()
        + (completeSource.match(/\s*$/)?.[0] || '');
    }
    const publicSource = tokenList(source).length ? source : rawCompleteSource;
    const claimedRows = [];
    const visitedBodies = new Set();
    const collectOwnedRows = currentBody => {
      if (visitedBodies.has(currentBody)) return;
      visitedBodies.add(currentBody);
      for (const binding of bindingsForBody(index, currentBody)) {
        binding.rows.forEach(row => claimedRows.push(row));
        binding.childBodies.forEach(child => {
          claimedRows.push(child);
          collectOwnedRows(child);
        });
      }
      for (const member of index.membersByBody.get(currentBody) || []) {
        if (index.bodySet.has(member) && !bindingsForBody(index, currentBody).some(binding => binding.childBodies.includes(member))) continue;
        claimedRows.push(member);
        if (index.bodySet.has(member)) collectOwnedRows(member);
      }
      for (const member of fastRows(index.compactMembers, currentBody)) {
        if (!index.bodySet.has(member) && !member.__ptContext.ownerTokens.length) claimedRows.push(member);
      }
    };
    collectOwnedRows(body);
    if (!context.sourcePointer && !Array.isArray(context.templateMembers)) {
      const expanded = compatibility ? sourceKey(expandedBodySource(body)) : index.expandedBodyKey.get(body);
      for (const row of index.byOriginal.get(expanded) || []) {
        if (row !== body && sameIndexedFile(index, body, row)) claimedRows.push(row);
      }
    }
    const seenClaimedRows = new Set();
    const uniqueClaimedRows = claimedRows
      .filter(row => !seenClaimedRows.has(row) && (seenClaimedRows.add(row), true))
      .sort((left, right) => (index.position.get(left) ?? 0) - (index.position.get(right) ?? 0));
    const templateTranslation = deleted ? '' : targetTemplate || rowOriginal(body);
    const childViewsByBody = new Map();
    const opaqueTargets = new Map();
    const activeViews = new Set([body]);
    const publicBindings = (currentBody, template) => {
      const targetOrder = new Map(tokenList(template).map((token, index) => [token, index]));
      return bindingsForBody(index, currentBody).map(binding => {
        // A nested leaf belongs to its local body and slot, not to all equal
        // text in the parent expression. Keep direct rows unchanged and expose
        // the resolver's admitted child identity graph for flow annotation.
        const childViews = binding.childBodies.length ? binding.childBodies.map(childView).filter(Boolean) : [];
        const childBodyPaths = childViews.length
          ? displayChildPaths(index, binding, childViews, currentBody.__ptContext) : binding.childBodyPaths;
        return {
          ...binding,
          targetIndex: targetOrder.has(binding.token) ? targetOrder.get(binding.token) : binding.sourceIndex,
          childViews,
          childBindings: new Map(childViews.map(view => [view.row, view])),
          childBodyPaths,
        };
      }).sort((left, right) => left.targetIndex - right.targetIndex);
    };
    const childView = child => {
      if (activeViews.has(child)) return null;
      if (childViewsByBody.has(child)) return childViewsByBody.get(child);
      activeViews.add(child);
      const sourceTemplate = rowOriginal(child);
      const targetTemplate = translatedTemplate(child, true);
      const templateTranslation = approvedEmpty(child) ? '' : targetTemplate || sourceTemplate;
      const chineseComplete = bodyDisplays?.get(child)
        ?? resolveBody(child, index, new Set(), { used: false, targetTemplate: false, leaves: [] }, true, targetTemplate);
      const slotBindings = publicBindings(child, templateTranslation);
      const owned = new Set([child]);
      for (const binding of slotBindings) {
        binding.rows.forEach(row => owned.add(row));
        binding.childViews.forEach(view => view.rows.forEach(row => owned.add(row)));
      }
      for (const member of index.membersByBody.get(child) || []) {
        if (index.bodySet.has(member) && !slotBindings.some(binding => binding.childBodies.includes(member))) continue;
        owned.add(member);
      }
      for (const member of fastRows(index.compactMembers, child)) {
        if (!index.bodySet.has(member) && !member.__ptContext.ownerTokens.length) owned.add(member);
      }
      const view = {
        row: child,
        displayTemplate: displayTemplate(child, index, templateTranslation),
        sourceTemplate,
        targetTemplate,
        templateTranslation,
        englishComplete: expandBodyDisplaySource(child, index, sourceTemplate, Boolean(child.__ptContext.sourceSlots?.length)),
        chineseComplete,
        context: child.__ptContext || currentRowContext(child),
        slotBindings,
        rows: [child, ...[...owned].filter(row => row !== child)
          .sort((left, right) => (index.position.get(left) ?? 0) - (index.position.get(right) ?? 0))],
      };
      if (!view.context.sourceSlots?.length && hasOpaqueSlot(slotBindings) && chineseComplete.includes('{BuildingBlock:')) {
        const display = renderOpaqueTemplate(view, true, opaqueTargets);
        if (display) {
          view.expandedTarget = chineseComplete;
          view.chineseComplete = serializeBraceExpr(display);
        }
      }
      activeViews.delete(child);
      childViewsByBody.set(child, view);
      return view;
    };
    const slotBindings = publicBindings(body, templateTranslation);
    const authorTargetIssues=[body,...uniqueClaimedRows].map(authorTargetIssue).filter(Boolean);
    const fallbackStatus = authorTargetIssues.length ? 'unresolved-author-target'
      : fallback.targetTemplate ? 'source-template' : fallback.leaves.length ? 'partial-leaves' : 'none';
    const sentence = {
      kind: 'template',
      displayTemplate: displayTemplate(body, index, templateTranslation),
      sourceTemplate: rowOriginal(body),
      targetTemplate,
      // Keep englishComplete as the normalized UI/writeback string.  The
      // physical publication source, including standalone `∅`, lives in
      // rawCompleteSource so leaf consumers retain the established AST shape.
      englishComplete: fallback.targetTemplate && !targetTemplate ? rawCompleteSource : completeSource,
      chineseComplete: rendered,
      fallbackStatus,
      authorTargetIssues,
      fallback,
      source: publicSource,
      full: publicSource,
      fullSentence: publicSource,
      rawCompleteSource,
      translation: rendered,
      translated: rendered,
      templateTranslation,
      slotTemplate: templateTranslation,
      row: body,
      rows: [body, ...uniqueClaimedRows.filter(row => row !== body)],
      keys: [text(field(body, ['key'], ''))].filter(Boolean),
      rowIndexes: [body.__rowIndex],
      context,
      slotBindings,
      __body: true,
      __claimedRows: uniqueClaimedRows,
    };
    const callSyntax = /\{(?:BuildingBlock:|\s*")/;
    if (typed || index.membersByBody.has(body) || callSyntax.test(completeSource) || callSyntax.test(rendered)
      || callSyntax.test(rawCompleteSource) || context.slots.some(slot => callSyntax.test(slot.expression))) {
    preserveBodyCalls(sentence, index, source, reviewOnlyRoot, opaqueTargets);
    }
    sentence.translation = sentence.chineseComplete;
    sentence.translated = sentence.chineseComplete;
    return sentence;
  }

  function normaliseRows(input, file = '') {
    if (Array.isArray(input)) return input.map(value => {
      const row = value && typeof value === 'object' ? value : { original: text(value) };
      return file && !rowFile(row) ? { ...row, __file: file } : row;
    });
    if (!input || typeof input !== 'object') return [];
    for (const key of ['rows', 'strings', 'data', 'results', 'items']) {
      if (Array.isArray(input[key])) return normaliseRows(input[key], file || selectedFile(input));
    }
    const flattened = [];
    for (const [path, values] of Object.entries(input)) {
      if (!Array.isArray(values)) continue;
      for (const row of values) flattened.push({ ...(row || {}), __file: field(row, ['relative_path', 'file', 'path'], path) || path });
    }
    return flattened;
  }

  function rowFile(row) {
    const route = field(row, ['__file', 'relative_path', 'relativePath', 'path'], '');
    if (route) return physicalRoute(route);
    const file = field(row, ['file'], '');
    if (file && typeof file === 'object') return selectedFile(file);
    return typeof file === 'string' && !/^\d+$/.test(file) ? physicalRoute(file) : '';
  }

  function selectedFile(file) {
    if (typeof file === 'string') return physicalRoute(file);
    if (!file || typeof file !== 'object') return '';
    return physicalRoute(field(file, ['relative_path', 'relativePath', 'file', 'path', 'name', 'filename'], ''));
  }

  function preserveExactStandaloneEdges(sentence) {
    if (!sentence || sentence.rows?.length !== 1) return sentence;
    const row = sentence.rows[0];
    const original = text(field(row, ['original', 'source'], ''));
    const translation = text(field(row, ['translation', 'translated'], ''));
    if (!original.trim() || tokenList(original).length || /[{}]/.test(original)
      || text(sentence.source).trim() !== original.trim()
      || sentence.chineseComplete !== translation.trim()
      || !usefulTranslation(translation, original)) return sentence;
    for (const name of ['englishComplete', 'source', 'full', 'fullSentence']) sentence[name] = original;
    for (const name of ['chineseComplete', 'translation', 'translated']) sentence[name] = translation;
    return sentence;
  }

  function reconstructGroup(members) {
    const first = members[0];
    const context = currentRowContext(first);
    const source = contextFullSentence(context, text(field(first, ['original', 'source'], '')).trim())
      || text(field(first, ['original', 'source'], '')).trim();
    if (!source) return null;
    const tokenValues = Object.create(null);
    const plainValues = [];
    const candidates = [];
    const candidateRows = [];
    const keys = [];
    const untranslated = [];
    const represented = [];
    for (const row of members) {
      const original = text(field(row, ['original', 'source'], '')).trim();
      const translation = rowTranslation(row);
      represented.push(row);
      if (field(row, ['key'], '')) keys.push(text(field(row, ['key'])));
      if (!rowUsesTranslation(row)) {
        if (original && !untranslated.includes(original)) untranslated.push(original);
        continue;
      }
      const originals = tokenList(original);
      const translatedTokens = tokenList(translation);
      if (originals.length === 1 && TOKEN_ONE_RE.test(original)) {
        tokenValues[originals[0]] = translation;
      } else if (translatedTokens.length || originals.length > 1 || original === source) {
        candidates.push(translation);
        candidateRows.push(row);
      } else if (original) {
        plainValues.push({ original, translation });
      }
    }

    if (!represented.length) return null;
    let rendered = '';
    // Prefer an already translated template.  Its fixed text is authoritative;
    // only ⟦Name:NN⟧ identities are filled from leaf translations.
    const template = candidates.find(value => tokenList(value).length > 0);
    const templateTranslation = template || '';
    if (template) rendered = replaceTokenIdentity(template, tokenValues);
    else if (candidates.length) rendered = candidates[0];
    else {
      rendered = source;
      for (const token of tokenList(rendered)) {
        if (tokenValues[token] !== undefined) rendered = rendered.replace(token, tokenValues[token]);
        else if (context.slotMap[token]) {
          rendered = rendered.replace(token, context.slotMap[token]);
        }
      }
      for (const pair of plainValues) rendered = replaceFirst(rendered, pair.original, pair.translation);
    }
    const translatedCount = plainValues.length + candidates.length + Object.keys(tokenValues).length;
    if (!rendered && !translatedCount) return null;
    const fallbackLeaves = translatedCount ? untranslated.filter(value => value !== source) : [source];
    const fallback = {
      used: translatedCount === 0 || fallbackLeaves.length > 0,
      targetTemplate: false,
      leaves: [...new Set(fallbackLeaves)],
    };
    const fallbackStatus = translatedCount === 0 ? 'untranslated'
      : fallback.used ? 'partial-leaves' : 'none';
    const primary = candidateRows[0] || represented.find(rowUsesTranslation) || first;
    return preserveExactStandaloneEdges({
      kind: 'plain',
      englishComplete: source,
      chineseComplete: rendered.trim(),
      fallbackStatus,
      fallback,
      source,
      full: source,
      fullSentence: source,
      translation: rendered.trim(),
      translated: rendered.trim(),
      templateTranslation,
      slotTemplate: templateTranslation,
      row: primary,
      rows: represented,
      keys: [...new Set(keys)],
      rowIndexes: represented.map((row, index) => row.__rowIndex === undefined ? index : row.__rowIndex),
      context,
    });
  }

  function reconstructFallbackRow(row) {
    const source = rowOriginal(row);
    if (!source) return null;
    const context = row.__ptContext || currentRowContext(row);
    const translated = rowIsActive(row) ? normalizeTargetText(row) : '';
    const empty = approvedEmpty(row);
    const rendered = empty ? '' : translated || source;
    const fallback = {
      used: !translated && !empty,
      targetTemplate: false,
      leaves: translated || empty ? [] : [source],
    };
    return preserveExactStandaloneEdges({
      kind: 'plain',
      englishComplete: source,
      chineseComplete: rendered,
      fallbackStatus: translated || empty ? 'none' : 'untranslated',
      authorTargetIssues: [authorTargetIssue(row)].filter(Boolean),
      fallback,
      source,
      full: source,
      fullSentence: source,
      translation: rendered,
      translated: rendered,
      templateTranslation: '',
      slotTemplate: '',
      row,
      rows: [row],
      keys: [rowKey(row)].filter(Boolean),
      rowIndexes: [row.__rowIndex],
      context,
    });
  }

  function reconstructUnresolvedBodyRow(row) {
    const context = row.__ptContext || currentRowContext(row);
    const authorIssue = authorTargetIssue(row);
    // Legacy target-only Slots are not a source or ownership contract. If
    // their body could not render, or an unproved authored omission rejects
    // a native body, retain its physical pair for the read-only appendix.
    if (!context.isBodyTemplate || (!context.targetSlots?.length && !authorIssue)
      || context.sourcePointer || Array.isArray(context.templateMembers)
      || Array.isArray(context.templateOwners)) return null;
    const source = rowOriginal(row);
    if (!source) return null;
    const authored = rowIsActive(row);
    const target = approvedEmpty(row) ? '' : authored ? rowTranslation(row) : source;
    return {
      kind: 'plain', englishComplete: source, chineseComplete: target,
      source, full: source, fullSentence: source, translation: target, translated: target,
      templateTranslation: '', slotTemplate: '', row, rows: [row],
      keys: [rowKey(row)].filter(Boolean), rowIndexes: [row.__rowIndex], context,
      authorTargetIssues: authorIssue ? [authorIssue] : [],
      fallbackStatus: authorIssue ? 'unresolved-author-target' : 'unresolved-template',
      fallback: { used: true, targetTemplate: !authored, leaves: tokenList(source), unresolved: true },
    };
  }

  function unclaimedFallback(row, index, authorDiagnostics) {
    if (!index.bodySet.has(row)) return reconstructFallbackRow(row);
    const fallback = reconstructUnresolvedBodyRow(row);
    if (fallback?.fallbackStatus === 'unresolved-author-target'
      && bindingsForBody(index, row).some(binding => binding.rows.length)) {
      authorDiagnostics.push(fallback);
      return null;
    }
    return fallback;
  }

  function legacySourceShape(value) {
    return withoutEmptyBranchMarkers(value).replace(/\|}/g, '}').replace(/\s+/g, ' ').trim();
  }

  function legacyWordCharacter(value) {
    return /[\p{L}\p{N}_]/u.test(text(value));
  }

  function legacyOccurrenceBoundary(source, start, end, fragment) {
    const value = text(fragment);
    if (!value || !/[\p{L}\p{N}]/u.test(value)) return true;
    const before = value[0];
    const after = value[value.length - 1];
    return !(legacyWordCharacter(before) && legacyWordCharacter(text(source)[start - 1]))
      && !(legacyWordCharacter(after) && legacyWordCharacter(text(source)[end]));
  }

  function legacyOccurrenceCandidates(source, original) {
    const haystack = text(source);
    const raw = text(original);
    const trimmed = raw.trim();
    // Preserve exact whitespace when it exists. Only use the trimmed spelling
    // when the exporter included context padding that is absent from the
    // complete sentence (a common fixed-literal export shape).
    const variants = raw ? [{ fragment: raw, padded: false }] : [];
    if (trimmed && trimmed !== raw) variants.push({ fragment: trimmed, padded: true });
    for (const variant of variants) {
      const fragment = variant.fragment;
      const result = [];
      let from = 0;
      while (from <= haystack.length) {
        const matchStart = haystack.indexOf(fragment, from);
        if (matchStart < 0) break;
        let start = matchStart;
        let end = matchStart + fragment.length;
        if (variant.padded) {
          const leftPadding = raw.length - raw.trimStart().length;
          const rightPadding = raw.length - raw.trimEnd().length;
          let remaining = leftPadding;
          while (start > 0 && remaining > 0 && /\s/u.test(haystack[start - 1])) {
            start -= 1;
            remaining -= 1;
          }
          remaining = rightPadding;
          while (end < haystack.length && remaining > 0 && /\s/u.test(haystack[end])) {
            end += 1;
            remaining -= 1;
          }
        }
        if (legacyOccurrenceBoundary(haystack, start, end, haystack.slice(start, end)))
          result.push({ start, end, fragment: haystack.slice(start, end) });
        from = Math.max(matchStart + fragment.length, matchStart + 1);
      }
      if (result.length) return result;
    }
    return [];
  }

  function legacyMemberSourcePath(key) {
    const block = text(key).match(/^BB\.([^.]+)\.(.*)$/);
    if (!block) return '';
    const aliases = { else: 'otherwise', seq: 'sequence', cyc: 'cycle', rnd: 'random' };
    return '/buildingBlocks/' + block[1] + '/' + block[2].split('.')
      .map(part => aliases[part] || part).join('/');
  }

  function legacyTemplateFamily(row) {
    const key = rowKey(row);
    const block = key.match(/^(?:[^.]+\.)+buildingBlocks\.([^.]+)\.(.*)$/);
    const stitch = key.match(/^[^.]+\.stitches\.(.*?)\.content\.(.*)$/);
    if (!block && !stitch) return null;
    const root = block ? 'BB.' + block[1] : stitch[1].replace(/\.stitches\./g, '.');
    const path = block ? '/buildingBlocks/' + block[1] + '/' + block[2].split('.').join('/')
      : '/' + key.slice(key.indexOf('stitches.')).split('.').join('/');
    const context = currentRowContext(row);
    const owner = context.raw.match(/^Source owner:\s*(.+)$/m)?.[1]?.trim();
    const marker = block ? '.buildingBlocks.' : '.stitches.';
    if (owner && owner !== key.slice(0, key.indexOf(marker))) return null;
    const pointer = context.sourcePointer;
    if (pointer && !path.startsWith(pointer + '/')) return null;
    if (pointer && Array.isArray(context.sourceWindow)) {
      const suffix = path.slice(pointer.length + 1).split('/')[0];
      if (suffix !== context.sourceWindow.join('-')) return null;
      if (block && [...(context.templateMembers || []), ...context.templateSlotSources].some(reference => {
        const source = text(reference.source_pointer);
        if (!source.startsWith(pointer + '/')) return true;
        const ordinal = Number(source.slice(pointer.length + 1).split('/')[0]);
        return !Number.isInteger(ordinal) || ordinal < context.sourceWindow[0] || ordinal >= context.sourceWindow[1];
      })) return null;
    }
    const node = pointer || path.replace(/\/__template__$/, '');
    // Old native body rows predate explicit members. Their encoded source
    // family only bounds a unique display window; it grants no writeback.
    if (block && !pointer && isTemplateRow(row)
      && !Array.isArray(context.templateMembers) && !Array.isArray(context.templateOwners)
      && context.slots.length && /\.\d+-\d+\.root[^.]*\.__body_template__$/.test(key))
      return { root, node, explicitLegacy: false };
    if (!node.startsWith('/') || (block && node.endsWith('/__body_template__'))) return null;
    // Old local templates have no source-window header. Their exact members
    // and slot pointers must prove the same subtree as their source key.
    if (block && !pointer) {
      if (!Array.isArray(context.templateMembers) || !context.templateSlotSources.length) return null;
      if ([...context.templateMembers, ...context.templateSlotSources]
        .some(reference => !text(reference.source_pointer).startsWith(node + '/'))) return null;
      if (context.templateMembers.some(reference => legacyMemberSourcePath(reference.key) !== reference.source_pointer)) return null;
    }
    return { root, node, explicitLegacy: Boolean(block && !pointer) };
  }

  const fastIndexes = new WeakMap();
  const EMPTY_ROWS = [];
  const BLOCK_KEY = /(?:^|\.)buildingBlocks\.([^.[\]]+)/;
  const BODY_WINDOW = /\.(\d+)-(\d+)\.root[^.]*\.__body_template__$/;
  const FIGHT_BOUNDARY = /\.\d+(?:\.|$)/;
  const PATH_ALIASES = { else: 'otherwise', cyc: 'cycle', seq: 'sequence', rnd: 'random' };
  const addressSegment = part => Object.hasOwn(PATH_ALIASES, part) ? PATH_ALIASES[part] : part;

  function templateAddress(row) {
    const key = rowKey(row);
    const file = rowFileIdentity(row);
    const context = row.__ptContext || currentRowContext(row);
    if (context.sourcePointer && isTemplateRow(row)) {
      return { file, owner: key.match(/^s([12])\./i)?.[1] || key.match(/^Sorcery([12])\./i)?.[1] || '',
        path: context.sourcePointer.slice(1).split('/').map(part => addressSegment(part.replace(/~1/g, '/').replace(/~0/g, '~'))),
        window: context.sourceWindow };
    }
    return compactAddress(key, file);
  }

  function compactAddress(key, file) {
    const body = key.match(/^s([12])\.((?:stitches|buildingBlocks)\..+)\.(\d+)-(\d+)\.root[^.]*\.__body_template__$/);
    if (body && Number(body[4]) > Number(body[3])) {
      return { file, owner: body[1], path: body[2].split('.').map(addressSegment), window: [Number(body[3]), Number(body[4])] };
    }
    if (!key.endsWith('.__template__')) return null;
    const stem = key.replace(TEMPLATE_SUFFIX_RE, '');
    const canonical = stem.match(/^Sorcery([12])\..*?\b(buildingBlocks|stitches)\.(.+)$/);
    if (canonical) return { file, owner: canonical[1], path: [canonical[2], ...canonical[3].split('.').map(addressSegment)], window: null };
    const fight = stem.match(/^(?:Sorcery([12])\.(.+?)\.)?situationContent\.(.+)$/);
    return fight ? { file, owner: fight[1] || '', path: [fight[2] || '', 'situationContent', ...fight[3].split('.').map(addressSegment)], window: null } : null;
  }

  function addressContains(parent, child) {
    if (!parent || !child || (parent.file && child.file && parent.file !== child.file)
      || (parent.owner && child.owner && parent.owner !== child.owner)
      || parent.path.length >= child.path.length || !parent.path.every((part, i) => part === child.path[i])) return false;
    if (!parent.window) return true;
    const ordinal = child.path[parent.path.length];
    return /^\d+$/.test(ordinal) && Number(ordinal) >= parent.window[0] && Number(ordinal) < parent.window[1];
  }

  function sourceAddress(key) {
    if (key.startsWith('BB.')) return key;
    if (key.startsWith('buildingBlocks.') || key.includes('.buildingBlocks.')) {
      const block = BLOCK_KEY.exec(key);
      if (block) return `BB.${block[1]}` + key.slice(block.index + block[0].length);
    }
    if (key[0] !== 's' || !/^s\d+\.stitches\./.test(key)) return key;
    return key.replace(/^s\d+\.stitches\./, '').replace(/\.stitches\./g, '.').replace(/\.content(?=\.|$)/g, '');
  }

  function ownerScope(key, root) {
    let end = key.indexOf('.');
    if (end < 0) return key;
    if (key.startsWith('BB.')) {
      end = key.indexOf('.', 3);
    } else if (key.startsWith('Sorcery') && key.includes('.situationContent.')) {
      end = key.search(FIGHT_BOUNDARY);
    } else if (root && key[0] === 's' && key.startsWith('.stitches.', end)) {
      const start = end + '.stitches.'.length;
      const stop = key.indexOf('.', start);
      return stop < 0 ? key.slice(start) : key.slice(start, stop);
    } else if (key.startsWith('buildingBlocks.') || (root && key.includes('.buildingBlocks.'))) {
      const address = sourceAddress(key);
      return address.match(/^BB\.[^.\[]+/)?.[0] || address;
    }
    return end < 0 ? key : key.slice(0, end);
  }

  function windowContainsKey(body, member) {
    const address = sourceAddress(rowKey(body));
    const window = BODY_WINDOW.exec(address);
    if (!window) return false;
    const normalize = path => path.replace(/\.(else|seq|cyc|rnd)(?=\.|$)/g,
      (_, part) => ({ else: '.otherwise', seq: '.sequence', cyc: '.cycle', rnd: '.random' })[part]);
    const path = normalize(address.slice(0, window.index));
    const key = normalize(sourceAddress(rowKey(member)));
    if (!key.startsWith(path + '.')) return false;
    const ordinal = Number(/^\d+/.exec(key.slice(path.length + 1))?.[0]);
    return ordinal >= Number(window[1]) && ordinal < Number(window[2]);
  }

  function addFastRow(map, key, row) {
    const existing = map.get(key);
    if (!existing) map.set(key, row);
    else if (Array.isArray(existing)) existing.push(row);
    else map.set(key, [existing, row]);
  }

  function fastRows(map, key) {
    const found = map.get(key);
    return Array.isArray(found) ? found : found ? [found] : EMPTY_ROWS;
  }

  function contextLine(raw) {
    let start = raw.indexOf('完整句子：');
    if (start < 0) start = raw.indexOf('完整句子:');
    if (start < 0) return '';
    start += 5;
    const end = raw.indexOf('\n', start);
    return raw.slice(start, end < 0 ? raw.length : end).trim();
  }

  function hasOwnershipContext(raw) {
    return raw.includes('Source slots:') || raw.includes('Template slot sources:');
  }

  function compactOwnerKey(key) {
    key = key.replace(/\[(\d+)\]/g, '.$1');
    const namespace = /^(?:s[12]\.|Sorcery[12]\.(?:.+?\.)?)?(buildingBlocks|stitches)\./.exec(key);
    if (namespace) {
      key = key.slice(namespace[0].length);
      key = namespace[1] === 'buildingBlocks' ? `BB.${key}`
        : key.replace(/\.stitches\./g, '.').replace(/\.content(?=\.|$)/g, '');
    }
    return key.split('.').map(addressSegment).join('.');
  }

  const compactOwnerStems = new WeakMap();
  const compactMemberKeys = new WeakMap();

  function compactOwnerContains(owner, member) {
    if (!owner || !member || typeof owner !== 'object' || typeof member !== 'object') return false;
    const key = rowKey(owner);
    let range = compactOwnerStems.get(owner);
    if (range?.key !== key) {
      const window = BODY_WINDOW.exec(key);
      const stem = compactOwnerKey(window ? key.slice(0, window.index) : key.replace(TEMPLATE_SUFFIX_RE, ''));
      compactOwnerStems.set(owner, range = { key, prefix: `${stem}.`, window });
    }
    const memberKey = rowKey(member);
    let leaf = compactMemberKeys.get(member);
    if (leaf?.key !== memberKey) compactMemberKeys.set(member, leaf = { key: memberKey, path: compactOwnerKey(memberKey) });
    if (!leaf.path.startsWith(range.prefix)) return false;
    if (!range.window) return true;
    const ordinal = Number(/^\d+(?=\.|$)/.exec(leaf.path.slice(range.prefix.length))?.[0]);
    return ordinal >= Number(range.window[1]) && ordinal < Number(range.window[2]);
  }

  function compactOwnerReference(label) {
    if (!label.includes('::')) return null;
    const [route, key, ...original] = label.split('::');
    const wording = original.join('::');
    return key === undefined ? null : {
      route: canonicalLogicalRoute(route),
      key: key.trim(),
      original: original.length ? sourceKey(wording.includes('&') ? decodeHtmlEntities(wording) : wording) : null,
    };
  }

  function indexCompactGroups(index, claims, roots, fixedCandidates, legacyFightLeaves) {
    const routeOf = row => index.routes[index.rowPos.get(row)] || '';
    const rootsByKey = new Map();
    const rootsByOriginal = new Map();
    const byPath = new Map();
    const addresses = new Map();
    const membersByRoot = new Map();
    const ownersByMember = new Map();
    const connect = (owner, row) => {
      addFastRow(membersByRoot, owner, row);
      addFastRow(ownersByMember, row, owner);
    };
    for (const root of roots) {
      const route = routeOf(root);
      const key = rowKey(root);
      if (claims.size || legacyFightLeaves.length) addFastRow(rootsByKey, compositeKey(route, key), root);
      const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
      if (!/(?:^|[\r\n])[ \t]*(?:Source pointer|Template members)\s*:/i.test(raw)) {
        const address = compactAddress(key, route);
        if (address) {
          const segments = address.path.map(segment => compositeKey(segment));
          const indexedPath = `${compositeKey(route)}\u0000${segments.join('\u0000')}`;
          addresses.set(root, { ...address, indexedPath, segments });
          addFastRow(byPath, indexedPath, root);
        }
      }
    }
    for (const [child, address] of addresses) {
      let end = address.indexedPath.length;
      for (let length = address.path.length - 1; length > 0; length--) {
        end -= address.segments[length].length + 1;
        const candidates = byPath.get(address.indexedPath.slice(0, end));
        if (!candidates) continue;
        const parents = Array.isArray(candidates) ? candidates.filter(parent => addressContains(addresses.get(parent), address))
          : addressContains(addresses.get(candidates), address) ? [candidates] : EMPTY_ROWS;
        if (parents.length === 1) {
          connect(parents[0], child);
          addFastRow(index.compactChildren, parents[0], child);
        }
        if (parents.length) break;
      }
    }
    let indexedOriginals = false;
    const decodedSourceKey = value => sourceKey(value.includes('&') ? decodeHtmlEntities(value) : value);
    const qualifiedReferences = new Map();
    const ownerByLabel = new Map();
    for (const [row, labels] of claims) {
      const route = routeOf(row);
      let owners;
      for (const label of labels) {
        let reference = qualifiedReferences.get(label);
        if (reference === undefined) qualifiedReferences.set(label, reference = compactOwnerReference(label));
        let matches;
        if (reference) {
          let indexed = ownerByLabel.get(route);
          if (!indexed) ownerByLabel.set(route, indexed = new Map());
          matches = indexed.get(label);
          if (!matches) {
            const ownerRoute = reference.route;
            if (!ownerRoute || (route && route !== ownerRoute && !route.endsWith('/' + ownerRoute)
              && !/^\d+$/.test(route))) {
              matches = EMPTY_ROWS;
            } else {
              matches = fastRows(rootsByKey, compositeKey(route, reference.key));
              if (reference.original !== null)
                matches = matches.filter(root => decodedSourceKey(rowOriginal(root)) === reference.original);
            }
            indexed.set(label, matches);
          }
        } else {
          matches = fastRows(rootsByKey, compositeKey(route, label));
          if (!matches.length) {
            const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw ?? row.rowContext);
            const tokens = raw.includes('所属槽位')
              ? Array.from(raw.matchAll(/所属槽位[^\S\r\n]*[:：][^\S\r\n]*(⟦[^⟦⟧\r\n]+⟧)/g), match => match[1]) : EMPTY_ROWS;
            const skeleton = decodedSourceKey(label);
            const skeletonTokens = tokenList(skeleton);
            if (tokens.some(token => skeletonTokens.includes(token))) {
              if (!indexedOriginals) {
                for (const root of roots) addFastRow(rootsByOriginal, compositeKey(routeOf(root), sourceKey(rowOriginal(root))), root);
                indexedOriginals = true;
              }
              matches = fastRows(rootsByOriginal, compositeKey(route, skeleton))
                .filter(root => compactOwnerContains(root, row));
            }
          }
        }
        if (matches?.length !== 1 || matches[0] === row || owners?.has(matches[0])) continue;
        owners ??= new Set();
        owners.add(matches[0]);
        connect(matches[0], row);
      }
      if (owners) index.exactCompactOwners.set(row, owners);
    }
    // Older FightScenes exports name the slot but omit the template owner.
    // Include these leaves in the same sentence scope; the resolver still checks each occurrence.
    for (const row of legacyFightLeaves) {
      const context = currentRowContext(row);
      if (context.sourcePointer || context.templateOwners || context.ownerTokens.length !== 1) continue;
      const route = routeOf(row);
      let stem = rowKey(row);
      while (stem.includes('.')) {
        stem = stem.slice(0, stem.lastIndexOf('.'));
        const matches = fastRows(rootsByKey, compositeKey(route, `${stem}.__template__`));
        if (!matches.length) continue;
        const owner = matches[0];
        if (matches.length === 1 && addresses.has(owner)
          && currentRowContext(owner).slots.some(slot => slot.token === context.ownerTokens[0])) connect(owner, row);
        break;
      }
    }
    for (const row of fixedCandidates) {
      const parts = rowKey(row).split('.');
      if (!/^\d+$/.test(parts.pop())) continue;
      const stem = parts.join('.');
      const roots = fastRows(rootsByKey, compositeKey(routeOf(row), `${stem}.__template__`));
      if (roots.length !== 1 || !addresses.has(roots[0])) continue;
      const root = roots[0];
      const original = text(field(row, ['original', 'source'], ''));
      const fixed = rowOriginal(root).split(TOKEN_RE);
      if (!original.trim() || fixed.flatMap(part => legacyOccurrenceCandidates(part, original)).length !== 1) continue;
      index.exactCompactOwners.set(row, new Set([root]));
      connect(root, row);
    }
    // A nested template can be both a member and an owner. Every row in its
    // connected group points to the same local slice in input order.
    for (const start of ownersByMember.keys()) {
      if (index.compactGroups.has(start)) continue;
      const group = new Set([start]);
      const slice = [];
      for (const row of group) {
        index.compactGroups.set(row, slice);
        for (const owner of fastRows(ownersByMember, row)) group.add(owner);
        for (const member of fastRows(membersByRoot, row)) group.add(member);
      }
    }
    for (const row of index.byPosition) index.compactGroups.get(row)?.push(row);
  }

  function indexRows(rows, file = '') {
    const index = {
      rows, byId: new Map(), byKey: new Map(), byOwner: new Map(), rowPos: new Map(),
      keylessByOccurrence: new Map(),
      rootsByOwner: new Map(), bySource: new Map(), anchors: new Map(), compactRows: new Map(),
      compactRoots: new Map(), compactTokens: new WeakMap(),
      exactCompactOwners: new Map(), compactChildren: new Map(), compactGroups: new WeakMap(),
      byPosition: new Array(rows.length), scopes: new Array(rows.length), routes: [], runs: new WeakMap(),
      tokenGroups: new WeakMap(), rendered: new WeakMap(), versions: new WeakMap(), valid: true, count: 0, version: 0,
      invalidate() { index.valid = false; },
    };
    const previousByRoute = new Map();
    const routeCache = new Map();
    const scopesByRoute = new Map();
    const fileRoute = file ? canonicalLogicalRoute(file) : '';
    const roots = [];
    const compactClaims = new Map();
    const fixedCandidates = [];
    const legacyFightLeaves = [];
    const { byId, byKey, rowPos, byOwner, rootsByOwner, byPosition, scopes, routes } = index;
    for (let position = 0; position < rows.length; position += 1) {
      const row = rows[position] && typeof rows[position] === 'object' ? rows[position] : { original: text(rows[position]) };
      const physical = row.__file || row.relative_path || row.relativePath || row.path || (row.file ? rowFile(row) : '');
      if (file && physical && fileRoute !== canonicalLogicalRoute(physical)) continue;
      const routeValue = row.logicalRoute || physical || file || row.fileId || row.file_id || row.__fileId;
      let route = '';
      if (routeValue) {
        route = routeCache.get(routeValue);
        if (route === undefined) routeCache.set(routeValue, route = canonicalLogicalRoute(routeValue));
        routes[position] = route;
      }
      const key = typeof row.key === 'string' ? row.key.trim() : rowKey(row);
      const id = row.id ?? row.stringId ?? row.string_id ?? row.rowId;
      if (id != null) addFastRow(byId, String(id).trim(), row);
      if (key) {
        addFastRow(byKey, key, row);
      } else {
        const occurrence = rowIndex(row);
        if (occurrence !== null) addFastRow(index.keylessByOccurrence, occurrence, row);
      }
      rowPos.set(row, position);
      byPosition[position] = row;
      const root = key.endsWith('__') && TEMPLATE_SUFFIX_RE.test(key);
      const scope = ownerScope(key, root);
      let scopedKey = scope;
      if (route) {
        let keys = scopesByRoute.get(route);
        if (!keys) scopesByRoute.set(route, keys = new Map());
        scopedKey = keys.get(scope);
        if (scopedKey === undefined) keys.set(scope, scopedKey = compositeKey(route, scope));
      }
      scopes[position] = scopedKey;
      addFastRow(byOwner, scopedKey, row);
      if (root) addFastRow(rootsByOwner, scopedKey, row);
      const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw || row.rowContext);
      let ownerLabels = EMPTY_ROWS;
      const firstOwner = raw.indexOf('所属模板');
      if (firstOwner >= 0) {
        const start = Math.max(raw.lastIndexOf('\n', firstOwner), raw.lastIndexOf('\r', firstOwner)) + 1;
        ownerLabels = Array.from(raw.slice(start).matchAll(/(?:^|[\r\n])[ \t]*所属模板[ \t]*[:：][ \t]*([^\r\n]*)/g),
          match => match[1].trim());
      }
      const fightLeaf = !root && (key.includes('.situationContent.') || key.startsWith('situationContent.'));
      if (ownerLabels.length) {
        compactClaims.set(row, ownerLabels);
      } else if (fightLeaf && !raw) {
        fixedCandidates.push(row);
      } else if (fightLeaf && raw.includes('所属槽位')) {
        legacyFightLeaves.push(row);
      }
      if (!ownerLabels.length && route && raw.includes('所属槽位')) {
        const token = raw.match(/(?:^|[\r\n])[ \t]*所属槽位[ \t]*[:：][ \t]*(⟦[^⟦⟧\r\n]+⟧)/)?.[1];
        if (token) {
          const reference = compositeKey(route, token);
          addFastRow(index.compactRows, reference, row);
          index.compactTokens.set(row, reference);
        }
      }
      if (!root && (row.original || '').includes('⟦')) {
        const sourceLine = contextLine(raw);
        if (sourceLine) {
          const source = route ? compositeKey(route, sourceLine) : sourceLine;
          index.tokenGroups.set(row, source);
          addFastRow(index.bySource, source, row);
        }
      }
      if (root) {
        roots.push(row);
        const previous = previousByRoute.get(route);
        const simple = key.indexOf('.') === key.lastIndexOf('.');
        if (simple && previous?.position === position - 1 && previous.simple) {
          const run = index.runs.get(previous.row) || [previous.row];
          index.runs.set(previous.row, run);
          index.runs.set(row, run);
          run.push(row);
        }
        previousByRoute.set(route, { row, position, simple });
      } else if (!raw) {
        const previous = previousByRoute.get(route);
        if (previous) {
          const run = index.runs.get(previous.row) || [previous.row];
          index.runs.set(previous.row, run);
          index.runs.set(row, run);
          run.push(row);
        }
      }
      index.count += 1;
    }
    for (const root of roots) {
      const route = routes[rowPos.get(root)] || '';
      const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
      if (hasOwnershipContext(raw)) {
        const context = parseRowContext(root);
        for (const slot of [...(context.sourceSlots || []), ...context.templateSlotSources]) {
          if (slot.source_pointer) addFastRow(index.anchors, compositeKey(route, slot.source_pointer), root);
        }
      }
      if (route && index.compactRows.size) for (const token of tokenList(rowOriginal(root))) {
        const reference = compositeKey(route, token);
        if (index.compactRows.has(reference)) addFastRow(index.compactRoots, reference, root);
      }
    }
    indexCompactGroups(index, compactClaims, roots, fixedCandidates, legacyFightLeaves);
    return index;
  }

  function drain(job) {
    let step = job.next();
    while (!step.done) step = job.next();
    return step.value;
  }

  function buildFastIndex(rows) {
    const index = indexRows(Array.isArray(rows) ? rows : normaliseRows(rows));
    fastIndexes.set(index.rows, index);
    return index;
  }

  function activeRow(index, current) {
    if (!current || typeof current !== 'object') return null;
    if (index.rowPos.has(current)) return current;
    const id = rowIdentifier(current);
    const key = rowKey(current);
    const candidates = key ? fastRows(index.byKey, key)
      : id ? fastRows(index.byId, id) : fastRows(index.keylessByOccurrence, rowIndex(current));
    const matches = candidates.filter(row => sameRow(row, current, candidates));
    return matches.length === 1 ? matches[0] : null;
  }

  function addProvedRows(index, route, row, metadata, rows) {
    const exactRows = reference => fastRows(index.byKey, reference?.key).filter(candidate =>
      (index.routes[index.rowPos.get(candidate)] || '') === route && candidate.original === reference.original);
    if (Array.isArray(metadata.templateMembers)) for (const match of exactRows(row)) rows.add(match);
    for (const reference of [...(metadata.templateMembers || []), ...(metadata.templateOwners || [])]) {
      const matches = exactRows(reference);
      const pointed = matches.filter(candidate => {
        const proof = parseRowContext(candidate);
        return reference.source_pointer && (reference.source_pointer === proof.sourcePointer
          || (proof.sourceWindow && reference.source_pointer === `${proof.sourcePointer}/${proof.sourceWindow[0]}`));
      });
      if (pointed.length === 1) rows.add(pointed[0]);
      else for (const match of matches) rows.add(match);
    }
    if (metadata.sourceWindow && isTemplateRow(row)) {
      const slots = [...(metadata.sourceSlots || []), ...metadata.templateSlotSources];
      if (slots.length) for (const candidate of fastRows(index.byOwner, index.scopes[index.rowPos.get(row)])) {
        const pointer = parseRowContext(candidate).sourcePointer;
        if (pointer && slots.some(slot => pointer === slot.source_pointer
          || pointer.startsWith(slot.source_pointer + '/'))) rows.add(candidate);
      }
    }
    for (let pointer = metadata.sourcePointer; pointer; pointer = pointer.slice(0, pointer.lastIndexOf('/'))) {
      for (const owner of fastRows(index.anchors, compositeKey(route, pointer))) rows.add(owner);
    }
  }

  function sentenceScope(index, selected) {
    const compact = index.compactGroups.get(selected);
    const position = index.rowPos.get(selected);
    const scope = index.scopes[position];
    const route = index.routes[position] || '';
    const own = parseRowContext(selected);
    const rows = new Set(compact || [selected]);
    const add = candidates => candidates?.forEach(row => {
      if (!index.compactGroups.has(row)) rows.add(row);
    });
    const exact = own.sourcePointer || Array.isArray(own.templateMembers) || Array.isArray(own.templateOwners);
    if (!compact && !exact) {
      const roots = fastRows(index.rootsByOwner, scope);
      if (roots.length) {
        const local = fastRows(index.byOwner, scope);
        const windows = roots.filter(root => BODY_WINDOW.test(rowKey(root)) || rowKey(root).includes('.situationContent.'));
        if (windows.length !== roots.length) add(local);
        else {
          const relevant = windows.filter(root => keyContainsOccurrence(root, selected));
          if (relevant.length) add(local.filter(row => relevant.some(root => keyContainsOccurrence(root, row))));
        }
      }
      add(fastRows(index.bySource, index.tokenGroups.get(selected)));
      add(index.runs.get(selected));
      const root = index.compactRows.size ? compactOwner(index, selected) : null;
      if (root) rows.add(root);
    }
    for (const row of rows) {
      for (const member of index.compactGroups.get(row) || []) rows.add(member);
      if (!compact && !exact && isTemplateRow(row)) {
        add(index.runs.get(row));
        if (index.compactRows.size) for (const token of tokenList(rowOriginal(row))) {
          const reference = compositeKey(route, token);
          const candidates = fastRows(index.compactRows, reference);
          for (const candidate of candidates) if (compactOwner(index, candidate) === row) rows.add(candidate);
        }
      }
      const metadata = parseRowContext(row);
      if (metadata.sourcePointer || metadata.templateMembers || metadata.templateOwners || metadata.sourceWindow) {
        addProvedRows(index, route, row, metadata, rows);
      }
    }
    return [...rows].sort((a, b) => index.rowPos.get(a) - index.rowPos.get(b));
  }

  function keyContainsOccurrence(root, member) {
    if (root === member) return true;
    const key = rowKey(root);
    if (BODY_WINDOW.test(key)) return windowContainsKey(root, member);
    return rowKey(member).startsWith(key.replace(TEMPLATE_SUFFIX_RE, '') + '.');
  }

  function compactOwner(index, row) {
    const owners = index.exactCompactOwners.get(row);
    if (owners) return owners.size === 1 ? owners.values().next().value : null;
    const reference = index.compactTokens.get(row);
    if (!reference) return null;
    const root = index.compactRoots.get(reference);
    return root && !Array.isArray(root) ? root : null;
  }

  function selectBody(index, active) {
    const candidates = index.bodies.filter(body => body === active
      || bindingsForBody(index, body).some(binding => binding.rows.includes(active) || binding.childBodies.includes(active))
      || (compactTemplateOwner(index, body, active) && !active.__ptContext.ownerTokens.length)
      || index.membersByBody.get(body)?.includes(active));
    if (!candidates.length) return null;
    const body = candidates.find(candidate => !index.bodies.some(parent => parent !== candidate
      && bindingsForBody(index, parent).some(binding => binding.childBodies.includes(candidate)))) || candidates[0];
    const seen = new Set();
    let root = body;
    while (!seen.has(root)) {
      seen.add(root);
      const parents = index.bodies.filter(parent => parent !== root
        && bindingsForBody(index, parent).some(binding => binding.childBodies.includes(root)));
      if (parents.length !== 1) break;
      root = parents[0];
    }
    return root;
  }

  function sentenceForRow(index, row) {
    const cached = index.rendered.get(row);
    if (cached && cached.version === (index.versions.get(cached.owner) || 0)) return cached.sentence;
    const members = sentenceScope(index, row);
    const originals = new Map();
    const compactOwners = new Map();
    const compactChildren = new Map();
    const views = new Map();
    const local = members.map(member => {
      const view = { ...member, __ptContext: parseRowContext(member),
        __rowIndex: rowIndex(member) ?? index.rowPos.get(member) };
      originals.set(view, member);
      views.set(member, view);
      return view;
    });
    for (const view of local) {
      const member = originals.get(view);
      const exact = index.exactCompactOwners.get(member);
      const root = exact ? null : compactOwner(index, member);
      if (exact || root) compactOwners.set(view, new Set([...(exact || [root])].map(owner => views.get(owner)).filter(Boolean)));
      const children = fastRows(index.compactChildren, member);
      if (children.length) compactChildren.set(view, children.map(child => views.get(child)).filter(Boolean));
    }
    const active = local[members.indexOf(row)];
    const resolver = local.some(isTemplateRow) ? buildResolverIndex(local, compactOwners, compactChildren) : null;
    let body = null;
    if (resolver) body = resolver.bodies.length === 1 && resolver.bodies[0] === active ? active : selectBody(resolver, active);
    let sentence;
    if (body) {
      sentence = reconstructBodyGroup(body, resolver);
      if ((!sentence || !sentence.rows.includes(active)) && body !== active) {
        body = resolver.bodySet.has(active) ? active : null;
        sentence = body ? reconstructBodyGroup(body, resolver) : null;
      }
    }
    if (!sentence && local.length > 1 && tokenList(rowOriginal(active)).length && !isTemplateRow(active)) {
      const tokens = local.filter(member => !isTemplateRow(member) && tokenList(rowOriginal(member)).length);
      sentence = reconstructGroup(tokens);
    }
    if (!sentence) sentence = body ? unclaimedFallback(body, resolver, index.authorDiagnostics || [])
      : reconstructFallbackRow(active);
    const owner = originals.get(sentence?.row) || row;
    const entry = { sentence, owner, version: index.versions.get(owner) || 0 };
    if (sentence) {
      for (const view of sentence.rows) {
        entry.version = Math.max(entry.version, index.versions.get(originals.get(view)) || 0);
      }
      if (entry.version) index.versions.set(owner, entry.version);
      sentence.version = entry.version;
      for (const view of sentence.rows) index.rendered.set(originals.get(view), entry);
    }
    index.rendered.set(row, entry);
    return sentence;
  }

  function rebuildCurrent(fileOrRows, current, options = {}) {
    const rows = Array.isArray(fileOrRows) ? fileOrRows : normaliseRows(fileOrRows);
    const index = [options.fastIndex, options.lookup, fastIndexes.get(rows)]
      .find(candidate => candidate?.valid && candidate.rows === rows) || buildFastIndex(rows);
    const active = activeRow(index, current);
    return active ? sentenceForRow(index, active) : null;
  }

  function patchRowTranslation(index, row, newTranslation) {
    const active = index?.valid && activeRow(index, row);
    if (!active) return false;
    if (field(active, ['translation', 'translated'], '') === newTranslation) return true;
    active.translation = newTranslation;
    const owner = index.rendered.get(active)?.owner || active;
    index.version += 1;
    index.versions.set(active, index.version);
    if (owner !== active) index.versions.set(owner, index.version);
    return true;
  }

  function* createRebuildJob(fileOrRows, file) {
    const rows = Array.isArray(fileOrRows) ? fileOrRows : normaliseRows(fileOrRows);
    const index = indexRows(rows, file);
    index.authorDiagnostics = [];
    const seen = new Set();
    const result = [];
    for (const row of index.byPosition) {
      if (!row) continue;
      const sentence = sentenceForRow(index, row);
      if (sentence && !seen.has(sentence)) {
        seen.add(sentence);
        result.push(sentence);
      }
      yield;
    }
    result.sort((left, right) => sentenceStart(left) - sentenceStart(right));
    Object.defineProperties(result, {
      authorDiagnostics: { value: index.authorDiagnostics },
      file: { value: file, configurable: true },
      rowCount: { value: index.count, configurable: true },
      currentLookup: { value: index },
    });
    return result;
  }

  function rebuildFile(fileOrRows, file) {
    return drain(createRebuildJob(fileOrRows, selectedFile(file ?? (Array.isArray(fileOrRows) ? '' : fileOrRows))));
  }

  function rebuildFileAsync(fileOrRows, options = {}) {
    const file = selectedFile(options.file ?? (Array.isArray(fileOrRows) ? '' : fileOrRows));
    const job = createRebuildJob(fileOrRows, file);
    const schedule = options.schedule || (callback => setTimeout(callback, 0));
    const now = options.now || (() => globalThis.performance?.now() ?? Date.now());
    const batchSize = Math.max(1, Number(options.batchSize) || 4096);
    const budget = Math.max(1, Math.min(12, Number(options.timeBudgetMs) || 10));
    return new Promise((resolve, reject) => {
      const run = () => {
        try {
          if (options.isCancelled?.()) return resolve(null);
          const deadline = now() + budget;
          for (let step = 0; step < batchSize; step += 1) {
            const next = job.next();
            if (next.done) return resolve(next.value);
            if (now() >= deadline) break;
          }
          schedule(run);
        } catch (error) { reject(error); }
      };
      schedule(run);
    });
  }

  function rowIdentifier(row) {
    if (!row || typeof row !== 'object') return '';
    const value = text(field(row, ['id', 'stringId', 'string_id', 'rowId'], '')).trim();
    return /^\d+$/.test(value) ? value : '';
  }

  function rowIndex(row) {
    const value = row && field(row, [
      'rowIndex', '__rowIndex', 'occurrence', 'occurrenceIndex',
      'occurrence_index', 'rootRowIndex', 'root_row_index',
    ], null);
    return value === undefined || value === null || !Number.isFinite(Number(value)) ? null : Number(value);
  }

  function rowKey(row) {
    return row && typeof row === 'object' ? text(row.key).trim() : '';
  }

  function rowDisambiguator(row) {
    const id = rowIdentifier(row);
    if (id) return `id:${id}`;
    const occurrence = rowIndex(row);
    return occurrence === null ? '' : `occurrence:${occurrence}`;
  }

  function keyMultiplicity(rows, row, multiplicities = null) {
    if (!Array.isArray(rows)) return 0;
    const key = rowKey(row);
    if (!key) return 0;
    const route = rowFileIdentity(row);
    if (multiplicities) {
      const counts = multiplicities.get(key);
      return !counts ? 0 : (!route ? counts.total : (counts.routes.get(route) || 0) + (counts.routes.get('') || 0));
    }
    return rows.filter(candidate => {
      if (!candidate || rowKey(candidate) !== key) return false;
      const candidateRoute = rowFileIdentity(candidate);
      return !route || !candidateRoute || candidateRoute === route;
    }).length;
  }

  function rowFileIdentity(row) {
    return canonicalLogicalRoute(identityOf(row).route);
  }

  function sentenceRows(sentence) {
    if (!sentence || typeof sentence !== 'object') return [];
    return Array.isArray(sentence.rows) ? sentence.rows : (sentence.row ? [sentence.row] : []);
  }

  function sameRow(left, right, universe = null, multiplicities = null) {
    if (left === right) return Boolean(left);
    return compareRows(left, right, { universe,
      count: row => keyMultiplicity(universe, row, multiplicities),
      exactSource: (a, b) => [a, b].some(row => {
        const context = parseRowContext(row);
        return Array.isArray(context.templateMembers) || Array.isArray(context.templateOwners);
      }),
    });
  }

  function rowMatchesQuery(row, query, universe = null) {
    if (!row || query === undefined || query === null) return false;
    if (typeof query === 'object') {
      return sameRow(row, query, universe);
    }
    const wanted = text(query).trim();
    if (!wanted) return false;
    return rowKey(row) === wanted || (/^\d+$/.test(wanted) && rowIdentifier(row) === wanted);
  }

  function sentenceMatchesQuery(sentence, query) {
    if (!sentence || query === undefined || query === null) return false;
    if (sentence === query) return true;
    const rows = sentenceRows(sentence);
    return rows.some(row => rowMatchesQuery(row, query, rows));
  }

  function sentenceStart(sentence) {
    const indexes = sentenceRows(sentence).map(rowIndex).filter(value => value !== null);
    if (indexes.length) return Math.min(...indexes);
    const own = Array.isArray(sentence && sentence.rowIndexes) ? sentence.rowIndexes.map(Number).filter(Number.isFinite) : [];
    return own.length ? Math.min(...own) : Number.MAX_SAFE_INTEGER;
  }

  const sentenceLookupStates = new WeakMap();

  /**
   * Index one published sentence snapshot. The caller owns its lifecycle:
   * invalidate/recreate after changing sentence membership or row identity,
   * including replacing a canonical row within the same arrays. Translation
   * edits do not change membership; refreshed sentence objects need a new index.
   * No array is cached implicitly, so ordinary callers retain live-array reads.
   */
  function createSentenceLookup(sentences) {
    const values = Array.isArray(sentences) ? sentences.filter(Boolean) : [];
    const byKey = new Map();
    const byId = new Map();
    const byOccurrence = new Map();
    const bySentence = new Map();
    const duplicateSentences = new Map();
    const add = (index, key, entry) => {
      if (key === '' || key === null) return;
      const entries = index.get(key);
      if (entries) entries.push(entry);
      else index.set(key, [entry]);
    };
    const metadata = values.map((sentence, ordinal) => {
      const meta = { sentence, ordinal, start: sentenceStart(sentence), rows: sentenceRows(sentence), multiplicities: null };
      if (!bySentence.has(sentence)) bySentence.set(sentence, meta);
      else {
        const copies = duplicateSentences.get(sentence) || [bySentence.get(sentence)];
        copies.push(meta);
        duplicateSentences.set(sentence, copies);
      }
      for (const row of meta.rows) {
        const key = rowKey(row);
        const entry = { meta, row };
        add(byKey, key, entry);
        add(byId, rowIdentifier(row), entry);
        if (!key) add(byOccurrence, rowIndex(row), entry);
      }
      return meta;
    });
    const state = { valid: true, sentences, values, metadata, bySentence };
    const multiplicitiesFor = meta => {
      if (meta.multiplicities) return meta.multiplicities;
      const counts = new Map();
      for (const row of meta.rows) {
        const key = rowKey(row);
        if (!key) continue;
        let count = counts.get(key);
        if (!count) { count = { total: 0, routes: new Map() }; counts.set(key, count); }
        const route = rowFileIdentity(row);
        count.total += 1;
        count.routes.set(route, (count.routes.get(route) || 0) + 1);
      }
      meta.multiplicities = counts;
      return counts;
    };
    const lookup = {
      sentences,
      get valid() { return state.valid; },
      invalidate() { state.valid = false; },
      indexOf(sentence) {
        if (!state.valid) return (Array.isArray(sentences) ? sentences.filter(Boolean) : []).indexOf(sentence);
        return bySentence.get(sentence)?.ordinal ?? -1;
      },
      find(current) {
        if (!state.valid) return findSentenceCandidates(sentences, current);
        if (current === undefined || current === null) {
          return metadata.slice().sort((left, right) => left.start - right.start || left.ordinal - right.ordinal)
            .map(meta => meta.sentence);
        }
        let entries = [];
        if (typeof current === 'object') {
          const key = rowKey(current);
          const id = rowIdentifier(current);
          entries = key ? (byKey.get(key) || []) : (id ? (byId.get(id) || []) : (byOccurrence.get(rowIndex(current)) || []));
        } else {
          const wanted = text(current).trim();
          if (wanted) entries = [...(byKey.get(wanted) || []), ...(/^\d+$/.test(wanted) ? (byId.get(wanted) || []) : [])];
        }
        const related = new Set();
        const own = bySentence.get(current);
        if (own) {
          // The same sentence object may occur more than once in the input.
          for (const meta of duplicateSentences.get(current) || [own]) related.add(meta);
        }
        for (const { meta, row } of entries) {
          if (related.has(meta)) continue;
          const match = typeof current === 'object'
            ? sameRow(row, current, meta.rows, multiplicitiesFor(meta))
            : rowMatchesQuery(row, current, meta.rows);
          if (match) related.add(meta);
        }
        return [...related].sort((left, right) => left.start - right.start || left.ordinal - right.ordinal)
          .map(meta => meta.sentence);
      },
    };
    sentenceLookupStates.set(lookup, state);
    return lookup;
  }

  /** Return complete-sentence candidates in story/row proximity order. */
  function findSentenceCandidates(sentences, current, options = {}) {
    const lookup = options?.lookup;
    const indexed = lookup && sentenceLookupStates.get(lookup);
    if (indexed?.valid && indexed.sentences === sentences) return lookup.find(current);
    const values = Array.isArray(sentences) ? sentences.filter(Boolean) : [];
    const queryIndex = typeof current === 'object' ? rowIndex(current) : null;
    // Matching and sentenceStart both walk every row in a sentence.  The old
    // comparator recomputed them for every sort comparison (O(n log n) full
    // sentence scans), which became noticeable on large files.  Materialise
    // the two stable facts once per candidate; this keeps ordering identical
    // while making the sort O(n log n) over constant-time metadata.
    const metadata = values.map(sentence => ({
      sentence,
      match: sentenceMatchesQuery(sentence, current),
      start: sentenceStart(sentence),
    }));
    const related = metadata.filter(item => item.match);
    const pool = current === undefined || current === null ? metadata : related;
    return pool.slice().sort((left, right) => {
      const leftMatch = left.match ? 0 : 1;
      const rightMatch = right.match ? 0 : 1;
      if (leftMatch !== rightMatch) return leftMatch - rightMatch;
      if (related.length && left.start !== right.start) return left.start - right.start;
      if (queryIndex !== null) {
        const distance = Math.abs(left.start - queryIndex) - Math.abs(right.start - queryIndex);
        if (distance) return distance;
      }
      return left.start - right.start;
    }).map(item => item.sentence);
  }

  /** Return a candidate plus the preceding/following sentences. */
  function getSentenceContext(sentences, candidate, radius = 2, options = {}) {
    const indexed = options?.lookup && sentenceLookupStates.get(options.lookup);
    const useIndex = indexed?.valid && indexed.sentences === sentences;
    const values = useIndex ? indexed.values : (Array.isArray(sentences) ? sentences.filter(Boolean) : []);
    let index = useIndex ? (indexed.bySentence.get(candidate)?.ordinal ?? -1) : values.indexOf(candidate);
    if (index < 0) {
      index = values.findIndex(sentence => sentenceMatchesQuery(sentence, candidate));
    }
    if (index < 0) return { index: -1, total: values.length, before: [], current: null, after: [] };
    const count = Math.max(0, Number(radius) || 0);
    return {
      index,
      total: values.length,
      before: values.slice(Math.max(0, index - count), index),
      current: values[index],
      after: values.slice(index + 1, index + 1 + count),
    };
  }

  function slotHint(slot) {
    return sourceKey(slot?.token).replace(/^⟦|⟧$/g, '').split(':', 1)[0].toLowerCase().replace(/[^a-z0-9]+/g, '');
  }

  function keyHasHint(row, slot) {
    const hint = slotHint(slot);
    if (!hint) return false;
    const parts = rowKey(row).toLowerCase().split(/[^a-z0-9]+/).filter(Boolean);
    return parts.includes(hint);
  }

  /**
   * Infer ownership only inside the sentence's already-established member set.
   * Text describes the template topology here; it is never used to pull a
   * different ParaTranz row from allRows. Once ownership is known, key is the
   * stable join identity used to obtain API-enriched copies of those members.
   */
  function ownedRowsBySlot(sentence) {
    const context = sentence && sentence.context ? sentence.context : currentRowContext(sentence && sentence.row);
    const slots = Array.isArray(context.slots) ? context.slots : [];
    const criteria = slots.map(slot => ({
      token: sourceKey(slot.token), expression: sourceKey(slot.expression),
      variants: new Set(sourceVariants(slot.expression).map(sourceKey)),
    }));
    const members = sentenceRows(sentence);
    const owned = slots.map(() => []);
    const ambiguous = new Map();
    members.forEach(row => {
      if (row === sentence?.row && (context.isBodyTemplate || isTemplateRow(row))) return;
      const original = sourceKey(rowOriginal(row));
      let rowSlots;
      const eligible = [];
      criteria.forEach(({ token, expression, variants }, index) => {
        if (original === token || (row !== sentence?.row && variants.has(original))) {
          eligible.push(index);
        } else if (row !== sentence?.row) {
          rowSlots ??= (row.__ptContext || currentRowContext(row)).slots;
          if (rowSlots.some(item => item.token === slots[index].token || sourceKey(item.expression) === expression)) eligible.push(index);
        }
      });
      if (!eligible.length) return;
      if (eligible.length === 1) {
        owned[eligible[0]].push(row);
        return;
      }
      const hinted = eligible.filter(index => keyHasHint(row, slots[index]));
      if (hinted.length === 1) {
        owned[hinted[0]].push(row);
        return;
      }
      const signature = `${original}\u0000${eligible.join(',')}`;
      if (!ambiguous.has(signature)) ambiguous.set(signature, { eligible, rows: [] });
      ambiguous.get(signature).rows.push(row);
    });
    // Equal wording and row order are not an occurrence identity. Keep the
    // group visible as ambiguous to callers, but do not attach it to slots.
    return { slots, owned, criteria, ambiguous: [...ambiguous.values()] };
  }

  /**
   * Index external enrichment once for this mapping call. Keys only narrow the
   * candidate set: sameRow still checks routes, occurrence/id, source contracts
   * and duplicate-key ambiguity. Nothing survives a mutable allRows update.
   */
  function createSlotRowEnricher(allRows) {
    const external = Array.isArray(allRows) ? allRows : [];
    const byKey = new Map();
    const byId = new Map();
    const byOccurrence = new Map();
    const multiplicities = new Map();
    const add = (index, key, row) => {
      if (key === '' || key === null) return;
      const rows = index.get(key);
      if (rows) rows.push(row);
      else index.set(key, [row]);
    };
    for (const row of external) {
      const key = rowKey(row);
      if (key) add(byKey, key, row);
      else {
        const id = rowIdentifier(row);
        if (id) add(byId, id, row);
        else add(byOccurrence, rowIndex(row), row);
      }
    }
    return member => {
      const key = rowKey(member);
      const id = key ? '' : rowIdentifier(member);
      const candidates = key ? (byKey.get(key) || [])
        : id ? (byId.get(id) || []) : (byOccurrence.get(rowIndex(member)) || []);
      if (key && !multiplicities.has(key)) {
        const counts = { total: candidates.length, routes: new Map() };
        for (const row of candidates) {
          const route = rowFileIdentity(row);
          counts.routes.set(route, (counts.routes.get(route) || 0) + 1);
        }
        multiplicities.set(key, counts);
      }
      const enriched = candidates.filter(row => sameRow(row, member, external, multiplicities));
      return enriched.length ? enriched : [member];
    };
  }

  function slotRows(sentence, slot, allRows, ownership = ownedRowsBySlot(sentence), enrich = createSlotRowEnricher(allRows)) {
    const slotIndex = ownership.slots.indexOf(slot);
    const ownedMembers = slotIndex >= 0 ? ownership.owned[slotIndex] : [];
    const rows = [];
    const seen = new Set();
    ownedMembers.forEach(member => {
      const values = enrich(member);
      values.forEach(row => {
        const identity = rowIdentityKey(row);
        if (seen.has(identity)) return;
        seen.add(identity);
        rows.push(row);
      });
    });
    const sentenceIndex = sentenceStart(sentence);
    const { variants, token } = ownership.criteria[slotIndex];
    return rows.sort((left, right) => {
      const leftOriginal = sourceKey(rowOriginal(left));
      const rightOriginal = sourceKey(rowOriginal(right));
      const leftRank = leftOriginal === token ? 0 : variants.has(leftOriginal) ? 1 : 2;
      const rightRank = rightOriginal === token ? 0 : variants.has(rightOriginal) ? 1 : 2;
      if (leftRank !== rightRank) return leftRank - rightRank;
      const leftIndex = rowIndex(left) ?? Number.MAX_SAFE_INTEGER;
      const rightIndex = rowIndex(right) ?? Number.MAX_SAFE_INTEGER;
      const leftDistance = sentenceIndex === Number.MAX_SAFE_INTEGER || leftIndex === Number.MAX_SAFE_INTEGER
        ? Number.MAX_SAFE_INTEGER : Math.abs(leftIndex - sentenceIndex);
      const rightDistance = sentenceIndex === Number.MAX_SAFE_INTEGER || rightIndex === Number.MAX_SAFE_INTEGER
        ? Number.MAX_SAFE_INTEGER : Math.abs(rightIndex - sentenceIndex);
      if (leftDistance !== rightDistance) return leftDistance - rightDistance;
      return leftIndex - rightIndex;
    });
  }

  function uniqueSlotRows(rows) {
    const seen = new Set();
    return rows.filter(row => {
      const identity = rowIdentityKey(row);
      if (seen.has(identity)) return false;
      seen.add(identity);
      return true;
    });
  }

  /** Map every body slot to the concrete ParaTranz rows that can fill it. */
  function mapSentenceSlots(sentence, allRows = []) {
    const context = sentence && sentence.context ? sentence.context : currentRowContext(sentence && sentence.row);
    const slots = Array.isArray(context.slots) ? context.slots : [];
    // Ownership inference walks all sentence members and performs ambiguity
    // resolution. Compute it once for the sentence instead of once per slot.
    let ownership;
    const explicitBindings = Array.isArray(sentence?.slotBindings) ? sentence.slotBindings : [];
    const bindingsByIndex = new Map();
    for (const binding of explicitBindings) {
      const key = compositeKey(binding.sourceIndex, binding.token);
      if (!bindingsByIndex.has(key)) bindingsByIndex.set(key, binding);
    }
    let enricher = null;
    const enrich = member => {
      if (!enricher) enricher = createSlotRowEnricher(allRows);
      return enricher(member);
    };
    const mapped = slots.map((slot, sourceIndex) => {
      const binding = bindingsByIndex.get(compositeKey(sourceIndex, slot.token));
      const candidates = binding ? uniqueSlotRows(binding.rows.flatMap(enrich))
        : slotRows(sentence, slot, allRows, ownership ??= ownedRowsBySlot(sentence), enrich);
      return {
        token: slot.token,
        expression: slot.expression,
        sourceExpression: binding?.sourceExpression || slot.expression,
        targetExpression: binding?.targetExpression || '',
        sourceIndex,
        row: candidates[0] || null,
        candidates,
      };
    });
    const byToken = Object.create(null);
    const leaves = [];
    mapped.forEach(item => {
      byToken[item.token] = item;
      item.candidates.forEach(row => leaves.push({ token: item.token, expression: item.expression, row }));
    });
    return { slots: mapped, byToken, leaves };
  }

  function flowEntryValue(entry) {
    if (!entry || typeof entry !== 'object') return '';
    const leaf = entry.english || entry.chinese || entry.node || entry;
    return text(leaf.value ?? entry.value ?? entry.raw ?? '').trim();
  }

  function flowEntryType(entry) {
    if (!entry || typeof entry !== 'object') return '';
    return text((entry.english || entry.chinese || entry.node || entry).type || entry.type).trim().toLowerCase();
  }

  function flowEntryToken(entry) {
    const leaf = entry && typeof entry === 'object' ? (entry.english || entry.chinese || entry.node || entry) : null;
    const templateToken = text(leaf?.templateToken ?? entry?.templateToken).trim();
    if (templateToken) return templateToken.startsWith('⟦') ? templateToken : `⟦${templateToken}⟧`;
    const type = flowEntryType(entry);
    const value = flowEntryValue(entry);
    if (type !== 'token' && !TOKEN_EXACT_RE.test(value)) return '';
    return value.startsWith('⟦') ? value : `⟦${value}⟧`;
  }

  /**
   * Resolve a flow node back to the actual ParaTranz rows behind a sentence.
   * Token nodes prefer their slot rows; fixed nodes fall back to the sentence
   * template row instead of becoming unclickable fragments.
   */
  function rowsForFlowEntry(sentence, entry, allRows = []) {
    if (!sentence || !entry) return [];
    const unique = [];
    const seen = new Set();
    const add = row => {
      if (!row) return;
      const identity = rowIdentityKey(row);
      if (seen.has(identity)) return;
      seen.add(identity);
      unique.push(row);
    };
    const token = flowEntryToken(entry);
    if (token) {
      const mapped = mapSentenceSlots(sentence, allRows).byToken[token];
      const sourceValue = sourceKey(entry.english?.value ?? '');
      const translatedValue = sourceKey(entry.chinese?.value ?? '');
      const candidates = mapped?.candidates || [];
      candidates.filter(row => (
        (sourceValue && sourceKey(rowOriginal(row)) === sourceValue)
        || (translatedValue && sourceKey(rowTranslation(row)) === translatedValue)
      )).forEach(add);
      candidates.forEach(add);
      if (mapped?.row) add(mapped.row);
    } else {
      // A fixed flow fragment belongs to the complete sentence currently
      // shown. Never search another row by equal original/source text.
      add(sentence.row);
    }
    if (!unique.length) add(sentence.row || sentenceRows(sentence)[0]);
    return unique;
  }

  function rowCandidatesForSentence(sentence, allRows = []) {
    const rows = sentenceRows(sentence);
    if (rows.length) return rows;
    return Array.isArray(allRows) ? allRows.filter(row => sentenceMatchesQuery(sentence, row)) : [];
  }

  const flowSlotCache = new WeakMap();
  const noFlowRows = [];

  function flowSlotState(sentence, allRows) {
    let byRows = flowSlotCache.get(sentence);
    if (!byRows) flowSlotCache.set(sentence, byRows = new WeakMap());
    const members = sentenceRows(sentence);
    let state = byRows.get(allRows);
    if (state && state.version === sentence.version && state.memberRows === members && state.memberCount === members.length
      && state.rowCount === allRows.length) return state;
    const multiplicities = new Map();
    for (const member of members) {
      const key = rowKey(member);
      if (!key) continue;
      const route = rowFileIdentity(member);
      let counts = multiplicities.get(key);
      if (!counts) multiplicities.set(key, counts = { total: 0, routes: new Map() });
      counts.total++;
      counts.routes.set(route, (counts.routes.get(route) || 0) + 1);
    }
    state = { version: sentence.version, memberRows: members, memberCount: members.length, rowCount: allRows.length,
      members: new Set(members), multiplicities, slotMap: null };
    byRows.set(allRows, state);
    return state;
  }

  function flowSide(entry, language) {
    if (!entry) return null;
    const preferred = language === 'chinese' || language === 'zh' ? entry.chinese : entry.english;
    return preferred || entry.english || entry.chinese || null;
  }

  /**
   * Map the current ParaTranz row to stable flow paths. Row identity is
   * resolved before source text is inspected, so equal English fragments in
   * another row can never become active by accident.
   */
  function flowTargetForRow(sentence, current, model, allRows = noFlowRows, language = 'english') {
    if (!sentence || !current || !model) return null;
    const members = sentenceRows(sentence);
    const flowRows = Array.isArray(allRows) ? allRows : noFlowRows;
    const state = flowSlotState(sentence, flowRows);
    const matches = (left, right) => sameRow(left, right, members, state.multiplicities);
    const row = state.members.has(current) ? current : members.find(member => matches(member, current));
    if (!row) return null;
    const selectedLanguage = language === 'chinese' || language === 'zh' ? 'chinese' : 'english';
    const languages = model.mode === 'bilingual'
      ? ['english', 'chinese']
      : [model.mode === 'chinese' ? 'chinese' : (model.mode === 'english' ? 'english' : selectedLanguage)];
    const leavesFor = targetLanguage => Array.isArray(model.languageLeaves?.[targetLanguage])
      ? model.languageLeaves[targetLanguage] : [];
    const allVisiblePaths = () => languages.flatMap(targetLanguage => [
      `${targetLanguage}:root`,
      ...leavesFor(targetLanguage).map(leaf => `${targetLanguage}:${leaf.path}`),
    ]);
    const ownerVisiblePaths = owner => languages.flatMap(targetLanguage => leavesFor(targetLanguage)
      .filter(leaf => Array.isArray(leaf?.node?.templateOwners)
        && leaf.node.templateOwners.some(item => matches(item?.row || item, owner)))
      .map(leaf => `${targetLanguage}:${leaf.path}`));
    const languagePaths = (predicate) => languages.flatMap(targetLanguage => leavesFor(targetLanguage)
      .filter(side => predicate(side, targetLanguage))
      .map(side => `${targetLanguage}:${side.path}`));
    // The row delivered by the live editor may be a fresh API/DOM object,
    // while `sentence` and `model` still contain the previous cached copy.
    // Keep identity resolution on the canonical member row but read the
    // selected translation from the exact overlay object itself.
    const currentTranslation = rowTranslation(current);
    // `current` is frequently a fresh DOM/API overlay.  Its original/source
    // field can be stale (or absent) while the canonical member row has the
    // identity-bearing original that established the flow node.  Use the
    // canonical row for source matching; only the translation is intentionally
    // read from the live overlay so the highlight reflects an in-editor edit.
    const currentOriginal = sourceKey(rowOriginal(row || current));
    const leafOwnedByRow = (leaf, candidate) => Array.isArray(leaf?.node?.templateRows)
      && leaf.node.templateRows.some(item => matches(item, candidate));
    const ownedLeaves = (targetLanguage, tokenName, value) => leavesFor(targetLanguage).filter(item => (
      item.type === 'text'
      && (!tokenName || sourceKey(item.templateToken).replace(/^⟦|⟧$/g, '') === tokenName)
      && (value === undefined || sourceKey(item.value) === value)
    ));
    if (matches(sentence.row || members[0], row)) {
      // Selecting the owning complete sentence represents the whole visible
      // graph: fixed text, every slot/leaf occurrence, and both language
      // labels. Structural choice nodes are not rendered as selectable DOM
      // nodes, so only roots plus concrete leaves are returned.
      return { kind: 'template', paths: allVisiblePaths(), row };
    }

    // A nested body row is rendered inside its parent's expanded slot. The
    // flow model carries an identity-only owner marker on exactly that
    // expanded subtree; use it to glow the child members without lighting the
    // parent's prefix/suffix or an equal-text sibling elsewhere.
    const childBody = isTemplateRow(row) && members.find(candidate => matches(candidate, row)
      && candidate !== sentence.row
      && isTemplateRow(candidate));
    if (childBody) {
      const paths = ownerVisiblePaths(childBody);
      // If structural matching is ambiguous or unavailable, fail closed: a
      // child row must never fall back to the parent root and light unrelated
      // content. The UI simply shows no child glow until an identity-safe
      // mapping is available.
      return { kind: 'template', paths, row };
    }

    const slotMap = state.slotMap ??= mapSentenceSlots(sentence, flowRows);
    const ownedSlots = slotMap.slots.filter(slot => slot.candidates.some(candidate => matches(candidate, row)));
    const original = currentOriginal;
    const tokenSlot = ownedSlots.find(slot => sourceKey(slot.token) === original);
    if (tokenSlot) {
      const tokenName = sourceKey(tokenSlot.token).replace(/^⟦|⟧$/g, '');
      const paths = languagePaths(side => sourceKey(side.templateToken).replace(/^⟦|⟧$/g, '') === tokenName);
      return { kind: 'slot', token: tokenSlot.token, paths, row };
    }

    const ownedCandidates = uniqueSlotRows(ownedSlots.flatMap(slot => slot.candidates))
      .filter(candidate => sourceKey(rowOriginal(candidate)) === currentOriginal);
    const occurrence = Math.max(0, ownedCandidates.findIndex(candidate => matches(candidate, row)));
    const ownedSlot = ownedSlots[Math.min(occurrence, Math.max(0, ownedSlots.length - 1))] || ownedSlots[0];
    const tokenName = sourceKey(ownedSlot?.token).replace(/^⟦|⟧$/g, '');
    const englishOwned = ownedLeaves('english', tokenName, currentOriginal);
    const sourceLeaf = englishOwned[occurrence] || englishOwned[0];
    const paths = languages.flatMap(targetLanguage => {
      const expectedValue = targetLanguage === 'chinese'
        ? (currentTranslation === '' ? currentOriginal : currentTranslation)
        : currentOriginal;
      // Prefer the identity annotation produced while applying the exact
      // overlay.  This handles punctuation and duplicate English leaves
      // without searching the complete model by source text.
      const selectedOwned = ownedLeaves(targetLanguage, tokenName)
        .filter(item => leafOwnedByRow(item, current) || leafOwnedByRow(item, row));
      const expectedLeaves = selectedOwned.length ? EMPTY_ROWS : ownedLeaves(targetLanguage, tokenName, expectedValue);
      const sourceLeaves = expectedLeaves.length || selectedOwned.length || expectedValue === currentOriginal
        ? EMPTY_ROWS : ownedLeaves(targetLanguage, tokenName, currentOriginal);
      const selectedMatch = selectedOwned[0]
        || expectedLeaves[occurrence] || expectedLeaves[0]
        // The live editor may contain a newer translation than the cached
        // Chinese template.  Keep the exact slot/occurrence visible by its
        // source value instead of dropping the Chinese highlight merely
        // because the refreshed value is not present in the stale model.
        || sourceLeaves[occurrence] || sourceLeaves[0]
        || (targetLanguage === 'english' ? sourceLeaf : null);
      const leafPath = selectedMatch?.path;
      return leafPath ? [`${targetLanguage}:${leafPath}`] : [];
    });
    if (paths.length) {
      return { kind: ownedSlots.length ? 'leaf' : 'fixed', token: ownedSlot?.token || '', paths, row };
    }

    // A fixed row without its own leaf belongs to the template/root. This is
    // deliberately not fuzzy-matched against another equal source fragment.
    return { kind: 'fixed', paths: languages.map(targetLanguage => `${targetLanguage}:root`), row };
  }

  /** Text for the two complete-sentence fields above the flow preview. */
  function completeSentenceView(sentence) {
    const template = sentence && sentence.kind === 'template';
    if (template && !sentence.__body && sentence.slotBindings?.some(binding => opaqueCall.test(binding.sourceExpression || ''))) {
      const source = renderOpaqueTemplate(sentence, false);
      const target = renderOpaqueTemplate(sentence, true);
      if (source && target) return { english: serializeBraceExpr(source), chinese: serializeBraceExpr(target) };
    }
    const english = text(field(sentence, template ? ['englishComplete'] : ['englishComplete', 'source', 'fullSentence', 'full'], ''));
    return {
      english: sentence?.__body && sentence.fallbackStatus === 'source-template'
        ? withoutEmptyBranchMarkers(english) : english,
      // Keep the token-bearing template for flow topology. The readable
      // Chinese sentence is the later template-plus-leaves merge result.
      chinese: text(field(sentence, template ? ['chineseComplete'] : ['chineseComplete', 'translation', 'translated'], '')),
    };
  }

  return {
    currentRowContext,
    parseRowContext,
    TOKEN_PATTERN, TOKEN_RE, TOKEN_ONE_RE, SLOT_PREFIX_RE, SLOT_LINE_RE,
    choiceBounds, alternativeRanges, splitAlternatives,
    hasCjkOutsideTokens,
    safeSourceExpression,
    effectiveStage, normalizeTargetText, rowUsesTranslation, approvedEmpty,
    templateAddress, addressContains, compactOwnerContains, compactOwnerReference,
    TEMPLATE_SUFFIX_RE, isTemplateRow,
    buildFastIndex,
    patchRowTranslation,
    rebuildFile,
    rebuildFileAsync,
    rebuildCurrent,
    tokenList,
    createSentenceLookup,
    findSentenceCandidates,
    getSentenceContext,
    mapSentenceSlots,
    rowsForFlowEntry,
    rowCandidatesForSentence,
    flowTargetForRow,
    completeSentenceView,
    rowIdentityKey,
    sameRow,
  };
});

/* ---- 40-flow.js ---- */
// sorcery-paratranz-review:module=40-flow

(function installFlow(host) {
  'use strict';
  const { TOKEN_RE, SLOT_LINE_RE, hasCjkOutsideTokens, safeSourceExpression, effectiveStage, approvedEmpty,
    rowUsesTranslation, normalizeTargetText } =
    host.SorceryParaTranz?.sentences || require('./30-sentences.js');
  const { parseBraceExpr: parse, serializeBraceExpr: serialize, rowIdentity, sameRow, compositeKey } =
    host.SorceryParaTranz?.core || require('./15-core.js');
  let markerSerial = 0;
  const LANGUAGE_MODE_KEY = 'sorcery-paratranz-flow-bilingual';
  const privateGet = typeof GM_getValue !== 'undefined' ? GM_getValue : null;
  const privateSet = typeof GM_setValue !== 'undefined' ? GM_setValue : null;
  function loadLanguageMode() {
    try { return privateGet?.(LANGUAGE_MODE_KEY, false) === true ? 'bilingual' : 'chinese'; }
    catch (_) { return 'chinese'; }
  }
  function saveLanguageMode(mode) {
    try { privateSet?.(LANGUAGE_MODE_KEY, mode === 'bilingual'); } catch (_) { /* private storage is optional */ }
  }
  const viewStateByContainer = new WeakMap();
  const externalScrollCleanupByContainer = new WeakMap();
  const TEMPLATE_COLORS = [
    '#d97757', '#6a9bcc', '#788c5d', '#b08ac4', '#c49a5a',
    '#5f9f91', '#c77784', '#8b8fc7', '#a37c65', '#6f9f70',
  ];

  /**
   * Parse the small sentence language used by the Sorcery translation files.
   *
   *   {one|two}       a choice
   *   {{one|two}}     a sentence/branch choice (kept separate for UI styling)
   *   ⟦name⟧          a runtime token
   *
   * Ordinary text is deliberately retained verbatim and marked `fixed`; this
   * means a preview can show punctuation and whitespace instead of making a
   * skeleton out of untranslated records.
   */
  function asAst(value) {
    return typeof value === 'string' ? parse(value) : value;
  }

  // The selected ParaTranz row can be newer than the sentence snapshot that
  // was used to build the panel.  Keep that row as a small, exact overlay;
  // never use its English text as a project-wide lookup key.  Split upload
  // parts are transport names, so they compare by their logical route here.
  function overlayText(value) {
    return String(value ?? '').replace(/\r\n?/g, '\n').trim();
  }

  function overlayOriginal(row) {
    return overlayText(rowIdentity(row).original);
  }

  function rowTargetValue(row) {
    return rowUsesTranslation(row) ? overlayText(normalizeTargetText(row)) : overlayOriginal(row);
  }

  function exactOverlayRow(left, right, universe = null) {
    return sameRow(left, right, { universe, requireSource: true });
  }

  function currentRowOverlay(options = {}) {
    const value = options.currentRowOverlay || options.currentRow || options.activeRow || options.rowOverlay;
    return value && typeof value === 'object' ? value : null;
  }

  function textNodeRecords(ast) {
    const result = [];
    const visit = (node, path) => {
      if (!node || typeof node !== 'object') return;
      if (node.type === 'text' && !node.opaqueReference) {
        result.push({ node, path, value: overlayText(node.value) });
        return;
      }
      const children = node.type === 'sequence' ? node.children : (node.type === 'choice' || node.type === 'branch' ? node.options : []);
      (children || []).forEach((child, index) => visit(child, `${path}/${node.type === 'sequence' ? child.type : 'option'}:${index}`));
    };
    visit(ast, 'root');
    return result;
  }

  function nodeAtPath(ast, wantedPath) {
    let found = null;
    const visit = (node, path) => {
      if (!node || found) return;
      if (path === wantedPath) { found = node; return; }
      const children = node.type === 'sequence' ? node.children : (node.type === 'choice' || node.type === 'branch' ? node.options : []);
      (children || []).forEach((child, index) => visit(child, `${path}/${node.type === 'sequence' ? child.type : 'option'}:${index}`));
    };
    visit(ast, 'root');
    return found;
  }

  // Update one target-expression leaf by the source AST path owned by the
  // exact row.  This preserves all fixed text and choice topology while
  // allowing a freshly selected punctuation/leaf translation to appear in a
  // graph built from an older cached sentence.
  function overlayBindingTarget(binding, overlay, universe = null) {
    const identityRows = Array.isArray(binding?.__overlayRows) ? binding.__overlayRows : binding?.rows;
    if (!overlay || !Array.isArray(identityRows) || !identityRows.some(row => exactOverlayRow(row, overlay, universe || identityRows))) {
      return binding?.targetExpression ?? '';
    }
    const sourceExpression = String(binding.sourceExpression ?? binding.expression ?? '');
    const targetExpression = String(binding.targetExpression ?? '');
    if (!sourceExpression || !targetExpression) return targetExpression;
    let sourceAst;
    let targetAst;
    try {
      sourceAst = parse(sourceExpression);
      targetAst = parse(targetExpression);
    } catch (_) {
      return targetExpression;
    }
    const sourceRecords = textNodeRecords(sourceAst);
    const targetRecords = textNodeRecords(targetAst);
    const selectedRow = identityRows.find(row => exactOverlayRow(row, overlay, universe || identityRows));
    if (!selectedRow) return targetExpression;
    const original = overlayOriginal(selectedRow);
    if (!original) return targetExpression;

    // A translated template is allowed to reorder alternatives.  Its AST path
    // therefore is not the identity of a leaf: `{same|other}` may become
    // `{另一个|相同}`.  Establish the selected occurrence on the source side
    // only to verify that the row is represented, then bind the target leaf by
    // the exact row's old target value.  If equal target values make that
    // correspondence ambiguous, leave the cached expression untouched rather
    // than painting a sibling leaf.
    const sourceMatches = sourceRecords.filter(record => record.value === original);
    const sourceRows = identityRows.filter(row => overlayOriginal(row) === original);
    const sourceOccurrence = sourceRows.indexOf(selectedRow);
    if (!sourceMatches.length || sourceOccurrence < 0 || sourceOccurrence >= sourceMatches.length) return targetExpression;
    const oldTarget = rowTargetValue(selectedRow);
    const targetMatches = targetRecords.filter(record => record.value === oldTarget);
    let targetRecord = null;
    if (targetMatches.length === 1) {
      targetRecord = targetMatches[0];
    } else if (targetMatches.length > 1) {
      const targetRows = sourceRows.filter(row => rowTargetValue(row) === oldTarget);
      const targetOccurrence = targetRows.indexOf(selectedRow);
      if (targetRows.length === targetMatches.length && targetOccurrence >= 0) {
        targetRecord = targetMatches[targetOccurrence];
      }
    }
    if (!targetRecord || targetRecord.node.type !== 'text') return targetExpression;
    targetRecord.node.value = rowTargetValue({ ...selectedRow, ...overlay });
    return serialize(targetAst);
  }

  function nodePath(parent, node, index) {
    return `${parent}/${node.type}:${index}`;
  }

  function collectLeaves(ast) {
    const leaves = [];
    function visit(node, path) {
      if (!node) return;
      if (node.type === 'text' || node.type === 'token') {
        leaves.push({
          path,
          type: node.type,
          value: String(node.value ?? ''),
          templateToken: String(node.templateToken ?? ''),
          templateIndex: Number.isInteger(node.templateIndex) ? node.templateIndex : null,
          templateColor: String(node.templateColor ?? ''),
          templateRows: Array.isArray(node.templateRows) ? node.templateRows : [],
          node,
        });
        return;
      }
      if (node.type === 'sequence') {
        (node.children || []).forEach((child, index) => visit(child, nodePath(path, child, index)));
        return;
      }
      if (node.type === 'choice' || node.type === 'branch') {
        (node.options || []).forEach((option, index) => {
          visit(option, `${path}/option:${index}`);
        });
      }
    }
    visit(ast, 'root');
    return leaves;
  }

  function escape(value) {
    return String(value ?? '').replace(/[&<>"']/g, (character) => ({
      '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
    }[character]));
  }

  function labelsFor(english, chinese, mode) {
    const display = (leaf) => {
      const value = leaf ? String(leaf.value ?? '') : '';
      return leaf?.type === 'token' && value ? `⟦${value}⟧` : value;
    };
    const e = display(english);
    const c = display(chinese);
    if (mode === 'english' || mode === 'source') return e || '[空]';
    if (mode === 'chinese' || mode === 'translation') return c || '[缺失]';
    if (e && c) return `${e}\n${c}`;
    return e || c || '[空]';
  }

  function synchronizedLeaves(source, target) {
    // Paths are language-local layout coordinates.  Once a translator moves a
    // slot or an alternative, equal paths point at different leaves.  The
    // template expansion marks both trees with the same exact row object (or
    // its stable API identity); use that binding identity and never a
    // cross-language path/index fallback.
    const objectIds = new WeakMap();
    const rowKeys = new WeakMap();
    let nextObjectId = 1;
    const computeRowKey = row => {
      if (!row || typeof row !== 'object') return '';
      const { route: file, id: identifier, index: occurrence, key, original } = rowIdentity(row);
      // A key/source pair without an occurrence locator is not enough for an
      // exact binding: repeated ParaTranz rows can legitimately share both.
      // The source/target trees share the same row object, so object identity
      // is the lossless fallback; stable API id/occurrence locators work across
      // independently cloned row objects.
      if (identifier) return compositeKey('id', file, identifier);
      if (occurrence !== null) {
        return compositeKey('occurrence', file, key, overlayText(original), occurrence);
      }
      if (!objectIds.has(row)) objectIds.set(row, nextObjectId++);
      return `object:${objectIds.get(row)}`;
    };
    const rowKey = row => {
      if (!row || typeof row !== 'object') return '';
      if (!rowKeys.has(row)) rowKeys.set(row, computeRowKey(row));
      return rowKeys.get(row);
    };
    const leafKey = leaf => {
      const rows = Array.isArray(leaf?.node?.templateRows) ? leaf.node.templateRows : [];
      if (rows.length) return `rows:${rows.map(rowKey).join('\u0001')}`;
      if (leaf?.type === 'token') return `token:${String(leaf.value ?? '')}`;
      return '';
    };
    const targetByKey = new Map();
    for (const leaf of target) {
      const key = leafKey(leaf);
      if (!key) continue;
      if (!targetByKey.has(key)) targetByKey.set(key, []);
      targetByKey.get(key).push(leaf);
    }
    const claimed = new Set();
    return source.map((leaf, index) => ({
      english: leaf,
      chinese: (() => {
        const key = leafKey(leaf);
        if (!key) return null;
        const candidates = targetByKey.get(key) || [];
        const match = candidates.find(item => !claimed.has(item));
        if (match) claimed.add(match);
        return match || null;
      })(),
    })).concat(source.length ? [] : target.map((leaf) => ({ english: null, chinese: leaf })));
  }

  function templateTopology(options, ancestors = new Set(), topologyCache = new Map()) {
    if (options?.row && ancestors.has(options.row)) return null;
    const nestedAncestors = new Set(ancestors);
    if (options?.row) nestedAncestors.add(options.row);
    const context = options?.context;
    const overlay = currentRowOverlay(options);
    const suppliedBindings = Array.isArray(options?.slotBindings) ? options.slotBindings : [];
    const legacySlots = Array.isArray(context?.slots) ? context.slots : [];
    const rawBindings = suppliedBindings.length ? suppliedBindings : legacySlots.map((slot, sourceIndex) => ({
      token: slot.token,
      sourceIndex,
      sourceExpression: slot.expression,
      targetExpression: slot.expression,
      rows: [],
    }));
    // A source binding is metadata, not a translation field.  Reject a
    // copied Chinese expression before it can be parsed into the English
    // topology; targetExpression remains untouched because Chinese there is
    // the intended translated value.
    const baseBindings = rawBindings.filter(binding => {
      const source = binding?.sourceExpression ?? binding?.expression ?? '';
      return !hasCjkOutsideTokens(source);
    });
    const bindings = baseBindings.map(binding => {
      const originalRows = Array.isArray(binding.rows) ? binding.rows : [];
      return {
        ...binding,
        // Keep an unmodified identity view for overlay replacement.  The
        // display view below intentionally carries the live translation so
        // markTemplate can annotate the refreshed target leaf; using that
        // clone to discover the old target value would lose the binding.
        __overlayRows: originalRows,
        rows: overlay ? originalRows.map(row => (
          exactOverlayRow(row, overlay, options.rows) ? { ...row, ...overlay } : row
        )) : originalRows,
      };
    });
    if (!bindings.length) return null;
    const canonicalToken = value => {
      const token = String(value || '').trim();
      if (!token) return '';
      return token.startsWith('⟦') ? token : `⟦${token.replace(/^⟦|⟧$/g, '')}⟧`;
    };
    const tokens = bindings.map(binding => canonicalToken(binding.token)).filter(Boolean);
    const duplicateBindings = [...new Set(tokens.filter((token, index) => tokens.indexOf(token) !== index))];
    if (duplicateBindings.length) {
      return {
        invalid: {
          code: 'duplicate-slot-binding',
          message: 'duplicate full slot token bindings are not occurrence-safe',
          tokens: duplicateBindings,
        },
      };
    }
    const validTemplate = (value, allowOmitted = false) => {
      if (value == null) return false;
      const text = String(value);
      const found = text.match(TOKEN_RE) || [];
      return (allowOmitted || found.length === tokens.length) && new Set(found).size === found.length
        && found.every(token => tokens.includes(token));
    };
    const templateDuplicates = value => {
      const found = String(value || '').match(TOKEN_RE) || [];
      return [...new Set(found.filter((token, index) => found.indexOf(token) !== index))];
    };
    const sourceCandidates = [...new Set([
      context?.sourceExpression,
      options.sourceTemplate,
      options.row?.original,
      options.originalTemplate,
      options.original,
    ])].map(candidate => safeSourceExpression(candidate)).filter(Boolean);
    const rootOverlay = overlay && exactOverlayRow(options.row, overlay, options.rows) ? overlay : null;
    const targetRow = rootOverlay ? { ...options.row, ...rootOverlay } : options.row;
    const approved = effectiveStage(targetRow) > 0;
    const sourceTemplate = sourceCandidates.find(value => validTemplate(value));
    const targetCandidates = [...new Set([
      rootOverlay && (rowUsesTranslation(targetRow) ? normalizeTargetText(targetRow) : sourceTemplate),
      options.displayTemplate,
      options.targetTemplate,
      options.templateTranslation,
      options.slotTemplate,
    ])].filter(Boolean);
    if (approvedEmpty(targetRow)) targetCandidates.unshift('');
    const duplicateTemplateTokens = [...sourceCandidates, ...targetCandidates]
      .flatMap(templateDuplicates)
      .filter((token, index, values) => values.indexOf(token) === index);
    if (duplicateTemplateTokens.length) {
      return {
        invalid: {
          code: 'duplicate-template-token',
          message: 'duplicate full template token occurrences are not occurrence-safe',
          tokens: duplicateTemplateTokens,
        },
      };
    }
    const targetTemplate = targetCandidates.find(value => validTemplate(value, approved));
    const translatedTemplate = String(targetTemplate ?? sourceTemplate ?? '');
    if (!sourceTemplate) return null;
    const slotMap = new Map();
    const literalValue = value => String(value ?? '').replace(/^(?:\s*<br\s*\/?>)+|(?:<br\s*\/?>\s*)+$/gi, '').trim();
    bindings.forEach((binding, bindingIndex) => {
      const token = canonicalToken(binding.token);
      if (!token || slotMap.has(token)) return;
      const sourceIndex = Number.isInteger(binding.sourceIndex) ? binding.sourceIndex : bindingIndex;
      const sourceExpression = String(binding.sourceExpression ?? binding.expression ?? '');
      const targetExpression = Object.prototype.hasOwnProperty.call(binding, 'targetExpression')
        ? String(binding.targetExpression ?? '') : sourceExpression;
      slotMap.set(token, {
        token,
        sourceExpression,
        targetExpression: overlay
          ? overlayBindingTarget({ ...binding, sourceExpression, targetExpression }, overlay, options.rows) : targetExpression,
        sourceIndex,
        name: token.replace(/^⟦|⟧$/g, ''),
        rows: Array.isArray(binding.rows) ? binding.rows : [],
        literalRows: new Map(),
        childBodies: Array.isArray(binding.childBodies) ? binding.childBodies : [],
        childBodyPaths: binding.childBodyPaths,
        childTargetBodyPaths: binding.childTargetBodyPaths,
        childBindings: binding.childBindings,
      });
    });

    function rowText(row, keys) {
      for (const key of keys) if (row?.[key] != null) return String(row[key]);
      return '';
    }

    function markTemplate(node, metadata, expressionField, rowCursors = new Map()) {
      if (!node || typeof node !== 'object') return node;
      // A nested template has already attached its physical leaf identity.
      // The parent supplies color/token styling, not a replacement identity.
      let templateRows = Array.isArray(node.templateRows) ? node.templateRows : [];
      if (node.type === 'text' && !templateRows.length && metadata.rows.length) {
        // Conditional line breaks belong to the branch, not the API literal.
        // Keep them in the graph text while matching the already-bound row.
        const value = literalValue(node.value);
        let rowsByValue = metadata.literalRows.get(expressionField);
        if (!rowsByValue) {
          metadata.literalRows.set(expressionField, rowsByValue = new Map());
          for (const row of metadata.rows) {
            const wording = expressionField === 'targetExpression' ? rowTargetValue(row) : rowText(row, ['original', 'source']);
            const key = literalValue(wording);
            if (!rowsByValue.has(key)) rowsByValue.set(key, []);
            rowsByValue.get(key).push(row);
          }
        }
        const candidates = rowsByValue.get(value);
        const cursor = rowCursors.get(value) || 0;
        if (candidates?.[cursor]) templateRows = [candidates[cursor]];
        rowCursors.set(value, cursor + 1);
      }
      const marked = {
        ...node,
        templateToken: metadata.name,
        templateIndex: metadata.sourceIndex,
        templateColor: templateColor(metadata.sourceIndex),
        templateRows,
      };
      if (node.type === 'sequence') marked.children = (node.children || []).map(child => markTemplate(child, metadata, expressionField, rowCursors));
      if (node.type === 'choice' || node.type === 'branch') marked.options = (node.options || []).map(option => markTemplate(option, metadata, expressionField, rowCursors));
      return marked;
    }

    // Nested body templates are expanded into their parent's expression, so
    // the ordinary slot marker alone cannot tell a child row from the rest of
    // its parent slot. Preserve an identity-only owner annotation on the
    // matching child subtree; consumers use row identity, never display text,
    // to decide which nodes to glow.
    const shapes = new WeakMap();
    const shapeIds = new Map([['text', 1], ['token', 2]]);
    const knownChildren = new Map();
    const nodeShape = node => {
      if (!node || typeof node !== 'object') return 0;
      const cached = shapes.get(node);
      if (cached !== undefined) return cached;
      const children = node.type === 'sequence' ? node.children : node.options;
      const key = children ? `${node.type}:${children.map(nodeShape).join(',')}` : node.type;
      let shape = shapeIds.get(key);
      if (shape === undefined) shapeIds.set(key, shape = shapeIds.size + 1);
      shapes.set(node, shape);
      return shape;
    };
    const expandedBodySource = row => {
      const context = row?.__ptContext || (row?.context && typeof row.context === 'object' ? row.context : null) || (() => {
        const raw = String(row?.context || '');
        const sourceExpression = safeSourceExpression(
          raw.match(/(?:^|\n)\s*Source expression\s*[:：]\s*(.*)/i)?.[1]
            || raw.match(/(?:^|\n)\s*完整句子\s*[:：]\s*(.*)/)?.[1] || '',
          row?.original,
        );
        const slots = raw.split('\n').map(line => line.trim().match(SLOT_LINE_RE)).filter(Boolean)
          .map(match => ({ token: match[1], expression: match[2] }))
          .filter(slot => slot.expression && !hasCjkOutsideTokens(slot.expression));
        return { sourceExpression, fullSentence: sourceExpression || String(row?.original || ''), slots };
      })();
      let source = safeSourceExpression(
        context?.sourceExpression,
        safeSourceExpression(context?.fullSentence, row?.original),
      );
      const slots = Array.isArray(context?.slots) ? context.slots : [];
      for (const slot of slots) {
        if (!slot?.token || !slot?.expression) continue;
        const expression = safeSourceExpression(slot.expression);
        if (!expression) continue;
        source = source.split(String(slot.token)).join(expression);
      }
      return source;
    };
    const childToken = row => {
      const context = row?.__ptContext || (row?.context && typeof row.context === 'object' ? row.context : null);
      const token = context?.tokens?.[0] || context?.slots?.[0]?.token
        || String(row?.context || '').split('\n').map(line => line.trim().match(SLOT_LINE_RE)).find(Boolean)?.[1] || '';
      return String(token).replace(/^⟦|⟧$/g, '');
    };
    const ownerIdentity = row => row || null;
    const markOwnerSubtree = (node, owner) => {
      if (!node || !owner) return node;
      const marked = {
        ...node,
        templateOwners: [...(Array.isArray(node.templateOwners) ? node.templateOwners : []), owner],
      };
      if (node.type === 'sequence') marked.children = (node.children || []).map(child => markOwnerSubtree(child, owner));
      if (node.type === 'choice' || node.type === 'branch') marked.options = (node.options || []).map(option => markOwnerSubtree(option, owner));
      if (shapes.has(node)) shapes.set(marked, shapes.get(node));
      return marked;
    };
    const annotateChildOwner = (root, child, owner) => {
      if (!knownChildren.has(child)) {
        const source = expandedBodySource(child);
        let shape = 0;
        try { if (source) shape = nodeShape(parse(source)); } catch (_) { /* malformed child source */ }
        knownChildren.set(child, { source, shape });
      }
      const { source, shape } = knownChildren.get(child);
      if (!shape) return root;
      let match;
      let ambiguous = false;
      const path = [];
      const visit = node => {
        if (!node || typeof node !== 'object') return;
        if (nodeShape(node) === shape && serialize(node) === source) {
          if (match) ambiguous = true;
          else match = path.slice();
        }
        const field = node.type === 'sequence' ? 'children' : 'options';
        node[field]?.forEach((child, index) => {
          if (ambiguous) return;
          path.push(field, index);
          visit(child);
          path.length -= 2;
        });
      };
      visit(root);
      if (!match || ambiguous) return root;
      const mark = (node, depth) => {
        if (depth === match.length) return markOwnerSubtree(node, owner);
        const field = match[depth];
        const index = match[depth + 1];
        const children = node[field].slice();
        children[index] = mark(children[index], depth + 2);
        const marked = { ...node, [field]: children };
        shapes.set(marked, nodeShape(node));
        return marked;
      };
      return mark(root, 0);
    };
    const annotateChildren = (root, children) => {
      let result = root;
      for (const child of Array.isArray(children) ? children : []) {
        const token = childToken(child);
        const owner = { row: ownerIdentity(child), token };
        result = annotateChildOwner(result, child, owner);
      }
      return result;
    };

    function exactSubtreePath(root, value, normalized) {
      const wanted = overlayText(value);
      if (!wanted) return null;
      const matches = [];
      const path = [];
      const visit = node => {
        const field = node.type === 'sequence' ? 'children' : 'options';
        const count = matches.length;
        node[field]?.forEach((nested, index) => {
          path.push(field, index);
          visit(nested);
          path.length -= 2;
        });
        if (count !== matches.length) return;
        let value = normalized?.get(node);
        if (value === undefined) {
          value = overlayText(serialize(node));
          normalized?.set(node, value);
        }
        if (value === wanted) matches.push(path.slice());
      };
      visit(root);
      return matches.length === 1 ? matches[0] : null;
    }

    const childPath = (node, metadata, row, target, value, normalized) => {
      const paths = target ? metadata.childTargetBodyPaths : metadata.childBodyPaths;
      if (target && options.opaqueDisplay && !paths?.has(row)) {
        const path = metadata.childBodyPaths?.get(row);
        const subtree = path?.reduce((current, part) => current?.[part], node);
        if (subtree) return path;
      }
      return paths?.get(row) ?? exactSubtreePath(node, value, normalized);
    };

    function retainBoundaryWhitespace(replacement, subtree) {
      const shown = serialize(subtree);
      const rebuilt = serialize(replacement);
      if (shown === rebuilt || shown.trim() !== rebuilt.trim() || !shown.trim()) return replacement;
      const children = replacement.type === 'sequence' ? [...replacement.children] : [replacement];
      const prefix = shown.slice(0, shown.length - shown.trimStart().length);
      const suffix = shown.slice(shown.trimEnd().length);
      const first = children[0];
      if (first.type === 'text') children[0] = { ...first, value: prefix + first.value.trimStart() };
      else if (prefix) children.unshift({ type: 'text', value: prefix });
      const last = children.at(-1);
      if (last.type === 'text') children[children.length - 1] = { ...last, value: last.value.trimEnd() + suffix };
      else if (suffix) children.push({ type: 'text', value: suffix });
      return { type: 'sequence', children };
    }

    function restoreChildReferences(root, metadata, expressionField) {
      if (!metadata.childBodies.length) return root;
      const target = expressionField === 'targetExpression';
      for (const child of metadata.childBodies) {
        const view = metadata.childBindings?.get(child);
        const paths = target ? metadata.childTargetBodyPaths : metadata.childBodyPaths;
        const path = paths?.get(child) ?? childPath(root, metadata, child, target,
          target ? view?.expandedTarget ?? view?.chineseComplete : expandedBodySource(child).replace(/∅/g, ''));
        if (!path) continue;
        let subtree = root;
        for (const part of path) subtree = subtree?.[part];
        if (!subtree || subtree.type !== 'sequence') continue;
        const context = child.__ptContext || (typeof child.context === 'object' ? child.context : null);
        const slots = context?.slots || String(child.context || '').split('\n').map(line => line.trim().match(SLOT_LINE_RE)).filter(Boolean)
          .map(match => ({ token: match[1], expression: match[2] }));
        const template = expressionField === 'targetExpression' ? child.translation || child.original : child.original;
        const references = new Map();
        for (const token of String(template || '').match(TOKEN_RE) || []) {
          const slot = slots.find(item => item.token === token && /^\{BuildingBlock:[^{}]+\}$/.test(item.expression.trim()));
          if (!slot) continue;
          const expression = slot.expression.trim();
          if (!references.has(expression)) references.set(expression, []);
          references.get(expression).push(token);
        }
        const counts = new Map();
        const count = node => {
          if (node.opaqueReference) counts.set(node.value, (counts.get(node.value) || 0) + 1);
          [...(node.children || []), ...(node.options || [])].forEach(count);
        };
        if (references.size) count(subtree);
        const cursors = new Map();
        const restore = node => {
          const tokens = references.get(node.value);
          if (node.opaqueReference && tokens && counts.get(node.value) === tokens.length) {
            const cursor = cursors.get(node.value) || 0;
            cursors.set(node.value, cursor + 1);
            return { type: 'token', value: tokens[cursor].slice(1, -1), raw: tokens[cursor], opaqueReference: true, templateRows: [] };
          }
          const copy = { ...node };
          if (node.children) copy.children = node.children.map(restore);
          if (node.options) copy.options = node.options.map(restore);
          return copy;
        };
        const restored = markOwnerSubtree(references.size ? restore(subtree) : subtree,
          { row: ownerIdentity(child), token: childToken(child) });
        if (!path.length) root = restored;
        else {
          let parent = root;
          for (const part of path.slice(0, -1)) parent = parent[part];
          parent[path.at(-1)] = restored;
        }
      }
      return root;
    }

    function isOpaqueBinding(binding) {
      const source = String(binding.sourceExpression || '').trim();
      return source === binding.token || /^\{BuildingBlock:[^{}]+\}$/.test(source);
    }

    function expandChildBindings(root, metadata, expressionField) {
      if (!(metadata.childBindings instanceof Map)) return root;
      const target = expressionField === 'targetExpression';
      const covered = [];
      const children = [];
      const deferred = [];
      const originalRoot = root;
      const normalized = metadata.childBindings.size > 1 ? new WeakMap() : undefined;
      const topologyFor = sentence => {
        if (nestedAncestors.has(sentence.row)) return null;
        if (!topologyCache.has(sentence)) {
          topologyCache.set(sentence, templateTopology(
            { ...sentence, opaqueDisplay: options.opaqueDisplay, currentRowOverlay: overlay }, nestedAncestors, topologyCache));
        }
        const topology = topologyCache.get(sentence);
        return topology && !topology.invalid ? (target ? topology.chinese : topology.english) : null;
      };
      for (const [row, sentence] of metadata.childBindings) {
        const value = target ? sentence.chineseComplete : sentence.englishComplete;
        const path = childPath(root, metadata, row, target, value, normalized);
        const child = { row, sentence, path, order: children.length + deferred.length };
        (path ? children : deferred).push(child);
      }
      // Visit shallow paths first. An unresolved text fallback could still
      // match an ancestor of a known path, so preserve its original ordering.
      for (const child of deferred) {
        const subtree = topologyFor(child.sentence);
        const path = subtree && exactSubtreePath(originalRoot, serialize(subtree), normalized);
        if (path) children.push({ ...child, path });
      }
      children.sort((left, right) => left.path.length - right.path.length || left.order - right.order);
      for (const child of children) {
        // Rebuilding an ancestor includes its own nested bindings. Do not
        // overwrite those identities with a second parent-level traversal.
        if (covered.some(path => path.every((part, index) => child.path[index] === part))) continue;
        let subtree = root;
        for (const part of child.path) subtree = subtree?.[part];
        if (!subtree) continue;
        const replacementBody = topologyFor(child.sentence);
        if (!replacementBody) continue;
        if (!target && !options.opaqueDisplay && serialize(subtree).includes('{BuildingBlock:')
          && serialize(subtree).trim() !== serialize(replacementBody).trim()) continue;
        const replacement = markOwnerSubtree(options.opaqueDisplay ? replacementBody : retainBoundaryWhitespace(replacementBody, subtree),
          { row: child.row, token: childToken(child.row) });
        if (!child.path.length) root = replacement;
        else {
          let parent = root;
          for (const part of child.path.slice(0, -1)) parent = parent[part];
          parent[child.path.at(-1)] = replacement;
        }
        covered.push(child.path);
      }
      return root;
    }

    function collapseSlotPlaceholders(node, expressionField, resolving = new Set()) {
      if (!node || typeof node !== 'object') return node;
      if (node.type === 'token') {
        if (node.opaqueReference) return { ...node };
        const token = `⟦${node.value}⟧`;
        const nested = slotMap.get(token);
        if (!nested) return { ...node };
        const expression = nested[expressionField];
        if (isOpaqueBinding(nested)) {
          return { ...node, opaqueReference: true, templateRows: [] };
        }
        if (resolving.has(token) || !expression || expression.trim() === '∅') {
          return { type: 'sequence', children: [] };
        }
        const next = new Set(resolving);
        next.add(token);
        return collapseSlotPlaceholders(parse(expression), expressionField, next);
      }
      if (node.type === 'sequence') {
        return { ...node, children: (node.children || []).map(child => collapseSlotPlaceholders(child, expressionField, resolving)) };
      }
      if (node.type === 'choice' || node.type === 'branch') {
        return { ...node, options: (node.options || []).map(option => collapseSlotPlaceholders(option, expressionField, resolving)) };
      }
      return { ...node };
    }

    function expand(node, expressionField) {
      if (node.type === 'token' && slotMap.has(`⟦${node.value}⟧`)) {
        const token = `⟦${node.value}⟧`;
        const metadata = slotMap.get(token);
        const expression = metadata[expressionField];
        if (isOpaqueBinding(metadata)) {
          return markTemplate({ ...node, opaqueReference: true }, metadata, expressionField);
        }
        if (!expression || expression.trim() === '∅') {
          return markTemplate({ type: 'sequence', children: [] }, metadata, expressionField);
        }
        const restoredExpression = expandChildBindings(
          restoreChildReferences(parse(expression), metadata, expressionField), metadata, expressionField);
        const expandedExpression = collapseSlotPlaceholders(restoredExpression, expressionField, new Set([token]));
        return markTemplate(expandedExpression, metadata, expressionField);
      }
      if (node.type === 'sequence') return { ...node, children: (node.children || []).map(child => expand(child, expressionField)) };
      if (node.type === 'choice' || node.type === 'branch') return { ...node, options: (node.options || []).map(option => expand(option, expressionField)) };
      return node;
    }
    // Source and target are deliberately expanded from their own template
    // order. A valid translation may move whole slots, so structural paths
    // are not a cross-language identity.
    let english = expand(parse(String(sourceTemplate)), 'sourceExpression');
    let chinese = expand(parse(translatedTemplate), 'targetExpression');
    const children = bindings.flatMap(binding => Array.isArray(binding.childBodies) ? binding.childBodies : []);
    // Supplement the structural bindings with unique exact source matches.
    if (children.length) {
      english = annotateChildren(english, children);
      chinese = annotateChildren(chinese, children);
    }
    return { english, chinese, template: translatedTemplate, sourceTemplate };
  }

  // Complete-text consumers share the same occurrence-aware topology without
  // constructing layout, synchronized leaves, or interactive selection state.
  function templateCompleteText(options = {}) {
    const topology = templateTopology(options);
    if (!topology || topology.invalid) return null;
    return { english: serialize(topology.english), chinese: serialize(topology.chinese) };
  }

  const modelCache = new Map();

 function buildModel(options = {}) {
   const overlay = currentRowOverlay(options);
   const sentence = options.sentence ?? options;
   const version = options.version ?? sentence.version;
   const cacheable = version != null && !overlay;
   const cached = cacheable && modelCache.get(sentence);
   const mode = normalizeLanguageMode(options.mode);
   if (cached && cached.version === version) {
     modelCache.delete(sentence);
     modelCache.set(sentence, cached);
     const descriptors = Object.getOwnPropertyDescriptors(cached.model);
     descriptors.mode.value = mode;
     descriptors.selection.value = createSelectionState(options.selection);
     return Object.defineProperties({}, descriptors);
   }
   const topology = templateTopology(options);
   const englishSource = safeSourceExpression(
     options.english ?? options.source ?? options.en ?? options.sourceTemplate ?? options.row?.original ?? '',
   );
   const english = topology?.english || asAst(englishSource);
   let chineseValue = options.chinese ?? options.translation ?? options.zh ?? options.targetTemplate ?? options.row?.translation ?? '';
   // For a non-template row the selected API value is authoritative even if
   // the cached sentence carries an older translation.  Empty means visible
   // untranslated source, rather than an empty graph or an unrelated value.
   const targetRow = overlay && exactOverlayRow(options.row, overlay, options.rows) ? { ...options.row, ...overlay } : options.row;
   if (targetRow !== options.row) chineseValue = rowTargetValue(targetRow);
   const chinese = topology?.chinese || asAst(chineseValue === '' && !approvedEmpty(targetRow) ? englishSource : chineseValue);
   const languageLeaves = { english: collectLeaves(english), chinese: collectLeaves(chinese) };
   let leaves;
   let byPath;
   const pairedLeaves = () => leaves ??= synchronizedLeaves(languageLeaves.english, languageLeaves.chinese);
   let englishFlow;
   let chineseFlow;
   const flows = {
     get english() { return englishFlow ??= buildFlowModel(english); },
     get chinese() { return chineseFlow ??= buildFlowModel(chinese); },
   };
    const diagnostics = topology?.invalid ? [topology.invalid] : [];
    const model = {
      english, chinese, mode, flows, languageLeaves,
      get leaves() { return pairedLeaves(); },
      get byPath() { return byPath ??= new Map(pairedLeaves().filter(entry => entry.english).map(entry => [entry.english.path, entry])); },
      get flow() { return flows.english; },
      selection: createSelectionState(options.selection),
      ok: diagnostics.length === 0,
      valid: diagnostics.length === 0,
      diagnostics,
    };
    if (cacheable) {
      modelCache.delete(sentence);
      modelCache.set(sentence, { version, model });
      if (modelCache.size > 32) modelCache.delete(modelCache.keys().next().value);
    }
    return model;
  }

  function normalizeLanguageMode(mode) {
    if (mode === 'english' || mode === 'source') return 'english';
    if (mode === 'chinese' || mode === 'translation') return 'chinese';
    // Chinese is the reader-facing default. Comparison remains opt-in via the
    // explicit `bilingual` mode, keeping first paint stable during hydration.
    return mode === 'bilingual' ? 'bilingual' : 'chinese';
  }

  function snapZoom(value) {
    const numeric = Number(value);
    const bounded = Number.isFinite(numeric) ? Math.max(50, Math.min(150, numeric)) : 100;
    return Math.abs(bounded - 100) <= 3 ? 100 : Math.round(bounded);
  }

  function zoomScrollPosition(scroll, viewportSize, oldZoom, newZoom) {
    const before = Number(oldZoom) || 100;
    const after = Number(newZoom) || 100;
    const center = ((Number(scroll) || 0) + (Number(viewportSize) || 0) / 2) / before;
    return Math.max(0, center * after - (Number(viewportSize) || 0) / 2);
  }

  const flowFontSize = options => Math.max(11, Math.min(22, Number(options.nodeFontSize) || 13));
  function flowLayoutSettings(options = {}) {
    const bounded = (value, fallback, minimum, maximum) => {
      const numeric = Number(value);
      return Number.isFinite(numeric) ? Math.max(minimum, Math.min(maximum, numeric)) : fallback;
    };
    return {
      nodeMaxWidth: bounded(options.nodeMaxWidth, 300, 180, 520),
      branchLeafMaxWidth: bounded(options.branchLeafMaxWidth, 240, 140, 420),
      branchHorizontalGap: bounded(options.branchHorizontalGap, 18, 4, 64),
      branchVerticalGap: bounded(options.branchVerticalGap, 38, 16, 80),
    };
  }

  function flowSceneGeometryValid(scene, width, height, padding = 0) {
    if (!scene || !Number.isFinite(width) || !Number.isFinite(height)) return false;
    const margin = Math.max(0, Number(padding) || 0);
    const inside = (x, y) => Number.isFinite(x) && Number.isFinite(y)
      && x >= margin && x <= width - margin && y >= margin && y <= height - margin;
    const nodes = scene.nodes || [];
    // Layout validation used to compare every pair of rectangles.  A large
    // buildingblock with many sibling leaves therefore paid O(nodes²) before
    // the browser even received the SVG. Keep the same strict overlap test,
    // but only compare rectangles that share a coarse spatial bucket.
    const bucketSize = 256;
    const buckets = new Map();
    const bucketRange = (start, end) => [
      Math.floor(start / bucketSize), Math.floor(end / bucketSize),
    ];
    const bucketKey = (x, y) => `${x}:${y}`;
    for (let index = 0; index < nodes.length; index += 1) {
      const node = nodes[index];
      const left = node.x - node.width / 2;
      const right = node.x + node.width / 2;
      const top = node.y - node.height / 2;
      const bottom = node.y + node.height / 2;
      if (!(left >= margin && right <= width - margin && top >= margin && bottom <= height - margin)) return false;
      const [minX, maxX] = bucketRange(left, right);
      const [minY, maxY] = bucketRange(top, bottom);
      const candidates = new Set();
      for (let bucketX = minX; bucketX <= maxX; bucketX += 1) {
        for (let bucketY = minY; bucketY <= maxY; bucketY += 1) {
          for (const other of buckets.get(bucketKey(bucketX, bucketY)) || []) candidates.add(other);
        }
      }
      for (const otherIndex of candidates) {
        const candidate = nodes[otherIndex];
        if (Math.abs(node.x - candidate.x) < (node.width + candidate.width) / 2
          && Math.abs(node.y - candidate.y) < (node.height + candidate.height) / 2) return false;
      }
      for (let bucketX = minX; bucketX <= maxX; bucketX += 1) {
        for (let bucketY = minY; bucketY <= maxY; bucketY += 1) {
          const key = bucketKey(bucketX, bucketY);
          const bucket = buckets.get(key);
          if (bucket) bucket.push(index);
          else buckets.set(key, [index]);
        }
      }
    }
    for (const junction of scene.junctions || []) if (!inside(junction.x, junction.y)) return false;
    for (const edge of scene.edges || []) {
      if (!inside(edge.from?.x, edge.from?.y) || !inside(edge.to?.x, edge.to?.y)) return false;
      if (edge.viaX !== undefined && (!Number.isFinite(edge.viaX) || edge.viaX < margin || edge.viaX > width - margin)) return false;
    }
    return true;
  }

  function tokenHue(token) {
    let value = 0;
    for (const character of String(token ?? '')) value = (value + character.charCodeAt(0) * 17) % 360;
    return value;
  }

  function tokenColor(token) {
    const hue = tokenHue(token);
    return { hue, css: 'hsl(' + hue + ' 68% 48%)' };
  }

  function templateColor(index) {
    const normalized = Number.isInteger(index) ? Math.max(0, index) : 0;
    return TEMPLATE_COLORS[normalized % TEMPLATE_COLORS.length];
  }

  // Annotate the tree once, carrying each child serialization upward. Calling
  // serialize(node) for every node walks each descendant repeatedly and turns
  // a deeply nested or very wide buildingblock into quadratic work. Raw text
  // is part of the flow node contract, so compute it without dropping it.
  function annotateFlow(node, path = 'root') {
    if (!node || typeof node !== 'object') return null;
    const copy = { ...node, path };
    if (node.type === 'sequence') {
      copy.children = (node.children || []).map((child, index) => annotateFlow(child, nodePath(path, child, index)));
      copy.raw = copy.children.map(child => child.raw).join('');
    } else if (node.type === 'choice' || node.type === 'branch') {
      copy.options = (node.options || []).map((option, index) => annotateFlow(option, path + '/option:' + index));
      const open = node.type === 'branch' ? '{{' : '{';
      const close = node.type === 'branch' ? '}}' : '}';
      copy.raw = open + copy.options.map(option => option.raw).join('|') + close;
    } else if (node.type === 'token') {
      copy.raw = `⟦${String(node.value ?? '')}⟧`;
    } else if (node.type === 'text') {
      copy.raw = String(node.value ?? '');
    } else {
      copy.raw = serialize(node);
    }
    return copy;
  }

  function mermaidDefinition(root) {
    const definition = ['flowchart TB',
      'classDef textNode fill:#FFFFFF,stroke:#8A9690,color:#17211D,stroke-width:1.25px;',
      'classDef junction fill:#17211D,stroke:#17211D,color:#17211D,stroke-width:1px;'];
    let mermaidNode = 0;
    let junction = 0;
    const mermaidLabel = (record) => escape(record?.node?.type === 'token' ? `⟦${record.node.value}⟧` : record?.node?.value || '[空]').replace(/\r?\n/g, '<br/>');
    function emit(node) {
      if (!node) return null;
      if (node.type === 'text' || node.type === 'token') {
        const id = `text_${mermaidNode++}`;
        definition.push(`${id}["${mermaidLabel(node)}"]:::textNode`);
        return id;
      }
      if (node.type === 'sequence') {
        let previous = null;
        (node.children || []).forEach((child) => {
          const id = emit(child); if (previous && id) definition.push(`${previous} --> ${id}`); previous = id || previous;
        });
        return previous;
      }
      if (node.type === 'choice' || node.type === 'branch') {
        const fork = `junction_${junction++}`, merge = `junction_${junction++}`;
        definition.push(`${fork}((" ")):::junction`, `${merge}((" ")):::junction`);
        (node.options || []).forEach((option) => { const child = emit(option); if (child) definition.push(`${fork} --> ${child}`, `${child} --> ${merge}`); else definition.push(`${fork} --> ${merge}`); });
        return merge;
      }
      return null;
    }
    emit(root);
    return definition.join('\n');
  }

  function buildFlowModel(value) {
    const root = annotateFlow(asAst(value));
    const nodes = [];
    const edges = [];
    const byPath = new Map();
    function visit(node, depth, lane) {
      if (!node) return;
      const record = {
        node,
        path: node.path,
        type: node.type,
        raw: node.raw,
        depth,
        lane,
        templateToken: String(node.templateToken ?? ''),
        templateIndex: Number.isInteger(node.templateIndex) ? node.templateIndex : null,
        templateColor: String(node.templateColor ?? ''),
          templateRows: Array.isArray(node.templateRows) ? node.templateRows : [],
          templateOwners: Array.isArray(node.templateOwners) ? node.templateOwners : [],
      };
      if (node.type === 'token') record.color = tokenColor(node.value);
      nodes.push(record);
      byPath.set(record.path, record);
      const children = node.type === 'sequence' ? node.children : (node.type === 'choice' || node.type === 'branch' ? node.options : []);
      (children || []).forEach((child) => {
        edges.push({ from: node.path, to: child.path, direction: node.type === 'choice' || node.type === 'branch' ? 'fork' : 'down' });
        visit(child, depth + 1, node.type === 'choice' || node.type === 'branch' ? lane + 1 : lane);
      });
    }
    visit(root, 0, 0);
    let definition;
    return { root, nodes, edges, byPath, orientation: 'vertical', forkDirection: 'horizontal',
      get definition() { return definition ??= mermaidDefinition(root); } };
  }

  function createSelectionState(initial = {}) {
    const input = initial && typeof initial === 'object' ? (initial.selections || initial.choices || initial) : {};
    const selections = {};
    Object.keys(input || {}).forEach((path) => {
      const index = Number(input[path]);
      if (Number.isInteger(index) && index >= 0) selections[path] = index;
    });
    return { selections };
  }

  function selectOption(state, path, index) {
    if (!state || typeof state !== 'object') throw new TypeError('selection state is required');
    const number = Number(index);
    if (!Number.isInteger(number) || number < 0) throw new TypeError('selection index must be non-negative');
    if (!state.selections || typeof state.selections !== 'object') state.selections = {};
    state.selections[String(path)] = number;
    return state;
  }

  function serializeSelection(state) {
    return JSON.stringify({ selections: { ...((state && state.selections) || {}) } });
  }

  function deserializeSelection(value) {
    if (typeof value !== 'string') return createSelectionState(value);
    try { return createSelectionState(JSON.parse(value)); } catch (_) { return createSelectionState(); }
  }

  function resolveSelection(astOrSource, state = {}) {
    const ast = asAst(astOrSource);
    const selections = state.selections || state.choices || state;
    function visit(node, path) {
      if (!node) return '';
      if (node.type === 'text') return String(node.value ?? '');
      if (node.type === 'token') return serialize(node);
      if (node.type === 'sequence') return (node.children || []).map((child, index) => visit(child, nodePath(path, child, index))).join('');
      if (node.type === 'choice' || node.type === 'branch') {
        const rawIndex = Number(selections && selections[path]);
        const index = Number.isInteger(rawIndex) && rawIndex >= 0 && rawIndex < node.options.length ? rawIndex : 0;
        return visit(node.options[index], path + '/option:' + index);
      }
      return '';
    }
    return visit(ast, 'root');
  }

  function sentenceOptions(sentence, extra = {}) {
    if (typeof sentence === 'string') {
      return { ...extra, source: sentence };
    }
    if (!sentence || typeof sentence !== 'object') return { ...extra };
    const source = sentence.source ?? sentence.full ?? sentence.fullSentence
      ?? sentence.original ?? sentence.english ?? sentence.text ?? '';
    const translation = sentence.translation ?? sentence.translated
      ?? sentence.chinese ?? sentence.target ?? '';
    return { ...sentence, ...extra, source, translation };
  }

  function createGraph(container, sentenceOrOptions = {}, extraOptions = {}) {
    if (!container || typeof container.replaceChildren !== 'function') {
      throw new TypeError('flow container must be a DOM element');
    }
    externalScrollCleanupByContainer.get(container)?.();
    const requestedOptions = arguments.length > 2
      ? sentenceOptions(sentenceOrOptions, extraOptions)
      : sentenceOptions(sentenceOrOptions);
    const rememberedViewState = viewStateByContainer.get(container) || {};
    const initialOptions = { mode: loadLanguageMode(), ...rememberedViewState, ...requestedOptions };
    // The container's owner document is the visible page realm. In a
    // userscript, host.document may point at a sandbox/alternate realm.
    const documentLike = container.ownerDocument || host.document;
    // A review pop-out is rendered into an about:blank document while this
    // module itself was loaded in the parent userscript realm. Allow callers
    // to provide the owning Window so sizing/timers/ResizeObserver use the
    // child viewport rather than the parent page viewport.
    const viewportHost = initialOptions.window || documentLike?.defaultView || host;
    let model = null;
    let selectedPath = null;
    let selectedPaths = [];
    let currentEntryPaths = [];
    // Rendered nodes are indexed by their language-local flow path. Current
    // row changes then update only the previous and next leaf classes instead
    // of scanning the entire SVG tree for every highlight.
    let pathNodeIndex = new Map();
    let currentEntryNodes = new Set();
    let currentEntryRootNodes = new Set();
    let destroyed = false;
    let panCleanup = () => {};
    let panSuppressedTarget = null;
    let activeRoot = null;
    let activeOverlay = null;
    let activeLanguageControlsHost = null;
    let activeNavigationControlsHost = null;
    let activeLanguageControls = [];
    let activeNavigationControls = [];
    let activeGraph = null;
    let activeTemplateHint = null;
    let templateHintTimer = null;
    let templateHoverTimer = null;
    let hoveredTemplateNode = null;
    let activeZoomSlider = null;
    let zoomControlsCleanup = () => {};
    let cameraFrame = null;
    let cameraAnimation = null;
    let pendingCameraPaint = null;
    let activeZoomOutput = null;
    let currentOptions = { ...initialOptions };
    let currentZoom = initialOptions.initialized === true && Number.isFinite(Number(initialOptions.zoom))
      ? Math.max(50, Math.min(150, Number(initialOptions.zoom))) : snapZoom(initialOptions.zoom ?? 100);
    let viewInitialized = initialOptions.initialized === true;
    let userMoved = initialOptions.userMoved === true;
    let sceneIdentity = rememberedViewState.sceneIdentity ?? null;
    // A resize fit is keyed to the actual viewport width.  Keeping the last
    // width here prevents ResizeObserver feedback (fit changes SVG dimensions,
    // which must not schedule another fit at the same width).
    let lastMeasuredWidth = Number.isFinite(Number(initialOptions.lastMeasuredWidth))
      ? Number(initialOptions.lastMeasuredWidth) : 0;
    let resizeObserver = null;
    let storedScrollLeft = Number.isFinite(Number(initialOptions.scrollLeft)) ? Number(initialOptions.scrollLeft) : 0;
    let storedScrollTop = Number.isFinite(Number(initialOptions.scrollTop)) ? Number(initialOptions.scrollTop) : 0;
    let verticalSceneOffset = Number.isFinite(Number(initialOptions.sceneOffsetY)) ? Number(initialOptions.sceneOffsetY) : null;
    let storedExternalScrollTop = Number.isFinite(Number(initialOptions.externalScrollTop)) ? Number(initialOptions.externalScrollTop) : 0;
    let lastLanguage = initialOptions.targetLanguage === 'chinese'
      ? 'chinese'
      : (normalizeLanguageMode(initialOptions.mode) === 'chinese' ? 'chinese' : 'english');
    const onSelect = typeof initialOptions.onSelect === 'function'
      ? initialOptions.onSelect
      : (typeof initialOptions.onSelectNode === 'function' ? initialOptions.onSelectNode : () => {});

    const cameraNow = () => viewportHost.performance?.now?.() ?? Date.now();
    const reducedCameraMotion = () => documentLike.hidden === true
      || currentOptions.motionDuration === 0
      || viewportHost.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches === true;
    const easeCamera = t => 1 - Math.pow(1 - t, 3);

    function cancelCamera() {
      if (cameraFrame !== null) viewportHost.cancelAnimationFrame?.(cameraFrame);
      cameraFrame = null;
      pendingCameraPaint = null;
      const interrupted = cameraAnimation;
      cameraAnimation = null;
      interrupted?.finish?.(false);
    }

    function paintCameraFrame(timestamp) {
      cameraFrame = null;
      if (destroyed || documentLike.hidden === true) { cancelCamera(); return; }
      const pending = pendingCameraPaint;
      pendingCameraPaint = null;
      if (pending) pending();
      const animation = cameraAnimation;
      if (!animation) return;
      const elapsed = Math.max(0, (Number.isFinite(timestamp) ? timestamp : cameraNow()) - animation.started);
      const progress = Math.min(1, elapsed / animation.duration);
      animation.paint(progress);
      if (cameraAnimation !== animation) return;
      if (progress >= 1) {
        cameraAnimation = null;
        animation.finish?.(true);
      } else cameraFrame = viewportHost.requestAnimationFrame(paintCameraFrame);
    }

    function queueCameraPaint(paint) {
      pendingCameraPaint = paint;
      if (cameraFrame !== null) return;
      if (typeof viewportHost.requestAnimationFrame === 'function' && documentLike.hidden !== true) {
        cameraFrame = viewportHost.requestAnimationFrame(paintCameraFrame);
      } else { pendingCameraPaint = null; paint(); }
    }

    function flushCameraPaint() {
      if (cameraFrame !== null) viewportHost.cancelAnimationFrame?.(cameraFrame);
      cameraFrame = null;
      const pending = pendingCameraPaint;
      pendingCameraPaint = null;
      pending?.();
    }

    function animateCamera(duration, paint, finish) {
      cancelCamera();
      if (Number.isFinite(currentOptions.motionDuration)) duration = currentOptions.motionDuration;
      if (reducedCameraMotion() || typeof viewportHost.requestAnimationFrame !== 'function') {
        paint(1); finish?.(true); return;
      }
      cameraAnimation = { duration, paint, finish, started: cameraNow() };
      cameraFrame = viewportHost.requestAnimationFrame(paintCameraFrame);
    }

    const onCameraVisibility = () => { if (documentLike.hidden === true) cancelCamera(); };
    documentLike.addEventListener?.('visibilitychange', onCameraVisibility);

    const removeOwnedNode = (parent, node) => {
      if (!parent || node?.parentNode !== parent) return;
      if (typeof node.remove === 'function') node.remove();
      else if (Array.isArray(parent.children)) parent.replaceChildren(...parent.children.filter(child => child !== node));
    };

    if (documentLike && !documentLike.getElementById?.('sorcery-paratranz-flow-style')) {
      const style = documentLike.createElement('style');
      style.id = 'sorcery-paratranz-flow-style';
      style.textContent = `
        .pt-flow-graph{--pt-flow-bg:#f7f9f8;--pt-flow-fg:#17211d;--pt-flow-muted:#66736d;--pt-flow-border:#8a9690;--pt-flow-card:#fff;--pt-flow-accent:#167d75;--pt-flow-junction:#17211d;box-sizing:border-box;overflow:hidden;position:relative;width:100%;height:100%;min-height:180px;background:var(--pt-flow-bg);color:var(--pt-flow-fg);font:13px/1.35 "IBM Plex Mono","Noto Sans SC","Consolas",monospace;color-scheme:light}
        .pt-flow-graph[data-theme="dark"]{--pt-flow-bg:#101722;--pt-flow-fg:#e8edf5;--pt-flow-muted:#9eafd0;--pt-flow-border:#4b5c78;--pt-flow-card:#182237;--pt-flow-accent:#65c7bd;--pt-flow-junction:#e8edf5;color-scheme:dark}
        .pt-flow-graph[data-theme="auto"]{color-scheme:light}@media(prefers-color-scheme:dark){.pt-flow-graph[data-theme="auto"]{--pt-flow-bg:#101722;--pt-flow-fg:#e8edf5;--pt-flow-muted:#9eafd0;--pt-flow-border:#4b5c78;--pt-flow-card:#182237;--pt-flow-accent:#65c7bd;color-scheme:dark}}
        .pt-flow-graph{transition:background-color var(--pt-motion-fast,90ms) ease-out,box-shadow var(--pt-motion-fast,90ms) ease-out}.pt-flow-graph.is-panning{background-color:color-mix(in srgb,var(--pt-flow-bg) 97%,var(--pt-flow-accent));box-shadow:inset 0 0 0 1px color-mix(in srgb,var(--pt-flow-accent) 18%,transparent)}@media(prefers-reduced-motion:reduce){.pt-flow-graph{transition:none}}
        .pt-flow-node{cursor:default}
        .pt-flow-graph{--pt-flow-node-base:84%;--pt-flow-node-hover:77%;--pt-flow-node-current:64%;--pt-flow-shadow-alpha:44%;--pt-flow-shadow-current:58%}
        .pt-flow-graph[data-theme="dark"]{--pt-flow-node-base:76%;--pt-flow-node-hover:68%;--pt-flow-node-current:54%;--pt-flow-shadow-alpha:60%;--pt-flow-shadow-current:72%}
        @media(prefers-color-scheme:dark){.pt-flow-graph[data-theme="auto"]{--pt-flow-node-base:76%;--pt-flow-node-hover:68%;--pt-flow-node-current:54%;--pt-flow-shadow-alpha:60%;--pt-flow-shadow-current:72%}}
        .flow-language-tree.is-current-template>.flow-language-label{fill:var(--pt-flow-accent);font-weight:700;text-decoration:underline}
        .flow-language-tree.is-current-entry-root>.flow-language-label{fill:var(--pt-flow-accent);font-weight:700}
        .pt-flow-empty{color:var(--pt-flow-muted);padding:20px}
        .pt-flow-viewport{position:absolute;inset:0;box-sizing:border-box;overflow:auto;min-height:180px;padding:12px;cursor:grab;user-select:none;-webkit-user-select:none}
        .pt-flow-overlay{position:absolute;z-index:4;inset:0;pointer-events:none}.pt-flow-overlay>*{pointer-events:auto}
        .pt-flow-graph[data-external-vertical-scroll="true"]{min-height:var(--pt-flow-scene-height,0px);overflow:visible}.pt-flow-graph[data-external-vertical-scroll="true"] .pt-flow-viewport{position:relative;inset:auto;height:100%;min-height:0;overflow-x:auto;overflow-y:visible;padding-top:0;padding-bottom:0}
        .pt-flow-controls{position:absolute;top:4px;right:4px;display:flex;width:max-content;gap:2px;padding:2px;border:1px solid var(--pt-flow-border);border-radius:5px;background:color-mix(in srgb,var(--pt-flow-bg) 92%,transparent);box-shadow:0 1px 4px #17211d18}
        .pt-flow-control{box-sizing:border-box;min-width:27px;height:24px;padding:1px 6px;border:0;border-radius:3px;background:transparent;color:var(--pt-flow-fg);font:inherit;line-height:20px;cursor:pointer}.pt-flow-control:hover{background:color-mix(in srgb,var(--pt-flow-accent) 12%,transparent)}.pt-flow-control[aria-pressed="true"]{background:var(--pt-flow-accent);color:#fff}.pt-flow-recenter{width:24px;padding:0;font:16px/20px sans-serif}
        .pt-flow-zoom{position:absolute;left:50%;bottom:4px;display:flex;align-items:center;width:max-content;max-width:calc(100% - 8px);gap:2px;padding:3px 5px;border:1px solid transparent;border-radius:999px;background:color-mix(in srgb,var(--pt-flow-card) 92%,transparent);box-shadow:0 5px 18px #17211d18;backdrop-filter:blur(12px);-webkit-backdrop-filter:blur(12px);transform:translateX(-50%)}.pt-flow-zoom>.pt-flow-control{border-radius:999px;min-width:24px;padding:1px 4px}.pt-flow-zoom [data-flow-zoom-value]{min-width:38px;font-variant-numeric:tabular-nums}.pt-flow-zoom-selector{position:relative;display:flex;align-items:center;padding:6px;margin:-6px}.pt-flow-zoom-drawer{position:absolute;bottom:calc(100% - 6px);left:-20px;box-sizing:border-box;width:144px;padding:0 2px 8px;opacity:0;visibility:hidden;pointer-events:none;transform:translateY(4px);transition:opacity var(--pt-motion-fast,120ms) var(--pt-motion-ease,ease),transform var(--pt-motion-fast,120ms) var(--pt-motion-ease,ease),visibility 0s var(--pt-motion-fast,120ms)}.pt-flow-zoom-selector.is-open .pt-flow-zoom-drawer{opacity:1;visibility:visible;pointer-events:auto;transform:translateY(0);transition-delay:0s}.pt-flow-zoom-selector.is-immediate-close .pt-flow-zoom-drawer{transition:none}.pt-flow-zoom [data-flow-zoom]{box-sizing:border-box;display:block;width:140px;margin:0;padding:7px;border:1px solid var(--pt-flow-border);border-radius:5px;background:var(--pt-flow-card);accent-color:var(--pt-flow-accent)}.pt-flow-control,.pt-flow-recenter{transition:background-color var(--pt-motion-fast,120ms) var(--pt-motion-ease,ease),color var(--pt-motion-fast,120ms) var(--pt-motion-ease,ease),border-color var(--pt-motion-fast,120ms) var(--pt-motion-ease,ease),opacity var(--pt-motion-fast,120ms) var(--pt-motion-ease,ease)}@media(prefers-reduced-motion:reduce){.pt-flow-zoom-drawer,.pt-flow-control,.pt-flow-recenter{transition:none}}
        .pt-flow-controls.is-docked,.pt-flow-zoom.is-docked{
          --pt-flow-border:var(--pt-line,#8a9690);--pt-flow-card:var(--pt-panel,#fff);--pt-flow-fg:var(--pt-ink,#17211d);--pt-flow-accent:var(--pt-accent,#167d75);
          position:static;inset:auto;transform:none;box-sizing:border-box;max-width:100%;flex-shrink:0;
          border-color:var(--pt-flow-border);background:var(--pt-flow-card);color:var(--pt-flow-fg);
          box-shadow:none;backdrop-filter:none;-webkit-backdrop-filter:none
        }
        .pt-flow-controls.is-docked .pt-flow-control[aria-pressed="true"]{color:var(--pt-flow-card)}
        .pt-flow-zoom.is-docked .pt-flow-zoom-drawer{top:calc(100% - 4px);bottom:auto;left:50%;z-index:20;padding:8px 2px 0;transform:translate(-50%,-4px)}
        .pt-flow-zoom.is-docked .pt-flow-zoom-selector.is-open .pt-flow-zoom-drawer{transform:translate(-50%,0)}
        .pt-flow-template-hint{position:fixed;z-index:2147483000;box-sizing:border-box;max-width:min(440px,calc(100vw - 24px));padding:6px 12px;border:1px solid var(--pt-flow-template-color,var(--pt-flow-accent,#167d75));border-radius:999px;background:color-mix(in srgb,var(--pt-flow-card,#fff) 94%,var(--pt-flow-template-color,var(--pt-flow-accent,#167d75)));color:var(--pt-flow-fg,#17211d);font:600 11px/1.25 "IBM Plex Mono","Noto Sans SC",monospace;white-space:pre-wrap;overflow-wrap:anywhere;text-align:center;pointer-events:none;opacity:0;transform:translate(-50%,-100%) scale(.92)}.pt-flow-template-hint.is-visible{animation:pt-flow-template-hint 1.45s cubic-bezier(.2,.8,.2,1) forwards}@keyframes pt-flow-template-hint{0%{opacity:0;transform:translate(-50%,-82%) scale(.9)}14%,76%{opacity:1;transform:translate(-50%,-100%) scale(1)}100%{opacity:0;transform:translate(-50%,-112%) scale(.98)}}
        .flow-graph-svg{display:block;width:var(--pt-flow-scene-width,100%);height:auto;margin:0 auto;overflow:visible}
        .flow-language-label{fill:var(--pt-flow-muted);font:600 12px "Noto Sans SC",sans-serif;letter-spacing:.08em}
        .flow-graph-svg .edgePath{fill:none;stroke:var(--pt-flow-border);stroke-width:1.1;opacity:.55;stroke-linecap:round;stroke-linejoin:round;shape-rendering:geometricPrecision}
        .flow-graph-svg .node rect{fill:var(--pt-flow-card);stroke:none;stroke-width:0;rx:7}
        .flow-graph-svg .node{--pt-flow-node-shadow-color:var(--pt-flow-template-color,var(--pt-flow-accent))}
        .flow-graph-svg .node[data-flow-child-template]{--pt-flow-node-shadow-color:var(--pt-flow-child-color)}
        .flow-graph-svg .node>rect:first-child{filter:drop-shadow(0 2px 3px #17211d0d);transition:fill var(--pt-motion-fast,140ms) ease-out,filter var(--pt-motion-fast,140ms) ease-out}
        .flow-graph-svg .node[data-flow-template]>rect:first-child{fill:color-mix(in srgb,var(--pt-flow-card) var(--pt-flow-node-base),var(--pt-flow-template-color));filter:drop-shadow(0 3px 6px color-mix(in srgb,var(--pt-flow-node-shadow-color) var(--pt-flow-shadow-alpha),transparent))}
        .flow-graph-svg .node.is-hovered:not(.is-current-entry)>rect:first-child{fill:color-mix(in srgb,var(--pt-flow-card) var(--pt-flow-node-hover),var(--pt-flow-template-color,var(--pt-flow-accent)));filter:drop-shadow(0 3px 7px color-mix(in srgb,var(--pt-flow-node-shadow-color) var(--pt-flow-shadow-current),transparent))}
        .flow-graph-svg .node.is-current-entry>rect:first-child{fill:color-mix(in srgb,var(--pt-flow-card) var(--pt-flow-node-current),var(--pt-flow-template-color,var(--pt-flow-accent)));filter:var(--pt-current-glow,drop-shadow(0 0 8px color-mix(in srgb,var(--pt-flow-node-shadow-color) var(--pt-current-strength,58%),transparent)))}
        .flow-graph-svg .node.is-current-entry .nodeLabel{font-weight:var(--pt-current-weight,700)}
        .flow-empty-branch{fill:var(--pt-flow-muted);font:12px sans-serif;pointer-events:none}
        .flow-slot-number{fill:var(--pt-flow-muted);font:10px sans-serif;pointer-events:none}
        .flow-graph-svg .nodeLabel{fill:var(--pt-flow-fg);font:var(--pt-flow-font,13px) "IBM Plex Mono","Noto Sans SC","Consolas",monospace;pointer-events:none}
        .flow-graph-svg .edgePaths{pointer-events:none}
        .flow-graph-svg .junction{fill:var(--pt-flow-border);stroke:none;opacity:.3;pointer-events:none;transition:opacity var(--pt-motion-fast,140ms) ease-out;vector-effect:non-scaling-stroke}
        .flow-graph-svg .junction.is-emphasized{opacity:.85}
        @media(prefers-reduced-motion:reduce){.flow-graph-svg .node>rect:first-child,.flow-graph-svg .junction{transition:none}}
      `;
      documentLike.head?.append(style);
    }

    function findPathNode(path) {
      const value = String(path);
      const match = /^(english|chinese):(.*)$/.exec(value);
      const language = match?.[1] || '';
      const rawPath = match?.[2] || value;
      const indexed = pathNodeIndex.get(language ? `${language}:${rawPath}` : value);
      if (indexed) return indexed;
      if (rawPath === 'root') {
        if (!language) return activeGraph || container.querySelector('.pt-flow-graph');
        return pathNodeIndex.get(`${language}:root`) || activeGraph || container.querySelector('.pt-flow-graph');
      }
      // Keep a DOM fallback for callers that provide legacy paths or for a
      // partially rendered test/document implementation.
      return Array.from(container.querySelectorAll('.pt-flow-node')).find(node => (
        (!language || node.dataset?.flowLanguage === language)
        && (node.dataset?.flowPath === rawPath || node.dataset?.chinesePath === rawPath)
      )) || null;
    }

    function applyHighlights(paths, options = {}) {
      // Observation has no persistent selection layer. The ParaTranz entry is
      // the only strong highlight; explicit callers may still request focus.
      const targets = (Array.isArray(paths) ? paths : [paths]).filter(Boolean).map(findPathNode).filter(Boolean);
      if (options.focus === true && targets.length === 1) targets[0].scrollIntoView?.({ block: 'center', inline: 'center' });
      return targets;
    }

    function applyCurrentEntry(paths) {
      currentEntryNodes.forEach(node => node.classList.remove('is-current-entry'));
      currentEntryRootNodes.forEach(node => node.classList.remove('is-current-entry-root'));
      currentEntryNodes.clear();
      currentEntryRootNodes.clear();
      currentEntryPaths = [...new Set((Array.isArray(paths) ? paths : [paths]).filter(Boolean))];
      const matches = currentEntryPaths.map(path => ({ path, target: findPathNode(path) })).filter(item => item.target);
      matches.forEach(({ path, target }) => {
        if (String(path).replace(/^(?:english|chinese):/, '') === 'root') {
          target.classList.add('is-current-entry-root');
          currentEntryRootNodes.add(target);
        } else {
          target.classList.add('is-current-entry');
          currentEntryNodes.add(target);
        }
      });
      return matches.map(item => item.target);
    }

    function select(path, target, options = {}) {
      if (!path) return;
      const language = options.language;
      if (language === 'english' || language === 'chinese') lastLanguage = language;
      applyHighlights([path], { focus: options.focus === true });
      
      const english = language === 'chinese' ? null : model?.languageLeaves?.english.find((item) => item.path === path);
      const chinese = language === 'english' ? null : model?.languageLeaves?.chinese.find((item) => item.path === path);
      const entry = english || chinese ? { english: english || null, chinese: chinese || null, language: language || lastLanguage } : null;
      rememberViewState();
      if (options.notify !== false) onSelect(path, entry || null);
    }

    function consumePanSuppressedClick(target) {
      if (!panSuppressedTarget) return false;
      const suppressed = panSuppressedTarget === target;
      panSuppressedTarget = null;
      return suppressed;
    }

    function closestFlowNode(target) {
      if (!target) return null;
      const closest = target.closest?.('.pt-flow-node');
      if (closest) return closest;
      let current = target;
      while (current) {
        if (current.classList?.contains?.('pt-flow-node')) return current;
        current = current.parentNode || null;
      }
      return null;
    }

    function flowBounds(language) {
      if (!activeRoot) return null;
      const prefix = language === 'chinese' ? 'chinese' : 'english';
      const bounds = {
        left: Number(activeRoot.dataset[`${prefix}Left`]),
        right: Number(activeRoot.dataset[`${prefix}Right`]),
        top: Number(activeRoot.dataset[`${prefix}Top`]),
        bottom: Number(activeRoot.dataset[`${prefix}Bottom`]),
      };
      return Object.values(bounds).every(Number.isFinite) ? bounds : null;
    }

    function centerLanguage(language = lastLanguage, userInitiated = false, allowFit = false) {
      if (!activeRoot) return null;
      const mode = model?.mode || normalizeLanguageMode(currentOptions.mode);
      const target = mode === 'bilingual' ? 'bilingual' : mode;
      const bounds = target === 'bilingual'
        ? (() => {
          const english = flowBounds('english');
          const chinese = flowBounds('chinese');
          return english && chinese ? {
            left: Math.min(english.left, chinese.left),
            right: Math.max(english.right, chinese.right),
            top: Math.min(english.top, chinese.top),
            bottom: Math.max(english.bottom, chinese.bottom),
          } : null;
        })()
        : flowBounds(target);
      if (!bounds) return null;
      cancelCamera();
      if (userInitiated) {
        const anchor = captureCameraAnchor();
        if (anchor) {
          const startZoom = currentZoom;
          const targetX = (bounds.left + bounds.right) / 2;
          const targetY = (bounds.top + bounds.bottom) / 2;
          const distance = Math.hypot(targetX - anchor.worldX, targetY - anchor.worldY)
            * (Number(activeRoot.dataset.flowScale) || startZoom / 100) * Math.max(1, 100 / startZoom);
          if (target !== 'bilingual') lastLanguage = target;
          activeRoot.dataset.centerTarget = target;
          viewInitialized = true;
          userMoved = true;
          animateCamera(300, progress => {
            const u = progress - 1;
            // A restrained back ease: at most 1.5 screen pixels past center.
            const flight = Math.min(1 + 1.5 / Math.max(1, distance), 1 + 1.3 * u * u * u + .3 * u * u);
            applyZoom(startZoom + (100 - startZoom) * easeCamera(progress), activeRoot, true, true, false, {
              continuous: true,
              anchor: { x: anchor.x, y: anchor.y, worldX: anchor.worldX + (targetX - anchor.worldX) * flight, worldY: anchor.worldY + (targetY - anchor.worldY) * flight },
            });
          });
          return { language: target, zoom: 100, x: activeRoot.scrollLeft, y: activeRoot.scrollTop };
        }
        applyZoom(100, activeRoot, true, true);
      }
      if (allowFit) fitToViewport({ onlyIfUnmoved: false, bounds, target });
      const scale = Number(activeRoot.dataset.flowScale) || currentZoom / 100;
      const x = (bounds.left + bounds.right) / 2 * scale;
      const y = (bounds.top + bounds.bottom) / 2 * scale;
      if (!Number.isFinite(x) || !Number.isFinite(y)) return null;
      if (target !== 'bilingual') lastLanguage = target;
      activeRoot.dataset.centerTarget = target;
      activeRoot.scrollLeft = Math.max(0, x - (Number(activeRoot.clientWidth) || 0) / 2);
      activeRoot.scrollTop = currentOptions.externalVerticalScroll === true
        ? 0 : Math.max(0, y - (Number(activeRoot.clientHeight) || 0) / 2);
      viewInitialized = true;
      // An explicit recenter is still a user-owned viewport decision. Keep
      // that interaction marker so later resize/rerender work cannot treat the
      // view as untouched and silently apply another auto-fit.
      userMoved = userInitiated === true;
      rememberViewState(activeRoot);
      return { language: target, x: activeRoot.scrollLeft, y: activeRoot.scrollTop };
    }

    /**
     * Fit width while preserving the horizontal world center and scroll Y.
     *
     * `flowSceneWidth` includes the intentionally large panning margins around
     * the tree.  The fit target is therefore the actual node bounds, converted
     * through the SVG/base scene scale, rather than the SVG document width.
     * Automatic zoom is clamped to 75..100%.
     * With external vertical scrolling the body remains the sole vertical
     * scroll owner; only horizontal centering is applied here.
     */
    function fitToViewport(options = {}) {
      if (!activeRoot || destroyed) return null;
      if (options.onlyIfUnmoved === true && userMoved) return null;
      cancelCamera();
      const mode = model?.mode || normalizeLanguageMode(currentOptions.mode);
      const target = options.target || (mode === 'bilingual' ? 'bilingual' : mode);
      const bounds = options.bounds || (target === 'bilingual'
        ? (() => {
          const english = flowBounds('english');
          const chinese = flowBounds('chinese');
          return english && chinese ? {
            left: Math.min(english.left, chinese.left),
            right: Math.max(english.right, chinese.right),
            top: Math.min(english.top, chinese.top),
            bottom: Math.max(english.bottom, chinese.bottom),
          } : null;
        })()
        : flowBounds(target));
      const viewportWidth = Number(activeRoot.clientWidth) || 0;
      const boundsWidth = Number(bounds?.right) - Number(bounds?.left);
      const svg = activeRoot.querySelector?.('.flow-graph-svg');
      const sceneWidth = Number(svg?.dataset?.flowSceneWidth);
      if (!bounds || !(viewportWidth > 0) || !(boundsWidth > 0) || !(sceneWidth > 0) || !svg) return null;

      // Recompute the base width for this viewport.  A compact scene may have
      // been first rendered while hidden (clientWidth=0); retaining that old
      // base would make the later visible fit use the wrong coordinate scale.
      const baseWidth = Math.max(sceneWidth, viewportWidth);
      const worldScaleAt100 = baseWidth / sceneWidth;
      const rawZoom = viewportWidth / (boundsWidth * worldScaleAt100) * 100;
      const minimumZoom = options.minimumZoom === 50 ? 50 : 75;
      const fittedZoom = Math.max(minimumZoom, Math.min(100, Math.floor(rawZoom)));
      viewInitialized = true;
      // Auto-fit is not a user interaction.  Preserve a caller's interaction
      // marker when fitToViewport is explicitly asked to be conservative.
      if (options.preserveUserMoved !== true) userMoved = options.userInitiated === true;
      lastMeasuredWidth = viewportWidth;
      if (options.userInitiated === true) {
        const startZoom = currentZoom;
        const startBaseWidth = Number(svg.dataset.flowBaseWidth) || sceneWidth;
        const anchor = captureCameraAnchor();
        // Fit keeps the vertical scene baseline in place, while its horizontal
        // anchor remains the current visible world center. It is not recenter.
        if (anchor) { anchor.worldY = 0; anchor.y = svg.getBoundingClientRect().top; }
        const paintFit = progress => {
          const eased = easeCamera(progress);
          svg.dataset.flowBaseWidth = String(startBaseWidth + (baseWidth - startBaseWidth) * eased);
          applyZoom(startZoom + (fittedZoom - startZoom) * eased, activeRoot, false, true, true, { anchor, continuous: true });
        };
        if (startZoom !== fittedZoom || startBaseWidth !== baseWidth) animateCamera(240, paintFit);
        else paintFit(1);
      } else {
        svg.dataset.flowBaseWidth = String(baseWidth);
        applyZoom(fittedZoom, activeRoot, false, true, true);
      }
      rememberViewState(activeRoot);
      return { language: target, zoom: fittedZoom, x: activeRoot.scrollLeft, y: activeRoot.scrollTop };
    }

    function followCurrent(paths, options = {}) {
      if (!activeRoot || destroyed) return false;
      const targets = [...new Set((paths || []).map(findPathNode).filter(Boolean))];
      if (!targets.length) return false;
      cancelCamera();
      if (options.adjustZoom === true) fitToViewport({ minimumZoom: 50 });
      const scroll = currentOptions.externalScrollElement;
      let frame = cameraViewportRect(activeRoot);
      if (!frame) return false;
      // If the whole graph is outside the visible browser/scroll-owner frame,
      // bring it back before measuring the target. This handles both directions
      // and avoids using document.body's content-sized rect as the camera.
      if (scroll) {
        const graph = activeRoot.getBoundingClientRect?.();
        if (graph) {
          if (graph.bottom <= frame.top) scroll.scrollTop += graph.bottom - frame.bottom;
          else if (graph.top >= frame.bottom) scroll.scrollTop += graph.top - frame.top;
          frame = cameraViewportRect(activeRoot);
        }
      }
      const svg = activeRoot.querySelector('.flow-graph-svg');
      const svgRect = svg?.getBoundingClientRect?.();
      const boxes = targets.map(node => node.getBoundingClientRect?.()).filter(Boolean);
      const scale = Number(activeRoot.dataset.flowScale) || currentZoom / 100;
      if (!frame || !svgRect || !(frame.bottom > frame.top) || boxes.length !== targets.length || !(scale > 0)) return false;
      const x = (frame.left + frame.right) / 2;
      const y = (frame.top + frame.bottom) / 2;
      const worldX = ((Math.min(...boxes.map(b => b.left)) + Math.max(...boxes.map(b => b.right))) / 2 - svgRect.left) / scale;
      const worldY = ((Math.min(...boxes.map(b => b.top)) + Math.max(...boxes.map(b => b.bottom))) / 2 - svgRect.top) / scale;
      const startX = (x - svgRect.left) / scale;
      const startY = (y - svgRect.top) / scale;
      const zoom = currentZoom;
      const paint = progress => applyZoom(zoom, activeRoot, false, true, false, { continuous: true, anchor: {
        x, y, worldX: startX + (worldX - startX) * easeCamera(progress),
        worldY: startY + (worldY - startY) * easeCamera(progress),
      } });
      if (options.duration > 0) animateCamera(options.duration, paint);
      else paint(1);
      userMoved = true;
      return true;
    }

    function getState() {
      const state = {
        mode: model?.mode || normalizeLanguageMode(currentOptions.mode),
        zoom: currentZoom,
        targetLanguage: lastLanguage,
        initialized: viewInitialized,
        userMoved,
      };
      if (currentOptions.externalVerticalScroll === true || currentOptions.externalScrollElement) {
        const left = Number(activeRoot?.scrollLeft);
        const externalTop = Number(currentOptions.externalScrollElement?.scrollTop);
        state.scrollLeft = Number.isFinite(left) ? left : storedScrollLeft;
        state.externalScrollTop = Number.isFinite(externalTop) ? externalTop : storedExternalScrollTop;
        if (verticalSceneOffset !== null) state.sceneOffsetY = verticalSceneOffset;
      }
      return state;
    }

    function rememberViewState(root = activeRoot) {
      if (root) {
        const left = Number(root.scrollLeft);
        const top = Number(root.scrollTop);
        if (Number.isFinite(left)) storedScrollLeft = left;
        if (Number.isFinite(top)) storedScrollTop = top;
      }
      const externalTop = Number(currentOptions.externalScrollElement?.scrollTop);
      if (Number.isFinite(externalTop)) storedExternalScrollTop = externalTop;
      viewStateByContainer.set(container, {
        ...getState(), scrollLeft: storedScrollLeft, scrollTop: storedScrollTop,
        externalScrollTop: storedExternalScrollTop, sceneIdentity,
        lastMeasuredWidth,
      });
    }

    function setState(state = {}) {
      cancelCamera();
      if (Number.isFinite(Number(state.sceneOffsetY))) verticalSceneOffset = Number(state.sceneOffsetY);
      if (state.mode !== undefined) currentOptions.mode = normalizeLanguageMode(state.mode);
      if (state.targetLanguage === 'english' || state.targetLanguage === 'chinese') lastLanguage = state.targetLanguage;
      if (state.zoom !== undefined) currentZoom = Number.isFinite(Number(state.zoom))
        ? Math.max(50, Math.min(150, Number(state.zoom))) : 100;
      if (state.initialized !== undefined) viewInitialized = state.initialized === true;
      if (state.userMoved !== undefined) userMoved = state.userMoved === true;
      if (Number.isFinite(Number(state.scrollLeft))) {
        storedScrollLeft = Number(state.scrollLeft);
        if (activeRoot) activeRoot.scrollLeft = storedScrollLeft;
      }
      if (Number.isFinite(Number(state.scrollTop))) {
        storedScrollTop = Number(state.scrollTop);
        if (activeRoot && currentOptions.externalVerticalScroll !== true) activeRoot.scrollTop = storedScrollTop;
      }
      if (Number.isFinite(Number(state.externalScrollTop))) {
        storedExternalScrollTop = Number(state.externalScrollTop);
        if (currentOptions.externalScrollElement) currentOptions.externalScrollElement.scrollTop = storedExternalScrollTop;
      }
      render(currentOptions);
      return getState();
    }

    function setMode(mode) {
      cancelCamera();
      const normalized = normalizeLanguageMode(mode);
      const changed = normalized !== currentOptions.mode;
      if (normalized !== 'bilingual') lastLanguage = normalized;
      currentOptions = { ...currentOptions, mode: normalized };
      saveLanguageMode(normalized);
      render(currentOptions);
      currentOptions.onModeChange?.(normalized, controller);
      if (changed && !viewportHost.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches) {
        activeRoot?.querySelector?.('.flow-graph-svg')?.animate?.(
          [{ opacity: .65 }, { opacity: 1 }],
          { duration: 120, easing: 'cubic-bezier(.2,.8,.2,1)' },
        );
      }
      return normalized;
    }

  function rootIdentity(options = {}) {
    const explicit = options.rootIdentity ?? options.sentenceRootIdentity;
    if (explicit != null && explicit !== '') return String(explicit);
    const root = options.row || options.root || options.sentenceRoot;
    const { physical, key, index, id } = rowIdentity(root && typeof root === 'object' ? root : options);
    return physical || key || index !== null || id ? compositeKey(physical, key, index, id) : '';
  }

  // Identity deliberately excludes the translated Chinese text. Translation
  // hydration must update highlights/content in place, not reset the user's
  // viewport. The English/source serialization is canonical for the scene;
  // the exact root row identity separates duplicate English sentences.
  function modelSceneIdentity(value, options = {}) {
    const explicit = options.sentenceIdentity;
    const english = value?.english ? serialize(value.english) : '';
    const root = explicit == null || explicit === '' ? rootIdentity(options) : String(explicit);
    // Keep a useful discriminator even for synthetic callers that omit row
    // metadata; the canonical English text remains the primary identity.
    return compositeKey(root || String(options.kind || ''), english);
  }

  // A rebuilt sentence owns the viewport.  Row identity belongs to the
  // highlight layer and must not make an otherwise unchanged sentence look
  // like a new scene.  Callers that have a stronger sentence key (for
  // example a registry/layout identity) may provide it explicitly.
  function sentenceSceneIdentity(model, options = {}) {
    // `sceneIdentity` is an internal persisted snapshot used to compare the
    // previous render; treating it as an input override would make every
    // subsequent sentence inherit the old identity.  Only an explicit caller
    // sentence key may override the reconstructed model identity.
    const explicit = options.sentenceIdentity;
    return explicit == null || explicit === ''
      ? modelSceneIdentity(model, options)
      : String(explicit);
  }

    function resetView() {
      viewInitialized = false;
      userMoved = false;
      render({ ...currentOptions, resetView: false });
      return getState();
    }

    function makeControls() {
      const controls = documentLike.createElement('div');
      controls.className = 'pt-flow-controls'; controls.setAttribute('role', 'group'); controls.setAttribute('aria-label', '流程图语言');
      const button = documentLike.createElement('button');
      button.type = 'button'; button.className = 'pt-flow-control'; button.dataset.action = 'toggle-bilingual';
      button.dataset.languageMode = model.mode === 'bilingual' ? 'chinese' : 'bilingual';
      button.textContent = '⇄'; button.setAttribute('aria-label', '双语对照'); button.title = '双语对照';
      button.setAttribute('aria-pressed', String(model.mode === 'bilingual'));
      button.addEventListener('click', (event) => { event.stopPropagation?.(); setMode(button.dataset.languageMode); });
      controls.append(button);
      return controls;
    }

    function makeRecenterButton() {
      const button = documentLike.createElement('button');
      button.type = 'button'; button.className = 'pt-flow-control pt-flow-recenter'; button.dataset.action = 'recenter'; button.title = '回到当前语言树中心';
      button.setAttribute('aria-label', '回到当前语言树中心'); button.textContent = '⌾';
      button.addEventListener('click', (event) => { event.stopPropagation?.(); centerLanguage(lastLanguage, true); });
      return button;
    }

    // Return the part of the graph that is actually visible on screen.  The
    // external scroll owner is often document.body; its border box describes
    // the whole document and can be much taller than the browser viewport.
    // Treating that box as the camera frame makes auto-follow aim at the
    // document's content center instead of the visible graph center.
    function cameraViewportRect(root = activeRoot) {
      const viewportRect = root?.getBoundingClientRect?.();
      if (!viewportRect) return null;
      const externalRect = currentOptions.externalScrollElement?.getBoundingClientRect?.() || viewportRect;
      const browserViewport = viewportHost.visualViewport;
      const browserLeft = Number.isFinite(Number(browserViewport?.offsetLeft))
        ? Number(browserViewport.offsetLeft) : 0;
      const browserTop = Number.isFinite(Number(browserViewport?.offsetTop))
        ? Number(browserViewport.offsetTop) : 0;
      const browserWidth = Number(browserViewport?.width) || Number(viewportHost.innerWidth) || Infinity;
      const browserHeight = Number(browserViewport?.height) || Number(viewportHost.innerHeight) || Infinity;
      const left = Math.max(Number(viewportRect.left), Number(externalRect.left), browserLeft);
      const right = Math.min(Number(viewportRect.right), Number(externalRect.right), browserLeft + browserWidth);
      const top = Math.max(Number(viewportRect.top), Number(externalRect.top), browserTop);
      const bottom = Math.min(Number(viewportRect.bottom), Number(externalRect.bottom), browserTop + browserHeight);
      return right > left && bottom > top ? { left, right, top, bottom } : null;
    }

    function captureCameraAnchor(point, root = activeRoot) {
      const svg = root?.querySelector?.('.flow-graph-svg');
      const clippingRect = cameraViewportRect(root);
      const svgRect = svg?.getBoundingClientRect?.();
      const scale = Number(root?.dataset.flowScale) || currentZoom / 100;
      if (!clippingRect || !svgRect || !(scale > 0)) return null;
      const { left, right, top, bottom } = clippingRect;
      const x = Number.isFinite(point?.x) ? Math.max(left, Math.min(right, point.x)) : (left + right) / 2;
      const y = Number.isFinite(point?.y) ? Math.max(top, Math.min(bottom, point.y)) : (top + bottom) / 2;
      return { x, y, worldX: (x - svgRect.left) / scale, worldY: (y - svgRect.top) / scale };
    }

    function changeZoom(value, options = {}) {
      cancelCamera();
      const target = snapZoom(value);
      const anchor = captureCameraAnchor(options.point);
      const start = currentZoom;
      if (options.animate === true && target !== start) {
        animateCamera(240, progress => applyZoom(start + (target - start) * easeCamera(progress), activeRoot, true, true, false, { anchor, continuous: true }));
        if (cameraAnimation) cameraAnimation.zoomTarget = target;
      } else applyZoom(target, activeRoot, true, true, false, { anchor });
      return target;
    }

    function applyZoom(value, root = activeRoot, markUserMoved = false, exact = false, preserveVertical = false, cameraOptions = {}) {
      const numericZoom = Number(value);
      const nextZoom = exact && Number.isFinite(numericZoom)
        ? Math.max(50, Math.min(150, cameraOptions.continuous ? numericZoom : Math.round(numericZoom)))
        : snapZoom(value);
      if (markUserMoved) {
        viewInitialized = true;
        userMoved = true;
      }
      if (!root) { currentZoom = nextZoom; return nextZoom; }
      const svg = root.querySelector?.('.flow-graph-svg');
      const oldZoom = currentZoom;
      const visibleAnchor = cameraOptions.anchor || (markUserMoved && !preserveVertical && nextZoom !== oldZoom ? captureCameraAnchor(null, root) : null);
      const nextLeft = nextZoom === oldZoom
        ? (Number(root.scrollLeft) || 0)
        : zoomScrollPosition(root.scrollLeft, root.clientWidth, oldZoom, nextZoom);
      const nextTop = preserveVertical || nextZoom === oldZoom ? (Number(root.scrollTop) || 0)
        : zoomScrollPosition(root.scrollTop, root.clientHeight, oldZoom, nextZoom);
      currentZoom = nextZoom;
      root.dataset.zoom = String(nextZoom);
      const sceneWidth = Number(svg?.dataset?.flowSceneWidth);
      if (svg && Number.isFinite(sceneWidth)) {
        let baseWidth = Number(svg.dataset.flowBaseWidth);
        if (!Number.isFinite(baseWidth)) {
          baseWidth = Math.max(sceneWidth, Number(root.clientWidth) || 0);
          svg.dataset.flowBaseWidth = String(baseWidth);
        }
        svg.style?.setProperty('--pt-flow-scene-width', `${baseWidth * nextZoom / 100}px`);
        root.dataset.flowScale = String((baseWidth / sceneWidth) * nextZoom / 100);
      }
      const graph = root.parentNode;
      const sceneHeight = Number(svg?.dataset?.flowSceneHeight);
      const flowScale = Number(root.dataset.flowScale);
      let scaledSceneHeight = Number.isFinite(sceneHeight) && Number.isFinite(flowScale)
        ? sceneHeight * flowScale : 0;
      if (currentOptions.externalVerticalScroll === true && svg) {
        // Start the tree immediately below the complete sentence. The upper
        // canvas margin remains available through drag offset, not visible whitespace.
        if (verticalSceneOffset === null) verticalSceneOffset = -Number(svg.dataset.flowMarginY || 0);
        const offset = verticalSceneOffset * flowScale;
        svg.style.transform = `translateY(${offset}px)`;
        scaledSceneHeight = Math.max(0, scaledSceneHeight + offset);
      }
      if (currentOptions.externalVerticalScroll === true && graph) {
        graph.style?.setProperty?.('--pt-flow-scene-height', `${scaledSceneHeight}px`);
      }
      if (typeof currentOptions.onSceneHeight === 'function') currentOptions.onSceneHeight(scaledSceneHeight);
      root.scrollLeft = nextLeft;
      root.scrollTop = nextTop;
      if (visibleAnchor && flowScale > 0) {
        // Measure after layout and scene-height callbacks: the body can clamp
        // its scrollTop as the scaled scene shrinks. Correct in screen space.
        for (let pass = 0; pass < 2; pass += 1) {
          const rect = svg.getBoundingClientRect?.();
          if (!rect) break;
          const dx = rect.left + visibleAnchor.worldX * flowScale - visibleAnchor.x;
          const dy = rect.top + visibleAnchor.worldY * flowScale - visibleAnchor.y;
          root.scrollLeft += dx;
          if (Math.abs(dy) < .01) break;
          if (currentOptions.externalVerticalScroll === true) {
            verticalSceneOffset -= dy / flowScale;
            svg.style.transform = `translateY(${verticalSceneOffset * flowScale}px)`;
            scaledSceneHeight = Math.max(0, (sceneHeight + verticalSceneOffset) * flowScale);
            graph?.style?.setProperty?.('--pt-flow-scene-height', `${scaledSceneHeight}px`);
            if (typeof currentOptions.onSceneHeight === 'function') currentOptions.onSceneHeight(scaledSceneHeight);
          } else root.scrollTop += dy;
        }
      }
      const zoomControls = root.querySelector?.('.pt-flow-zoom');
      const slider = root.querySelector?.('[data-flow-zoom]') || zoomControls?.querySelector?.('input') || activeZoomSlider;
      const output = root.querySelector?.('[data-flow-zoom-value]') || zoomControls?.querySelector?.('output') || activeZoomOutput;
      if (slider) slider.value = String(nextZoom);
      if (output) output.textContent = `${Math.round(nextZoom)}%`;
      rememberViewState();
      return nextZoom;
    }

    function makeZoomControls(root) {
      zoomControlsCleanup();
      const controls = documentLike.createElement('div');
      controls.className = 'pt-flow-zoom';
      controls.setAttribute('role', 'group'); controls.setAttribute('aria-label', '流程图视图');
      const button = (action, label, title, handler) => {
        const element = documentLike.createElement('button');
        element.type = 'button'; element.className = 'pt-flow-control'; element.dataset.action = action;
        element.textContent = label; element.title = title; element.setAttribute('aria-label', title);
        element.addEventListener('click', event => { event.stopPropagation?.(); handler(); });
        return element;
      };
      const output = button('reset-zoom', `${currentZoom}%`, '恢复 100%（Alt＋滚轮缩放）', () => changeZoom(100, { animate: true }));
      output.dataset.flowZoomValue = 'true';
      const slider = documentLike.createElement('input');
      slider.type = 'range'; slider.min = '50'; slider.max = '150'; slider.step = '1'; slider.value = String(currentZoom);
      slider.dataset.flowZoom = 'true'; slider.title = '拖动调整缩放（50–150%）'; slider.setAttribute('aria-label', slider.title);
      slider.addEventListener('input', event => { event.stopPropagation?.(); changeZoom(Number(event.target.value)); });
      const selector = documentLike.createElement('div');
      selector.className = 'pt-flow-zoom-selector';
      const drawer = documentLike.createElement('div');
      drawer.className = 'pt-flow-zoom-drawer';
      drawer.append(slider);
      selector.append(output, drawer);
      let hideTimer = null;
      let idleTimer = null;
      let operationSession = false;
      let hovered = false;
      let focused = false;
      let dragPointerId = null;
      const cancelHide = () => {
        if (hideTimer !== null) (viewportHost.clearTimeout || clearTimeout)(hideTimer);
        hideTimer = null;
      };
      const cancelIdle = () => {
        if (idleTimer !== null) (viewportHost.clearTimeout || clearTimeout)(idleTimer);
        idleTimer = null;
      };
      const setOpen = (open, immediate = false) => {
        cancelHide();
        if (!open) cancelIdle();
        selector.classList[immediate ? 'add' : 'remove']('is-immediate-close');
        selector.classList[open ? 'add' : 'remove']('is-open');
        output.setAttribute('aria-expanded', String(open));
        slider.tabIndex = open ? 0 : -1;
      };
      const scheduleIdle = () => {
        cancelIdle();
        if (!operationSession || dragPointerId !== null) return;
        idleTimer = (viewportHost.setTimeout || setTimeout)(() => {
          idleTimer = null;
          // A completed pointer operation may expire even while the range
          // still owns focus or the stationary pointer remains over it.
          if (dragPointerId === null) setOpen(false);
        }, 1000);
      };
      const scheduleHide = () => {
        cancelHide();
        if (hovered || focused || dragPointerId !== null) return;
        hideTimer = (viewportHost.setTimeout || setTimeout)(() => {
          hideTimer = null;
          if (!hovered && !focused && dragPointerId === null) setOpen(false);
        }, 240);
      };
      selector.addEventListener('pointerenter', () => { hovered = true; setOpen(true); scheduleIdle(); });
      selector.addEventListener('pointerleave', () => { hovered = false; scheduleHide(); });
      selector.addEventListener('focusin', () => { focused = true; setOpen(true); });
      selector.addEventListener('focusout', event => {
        focused = Boolean(selector.contains?.(event.relatedTarget));
        scheduleHide();
      });
      slider.addEventListener('pointerdown', event => {
        cancelCamera();
        operationSession = true;
        cancelIdle();
        dragPointerId = event.pointerId ?? 1;
        setOpen(true);
        slider.setPointerCapture?.(dragPointerId);
      });
      const finishDrag = event => {
        if (dragPointerId === null || (event.pointerId !== undefined && event.pointerId !== dragPointerId)) return;
        const pointerId = dragPointerId;
        dragPointerId = null;
        if (event.type !== 'lostpointercapture' && slider.hasPointerCapture?.(pointerId)) slider.releasePointerCapture?.(pointerId);
        scheduleHide();
        scheduleIdle();
      };
      slider.addEventListener('pointermove', scheduleIdle);
      slider.addEventListener('input', () => { operationSession = true; setOpen(true); scheduleIdle(); });
      slider.addEventListener('keydown', event => {
        if (!['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown', 'Home', 'End', 'PageUp', 'PageDown'].includes(event.key)) return;
        operationSession = true;
        setOpen(true);
        scheduleIdle();
      });
      ['pointerup', 'pointercancel', 'lostpointercapture'].forEach(type => slider.addEventListener(type, finishDrag));
      selector.addEventListener('keydown', event => {
        if (event.key !== 'Escape') return;
        event.preventDefault?.(); event.stopPropagation?.();
        if (dragPointerId !== null) finishDrag({ pointerId: dragPointerId });
        if (documentLike.activeElement === slider) output.focus?.();
        setOpen(false, true);
      });
      setOpen(false);
      zoomControlsCleanup = () => { cancelHide(); cancelIdle(); };
      activeZoomSlider = slider;
      activeZoomOutput = output;
      controls.append(button('zoom-out', '−', '缩小（Alt＋滚轮缩放）', () => changeZoom((cameraAnimation?.zoomTarget ?? currentZoom) - (currentOptions.zoomStep || 5), { animate: true })), selector,
        button('zoom-in', '+', '放大（Alt＋滚轮缩放）', () => changeZoom((cameraAnimation?.zoomTarget ?? currentZoom) + (currentOptions.zoomStep || 5), { animate: true })),
        button('fit-width', '⛶', '适应宽度', () => fitToViewport({ userInitiated: true })), makeRecenterButton());
      return controls;
    }

    function removeTemplateHint() {
      if (templateHintTimer !== null) {
        (viewportHost.clearTimeout || clearTimeout)(templateHintTimer);
        templateHintTimer = null;
      }
      activeTemplateHint?.remove?.();
      activeTemplateHint = null;
    }

    function cancelTemplateHover() {
      if (templateHoverTimer !== null) {
        (viewportHost.clearTimeout || clearTimeout)(templateHoverTimer);
        templateHoverTimer = null;
      }
      hoveredTemplateNode = null;
      container.querySelectorAll('.pt-flow-node.is-hovered').forEach(node => node.classList.remove('is-hovered'));
    }

    function showTemplateHint(templateName, color, event, anchor) {
      if (currentOptions.showTemplateHints === false) return;
      if (!templateName) return;
      const portal = documentLike.body && typeof documentLike.body.append === 'function'
        ? documentLike.body : activeOverlay;
      if (!portal) return;
      removeTemplateHint();
      const hint = documentLike.createElement('div');
      hint.className = 'pt-flow-template-hint';
      portal.append(hint);
      activeTemplateHint = hint;
      hint.textContent = templateName;
      hint.style.position = 'fixed';
      hint.style.pointerEvents = 'none';
      hint.style.opacity = '1';
      hint.style?.setProperty?.('--pt-flow-template-color', color || 'var(--pt-flow-accent)');
      const graphStyle = viewportHost.getComputedStyle?.(container.querySelector?.('.pt-flow-graph'));
      ['--pt-flow-card', '--pt-flow-fg', '--pt-flow-accent'].forEach((property) => {
        const value = graphStyle?.getPropertyValue?.(property)?.trim();
        if (value) hint.style?.setProperty?.(property, value);
      });
      positionTemplateHint(hint, event, anchor, portal);
      hint.classList.add('is-visible');
      if (reducedCameraMotion()) hint.style.animation = 'none';
      hint.addEventListener?.('animationend', () => {
        if (activeTemplateHint === hint) removeTemplateHint();
      }, { once: true });
      templateHintTimer = (viewportHost.setTimeout || setTimeout)(() => {
        if (activeTemplateHint === hint) removeTemplateHint();
      }, 1550);
      templateHintTimer?.unref?.();
    }

    function positionTemplateHint(hint, event, anchor, portal = hint.parentNode) {
      if (!hint || !portal) return;
      const bounds = portal === documentLike.body ? null : portal.getBoundingClientRect?.();
      const viewportWidth = Number(viewportHost.innerWidth) || Number(documentLike.body?.clientWidth) || 0;
      const viewportHeight = Number(viewportHost.innerHeight) || Number(documentLike.body?.clientHeight) || 0;
      const eventLeft = Number(event?.clientX);
      const eventTop = Number(event?.clientY);
      const anchorBounds = anchor?.getBoundingClientRect?.();
      const anchorLeft = Number(anchorBounds?.left) + Number(anchorBounds?.width || 0) / 2;
      const anchorTop = Number(anchorBounds?.top) - 8;
      const left = Number.isFinite(eventLeft) ? eventLeft - Number(bounds?.left || 0)
        : (Number.isFinite(anchorLeft) ? anchorLeft - Number(bounds?.left || 0) : (viewportWidth ? viewportWidth / 2 : 50));
      const top = Number.isFinite(eventTop) ? eventTop - Number(bounds?.top || 0) - 8
        : (Number.isFinite(anchorTop) ? anchorTop - Number(bounds?.top || 0) : (viewportHeight ? viewportHeight / 2 : 50));
      const width = bounds ? Number(bounds.width) : viewportWidth;
      hint.style.left = width ? `${Math.max(8, Math.min(width - 8, left))}px` : '50%';
      hint.style.top = `${Math.max(28, top)}px`;
    }

    function scheduleTemplateHint(templateName, color, event, anchor) {
      if (!templateName || destroyed) return;
      cancelTemplateHover();
      hoveredTemplateNode = anchor;
      const pair = model.leaves.find(entry => entry[anchor?.dataset.flowLanguage]?.path === anchor?.dataset.flowPath);
      container.querySelectorAll('.pt-flow-node').forEach(node => {
        const counterpart = pair?.[node.dataset.flowLanguage];
        if (node === anchor || (counterpart && counterpart.path === node.dataset.flowPath)) node.classList.add('is-hovered');
      });
      removeTemplateHint();
      templateHoverTimer = (viewportHost.setTimeout || setTimeout)(() => {
        templateHoverTimer = null;
        if (!destroyed && hoveredTemplateNode === anchor && anchor?.parentNode) {
          showTemplateHint(templateName, color, event, anchor);
        }
      }, currentOptions.tooltipDelay ?? 250);
      templateHoverTimer?.unref?.();
    }

    function renderSvgScene(root, languageFlows) {
      if (!languageFlows.length || !documentLike?.createElement) return null;
      const childColors = new Map();
      languageFlows.forEach(({ flow }) => (flow.nodes || []).forEach(record => {
        const parent = record.templateToken;
        if (!childColors.has(parent)) childColors.set(parent, new Map());
        const colors = childColors.get(parent);
        (record.templateOwners || []).forEach(owner => {
          const identity = owner?.row || owner?.token;
          if (owner?.token && (owner.row || owner.token !== parent) && !colors.has(identity)) {
            const index = colors.size;
            const color = index < TEMPLATE_COLORS.length - 1
              ? templateColor((record.templateIndex ?? 0) + index + 1)
              : `hsl(${((index * 137.508 + (record.templateIndex ?? 0) * 31) % 360).toFixed(2)} 42% 61%)`;
            colors.set(identity, color);
          }
        });
      }));
      const svgElement = (name) => documentLike.createElementNS
        ? documentLike.createElementNS('http://www.w3.org/2000/svg', name)
        : documentLike.createElement(name);
      const layoutOptions = flowLayoutSettings(currentOptions);
      // Keep a full curve reach and a readable lane even for one-line nodes.
      const NODE_GAP = layoutOptions.branchVerticalGap;
      const BRANCH_GAP = layoutOptions.branchHorizontalGap;
      const FORK_GAP = NODE_GAP + 4;
      // Respect explicit layout widths. Fitting the camera handles narrow
      // panels; a second hidden cap made the settings appear unresponsive.
      const NODE_MAX_WIDTH = layoutOptions.nodeMaxWidth;
      const BRANCH_LEAF_MAX_WIDTH = layoutOptions.branchLeafMaxWidth;
      const EMPTY_WIDTH = 56;
      const NODE_MIN_WIDTH = 44;
      const NODE_HORIZONTAL_PADDING = 24;
      const FONT_SIZE = flowFontSize(currentOptions);
      const LINE_HEIGHT = FONT_SIZE + 5;
      const LABEL_FONT = `${FONT_SIZE}px "IBM Plex Mono","Noto Sans SC","Consolas",monospace`;
      const measurementCanvas = documentLike.createElement('canvas');
      const measurementContext = measurementCanvas.getContext?.('2d') || null;
      if (measurementContext) measurementContext.font = LABEL_FONT;

      function measuredTextWidth(value) {
        const text = String(value ?? '');
        if (measurementContext) return measurementContext.measureText(text).width;
        return Array.from(text).reduce((width, character) => {
          if (/[^\u0000-\u00ff]/u.test(character)) return width + FONT_SIZE;
          if (character === '\t') return width + FONT_SIZE * 2.4;
          return width + FONT_SIZE * .6;
        }, 0);
      }

      function labelLines(record, maxWidth) {
        const label = record.type === 'token' ? `⟦${record.node.value}⟧` : String(record.node.value || '[空]');
        const contentMaxWidth = Math.max(1, maxWidth - NODE_HORIZONTAL_PADDING);
        const lines = [];
        String(label).split(/\r?\n/).forEach((line) => {
          if (!line) { lines.push(''); return; }
          let current = '';
          Array.from(line).forEach((character) => {
            const candidate = current + character;
            if (current && measuredTextWidth(candidate) > contentMaxWidth) {
              lines.push(current);
              current = character;
            } else current = candidate;
          });
          lines.push(current);
        });
        const normalized = lines.length ? lines : [''];
        const naturalWidth = Math.max(0, ...String(label).split(/\r?\n/).map(measuredTextWidth));
        return {
          lines: normalized,
          width: Math.max(NODE_MIN_WIDTH, Math.min(maxWidth, naturalWidth + NODE_HORIZONTAL_PADDING)),
        };
      }

      function shifted(block, dx, dy) {
        block.nodes.forEach((item) => { item.x += dx; item.y += dy; });
        block.junctions.forEach((item) => { item.x += dx; item.y += dy; });
        block.edges.forEach((item) => {
          item.from.x += dx; item.from.y += dy; item.to.x += dx; item.to.y += dy;
          if (item.viaX !== undefined) item.viaX += dx;
        });
        if (block.entry) { block.entry.x += dx; block.entry.y += dy; }
        if (block.exit) { block.exit.x += dx; block.exit.y += dy; }
        return block;
      }

      function layout(record, flow) {
        if (!record) return { width: EMPTY_WIDTH, height: 0, nodes: [], junctions: [], edges: [], entry: null, exit: null };
        const node = record.node;
        if (node.type === 'text' && !String(node.value ?? '').trim()) {
          return { width: 0, height: 0, nodes: [], junctions: [], edges: [], entry: null, exit: null };
        }
        if (node.type === 'text' || node.type === 'token') {
          const maxWidth = record.path.includes('/option:') ? BRANCH_LEAF_MAX_WIDTH : NODE_MAX_WIDTH;
          const measured = labelLines(record, maxWidth);
          const lines = measured.lines;
          const width = measured.width;
          const height = Math.max(46, lines.length * LINE_HEIGHT + 20);
          return {
            width, height,
            nodes: [{ record, lines, x: width / 2, y: height / 2, width, height }],
            junctions: [], edges: [],
            entry: { x: width / 2, y: 0 }, exit: { x: width / 2, y: height },
          };
        }
        if (node.type === 'sequence') {
          const children = (node.children || []).map((child) => layout(flow.byPath.get(child.path), flow))
            .filter((child) => child.entry);
          if (!children.length) return { width: EMPTY_WIDTH, height: 0, nodes: [], junctions: [], edges: [], entry: null, exit: null };
          const width = Math.max(...children.map((child) => child.width));
          const result = { width, height: 0, nodes: [], junctions: [], edges: [], entry: null, exit: null };
          let previous = null;
          children.forEach((child, index) => {
            const spacing = index
              ? Math.max(NODE_GAP, Math.ceil(Math.max(previous?.height || 0, child.height) * 0.12))
              : 0;
            const y = result.height + spacing;
            shifted(child, (width - child.width) / 2, y);
            result.nodes.push(...child.nodes); result.junctions.push(...child.junctions); result.edges.push(...child.edges);
            if (previous) result.edges.push({ from: { ...previous }, to: { ...child.entry } });
            result.entry ||= { ...child.entry };
            result.exit = { ...child.exit };
            result.height = y + child.height;
            previous = child.exit;
          });
          return result;
        }

        const options = (node.options || []).map((option) => layout(flow.byPath.get(option.path), flow));
        if (!options.length) options.push(layout(null, flow));
        const contentWidth = options.reduce((sum, option) => sum + Math.max(EMPTY_WIDTH, option.width), 0)
          + BRANCH_GAP * Math.max(0, options.length - 1);
        const maxHeight = Math.max(0, ...options.map((option) => option.height));
        const fork = { x: contentWidth / 2, y: 5, kind: 'fork' };
        const merge = { x: contentWidth / 2, y: FORK_GAP + maxHeight + FORK_GAP, kind: 'merge' };
        const result = {
          width: contentWidth, height: merge.y + 5,
          nodes: [], junctions: [fork, merge], edges: [],
          entry: { x: fork.x, y: 0 }, exit: null,
        };
        let x = 0;
        options.forEach((option) => {
          const laneWidth = Math.max(EMPTY_WIDTH, option.width);
          const laneX = x + laneWidth / 2;
          if (option.entry) {
            shifted(option, x + (laneWidth - option.width) / 2, FORK_GAP);
            result.nodes.push(...option.nodes); result.junctions.push(...option.junctions); result.edges.push(...option.edges);
            result.edges.push({ from: { x: fork.x, y: fork.y + 5 }, to: { ...option.entry } });
            result.edges.push({ from: { ...option.exit }, to: { x: merge.x, y: merge.y - 5 } });
          } else {
            result.edges.push({ from: { x: fork.x, y: fork.y + 5 }, to: { x: merge.x, y: merge.y - 5 }, viaX: laneX });
          }
          x += laneWidth + BRANCH_GAP;
        });
        result.exit = { x: merge.x, y: result.height };
        return result;
      }

      const viewportWidth = Number(container.clientWidth) || Number(root.clientWidth) || 0;
      const viewportHeight = Number(currentOptions.externalScrollElement?.clientHeight)
        || Number(container.clientHeight) || Number(root.clientHeight) || 0;
      // At minimum manual zoom, every edge still has half a visible viewport
      // beyond it so that dragging can bring that edge to the viewport center.
      const canvasMarginX = Math.max(320, Math.ceil(viewportWidth));
      const canvasMarginY = Math.max(260, Math.ceil(viewportHeight));
      const labelHeight = 24;
      const treeGap = 56;
      const stacked = languageFlows.length > 1 && viewportWidth > 0 && viewportWidth < 760;
      const layouts = languageFlows.map(({ language, flow }) => ({ language, scene: layout(flow.byPath.get('root'), flow) }));
      const widest = Math.max(1, ...layouts.map(item => item.scene.width));
      let nextX = canvasMarginX;
      let nextY = canvasMarginY;
      const scenes = layouts.map(({ language, scene }) => {
        const x = stacked ? canvasMarginX + (widest - scene.width) / 2 : nextX;
        const y = stacked ? nextY : canvasMarginY;
        shifted(scene, x, y + labelHeight);
        const item = { language, scene, centerX: x + scene.width / 2, labelY: y + 12, centerY: y + labelHeight + scene.height / 2 };
        nextX += scene.width + treeGap;
        nextY += scene.height + labelHeight + treeGap;
        return item;
      });
      const contentWidth = stacked ? widest + canvasMarginX * 2 : Math.max(1, nextX - treeGap + canvasMarginX);
      const contentHeight = stacked ? nextY - treeGap + canvasMarginY
        : Math.max(...scenes.map(item => item.scene.height), 1) + canvasMarginY * 2 + labelHeight;
      if (scenes.some((item) => !flowSceneGeometryValid(item.scene, contentWidth, contentHeight, 0))) {
        throw new Error('flow scene geometry invariant violated');
      }
      const svg = svgElement('svg');
      svg.classList?.add('flow-graph-svg');
      if (!svg.classList) svg.setAttribute('class', 'flow-graph-svg');
      svg.setAttribute('viewBox', `0 0 ${Math.ceil(contentWidth)} ${Math.ceil(contentHeight)}`);
      svg.setAttribute('width', String(Math.ceil(contentWidth)));
      svg.setAttribute('height', String(Math.ceil(contentHeight)));
      svg.dataset.flowSceneWidth = String(Math.ceil(contentWidth));
      svg.dataset.flowSceneHeight = String(Math.ceil(contentHeight));
      svg.dataset.flowMarginY = String(canvasMarginY);
      svg.style?.setProperty?.('--pt-flow-scene-width', `${Math.ceil(contentWidth)}px`);
      svg.setAttribute('role', 'img');
      svg.setAttribute('aria-label', model.mode === 'bilingual' ? 'Ink 中英对照分支结构图' : `Ink ${model.mode === 'chinese' ? '中文' : '英文'}分支结构图`);
      svg.dataset.flowDirection = 'top-to-bottom';
      svg.dataset.flowLanes = stacked ? 'stacked' : 'side-by-side';

      scenes.forEach(({ language, scene }) => {
        const prefix = language === 'chinese' ? 'chinese' : 'english';
        const nodes = scene.nodes || [];
        if (!nodes.length) return;
        root.dataset[`${prefix}Left`] = String(Math.min(...nodes.map(point => point.x - point.width / 2)));
        root.dataset[`${prefix}Right`] = String(Math.max(...nodes.map(point => point.x + point.width / 2)));
        root.dataset[`${prefix}Top`] = String(Math.min(...nodes.map(point => point.y - point.height / 2)));
        root.dataset[`${prefix}Bottom`] = String(Math.max(...nodes.map(point => point.y + point.height / 2)));
      });

      const defs = svgElement('defs');
      const marker = svgElement('marker');
      const markerId = `pt-flow-arrow-${++markerSerial}`;
      marker.setAttribute('id', markerId); marker.setAttribute('markerWidth', '7'); marker.setAttribute('markerHeight', '7');
      marker.setAttribute('markerUnits', 'userSpaceOnUse');
      marker.setAttribute('refX', '6'); marker.setAttribute('refY', '3.5'); marker.setAttribute('orient', 'auto');
      const arrow = svgElement('path'); arrow.setAttribute('d', 'M0,0 L7,3.5 L0,7 z'); arrow.setAttribute('fill', 'context-stroke');
      marker.append(arrow); defs.append(marker); svg.append(defs);
      scenes.forEach(({ language, scene, centerX, centerY, labelY }) => {
       const treeLayer = svgElement('g'); treeLayer.classList?.add('flow-language-tree'); treeLayer.dataset.flowLanguage = language;
       pathNodeIndex.set(`${language}:root`, treeLayer);
       const label = svgElement('text'); label.classList?.add('flow-language-label'); label.dataset.flowLanguage = language;
       label.setAttribute('x', String(centerX)); label.setAttribute('y', String(labelY)); label.setAttribute('text-anchor', 'middle');
       label.textContent = language === 'chinese' ? '中文' : 'ENGLISH';
       const edgeLayer = svgElement('g'); edgeLayer.classList?.add('edgePaths');
       const nodeLayer = svgElement('g'); nodeLayer.classList?.add('nodes');
       treeLayer.append(label, edgeLayer, nodeLayer); svg.append(treeLayer);
       root.dataset[language === 'chinese' ? 'chineseCenterX' : 'englishCenterX'] = String(centerX);
       root.dataset[language === 'chinese' ? 'chineseCenterY' : 'englishCenterY'] = String(centerY);
       const curveReach = (startY, endY) => Math.max(6, Math.min(36, (endY - startY) * 0.45));
       const smoothEdgePath = (from, to, viaX) => {
        if (viaX === undefined) {
          const reach = curveReach(from.y, to.y);
          return `M ${from.x} ${from.y} C ${from.x} ${from.y + reach}, ${to.x} ${to.y - reach}, ${to.x} ${to.y}`;
        }
        const middleY = (from.y + to.y) / 2;
        const upperReach = curveReach(from.y, middleY);
        const lowerReach = curveReach(middleY, to.y);
        return `M ${from.x} ${from.y} C ${from.x} ${from.y + upperReach}, ${viaX} ${middleY - upperReach}, ${viaX} ${middleY} C ${viaX} ${middleY + lowerReach}, ${to.x} ${to.y - lowerReach}, ${to.x} ${to.y}`;
       };
       scene.edges.forEach(({ from, to, viaX }) => {
       const path = svgElement('path'); path.classList?.add('edgePath');
       path.setAttribute('marker-end', `url(#${markerId})`);
        path.setAttribute('d', smoothEdgePath(from, to, viaX));
        edgeLayer.append(path);
        if (viaX !== undefined) {
          const empty = svgElement('text'); empty.classList?.add('flow-empty-branch');
          empty.textContent = '∅'; empty.setAttribute('x', String(viaX + 8));
          empty.setAttribute('y', String((from.y + to.y) / 2));
          nodeLayer.append(empty);
        }
       });
       const pointKey = point => `${Math.round(point.x * 100)}:${Math.round(point.y * 100)}`;
       const anchors = new Map();
       scene.junctions.forEach((point) => {
        const circle = svgElement('circle'); circle.classList?.add('junction');
        if (point.kind === 'fork') circle.classList?.add('fork');
        if (point.kind === 'merge') circle.classList?.add('merge');
        circle.dataset.flowJunction = point.kind;
        circle.setAttribute('cx', String(point.x)); circle.setAttribute('cy', String(point.y)); circle.setAttribute('r', '2.5');
        anchors.set(pointKey(point), circle);
        // Layout ports sit 5px above/below the junction center. Their
        // coordinates remain stable even though the visual dot is smaller.
        anchors.set(pointKey({ x: point.x, y: point.y - 5 }), circle);
        anchors.set(pointKey({ x: point.x, y: point.y + 5 }), circle);
        nodeLayer.append(circle);
       });
       // Index node endpoints once. The old per-node edge scan made SVG
       // construction O(nodes * edges), which dominates large leaf graphs.
       const nearbyAnchorsByEndpoint = new Map();
       const addNearbyAnchor = (endpoint, anchor) => {
         const key = pointKey(endpoint);
         const nearby = nearbyAnchorsByEndpoint.get(key);
         if (nearby) nearby.add(anchor);
         else nearbyAnchorsByEndpoint.set(key, new Set([anchor]));
       };
       scene.edges.forEach(edge => {
         const fromAnchor = anchors.get(pointKey(edge.from));
         const toAnchor = anchors.get(pointKey(edge.to));
         // Only one endpoint is usually a junction: node ↔ junction. Keep
         // either direction when present, matching the previous edge scan.
         if (toAnchor) addNearbyAnchor(edge.from, toAnchor);
         if (fromAnchor) addNearbyAnchor(edge.to, fromAnchor);
       });
       scene.nodes.forEach((point) => {
        const group = svgElement('g'); group.classList?.add('pt-flow-node', 'node', 'graph-text-node');
        group.dataset.flowPath = point.record.path; group.dataset.nodePath = point.record.path; group.dataset.flowType = point.record.type; group.dataset.flowLanguage = language;
        pathNodeIndex.set(`${language}:${point.record.path}`, group);
        group.dataset.flowRaw = point.record.raw; group.setAttribute('role', 'treeitem');
        if (point.record.type === 'token') {
          group.dataset.flowToken = point.record.node.value;
          group.style?.setProperty('--pt-flow-token-color', tokenColor(point.record.node.value).css);
        }
        if (point.record.templateToken) {
          group.dataset.flowTemplate = point.record.templateToken;
          group.dataset.flowTemplateNumber = String((point.record.templateIndex ?? 0) + 1);
          group.dataset.flowTemplateColor = point.record.templateColor || templateColor(point.record.templateIndex);
          group.style?.setProperty('--pt-flow-template-color', group.dataset.flowTemplateColor);
        }
        const rect = svgElement('rect');
        rect.setAttribute('x', String(point.x - point.width / 2)); rect.setAttribute('y', String(point.y - point.height / 2));
        rect.setAttribute('width', String(point.width)); rect.setAttribute('height', String(point.height));
        rect.setAttribute('rx', '7');
        group.append(rect);
        const ends = new Set([
          pointKey({ x: point.x, y: point.y - point.height / 2 }),
          pointKey({ x: point.x, y: point.y + point.height / 2 }),
        ]);
        const nearbyAnchors = new Set();
        ends.forEach(endpoint => {
          for (const anchor of nearbyAnchorsByEndpoint.get(endpoint) || []) nearbyAnchors.add(anchor);
        });
        const owners = Array.isArray(point.record.templateOwners) ? point.record.templateOwners : [];
        const childOwners = owners.filter((owner, index) => owner?.token && (owner.row || owner.token !== point.record.templateToken)
          && owners.findIndex(candidate => (candidate?.row || candidate?.token) === (owner.row || owner.token)) === index);
        const childOwner = childOwners.at(-1);
        if (childOwner) {
          group.dataset.flowChildTemplate = childOwner.token;
          group.dataset.flowChildColor = childColors.get(point.record.templateToken).get(childOwner.row || childOwner.token);
          group.style?.setProperty('--pt-flow-child-color', group.dataset.flowChildColor);
        }
        if (point.record.templateToken) {
          group.setAttribute('aria-label', `模板 ${group.dataset.flowTemplateNumber}：${point.record.templateToken}${childOwner ? ` / 子模板：${childOwner.token}` : ''}`);
          const badge = svgElement('text'); badge.classList?.add('flow-slot-number');
          badge.textContent = group.dataset.flowTemplateNumber;
          badge.setAttribute('x', String(point.x - point.width / 2 + 5));
          badge.setAttribute('y', String(point.y - point.height / 2 + 11));
          group.append(badge);
        }
        const text = svgElement('text'); text.classList?.add('nodeLabel'); text.setAttribute('x', String(point.x));
        text.setAttribute('y', String(point.y - ((point.lines.length - 1) * LINE_HEIGHT / 2))); text.setAttribute('text-anchor', 'middle');
        point.lines.forEach((line, index) => {
          const span = svgElement('tspan'); span.setAttribute('x', String(point.x)); span.setAttribute('dy', index ? String(LINE_HEIGHT) : '0'); span.textContent = line; text.append(span);
        });
        group.append(text);
        group.addEventListener('click', (event) => {
          if (consumePanSuppressedClick(group)) return;
          event.stopPropagation();
          if (point.record.templateToken) showTemplateHint(`${childOwner ? "母模板：" : ""}${point.record.templateToken}${childOwner ? `\n子模板：${childOwner.token}` : ""}`, group.dataset.flowTemplateColor, event, group);
        });
        if (point.record.templateToken) {
          group.addEventListener('pointerenter', (event) => {
            nearbyAnchors.forEach(anchor => anchor.classList.add('is-emphasized'));
            scheduleTemplateHint(`${childOwner ? "母模板：" : ""}${point.record.templateToken}${childOwner ? `\n子模板：${childOwner.token}` : ""}`, group.dataset.flowTemplateColor, event, group);
          });
          group.addEventListener('pointermove', (event) => {
            if (hoveredTemplateNode !== group) return;
            if (activeTemplateHint) positionTemplateHint(activeTemplateHint, event, group);
          });
          group.addEventListener('pointerleave', () => {
            nearbyAnchors.forEach(anchor => anchor.classList.remove('is-emphasized'));
            if (hoveredTemplateNode !== group) return;
            cancelTemplateHover();
            removeTemplateHint();
          });
        } else {
          group.addEventListener('pointerenter', () => nearbyAnchors.forEach(anchor => anchor.classList.add('is-emphasized')));
          group.addEventListener('pointerleave', () => nearbyAnchors.forEach(anchor => anchor.classList.remove('is-emphasized')));
        }
        nodeLayer.append(group);
       });
      });
      root.append(svg);
      return svg;
    }
    function render(nextOptions = {}) {
      if (destroyed) return controller;
      cancelCamera();
      cancelTemplateHover();
      if (activeRoot) rememberViewState(activeRoot);
      panCleanup();
      currentOptions = { ...currentOptions, ...nextOptions };
      pathNodeIndex = new Map();
      currentEntryNodes.clear();
      currentEntryRootNodes.clear();
      if (currentOptions.resetView === true) {
        viewInitialized = false;
        userMoved = false;
        currentOptions.resetView = false;
      }
      model = buildModel(currentOptions);
      const nextSceneIdentity = modelSceneIdentity(model, currentOptions);
      // Sentence transitions and translation refreshes retain the same view.
      // Only first paint or explicit reset may initialize the camera.
      const shouldInitializeView = !viewInitialized;
      sceneIdentity = nextSceneIdentity;
      const root = documentLike.createElement('div');
      root.className = 'pt-flow-graph';
      root.setAttribute('role', 'tree');
      root.dataset.mode = model.mode;
      root.dataset.theme = currentOptions.theme || initialOptions.theme || 'light';
      root.style?.setProperty?.('--pt-flow-font',`${flowFontSize(currentOptions)}px`);
      if (Number.isFinite(currentOptions.motionDuration)) root.style?.setProperty?.('--pt-motion-fast',`${currentOptions.motionDuration}ms`);
      root.style?.setProperty?.('--pt-current-weight',currentOptions.highlightBold === false ? '400' : '700');
      const strength = Math.max(0,Math.min(100,currentOptions.highlightStrength ?? 58));
      root.style?.setProperty?.('--pt-current-strength',`${strength}%`);
      if (strength === 0) root.style?.setProperty?.('--pt-current-glow','none');
      if (currentOptions.externalVerticalScroll === true) root.dataset.externalVerticalScroll = 'true';
      root.style.cursor = 'grab';
      const viewport = documentLike.createElement('div');
      viewport.className = 'pt-flow-viewport';
      viewport.style.cursor = 'grab';
      const overlay = documentLike.createElement('div');
      overlay.className = 'pt-flow-overlay';
      activeOverlay = overlay;
      const layoutOptions = flowLayoutSettings(currentOptions);
      root.style?.setProperty?.('--pt-flow-node-max-width', `${layoutOptions.nodeMaxWidth}px`);
      root.style?.setProperty?.('--pt-flow-leaf-max-width', `${layoutOptions.branchLeafMaxWidth}px`);
      root.style?.setProperty?.('--pt-flow-branch-horizontal-gap', `${layoutOptions.branchHorizontalGap}px`);
      root.style?.setProperty?.('--pt-flow-branch-vertical-gap', `${layoutOptions.branchVerticalGap}px`);
      const externalScrollElement = currentOptions.externalScrollElement;
      const pan = { pointerId: null, startX: 0, startY: 0, scrollLeft: 0, scrollTop: 0, externalScrollTop: 0, sceneOffsetY: 0, dragging: false, target: null };
      let pendingPan = null;
      const paintPan = () => {
        if (!pendingPan) return;
        const { dx, dy } = pendingPan;
        pendingPan = null;
        viewport.scrollLeft = pan.scrollLeft - dx;
        if (currentOptions.externalVerticalScroll === true) {
          verticalSceneOffset = pan.sceneOffsetY + dy / pan.scale;
          if (pan.svg) pan.svg.style.transform = `translateY(${verticalSceneOffset * pan.scale}px)`;
          pan.sceneHeight = Math.max(0, pan.baseSceneHeight + verticalSceneOffset * pan.scale);
          root.style?.setProperty?.('--pt-flow-scene-height', `${pan.sceneHeight}px`);
        } else viewport.scrollTop = pan.scrollTop - dy;
        rememberViewState(viewport);
      };
      let spacePressed = false;
      const onKeyDown = event => {
        if ((event.code === 'Space' || event.key === ' ') && !event.target?.closest?.('input,textarea,select,[contenteditable="true"]')) {
          spacePressed = true;
          if (event.target === viewport || event.target?.closest?.('.pt-flow-graph')) event.preventDefault?.();
        }
      };
      const onKeyUp = event => { if (event.code === 'Space' || event.key === ' ') spacePressed = false; };
      const onPointerDown = (event) => {
        if (event.button !== undefined && event.button !== 0 && event.button !== 1) return;
        if (event.target?.closest?.('.pt-flow-controls,.pt-flow-recenter,.pt-flow-zoom')) return;
        cancelCamera();
        pendingPan = null;
        event.preventDefault?.();
        documentLike.getSelection?.()?.removeAllRanges?.();
        cancelTemplateHover();
        removeTemplateHint();
        pan.pointerId = event.pointerId ?? 1;
        pan.startX = Number(event.clientX) || 0;
        pan.startY = Number(event.clientY) || 0;
        pan.scrollLeft = Number(viewport.scrollLeft) || 0;
        pan.scrollTop = Number(viewport.scrollTop) || 0;
        pan.externalScrollTop = Number(externalScrollElement?.scrollTop) || 0;
        pan.sceneOffsetY = verticalSceneOffset || 0;
        pan.svg = viewport.querySelector?.('.flow-graph-svg');
        pan.scale = Number(viewport.dataset.flowScale) || currentZoom / 100;
        pan.baseSceneHeight = Number(pan.svg?.dataset.flowSceneHeight || 0) * pan.scale;
        pan.dragging = false;
        pan.target = closestFlowNode(event.target);
        viewport.setPointerCapture?.(pan.pointerId);
      };
      const onPointerMove = (event) => {
        if (pan.pointerId === null || (event.pointerId !== undefined && event.pointerId !== pan.pointerId)) return;
        const dx = (Number(event.clientX) || 0) - pan.startX;
        const dy = (Number(event.clientY) || 0) - pan.startY;
        if (!pan.dragging && Math.hypot(dx, dy) < 4) return;
        pan.dragging = true;
        viewInitialized = true;
        userMoved = true;
        viewport.style.cursor = 'grabbing';
        root.classList.add('is-panning');
        pendingPan = { dx, dy };
        queueCameraPaint(paintPan);
        event.preventDefault?.();
      };
      const onScroll = () => {
        const left = Number(viewport.scrollLeft);
        const top = Number(viewport.scrollTop);
        if ((Number.isFinite(left) && left !== storedScrollLeft)
          || (currentOptions.externalVerticalScroll !== true && Number.isFinite(top) && top !== storedScrollTop)) {
          viewInitialized = true;
          userMoved = true;
        }
        rememberViewState(viewport);
      };
      const onExternalScroll = () => {
        const top = Number(externalScrollElement?.scrollTop);
        if (Number.isFinite(top) && top !== storedExternalScrollTop) {
          viewInitialized = true;
          userMoved = true;
        }
        rememberViewState(viewport);
      };
      const cleanupExternalScroll = () => {
        externalScrollElement?.removeEventListener?.('scroll', onExternalScroll);
        if (externalScrollCleanupByContainer.get(container) === cleanupExternalScroll) {
          externalScrollCleanupByContainer.delete(container);
        }
      };
      const publishPanHeight = () => {
        const anchor = captureCameraAnchor();
        if (currentOptions.externalVerticalScroll === true && Number.isFinite(pan.sceneHeight)) currentOptions.onSceneHeight?.(pan.sceneHeight);
        if (anchor && currentOptions.externalVerticalScroll === true) applyZoom(currentZoom, viewport, false, true, false, { anchor, continuous: true });
        rememberViewState(viewport);
      };
      const finishPan = (event) => {
        if (pan.pointerId === null || (event?.pointerId !== undefined && event.pointerId !== pan.pointerId)) return;
        if (pan.dragging && Number.isFinite(event?.clientX) && Number.isFinite(event?.clientY)) onPointerMove(event);
        flushCameraPaint();
        const wasDragging = pan.dragging;
        if (wasDragging && pan.target) panSuppressedTarget = pan.target;
        const releasedPointerId = pan.pointerId;
        pan.pointerId = null;
        pan.dragging = false;
        pan.target = null;
        if (event?.type !== 'lostpointercapture') viewport.releasePointerCapture?.(releasedPointerId);
        viewport.style.cursor = 'grab';
        root.classList.remove('is-panning');
        if (wasDragging) publishPanHeight();
      };
      const onWheel = event => {
        cancelCamera();
        if (!event.altKey || event.ctrlKey || event.metaKey) return;
        event.preventDefault?.();
        const unit = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? (viewport.clientHeight || 200) : 1;
        const delta = Math.max(-120, Math.min(120, Number(event.deltaY || 0) * unit));
        changeZoom(currentZoom * Math.exp(-delta * .0015 * (currentOptions.wheelZoomSensitivity || 100) / 100), { point: { x: Number(event.clientX), y: Number(event.clientY) } });
      };
      viewport.addEventListener('pointerdown', onPointerDown);
      const preventNativeDrag = event => event.preventDefault?.();
      viewport.addEventListener('dragstart', preventNativeDrag);
      viewport.addEventListener('pointermove', onPointerMove);
      viewport.addEventListener('pointerup', finishPan);
      viewport.addEventListener('pointercancel', finishPan);
      viewport.addEventListener('lostpointercapture', finishPan);
      const pointerupTarget = documentLike.defaultView || documentLike;
      pointerupTarget?.addEventListener?.('pointerup', finishPan);
      pointerupTarget?.addEventListener?.('keydown', onKeyDown);
      pointerupTarget?.addEventListener?.('keyup', onKeyUp);
      viewport.addEventListener('scroll', onScroll);
      viewport.addEventListener('wheel', onWheel, { passive: false });
      externalScrollElement?.addEventListener?.('scroll', onExternalScroll);
      if (externalScrollElement) externalScrollCleanupByContainer.set(container, cleanupExternalScroll);
      panCleanup = () => {
        root.classList.remove('is-panning');
        cancelCamera();
        pendingPan = null;
        viewport.removeEventListener?.('pointerdown', onPointerDown);
        viewport.removeEventListener?.('dragstart', preventNativeDrag);
        viewport.removeEventListener?.('pointermove', onPointerMove);
        viewport.removeEventListener?.('pointerup', finishPan);
        viewport.removeEventListener?.('pointercancel', finishPan);
        viewport.removeEventListener?.('lostpointercapture', finishPan);
        pointerupTarget?.removeEventListener?.('pointerup', finishPan);
        pointerupTarget?.removeEventListener?.('keydown', onKeyDown);
        pointerupTarget?.removeEventListener?.('keyup', onKeyUp);
        viewport.removeEventListener?.('scroll', onScroll);
        viewport.removeEventListener?.('wheel', onWheel);
        cleanupExternalScroll();
        pan.pointerId = null;
      };
      const validControlsHost = value => value && typeof value.replaceChildren === 'function';
      const standaloneControlsHost = validControlsHost(currentOptions.controlsHost) ? currentOptions.controlsHost : null;
      const languageControlsHost = validControlsHost(currentOptions.languageControlsHost)
        ? currentOptions.languageControlsHost : (standaloneControlsHost || overlay);
      const navigationControlsHost = validControlsHost(currentOptions.navigationControlsHost)
        ? currentOptions.navigationControlsHost : (standaloneControlsHost || overlay);
      const removeOwnedControls = (hostElement, controls) => {
        controls.forEach(control => removeOwnedNode(hostElement, control));
      };
      removeOwnedControls(activeLanguageControlsHost, activeLanguageControls);
      removeOwnedControls(activeNavigationControlsHost, activeNavigationControls);
      activeLanguageControlsHost = languageControlsHost;
      activeNavigationControlsHost = navigationControlsHost;
      const nextLanguageControls = makeControls();
      const nextNavigationControls = makeZoomControls(viewport);
      nextLanguageControls.classList.toggle('is-docked', languageControlsHost !== overlay);
      nextNavigationControls.classList.toggle('is-docked', navigationControlsHost !== overlay);
      if (languageControlsHost === navigationControlsHost) {
        languageControlsHost.replaceChildren(nextLanguageControls, nextNavigationControls);
      }
      else {
        languageControlsHost.replaceChildren(nextLanguageControls);
        navigationControlsHost.replaceChildren(nextNavigationControls);
      }
      activeLanguageControls = [nextLanguageControls];
      activeNavigationControls = [nextNavigationControls];
      const languages = model.mode === 'bilingual'
        ? ['english', 'chinese']
        : [model.mode];
      const languageFlows = languages.map(language => ({ language, flow: model.flows?.[language] })).filter(item => item.flow);
      if (!languageFlows.some(item => item.flow.nodes?.some(node => node.type === 'text' || node.type === 'token'))) {
        const empty = documentLike.createElement('span');
        empty.className = 'pt-flow-empty';
        empty.textContent = '等待句子数据';
        viewport.append(empty);
      } else {
        renderSvgScene(viewport, languageFlows);
      }
      root.append(viewport, overlay);
      container.replaceChildren(root);
      activeGraph = root;
      activeRoot = viewport;
      viewport.scrollLeft = storedScrollLeft;
      viewport.scrollTop = currentOptions.externalVerticalScroll === true ? 0 : storedScrollTop;
      if (externalScrollElement && Number.isFinite(storedExternalScrollTop)) externalScrollElement.scrollTop = storedExternalScrollTop;
      applyZoom(currentZoom, viewport, false, true, false, { continuous: true });
      if (shouldInitializeView && viewport.querySelector?.('.flow-graph-svg')) {
        fitToViewport({ onlyIfUnmoved: false, userInitiated: false });
        centerLanguage(lastLanguage, false);
      }
      const requested = currentOptions.activePaths || currentOptions.highlightPaths || selectedPaths;
      if ((Array.isArray(requested) && requested.length) || (requested && !Array.isArray(requested))) {
        applyHighlights(requested, { focus: currentOptions.focusActive === true });
      }
      if (currentEntryPaths.length) applyCurrentEntry(currentEntryPaths);
      return controller;
    }

    function highlight(paths, options = {}) {
      applyHighlights(paths, { focus: options.focus === true });
      return paths;
    }

    function highlightCurrent(paths) {
      applyCurrentEntry(paths);
      return paths;
    }

    function clear() {
      selectedPath = null;
      selectedPaths = [];
      container.querySelectorAll('.pt-flow-node.is-selected').forEach((node) => node.classList.remove('is-selected'));
      container.querySelector('.pt-flow-graph')?.classList.remove('is-current-template');
      container.querySelectorAll('.flow-language-tree').forEach((node) => node.classList.remove('is-current-template'));
    }

    function clearCurrentEntry() {
      currentEntryPaths = [];
      currentEntryNodes.forEach(node => node.classList.remove('is-current-entry'));
      currentEntryRootNodes.forEach(node => node.classList.remove('is-current-entry-root'));
      currentEntryNodes.clear();
      currentEntryRootNodes.clear();
    }

    function destroy() {
      cancelCamera();
      documentLike.removeEventListener?.('visibilitychange', onCameraVisibility);
      zoomControlsCleanup();
      destroyed = true;
      resizeObserver?.disconnect?.();
      resizeObserver = null;
      cancelTemplateHover();
      if (activeRoot) rememberViewState(activeRoot);
      panCleanup();
      panCleanup = () => {};
      removeTemplateHint();
      activeRoot = null;
      activeOverlay = null;
      activeLanguageControls.forEach(control => removeOwnedNode(activeLanguageControlsHost, control));
      activeNavigationControls.forEach(control => removeOwnedNode(activeNavigationControlsHost, control));
      activeLanguageControlsHost = null;
      activeNavigationControlsHost = null;
      activeLanguageControls = [];
      activeNavigationControls = [];
      activeZoomSlider = null;
      activeZoomOutput = null;
      removeOwnedNode(container, activeGraph);
      activeGraph = null;
    }

   const controller = {
    render, highlight, highlightCurrent, select: highlight, clearSelection: clear,
    clearCurrentEntry, clear, destroy, setMode,
    setZoom(value, options = {}) { return changeZoom(value, options); },
    cancelCamera,
    get cameraAnimating() { return cameraAnimation !== null; },
    followCurrent,
    fit(options) { return fitToViewport(options || {}); },
    fitToViewport(options) { return fitToViewport(options || {}); },
    getState, setState, resetView,
    center(language) { return centerLanguage(language, true); },
    recenter(language) { return centerLanguage(language, true); },
    get zoom() { return currentZoom; }, get mode() { return model?.mode; },
    get targetLanguage() { return lastLanguage; }, get model() { return model; },
   };
    controller.serializeSelection = () => serializeSelection(model?.selection || {});
    controller.selectedText = () => model ? resolveSelection(model.english, model.selection) : '';
   const rendered = render(initialOptions);
   const ResizeObserverCtor = viewportHost.ResizeObserver || documentLike.defaultView?.ResizeObserver;
   if (typeof ResizeObserverCtor === 'function') {
     resizeObserver = new ResizeObserverCtor((entries) => {
       if (destroyed || !activeRoot) return;
       const entryWidth = Number(entries?.[0]?.contentRect?.width);
       const width = Number(activeRoot.clientWidth) || (Number.isFinite(entryWidth) ? entryWidth : 0);
       if (!(width > 0) || width === lastMeasuredWidth) return;
       const svg = activeRoot.querySelector?.('.flow-graph-svg');
       const lanes = width < 760 ? 'stacked' : 'side-by-side';
       if (model?.mode === 'bilingual' && svg?.dataset.flowLanes !== lanes) render({});
       // A real user pan/zoom/scroll owns the viewport.  Record the width so
       // the same resize notification cannot refit repeatedly, but leave all
       // view coordinates untouched.
       if (userMoved || currentOptions.autoFitOnResize === false) { lastMeasuredWidth = width; rememberViewState(activeRoot); return; }
       fitToViewport({ onlyIfUnmoved: true });
     });
     resizeObserver.observe(container);
   }
   return rendered;
  }

  const api = {
    parse,
    serialize,
    collectLeaves,
    templateCompleteText,
    buildModel,
    render: createGraph,
    buildFlowModel,
    tokenHue,
    tokenColor,
    templateColor,
    snapZoom,
    zoomScrollPosition,
    flowLayoutSettings,
    flowSceneGeometryValid,
    createSelectionState,
    selectOption,
    resolveSelection,
    serializeSelection,
    deserializeSelection,
  };
  if (typeof module === 'object' && module.exports) module.exports = api;
  const namespace = host.SorceryParaTranz || (host.SorceryParaTranz = {});
  namespace.flow = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

/* ---- 45-site.js ---- */
// sorcery-paratranz-review:module=45-site

(function installParaTranzSite(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.site = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createSiteAdapter(global) {
  'use strict';

  const { compositeKey, rowIdentity } = global.SorceryParaTranz?.core || require('./15-core.js');
  const TAB_MARKER = 'sorcery-paratranz-review-tab';
  const FILE_PARAMS = ['file', 'fileId', 'file_id'];
  const PAGE_PARAMS = ['page', 'pageNumber'];
  const ID_RE = /\b(?:string\s*)?ID\s*[:#]?\s*(\d+)\b/i;
  const TAB_LABELS = new Set([
    'history', 'histories', '历史', '历史记录',
    'glossary', 'terminology', '术语',
    'comment', 'comments', '注释', '评论',
  ]);
  // ParaTranz's editor/list DOM has used all three names over time.  Keep
  // their precedence explicit so a stale textual ``ID …`` label can never
  // override the identity Vue attached to the row/editor itself.
  const ID_ATTRIBUTES = ['data-string-id', 'data-id', 'data-csv-id', 'data-stringid'];

  function text(value) {
    return value == null ? '' : String(value);
  }

  function numberId(value) {
    const match = text(value).match(/^\d+$/);
    return match ? Number(match[0]) : null;
  }

  function locationUrl(locationLike) {
    const location = locationLike || global.location;
    if (!location) return new URL('https://paratranz.cn/');
    try {
      return new URL(location.href || `${location.pathname || '/'}${location.search || ''}`, 'https://paratranz.cn/');
    } catch (_) {
      return new URL('https://paratranz.cn/');
    }
  }

  function firstQueryValue(locationLike, names) {
    const params = locationUrl(locationLike).searchParams;
    for (const name of names) {
      const value = params.get(name);
      if (value) return value;
    }
    return null;
  }

  function currentFileId(locationLike = global.location) {
    return numberId(firstQueryValue(locationLike, FILE_PARAMS));
  }

  function currentPage(locationLike = global.location) {
    return numberId(firstQueryValue(locationLike, PAGE_PARAMS)) || 1;
  }

  function rowId(row) {
    if (row == null) return null;
    if (typeof row !== 'object') return numberId(row);
    return numberId(rowIdentity(row).id);
  }

  function rowKey(row) {
    if (row == null) return '';
    if (typeof row !== 'object') return numberId(row) == null ? text(row).trim() : '';
    return rowIdentity(row).key;
  }

  function rowFileId(row) {
    if (!row || typeof row !== 'object') return null;
    for (const key of ['fileId', 'file_id']) {
      const value = numberId(row[key]);
      if (value != null) return value;
    }
    return null;
  }

  function rowIndex(row) {
    if (!row || typeof row !== 'object') return null;
    for (const key of ['rowIndex', '__rowIndex']) {
      const value = numberId(row[key]);
      if (value != null) return value;
    }
    return null;
  }

  function nodeAttribute(node, name) {
    if (!node) return '';
    if (typeof node.getAttribute === 'function') return text(node.getAttribute(name));
    return node[name] == null ? '' : text(node[name]);
  }

  function nodeText(node) {
    if (!node) return '';
    return [node.textContent, nodeAttribute(node, 'aria-label'), nodeAttribute(node, 'title')]
      .filter(Boolean).join(' ').replace(/\s+/g, ' ').trim();
  }

  function numberAttribute(node, names) {
    for (const name of names) {
      const value = numberId(nodeAttribute(node, name));
      if (value != null) return value;
    }
    return null;
  }

  function identityAttributeValue(nodes) {
    const list = Array.isArray(nodes) ? nodes : [nodes];
    for (const name of ID_ATTRIBUTES) {
      for (const node of list) {
        const value = attributeValue(node, [name]);
        if (value) return value;
      }
    }
    return '';
  }

  function elementIdentityId(element) {
    const explicit = identityAttributeValue(element);
    // A valid data identity always wins.  Keep the text parser only as a
    // compatibility fallback for old rows that have no identity attributes.
    return numberId(explicit) ?? stringIdFromText(explicit)
      ?? stringIdFromText(nodeText(element));
  }

  function rowFieldsFromElement(element) {
    if (!element) return {};
    const title = nodeAttribute(element, 'title').replace(/\r\n?/g, '\n');
    const lines = title.split('\n').map(value => value.trim()).filter(Boolean);
    const original = lines[1] || '';
    const translation = lines[2] || '';
    const key = lines[0] || '';
    const fileId = numberAttribute(element, ['data-file-id', 'data-fileid', 'data-file']);
    const index = numberAttribute(element, ['data-row-index', 'data-rowindex']);
    return {
      key, original, source: original, translation,
      ...(fileId == null ? {} : { fileId }),
      ...(index == null ? {} : { rowIndex: index }),
      element,
    };
  }

  // The list item's title is only a rendering hint.  ParaTranz keeps the
  // authoritative value for the selected string in the native editor
  // control (Vue updates the textarea's value property, not its text node).
  // Reading that control prevents a stale list title/API snapshot from
  // replacing a value the translator can already see in the editor.
  function controlValue(node) {
    if (!node) return '';
    if (typeof node.value === 'string') return node.value;
    const value = node.getAttribute?.('value');
    if (value != null) return text(value);
    return text(node.textContent || '');
  }

  function hasNodeAttribute(node, name) {
    if (!node) return false;
    if (typeof node.hasAttribute === 'function') return node.hasAttribute(name);
    return Object.prototype.hasOwnProperty.call(node.attributes || {}, name)
      || node[name] != null;
  }

  function hiddenByNode(node) {
    if (!node) return true;
    if (node.hidden === true || nodeAttribute(node, 'aria-hidden').toLowerCase() === 'true') return true;
    const style = node.style || {};
    if (text(style.display).toLowerCase() === 'none' || text(style.visibility).toLowerCase() === 'hidden') return true;
    const view = node.ownerDocument?.defaultView || global;
    if (typeof view?.getComputedStyle === 'function') {
      try {
        const computed = view.getComputedStyle(node);
        if (text(computed?.display).toLowerCase() === 'none'
          || text(computed?.visibility).toLowerCase() === 'hidden') return true;
      } catch (_) { /* a DOM-light fixture may not implement computed styles */ }
    }
    return false;
  }

  function visibleNode(node) {
    let current = node;
    while (current) {
      if (hiddenByNode(current)) return false;
      current = parentOf(current);
    }
    return true;
  }

  function editorRootCandidate(node) {
    if (!node) return false;
    if (hasClassToken(node, 'editor')) return true;
    return ID_ATTRIBUTES.some(name => hasNodeAttribute(node, name))
      || ['data-string-editor', 'data-editor'].some(name => hasNodeAttribute(node, name));
  }

  function translationControlMarker(node) {
    if (!node) return '';
    return [
      nodeAttribute(node, 'name'),
      nodeAttribute(node, 'data-field'),
      nodeAttribute(node, 'data-translation'),
      nodeAttribute(node, 'aria-label'),
      className(node),
    ].join(' ').toLowerCase();
  }

  function isTranslationControl(node) {
    const marker = translationControlMarker(node);
    return /(?:^|[\s_-])translation(?:$|[\s_-])/.test(marker)
      || nodeAttribute(node, 'data-translation') !== '';
  }

  function semanticCurrentControl(node) {
    if (!node) return false;
    const current = nodeAttribute(node, 'aria-current').toLowerCase();
    const selected = nodeAttribute(node, 'aria-selected').toLowerCase();
    const active = nodeAttribute(node, 'data-active').toLowerCase();
    const currentMarker = nodeAttribute(node, 'data-current').toLowerCase();
    const selectedMarker = nodeAttribute(node, 'data-selected').toLowerCase();
    const tokens = className(node).split(/\s+/).filter(Boolean);
    return current === 'true' || current === 'page'
      || selected === 'true'
      || active === 'true'
      || currentMarker === 'true' || currentMarker === 'active' || currentMarker === 'current'
      || selectedMarker === 'true'
      || tokens.includes('active') || tokens.includes('current') || tokens.includes('selected');
  }

  function editorControl(documentLike, root) {
    const selectors = [
      { value: 'textarea.translation', translation: true },
      { value: 'textarea[name="translation"]', translation: true },
      { value: 'textarea[data-field="translation"]', translation: true },
      { value: 'textarea[data-translation]', translation: true },
      { value: 'textarea', translation: false },
      { value: '[contenteditable="true"][data-field="translation"]', translation: true },
    ];
    const search = root || documentLike;
    const controls = [];
    const hintedTranslationControls = new Set();
    const seen = new Set();
    const add = (node, translationHint = false) => {
      if (!node || seen.has(node)) return;
      seen.add(node);
      controls.push(node);
      if (translationHint) hintedTranslationControls.add(node);
    };
    const query = (selector, translationHint) => {
      if (typeof search?.querySelectorAll === 'function') {
        try {
          for (const node of Array.from(search.querySelectorAll(selector))) add(node, translationHint);
        } catch (_) { /* test DOM */ }
      }
      else if (typeof search?.querySelector === 'function') {
        try { add(search.querySelector(selector), translationHint); } catch (_) { /* test DOM */ }
      }
    };
    for (const selector of selectors) query(selector.value, selector.translation);

    // Prefer controls that are actually marked as translation fields.  The
    // generic textarea selector is a compatibility fallback for old DOMs;
    // it must not make an unrelated original/source textarea win merely by
    // appearing earlier in DOM order.
    const markedTranslationControls = controls.filter(node => hintedTranslationControls.has(node) || isTranslationControl(node));
    const candidates = markedTranslationControls.length ? markedTranslationControls : controls;
    const usable = candidates.filter(node => !hiddenByNode(node)
      && nodeAttribute(node, 'aria-disabled').toLowerCase() !== 'true'
      && node.disabled !== true
      && visibleNode(node));
    if (usable.length <= 1) return usable[0] || null;

    // A transition can leave two live controls under one root.  The focused
    // control is the only unambiguous current editor identity.
    const activeElement = search?.ownerDocument?.activeElement || documentLike?.activeElement;
    const focused = usable.filter(node => node === activeElement || nodeWithin(activeElement, node));
    if (focused.length === 1) return focused[0];

    // Some ParaTranz/Vue versions expose current state on the control rather
    // than focusing it.  Accept exactly one semantic current marker; two
    // markers remain ambiguous and are deliberately rejected.
    const semantic = usable.filter(semanticCurrentControl);
    if (semantic.length === 1) return semantic[0];

    // Never guess between visible translation textareas: returning null makes
    // the caller preserve the list/API row instead of borrowing another
    // occurrence's value.
    return null;
  }

  function editorRoots(documentLike) {
    if (!documentLike) return [];
    const selectors = ['.editor', '[data-string-editor]', '[data-editor]'];
    const roots = [];
    const seen = new Set();
    const add = node => {
      if (!editorRootCandidate(node) || seen.has(node)) return;
      seen.add(node);
      roots.push(node);
    };
    if (typeof documentLike.querySelectorAll === 'function') {
      for (const selector of selectors) {
        try {
          for (const node of Array.from(documentLike.querySelectorAll(selector))) add(node);
        } catch (_) { /* test DOM */ }
      }
    }
    if (!roots.length && typeof documentLike.querySelector === 'function') {
      for (const selector of selectors) {
        try { add(documentLike.querySelector(selector)); } catch (_) { /* test DOM */ }
      }
    }
    return roots;
  }

  function editorRoot(documentLike) {
    const candidates = editorRoots(documentLike);
    let best = null;
    let bestScore = -Infinity;
    for (const root of candidates) {
      const control = editorControl(documentLike, root);
      if (!control || !visibleNode(root) || !visibleNode(control)) continue;
      let score = 0;
      if (root === documentLike.activeElement || nodeWithin(documentLike.activeElement, root)) score += 100;
      if (semanticCurrent(root)) score += 20;
      // Keep DOM order as the tie-breaker, but always prefer a root with a
      // live, visible translation control over hidden Vue transition roots.
      if (score > bestScore) {
        best = root;
        bestScore = score;
      }
    }
    return best;
  }

  function attributeValue(node, names) {
    for (const name of names) {
      const value = nodeAttribute(node, name);
      if (value) return value.trim();
      const dataName = name.startsWith('data-') ? name.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase()) : name;
      if (node?.dataset && node.dataset[dataName] != null && text(node.dataset[dataName]).trim()) {
        return text(node.dataset[dataName]).trim();
      }
    }
    return '';
  }

  function editorField(root, selectors) {
    for (const selector of selectors) {
      try {
        const node = root?.querySelector?.(selector);
        const value = controlValue(node).trim();
        if (value) return value;
      } catch (_) { /* test DOM */ }
    }
    return '';
  }

  function currentEditorState(documentLike = global.document, root = editorRoot(documentLike), control = editorControl(documentLike, root)) {
    if (!control) return null;
    const owner = root || control.parentElement || control.parentNode;
    // ParaTranz's native stringEditor keeps the selected StringItem in Vue;
    // its rendered textarea/header have no numeric id or key attributes.
    const component = owner?.querySelector?.('.string-editor')?.__vue__;
    const componentRow = component?.item || component?.value;
    const nativeRow = componentRow && numberId(componentRow.id) != null ? componentRow : null;
    const core = control.closest?.('.editor-core')?.__vue__;
    // The root may be retained by Vue during a row transition.  Its id/key
    // can therefore describe the previous row while the live translation
    // control already carries the current identity.  Prefer the control for
    // every identity component; the root remains a compatibility fallback.
    const controlId = elementIdentityId(control);
    const ownerId = elementIdentityId(owner);
    const id = controlId ?? numberId(nativeRow?.id) ?? numberId(core?.tid)
      ?? ownerId ?? stringIdFromText(nodeText(owner));
    const key = attributeValue(control, ['data-key', 'data-string-key', 'data-stringkey'])
      || text(nativeRow?.key)
      || attributeValue(owner, ['data-key', 'data-string-key', 'data-stringkey'])
      || editorField(owner, ['[data-field="key"]', '[data-key]', '.key']);
    const original = attributeValue(control, ['data-original', 'data-source'])
      || text(nativeRow?.original ?? core?.original)
      || attributeValue(owner, ['data-original', 'data-source'])
      || editorField(owner, ['textarea.original', '[data-field="original"]', '[data-field="source"]', '.original', '.source']);
    const fileId = attributeValue(control, ['data-file-id', 'data-fileid', 'data-file'])
      || text(nativeRow?.file?.id ?? nativeRow?.file ?? nativeRow?.fileId)
      || attributeValue(owner, ['data-file-id', 'data-fileid', 'data-file']);
    const occurrence = numberAttribute(control, ['data-row-index', 'data-rowindex'])
      ?? numberAttribute(owner, ['data-row-index', 'data-rowindex']);
    return {
      id, key: key.trim(), original: original.trim(),
      fileId: numberId(fileId),
      ...(occurrence == null ? {} : { rowIndex: occurrence }),
      translation: controlValue(control),
      control, root, authoritative: true,
    };
  }

  function currentEditorRow(documentLike = global.document) {
    const editor = currentEditorState(documentLike);
    if (!editor) return null;
    const fileId = currentFileId(documentLike?.location || documentLike?.defaultView?.location || global.location);
    // An editor-provided file id is part of its exact identity.  The route is
    // only a fallback while the native editor has not exposed one yet.
    return { ...editor, ...(editor.fileId == null && fileId != null ? { fileId } : {}) };
  }

  function currentUserIdentity(documentLike = global.document) {
    const vm = documentLike?.querySelector?.('.string-editor')?.__vue__;
    const user = vm?.user || vm?.$store?.state?.user;
    if (numberId(user?.id) != null) {
      return { id: String(user.id), username: text(user.username), nickname: text(user.nickname),
        name: text(user.nickname || user.username) };
    }
    const selectors = [
      '[data-user-id]', '[data-user-name]', '[data-username]',
      '.user-name', '.username', '.navbar-user', '.account-name',
    ];
    for (const selector of selectors) {
      try {
        const node = documentLike?.querySelector?.(selector);
        if (!node) continue;
        const id = nodeAttribute(node, 'data-user-id') || nodeAttribute(node, 'data-id');
        const name = nodeAttribute(node, 'data-user-name') || nodeAttribute(node, 'data-username') || nodeText(node);
        if (id || name) return { id: id || '', name: name || '' };
      } catch (_) { /* DOM changes during Vue transitions are expected */ }
    }
    return null;
  }

  async function requestAsCurrentUser(path, options = {}) {
    const method = String(options.method || 'GET').toUpperCase();
    const match = /^\/projects\/(\d+)\/(?:strings\/\d+|history\?tid=\d+)$/.exec(path);
    const project = /\/projects\/(\d+)(?:\/|$)/.exec(global.location?.pathname || global.location?.href || '');
    if (!match || !project || match[1] !== project[1] || !['GET', 'PUT'].includes(method)
      || (method === 'PUT' && !/\/strings\/\d+$/.test(path))) {
      throw new Error('网页登录写回请求的项目或路径无效。');
    }
    const vm = global.document?.querySelector?.('.string-editor')?.__vue__;
    const user = vm?.user || vm?.$store?.state?.user;
    if (!numberId(user?.id) || !vm?.$req) throw new Error('无法取得当前网页登录会话，请登录并打开一个词条后重试。');
    // Use the site's Axios client, preserving its session/XSRF behavior. Do
    // not read credentials or fall back to the separately saved API Token.
    if (method === 'PUT' && (typeof options.body?.translation !== 'string'
      || Object.keys(options.body).some(key => key !== 'translation'))) {
      throw new Error('网页登录写回只允许修改译文。');
    }
    // The site's response interceptor already unwraps Axios response.data.
    return method === 'PUT' ? await vm.$req.put(path, options.body) : await vm.$req.get(path);
  }

  function editorMatchesRow(editor, row) {
    if (!editor || !row) return false;
    const rowIdValue = rowId(row);
    const rowKeyValue = rowKey(row);
    const rowOriginal = text(row.original || row.source).trim();
    const editorKey = text(editor.key).trim();
    const editorOriginal = text(editor.original).trim();
    // During a Vue row transition the old textarea can remain mounted after
    // the active list row has changed.  It has no trustworthy owner then;
    // merging it would display the previous translation on the new row.
    if (editor.id == null && !editorKey && !editorOriginal) return false;
    if (editor.id != null) {
      // A known editor id must match a known row id exactly; accepting a row
      // with a missing id would silently downgrade occurrence identity.
      if (rowIdValue == null || editor.id !== rowIdValue) return false;
    }
    if (editorKey) {
      if (!rowKeyValue || editorKey !== rowKeyValue) return false;
    }
    if (editorOriginal) {
      if (!rowOriginal || editorOriginal !== rowOriginal) return false;
    }
    const editorFileId = numberId(editor.fileId);
    const rowFileIdValue = rowFileId(row);
    if (editorFileId != null && rowFileIdValue != null && editorFileId !== rowFileIdValue) return false;
    const editorRowIndex = rowIndex(editor);
    const rowIndexValue = rowIndex(row);
    if (editorRowIndex != null && (rowIndexValue == null || editorRowIndex !== rowIndexValue)) return false;
    return true;
  }

  function mergeEditorTranslation(row, documentLike) {
    const editor = currentEditorState(documentLike);
    if (!row || !editor || !editorMatchesRow(editor, row)) return row;
    return { ...row, translation: editor.translation, translated: editor.translation, __editor: editor };
  }

  function stringIdFromText(value) {
    const match = text(value).match(ID_RE);
    return match ? Number(match[1]) : null;
  }

  function elementChildren(node) {
    return node && node.children ? Array.from(node.children) : [];
  }

  function parentOf(node) {
    return node && (node.parentElement || node.parentNode) || null;
  }

  function ancestors(node) {
    const result = [];
    let current = node;
    while (current) {
      result.push(current);
      current = parentOf(current);
    }
    return result;
  }

  function queryAll(documentLike, selector) {
    if (!documentLike || typeof documentLike.querySelectorAll !== 'function') return [];
    try { return Array.from(documentLike.querySelectorAll(selector)); } catch (_) { return []; }
  }

  function hasClassToken(node, token) {
    return className(node).split(/\s+/).includes(token);
  }

  function hasNativeDocumentTree(documentLike) {
    return Boolean(documentLike)
      && typeof documentLike.querySelectorAll === 'function'
      && (typeof documentLike.documentElement?.querySelectorAll === 'function'
        || typeof documentLike.body?.querySelectorAll === 'function');
  }

  function findRightSidebar(documentLike) {
    if (!documentLike) return null;
    // A real project page has one right details column.  querySelector stops
    // at that root, avoiding a full-document result array on every mount
    // retry.  Keep querySelectorAll as a compatibility path for tiny DOM
    // fixtures that only expose that API.
    if (typeof documentLike.querySelector === 'function') {
      try {
        const sidebar = documentLike.querySelector('.sidebar-right');
        if (sidebar && hasClassToken(sidebar, 'sidebar-right')) return sidebar;
      } catch (_) { /* test DOM */ }
    }
    // On a browser Document, a null querySelector result is authoritative:
    // querying all matching roots would repeat the same full-tree traversal
    // while Vue is still constructing the shell.  The fallback below is only
    // for DOM-light fixtures whose querySelector implementation cannot see
    // detached nodes (and whose body/documentElement expose no native tree
    // selector API).
    if (typeof documentLike.querySelector === 'function' && hasNativeDocumentTree(documentLike)) return null;
    return queryAll(documentLike, '.sidebar-right').find((node) => hasClassToken(node, 'sidebar-right')) || null;
  }

  function candidateElements(documentLike = global.document) {
    // ParaTranz rows have a stable `.string` class.  Keep the semantic
    // fallbacks for older fixtures, but query them in one DOM traversal;
    // scanning every div/span separately made each Vue mutation O(page DOM).
    const selector = '.string,[role="row"],[role="listitem"],[role="button"],button,a,label';
    const result = [];
    const seen = new Set();
    for (const node of queryAll(documentLike, selector)) {
      if (!node || seen.has(node)) continue;
      seen.add(node);
      if (elementIdentityId(node) != null || className(node).split(/\s+/).includes('string')) result.push(node);
    }
    return result;
  }

  function semanticCurrent(node) {
    if (!node) return false;
    const current = nodeAttribute(node, 'aria-current').toLowerCase();
    const selected = nodeAttribute(node, 'aria-selected').toLowerCase();
    const active = nodeAttribute(node, 'data-active').toLowerCase();
    return current === 'true' || current === 'page' || selected === 'true' || active === 'true'
      || className(node).split(/\s+/).includes('active');
  }

  function visibleStringRows(documentLike = global.document) {
    const fileId = currentFileId(documentLike?.location || documentLike?.defaultView?.location || global.location);
    const all = candidateElements(documentLike).map((element) => ({
      id: elementIdentityId(element),
      ...(fileId == null ? {} : { fileId }),
      element,
      active: semanticCurrent(element),
      ...rowFieldsFromElement(element),
    }));
    const result = [];
    const seen = new Set();
    for (const item of all) {
      const identity = item.id == null ? item.element : item.id;
      if (seen.has(identity)) continue;
      seen.add(identity);
      item.index = result.length;
      result.push(item);
    }
    return result;
  }

  function rowFromElement(element, documentLike = global.document, active = semanticCurrent(element)) {
    if (!element) return null;
    const fileId = currentFileId(documentLike?.location || documentLike?.defaultView?.location || global.location);
    const id = elementIdentityId(element);
    return {
      ...(id == null ? {} : { id }),
      ...(fileId == null ? {} : { fileId }),
      active,
      ...rowFieldsFromElement(element),
      element,
    };
  }

  function nativeCurrentRow(documentLike) {
    const component = documentLike?.querySelector?.('.string-editor')?.__vue__;
    const nativeRow = component?.item || component?.value;
    if (numberId(nativeRow?.id) == null) return null;
    const editor = currentEditorRow(documentLike);
    if (editor?.id == null) return null;
    // Keep the connected editor root as the native selection anchor.  The
    // editor/control identity comes from Vue, while the anchor lets the
    // mutation observer reject unrelated list additions without walking every
    // descendant.  During a Vue transition the root may already be detached;
    // in that case the control is the last safe connected anchor, and if both
    // are detached the caller must use the ordinary list fallback.
    const anchor = connectedElement(editor.root, documentLike)
      ? editor.root
      : (connectedElement(editor.control, documentLike) ? editor.control : null);
    if (!anchor) return null;
    return { ...editor, active: true, element: anchor };
  }

  function activeStringRow(documentLike = global.document) {
    if (!documentLike || typeof documentLike.querySelector !== 'function') return null;
    try {
      const native = nativeCurrentRow(documentLike);
      if (native) return native;
      const active = documentLike.querySelector('.string.active');
      return active ? mergeEditorTranslation(rowFromElement(active, documentLike, true), documentLike) : null;
    } catch (_) {
      return null;
    }
  }

  function currentStringRow(documentLike = global.document) {
    const active = activeStringRow(documentLike);
    if (active) return active;
    const rows = visibleStringRows(documentLike);
    const row = rows.find((item) => item.active) || null;
    return mergeEditorTranslation(row, documentLike);
  }

  function currentStringId(documentLike = global.document) {
    return currentStringRow(documentLike)?.id ?? null;
  }

  function clickElement(element) {
    if (!element) return false;
    if (typeof element.click === 'function') { element.click(); return true; }
    if (typeof element.dispatchEvent === 'function') {
      try {
        const EventCtor = global.MouseEvent || global.Event;
        element.dispatchEvent(new EventCtor('click', { bubbles: true }));
        return true;
      } catch (_) { /* a test DOM may not expose Event */ }
    }
    return false;
  }

  function rowAtTarget(target) {
    for (const node of ancestors(target)) {
      const tag = text(node?.tagName).toLowerCase();
      if (tag === 'body' || tag === 'html' || tag === '#document') break;
      const explicitRow = typeof node?.hasAttribute === 'function'
        ? node.hasAttribute('data-string-row')
        : Object.prototype.hasOwnProperty.call(node?.attributes || {}, 'data-string-row');
      if (!className(node).split(/\s+/).includes('string') && !explicitRow) continue;
      const id = elementIdentityId(node);
      const documentLike = node.ownerDocument || global.document;
      const fileId = currentFileId(documentLike?.location || documentLike?.defaultView?.location || global.location);
      return {
        ...(id == null ? {} : { id }),
        ...(fileId == null ? {} : { fileId }),
        ...rowFieldsFromElement(node), element: node, active: semanticCurrent(node),
      };
    }
    return null;
  }

  function isReviewPanelNode(node, cache) {
    // Marker invariant used by the SPA observer: data-${TAB_MARKER} === 'panel'.
    if (cache && node && cache.has(node)) return cache.get(node);
    const result = ancestors(node).some((ancestor) => ancestor?.getAttribute?.(`data-${TAB_MARKER}`) === 'panel');
    if (cache && node) cache.set(node, result);
    return result;
  }

  function isStringNode(node) {
    if (!node) return false;
    const classes = className(node).split(/\s+/);
    return classes.includes('string') || classes.includes('string-list') || classes.includes('strings');
  }

  function hasStringDescendant(node) {
    if (!node || !node.children) return false;
    const stack = Array.from(node.children);
    for (let index = 0; index < stack.length; index += 1) {
      const child = stack[index];
      if (isStringNode(child)) return true;
      if (child.children) {
        for (const descendant of child.children) stack.push(descendant);
      }
    }
    return false;
  }

  function relevantStringAncestor(node, cache) {
    if (cache && node && cache.has(node)) return cache.get(node);
    let current = node;
    while (current) {
      if (isStringNode(current)) {
        if (cache && node) cache.set(node, true);
        return true;
      }
      const tag = text(current.tagName).toLowerCase();
      if (tag === 'body' || tag === 'html' || tag === '#document') {
        if (cache && node) cache.set(node, false);
        return false;
      }
      current = parentOf(current);
    }
    if (cache && node) cache.set(node, false);
    return false;
  }

  function mutationCanChangeCurrent(record, cache) {
    if (!record || isReviewPanelNode(record.target, cache?.review)) return false;
    if (record.type === 'attributes') return relevantStringAncestor(record.target, cache?.relevant);
    const changed = [...Array.from(record.addedNodes || []), ...Array.from(record.removedNodes || [])];
    return relevantStringAncestor(record.target, cache?.relevant) || changed.some((node) => isStringNode(node) || hasStringDescendant(node));
  }

  function nodeWithin(node, ancestor) {
    let current = node;
    while (current) {
      if (current === ancestor) return true;
      current = parentOf(current);
    }
    return false;
  }

  function mutationTouchesElement(record, element) {
    if (!record || !element) return false;
    if (nodeWithin(record.target, element)) return true;
    const changed = [...Array.from(record.addedNodes || []), ...Array.from(record.removedNodes || [])];
    return changed.some(node => node === element || nodeWithin(element, node));
  }

  function mutationHasDirectStringSignal(record) {
    if (!record) return false;
    if (isStringNode(record.target)) return true;
    if (record.type === 'attributes') return false;
    const changed = [...Array.from(record.addedNodes || []), ...Array.from(record.removedNodes || [])];
    return changed.some(isStringNode);
  }

  function mutationHasEditorSignal(record) {
    if (!record) return false;
    if (record.type === 'attributes') {
      return editorRootCandidate(record.target) || hasClassToken(record.target, 'string-editor');
    }
    const changed = [...Array.from(record.addedNodes || []), ...Array.from(record.removedNodes || [])];
    return changed.some(node => editorRootCandidate(node) || hasClassToken(node, 'string-editor'));
  }

  function connectedElement(element, documentLike) {
    if (!element) return false;
    if (typeof element.isConnected === 'boolean') return element.isConnected;
    if (documentLike && typeof documentLike.contains === 'function') {
      try { return documentLike.contains(element); } catch (_) { return false; }
    }
    return false;
  }

  function observeCurrent(options = {}) {
    const documentLike = options.document || global.document;
    const callback = typeof options.onChange === 'function' ? options.onChange : () => {};
    const route = () => ({
      fileId: currentFileId(documentLike?.location || documentLike?.defaultView?.location || global.location),
      page: currentPage(documentLike?.location || documentLike?.defaultView?.location || global.location),
    });
    const routeKey = value => `${value.fileId ?? ''}\u0000${value.page ?? ''}`;
    const explicitNoSelection = () => {
      if (typeof options.isExplicitNoSelection === 'function') return Boolean(options.isExplicitNoSelection(documentLike));
      // ParaTranz does not expose either of these generic data attributes as
      // its selection contract. Other page widgets and Vue placeholders may
      // contain them transiently, so inferring a confirmed clear from a global
      // selector loses the exact active row during ordinary interaction.
      return false;
    };
    const later = options.setTimeout || global.setTimeout;
    const cancelLater = options.clearTimeout || global.clearTimeout;
    const settleLater = options.settleTimeout || global.setTimeout;
    const cancelSettleLater = options.clearSettleTimeout || global.clearTimeout;
    const requestFrame = options.requestAnimationFrame || global.requestAnimationFrame;
    const cancelFrame = options.cancelAnimationFrame || global.cancelAnimationFrame;
    const scheduleLater = options.scheduleTimeout || global.setTimeout;
    const cancelScheduleLater = options.clearScheduleTimeout || global.clearTimeout;
    let last = Symbol('initial');
    let lastRow = null;
    let lastRoute = route();
    let stopped = false;
    let queued = false;
    let queuedHandle = null;
    let queuedKind = '';
    let queuedKnownRowMutation = false;
    let absenceTimer = null;
    let settleTimer = null;
    const emit = (row, event = {}) => {
      if (stopped) return;
      const state = event.state || (row ? 'active' : 'no-selection');
      const identity = row && rowIdentity(row);
      const next = identity ? compositeKey(state, rowFileId(row), rowIndex(row),
        identity.id, identity.key, identity.original, row.translation) : state;
      if (next === last && !options.emitSame) return;
      last = next;
      if (row) lastRow = row;
      callback(row || null, { ...route(), ...event, state });
    };
    const clearAbsenceTimer = () => {
      if (absenceTimer != null && typeof cancelLater === 'function') cancelLater.call(global, absenceTimer);
      absenceTimer = null;
    };
    const clearSettleTimer = () => {
      if (settleTimer != null && typeof cancelSettleLater === 'function') cancelSettleLater.call(global, settleTimer);
      settleTimer = null;
    };
    const fastCurrentRow = preferKnown => {
      const native = nativeCurrentRow(documentLike);
      if (native) return native;
      const knownElement = lastRow?.element;
      if (preferKnown && connectedElement(knownElement, documentLike) && semanticCurrent(knownElement)) {
        return rowFromElement(knownElement, documentLike, true);
      }
      return activeStringRow(documentLike);
    };
    const scheduleStableFallback = () => {
      clearSettleTimer();
      if (typeof settleLater !== 'function') return;
      settleTimer = settleLater.call(global, () => {
        settleTimer = null;
        if (!stopped) inspect('stable-dom', { allowFallback: true, settled: true });
      }, Number(options.settleDebounceMs) || 48);
    };
    const confirmAbsence = expectedRoute => {
      clearAbsenceTimer();
      if (typeof later !== 'function') return;
      absenceTimer = later.call(global, () => {
        absenceTimer = null;
        if (stopped || routeKey(route()) !== expectedRoute) return;
        const row = currentStringRow(documentLike);
        if (row) {
          clearSettleTimer();
          emit(row, { state: 'active', reason: 'stable-row' });
        }
        else {
          clearSettleTimer();
          lastRow = null;
          emit(null, { state: 'no-selection', reason: 'stable-route-absence', confirmed: true });
        }
      }, Number(options.absenceDebounceMs) || 120);
    };
    const inspect = (reason = 'mutation', inspectOptions = {}) => {
      const currentRoute = route();
      const changedRoute = routeKey(currentRoute) !== routeKey(lastRoute);
      let row = inspectOptions.fast ? fastCurrentRow(inspectOptions.preferKnown) : null;
      if (!row && inspectOptions.allowFallback !== false) row = currentStringRow(documentLike);
      if (row) {
        clearAbsenceTimer();
        clearSettleTimer();
        lastRoute = currentRoute;
        emit(row, { state: 'active', reason });
        return;
      }
      if (!lastRow) {
        lastRoute = currentRoute;
        emit(null, { state: 'no-selection', reason: 'initial-absence', confirmed: true });
        return;
      }
      if (explicitNoSelection()) {
        clearAbsenceTimer();
        clearSettleTimer();
        lastRow = null;
        lastRoute = currentRoute;
        emit(null, { state: 'no-selection', reason: 'explicit-site-signal', confirmed: true });
        return;
      }
      if (changedRoute) {
        lastRoute = currentRoute;
        emit(lastRow, { state: 'loading-file', reason: 'route-change' });
        confirmAbsence(routeKey(currentRoute));
      } else {
        emit(lastRow, { state: 'ambiguous', reason });
        if (!inspectOptions.settled) scheduleStableFallback();
      }
    };
    const clickHandler = (event) => {
      const row = rowAtTarget(event && event.target);
      if (row) {
        clearAbsenceTimer();
        clearSettleTimer();
        emit(mergeEditorTranslation(row, documentLike), { state: 'active', reason: 'row-click', optimistic: true });
      }
    };
    const editorChangeHandler = (event) => {
      const target = event?.target;
      if (event?.isComposing || isReviewPanelNode(target)) return;
      if (target && lastRow?.authoritative && target === lastRow.control && target === documentLike.activeElement
        && connectedElement(target, documentLike) && nodeWithin(target, lastRow.root)
        && routeKey(route()) === routeKey(lastRoute)) {
        const live = currentEditorState(documentLike, lastRow.root, target);
        if (live?.id != null && live.id === lastRow.id && live.key === lastRow.key && live.original === lastRow.original
          && (live.fileId ?? lastRoute.fileId) === lastRow.fileId) {
          emit({ ...lastRow, ...live, fileId: live.fileId ?? lastRoute.fileId }, { state: 'active', reason: 'editor-change' });
          return;
        }
      }
      // Input/change bubble from unrelated page controls. Filter those before
      // the editor scan; currentEditorState traverses Vue's retained editor
      // roots and should only run for a textarea/contenteditable translation
      // control (including events from a child node).
      if (target && !ancestors(target).some(node => {
        const tag = text(node.tagName).toLowerCase();
        return isTranslationControl(node) || tag === 'textarea'
          || nodeAttribute(node, 'contenteditable').toLowerCase() === 'true';
      })) return;
      const editor = currentEditorState(documentLike);
      if (!editor || (target && target !== editor.control)) return;
      // The native Vue editor owns the current value.  Re-read it on input
      // and change instead of trusting a list title or an older API row.
      inspect('editor-change', { allowFallback: true });
    };
    if (documentLike && typeof documentLike.addEventListener === 'function') {
      documentLike.addEventListener('click', clickHandler, true);
      documentLike.addEventListener('input', editorChangeHandler, true);
      documentLike.addEventListener('compositionend', editorChangeHandler, true);
      documentLike.addEventListener('change', editorChangeHandler, true);
    }
    const flush = () => {
      queued = false;
      queuedHandle = null;
      queuedKind = '';
      const preferKnown = queuedKnownRowMutation;
      queuedKnownRowMutation = false;
      if (!stopped) inspect('mutation', { fast: Boolean(lastRow), allowFallback: !lastRow, preferKnown });
    };
    const schedule = (records = []) => {
      if (stopped) return;
      // Vue can deliver thousands of records sharing the same target during a
      // list render. Cache ancestor walks for this delivery so classification
      // remains linear in record count rather than repeating the same DOM walk.
      const classificationCache = { review: new WeakMap(), relevant: new WeakMap() };
      // Rendering the Sorcery panel must not cause the row observer to scan
      // the page again. Native list/tab mutations still schedule one scan.
      const nativeRow = lastRow?.authoritative === true;
      const connectedAnchor = connectedElement(lastRow?.element, documentLike)
        ? lastRow.element : null;
      const stableElement = connectedAnchor && semanticCurrent(connectedAnchor)
        ? connectedAnchor : null;
      const stableNative = nativeRow ? connectedAnchor : null;
      let touchesKnown = false;
      let relevant = !records.length;
      for (const record of records) {
        if (!record || isReviewPanelNode(record.target, classificationCache.review)) continue;
        const touches = mutationTouchesElement(record, lastRow?.element);
        if (touches) touchesKnown = true;
        const directString = mutationHasDirectStringSignal(record);
        const editorSignal = nativeRow && mutationHasEditorSignal(record);
        if ((stableElement || stableNative) && !touches && !directString && !editorSignal) continue;
        // A record touching the retained anchor is already sufficient to
        // re-read the current row.  Do not inspect its added subtree again;
        // editor/list replacement can carry a large transient subtree.
        if (touches || editorSignal) {
          relevant = true;
          continue;
        }
        if (mutationCanChangeCurrent(record, classificationCache)) relevant = true;
      }
      if (!relevant) return;
      queuedKnownRowMutation = queuedKnownRowMutation || touchesKnown;
      if (queued) return;
      queued = true;
      if (typeof requestFrame === 'function') {
        queuedKind = 'frame';
        queuedHandle = requestFrame.call(global, flush);
      } else if (typeof scheduleLater === 'function') {
        queuedKind = 'timer';
        queuedHandle = scheduleLater.call(global, flush, Number(options.scheduleDelayMs) || 16);
      } else if (typeof global.queueMicrotask === 'function') global.queueMicrotask(flush);
      else Promise.resolve().then(flush);
    };
    const Observer = options.MutationObserver || global.MutationObserver;
    const observer = Observer && documentLike ? new Observer(schedule) : null;
    if (observer && documentLike.body) observer.observe(documentLike.body, {
      childList: true,
      subtree: true,
      attributes: true,
      attributeFilter: ['class', 'title', 'aria-current', 'aria-selected', 'data-active'],
    });
    if (options.immediate !== false) inspect('initial');
    return () => {
      stopped = true;
      clearAbsenceTimer();
      clearSettleTimer();
      if (queuedHandle != null && queuedKind === 'frame' && typeof cancelFrame === 'function') cancelFrame.call(global, queuedHandle);
      if (queuedHandle != null && queuedKind === 'timer' && typeof cancelScheduleLater === 'function') cancelScheduleLater.call(global, queuedHandle);
      queuedHandle = null;
      if (documentLike && typeof documentLike.removeEventListener === 'function') documentLike.removeEventListener('click', clickHandler, true);
      if (documentLike && typeof documentLike.removeEventListener === 'function') {
        documentLike.removeEventListener('input', editorChangeHandler, true);
        documentLike.removeEventListener('compositionend', editorChangeHandler, true);
        documentLike.removeEventListener('change', editorChangeHandler, true);
      }
      if (observer && typeof observer.disconnect === 'function') observer.disconnect();
    };
  }

  function subscribeCurrent(listener, options = {}) {
    return observeCurrent(Object.assign({}, options, { onChange: listener }));
  }

  function isReferenceTab(node) {
    return [node?.textContent, nodeAttribute(node, 'aria-label'), nodeAttribute(node, 'title')].some(value => {
      const label = text(value).toLowerCase().replace(/[：:]/g, '').trim();
      return TAB_LABELS.has(label) || TAB_LABELS.has(label.replace(/\s*\d+$/, ''));
    });
  }

  function isTabList(node) {
    return nodeAttribute(node, 'role').toLowerCase() === 'tablist';
  }

  function tabControl(node) {
    if (!node) return null;
    const tag = text(node.tagName).toLowerCase();
    if (['a', 'button'].includes(tag) || nodeAttribute(node, 'role').toLowerCase() === 'tab'
      || hasClassToken(node, 'nav-link')) return node;
    return node.querySelector?.('.nav-link,[role="tab"],a,button') || (isReferenceTab(node) ? node : null);
  }

  function nativeSidebarTabCandidates(sidebar) {
    if (!sidebar) return [];
    const direct = elementChildren(sidebar);
    const nav = direct.find((node) => {
      const tag = text(node.tagName).toLowerCase();
      return isTabList(node) || ((tag === 'ul' || tag === 'ol') && hasClassToken(node, 'nav')
        && (hasClassToken(node, 'nav-pills') || hasClassToken(node, 'nav-tabs')));
    });
    if (nav) return elementChildren(nav).map(tabControl).filter(isReferenceTab);
    for (const list of queryAll(sidebar, '[role="tablist"]')) {
      const controls = elementChildren(list).map(tabControl).filter(isReferenceTab);
      if (controls.length) return controls;
    }
    return direct.filter(isReferenceTab);
  }

  function findTabReference(documentLike = global.document, sidebarOverride) {
    const selectors = '[role="tab"],.nav-link,button,a,[role="button"]';
    // The project page has other tab-like controls in the left navigation.
    // Auto-discovery must stay inside the string editor's right details
    // sidebar; callers may still pass an explicit reference for test/legacy
    // DOMs that do not expose that container.
    const sidebar = sidebarOverride === undefined ? findRightSidebar(documentLike) : sidebarOverride;
    let nodes = nativeSidebarTabCandidates(sidebar);
    if (!sidebar) {
      // A browser document with no right sidebar is still in the Vue shell
      // bootstrap phase.  Do not fall back to a page-wide tab selector here:
      // that scan is both unnecessary (left navigation is not valid) and
      // repeated for every lifecycle retry.
      if (hasNativeDocumentTree(documentLike)) return null;
      // Compatibility path for lightweight fixtures that omit the sidebar
      // class: require a tab group plus a sibling content pane.  This still
      // rejects the project's left navigation, which has no details pane.
      const all = queryAll(documentLike, selectors);
      const inDetailsGroup = (node) => ancestors(node).some((ancestor) => {
        const group = descendants(ancestor).filter(isReferenceTab);
        const hasPane = descendants(ancestor).some(contentLike);
        return group.length >= 2 && hasPane;
      });
      nodes = all.filter(inDetailsGroup);
    }
    const candidates = nodes.filter(isReferenceTab);
    if (!candidates.length) return null;
    const score = (node) => {
      const parent = parentOf(node);
      if (!parent) return 0;
      const labels = elementChildren(parent).filter(isReferenceTab).length;
      const tag = text(node.tagName).toLowerCase();
      const role = nodeAttribute(node, 'role').toLowerCase();
      return (role === 'tab' ? 1000 : 0) + labels * 100 + (tag === 'button' ? 4 : tag === 'li' ? 3 : tag === 'a' ? 2 : 1);
    };
    return candidates.reduce((best, node) => score(node) > score(best) ? node : best, candidates[0]);
  }

  function descendants(node) {
    const result = [];
    const visit = (current) => {
      for (const child of elementChildren(current)) {
        result.push(child);
        visit(child);
      }
    };
    visit(node);
    return result;
  }

  function className(node) {
    return text(node && (node.className || nodeAttribute(node, 'class'))).toLowerCase();
  }

  function contentLike(node) {
    if (!node) return false;
    const role = nodeAttribute(node, 'role').toLowerCase();
    if (role === 'tabpanel') return true;
    const marker = `${className(node)} ${nodeAttribute(node, 'id').toLowerCase()}`;
    // Keep the established token boundary contract (tabs(?:$|[\s_-])) while
    // evaluating class tokens below to avoid false positives such as
    // `table-tabs-navigation`.
    const tokens = marker.split(/\s+/).filter(Boolean);
    return tokens.some(token => token === 'tab' || token === 'tabs' || token === 'tab-content'
      || token === 'tab-pane' || token === 'tabpanel' || token === 'tab-panel'
      || token === 'ant-tabs-content-holder' || token === 'ant-tabs-tabpane'
      || token === 'content-holder' || token === 'content-wrapper' || token === 'pane-content'
      || /^(?:tab|tabs)[-_](?:content|pane|panel|body)$/.test(token));
  }

  function controlledPanel(reference, documentLike) {
    const target = nodeAttribute(reference, 'aria-controls') || nodeAttribute(reference, 'data-target');
    if (!target || !documentLike || typeof documentLike.getElementById !== 'function') return null;
    return documentLike.getElementById(target.replace(/^#/, ''));
  }

  function findPanelParent(reference, tabParent, documentLike, sidebar) {
    const isTabPane = node => nodeAttribute(node, 'role').toLowerCase() === 'tabpanel'
      || hasClassToken(node, 'tab-pane') || hasClassToken(node, 'ant-tabs-tabpane');
    const controlled = controlledPanel(reference, documentLike);
    if (controlled && (!sidebar || nodeWithin(controlled, sidebar))) {
      return isTabPane(controlled) ? parentOf(controlled) : controlled;
    }
    for (const ancestor of ancestors(reference)) {
      if (ancestor === tabParent || !nodeWithin(tabParent, ancestor)) continue;
      const direct = elementChildren(ancestor).find(child => !nodeWithin(tabParent, child) && contentLike(child));
      const content = direct || descendants(ancestor).find(child => !nodeWithin(child, tabParent)
        && !nodeWithin(tabParent, child) && contentLike(child));
      if (content) return isTabPane(content) ? parentOf(content) : content;
      if (ancestor === sidebar) break;
    }
    return tabParent === sidebar ? sidebar : parentOf(tabParent) || tabParent;
  }

  function setHidden(node, hidden) {
    if (!node) return;
    node.hidden = Boolean(hidden);
    if (typeof node.setAttribute === 'function') node.setAttribute('aria-hidden', hidden ? 'true' : 'false');
  }

  function saveInlineStyle(node, property) {
    const style = node?.style;
    const name = property.replace(/[A-Z]/g, letter => `-${letter.toLowerCase()}`);
    const value = style?.getPropertyValue?.(name) ?? style?.[property];
    const priority = style?.getPropertyPriority?.(name);
    return () => {
      if (!style) return;
      if (typeof style.getPropertyValue !== 'function') style[property] = value ?? '';
      else if (value) style.setProperty(name, value, priority);
      else style.removeProperty(name);
    };
  }

  function restoreAttribute(node, name, value) {
    if (value == null) node.removeAttribute?.(name);
    else node.setAttribute?.(name, value);
  }

  function hasPanelHeight(node, documentLike) {
    const view = documentLike.defaultView || global;
    const styleOf = element => view.getComputedStyle?.(element) || element.style;
    for (let current = node; current && current !== documentLike.body; current = parentOf(current)) {
      const style = styleOf(current);
      const height = current.computedStyleMap?.().get('height')?.toString() || current.style?.height;
      const dimensions = [height, style?.maxHeight].filter(value => value && /\d/.test(value));
      if (dimensions.some(value => !value.includes('%'))) return true;
      if (dimensions.length) continue;
      const parent = parentOf(current);
      if (!parent || parent === documentLike.body) return false;
      const parentStyle = styleOf(parent);
      const display = parentStyle?.display;
      const flexColumn = /^(?:inline-)?flex$/.test(display) && /^column/.test(parentStyle.flexDirection);
      const alignment = style?.alignSelf && style.alignSelf !== 'auto' ? style.alignSelf : parentStyle?.alignItems;
      const stretches = /^(?:inline-)?(?:flex|grid)$/.test(display) && (!alignment || /^(?:normal|stretch)$/.test(alignment));
      if (flexColumn ? !(Number.parseFloat(style?.flexGrow) > 0) : !stretches) return false;
    }
    return false;
  }

  function mountPanel(options = {}) {
    const documentLike = options.document || global.document;
    if (!documentLike || !documentLike.createElement) return null;
    const view = documentLike.defaultView || global;
    const rightSidebar = findRightSidebar(documentLike);
    // Once the right column exists, look for our marker only inside that
    // column.  The previous document-wide query ran on every lifecycle retry
    // while Vue was still rendering and made large pages spend seconds in
    // selector matching before the native tabs were even available.
    const existing = rightSidebar && typeof rightSidebar.querySelector === 'function'
      ? rightSidebar.querySelector(`[data-${TAB_MARKER}="tab"]`)
      : (!rightSidebar && options.reference && typeof documentLike.querySelector === 'function'
        ? documentLike.querySelector(`[data-${TAB_MARKER}="tab"]`)
        : null);
    if (existing && existing.__sorceryTabController) {
      const controller = existing.__sorceryTabController;
      if (options.element && controller.element !== options.element && controller.panel && typeof controller.panel.appendChild === 'function') {
        controller.panel.appendChild(options.element);
      }
      return controller;
    }
    const reference = options.reference || findTabReference(documentLike, rightSidebar);
    if (!reference) return null;
    // Never honor an explicit project-navigation reference when the actual
    // right details sidebar is present.  This protects callers that cache a
    // stale anchor across SPA transitions from mounting into the left nav.
    if (rightSidebar && !nodeWithin(reference, rightSidebar)) return null;
    if (!rightSidebar && options.reference) {
      const inProjectNavigation = ancestors(reference).some((ancestor) => {
        const classes = className(ancestor).split(/\s+/);
        const tag = text(ancestor.tagName).toLowerCase();
        return classes.some(name => /^(?:sidebar-left|project-nav|project-navigation|left-nav)$/.test(name))
          || (tag === 'nav' && !classes.includes('sidebar-right'));
      });
      if (inProjectNavigation) return null;
    }
    // ParaTranz renders BootstrapVue nav pills as `li.nav-item > a.nav-link`;
    // the anchor does not consistently expose role=tab.
    // Clone the complete `li` so Vue's tab list sees a real sibling tab;
    // older/test DOMs that expose the link directly continue to work.
    const referenceItem = parentOf(reference);
    const itemRole = nodeAttribute(referenceItem, 'role').toLowerCase();
    const referenceHasWrapper = referenceItem && (
      text(referenceItem.tagName).toLowerCase() === 'li' ||
      itemRole === 'presentation' ||
      (!isTabList(referenceItem) && isTabList(parentOf(referenceItem))) ||
      (nodeAttribute(reference, 'role').toLowerCase() === 'tab' && parentOf(referenceItem) &&
        text(parentOf(referenceItem).tagName).toLowerCase() === 'ul')
    );
    const tabItem = referenceHasWrapper && typeof referenceItem.cloneNode === 'function'
      ? referenceItem.cloneNode(true)
      : null;
    const parent = tabItem ? parentOf(referenceItem) : referenceItem;
    if (!parent) return null;
    const tab = tabItem
      ? (typeof tabItem.querySelector === 'function' && tabItem.querySelector('.nav-link,[role="tab"],a,button')) || tabItem
      : (reference && typeof reference.cloneNode === 'function'
        ? reference.cloneNode(true)
        : documentLike.createElement(options.tabTag || 'button'));
    tab.type = 'button';
    tab.textContent = options.label || 'Sorcery校对';
    tab.setAttribute?.('id', `${TAB_MARKER}-button`);
    tab.setAttribute?.('role', 'tab');
    tab.setAttribute?.(`data-${TAB_MARKER}`, 'tab');
    // Keep an explicit marker comparison for SPA remount probes; Vue may
    // replace the cloned native item while leaving other sidebar DOM intact.
    // Remount identity invariant: data-${TAB_MARKER} === 'tab'.
    tab.__sorceryTabMarker = tab.getAttribute?.(`data-${TAB_MARKER}`) === 'tab';
    tab.setAttribute?.('aria-selected', 'false');
    const panel = options.element || documentLike.createElement(options.panelTag || 'section');
    if (!nodeAttribute(panel, 'id')) panel.setAttribute?.('id', `${TAB_MARKER}-panel`);
    panel.setAttribute?.(`data-${TAB_MARKER}`, 'panel');
    panel.setAttribute?.('role', 'tabpanel');
    panel.setAttribute?.('aria-labelledby', `${TAB_MARKER}-button`);
    tab.setAttribute?.('aria-controls', nodeAttribute(panel, 'id') || `${TAB_MARKER}-panel`);
    if (options.content != null && !options.element) panel.textContent = text(options.content);
    const panelParent = options.panelParent || findPanelParent(reference, parent, documentLike, rightSidebar);
    if (!panelParent || (rightSidebar && !nodeWithin(panelParent, rightSidebar))) return null;
    if (panel?.style) {
      panel.style.minHeight = '0';
      panel.style.height = '100%';
      panel.style.maxHeight = '100%';
      panel.style.flexDirection = 'column';
      panel.style.flex = '1 1 auto';
    }
    const setTabControlActive = (control, active) => {
      if (!control) return;
      control.setAttribute?.('aria-selected', active ? 'true' : 'false');
      if (control.classList && typeof control.classList.toggle === 'function') {
        control.classList.toggle('active', active);
        control.classList.toggle('is-active', active);
      }
    };
    // Cloning a currently-active native li copies the anchor's active state;
    // the new Sorcery tab starts hidden and must not become a second active
    // control until explicitly shown.
    setTabControlActive(tab, false);
    setHidden(panel, true);
    if (panel.style) panel.style.display = 'none';
    const insertionReference = tabItem ? referenceItem : reference;
    if (typeof parent.insertBefore === 'function') parent.insertBefore(tabItem || tab, insertionReference.nextSibling || null);
    else if (typeof parent.appendChild === 'function') parent.appendChild(tabItem || tab);
    if (typeof panelParent.appendChild === 'function' && parentOf(panel) !== panelParent) panelParent.appendChild(panel);
    const concealment = `data-${TAB_MARKER}-concealed`;
    const concealStyle = documentLike.createElement('style');
    concealStyle.textContent = `[${concealment}="true"]{display:none!important}`;
    (documentLike.head || panel).appendChild(concealStyle);
    let visible = false;
    let destroyed = false;
    let restoreParent = [];
    let restoreTabs = [];
    let panelObserver;
    const concealedPanels = new Set();
    const nativeTabs = () => elementChildren(parent).map(tabControl).filter(control => control !== tab && isReferenceTab(control));
    const syncNativePanels = () => {
      if (!visible) return;
      const nativePanels = new Set(elementChildren(panelParent).filter(node => node !== panel && node !== (tabItem || tab)
        && !nodeWithin(parent, node) && (panelParent !== parent || !isReferenceTab(tabControl(node)))));
      for (const node of concealedPanels) {
        if (nativePanels.has(node)) continue;
        node.removeAttribute?.(concealment);
        concealedPanels.delete(node);
      }
      for (const node of nativePanels) {
        if (!concealedPanels.has(node)) node.setAttribute?.(concealment, 'true');
        concealedPanels.add(node);
      }
    };
    const show = () => {
      if (visible || destroyed) return controller;
      visible = true;
      const fitsParent = hasPanelHeight(panelParent, documentLike);
      if (panelParent.style && panelParent !== documentLike.body) {
        const layout = { minHeight: '0', display: 'flex', flexDirection: 'column' };
        if (!fitsParent) layout.height = '100%';
        restoreParent = Object.keys(layout).map(property => saveInlineStyle(panelParent, property));
        Object.assign(panelParent.style, layout);
      }
      restoreTabs = nativeTabs().map(control => {
        const selected = control.getAttribute?.('aria-selected');
        const active = hasClassToken(control, 'active');
        const isActive = hasClassToken(control, 'is-active');
        setTabControlActive(control, false);
        return () => {
          restoreAttribute(control, 'aria-selected', selected);
          control.classList?.toggle('active', active);
          control.classList?.toggle('is-active', isActive);
        };
      });
      syncNativePanels();
      if (view.MutationObserver) {
        panelObserver = new view.MutationObserver(syncNativePanels);
        panelObserver.observe(panelParent, { childList: true });
      }
      setHidden(panel, false);
      if (panel.style) {
        panel.style.display = 'flex';
        panel.style.maxHeight = fitsParent ? '100%' : 'calc(100dvh - 3rem)';
      }
      setTabControlActive(tab, true);
      options.onShow?.(panel);
      return controller;
    };
    const hide = ({ restoreNative = true } = {}) => {
      if (!visible) return controller;
      visible = false;
      setHidden(panel, true);
      if (panel.style) panel.style.display = 'none';
      setTabControlActive(tab, false);
      if (restoreNative) restoreTabs.forEach(restore => restore());
      panelObserver?.disconnect();
      panelObserver = null;
      concealedPanels.forEach(node => node.removeAttribute?.(concealment));
      concealedPanels.clear();
      restoreParent.forEach(restore => restore());
      restoreTabs = [];
      restoreParent = [];
      return controller;
    };
    const toggle = () => visible ? hide() : show();
    const click = (event) => {
      event?.preventDefault?.();
      event?.stopPropagation?.();
      show();
    };
    tab.addEventListener?.('click', click);
    tab.addEventListener?.('mousedown', click);
    const nativeClick = (event) => {
      if (visible && nativeTabs().some(control => nodeWithin(event?.target, control))) hide({ restoreNative: false });
    };
    parent.addEventListener?.('click', nativeClick, true);
    const controller = {
      tab,
      panel,
      show,
      hide,
      toggle,
      isVisible: () => visible,
      isCurrentActive: () => visible && nodeAttribute(tab, 'aria-selected').toLowerCase() === 'true',
      currentActive: () => visible,
      element: panel,
      open: show,
      close: hide,
      activate: show,
      deactivate: hide,
      destroy: () => {
        hide();
        destroyed = true;
        parent.removeEventListener?.('click', nativeClick, true);
        tab.removeEventListener?.('click', click);
        tab.removeEventListener?.('mousedown', click);
        delete tab.__sorceryTabController;
        concealStyle.remove?.();
        (tabItem || tab).remove?.();
        panel.remove?.();
      },
    };
    tab.__sorceryTabController = controller;
    if (options.visible) show();
    return controller;
  }

  function findCandidates(target, rows = []) {
    const list = Array.isArray(rows) ? rows : [];
    if (target && typeof target === 'object' && Array.isArray(target.candidates)) return target.candidates.slice();
    const targetKey = rowKey(target);
    if (targetKey) {
      let byKey = list.filter(row => rowKey(row) === targetKey);
      const fileId = rowFileId(target);
      if (fileId != null) byKey = byKey.filter(row => rowFileId(row) === fileId);
      const index = rowIndex(target);
      if (index != null) byKey = byKey.filter(row => rowIndex(row) === index);
      return byKey;
    }
    // Numeric API ids are direct navigation coordinates, not a substitute for
    // a mismatching ParaTranz key.  They are allowed only when no key exists.
    const targetId = rowId(target);
    if (targetId != null) {
      const byId = list.filter(row => rowId(row) === targetId);
      return byId.length ? byId : (target && typeof target === 'object' ? [target] : []);
    }
    // A current DOM element is already an explicit selection. Never turn its
    // original/source text into a search for a different entry.
    return target && typeof target === 'object' && target.element ? [target] : [];
  }

  function setQuery(locationLike, updates, options = {}) {
    const url = locationUrl(locationLike);
    Object.entries(updates || {}).forEach(([key, value]) => {
      if (value == null || value === '') url.searchParams.delete(key);
      else url.searchParams.set(key, text(value));
    });
    const next = `${url.pathname}${url.search}${url.hash}`;
    const history = options.history || global.history;
    if (history && typeof history.pushState === 'function' && options.reload !== true) {
      history.pushState({}, '', next);
      if (typeof global.dispatchEvent === 'function' && global.Event) {
        try { global.dispatchEvent(new global.Event('popstate')); } catch (_) { /* test DOM */ }
      }
      return { method: 'history', url: next };
    }
    if (locationLike && typeof locationLike.assign === 'function') locationLike.assign(next);
    else if (locationLike) locationLike.href = next;
    return { method: 'location', url: next };
  }

  function clickVisibleString(id, documentLike = global.document, target = null) {
    if (target?.element && clickElement(target.element)) return target;
    const numericId = numberId(id);
    const targetKey = rowKey(target);
    const rows = visibleStringRows(documentLike);
    let candidates = numericId == null ? [] : rows.filter(row => row.id === numericId);
    if (!candidates.length && targetKey) {
      candidates = rows.filter(row => row.key === targetKey);
      const fileId = rowFileId(target);
      if (fileId != null) candidates = candidates.filter(row => rowFileId(row) == null || rowFileId(row) === fileId);
      const index = rowIndex(target);
      if (index != null) candidates = candidates.filter(row => rowIndex(row) === index);
    }
    const candidate = candidates.length === 1 ? candidates[0] : null;
    return candidate && clickElement(candidate.element) ? candidate : null;
  }

  function pageForRow(row, rows, pageSize = 100) {
    const size = Math.max(1, Number(pageSize) || 100);
    const index = Array.isArray(rows) ? rows.indexOf(row) : -1;
    return index < 0 ? null : Math.floor(index / size) + 1;
  }

  function navigateTo(target, options = {}) {
    const rows = Array.isArray(options.rows) ? options.rows : [];
    const candidates = findCandidates(target, rows);
    if (candidates.length !== 1) return { status: candidates.length ? 'multiple' : 'missing', candidates };
    const row = candidates[0];
    const id = rowId(row);
    const documentLike = options.document || global.document;
    const desiredFileId = numberId(options.fileId) ?? rowFileId(row);
    const activeFileId = currentFileId(options.location || global.location);
    if ((desiredFileId == null || activeFileId == null || desiredFileId === activeFileId)
      && clickVisibleString(id, documentLike, row)) return { status: 'clicked', row, candidates };
    const page = pageForRow(row, rows, options.pageSize);
    const current = currentPage(options.location || global.location);
    const updates = {};
    if (options.fileId != null) updates.file = options.fileId;
    else if (desiredFileId != null) updates.file = desiredFileId;
    if (id != null) {
      // ParaTranz's Strings view consumes route.query.id in onLoad() and then
      // selects the matching row. `anchor` only searches the already-loaded
      // page, so it cannot reliably cross pages.
      updates.id = id;
      updates.page = null;
      updates.anchor = null;
    } else if (page != null && page !== current) {
      updates.page = page;
    }
    if (!Object.keys(updates).length) return { status: 'missing', row, candidates };
    const navigation = setQuery(options.location || global.location, updates, options);
    return { status: 'navigated', row, candidates, page, navigation };
  }

  function onSentenceChange(listener, options = {}) {
    return subscribeCurrent((row, event) => listener(options.raw ? (row || null) : (row ? (row.index ?? rowIndex(row)) : null), event), options);
  }

  return {
    TAB_MARKER,
    currentFileId,
    currentPage,
    stringIdFromText,
    visibleStringRows,
    currentStringRow,
    currentStringId,
    currentEditorState,
    currentEditorRow,
    currentUserIdentity,
    requestAsCurrentUser,
    observeCurrent,
    subscribeCurrent,
    findTabReference,
    mountPanel,
    hasPanelHeight,
    onSentenceChange,
    findCandidates,
    pageForRow,
    setQuery,
    clickVisibleString,
    navigateTo,
  };
});

/* ---- 46-layout.js ---- */
// sorcery-paratranz-review:module=46-layout
// Resizable right-column layout core.  UI modules provide the actual handle;
// this module only owns pointer interaction, sizing and persistence.
(function installReviewLayout(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.layout = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createReviewLayout(global) {
  'use strict';

  const WIDTH_KEY = 'sorcery-paratranz-sidebar-right-width';
  const DEFAULTS = Object.freeze({ minWidth: 240, maxWidth: 560, minEditorWidth: 360, initialWidth: 320 });

  function finite(value, fallback) {
    const number = Number(value);
    return Number.isFinite(number) ? number : fallback;
  }

  function element(value, documentLike, selector) {
    if (value && typeof value === 'object') return value;
    if (typeof value === 'string' && documentLike?.querySelector) {
      try { return documentLike.querySelector(value); } catch (_) { return null; }
    }
    if (selector && documentLike?.querySelector) {
      try { return documentLike.querySelector(selector); } catch (_) { return null; }
    }
    return null;
  }

  function viewportWidth(options = {}) {
    const explicit = typeof options.viewportWidth === 'function' ? options.viewportWidth() : options.viewportWidth;
    if (Number.isFinite(Number(explicit)) && Number(explicit) > 0) return Number(explicit);
    const container = options.container;
    if (container && typeof container === 'object') {
      let width = 0;
      try {
        const rect = container.getBoundingClientRect?.();
        width = Number(rect?.width) || Number(container.clientWidth) || 0;
      } catch (_) { width = Number(container.clientWidth) || 0; }
      if (width > 0) return width;
    }
    const documentLike = options.document || global?.document;
    const view = documentLike?.defaultView || global;
    const candidates = [view?.innerWidth, documentLike?.documentElement?.clientWidth, documentLike?.body?.clientWidth];
    return candidates.find(value => Number.isFinite(Number(value)) && Number(value) > 0) || 0;
  }

  function clampSidebarWidth(width, options = {}) {
    const viewport = viewportWidth(options);
    const minWidth = Math.max(0, finite(options.minWidth, DEFAULTS.minWidth));
    const maxWidth = Math.max(minWidth, finite(options.maxWidth, DEFAULTS.maxWidth));
    const minEditorWidth = Math.max(0, finite(options.minEditorWidth, DEFAULTS.minEditorWidth));
    const available = viewport > 0 ? Math.max(0, viewport - minEditorWidth) : maxWidth;
    const high = Math.min(maxWidth, available);
    const low = Math.min(minWidth, high);
    const candidate = finite(width, low);
    return Math.min(high, Math.max(low, candidate));
  }

  function readStorage(storage, key, fallback) {
    if (!storage) return fallback;
    try {
      if (typeof storage.loadWidth === 'function') return storage.loadWidth(key, fallback);
      if (typeof storage.load === 'function') return storage.load(key, fallback);
      if (typeof storage.get === 'function') return storage.get(key, fallback);
      if (typeof storage.read === 'function') return storage.read(key, fallback);
    } catch (_) { /* private mode or unavailable adapter */ }
    return fallback;
  }

  function writeStorage(storage, key, value) {
    if (!storage) return false;
    try {
      if (typeof storage.saveWidth === 'function') { storage.saveWidth(value, key); return true; }
      if (typeof storage.save === 'function') { storage.save(key, value); return true; }
      if (typeof storage.set === 'function') { storage.set(key, value); return true; }
      if (typeof storage.write === 'function') { storage.write(key, value); return true; }
    } catch (_) { /* private mode or unavailable adapter */ }
    return false;
  }

  function isSupportedLayout({ editor, sidebar, container, handle, document = global?.document }) {
    if (!container || !editor || !sidebar || editor === sidebar) return false;
    const parentOf = node => node.parentElement || node.parentNode;
    if (parentOf(editor) !== container || parentOf(sidebar) !== container
      || (handle && parentOf(handle) !== container)) return false;
    const view = document?.defaultView || global;
    const styleOf = node => view?.getComputedStyle?.(node) || node.style;
    const parentStyle = styleOf(container);
    if ((view?.getComputedStyle || parentStyle?.display) && !['flex', 'inline-flex'].includes(parentStyle?.display)) return false;
    if (!['row', 'row-reverse'].includes(parentStyle?.flexDirection || 'row')) return false;
    const columns = Array.from(container.children || []).filter(node => {
      if (node === handle || node.hidden || node.getAttribute?.('data-sorcery-layout-resize') === 'true'
        || (node.nodeType != null && node.nodeType !== 1)) return false;
      const style = styleOf(node);
      return style?.display !== 'none' && !['hidden', 'collapse'].includes(style?.visibility);
    });
    return columns.length === 2 && columns.includes(editor) && columns.includes(sidebar);
  }

  function setStyle(node, property, value) {
    if (!node?.style) return;
    if (property.startsWith('--') && typeof node.style.setProperty === 'function') node.style.setProperty(property, value);
    else node.style[property] = value;
  }

  function saveStyles(node, properties) {
    if (!node?.style) return () => {};
    const { style } = node;
    const values = properties.map(property => {
      const name = property.replace(/[A-Z]/g, letter => `-${letter.toLowerCase()}`);
      return { property, name, value: style.getPropertyValue?.(name) ?? style[property], priority: style.getPropertyPriority?.(name) };
    });
    return () => {
      for (const { property, name, value, priority } of values) {
        if (typeof style.getPropertyValue === 'function') {
          if (value) style.setProperty(name, value, priority);
          else style.removeProperty(name);
        } else if (property.startsWith('--') && !value) style.removeProperty?.(property);
        else setStyle(node, property, value ?? '');
      }
    };
  }

  function createLayoutController(options = {}) {
    const documentLike = options.document || global?.document;
    const view = documentLike?.defaultView || global;
    const editor = element(options.editor, documentLike, '.editor');
    const sidebar = element(options.sidebar, documentLike, '.sidebar-right');
    const handle = element(options.handle, documentLike, '[data-sorcery-layout-resize],.sorcery-layout-resize-handle');
    const container = element(options.container, documentLike) || editor?.parentElement || editor?.parentNode;
    const supported = () => isSupportedLayout({ editor, sidebar, container, handle, document: documentLike });
    if (!supported()) return null;
    const storage = options.storage || null;
    const key = options.storageKey || WIDTH_KEY;
    const settings = { ...DEFAULTS, ...options, container };
    const initial = clampSidebarWidth(options.initialWidth != null ? options.initialWidth : readStorage(storage, key, DEFAULTS.initialWidth), settings);
    const widthProperty = '--pt-sidebar-right-width';
    const restore = [
      saveStyles(editor, ['width', 'flexBasis', widthProperty]),
      saveStyles(sidebar, ['width', 'flexBasis', 'maxWidth', widthProperty]),
      saveStyles(handle, ['cursor', 'touchAction', 'left', 'right', widthProperty]),
    ];
    const position = view?.getComputedStyle?.(container)?.position || container.style?.position;
    if (handle && (!position || position === 'static')) {
      restore.push(saveStyles(container, ['position']));
      setStyle(container, 'position', 'relative');
    }
    let width = initial;
    let destroyed = false;
    let activePointer = null;
    let startWidth = width;
    let startX = 0;
    let sidebarOnLeft = false;
    let observer;
    const change = typeof options.onChange === 'function' ? options.onChange : () => {};

    function checkLayout() {
      if (destroyed) return false;
      if (supported()) return true;
      destroy();
      options.onInvalid?.();
      return false;
    }

    function apply(next, persist = false) {
      if (!checkLayout()) return width;
      width = clampSidebarWidth(next, settings);
      const px = `${Math.round(width)}px`;
      setStyle(sidebar, widthProperty, px);
      setStyle(editor, widthProperty, px);
      setStyle(handle, widthProperty, px);
      setStyle(sidebar, 'width', px);
      setStyle(sidebar, 'flexBasis', px);
      setStyle(sidebar, 'maxWidth', px);
      setStyle(editor, 'width', `calc(100% - ${px})`);
      setStyle(editor, 'flexBasis', `calc(100% - ${px})`);
      if (handle) {
        sidebarOnLeft = sidebar.getBoundingClientRect?.()?.left < editor.getBoundingClientRect?.()?.left;
        setStyle(handle, 'left', sidebarOnLeft ? `var(${widthProperty})` : 'auto');
        setStyle(handle, 'right', sidebarOnLeft ? 'auto' : `var(${widthProperty})`);
      }
      change(width, { width, persisted: Boolean(persist), source: persist ? 'pointerup' : 'programmatic' });
      if (persist) writeStorage(storage, key, width);
      return width;
    }
    function pointerIdOf(event) { return event?.pointerId == null ? 1 : event.pointerId; }
    function begin(event) {
      if (!handle || (event?.button != null && event.button !== 0) || !checkLayout()) return;
      activePointer = pointerIdOf(event);
      startWidth = width;
      startX = finite(event?.clientX, 0);
      try { handle.setPointerCapture?.(activePointer); } catch (_) { /* unsupported in test DOM */ }
      setStyle(handle, 'cursor', 'col-resize');
      event?.preventDefault?.();
    }
    function move(event) {
      if (activePointer == null || pointerIdOf(event) !== activePointer) return;
      const movement = finite(event?.clientX, startX) - startX;
      const next = startWidth + (sidebarOnLeft ? movement : -movement);
      apply(next, false);
      event?.preventDefault?.();
    }
    function finish(event, persist = true) {
      if (activePointer == null || (event?.pointerId != null && pointerIdOf(event) !== activePointer) || !checkLayout()) return;
      const pointer = activePointer;
      activePointer = null;
      try { handle.releasePointerCapture?.(pointer); } catch (_) { /* unsupported */ }
      setStyle(handle, 'cursor', 'col-resize');
      if (persist) writeStorage(storage, key, width);
    }
    function onResize() { apply(width, false); }

    apply(initial, false);
    const cancelHandler = event => finish(event, false);
    const lostCaptureHandler = event => finish(event, false);
    const cancelWindowHandler = event => finish(event, false);
    if (handle?.addEventListener) {
      setStyle(handle, 'touchAction', 'none');
      setStyle(handle, 'cursor', 'col-resize');
      handle.addEventListener('pointerdown', begin);
      handle.addEventListener('pointermove', move);
      handle.addEventListener('pointerup', finish);
      handle.addEventListener('pointercancel', cancelHandler);
      handle.addEventListener('lostpointercapture', lostCaptureHandler);
    }
    view?.addEventListener?.('pointerup', finish, true);
    view?.addEventListener?.('pointercancel', cancelWindowHandler, true);
    view?.addEventListener?.('resize', onResize);
    if (view?.MutationObserver) {
      const attributes = { attributes: true, attributeFilter: ['class', 'hidden', 'style'] };
      const watchColumns = () => {
        observer.observe(container, { ...attributes, childList: true });
        for (const child of container.children) {
          if (child !== handle) observer.observe(child, attributes);
        }
      };
      observer = new view.MutationObserver(records => {
        if (checkLayout() && records.some(({ type }) => type === 'childList')) {
          observer.disconnect();
          watchColumns();
        }
      });
      watchColumns();
    }

    function destroy() {
      if (destroyed) return;
      destroyed = true;
      observer?.disconnect();
      if (activePointer != null) {
        try { handle?.releasePointerCapture?.(activePointer); } catch (_) { /* unsupported */ }
      }
      activePointer = null;
      handle?.removeEventListener?.('pointerdown', begin);
      handle?.removeEventListener?.('pointermove', move);
      handle?.removeEventListener?.('pointerup', finish);
      handle?.removeEventListener?.('pointercancel', cancelHandler);
      handle?.removeEventListener?.('lostpointercapture', lostCaptureHandler);
      view?.removeEventListener?.('pointerup', finish, true);
      view?.removeEventListener?.('pointercancel', cancelWindowHandler, true);
      view?.removeEventListener?.('resize', onResize);
      restore.forEach(restoreStyles => restoreStyles());
    }

    return {
      getWidth: () => width,
      setWidth: (next, setOptions = {}) => apply(next, Boolean(setOptions.persist)),
      clampWidth: next => clampSidebarWidth(next, settings),
      isDragging: () => activePointer != null,
      editor,
      sidebar,
      handle,
      destroy,
    };

  }

  return { WIDTH_KEY, DEFAULTS, clampSidebarWidth, createLayoutController, isSupportedLayout };
});

/* ---- 47-popout.js ---- */
// sorcery-paratranz-review:module=47-popout

/*
 * A small, dependency-free transport for the optional review pop-out.
 *
 * The parent page remains the source of truth.  This module only transports
 * already-rendered review state; credentials are deliberately excluded from
 * both the URL and state messages.  It is also usable in a userscript test
 * harness where `window`, `BroadcastChannel`, or a real child window do not
 * exist.
 */
(function installPopout(host, factory) {
  'use strict';
  const api = factory(host);
  if (host) {
    const namespace = host.SorceryParaTranz || (host.SorceryParaTranz = {});
    namespace.popout = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createPopoutApi(global) {
  'use strict';

  const MESSAGE_KIND = 'sorcery-paratranz-review';
  const POP_OUT_FLAG = 'sorceryReview';
  const DEFAULT_TARGET = 'sorcery-paratranz-review-popout';
  const DEFAULT_FEATURES = 'popup,width=1280,height=900,resizable=yes,scrollbars=yes';
  const SHELL_ROOT_ID = 'sorcery-paratranz-review';
  // Keep the bootstrap style separate from 50-ui's full stylesheet. The UI
  // module can therefore mount into this root and replace/remove this style
  // without its getElementById singleton guard mistaking the bootstrap CSS
  // for the production sheet.
  const SHELL_STYLE_ID = 'sorcery-paratranz-review-shell-style';
  // Keep the pop-out a deliberately inert document.  The review UI module
  // owns rendering into this root when it is available; no ParaTranz markup,
  // URL, or caller-provided state is ever written into the child document.
  const SHELL_HTML = '<!doctype html><html><head><style id="' + SHELL_STYLE_ID + '">html,body{margin:0;min-height:100%;background:#fff;color:#222;font:14px/1.5 system-ui,sans-serif}body{padding:16px;box-sizing:border-box}#' + SHELL_ROOT_ID + '{display:block;min-height:calc(100vh - 32px);box-sizing:border-box}</style></head><body><section id="' + SHELL_ROOT_ID + '" class="sorcery-review-tab" data-sorcery-popout-shell="true" role="tabpanel"></section></body></html>';
  // Use a broad key check: camelCase names such as `accessToken` must be
  // treated exactly like snake_case `access_token` when sanitising URLs and
  // snapshots.  Values are never inspected or logged.
  const SENSITIVE_KEY = /(token|secret|password|credential|authorization|bearer)/i;
  let idSerial = 0;

  function text(value) {
    return value == null ? '' : String(value);
  }

  function randomPart() {
    try {
      if (global?.crypto?.randomUUID) return global.crypto.randomUUID();
      if (global?.crypto?.getRandomValues) {
        const bytes = new Uint32Array(3);
        global.crypto.getRandomValues(bytes);
        return [...bytes].map(value => value.toString(36)).join('-');
      }
    } catch (_) { /* a deterministic fallback is fine for a per-page id */ }
    return `${Date.now().toString(36)}-${Math.random().toString(36).slice(2)}`;
  }

  function makeId(prefix) {
    idSerial += 1;
    return `${prefix}${randomPart()}-${idSerial.toString(36)}`;
  }

  function ownOrigin(root) {
    try {
      if (root?.location?.origin && root.location.origin !== 'null') return root.location.origin;
      // about:blank inherits its opener's security origin, even though its
      // Location reports "null". postMessage cannot use that string as an
      // origin. Accessing opener.location also verifies same-origin access.
      if (root?.location?.href === 'about:blank' && root.opener?.location?.origin
        && root.opener.location.origin !== 'null') return root.opener.location.origin;
      return new URL(root?.location?.href || 'https://paratranz.cn/').origin;
    } catch (_) {
      return 'https://paratranz.cn';
    }
  }

  function omitSensitiveParams(url) {
    for (const key of [...url.searchParams.keys()]) {
      if (SENSITIVE_KEY.test(key)) url.searchParams.delete(key);
    }
    // A hash can be copied into logs just as easily as a query string.
    if (url.hash) {
      try {
        const hash = new URLSearchParams(url.hash.slice(1));
        let changed = false;
        for (const key of [...hash.keys()]) {
          if (SENSITIVE_KEY.test(key)) {
            hash.delete(key);
            changed = true;
          }
        }
        if (changed) url.hash = hash.toString() ? `#${hash}` : '';
      } catch (_) { /* opaque hashes are retained */ }
    }
    return url;
  }

  function popoutUrl(root, value) {
    const origin = ownOrigin(root);
    let url;
    try {
      url = new URL(value || root?.location?.href || '/', root?.location?.href || `${origin}/`);
    } catch (_) {
      url = new URL('/', `${origin}/`);
    }
    // Never allow an arbitrary URL to become the transport target.  A caller
    // may pass a relative path, but the opened document must be same-origin.
    if (url.origin !== origin) url = new URL(root?.location?.href || '/', `${origin}/`);
    omitSensitiveParams(url);
    // The mode marker is intentionally the only parameter we add.  Channel
    // and session ids are private runtime values exchanged over postMessage;
    // keeping them out of the URL avoids leaking them via history/referrers.
    url.searchParams.set(POP_OUT_FLAG, 'popout');
    return url.href;
  }

  function cloneState(value, seen = new WeakSet()) {
    if (value == null || typeof value !== 'object') return value;
    if (seen.has(value)) return null;
    seen.add(value);
    if (Array.isArray(value)) {
      const result = value.map(item => cloneState(item, seen));
      seen.delete(value);
      return result;
    }
    const result = {};
    for (const [key, child] of Object.entries(value)) {
      if (SENSITIVE_KEY.test(key)) continue;
      result[key] = cloneState(child, seen);
    }
    seen.delete(value);
    return result;
  }

  function buildShellDom(documentLike) {
    if (!documentLike?.createElement) return false;
    const html = documentLike.documentElement || documentLike.appendChild?.(documentLike.createElement('html'));
    if (!html) return false;
    const head = documentLike.head || html.appendChild?.(documentLike.createElement('head'));
    const body = documentLike.body || html.appendChild?.(documentLike.createElement('body'));
    if (!head || !body) return false;
    // Remove any stale page DOM before appending the inert review shell.
    head.replaceChildren?.();
    body.replaceChildren?.();
    const style = documentLike.createElement('style');
    style.id = SHELL_STYLE_ID;
    style.textContent = SHELL_HTML.match(/<style id="[^>]+">([\s\S]*?)<\/style>/)?.[1] || '';
    const root = documentLike.createElement('section');
    root.id = SHELL_ROOT_ID;
    root.className = 'sorcery-review-tab';
    root.setAttribute?.('data-sorcery-popout-shell', 'true');
    root.setAttribute?.('role', 'tabpanel');
    head.append(style);
    body.append(root);
    return true;
  }

  function writeShell(popup) {
    let documentLike;
    try { documentLike = popup?.document; } catch (_) { return false; }
    if (!documentLike) return false;
    try {
      if (typeof documentLike.open === 'function' && typeof documentLike.write === 'function' && typeof documentLike.close === 'function') {
        documentLike.open();
        documentLike.write(SHELL_HTML);
        documentLike.close();
        return true;
      }
      return buildShellDom(documentLike);
    } catch (_) {
      // Some browser contexts deny document.write; the DOM path is safer and
      // still guarantees that only our static shell is left in the popup.
      try { return buildShellDom(documentLike); } catch (_) { return false; }
    }
  }

  function shellRoot(popup) {
    try { return popup?.document?.getElementById?.(SHELL_ROOT_ID) || null; } catch (_) { return null; }
  }

  function isWindowClosed(value) {
    if (!value) return true;
    try { return value.closed === true; } catch (_) { return true; }
  }

  function createPopout(options = {}) {
    const root = options.window || global;
    const role = options.role === 'child' || options.child ? 'child' : 'parent';
    let channelId = text(options.channelId || (role === 'parent' ? makeId('sorcery-review-') : ''));
    let sessionId = text(options.sessionId || (role === 'parent' ? makeId('session-') : ''));
    const targetOrigin = ownOrigin(root);
    const listeners = new Set();
    const disconnectListeners = new Set();
    const closeListeners = new Set();
    let popup = options.popup || (role === 'child' ? root?.opener || null : null);
    let channel = null;
    let monitor = null;
    let closed = false;
    let disconnected = false;
    let handshakeComplete = role === 'parent' || Boolean(channelId && sessionId);
    let reviewContent = null;
    let mount = typeof options.mount === 'function' ? options.mount : null;

    function message(type, payload) {
      const result = { kind: MESSAGE_KIND, type, channelId, sessionId };
      if (payload !== undefined) result.payload = cloneState(payload);
      return result;
    }

    function emitDisconnect(reason) {
      if (disconnected || closed) return false;
      disconnected = true;
      disconnectListeners.forEach(listener => {
        try { listener(reason || 'opener-disconnected', manager); } catch (_) { /* listener isolation */ }
      });
      return true;
    }

    function connectionPeer() {
      return role === 'child' ? (root?.opener || popup) : popup;
    }

    function checkConnection() {
      if (closed) return false;
      const peer = connectionPeer();
      const openerSlot = role === 'child' && root && ('opener' in Object(root));
      if (!peer || isWindowClosed(peer) || (openerSlot && !root.opener)) {
        emitDisconnect(role === 'child' ? 'opener-disconnected' : 'popout-closed');
        return false;
      }
      return true;
    }

    function sendToPeer(packet, destination) {
      const peer = destination || connectionPeer();
      if (!peer || isWindowClosed(peer)) {
        // Parent state may be prepared before the first user click opens a
        // popup; that is not a disconnect and should remain retryable.
        if (role === 'parent' && !popup && !destination) return false;
        checkConnection();
        return false;
      }
      try {
        if (typeof peer.postMessage === 'function') peer.postMessage(packet, targetOrigin);
        else return false;
        return true;
      } catch (_) {
        emitDisconnect('postMessage-failed');
        return false;
      }
    }

    function onChannelMessage(event) {
      handleMessage({ data: event?.data, origin: targetOrigin, source: null });
    }

    function startChannel() {
      if (channel || !channelId || typeof root?.BroadcastChannel !== 'function') return channel;
      try {
        channel = new root.BroadcastChannel(channelId);
        channel.addEventListener?.('message', onChannelMessage);
      } catch (_) { channel = null; }
      return channel;
    }

    function startMonitor() {
      if (monitor || options.autoMonitor === false) return;
      const set = root?.setInterval || global?.setInterval;
      if (typeof set !== 'function') return;
      monitor = set(() => { checkConnection(); }, Number(options.monitorInterval) || 500);
    }

    function stopMonitor() {
      if (monitor == null) return;
      const clear = root?.clearInterval || global?.clearInterval;
      if (typeof clear === 'function') clear(monitor);
      monitor = null;
    }

    function attach(target) {
      if (target) popup = target;
      startChannel();
      root?.addEventListener?.('message', handleMessage);
      startMonitor();
      if (role === 'child') {
        if (!handshakeComplete) {
          sendToPeer({ kind: MESSAGE_KIND, type: 'hello', protocol: 1 }, root?.opener || popup);
        } else {
          const ready = message('ready');
          sendToPeer(ready, root?.opener || popup);
          channel?.postMessage?.(ready);
        }
      }
      return manager;
    }

    function open(initialState) {
      if (closed) return null;
      let shellNeedsBootstrap = false;
      if (popup && !isWindowClosed(popup)) {
        popup.focus?.();
        // Re-opening must not erase a live child UI; only rebuild a window
        // that was externally navigated away from our shell.
        shellNeedsBootstrap = !shellRoot(popup);
      } else if (role === 'parent') {
        const opener = options.open || root?.open;
        if (typeof opener !== 'function') return null;
        // Open an about:blank same-origin document and replace it with our
        // inert review shell.  Navigating to ParaTranz would load its page
        // layout and can leak URL/query state; all review data travels below
        // through the origin- and source-checked message channel.
        popup = opener.call(root, '', options.stableName || options.target || DEFAULT_TARGET, options.features || DEFAULT_FEATURES);
        shellNeedsBootstrap = true;
      }
      if (shellNeedsBootstrap) writeShell(popup);
      // Install the parent message listener before mounting any child UI. The
      // child mount may synchronously attach and send its hello handshake.
      attach(popup);
      // Consumers such as 50-ui may mount the complete review panel directly
      // into this document. The callback receives only the isolated shell
      // document/root; it never needs to inspect or navigate ParaTranz DOM.
      if (typeof options.onShellReady === 'function') {
        try { options.onShellReady(popup?.document || null, shellRoot(popup), popup); } catch (_) { /* optional mount hook */ }
      }
      const init = message('init', initialState === undefined ? undefined : { review: initialState });
      sendToPeer(init);
      if (initialState !== undefined) publish({ review: initialState });
      return popup;
    }

    function publish(payload) {
      if (closed) return false;
      const safe = cloneState(payload);
      if (safe && typeof safe === 'object' && Object.prototype.hasOwnProperty.call(safe, 'review')) reviewContent = safe.review;
      const packet = message('state', safe);
      let sent = sendToPeer(packet);
      if (!sent && channel) {
        try { channel.postMessage(packet); sent = true; } catch (_) { /* no transport */ }
      }
      return sent;
    }

    function handleMessage(event) {
      const packet = event?.data;
      if (!packet || packet.kind !== MESSAGE_KIND) return false;
      if (event?.origin && event.origin !== targetOrigin) return false;
      const peer = connectionPeer();
      if (event?.source && peer && event.source !== peer) return false;
      if (packet.type === 'hello') {
        // A hello is accepted only from the exact WindowProxy returned by
        // this manager's own window.open call.  In particular, do not accept
        // arbitrary same-origin messages while no popup is attached yet.
        if (role !== 'parent' || !popup || !event?.source || event.source !== popup) return false;
        popup = event.source;
        handshakeComplete = true;
        sendToPeer({ kind: MESSAGE_KIND, type: 'handshake', protocol: 1, channelId, sessionId }, event.source);
        startChannel();
        if (reviewContent != null) sendToPeer(message('state', { review: reviewContent }), event.source);
        return true;
      }
      if (packet.type === 'handshake') {
        if (role !== 'child' || !event?.source || (root?.opener && event.source !== root.opener)) return false;
        if (!packet.channelId || !packet.sessionId) return false;
        channelId = text(packet.channelId);
        sessionId = text(packet.sessionId);
        handshakeComplete = true;
        popup = event.source;
        startChannel();
        const ready = message('ready');
        sendToPeer(ready, event.source);
        channel?.postMessage?.(ready);
        return true;
      }
      if (!handshakeComplete || packet.channelId !== channelId || packet.sessionId !== sessionId) return false;
      if (packet.type === 'ready') {
        if (role === 'parent') {
          sendToPeer(message('init', reviewContent == null ? undefined : { review: reviewContent }), event.source || popup);
          if (reviewContent != null) sendToPeer(message('state', { review: reviewContent }), event.source || popup);
        }
        return true;
      }
      if (packet.type === 'state' || packet.type === 'init') {
        const payload = cloneState(packet.payload);
        if (payload && typeof payload === 'object' && Object.prototype.hasOwnProperty.call(payload, 'review')) {
          reviewContent = payload.review;
          if (mount) {
            try { mount(reviewContent, manager); } catch (_) { /* UI mount failures do not break transport */ }
          }
        }
        listeners.forEach(listener => {
          try { listener(payload, packet, manager); } catch (_) { /* listener isolation */ }
        });
        return true;
      }
      if (packet.type === 'close') {
        emitDisconnect('peer-closed');
        // A remote close is terminal for this transport too.  Tear down the
        // listener/channel immediately; do not attempt to notify the peer
        // again (it has already gone away).
        close({ notify: false, closeWindow: false });
        return true;
      }
      return false;
    }

    function mountReviewContent(content, callback) {
      reviewContent = cloneState(content);
      if (typeof callback === 'function') mount = callback;
      if (mount) {
        try { mount(reviewContent, manager); } catch (_) { /* UI mount failures are isolated */ }
      }
      publish({ review: reviewContent });
      return reviewContent;
    }

    function close(closeOptions = {}) {
      if (closed) return false;
      const packet = message('close');
      try { channel?.postMessage?.(packet); } catch (_) { /* closing is best effort */ }
      if (closeOptions.notify !== false) sendToPeer(packet);
      closed = true;
      stopMonitor();
      root?.removeEventListener?.('message', handleMessage);
      channel?.removeEventListener?.('message', onChannelMessage);
      channel?.close?.();
      channel = null;
      if (role === 'parent' && closeOptions.closeWindow !== false) {
        try { popup?.close?.(); } catch (_) { /* browser may deny close */ }
      }
      popup = null;
      closeListeners.forEach(listener => {
        try { listener(manager); } catch (_) { /* listener isolation */ }
      });
      listeners.clear();
      disconnectListeners.clear();
      closeListeners.clear();
      return true;
    }

    const manager = {
      role,
      get channelId() { return channelId; },
      get sessionId() { return sessionId; },
      targetOrigin,
      get popup() { return popup; },
      get channel() { return channel; },
      get reviewContent() { return reviewContent; },
      get closed() { return closed; },
      get disconnected() { return disconnected; },
      open,
      attach,
      publish,
      mountReviewContent,
      setMount(callback) { mount = typeof callback === 'function' ? callback : null; return manager; },
      onState(listener) { if (typeof listener === 'function') listeners.add(listener); return () => listeners.delete(listener); },
      onDisconnect(listener) {
        if (typeof listener !== 'function') return () => {};
        if (disconnected) {
          try { listener('opener-disconnected', manager); } catch (_) { /* listener isolation */ }
          return () => {};
        }
        disconnectListeners.add(listener);
        return () => disconnectListeners.delete(listener);
      },
      onClose(listener) { if (typeof listener === 'function') closeListeners.add(listener); return () => closeListeners.delete(listener); },
      handleMessage,
      checkConnection,
      close,
    };

    startChannel();
    if (role === 'child' && options.autoConnect !== false) attach(popup);
    return manager;
  }

  function openPopout(options = {}, initialState) {
    return createPopout(options).open(initialState);
  }

  return {
    MESSAGE_KIND,
    createPopout,
    openPopout,
    sanitizeUrl: value => popoutUrl(global, value),
  };
});

/* ---- 48-export.js ---- */
// sorcery-paratranz-review:module=48-export
(function installReviewExport(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.reviewExport = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createReviewExport(root) {
  'use strict';

  const { SHARD_RE, normalizeRoute, physicalRoute, compositeKey } = root.SorceryParaTranz?.core || require('./15-core.js');
  const { TOKEN_PATTERN, TOKEN_RE, isTemplateRow } = root.SorceryParaTranz?.sentences || require('./30-sentences.js');
  const adjacentTokens = new RegExp(`(${TOKEN_PATTERN.source})\\s+(?=${TOKEN_PATTERN.source})`, 'g');

  const AGGREGATE_NAME = 'Sorcery-ParaTranz-完整句中英对照.txt';
  const UNTRANSLATED_NAME = 'Sorcery-ParaTranz-未翻译部分.txt';
  const UNTRANSLATED_DIRECTORY = '未翻译部分';
  const DEFAULT_CONCURRENCY = 6;
  const DEFAULT_TIME_BUDGET_MS = 8;
  let directorySequence = 0;

  function valueOf(item, names) {
    for (const name of names) if (item && item[name] != null) return item[name];
    return null;
  }

  function safeRelative(value) {
    const text = typeof value === 'string' ? physicalRoute(value) : '';
    if (!text || text.startsWith('/') || /^[^/]*:/.test(text)) return '';
    const parts = text.split('/');
    return parts.some(part => !part || part === '.' || part === '..') ? '' : parts.join('/');
  }

  function physicalFilePath(file) {
    return safeRelative(valueOf(file, ['relative_path', 'relativePath', 'path', 'filePath', 'filename', 'name']));
  }

  function filePath(file) {
    const physical = physicalFilePath(file);
    if (!physical) return '';
    return safeRelative(normalizeRoute(physical));
  }

  function fileId(file) {
    const value = valueOf(file, ['id', 'file_id', 'fileId', 'file']);
    const number = /^\d+$/.test(String(value == null ? '' : value)) ? Number(value) : null;
    return Number.isSafeInteger(number) && number > 0 ? number : null;
  }

  // Only explicit transport parts share a reconstruction scope. Equal normal
  // filenames remain independent so duplicate keys cannot borrow translations.
  function readingGroups(files) {
    const groups = [];
    const sharded = new Map();
    files.forEach((file, index) => {
      const physical = physicalFilePath(file);
      const match = SHARD_RE.exec(physical);
      let group = match ? sharded.get(filePath(file)) : null;
      if (!group) {
        group = { file, index, sharded: !!match, entries: [], remaining: 0, parts: new Map(), failed: false };
        groups.push(group);
        if (match) sharded.set(filePath(file), group);
      }
      group.entries.push({ file, index, number: match ? Number(match[2]) : 0, total: match ? Number(match[3]) : 0 });
      group.remaining += 1;
    });
    for (const group of groups) {
      if (!group.sharded) continue;
      const total = group.entries[0].total;
      if (!Number.isSafeInteger(total) || total < 1
        || new Set(group.entries.map(entry => fileId(entry.file))).size !== group.entries.length
        || new Set(group.entries.map(entry => entry.number)).size !== group.entries.length
        || group.entries.some(entry => entry.total !== total || !Number.isSafeInteger(entry.number) || entry.number < 1 || entry.number > total)) {
        throw new Error('文件分片编号冲突：' + filePath(group.file));
      }
      // Merged ParaTranz files may retain an old of-N filename. The current
      // inventory, rather than an absent obsolete part, defines the read set.
      group.entries.sort((left, right) => left.number - right.number);
    }
    return groups;
  }

  function reconstructionRows(group) {
    if (!group.sharded) return group.parts.get(group.index);
    const combined = [];
    for (const entry of group.entries) {
      const rows = group.parts.get(entry.index);
      rows.forEach((row, index) => {
        const physicalIndex = valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence', 'occurrenceIndex', 'occurrence_index']) ?? index;
        // These clones are used only for export. Physical/API ownership stays
        // exact; the independent logical position prevents per-part index 0
        // from merging two equal plain rows or reordering later part content.
        combined.push({ ...row, __fileId: fileId(entry.file), __file: physicalFilePath(entry.file),
          logicalRoute: filePath(entry.file), __physicalRowIndex: physicalIndex,
          rowIndex: combined.length, __rowIndex: combined.length });
      });
    }
    return combined;
  }

  function requireRows(rows) {
    if (!Array.isArray(rows)) throw new TypeError('无法读取文件词条：响应不是数组');
    return rows;
  }

  function reviewPath(relative) {
    const parts = relative.split('/');
    const name = parts.pop();
    const dot = name.lastIndexOf('.');
    const stem = dot > 0 ? name.slice(0, dot) : name;
    parts.push(stem + '_review.txt');
    return parts.join('/');
  }

  function oneLine(value) {
    return (typeof value === 'string' ? value : '').replace(/\r\n?/g, '\n').replace(/\n/g, '\\n').trim();
  }

  function rowSource(row) {
    return oneLine(valueOf(row, ['original', 'source']));
  }

  function rowTarget(row) {
    return oneLine(valueOf(row, ['translation', 'translated']));
  }

  function ownedRows(sentence) {
    if (Array.isArray(sentence?.consumedRows)) return sentence.consumedRows;
    return Array.isArray(sentence?.rows) ? sentence.rows : sentence?.row ? [sentence.row] : [];
  }

  function uiRows(sentence) {
    return Array.isArray(sentence?.rows) ? sentence.rows : sentence?.row ? [sentence.row] : [];
  }

  function expressionIdentity(value) {
    const groups = [];
    const emptyMarkers = [];
    const finishAlternative = (group, end) => {
      const alternative = value.slice(group.start, end);
      if (alternative.trim() === '∅') group.markers.push(group.start + alternative.indexOf('∅'));
    };
    for (let index = 0; index < value.length; index += 1) {
      const character = value[index];
      if (character === '{') groups.push({ start: index + 1, markers: [] });
      else if (character === '|' && groups.length) {
        const group = groups[groups.length - 1];
        finishAlternative(group, index);
        group.start = index + 1;
      } else if (character === '}' && groups.length) {
        const group = groups.pop();
        finishAlternative(group, index);
        emptyMarkers.push(...group.markers);
      }
    }
    if (!emptyMarkers.length) return value;
    const ignored = new Set(emptyMarkers);
    return value.split('').filter((character, index) => !ignored.has(index)).join('');
  }

  function hasAuthoredTranslation(row) {
    const target = rowTarget(row);
    return !!target && expressionIdentity(target) !== expressionIdentity(rowSource(row));
  }

  function hasTranslatedContent(row) {
    // Approval also records deliberate empty translations and unchanged
    // proper names. Those completed parts must not be exported as missing.
    return hasAuthoredTranslation(row) || (Number(row?.stage) > 0
      && typeof valueOf(row, ['translation', 'translated']) === 'string');
  }

  function hasTargetChange(row) {
    const source = rowSource(row), target = rowTarget(row);
    // Generated/copied skeletons can remove only the separator between two
    // adjacent tokens while all actual leaves remain untranslated. That is
    // not a second translation sentence. Do not ignore prose whitespace or
    // language: Latin text, punctuation and confirmed empty leaves are real
    // target changes and must remain visible.
    const identity = value => expressionIdentity(value).replace(adjacentTokens, '$1');
    return (Boolean(target) && identity(target) !== identity(source))
      || (Number(row?.stage) > 0 && valueOf(row, ['translation', 'translated']) === '' && Boolean(source));
  }

  function projectSentence(sentence, sentences) {
    const complete = sentences.completeSentenceView(sentence) || {};
    const members = ownedRows(sentence);
    const raw = members.length === 1 ? rowSource(members[0]) : '';
    const rawCompleteSource = oneLine(valueOf(sentence, ['rawCompleteSource']));
    const renderedSource = oneLine(complete.english);
    const rawContext = oneLine(valueOf(sentence?.context, ['rawFullSentence']));
    const matchingRawContext = rawContext
      && expressionIdentity(rawContext) === expressionIdentity(renderedSource)
      ? rawContext : '';
    // 30-sentences publishes rawCompleteSource when the reconstruction has a
    // reliable lossless source. During the compatibility window, the same
    // value remains in context.rawFullSentence; only use that fallback when it
    // describes this exact complete view, so a wider UI context cannot leak
    // into a publication pair.
    const completeSource = rawCompleteSource || matchingRawContext || renderedSource;
    const explicitConsumedScope = Array.isArray(sentence?.consumedRows);
    // A single plain row owns its original and translation. Context may span
    // independent paragraphs and is kept by review consumers; publishing it
    // with just this row's replacement would invent a partial translation.
    const plainRow = sentence?.kind === 'plain' && raw && !TOKEN_PATTERN.test(raw);
    if (explicitConsumedScope && !members.length) {
      return { source: '', target: '', members, completed: false, rawCompleteSource };
    }
    const source = plainRow ? raw : completeSource;
    const completed = members.some(hasTranslatedContent);
    let target = plainRow ? (completed ? rowTarget(members[0]) : source) : oneLine(complete.chinese);
    // Source rendering can spell an empty branch differently. Owning rows,
    // rather than rendered text or its language, establish a real target.
    if (!target && !completed) target = source;
    if ((members.length && !members.some(hasTargetChange))
        || (!members.length && sentence?.fallbackStatus === 'untranslated')) target = source;
    if (target && expressionIdentity(source) === expressionIdentity(target)) target = source;
    return { source, target, members, completed, rawCompleteSource };
  }

  function finishSteps(steps) {
    let step;
    while (!(step = steps.next()).done) { /* Synchronous public compatibility. */ }
    return step.value;
  }

  function* publicationProjections(rebuilt, sentences) {
    for (const sentence of Array.isArray(rebuilt) ? rebuilt : []) {
      const projection = projectSentence(sentence, sentences);
      const { source, members } = projection;
      if (sentence?.__legacyContextGroup && sentence.__legacyTemplates?.length === 0
          && members.length && members.every(row => /^BB\.[^.]+\.\d+$/.test(row.key))
          && !/[{}⟦⟧]/u.test(source)) {
        const paragraphs = source.split(/(?:<br\s*\/?\s*>\s*){2,}/iu).map(part => part.trim());
        const literals = new Set(paragraphs);
        if (paragraphs.length > 1 && members.every(row => literals.has(rowSource(row)))) {
          for (const row of members) {
            const original = rowSource(row);
            const completed = hasTranslatedContent(row);
            yield { source: original, target: completed ? rowTarget(row) : original, members: [row], completed };
          }
          continue;
        }
      }
      yield projection;
    }
  }

  function* pairSteps(rebuilt, sentences) {
    if (!sentences || typeof sentences.completeSentenceView !== 'function') {
      throw new TypeError('shared complete-sentence view is unavailable');
    }
    const result = [];
    for (const projection of publicationProjections(rebuilt, sentences)) {
      yield;
      if (projection.source) result.push([projection.source, projection.target]);
    }
    return result;
  }

  function pairsOf(rebuilt, sentences) {
    return finishSteps(pairSteps(rebuilt, sentences));
  }

  function occurrenceIdentity(row, file, index) {
    const path = physicalFilePath(row) || safeRelative(valueOf(row, ['__file', 'fileName'])) || physicalFilePath(file);
    const ownerId = valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file);
    const id = valueOf(row, ['id', 'stringId', 'string_id', 'rowId']);
    const occurrence = valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence', 'occurrenceIndex', 'occurrence_index']) ?? index;
    return compositeKey(path, ownerId, id, occurrence);
  }

  function missingRowParts(row) {
    const source = rowSource(row);
    if (!source || Number(row.stage) > 0 || hasAuthoredTranslation(row)) return null;
    const target = rowTarget(row);
    const template = TOKEN_PATTERN.test(source) || isTemplateRow(row);
    const visible = value => value.replace(/<[^>]*>/g, '').replace(/∅/g, '');
    const hasWords = value => /[\p{L}\p{N}]/u.test(visible(value));
    // A copied skeleton is untranslated only where it contains authored
    // fixed words. Slots, markup, empty alternatives and punctuation do not
    // create an extra translation task. Keep ordinary blank punctuation rows:
    // their actual punctuation may still need a Chinese equivalent.
    const fragments = template ? source.split(TOKEN_RE).map(oneLine).filter(hasWords)
      : target ? (hasWords(source) ? [source] : [])
        : visible(source).replace(/[{}|\s]/g, '') ? [source] : [];
    return fragments.length ? { fragments, reason: target ? 'source-copy' : 'blank' } : null;
  }

  function* untranslatedProjection(file, rebuilt, inputRows, sentences) {
    const missing = new Map();
    const rowList = Array.isArray(inputRows) ? inputRows : [];
    for (let index = 0; index < rowList.length; index += 1) {
      yield;
      const row = rowList[index];
      const parts = missingRowParts(row);
      if (!parts) continue;
      const identity = occurrenceIdentity(row, file, index);
      missing.set(identity, { identity, file: physicalFilePath(row) || safeRelative(row.__file) || physicalFilePath(file),
        fileId: valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file),
        id: valueOf(row, ['id', 'stringId', 'string_id', 'rowId']) ?? '',
        rowIndex: valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence']) ?? index,
        key: String(row.key ?? ''), original: rowSource(row), ...parts });
    }
    const entries = [];
    const consumed = new Set();
    let sentenceCount = 0;
    for (const { source, members, completed } of publicationProjections(rebuilt, sentences)) {
      yield;
      const ownedMissing = members.map(row => occurrenceIdentity(row, file, undefined))
        .filter(identity => missing.has(identity) && !consumed.has(identity));
      if (!ownedMissing.length) continue;
      sentenceCount += 1;
      if (source && !completed) {
        // A wholly untranslated sentence is listed once, with every missing
        // physical row retained in the separate statistics manifest.
        entries.push(source);
        ownedMissing.forEach(identity => consumed.add(identity));
      } else {
        for (const identity of ownedMissing) {
          entries.push(...missing.get(identity).fragments);
          consumed.add(identity);
        }
      }
    }
    for (const [identity, row] of missing) {
      yield;
      if (!consumed.has(identity)) entries.push(...row.fragments);
    }
    return { entries, missingRows: [...missing.values()], sentenceCount };
  }

  function pairText(pair) {
    return pair[0] === pair[1] ? pair[0] : pair[0] + '\n' + pair[1];
  }

  function* unresolvedRows(file, rebuilt) {
    const result = [];
    for (const sentence of Array.isArray(rebuilt) ? rebuilt : []) {
      yield;
      if (sentence?.fallbackStatus !== 'unresolved-template') continue;
      const members = ownedRows(sentence);
      const row = members.length ? members[0] : Array.isArray(sentence?.consumedRows) ? null : sentence.row;
      if (!row) continue;
      const ownerId = valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file);
      const id = valueOf(row, ['id', 'stringId', 'string_id', 'rowId']) ?? null;
      const rowIndex = valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence']) ?? null;
      // API row/file ids prove physical identity across path aliases. Without
      // an id, use its physical occurrence; locator-less rows only deduplicate
      // when they are the same object, never merely the same text or key.
      const identity = id !== null ? compositeKey('id', ownerId, id)
        : rowIndex !== null ? compositeKey('occurrence', ownerId, rowIndex) : row;
      result.push({ identity, file: physicalFilePath(row) || safeRelative(row.__file) || physicalFilePath(file),
        fileId: ownerId, id, rowIndex, key: String(row.key ?? '') });
    }
    return result;
  }

  function* unresolvedAuthorRows(file, rebuilt, inputRows) {
    const result = [];
    let inputByKey = null;
    for (const sentence of authorIssueCandidates(rebuilt)) {
      yield;
      const issues = sentence?.authorTargetIssues || sentence?.unresolved_author_targets;
      if (!Array.isArray(issues) || !issues.length) continue;
      const members = ownedRows(sentence);
      for (const issue of issues) {
        yield;
        const target = issue?.translation;
        if (typeof target !== 'string' || !target.length
          || (!target.trim() && issue.sourceScopeViolation !== true)
          || typeof issue.key !== 'string' || !issue.key) continue;
        const issueIndex = valueOf(issue, ['row_index', 'rowIndex']);
        const issueOriginal = valueOf(issue, ['original', 'source']);
        const issueId = valueOf(issue, ['id', 'row_id', 'rowId']);
        const issueFileId = valueOf(issue, ['file_id', 'fileId', '__fileId']);
        const matches = members.filter(row => row.key === issue.key && valueOf(row, ['translation', 'translated']) === target
          && (issueOriginal == null || issueOriginal === valueOf(row, ['original', 'source']))
          && (issueId == null || String(issueId) === String(valueOf(row, ['id', 'stringId', 'string_id', 'rowId'])))
          && (issueFileId == null || String(issueFileId) === String(valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file)))
          && (issueIndex == null || issueIndex === valueOf(row, ['__rowIndex', 'rowIndex', 'row_index'])));
        if (matches.length !== 1) continue;
        const member = matches[0], memberId = valueOf(member, ['id', 'stringId', 'string_id', 'rowId']);
        const memberFileId = valueOf(member, ['__fileId', 'fileId', 'file_id']);
        const memberIndex = valueOf(member, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index']);
        // Revalidate against the export's actual input, not a stale or foreign
        // sentence object. Equal keys/text alone never resolve duplicate rows.
        if (!inputByKey) {
          inputByKey = new Map();
          const rows = Array.isArray(inputRows) ? inputRows : [];
          for (let index = 0; index < rows.length; index += 1) {
            yield;
            const row = rows[index];
            if (!inputByKey.has(row.key)) inputByKey.set(row.key, []);
            inputByKey.get(row.key).push({ row, index });
          }
        }
        const physical = (inputByKey.get(member.key) || []).filter(({ row, index }) =>
          row.key === member.key && valueOf(row, ['original', 'source']) === valueOf(member, ['original', 'source'])
          && valueOf(row, ['translation', 'translated']) === target
          && (memberId == null || String(valueOf(row, ['id', 'stringId', 'string_id', 'rowId'])) === String(memberId))
          && String(valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file)) === String(memberFileId ?? fileId(file))
          && (memberIndex == null || memberIndex === (valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index']) ?? index)));
        if (physical.length !== 1) continue;
        const { row, index } = physical[0];
        result.push({ identity: occurrenceIdentity(row, file, index),
          file: physicalFilePath(row) || safeRelative(row.__file) || physicalFilePath(file),
          fileId: valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file),
          id: valueOf(row, ['id', 'stringId', 'string_id', 'rowId']) ?? null,
          rowIndex: valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index']) ?? index,
          key: row.key, original: valueOf(row, ['original', 'source']) || '', translation: target, stage: row.stage,
          missingTokens: [...(issue.missingTokens || issue.missing_tokens || [])], reason: issue.reason || 'source-proof-required' });
      }
    }
    return result;
  }

  function* authorIssueCandidates(rebuilt) {
    if (!Array.isArray(rebuilt)) return;
    yield* rebuilt;
    yield* rebuilt.authorDiagnostics || [];
  }

  function authorAppendix(records) {
    if (!records.length) return '';
    const lines = ['', '未闭合作者译文（只读，不可直接写回）'];
    for (const row of records) {
      lines.push(`key=${oneLine(row.key)}\trow_index=${row.rowIndex}\tstage=${row.stage}\treason=${oneLine(row.reason)}\tmissing_tokens=${row.missingTokens.join(',')}`,
        '原始骨架：' + oneLine(row.original), '作者译文：' + row.translation);
    }
    return lines.join('\n') + '\n';
  }

  function* artifactSteps(file, rebuilt, sentences, inputRows, options) {
    const path = filePath(file);
    const pairs = yield* pairSteps(rebuilt, sentences);
    const authorTargets = yield* unresolvedAuthorRows(file, rebuilt, inputRows);
    const untranslated = options.exportUntranslatedParts
      ? yield* untranslatedProjection(file, rebuilt, inputRows, sentences) : null;
    const unresolved = yield* unresolvedRows(file, rebuilt);
    return pairs.length || untranslated?.missingRows.length || unresolved.length || authorTargets.length
      ? { sourcePath: path, path: reviewPath(path), pairs, untranslated, unresolved, authorTargets } : null;
  }

  async function artifactFrom(file, rebuilt, sentences, inputRows, options = {}) {
    const steps = artifactSteps(file, rebuilt, sentences, inputRows, options);
    const clock = () => root?.performance?.now?.() ?? Date.now();
    const budget = boundedInteger(options.timeBudgetMs, DEFAULT_TIME_BUDGET_MS, 1, 12);
    const checkCancelled = () => {
      checkAbort(options.signal);
      if (typeof options.isCancelled === 'function' && options.isCancelled()) throw abortError();
    };
    checkCancelled();
    let started = clock(), step;
    while (!(step = steps.next()).done) {
      if (clock() - started < budget) continue;
      checkCancelled();
      // A Promise-only yield stays in the same browser task and cannot paint.
      await new Promise(resolve => setTimeout(resolve, 0));
      checkCancelled();
      started = clock();
    }
    checkCancelled();
    return step.value;
  }

  function assembleExport(materialized, failures = [], options = {}) {
    const merged = new Map();
    const unresolvedByIdentity = new Map();
    const authorsByIdentity = new Map();
    for (const item of Array.isArray(materialized) ? materialized : []) {
      if (!item) continue;
      for (const row of item.unresolved || []) if (!unresolvedByIdentity.has(row.identity)) unresolvedByIdentity.set(row.identity, row);
      for (const row of item.authorTargets || []) authorsByIdentity.set(row.identity + '\t' + row.reason, row);
      if (!merged.has(item.sourcePath)) merged.set(item.sourcePath, { ...item, pairs: [], authorTargets: [], authorTargetIdentities: new Set(), untranslated: { entries: [], missingRows: [], sentenceCount: 0 } });
      const output = merged.get(item.sourcePath);
      output.pairs.push(...item.pairs);
      for (const row of item.authorTargets || []) {
        const identity = row.identity + '\t' + row.reason;
        if (!output.authorTargetIdentities.has(identity)) {
          output.authorTargetIdentities.add(identity);
          output.authorTargets.push(row);
        }
      }
      if (item.untranslated) {
        output.untranslated.entries.push(...item.untranslated.entries);
        output.untranslated.missingRows.push(...item.untranslated.missingRows);
        output.untranslated.sentenceCount += item.untranslated.sentenceCount;
      }
    }
    const artifacts = [...merged.values()].filter(item => item.pairs.length || item.authorTargets.length).map(item => ({
      path: item.path,
      sourcePath: item.sourcePath,
      count: item.pairs.length,
      text: item.pairs.map(pairText).join('\n\n') + '\n' + authorAppendix(item.authorTargets),
    }));
    const count = artifacts.reduce((sum, item) => sum + item.count, 0);
    let index = [`files=${artifacts.length} sentences=${count}`]
      .concat(artifacts.map(item => item.sourcePath + '\t' + item.count)).join('\n') + '\n';
    if (failures.length) {
      index += `failed=${failures.length}\n` + failures.map(failure => (
        `!\t${failure.path}\t${failure.message}`
      )).join('\n') + '\n';
    }
    if (failures.length) index = 'status=PARTIAL\n' + index;
    const unresolvedTemplateManifest = [...unresolvedByIdentity.values()].map(({ identity, ...row }) => row);
    const unresolvedTemplates = unresolvedTemplateManifest.length;
    if (unresolvedTemplates) {
      const cell = value => oneLine(String(value ?? '')).replace(/\t/g, '\\t');
      index += 'unresolved_templates=' + unresolvedTemplates + '\n'
        + 'unresolved_file\tfile_id\tid\trow_index\tkey\n'
        + unresolvedTemplateManifest.map(row => [row.file, row.fileId, row.id, row.rowIndex, row.key].map(cell).join('\t')).join('\n') + '\n';
    }
    const unresolvedAuthorTargetManifest = [...authorsByIdentity.values()].map(({ identity, ...row }) => row);
    if (unresolvedAuthorTargetManifest.length) {
      const cell = value => oneLine(String(value ?? '')).replace(/\t/g, '\\t');
      index += 'unresolved_author_targets=' + unresolvedAuthorTargetManifest.length + '\n'
        + 'unresolved_author_file\tfile_id\tid\trow_index\tkey\tstage\treason\tmissing_tokens\n'
        + unresolvedAuthorTargetManifest.map(row => [row.file, row.fileId, row.id, row.rowIndex, row.key, row.stage, row.reason, row.missingTokens.join(',')].map(cell).join('\t')).join('\n') + '\n';
    }
    const result = { files: artifacts.length, outputFiles: artifacts.length, sentences: count, artifacts, index, status: failures.length ? 'PARTIAL' : 'COMPLETE',
      unresolvedTemplates, unresolvedTemplateManifest, unresolvedAuthorTargets: unresolvedAuthorTargetManifest.length, unresolvedAuthorTargetManifest };
    if (options.exportUntranslatedParts) {
      const values = [...merged.values()].filter(item => item.untranslated.missingRows.length || item.authorTargets.length);
      result.untranslatedManifest = values.flatMap(item => item.untranslated.missingRows);
      result.untranslatedRows = result.untranslatedManifest.length;
      result.untranslatedBlankRows = result.untranslatedManifest.filter(row => row.reason === 'blank').length;
      result.untranslatedSourceCopyRows = result.untranslatedManifest.filter(row => row.reason === 'source-copy').length;
      result.untranslatedSentences = values.reduce((sum, item) => sum + item.untranslated.sentenceCount, 0);
      result.untranslatedFiles = values.length;
      result.untranslatedArtifacts = values.map(item => ({
        path: UNTRANSLATED_DIRECTORY + '/' + item.path, sourcePath: item.sourcePath,
        count: item.untranslated.entries.length, rows: item.untranslated.missingRows.length,
        text: item.untranslated.entries.join('\n\n') + '\n' + authorAppendix(item.authorTargets),
      }));
      const cell = value => oneLine(String(value ?? '')).replace(/\t/g, '\\t');
      result.untranslatedIndex = [
        'status=' + result.status,
        'files=' + result.untranslatedFiles + ' rows=' + result.untranslatedRows + ' sentences=' + result.untranslatedSentences
          + ' blank_rows=' + result.untranslatedBlankRows + ' source_copy_rows=' + result.untranslatedSourceCopyRows,
        'file\tfile_id\tid\trow_index\tkey\treason\toriginal\tmissing_parts',
        ...result.untranslatedManifest.map(row => [row.file, row.fileId, row.id, row.rowIndex, row.key, row.reason, row.original, JSON.stringify(row.fragments)].map(cell).join('\t')),
      ].join('\n') + '\n';
    }
    return result;
  }

  async function buildExport(files, rowsById, sentences, options = {}) {
    if (!sentences || typeof sentences.rebuildFile !== 'function') throw new TypeError('shared sentence reconstruction is unavailable');
    if (typeof sentences.completeSentenceView !== 'function') throw new TypeError('shared complete-sentence view is unavailable');
    const materialized = [];
    const inputFiles = (Array.isArray(files) ? files : []).filter(file => fileId(file) != null && filePath(file));
    const groups = readingGroups(inputFiles);
    let completed = 0;
    for (const group of groups) {
      checkAbort(options.signal);
      for (const entry of group.entries) {
        const id = fileId(entry.file);
        const rows = rowsById instanceof Map ? rowsById.get(id) : rowsById?.[id];
        group.parts.set(entry.index, requireRows(rows));
      }
      const rows = reconstructionRows(group);
      group.parts.clear();
      const rebuilt = sentences.rebuildFile(rows, { path: group.sharded ? '' : physicalFilePath(group.file) });
      materialized.push(await artifactFrom(group.file, rebuilt, sentences, rows, options));
      completed += group.entries.length;
      options.onProgress?.({ phase: 'rebuild', current: completed, total: inputFiles.length, file: filePath(group.file), message: `正在重建 ${completed}/${inputFiles.length}` });
      if (options.yieldControl) await options.yieldControl();
    }
    checkAbort(options.signal);
    return assembleExport(materialized, [], options);
  }

  function abortError() {
    try { return new DOMException('Export cancelled', 'AbortError'); }
    catch (_) { const error = new Error('Export cancelled'); error.name = 'AbortError'; return error; }
  }

  function checkAbort(signal) {
    if (signal && signal.aborted) throw abortError();
  }

  function validateOutputPaths(outputs) {
    const files = new Map();
    const conflict = (left, right) => {
      const error = new Error('输出路径冲突：' + left.path + ' 与 ' + right.path);
      error.name = 'ExportPathConflictError';
      throw error;
    };
    for (const output of outputs) {
      const relative = safeRelative(output.path);
      if (!relative) throw new Error('输出路径无效：' + output.path);
      const key = relative.toLowerCase();
      if (files.has(key)) conflict(files.get(key), output);
      files.set(key, output);
    }
    // Every output is a file. Its ancestors must remain directories, including
    // the two completion indexes and optional untranslated subtree. Validate
    // the entire set before asking for any directory or writable file handle.
    for (const [key, output] of files) {
      const parts = key.split('/');
      for (let length = 1; length < parts.length; length += 1) {
        const ancestor = files.get(parts.slice(0, length).join('/'));
        if (ancestor) conflict(ancestor, output);
      }
    }
  }

  async function writeFile(directory, path, text, signal) {
    const parts = path.split('/');
    const name = parts.pop();
    let current = directory;
    for (const part of parts) {
      checkAbort(signal);
      current = await current.getDirectoryHandle(part, { create: true });
    }
    const handle = await current.getFileHandle(name, { create: true });
    const writable = await handle.createWritable();
    try { checkAbort(signal); await writable.write(text); checkAbort(signal); await writable.close(); checkAbort(signal); }
    catch (error) { await writable.abort?.(); throw error; }
  }

  function untranslatedAggregateText(result) {
    const sections = (result.untranslatedArtifacts || []).map(item => '# ' + item.sourcePath + '\n\n' + item.text);
    sections.push('# 未翻译词条统计\n\n' + (result.untranslatedIndex || 'files=0 rows=0 sentences=0\n'));
    return sections.join('\n') + '\n';
  }

  function aggregateText(result) {
    const sections = result.artifacts.map(item => `===== ${item.path} =====\n${item.text}`);
    return result.index.trimEnd() + '\n\n' + sections.join('\n');
  }

  function createDownloadLink(documentLike, windowLike, name, text, container) {
    if (!documentLike || !windowLike?.Blob || !windowLike.URL?.createObjectURL) throw new Error('browser download is unavailable');
    const url = windowLike.URL.createObjectURL(new windowLike.Blob([text], { type: 'text/plain;charset=utf-8' }));
    const anchor = documentLike.createElement('a');
    anchor.href = url;
    anchor.download = name;
    anchor.textContent = '点击下载汇总 TXT';
    anchor.className = 'btn btn-primary btn-sm';
    anchor.dataset.reviewExportDownload = 'true';
    (container || documentLike.body).appendChild(anchor);
    anchor.addEventListener?.('click', () => {
      const later = windowLike.setTimeout || setTimeout;
      later(() => windowLike.URL.revokeObjectURL?.(url), 60000);
    }, { once: true });
    return anchor;
  }

  function browserDownload(name, text) {
    return createDownloadLink(root.document, root, name, text);
  }

  function exportDirectoryName(now = new Date()) {
    const stamp = now.toISOString().replace(/[-:]/g, '').replace('T', '-');
    let nonce = '';
    try { nonce = root?.crypto?.randomUUID?.().replace(/-/g, '').slice(0, 12).toLowerCase() || ''; }
    catch (_) { /* Older browser contexts use the local random fallback. */ }
    if (!nonce) nonce = Math.random().toString(36).slice(2, 14).padEnd(12, '0');
    // The counter also distinguishes identical clocks/random values inside
    // one script instance; the nonce separates independent instances.
    return 'Sorcery-ParaTranz-review-' + stamp + '-' + nonce + '-' + (++directorySequence).toString(36);
  }

  function boundedInteger(value, fallback, minimum, maximum) {
    const number = Number(value);
    return Number.isInteger(number) ? Math.max(minimum, Math.min(maximum, number)) : fallback;
  }

  function failureOf(index, file, error) {
    return {
      index,
      id: fileId(file),
      path: filePath(file),
      message: String(error?.message || error || 'unknown error'),
    };
  }

  async function exportAll(options = {}) {
    const api = options.api;
    const sentences = options.sentences;
    const signal = options.signal;
    const progress = typeof options.onProgress === 'function' ? options.onProgress : () => {};
    if (!api || typeof api.files !== 'function' || typeof api.fileStrings !== 'function') throw new TypeError('ParaTranz API is unavailable');
    if (!api.token) throw new Error('请先保存 ParaTranz Token');
    if (!sentences || typeof sentences.rebuildFileAsync !== 'function') throw new TypeError('shared asynchronous sentence reconstruction is unavailable');
    if (typeof sentences.completeSentenceView !== 'function') throw new TypeError('shared complete-sentence view is unavailable');
    checkAbort(signal);
    progress({ phase: 'files', current: 0, total: 0, message: '正在读取文件列表…' });
    const files = await api.files(options.projectId || 14173);
    if (!Array.isArray(files)) throw new TypeError('无法读取文件列表：响应不是数组');
    const validFiles = files.filter(file => fileId(file) != null && filePath(file));
    checkAbort(signal);
    const groups = readingGroups(validFiles);
    const groupsByIndex = new Map(groups.flatMap(group => group.entries.map(entry => [entry.index, group])));
    const artifactsByIndex = new Array(validFiles.length);
    const failures = [];
    const concurrency = Math.min(validFiles.length || 1, boundedInteger(options.concurrency, DEFAULT_CONCURRENCY, 1, 16));
    const timeBudgetMs = boundedInteger(options.timeBudgetMs, DEFAULT_TIME_BUDGET_MS, 1, 12);
    let nextIndex = 0;
    let completed = 0;
    let fetched = 0;
    let stopped = false;
    const onAbort = () => { stopped = true; };
    signal?.addEventListener?.('abort', onAbort, { once: true });
    const worker = async () => {
      while (!stopped) {
        checkAbort(signal);
        const index = nextIndex;
        nextIndex += 1;
        if (index >= validFiles.length) return;
        const file = validFiles[index];
        const path = filePath(file);
        const group = groupsByIndex.get(index);
        let rows = null;
        let settled = false;
        try {
          progress({ phase: 'fetch', current: completed, total: validFiles.length, file: path, message: `正在读取 ${index + 1}/${validFiles.length}：${path}` });
          rows = requireRows(await api.fileStrings(fileId(file), { signal }));
          if (stopped) return;
          checkAbort(signal);
          fetched += 1;
          if (!group.failed) group.parts.set(index, rows);
          group.remaining -= 1;
          settled = true;
          if (!group.remaining && !group.failed) {
            progress({ phase: 'rebuild', current: completed, total: validFiles.length, file: path, message: `正在重建：${path}` });
            const inputRows = reconstructionRows(group);
            group.parts.clear();
            const rebuilt = await sentences.rebuildFileAsync(inputRows, {
              // A grouped part set must not be filtered down to one physical
              // filename. Every clone still carries its exact physical target.
              file: group.sharded ? '' : physicalFilePath(file),
              timeBudgetMs,
              isCancelled: () => stopped || !!signal?.aborted,
            });
            if (stopped) return;
            checkAbort(signal);
            artifactsByIndex[group.index] = await artifactFrom(group.file, rebuilt, sentences, inputRows,
              { ...options, timeBudgetMs, isCancelled: () => stopped || !!signal?.aborted });
          }
        } catch (error) {
          if (error?.name === 'AbortError' || signal?.aborted) {
            stopped = true;
            throw error?.name === 'AbortError' ? error : abortError();
          }
          if (!settled) group.remaining -= 1;
          group.failed = true;
          group.parts.clear();
          const failure = failureOf(index, file, error);
          failures.push(failure);
          progress({ phase: 'error', current: completed, total: validFiles.length, file: path, error: failure, message: `读取失败：${path}：${failure.message}` });
        } finally {
          rows = null;
          completed += 1;
          if (!stopped) progress({ phase: 'file', current: completed, total: validFiles.length, file: path, message: `已处理 ${completed}/${validFiles.length}` });
        }
      }
    };
    try {
      await Promise.all(Array.from({ length: concurrency }, () => worker()));
    } finally {
      signal?.removeEventListener?.('abort', onAbort);
    }
    checkAbort(signal);
    failures.sort((left, right) => left.index - right.index);
    const result = assembleExport(artifactsByIndex, failures, options);
    result.inventoryFiles = Array.isArray(files) ? files.length : 0;
    result.validFiles = validFiles.length;
    result.fetchedFiles = fetched;
    result.failedFiles = failures.length;
    result.failures = failures;
    checkAbort(signal);
    if (failures.length && !result.artifacts.length) {
      const error = new Error(`PARTIAL：导出不完整，${failures.length} 个失败，没有可发布文件`);
      error.result = result;
      throw error;
    }
    if (options.directoryHandle) {
      const outputs = result.artifacts.concat(result.untranslatedArtifacts || [],
        result.untranslatedIndex ? [{ path: UNTRANSLATED_DIRECTORY + '/index.txt', text: result.untranslatedIndex }] : [],
        [{ path: 'index.txt', text: result.index }]);
      validateOutputPaths(outputs);
      const directoryName = options.outputDirectoryName || exportDirectoryName(options.now);
      const outputDirectory = typeof options.directoryHandle.getDirectoryHandle === 'function'
        ? await options.directoryHandle.getDirectoryHandle(directoryName, { create: true })
        : options.directoryHandle;
      for (let index = 0; index < outputs.length; index += 1) {
        checkAbort(signal);
        progress({ phase: 'write', current: index, total: outputs.length, file: outputs[index].path, message: `正在写入 ${index + 1}/${outputs.length}` });
        await writeFile(outputDirectory, outputs[index].path, outputs[index].text, signal);
      }
      progress({ phase: 'done', current: validFiles.length, total: validFiles.length, message: `${failures.length ? 'PARTIAL：导出不完整' : '完成'}：${result.files} 个文件，${result.sentences} 条完整句${failures.length ? `，${failures.length} 个失败` : ''}` });
      return { ...result, mode: 'directory', directoryName };
    }
    const download = options.download || browserDownload;
    await download(failures.length ? AGGREGATE_NAME.replace(/\.txt$/, '-PARTIAL.txt') : AGGREGATE_NAME, aggregateText(result));
    checkAbort(signal);
    if (options.exportUntranslatedParts) {
      await download(failures.length ? UNTRANSLATED_NAME.replace(/\.txt$/, '-PARTIAL.txt') : UNTRANSLATED_NAME, untranslatedAggregateText(result));
      checkAbort(signal);
    }
    progress({ phase: 'done', current: validFiles.length, total: validFiles.length, message: `${failures.length ? 'PARTIAL：导出不完整' : '完成'}：已下载 ${result.sentences} 条完整句${failures.length ? `，${failures.length} 个失败` : ''}` });
    return { ...result, mode: 'download' };
  }

  return { AGGREGATE_NAME, UNTRANSLATED_NAME, UNTRANSLATED_DIRECTORY, DEFAULT_CONCURRENCY, DEFAULT_TIME_BUDGET_MS, safeRelative, physicalFilePath, filePath, reviewPath, pairsOf, buildExport, aggregateText, untranslatedAggregateText, createDownloadLink, exportDirectoryName, exportAll };
});

/* ---- 49-owner.js ---- */
// sorcery-paratranz-review:module=49-owner
// Pure ownership helpers for nested template writeback.  Ownership follows
// explicit binding.childBodies and key prefixes; it never consumes a flat row
// cursor, so repeated source wording (for example two independent "copies"
// slots) remains occurrence-owned.
(function installOwner(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.owner = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createOwner(root) {
  'use strict';

  const text = value => value == null ? '' : String(value);
  const trim = value => text(value).trim();
  const core = root.SorceryParaTranz?.core || require('./15-core.js');
  const { decodeHtmlEntities, sourcePointer: rowPointer } = core;
  const { SLOT_LINE_RE, hasCjkOutsideTokens, splitAlternatives, tokenList, TEMPLATE_SUFFIX_RE, compactOwnerContains, compactOwnerReference } =
    root.SorceryParaTranz?.sentences || require('./30-sentences.js');

  function rowField(row, names) {
    if (!row || typeof row !== 'object') return undefined;
    for (const name of names) if (row[name] !== undefined && row[name] !== null) return row[name];
    return undefined;
  }

  const normalizeRoute = core.routeKey;
  const rowLogicalFile = row => core.rowIdentity(row).route;
  const rowKey = row => core.rowIdentity(row).key;
  const rowId = row => core.rowIdentity(row).id;
  const rowOriginal = row => trim(core.rowIdentity(row).original);
  const rowIdentity = row => core.rowIdentityKey(row, 'writeback');

  function sameRoute(left, right) {
    if (!left || !right) return true;
    return normalizeRoute(left) === normalizeRoute(right);
  }

  function sameLogicalFile(left, right) {
    const a = core.rowIdentity(left);
    const b = core.rowIdentity(right);
    if (a.route && b.route) return sameRoute(a.route, b.route);
    const fileId = row => rowField(row, ['__fileId', 'fileId', 'file_id']) ?? row?.file?.id;
    const aId = fileId(left);
    const bId = fileId(right);
    return aId == null || bId == null || String(aId) === String(bId);
  }

  // Template-owner metadata is an explicit occurrence binding emitted by the
  // sentence/context pipeline. It is allowed to cross the logical key prefix
  // boundary (canonical exports use a file-prefixed body key and route-less
  // leaf keys), but it must still match the exact owner identity. Source text
  // alone never authorizes this exception.
  function templateOwnerReferences(row) {
    if (!row || typeof row !== 'object') return [];
    const context = row.__ptContext
      || (row.context && typeof row.context === 'object' ? row.context : null);
    if (Array.isArray(context?.templateOwners)) return context.templateOwners;
    const raw = typeof row.context === 'string' ? row.context : '';
    const match = raw.match(/(?:^|\n)\s*Template owners\s*[:：]\s*(.*)$/im);
    if (!match) return [];
    // Try literal JSON before accepting HTML-escaped JSON punctuation. Only
    // the original field is context text; key/token/pointer stay unchanged.
    const candidates = [match[1], match[1].replace(/&(?:quot|#34);/gi, '"')];
    for (const candidate of [...new Set(candidates)]) {
      try {
        const parsed = JSON.parse(candidate);
        return Array.isArray(parsed) ? parsed.map(reference => reference && typeof reference === 'object'
          ? { ...reference, ...(typeof reference.original === 'string'
            ? { original: decodeHtmlEntities(reference.original) } : {}) } : reference) : [];
      } catch (_) { /* try escaped punctuation */ }
    }
    return [];
  }

  function explicitlyOwnedBy(row, ownerRow) {
    const ownerKey = rowKey(ownerRow);
    if (!ownerKey) return false;
    const ownerRoute = rowLogicalFile(ownerRow);
    const ownerOriginal = rowOriginal(ownerRow);
    return templateOwnerReferences(row).some(reference => {
      if (!reference || typeof reference !== 'object') return false;
      if (rowKey(reference) !== ownerKey) return false;
      const referenceRoute = rowLogicalFile(reference);
      if (ownerRoute && referenceRoute && !sameRoute(ownerRoute, referenceRoute)) return false;
      const ownerPointer = rowPointer(ownerRow);
      const referencePointer = rowPointer(reference);
      if (ownerPointer && referencePointer && referencePointer !== ownerPointer
          && !referencePointer.startsWith(`${ownerPointer}/`)) return false;
      const referenceOriginal = rowOriginal(reference);
      if (ownerOriginal || referenceOriginal) return referenceOriginal === ownerOriginal;
      return true;
    });
  }

  // Older compact contexts record the owner skeleton and slot. In either
  // format, require a single template occurrence inside the loaded file.
  function compactOwnedBy(row, ownerRow, universe, slot) {
    if (!sameLogicalFile(row, ownerRow)) return false;
    const raw = typeof row?.context === 'string' ? row.context : row?.__ptContext?.raw || '';
    const labels = [...raw.matchAll(/(?:^|\n)\s*所属模板\s*[:：]\s*([^\n]*)/g)];
    if (!labels.length) return false;
    const tokens = [...new Set([...raw.matchAll(/(?:^|\n)\s*所属槽位\s*[:：]\s*([^\n]*)/g)]
      .flatMap(match => tokenList(match[1])))];
    if (slot && tokens.length && !tokens.includes(slotToken(slot))) return false;
    const matches = (candidate, match) => {
      const reference = trim(match[1]);
      const parsed = compactOwnerReference(reference);
      if (!parsed) {
        const source = rowOriginal(candidate);
        return reference === rowKey(candidate) || (trim(decodeHtmlEntities(reference)) === source
          && tokens.some(token => tokenList(source).includes(token))
          && compactOwnerContains(candidate, row));
      }
      const referenceRoute = parsed.route;
      const uploadedRoute = normalizeRoute(rowLogicalFile(candidate) || rowLogicalFile(row));
      // ParaTranz may prepend an upload folder such as 模版句/; the full
      // exporter-relative route must still match, never just its basename.
      return referenceRoute && (!uploadedRoute || uploadedRoute === referenceRoute
        || uploadedRoute.endsWith(`/${referenceRoute}`))
        && parsed.key === rowKey(candidate)
        && (parsed.original === null || parsed.original === trim(decodeHtmlEntities(rowOriginal(candidate))));
    };
    const possible = labels.filter(label => matches(ownerRow, label));
    return possible.some(label => {
      const owners = universe.filter(candidate => isTemplateRow(candidate)
        && sameLogicalFile(row, candidate) && matches(candidate, label));
      return owners.length === 1 && sameRow(owners[0], ownerRow, universe);
    });
  }

  // Older exports have a slot label instead of Template owners. Admit that
  // exact canonical occurrence only if one physical template in this route
  // declares the same token and source expression. A competing declaration
  // removes this proof; text equality on its own never grants ownership.
  function legacySlotOwnedBy(row, ownerRow, slot, universe) {
    if (templateOwnerReferences(row).length) return false;
    const token = slotToken(slot);
    const raw = typeof row.context === 'string' ? row.context : '';
    const label = raw.match(/(?:^|\n)\s*所属槽位\s*[:：]\s*([^\n]*)/);
    const tokens = label ? tokenList(label[1]) : (row.__ptContext?.ownerTokens || []);
    const expression = trim(rowField(slot, ['expression', 'sourceExpression', 'source'])).replace(/∅/g, '');
    const labeled = tokens.length === 1 && tokens[0] === token;
    if (!labeled) {
      if (tokens.length) return false;
      const complete = raw.match(/(?:^|\n)\s*完整句(?:子)?\s*[:：]\s*([^\n]*)/);
      const source = complete ? trim(complete[1]).replace(/∅/g, '') : '';
      const position = source.indexOf(expression);
      const original = normalize(sourceValue(row));
      if (!expression || position < 0 || source.indexOf(expression, position + expression.length) >= 0
          || hasCjkOutsideTokens(source)
          || directLeaves(expression).filter(value => normalize(value) === original).length !== 1) return false;
    }
    const targetExpression = trim(slot.targetExpression);
    const declarations = universe.filter(candidate => {
      if (!isTemplateRow(candidate) || !sameLogicalFile(candidate, ownerRow)
          || !tokenList(rowOriginal(candidate)).includes(token)) return false;
      const context = candidate.context && typeof candidate.context === 'object' ? candidate.context : candidate.__ptContext;
      if (Array.isArray(context?.slots) && context.slots.some(item => slotToken(item) === token
          && trim(item.expression).replace(/∅/g, '') === expression)) return true;
      const rawContext = typeof candidate.context === 'string' ? candidate.context : context?.raw || '';
      const lines = rawContext.split(/\r?\n/);
      return lines.some(line => {
        const match = line.trim().match(SLOT_LINE_RE);
        return match && match[1] === token && (trim(match[2]).replace(/∅/g, '') === expression
          || (targetExpression && trim(match[2]) === targetExpression)
          || (!labeled && match[2].replace(/[^{}|]/g, '') === expression.replace(/[^{}|]/g, '')));
      });
    });
    return declarations.length === 1 && sameRow(declarations[0], ownerRow, universe);
  }

  function keyMultiplicity(rows, row) {
    if (!Array.isArray(rows)) return 0;
    const key = rowKey(row);
    if (!key) return 0;
    return rows.filter(candidate => {
      if (!candidate || rowKey(candidate) !== key) return false;
      return sameLogicalFile(row, candidate);
    }).length;
  }

  function sameRow(left, right, universe = null) {
    if (!left || !right) return false;
    if (left === right) return true;
    const a = core.rowIdentity(left);
    const b = core.rowIdentity(right);
    const leftPointer = rowPointer(left);
    const rightPointer = rowPointer(right);
    if (a.physical && b.physical && a.physical.toLowerCase() !== b.physical.toLowerCase()
        && !(a.id && a.id === b.id) && !(leftPointer && leftPointer === rightPointer)) return false;
    // A detached owner reference still needs an occurrence locator before it
    // can grant ownership of a row with the same key and source text.
    if (!Array.isArray(universe) && a.original && b.original && !a.id && !b.id
        && !leftPointer && !rightPointer) return false;
    return core.sameRow(left, right, { owner: true, universe, count: row => keyMultiplicity(universe, row) });
  }

  function rowLike(value) {
    return value && typeof value === 'object' && value.row && typeof value.row === 'object'
      ? value.row : value;
  }

  function slotsLike(value) {
    if (!value || typeof value !== 'object') return [];
    for (const name of ['slots', 'slotBindings', 'bindings']) {
      if (Array.isArray(value[name])) return value[name];
    }
    return [];
  }

  function templateBase(rowOrKey) {
    const key = typeof rowOrKey === 'string' ? trim(rowOrKey) : rowKey(rowOrKey);
    return key.replace(TEMPLATE_SUFFIX_RE, '');
  }

  function isTemplateRow(row) {
    return TEMPLATE_SUFFIX_RE.test(rowKey(row));
  }

  // An unmarked row can be treated as a root only when its original value
  // carries a real skeleton.  A lone `⟦Name:01⟧` is indistinguishable from a
  // leaf row and must remain unresolved until an explicit owner relation is
  // supplied.
  function potentialUnmarkedRoot(row) {
    const value = sourceValue(row);
    const tokens = tokenList(value);
    if (!tokens.length) return false;
    if (tokens.length > 1) return true;
    return normalize(value.replace(tokens[0], '')) !== '';
  }

  // Resolve the one row that owns a sentence's fixed skeleton.  This is
  // deliberately reference-based: a leaf's source text or a key prefix is
  // not enough to manufacture a root, because the legacy FightScenes files
  // contain many leaf-only groups.  Callers can use `available` to keep those
  // groups read-only instead of producing a misleading root update.
  function rootReferenceValues(sentence) {
    if (!sentence || typeof sentence !== 'object') return [];
    return [
      sentence.row,
      sentence.rootRow, sentence.templateRow, sentence.ownerRow,
      sentence.root, sentence.templateOwner, sentence.rootIdentity,
      sentence.sentenceRootIdentity, sentence.templateKey, sentence.rootKey,
    ].filter(value => value !== undefined && value !== null && value !== '');
  }

  function resolveRootReference(reference, rows) {
    if (!reference) return null;
    const candidate = rowLike(reference);
    const universe = Array.isArray(rows) ? rows : [];
    if (candidate && typeof candidate === 'object') {
      const exact = universe.filter(row => sameRow(row, candidate, universe));
      if (exact.length === 1) return (isTemplateRow(exact[0]) || potentialUnmarkedRoot(exact[0])) ? exact[0] : null;
      // With a supplied row universe, an unlisted clone is not an owner.  It
      // must not manufacture a writable root or borrow a sibling's prefix.
      if (universe.length) return null;
      return (isTemplateRow(candidate) || potentialUnmarkedRoot(candidate)) ? candidate : null;
    }
    const needle = trim(reference);
    if (!needle) return null;
    const exact = universe.filter(row => rowKey(row) === needle
      || rowId(row) === needle || rowIdentity(row) === needle);
    return exact.length === 1 && (isTemplateRow(exact[0]) || potentialUnmarkedRoot(exact[0])) ? exact[0] : null;
  }

  function rootTemplate(sentence, rows) {
    // A combined legacy context contains independently owned local windows;
    // its representative row is never a writable root for the whole context.
    if (sentence?.__legacyContextGroup) {
      return { available: false, ambiguous: false, row: null, reason: 'context-without-root' };
    }
    const universe = Array.isArray(rows) ? rows : [];
    const members = Array.isArray(sentence?.rows) && sentence.rows.length
      ? sentence.rows.map(member => resolveReference(member, universe)).filter(Boolean)
      : universe;
    const referenced = rootReferenceValues(sentence).map(reference => resolveRootReference(reference, universe)).filter(Boolean);
    const explicit = referenced.filter((row, index, values) =>
      values.findIndex(candidate => sameRow(candidate, row, universe)) === index);
    if (explicit.length > 1) {
      return { available: false, ambiguous: true, row: null, reason: 'multiple-root-references' };
    }
    if (explicit.length === 1) return { available: true, ambiguous: false, row: explicit[0], reason: 'explicit-reference' };
    const marked = members.filter(isTemplateRow);
    if (marked.length === 1) return { available: true, ambiguous: false, row: marked[0], reason: 'sentence-member' };
    if (marked.length > 1) return { available: false, ambiguous: true, row: null, reason: 'multiple-template-members' };
    // Legacy fixtures and older FightScenes exports sometimes carry the root
    // skeleton without the `.__template__` suffix.  Accept only an explicit
    // template sentence row with enough structure to distinguish it from a
    // single token leaf; never infer a root from a prefix or equal wording.
    const sentenceRow = sentence && typeof sentence === 'object' ? rowLike(sentence.row) : null;
    if (sentence?.kind === 'template' && sentenceRow && potentialUnmarkedRoot(sentenceRow)) {
      const exact = universe.filter(row => sameRow(row, sentenceRow, universe));
      if (exact.length === 1) return { available: true, ambiguous: false, row: exact[0], reason: 'legacy-explicit-row' };
    }
    return { available: false, ambiguous: false, row: null, reason: 'missing-root' };
  }

  function prefixOf(rowOrKey) {
    const base = templateBase(rowOrKey);
    return base ? `${base}.` : '';
  }

  function keyUnder(owner, row) {
    const prefix = prefixOf(owner);
    const key = rowKey(row);
    return Boolean(prefix && key.startsWith(prefix));
  }

  function terminalIndex(row) {
    const match = rowKey(row).match(/\.(\d+)$/);
    return match ? Number(match[1]) : null;
  }

  function sourceValue(row) {
    return rowOriginal(row);
  }

  function normalize(value) {
    let result = trim(value);
    try { result = result.normalize('NFKC'); } catch (_error) { /* old engines */ }
    return result.replace(/\s+/g, ' ');
  }

  function directLeaves(expression) {
    const values = splitAlternatives(expression);
    return values.map(value => normalize(value.replace(/\{[^{}]*\}/g, '')));
  }

  function resolveReference(reference, rows) {
    if (!reference) return null;
    const universe = Array.isArray(rows) ? rows : [];
    if (typeof reference === 'object') {
      const candidate = rowLike(reference);
      const matches = universe.filter(row => sameRow(row, candidate, universe));
      if (matches.length > 1) return null;
      if (matches.length === 1) return matches[0];
      // An object descriptor is only safe when it resolves to an exact row in
      // the supplied universe.  Returning the detached clone here allowed a
      // missing nested owner to enter prefix discovery and borrow another
      // branch's leaves.
      return universe.length ? null : candidate;
    }
    const needle = trim(reference);
    if (!needle) return null;
    const matches = universe.filter(row => rowId(row) === needle || rowKey(row) === needle);
    // A string key/id carries no occurrence locator. Never let API row order
    // decide which row a duplicated reference means.
    return matches.length === 1 ? matches[0] : null;
  }

  function childReferences(slot) {
    if (!slot || typeof slot !== 'object') return [];
    for (const name of ['childBodies', 'childBodyRows', 'children', 'childOwners']) {
      if (Array.isArray(slot[name])) return slot[name];
    }
    return [];
  }

  function explicitReferences(slot) {
    if (!slot || typeof slot !== 'object') return null;
    for (const name of ['rows', 'ownedRows', 'leafRows', 'members']) {
      if (Array.isArray(slot[name])) return slot[name];
    }
    return null;
  }

  function explicitRows(slot, rows) {
    const references = explicitReferences(slot);
    return references ? references.map(reference => resolveReference(reference, rows)).filter(Boolean) : [];
  }

  function slotToken(slot) {
    return trim(rowField(slot, ['token', 'slotToken', 'slot_token', 'name', 'id']));
  }

  function makeNode(row, slots, rows, seen) {
    const resolvedOwner = resolveReference(rowLike(row), rows);
    const ownerRow = resolvedOwner || rowLike(row) || {};
    const unresolvedOwner = Boolean(Array.isArray(rows) && rows.length && !resolvedOwner);
    const identity = rowIdentity(ownerRow) || rowKey(ownerRow) || `unresolved:${seen.size}`;
    if (seen.has(identity)) return seen.get(identity);
    const node = {
      row: ownerRow,
      identity,
      key: rowKey(ownerRow),
      baseKey: templateBase(ownerRow),
      unresolvedOwner,
      slots: [],
      children: [],
      leaves: [],
    };
    seen.set(identity, node);
    for (const slot of Array.isArray(slots) ? slots : []) {
      const childReferencesForSlot = childReferences(slot);
      const childRows = childReferencesForSlot.map(reference => resolveReference(reference, rows)).filter(Boolean);
      const unresolvedChildren = childReferencesForSlot.filter(reference => !resolveReference(reference, rows));
      const childNodes = childRows.map((child, childIndex) => makeNode(
        child,
        slotsLike(childReferencesForSlot[childIndex]).length
          ? slotsLike(childReferencesForSlot[childIndex]) : slotsLike(child),
        rows,
        seen,
      ));
      const references = explicitReferences(slot);
      const direct = explicitRows(slot, rows);
      const unresolvedRows = references ? references.filter(reference => !resolveReference(reference, rows)) : [];
      const entry = { slot, token: slotToken(slot), rows: direct, children: childNodes,
        unresolvedChildren, unresolvedRows };
      node.slots.push(entry);
      node.children.push(...childNodes);
      node.leaves.push(...direct);
    }
    return node;
  }

  /** Build a nested owner tree from a root row and immediate slot bindings.
   * A child body is only introduced by binding.childBodies; key prefixes are
   * then used to discover its unbound direct leaves. */
  function buildOwnerTree(root, rows, slots) {
    const universe = Array.isArray(rows) ? rows : [];
    const rootRow = resolveReference(rowLike(root), universe) || rowLike(root);
    const rootSlots = Array.isArray(slots) ? slots : slotsLike(root);
    return makeNode(rootRow, rootSlots, universe, new Map());
  }

  function descendants(node) {
    const result = [];
    const visit = current => {
      for (const child of current?.children || []) {
        result.push(child);
        visit(child);
      }
    };
    visit(node);
    return result;
  }

  function claimedSet(value) {
    const set = new Set();
    for (const row of Array.isArray(value) ? value : []) {
      if (typeof row === 'string' || typeof row === 'number') set.add(trim(row));
      else set.add(rowIdentity(row) || rowKey(row));
    }
    return set;
  }

  /**
   * Resolve one slot's direct leaves to rows. Explicit binding rows always
   * win, but they must still be exact rows under this owner. If absent, only
   * rows under the owner key prefix are considered; template rows, nested
   * child descendants, and rows already claimed by another owner are excluded.
   * Numeric key suffixes provide occurrence identity only when unique; source
   * text is a conservative fallback inside that already-owned candidate set.
   */
  function assignLeafRows(owner, slot, rows, options = {}) {
    const universe = Array.isArray(rows) ? rows : [];
    const ownerRow = owner?.row && typeof owner.row === 'object' ? owner.row : owner;
    const expectedExpression = rowField(slot, ['expression', 'sourceExpression', 'source', 'targetExpression', 'target_expression']) || '';
    const expected = directLeaves(expectedExpression);
    const explicitRefs = explicitReferences(slot);
    // Callers that already resolved binding descriptors through the shared row
    // index may provide the canonical row objects here.  This keeps the
    // identity proof on the owner side while avoiding one full-universe scan
    // per leaf.  A detached clone is never accepted as a canonical row.
    const resolvedExplicitRefs = Array.isArray(options.resolvedExplicitRows)
      ? options.resolvedExplicitRows : null;
    const unresolvedResolved = resolvedExplicitRefs
      ? resolvedExplicitRefs.filter(row => !row || typeof row !== 'object' || !universe.includes(row))
      : [];
    const resolvedExplicit = resolvedExplicitRefs
      ? resolvedExplicitRefs.filter(row => row && typeof row === 'object' && universe.includes(row))
      : null;
    const explicit = resolvedExplicit !== null ? resolvedExplicit : explicitRows(slot, universe);
    const rawChildren = Array.isArray(options.childBodies) ? options.childBodies : childReferences(slot);
    const resolvedChildren = rawChildren.map(reference => resolveReference(reference, universe));
    const children = resolvedChildren.filter(Boolean);
    const unresolvedRows = resolvedExplicitRefs !== null
      ? unresolvedResolved
      : (explicitRefs ? explicitRefs.filter(reference => !resolveReference(reference, universe)) : []);
    const unresolvedChildren = rawChildren.filter((_reference, index) => !resolvedChildren[index]);
    const referenceText = reference => typeof reference === 'string' || typeof reference === 'number'
      ? trim(reference) : rowKey(rowLike(reference));
    const fail = (code, message, references = []) => ({
      ok: false, owner: ownerRow, slot, rows: [], mapping: [], candidates: [], expected,
      validatedExplicitRows: [],
      diagnostics: [{ code, message, owner: rowKey(ownerRow), token: slotToken(slot), references }],
    });
    if (owner?.unresolvedOwner || !ownerRow || typeof ownerRow !== 'object') {
      return fail('ambiguous-owner-reference', 'the owner does not resolve to one exact row');
    }
    if (unresolvedRows.length || unresolvedChildren.length) {
      return fail('ambiguous-owner-reference', 'an explicit owner reference does not resolve to one exact row',
        [...unresolvedRows, ...unresolvedChildren].map(referenceText));
    }
    if (resolvedExplicitRefs !== null
        && new Set(explicit.map(row => rowIdentity(row) || rowKey(row))).size !== explicit.length) {
      return fail('ambiguous-owner-reference', 'resolved explicit rows contain a duplicate occurrence',
        explicit.map(row => rowIdentity(row) || rowKey(row)));
    }

    const childOwns = row => children.some(child => {
      const childRow = rowLike(child);
      return sameRow(row, childRow, universe)
        || (prefixOf(childRow) && keyUnder(childRow, row));
    });
    const ownerPrefix = prefixOf(ownerRow);
    const slotPointer = trim(rowField(slot, ['sourcePointer', 'source_pointer', 'pointer']));
    const pointerMatches = row => {
      if (!slotPointer) return true;
      const pointer = rowPointer(row);
      return Boolean(pointer && (pointer === slotPointer || pointer.startsWith(`${slotPointer}/`)));
    };
    const routeMatches = row => sameLogicalFile(ownerRow, row);
    const compactProof = row => compactOwnedBy(row, ownerRow, universe, slot);
    const foreignExplicit = explicit.filter(row => {
      if (!row || isTemplateRow(row) || sameRow(row, ownerRow, universe)) return true;
      // Canonical exports may place the exact leaf under a route-less key
      // while its body owner carries the file prefix. Preserve that explicit
      // binding only when Template owners metadata proves this owner.
      if (ownerPrefix && !keyUnder(ownerRow, row) && !explicitlyOwnedBy(row, ownerRow)
          && !compactProof(row)
          && !legacySlotOwnedBy(row, ownerRow, slot, universe)) return true;
      // An explicit parent binding can legitimately sit under the same key
      // prefix as its child body. The binding's exact row reference preserves
      // that parent occurrence; child-prefix exclusion applies to discovery.
      if (!routeMatches(row) || !pointerMatches(row)) return true;
      return false;
    });
    if (foreignExplicit.length) {
      return fail('foreign-owner-reference', 'an explicit leaf belongs to another owner or child template',
        foreignExplicit.map(row => rowIdentity(row) || rowKey(row)));
    }

    const childIds = new Set(children.map(row => rowIdentity(row) || rowKey(row)));
    const claimed = claimedSet(options.claimedRows || options.claimed || []);
    const explicitMode = explicit.length > 0;
    let candidates = explicitMode ? explicit.slice() : universe.filter(row => {
      const identity = rowIdentity(row) || rowKey(row);
      if (!identity || claimed.has(identity) || childIds.has(identity) || sameRow(row, ownerRow, universe)) return false;
      if (isTemplateRow(row) || !routeMatches(row) || !pointerMatches(row)) return false;
      if (childOwns(row) || (!keyUnder(ownerRow, row) && !compactProof(row))) return false;
      return Boolean(sourceValue(row));
    });

    // Prefix discovery can see direct rows belonging to several sibling slots
    // below the same owner.  Use the token's key family when it is available;
    // otherwise require a single complete numeric family instead of selecting
    // the first `.0` row returned by the API.
    const expectedProbe = directLeaves(expectedExpression);
    const neededIndexes = expectedProbe.map((value, index) => value ? index : null).filter(index => index !== null);
    const leafFamily = row => rowKey(row).replace(/\.\d+$/, '');
    const normalizeName = value => trim(value).replace(/[⟦⟧]/g, '').replace(/:.*$/, '')
      .replace(/[^a-zA-Z0-9]+/g, '').toLocaleLowerCase();
    const tokenName = normalizeName(slotToken(slot));
    const families = new Map();
    if (!explicitMode) {
      for (const row of candidates) {
        const family = leafFamily(row);
        if (!families.has(family)) families.set(family, []);
        families.get(family).push(row);
      }
    }
    const completeFamilies = [...families.entries()].filter(([_family, group]) =>
      neededIndexes.every(index => group.filter(row => terminalIndex(row) === index).length === 1));
    const tokenFamilies = tokenName
      ? completeFamilies.filter(([family]) => normalizeName(family.split('.').at(-1)) === tokenName)
      : [];
    const selectedFamilies = tokenFamilies.length ? tokenFamilies : completeFamilies;
    const ambiguousFamilies = !explicitMode && selectedFamilies.length > 1 ? selectedFamilies : [];
    if (!explicitMode && selectedFamilies.length === 1) candidates = selectedFamilies[0][1];

    // A square-bracket runtime reference has no independent row unless an
    // explicit binding proves one. Keep it in the occurrence shape, but never
    // let a nearby source row satisfy it through prefix or text matching.
    const runtimeOccurrences = new Set(expected.map((value, index) => {
      if (!/^\[[^\[\]\r\n]+\]$/.test(trim(value))) return null;
      const physical = explicit.some(row => normalize(sourceValue(row)) === normalize(value));
      return physical ? null : index;
    }).filter(index => index !== null));

    const candidateIdentity = row => rowIdentity(row) || rowKey(row);
    const candidateKey = row => `${normalizeRoute(rowLogicalFile(row))}\u0000${rowKey(row)}`;
    const keyGroups = new Map();
    if (!explicitMode) {
      for (const row of candidates) {
        const key = candidateKey(row);
        if (!rowKey(row)) continue;
        if (!keyGroups.has(key)) keyGroups.set(key, []);
        keyGroups.get(key).push(row);
      }
    }
    // Repeated keys without an explicit occurrence locator are ambiguous even
    // when their source text differs. Choosing one by API order would cross a
    // branch or owner; exact bindings remain allowed to carry those rows.
    const ambiguousKeys = [...keyGroups.values()].filter(group => group.length > 1);

    const used = new Set();
    let mapping = expected.map(() => null);
    if (!ambiguousKeys.length && !ambiguousFamilies.length) {
      mapping = expected.map((value, index) => {
        if (runtimeOccurrences.has(index) || !value) return null;
        const available = candidates.filter(row => !used.has(candidateIdentity(row)));
        const numeric = available.filter(row => terminalIndex(row) === index);
        if (numeric.length === 1) {
          const identity = candidateIdentity(numeric[0]);
          used.add(identity);
          return numeric[0];
        }
        const wanted = normalize(value);
        const matches = available.filter(row => normalize(sourceValue(row)) === wanted);
        if (matches.length === 1) {
          const identity = candidateIdentity(matches[0]);
          used.add(identity);
          return matches[0];
        }
        return null;
      });
    }

    // An explicit ordered binding is stronger than source text. This also
    // preserves duplicate source leaves whose exact API references are known.
    const nonEmptyIndexes = expected.map((value, index) =>
      value && !runtimeOccurrences.has(index) ? index : null).filter(index => index !== null);
    const explicitIds = new Set(explicit.map(candidateIdentity));
    const exactNumericMapping = nonEmptyIndexes.every(index => mapping[index]
      && terminalIndex(mapping[index]) === index
      && normalize(sourceValue(mapping[index])) === normalize(expected[index]));
    if (explicitMode && !exactNumericMapping && !ambiguousKeys.length && !explicitIds.has('')
        && explicit.length === nonEmptyIndexes.length && explicitIds.size === explicit.length) {
      mapping = expected.map(() => null);
      nonEmptyIndexes.forEach((index, position) => { mapping[index] = explicit[position]; });
    }

    const missing = mapping.map((row, index) => row || !expected[index] || runtimeOccurrences.has(index) ? null : index)
      .filter(index => index !== null);
    const duplicate = candidates.filter((row, index) => candidates
      .slice(0, index).some(other => sameRow(row, other, universe)));
    const ok = missing.length === 0 && !duplicate.length && !ambiguousKeys.length
      && !ambiguousFamilies.length && (!expected.length || mapping.length === expected.length);
    const diagnostics = [];
    if (missing.length) diagnostics.push({
      code: 'unresolved-owner-leaf',
      message: 'one or more direct slot leaves have no uniquely owned row',
      owner: rowKey(ownerRow), token: slotToken(slot), missing,
    });
    if (ambiguousKeys.length) diagnostics.push({
      code: 'ambiguous-owner-leaf',
      message: 'multiple candidate rows share one owner key without an exact occurrence binding',
      owner: rowKey(ownerRow), token: slotToken(slot),
      keys: ambiguousKeys.map(group => group.map(row => rowIdentity(row) || rowKey(row))),
    });
    if (ambiguousFamilies.length) diagnostics.push({
      code: 'ambiguous-owner-leaf',
      message: 'multiple candidate key families can satisfy this owner slot',
      owner: rowKey(ownerRow), token: slotToken(slot),
      families: ambiguousFamilies.map(([_family, group]) => group.map(row => rowIdentity(row) || rowKey(row))),
    });
    return {
      ok,
      owner: ownerRow,
      slot,
      rows: mapping.filter(Boolean),
      mapping,
      candidates,
      expected,
      validatedExplicitRows: explicit.slice(),
      runtimeOccurrences: [...runtimeOccurrences],
      diagnostics,
    };
  }

  function assignImmediateLeafRows(owner, slot, rows, options) {
    return assignLeafRows(owner, slot, rows, options);
  }

  /** Resolve every direct slot in an owner tree. Explicitly bound rows from
   * ancestors and sibling slots are carried as claims into descendant
   * prefix-discovery, preventing a row such as `complex.forward.0` from being
   * mistaken for a leaf of the nested `complex.forward` child body. */
  function assignOwnerTreeLeaves(tree, rows, options = {}) {
    const universe = Array.isArray(rows) ? rows : [];
    const allExplicit = [];
    const collectExplicit = node => {
      for (const entry of node?.slots || []) {
        allExplicit.push(...(entry.rows || []));
        for (const child of entry.children || []) collectExplicit(child);
      }
    };
    collectExplicit(tree);
    const assignments = [];
    const assignedRows = [];
    const visit = node => {
      for (const entry of node?.slots || []) {
        const unresolved = [...(entry.unresolvedRows || []), ...(entry.unresolvedChildren || [])];
        if (node?.unresolvedOwner || unresolved.length) {
          const references = unresolved.map(reference =>
            typeof reference === 'string' || typeof reference === 'number' ? trim(reference) : rowKey(rowLike(reference)));
          assignments.push({ node, entry, ok: false, owner: node.row, slot: entry.slot,
            rows: [], mapping: [], candidates: [], expected: [], diagnostics: [{
              code: 'ambiguous-owner-reference',
              message: node?.unresolvedOwner
                ? 'the owner does not resolve to one exact row'
                : 'an explicit owner reference does not resolve to one exact row',
              owner: rowKey(node.row), token: slotToken(entry.slot), references,
            }] });
          continue;
        }
        const own = new Set((entry.rows || []).map(row => rowIdentity(row) || rowKey(row)));
        const claimedRows = [...allExplicit, ...assignedRows]
          .filter(row => !own.has(rowIdentity(row) || rowKey(row)));
        // A binding with childBodies owns a nested template, not a direct
        // leaf occurrence. Do not ask the parent slot's composite expression
        // (for example `{and your {copies|clones}|}`) to resolve as a leaf;
        // recurse into the child owner instead.
        if ((entry.children || []).length && !(entry.rows || []).length) {
          assignments.push({
            node,
            entry,
            ok: true,
            owner: node.row,
            slot: entry.slot,
            rows: [],
            mapping: [],
            candidates: [],
            expected: [],
            diagnostics: [],
          });
          for (const child of entry.children || []) visit(child);
          continue;
        }
        const result = assignLeafRows(node.row, entry.slot, universe, {
          ...options,
          claimedRows,
          childBodies: (entry.children || []).map(child => child.row),
        });
        assignments.push({ node, entry, ...result });
        if (result.ok) assignedRows.push(...(result.rows || []));
        for (const child of entry.children || []) visit(child);
      }
    };
    visit(tree);
    return {
      ok: assignments.every(item => item.ok),
      assignments,
      rows: assignments.flatMap(item => item.rows || []),
      diagnostics: assignments.flatMap(item => item.diagnostics || []),
    };
  }

  return {
    rowKey,
    rowId,
    rowIdentity,
    sameRow,
    normalizeRoute,
    sameRoute,
    sameLogicalFile,
    templateBase,
    isTemplateRow,
    potentialUnmarkedRoot,
    rootTemplate,
    resolveRootReference,
    prefixOf,
    keyUnder,
    terminalIndex,
    buildOwnerTree,
    descendants,
    assignLeafRows,
    compactOwnedBy,
    assignImmediateLeafRows,
    assignOwnerTreeLeaves,
  };
});

/* ---- 49-assignment-ui.js ---- */
// sorcery-paratranz-review:module=49-assignment-ui
(function installAssignmentUi(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.assignmentUi = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createAssignmentUi(root) {
  'use strict';
  const { splitAlternatives } = root.SorceryParaTranz?.sentences || require('./30-sentences.js');

  function resolveDocument(options, host) {
    return options?.document || host?.ownerDocument
      || (typeof document !== 'undefined' ? document : null);
  }

  function appendText(documentLike, parent, value, className) {
    const element = documentLike.createElement('span');
    if (className) element.className = className;
    element.textContent = String(value ?? '');
    parent.appendChild(element);
    return element;
  }

  // This surface deals in whole choice groups. Source cards keep their
  // position, while target groups move only across structurally compatible
  // cards. Exact candidate references are retained solely in this closure.
  function mountPreselectionCards(host, choices, options = {}) {
    const documentLike = resolveDocument(options, host);
    if ((choices || []).length && choices.every(choice => choice.fullNestedAssignments === true)) {
      const element = documentLike.createElement('section');
      element.className = 'pt-preselection-nested-parent';
      const controllers = choices.map((choice, index) => {
        const parentCard = documentLike.createElement('article');
        parentCard.className = 'pt-preselection-parent-card';
        appendText(documentLike, parentCard, `模板 ${index + 1}`, 'pt-preselection-source');
        element.appendChild(parentCard);
        const branchChoices = (choice.branches || []).map(branch => ({
          displayText: branch.displayText,
          candidates: (choice.candidates || []).map((candidate, slotIndex) => ({
            ...candidate, rootSlotRef: undefined, parentPath: `nested-ui-${index}`, slotIndex,
          })).filter(candidate => !Array.isArray(branch.compatibleCandidateRefs)
            || branch.compatibleCandidateRefs.includes(candidate.candidateRef)),
        }));
        return mountPreselectionCards(parentCard, branchChoices, { ...options, onChange: () => options.onChange?.({ reason: 'order' }) });
      });
      host.appendChild(element);
      return { element, get valid() { return controllers.every(controller => controller.valid); },
        getAssignments() { return controllers.map((controller, index) => ({
          parentPath: choices[index].parentPath, groupIndex: choices[index].groupIndex,
          nestedBranches: controller.getAssignments().map(item => ({
            branchIndex: choices[index].branches[item.groupIndex].branchIndex, candidateRef: item.candidateRef,
          })),
        })); },
        destroy() { controllers.forEach(controller => controller.destroy()); element.remove?.(); } };
    }
    if ((choices || []).some(choice => choice.candidates?.some(candidate => candidate.rootSlotRef))) {
      const element = documentLike.createElement('section');
      element.className = 'pt-preselection-nested-parent';
      choices.forEach((choice, groupIndex) => {
        const card = documentLike.createElement('article');
        card.className = 'pt-preselection-parent-card';
        appendText(documentLike, card, `模板 ${groupIndex + 1}：嵌套结构无法完整对应`, 'pt-preselection-error');
        (choice.candidates || []).forEach(candidate => {
          const child = documentLike.createElement('div');
          child.className = 'pt-preselection-nested';
          appendText(documentLike, child, candidate.sourceText || '', 'pt-preselection-source');
          appendText(documentLike, child, candidate.displayText || '', 'pt-preselection-target');
          card.appendChild(child);
        });
        element.appendChild(card);
      });
      host.appendChild(element);
      // The legacy nested-owner mapper accepts only a single child choice.
      // It cannot account for every edited alternative, so this UI must not
      // manufacture a full-branch confirmation from that partial contract.
      return { element, valid: false, getAssignments() { return []; }, destroy() { element.remove?.(); } };
    }
    const element = documentLike.createElement('section');
    element.className = 'pt-assignment-ui pt-preselection-ui';
    element.setAttribute?.('aria-label', '写回预选');
    const sources = new Map();
    (choices || []).forEach((choice, groupIndex) => {
      (choice.candidates || []).forEach(candidate => {
        const ref = candidate.slotRef || candidate.candidateRef;
        if (!ref) return;
        if (!sources.has(ref)) sources.set(ref, { ref, candidate, entries: new Map() });
        sources.get(ref).entries.set(groupIndex, candidate);
      });
    });
    const cards = [...sources.values()].sort((a, b) => (a.candidate.slotIndex ?? 0) - (b.candidate.slotIndex ?? 0));
    let order = choices.map((_, index) => index);
    let active = 0;
    let pointerDrag = null;
    let destroyed = false;
    const handles = [];
    const nodes = [];
    const view = documentLike.defaultView;
    const reducedMotion = () => Boolean(view?.matchMedia?.('(prefers-reduced-motion: reduce)').matches);
    const animations = new Set();
    const shifts = new Map();
    function animate(node, frames, duration = 180, easing = 'cubic-bezier(.2,.8,.2,1)') {
      if (reducedMotion() || !node?.animate) return null;
      const animation = node.animate(frames, { duration, easing });
      animations.add(animation);
      animation.finished.then(() => animations.delete(animation), () => animations.delete(animation));
      return animation;
    }
    const parent = card => card.candidate.parentPath || String(card.candidate.ownerPath || 'root').replace(/\/slot:\d+$/, '');
    const count = card => card.candidate.leafCount ?? card.candidate.leafOccurrences?.length ?? 1;
    const structure = card => {
      const occurrences = card.candidate.leafOccurrences;
      if (Array.isArray(occurrences) && occurrences.length) {
        return occurrences.map(item => `${item.empty ? 'e' : 'v'}${item.nested ? 'n' : ''}`).join(',');
      }
      return String(card.candidate.structureFingerprint || card.candidate.branchStructure || '');
    };
    const batchKey = card => `${parent(card)}\u0000${count(card)}\u0000${structure(card)}`;
    const batchByKey = new Map();
    cards.forEach((card, position) => {
      const key = batchKey(card);
      if (!batchByKey.has(key)) batchByKey.set(key, { key, count: count(card), parentPath: parent(card), positions: [] });
      batchByKey.get(key).positions.push(position);
    });
    const batches = [...batchByKey.values()].filter(batch => batch.positions.length > 1);
    let currentBatch = 0;
    const confirmedBatches = new Set();
    const detailedOrders = new Map();
    const detailedMode = options.displayMode === 'detailed';
    const choiceLeaves = choice => splitAlternatives(choice?.raw ?? choice?.displayText).map(value => value.trim());
    const peers = index => cards.map((card, position) => ({ card, position }))
      .filter(({ card }) => batchKey(card) === batchKey(cards[index]));
    const matchingValid = next => cards.length === choices.length && cards.every((card, index) => card.entries.has(next[index]));
    const allBatchesConfirmed = () => matchingValid(order) && confirmedBatches.size === batches.length;
    const valid = next => matchingValid(next) && confirmedBatches.size === batches.length;
    if (!valid(order) && cards.length === choices.length) {
      const match = (index, used, path) => {
        if (index === cards.length) return path;
        for (const group of cards[index].entries.keys()) {
          if (used.has(group)) continue;
          const result = match(index + 1, new Set([...used, group]), [...path, group]);
          if (result) return result;
        }
        return null;
      };
      order = match(0, new Set(), []) || order;
    }
    const assignments = () => cards.map((card, index) => {
      const groupIndex = order[index];
      const candidate = card.entries.get(groupIndex);
      return candidate ? { groupIndex, parentPath: candidate.parentPath, token: candidate.token, slotRef: candidate.slotRef,
        candidateRef: candidate.candidateRef, ownerPath: candidate.ownerPath,
        ownerRef: candidate.ownerRef,
        texts: detailedMode ? (detailedOrders.get(candidate.slotRef || candidate.candidateRef) || choiceLeaves(choices[groupIndex]))
          .filter(value => String(value).trim() && String(value).trim() !== '∅').slice() : [] } : null;
    }).filter(Boolean).sort((a, b) => a.groupIndex - b.groupIndex);
    function movedOrder(from, to) {
      if (destroyed || !cards[from] || !cards[to]) return null;
      const positions = peers(from).map(item => item.position);
      if (!positions.includes(to)) return null;
      const values = positions.map(index => order[index]);
      const [value] = values.splice(positions.indexOf(from), 1);
      values.splice(positions.indexOf(to), 0, value);
      const next = order.slice();
      positions.forEach((position, index) => { next[position] = values[index]; });
      return matchingValid(next) ? next : null;
    }
    function move(from, to) {
      if (pointerDrag || from === to) return false;
      const next = movedOrder(from, to);
      if (!next) return false;
      order = next;
      const batchIndex = batches.findIndex(batch => batch.positions.includes(from));
      for (let index = Math.max(0, batchIndex); index < batches.length; index += 1) confirmedBatches.delete(index);
      active = to; render(); handles[active]?.focus?.();
      options.onChange?.({ reason: 'order', assignments: assignments(), valid: allBatchesConfirmed() });
      return true;
    }
    function confirmBatch() {
      if (!matchingValid(order) || !batches.length) return false;
      confirmedBatches.add(currentBatch);
      if (currentBatch < batches.length - 1) currentBatch += 1;
      render();
      options.onChange?.({ reason: 'batch-confirmed', assignments: assignments(), valid: allBatchesConfirmed() });
      return true;
    }
    function showBatch(index) {
      if (!batches.length) return false;
      currentBatch = Math.max(0, Math.min(batches.length - 1, index));
      render();
      return true;
    }
    function render() {
      element.replaceChildren(); handles.length = 0; nodes.length = 0;
      element.dataset.cardMode = detailedMode ? 'detailed' : 'simple';
      const matched = matchingValid(order);
      if (!matched) {
        appendText(documentLike, element, '分支无法完整对应', 'pt-preselection-error');
        const unmatched = documentLike.createElement('div');
        unmatched.className = 'pt-preselection-unmatched';
        appendText(documentLike, unmatched, '待对应译文', 'pt-preselection-source');
        choices.forEach(choice => appendText(documentLike, unmatched, choice.displayText || choice.raw || '（空）', 'pt-preselection-target'));
        element.appendChild(unmatched);
      }
      if (batches.length) {
        const heading = documentLike.createElement('header');
        heading.className = 'pt-preselection-batch-heading';
        const batchTitle = documentLike.createElement('strong');
        batchTitle.textContent = `第 ${currentBatch + 1} / ${batches.length} 组 · ${batches[currentBatch].count} 个叶槽`;
        const batchMeta = documentLike.createElement('span');
        batchMeta.textContent = batches[currentBatch].parentPath === 'root' ? '主模板' : '子模板';
        heading.append(batchTitle, batchMeta); element.appendChild(heading);
        const progress = documentLike.createElement('div');
        progress.className = 'pt-preselection-batch-progress';
        progress.setAttribute?.('role', 'progressbar');
        progress.setAttribute?.('aria-valuemin', '0'); progress.setAttribute?.('aria-valuemax', String(batches.length));
        progress.setAttribute?.('aria-valuenow', String(confirmedBatches.size));
        progress.style?.setProperty?.('--pt-batch-progress', String(Math.round(confirmedBatches.size / batches.length * 100)));
        const progressText = documentLike.createElement('span');
        progressText.textContent = `${confirmedBatches.size} / ${batches.length} 组已确认`;
        progress.appendChild(progressText); element.appendChild(progress);
      }
      const visiblePositions = batches.length ? batches[currentBatch].positions : cards.map((_card, index) => index);
      visiblePositions.forEach(index => {
        const card = cards[index];
        const node = documentLike.createElement('article');
        node.className = 'pt-preselection-card';
        node.dataset.preselectionCard = String(index);
        const handle = documentLike.createElement('button');
        handle.type = 'button'; handle.className = 'pt-preselection-handle';
        handle.textContent = '⠿'; handle.setAttribute?.('aria-label', `拖动槽位 ${index + 1}`);
        const movable = matched && peers(index).length > 1;
        handle.disabled = !movable;
        handle.draggable = false;
        handle.setAttribute?.('aria-disabled', String(!movable));
        handle.addEventListener?.('focus', () => { active = index; });
        node.draggable = false;
        node.addEventListener?.('pointerdown', event => {
          active = index; handle.focus?.();
          if (!movable || event.button !== 0 || event.isPrimary === false || pointerDrag) return;
          event.preventDefault?.(); event.stopPropagation?.();
          startDrag(event, index, node);
        });
        handle.addEventListener?.('keydown', event => {
          if (pointerDrag) return;
          if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
            event.preventDefault?.();
            const next = visiblePositions.indexOf(index) + (event.key === 'ArrowLeft' ? -1 : 1);
            active = visiblePositions[Math.max(0, Math.min(visiblePositions.length - 1, next))];
            handles[active]?.focus?.();
          } else if (/^[1-9]$/.test(String(event.key))) {
            event.preventDefault?.(); const target = peers(index)[Number(event.key) - 1]?.position;
            if (target != null) move(index, target);
          }
        });
        node.addEventListener?.('dragstart', event => event.preventDefault?.());
        node.addEventListener?.('lostpointercapture', event => {
          if (pointerDrag?.pointerId === event.pointerId) finishDrag(false);
        });
        const textBox = documentLike.createElement('div');
        textBox.className = 'pt-preselection-pair';
        appendText(documentLike, textBox, card.candidate.sourceText || `模板 ${index + 1}`, 'pt-preselection-source');
        if (matched) appendText(documentLike, textBox, choices[order[index]]?.displayText || choices[order[index]]?.raw || '（空）', 'pt-preselection-target');
        if (detailedMode && matched) {
          const sourceLeaves = (card.candidate.leafOccurrences || []).map(item => item.value || (item.empty ? '∅' : ''));
          const key = card.ref;
          const values = detailedOrders.get(key) || choiceLeaves(choices[order[index]]);
          if (!detailedOrders.has(key)) detailedOrders.set(key, values.slice());
          if (sourceLeaves.length === values.length && sourceLeaves.length > 1) {
            const detail = documentLike.createElement('div');
            detail.className = 'pt-preselection-detail-leaves';
            sourceLeaves.forEach((sourceValue, leafIndex) => {
              const mini = documentLike.createElement('div');
              mini.className = 'pt-preselection-detail-pair';
              const sourceLeaf = appendText(documentLike, mini, sourceValue || '∅（空槽）', 'pt-preselection-detail-leaf');
              sourceLeaf.dataset.language = 'en';
              const target = documentLike.createElement('button');
              target.type = 'button'; target.draggable = true;
              target.className = 'pt-preselection-detail-leaf'; target.dataset.language = 'zh';
              target.dataset.leafIndex = String(leafIndex); target.dataset.slotRef = key;
              target.textContent = values[leafIndex] || '∅（空槽）';
              target.draggable = Boolean(values[leafIndex] && values[leafIndex] !== '∅');
              target.setAttribute?.('aria-label', `中文叶项 ${leafIndex + 1}，拖动调整顺序`);
              target.addEventListener?.('pointerdown', event => event.stopPropagation?.());
              target.addEventListener?.('dragstart', event => {
                event.stopPropagation?.();
                event.dataTransfer?.setData?.('text/plain', `${key}:${leafIndex}`);
                if (event.dataTransfer) event.dataTransfer.effectAllowed = 'move';
              });
              target.addEventListener?.('dragover', event => { event.preventDefault?.(); event.stopPropagation?.(); });
              target.addEventListener?.('drop', event => {
                event.preventDefault?.(); event.stopPropagation?.();
                const payload = String(event.dataTransfer?.getData?.('text/plain') || '');
                const split = payload.lastIndexOf(':');
                if (split < 0 || payload.slice(0, split) !== key) return;
                const from = Number(payload.slice(split + 1)); const to = Number(target.dataset.leafIndex);
                if (!Number.isInteger(from) || !Number.isInteger(to) || from === to) return;
                if (!values[from] || values[from] === '∅' || !values[to] || values[to] === '∅') return;
                const next = values.slice(); const [value] = next.splice(from, 1); next.splice(to, 0, value);
                detailedOrders.set(key, next);
                const batchIndex = batches.findIndex(batch => batch.positions.includes(index));
                for (let batch = Math.max(0, batchIndex); batch < batches.length; batch += 1) confirmedBatches.delete(batch);
                render(); options.onChange?.({ reason: 'leaf-order', assignments: assignments(), valid: allBatchesConfirmed() });
              });
              mini.appendChild(target); detail.appendChild(mini);
            });
            textBox.appendChild(detail);
          }
        }
        const nested = card.candidate.nestedOwner?.children || [];
        nested.forEach((child, childIndex) => {
          const childCard = documentLike.createElement('div');
          childCard.className = 'pt-preselection-nested';
          appendText(documentLike, childCard, child.sourceText || `嵌套模板 ${childIndex + 1}`, 'pt-preselection-source');
          if (child.targetText) appendText(documentLike, childCard, child.targetText, 'pt-preselection-target');
          textBox.appendChild(childCard);
        });
        // Later batches retain their occurrence indices, including gaps for hidden slots.
        node.append(handle, textBox); handles[index] = handle; nodes[index] = node; element.appendChild(node);
      });
      if (batches.length) {
        const navigation = documentLike.createElement('nav');
        navigation.className = 'pt-preselection-batch-nav';
        const back = documentLike.createElement('button');
        back.type = 'button'; back.className = 'pt-button-tertiary'; back.textContent = '上一组';
        back.disabled = currentBatch === 0;
        back.addEventListener?.('click', () => showBatch(currentBatch - 1));
        const confirm = documentLike.createElement('button');
        confirm.type = 'button'; confirm.className = 'pt-button-primary';
        confirm.textContent = confirmedBatches.has(currentBatch) && currentBatch === batches.length - 1 ? '已确认全部' : '确认本组';
        confirm.disabled = !matched || (confirmedBatches.has(currentBatch) && currentBatch === batches.length - 1);
        confirm.addEventListener?.('click', confirmBatch);
        navigation.append(back, confirm); element.appendChild(navigation);
      }
    }

    function startDrag(event, index, node) {
      // A fresh grab takes over immediately from any settling ghost.
      const rect = node.getBoundingClientRect();
      animations.forEach(animation => animation.cancel()); animations.clear();
      shifts.forEach(animation => animation.cancel()); shifts.clear();
      const ghost = node.cloneNode(true);
      ghost.className = 'pt-preselection-card pt-preselection-ghost';
      ghost.removeAttribute('data-preselection-card');
      ghost.setAttribute('aria-hidden', 'true'); ghost.inert = true;
      Object.assign(ghost.style, { width: `${rect.width}px`, left: '0px', top: '0px', pointerEvents: 'none' });
      (element.closest?.('.pt-writeback-dialog') || host).appendChild(ghost);
      const placeholder = documentLike.createElement('div');
      placeholder.className = 'pt-preselection-placeholder';
      placeholder.setAttribute('aria-hidden', 'true');
      placeholder.style.height = `${Math.min(rect.height, 96)}px`;
      placeholder.style.display = 'none'; element.appendChild(placeholder);
      pointerDrag = { index, target: index, pointerId: event.pointerId, node, ghost, placeholder,
        x: event.clientX, y: event.clientY, offsetX: event.clientX - rect.left,
        offsetY: event.clientY - rect.top, scroll: element.closest?.('.pt-writeback-dialog-scroll'), frame: null,
        boxes: nodes.map(item => item.getBoundingClientRect()), dropAllowed: true };
      pointerDrag.scrollStart = pointerDrag.scroll?.scrollTop || 0;
      node.dataset.dragging = 'true'; element.dataset.dragging = 'true';
      node.setPointerCapture?.(event.pointerId);
      positionGhost();
      animate(ghost, [{ scale: '1', boxShadow: '0 2px 6px #0002' },
        { scale: '1.018', boxShadow: '0 8px 20px #0002' }], 240, 'cubic-bezier(.22,1,.36,1)');
      documentLike.addEventListener?.('keydown', cancelKey, true);
      pointerDrag.frame = view?.requestAnimationFrame?.(scrollFrame);
    }
    function positionGhost() {
      const drag = pointerDrag;
      // Translation follows the pointer exactly; lifting and snapping never
      // animate this live transform or take control of the pointer position.
      if (drag) drag.ghost.style.transform = `translate3d(${drag.x - drag.offsetX}px,${drag.y - drag.offsetY}px,0)`;
    }
    function updateAlignment(drag, targetIndex, scrolled) {
      const target = targetIndex == null || targetIndex === drag.index ? null : drag.boxes[targetIndex];
      const source = drag.boxes[drag.index];
      const nearest = distances => {
        const sorted = distances.sort((a, b) => a[1] - b[1]);
        return sorted[0][1] <= 10 ? sorted[0][0] : '';
      };
      const left = drag.x - drag.offsetX, top = drag.y - drag.offsetY;
      const x = target ? nearest([['start', Math.abs(left - target.left)],
        ['center', Math.abs(left + source.width / 2 - target.left - target.width / 2)],
        ['end', Math.abs(left + source.width - target.right)]]) : '';
      const y = target ? nearest([['start', Math.abs(top - target.top + scrolled)],
        ['center', Math.abs(top + source.height / 2 - target.top - target.height / 2 + scrolled)],
        ['end', Math.abs(top + source.height - target.bottom + scrolled)]]) : '';
      drag.placeholder.dataset.alignX = x; drag.placeholder.dataset.alignY = y;
    }
    function clearReorderTimer(drag) {
      if (drag.reorderTimer != null) (view?.clearTimeout || clearTimeout)(drag.reorderTimer);
      drag.reorderTimer = null;
      drag.pendingTarget = null;
    }
    function targetAtPointer(force = false) {
      const drag = pointerDrag;
      if (!drag) return;
      const hit = documentLike.elementFromPoint?.(drag.x, drag.y);
      const bounds = element.getBoundingClientRect();
      const inside = hit && element.contains(hit) && drag.x >= bounds.left && drag.x <= bounds.right
        && drag.y >= bounds.top && drag.y <= bounds.bottom;
      const scrolled = (drag.scroll?.scrollTop || 0) - drag.scrollStart;
      // Hit-test stable layout slots, not the animated cards. This avoids
      // oscillating across an item that is still moving away from the pointer.
      const distance = box => Math.hypot(drag.x - (box.left + box.width / 2), drag.y - (box.top + box.height / 2 - scrolled));
      const index = inside ? drag.boxes.reduce((best, box, position) => best == null || distance(box) < distance(drag.boxes[best]) ? position : best, null) : null;
      const next = index == null ? null : movedOrder(drag.index, index);
      const to = next ? index : null;
      drag.dropAllowed = to != null;
      drag.dropIndex = to;
      updateAlignment(drag, to, scrolled);
      nodes.forEach(node => { delete node.dataset.dropTarget; });
      if (to != null) nodes[to].dataset.dropTarget = 'true';
      if (to == null || to === drag.target) { clearReorderTimer(drag); return; }
      const target = drag.boxes[to];
      Object.assign(drag.placeholder.style, { display: '', top: `${target.top - scrolled - bounds.top}px`,
        left: `${target.left - bounds.left}px`, width: `${target.width}px`, height: `${target.height}px` });
      if (force) { clearReorderTimer(drag); previewTarget(drag, to, bounds, scrolled); return; }
      if (drag.pendingTarget === to) return;
      clearReorderTimer(drag);
      drag.pendingTarget = to;
      // Passing over a slot only updates its marker; resting there previews insertion.
      drag.reorderTimer = (view?.setTimeout || setTimeout)(() => {
        drag.reorderTimer = null;
        if (pointerDrag !== drag || drag.pendingTarget !== to || drag.dropIndex !== to) return;
        drag.pendingTarget = null;
        previewTarget(drag, to, element.getBoundingClientRect(), (drag.scroll?.scrollTop || 0) - drag.scrollStart);
      }, 140);
    }
    function previewTarget(drag, to, bounds, scrolled) {
      drag.target = to;
      const positions = peers(drag.index).map(item => item.position), visual = nodes.map((_, index) => index);
      const peersOrder = positions.slice(), [source] = peersOrder.splice(positions.indexOf(drag.index), 1);
      peersOrder.splice(positions.indexOf(to), 0, source);
      positions.forEach((position, index) => { visual[position] = peersOrder[index]; });
      visual.forEach((original, position) => {
        const node = nodes[original], box = drag.boxes[original], target = drag.boxes[position];
        const dx = target.left - box.left, dy = target.top - box.top;
        const current = node.getBoundingClientRect(), currentX = current.left - box.left, currentY = current.top - (box.top - scrolled);
        shifts.get(node)?.cancel();
        node.style.transform = `translate(${dx}px,${dy}px)`;
        const animation = original === drag.index || (Math.abs(currentX - dx) < .5 && Math.abs(currentY - dy) < .5) ? null
          : animate(node, [{ transform: `translate(${currentX}px,${currentY}px)` }, { transform: `translate(${dx}px,${dy}px)` }], 240, 'cubic-bezier(.22,1,.36,1)');
        if (animation) shifts.set(node, animation);
        if (original === drag.index) {
          Object.assign(drag.placeholder.style, { display: '', top: `${target.top - scrolled - bounds.top}px`,
            left: `${target.left - bounds.left}px`, width: `${target.width}px`, height: `${target.height}px` });
        }
      });
    }
    function scrollFrame(timestamp) {
      const drag = pointerDrag;
      if (!drag) return;
      if (drag.scroll) {
        const box = drag.scroll.getBoundingClientRect(), edge = Math.min(56, box.height / 4);
        const proximity = edge > 0 ? drag.y < box.top + edge ? -(box.top + edge - drag.y) / edge
          : drag.y > box.bottom - edge ? (drag.y - box.bottom + edge) / edge : 0 : 0;
        const elapsed = Math.min(32, Math.max(0, timestamp - (drag.lastFrame ?? timestamp - 16.67))) / 16.67;
        // Quadratic acceleration is gentle on entering the edge band and
        // reaches its cap only close to the boundary, independent of refresh rate.
        const delta = drag.x >= box.left - 24 && drag.x <= box.right + 24
          ? Math.sign(proximity) * Math.min(1, Math.abs(proximity)) ** 2 * 18 * elapsed : 0;
        if (delta) { drag.scroll.scrollTop += delta; targetAtPointer(); }
      }
      drag.lastFrame = timestamp;
      drag.frame = view?.requestAnimationFrame?.(scrollFrame);
    }
    function cancelKey(event) {
      if (event.key === 'Escape' && pointerDrag) {
        event.preventDefault(); event.stopPropagation(); finishDrag(false);
      }
    }
    function finishDrag(commit) {
      const drag = pointerDrag;
      if (!drag) return;
      clearReorderTimer(drag);
      pointerDrag = null;
      view?.cancelAnimationFrame?.(drag.frame);
      documentLike.removeEventListener?.('keydown', cancelKey, true);
      // Null the state before releasing capture: lostpointercapture is a cancel
      // only while a gesture is active, never a second drop or a rollback.
      if (drag.node.hasPointerCapture?.(drag.pointerId)) drag.node.releasePointerCapture(drag.pointerId);
      drag.placeholder.remove(); delete element.dataset.dragging;
      const previousBoxes = nodes.reduce((boxes, node, position) => boxes.set(order[position], node.getBoundingClientRect()), new Map());
      const draggedGroup = order[drag.index];
      shifts.forEach(animation => animation.cancel()); shifts.clear();
      nodes.forEach(node => { node.style.transform = ''; delete node.dataset.dragging; delete node.dataset.dropTarget; });
      const to = commit && drag.dropAllowed && drag.dropIndex != null ? drag.dropIndex : drag.index;
      const moved = move(drag.index, to);
      // Bridge the preview to the committed DOM so a quick drop never snaps its neighbours.
      nodes.forEach((node, position) => {
        if (order[position] === draggedGroup) return;
        const before = previousBoxes.get(order[position]), after = node.getBoundingClientRect();
        if (!before) return;
        const dx = before.left - after.left, dy = before.top - after.top;
        if (Math.abs(dx) < .5 && Math.abs(dy) < .5) return;
        animate(node, [{ transform: `translate(${dx}px,${dy}px)` }, { transform: 'translate(0px,0px)' }], 260, 'cubic-bezier(.22,1,.36,1)');
      });
      const destination = nodes[moved ? to : drag.index]?.getBoundingClientRect();
      // Keep the landing card above neighbours that are still passing its slot.
      animate(nodes[moved ? to : drag.index], [{ zIndex: 1, opacity: .65 },
        { zIndex: 1, opacity: 1 }], 260, 'cubic-bezier(.22,1,.36,1)');
      const start = drag.ghost.style.transform;
      const end = destination ? `translate3d(${destination.left}px,${destination.top}px,0)` : start;
      const animation = animate(drag.ghost, [{ transform: start, scale: '1.018', opacity: .9, boxShadow: '0 8px 20px #0002' },
        { transform: end, scale: '1', opacity: 0, boxShadow: '0 2px 6px #0001' }], 260, 'cubic-bezier(.22,1,.36,1)');
      if (animation) animation.finished.then(() => drag.ghost.remove(), () => drag.ghost.remove());
      else drag.ghost.remove();
      handles[moved ? to : drag.index]?.focus?.();
    }
    element.addEventListener?.('pointermove', event => {
      if (!pointerDrag || event.pointerId !== pointerDrag.pointerId) return;
      event.preventDefault?.(); event.stopPropagation?.();
      pointerDrag.x = event.clientX; pointerDrag.y = event.clientY;
      positionGhost(); targetAtPointer();
    });
    element.addEventListener?.('pointerup', event => {
      if (pointerDrag?.pointerId !== event.pointerId) return;
      event.preventDefault?.(); event.stopPropagation?.();
      pointerDrag.x = event.clientX; pointerDrag.y = event.clientY; targetAtPointer(true); finishDrag(true);
    });
    element.addEventListener?.('pointercancel', event => { if (pointerDrag?.pointerId === event.pointerId) finishDrag(false); });
    render(); host.appendChild(element);
    return { element, getAssignments: assignments, get valid() { return valid(order); }, move, showBatch, confirmBatch,
      destroy() { destroyed = true; finishDrag(false); animations.forEach(animation => animation.cancel()); animations.clear(); element.remove?.(); } };
  }

  return { mountPreselectionCards };
});

/* ---- 49-writeback.js ---- */
// sorcery-paratranz-review:module=49-writeback
// Pure reverse mapping from an edited complete/template expression to
// occurrence-identified ParaTranz translation drafts.  This module deliberately
// performs no DOM, network, or userscript-manager operations.
(function installWriteback(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.writeback = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createWriteback(root) {
  'use strict';

  const core = root.SorceryParaTranz?.core || require('./15-core.js');
  const { parseBraceExpr, serializeBraceExpr, matchingBrace, sourcePointer: rowPointer } = core;
  const ownerApi = root.SorceryParaTranz?.owner || require('./49-owner.js');
  const sentences = root.SorceryParaTranz?.sentences || require('./30-sentences.js');
  const { TOKEN_RE, TOKEN_ONE_RE, tokenList, hasCjkOutsideTokens, safeSourceExpression, TEMPLATE_SUFFIX_RE,
    splitAlternatives, alternativeRanges, choiceBounds, parseRowContext, templateAddress, addressContains } = sentences;

  const text = value => value == null ? '' : String(value);
  const trim = value => text(value).trim();
  // `∅` is a context-only spelling for an empty alternative.  Keep it out of
  // the fixed prose and leaf identity.  Do not strip a localized token label
  // such as `⟦法术:01⟧`: CJK (and any other text) inside an occurrence marker
  // is identity metadata, not translated prose.
  const normalizeEmptyMarkers = value => {
    const source = text(value);
    let output = '';
    let end = 0;
    for (const match of source.matchAll(TOKEN_RE)) {
      output += source.slice(end, match.index).replace(/∅/g, '');
      output += match[0];
      end = match.index + match[0].length;
    }
    return output + source.slice(end).replace(/∅/g, '');
  };
  const rowValue = (row, names) => {
    if (!row || typeof row !== 'object') return '';
    for (const name of names) if (row[name] != null) return row[name];
    return '';
  };
  const rowKey = row => core.rowIdentity(row).key;
  // Template rows own the fixed skeleton. They are never leaf targets: a
  // natural-language edit may update the root skeleton, while dynamic values
  // must be written only to occurrence-level leaf rows.
  const isTemplateRow = row => TEMPLATE_SUFFIX_RE.test(rowKey(row));
  const rowFile = row => trim(rowValue(row, ['fileId', 'file_id', '__fileId', 'relative_path', 'relativePath', 'file', 'path', '__file']));
  const sameLogicalFile = ownerApi.sameLogicalFile;
  const rowIndex = row => core.rowIdentity(row).index;
  const rowId = row => core.rowIdentity(row).id;
  const rowOriginal = row => trim(core.rowIdentity(row).original);
  const rowIdentity = row => core.rowIdentityKey(row, 'writeback');
  const sameRow = (left, right) => {
    if (!left || !right) return false;
    if (left === right) return true;
    if (!sameLogicalFile(left, right)) return false;
    const a = core.rowIdentity(left);
    const b = core.rowIdentity(right);
    // A shard-local index can repeat in another physical file.
    if (a.physical && b.physical && a.physical.toLowerCase() !== b.physical.toLowerCase()
        && !(a.id && a.id === b.id)) return false;
    return core.sameRow(left, right, { writeback: true });
  };

  function diagnostics(code, message, extra = {}) {
    return { code, message, ...extra };
  }

  // A mapper can recurse through a child owner and then add direct leaves from
  // the same slot. Never repair an overlap by keeping the first update: that
  // silently drops a later occurrence and is exactly how a middle leaf used to
  // disappear while the following leaf was still submitted. Keep the mapper's
  // sentence/owner traversal order; physical row order is only an identity
  // component, not a writeback ordering rule.
  function finalizeUpdates(updates) {
    const output = [];
    const seen = new Set();
    for (const update of Array.isArray(updates) ? updates : []) {
      const identity = trim(update?.identity || rowIdentity(update?.row));
      if (!identity) {
        return { ok: false, updates: [], diagnostics: [diagnostics(
          'ambiguous', 'writeback update has no exact row occurrence identity',
        )] };
      }
      if (seen.has(identity)) {
        return { ok: false, updates: [], diagnostics: [diagnostics(
          'ambiguous', 'one exact row occurrence was mapped more than once', { identity },
        )] };
      }
      seen.add(identity);
      // makeUpdate already computes this value. Reattaching it here also
      // protects callers that provide a row-shaped update from losing identity
      // metadata before it reaches the serial submitter.
      output.push(update.identity === identity ? update : { ...update, identity });
    }
    return { ok: true, updates: output, diagnostics: [] };
  }

  function resultOk(updates, diagnosticsList = []) {
    if (diagnosticsList.length) return { ok: false, updates: [], diagnostics: diagnosticsList };
    const finalized = finalizeUpdates(updates);
    return { ok: finalized.ok, updates: finalized.updates, diagnostics: finalized.diagnostics };
  }

  function resultWithAssignmentChoices(updates, choices, diagnosticsList = []) {
    const result = resultOk(updates, diagnosticsList);
    result.assignmentChoices = Array.isArray(choices) ? choices : [];
    return result;
  }

  function tokenIdentityError(expected, actual) {
    // Occurrence-local refs can legitimately repeat a token spelling, so
    // conservation compares multiplicities rather than set membership.
    const counts = values => values.reduce((map, token) => {
      map.set(token, (map.get(token) || 0) + 1); return map;
    }, new Map());
    const expectedCounts = counts(expected);
    const actualCounts = counts(actual);
    const missing = [];
    const unknown = [];
    expectedCounts.forEach((count, token) => {
      const seen = actualCounts.get(token) || 0;
      for (let index = seen; index < count; index += 1) missing.push(token);
    });
    actualCounts.forEach((count, token) => {
      const wanted = expectedCounts.get(token) || 0;
      for (let index = wanted; index < count; index += 1) unknown.push(token);
    });
    return missing.length || unknown.length
      ? diagnostics('irreversible', 'template slot identities are missing, duplicated, or unknown', { missing, unknown })
      : null;
  }

  // Scan balanced {...} groups.  Sorcery expressions can contain nested
  // choices (for example {{spins|turns} his sword|...}), so a regular
  // non-greedy regexp is insufficient here.
  function braceGroups(value) {
    const source = text(value);
    const groups = [];
    const stack = [];
    const errors = [];
    let start = -1;
    for (let index = 0; index < source.length; index += 1) {
      if (source[index] === '{') {
        if (!stack.length) start = index;
        stack.push(index);
      } else if (source[index] === '}') {
        if (!stack.length) errors.push({ start: index, end: index + 1, message: '多余 }' });
        else {
          stack.pop();
          if (!stack.length) {
            groups.push({ start, end: index + 1, value: source.slice(start, index + 1) });
            start = -1;
          }
        }
      }
    }
    stack.forEach(index => errors.push({ start: index, end: index + 1, message: '缺少 }' }));
    return { groups, unbalanced: errors.length > 0, errors: errors.sort((a, b) => a.start - b.start) };
  }

  function assignmentFailure(groups, slots, assignment, extra, offset = 0, nested = false) {
    const choices = assignment.assignmentChoices || assignment.candidates || [];
    const locations = choices.filter(choice => choice.candidates?.length > 1).map(choice => {
      const group = groups[choice.groupIndex];
      const sources = choice.candidates.map(candidate => slots[candidate.slotIndex]?.expression || candidate.sourceText);
      return { start: offset + group.start, end: offset + group.end,
        message: `对应：${sources.join(' / ')}`,
        source: sources.join(' / ') };
    });
    return diagnostics(assignment.ambiguous ? 'ambiguous' : 'irreversible',
      assignment.ambiguous ? `${nested ? 'nested ' : ''}choice groups have multiple valid slot assignments`
        : `${nested ? 'nested ' : ''}choice groups do not match ${nested ? 'child' : 'slot'} structure`, {
        assignmentCandidates: assignment.candidates, assignmentChoices: choices,
        slotCandidates: assignment.slotCandidates || [], ...extra,
        ...(assignment.ambiguous ? { summary: `请确认 ${locations.length} 个槽位的对应关系`, locations } : {}),
      });
  }

  // A value-only AST shape.  Literal text is deliberately erased so changed
  // Chinese fixed text does not make an otherwise reversible slot ambiguous;
  // nesting, option count, emptiness, and option ordering remain
  // identity-bearing; legacy delimiter spelling is presentation metadata.
  function structuralShape(value) {
    const source = trim(value);
    // Whitespace in an admitted physical member is still literal payload.
    if (!source) return text(value) ? 'text' : 'empty';
    if (source === '∅') return 'empty';
    if (/^\{BuildingBlock:[^{}]+\}$/i.test(source)) return 'text';
    if (source[0] === '{') {
      const end = matchingBrace(source, 0);
      if (end === source.length - 1) {
        // Legacy double delimiters carry preview styling only. Their
        // option count, order, emptiness and nested topology are identical
        // to a normal choice and remain reversible in either spelling.
        return `choice(${splitAlternatives(source).map(structuralShape).join('|')})`;
      }
    }
    // Fixed prose is deliberately not part of the identity shape.  A
    // translated complete sentence may add, remove, or move punctuation and
    // connective words around a choice without changing which slot owns the
    // group.  Keep only nested choice/branch topology; retaining a `text`
    // marker for every prose run made otherwise valid Chinese templates fail
    // assignment as soon as one run was edited.
    const parts = [];
    const scan = braceGroups(source);
    for (const group of scan.groups) {
      if (!/^\{BuildingBlock:[^{}]+\}$/i.test(trim(group.value))) parts.push(structuralShape(group.value));
    }
    // A single choice with source fixed prose has the same topology after
    // that prose is absorbed into an existing Chinese leaf translation.
    return parts.length === 1 ? parts[0] : parts.length ? `sequence(${parts.sort().join(',')})` : 'text';
  }

  // A translated owner branch may retain an extra wrapper choice around a
  // child body, or combine a direct leaf with a nested child alternative.
  // Match the owner's dynamic topology anywhere in that branch while keeping
  // branch order and ownership intact. This is structural evidence only; row
  // identity is still resolved by the child mapper below.
  function structuralShapeContains(value, expectedShape) {
    if (structuralShape(value) === expectedShape) return true;
    // A plain fixed leaf is not evidence for an owner inside a larger
    // dynamic branch: every nested choice contains prose-shaped leaves.
    // Descending through a sibling sequence is also unsafe because an
    // unrelated slot can have the same arity. Only a single wrapper choice
    // may expose a child-owned subtree.
    if (expectedShape === 'text' || expectedShape === 'empty'
      || structuralShape(value).startsWith('sequence(')) return false;
    for (const group of braceGroups(value).groups) {
      if (structuralShape(group.value) === expectedShape) return true;
      for (const branch of alternativeRanges(group.value)) {
        if (structuralShapeContains(branch.value, expectedShape)) return true;
      }
    }
    return false;
  }

  function structuralOwnerValue(value, expectedSource) {
    const expected = structuralShape(expectedSource);
    if (structuralShape(value) === expected) return value;
    for (const group of braceGroups(value).groups) {
      for (const branch of alternativeRanges(group.value)) {
        if (structuralShape(branch.value) === expected) return branch.value;
        const nested = structuralOwnerValue(branch.value, expectedSource);
        if (nested != null) return nested;
      }
    }
    return null;
  }

  // Diagnostics compare only dynamic choices. Prose can change freely, and
  // direct slots can move; alternatives and their owning branch stay intact.
  // Compare every sibling, rather than reporting only the first failed mapper.
  function structureLocations(expectedGroups, input) {
    const locations = [];
    const add = (actual, message, source = '') => locations.push({
      start: actual.start, end: Math.max(actual.start + 1, actual.end), message, source,
    });
    const groupAt = (group, offset) => ({ ...group, start: offset + group.start, end: offset + group.end });
    const compareSequence = (sources, actuals, owner) => {
      const pendingSources = sources.slice();
      const pendingActuals = actuals.slice();
      // Remove all exact shapes first. This admits translated slot reordering
      // without guessing identities from ordinal or from translated prose.
      for (let index = pendingActuals.length - 1; index >= 0; index -= 1) {
        const match = pendingSources.findIndex(source => structuralShape(source.value) === structuralShape(pendingActuals[index].value));
        if (match >= 0) { pendingSources.splice(match, 1); pendingActuals.splice(index, 1); }
      }
      // Choose a closer topology only when both sides have a unique match.
      // This is explanatory pairing, never a writeback identity assignment.
      const inventory = value => {
        const counts = new Map();
        const visit = expression => braceGroups(expression).groups.forEach(group => {
          const branches = alternativeRanges(group.value);
          const key = `arity:${branches.length}`;
          counts.set(key, (counts.get(key) || 0) + 1);
          branches.forEach(branch => visit(branch.value));
        });
        visit(value);
        return counts;
      };
      const distance = (source, actual) => {
        const left = inventory(source.value), right = inventory(actual.value);
        return [...new Set([...left.keys(), ...right.keys()])].reduce((sum, key) =>
          sum + Math.abs((left.get(key) || 0) - (right.get(key) || 0)), 0);
      };
      let progressed = true;
      while (progressed && pendingSources.length && pendingActuals.length) {
        progressed = false;
        for (let index = 0; index < pendingActuals.length; index += 1) {
          const actual = pendingActuals[index];
          const scores = pendingSources.map(source => distance(source, actual));
          const best = Math.min(...scores);
          const matches = scores.flatMap((score, sourceIndex) => score === best ? [sourceIndex] : []);
          if (matches.length !== 1) continue;
          const sourceIndex = matches[0], source = pendingSources[sourceIndex];
          const reverseScores = pendingActuals.map(candidate => distance(source, candidate));
          if (reverseScores.filter(score => score === Math.min(...reverseScores)).length !== 1
              || reverseScores[index] !== Math.min(...reverseScores)) continue;
          compareChoice(source, actual);
          pendingSources.splice(sourceIndex, 1); pendingActuals.splice(index, 1);
          progressed = true; break;
        }
      }
      if (pendingActuals.length && pendingSources.length) {
        const counts = [...new Set(pendingSources.map(source => splitAlternatives(source.value).length))];
        pendingActuals.forEach(actual => add(actual,
          `槽位不匹配：译文 ${splitAlternatives(actual.value).length} 个选项；原文候选 ${counts.join(' / ')}`,
          pendingSources.map(source => source.value).join(' / ')));
        if (pendingActuals.length === pendingSources.length) return;
      } else pendingActuals.forEach(actual => add(actual, '多余槽位'));
      if (pendingSources.length > pendingActuals.length) {
        const count = pendingSources.length - pendingActuals.length;
        add(owner, `缺少槽位 × ${count}`,
          pendingSources.map(source => source.value).join(' / '));
      }
    };
    const compareChoice = (source, actual) => {
      const sources = alternativeRanges(source.value);
      const actuals = alternativeRanges(actual.value);
      if (sources.length !== actuals.length) {
        add(actual, `选项：原文 ${sources.length}，译文 ${actuals.length}`, source.value);
        return;
      }
      for (let index = 0; index < sources.length; index += 1) {
        const expected = sources[index];
        const branch = actuals[index];
        const range = { start: actual.start + branch.start, end: actual.start + branch.end };
        if (!trim(expected.value) !== !trim(branch.value)) {
          add(range, !trim(expected.value) ? `选项 ${index + 1}：应为空`
            : `选项 ${index + 1}：不能留空`, expected.value);
          Object.assign(locations[locations.length - 1], {
            sourceOptionCount: sources.length, targetOptionCount: actuals.length,
            sourceEmptyCount: sources.filter(option => !trim(option.value)).length,
            targetEmptyCount: actuals.filter(option => !trim(option.value)).length,
            choiceRange: { start: actual.start, end: actual.end },
          });
          continue;
        }
        compareSequence(braceGroups(expected.value).groups,
          braceGroups(branch.value).groups.map(group => groupAt(group, range.start)), range);
      }
    };
    compareSequence(expectedGroups, braceGroups(input).groups, { start: 0, end: input.length });
    return locations.sort((a, b) => a.start - b.start || a.end - b.end);
  }

  function locateDiagnostics(result, sentence, input, originalInput) {
    if (result.ok || !result.diagnostics?.length) return result;
    const structural = result.diagnostics.find(item => item.code !== 'ambiguous'
      && /choice groups.*structure|unbalanced braces|retain one balanced choice/i.test(item.message));
    if (structural) {
      const slots = slotsOf(sentence).filter(slot => braceGroups(slot.expression || slot.targetExpression).groups.length);
      const locations = structureLocations(slots.map(slot => ({ value: slot.expression || slot.targetExpression })), input);
      if (locations.length) {
        structural.locations = locations;
        structural.summary = `结构错误 · ${locations.length} 处`;
      }
    }
    // ∅ is removed from the parser input, but UI offsets refer to the user's
    // untouched draft. Preserve UTF-16 offsets, including repeated fragments.
    const offsets = [];
    let normalizedIndex = 0;
    for (let index = 0; index < originalInput.length; index += 1) {
      if (originalInput[index] === input[normalizedIndex]) offsets[normalizedIndex++] = index;
    }
    offsets[input.length] = originalInput.length;
    result.diagnostics.forEach(item => {
      item.inputText = originalInput;
      if (item.locations) item.locations = item.locations.map(location => {
        const start = offsets[location.start] ?? originalInput.length;
        const end = offsets[Math.min(location.end, input.length)] ?? originalInput.length;
        return { ...location, start, end, text: originalInput.slice(start, end) };
      });
    });
    return result;
  }

  function normalizedText(value) {
    return trim(value).replace(/\s+/g, ' ').toLocaleLowerCase();
  }

  // Only source-proven layout outside an exact bound leaf belongs to the
  // renderer. Never trim arbitrary prose or tags from a row's translation.
  function leafLayout(value, row) {
    const source = trim(value);
    const original = trim(rowValue(row, ['original', 'source']));
    if (!original) return null;
    const start = source.indexOf(original);
    if (start < 0 || source.indexOf(original, start + original.length) >= 0) return null;
    const prefix = source.slice(0, start);
    const suffix = source.slice(start + original.length);
    const layout = /^(?:\s|<br\s*\/?>)*$/i;
    return layout.test(prefix) && layout.test(suffix) ? { prefix, suffix } : null;
  }

  function ownedLeafMapping(owner, slot, allRows, assignedRows, lookup = null) {
    if (!ownerApi || typeof ownerApi.assignLeafRows !== 'function') return null;
    const hasBoundRows = Array.isArray(slot?.rows) && slot.rows.length > 0;
    // The owner proof declares the whole source expression, including layout
    // outside a bound leaf. Stripping <br> here changes that declaration and
    // invalidates legacy ownership even for an exact canonical binding.
    const expression = slot.expression;
    const compactResult = result => {
      if (!result?.ok) return null;
      const expected = Array.isArray(result.expected) ? result.expected
        : splitAlternatives(expression).map(value => trim(value));
      const mapping = Array.isArray(result.mapping) ? result.mapping : [];
      const compact = mapping.filter((_row, index) => trim(expected[index]) && expected[index] !== '∅');
      const expectedCount = expected.filter(value => trim(value) && value !== '∅').length;
      const positions = expected.flatMap((value, index) => trim(value) && value !== '∅' ? [index] : []);
      const runtime = new Set(result.runtimeOccurrences || []);
      if (compact.length === expectedCount && compact.every((row, index) => row || runtime.has(positions[index]))) return compact;
      const validated = (result.validatedExplicitRows || []).filter(row => row && !isTemplateRow(row)
        && trim(rowValue(row, ['original', 'source'])) && rowIdentity(row));
      const validatedIds = new Set(validated.map(rowIdentity));
      if (validated.length === expectedCount && validatedIds.size === expectedCount) return validated;
      return expectedCount === 0 ? [] : null;
    };
    const ownerOptions = {
      childBodies: [], claimedRows: [...assignedRows.keys()],
    };
    // Bound rows already carry occurrence identity discovered by sentence
    // reconstruction. Resolve them through the shared identity index, then
    // require the owner helper to validate the canonical rows before returning
    // them.  A failed validation is deliberately represented by [] (truthy),
    // so callers cannot fall through to an unsafe raw full-file expansion.
    if (hasBoundRows && lookup?.resolveAll) {
      const bound = [];
      const identities = new Set();
      for (const reference of slot.rows) {
        const matches = lookup.resolveAll(reference);
        if (matches.length !== 1) return [];
        const row = matches[0];
        const identity = rowIdentity(row);
        if (!identity || identities.has(identity)) return [];
        identities.add(identity);
        bound.push(row);
      }
      const result = ownerApi.assignLeafRows(owner, { ...slot, rows: bound, expression }, allRows, {
        ...ownerOptions, resolvedExplicitRows: bound,
      });
      const mapped = compactResult(result);
      return mapped || [];
    }
    const result = ownerApi.assignLeafRows(owner, { ...slot, expression }, allRows, ownerOptions);
    const mapped = compactResult(result);
    if (mapped) return mapped;
    // Explicit rows must never be reinterpreted by resolveRows after the owner
    // proof failed; that path is only for legacy slots without a bound list.
    return hasBoundRows || slot.__explicitOwnerMetadata ? [] : null;
  }

  function leafDraftValue(slot, row, value) {
    const sources = leafVariants(slot.expression).filter(source => leafLayout(source, row));
    if (sources.length !== 1) return text(value);
    const { prefix, suffix } = leafLayout(sources[0], row);
    const edited = text(value);
    if (!edited.startsWith(prefix) || !edited.endsWith(suffix)
        || edited.length < prefix.length + suffix.length) return null;
    return edited.slice(prefix.length, suffix ? -suffix.length : undefined);
  }

  // Split only at layout owned by the source branch. Multiple possible
  // partitions (including adjacent rows without a delimiter) remain read-only.
  function splitLiteralBranch(branch, actual) {
    const segments = branch.segments;
    const gaps = segments.map((segment, index) => branch.source.slice(index ? segments[index - 1].end : 0, segment.start));
    gaps.push(branch.source.slice(segments.at(-1).end));
    const previous = segments.map(segment => findExistingTranslation(segment.row) || text(rowValue(segment.row, ['original', 'source'])));
    const render = values => values.map((value, index) => gaps[index] + value).join('') + gaps.at(-1);
    if (render(previous) === actual) return previous;
    if (!actual.startsWith(gaps[0]) || !actual.endsWith(gaps.at(-1))) return null;
    const end = actual.length - gaps.at(-1).length;
    const candidates = [];
    const visit = (index, cursor, values) => {
      if (candidates.length > 1) return;
      if (index === segments.length - 1) {
        const value = actual.slice(cursor, end);
        if (trim(value)) candidates.push([...values, value]);
        return;
      }
      const gap = gaps[index + 1];
      if (!gap) return;
      for (let position = actual.indexOf(gap, cursor); position >= 0 && position <= end; position = actual.indexOf(gap, position + 1)) {
        const value = actual.slice(cursor, position);
        if (trim(value)) visit(index + 1, position + gap.length, [...values, value]);
        if (candidates.length > 1) return;
      }
    };
    visit(0, gaps[0].length, []);
    return candidates.length === 1 ? candidates[0] : null;
  }

  function mapLiteralBranchSlot(owner, slot, allRows, actual, assignedRows, editedValues, options = {}, ownerPath = 'root') {
    const fail = () => resultOk([], [diagnostics('irreversible', 'multiliteral branch layout or exact occurrence mapping changed', { token: slot.token })]);
    let source; let target; let previousTarget;
    try {
      source = parseBraceExpr(slot.expression);
      target = parseBraceExpr(actual);
      previousTarget = parseBraceExpr(slot.targetExpression);
    } catch (_) { return fail(); }
    const branches = slot.binding.literalBranches;
    const lookup = options.__rowLookup || buildRowLookup(allRows);
    const owned = [];
    for (const reference of slot.rows || []) {
      const matches = lookup.resolveAll(reference);
      if (matches.length !== 1) return fail();
      const row = matches[0];
      const proof = ownerApi?.assignLeafRows(owner, { ...slot, expression: rowOriginal(row), rows: [row] }, allRows, {
        childBodies: [], claimedRows: [...assignedRows.keys()], resolvedExplicitRows: [row],
      });
      if (!proof?.ok) return fail();
      owned.push(row);
    }
    const updates = [];
    const claimed = new Set();
    let occurrence = 0;
    const editedLeaf = value => {
      const replacement = Array.isArray(editedValues) ? text(editedValues[occurrence]) : '';
      occurrence += 1;
      if (!trim(replacement)) return value;
      const scan = braceGroups(replacement);
      return scan.unbalanced || scan.groups.length || tokenList(replacement).length ? null : replacement;
    };
    const add = (member, value, unchanged = false) => {
      // Resolve only an already admitted occurrence, with no fallback to a
      // same-text or same-key row in the surrounding file universe.
      const matches = lookup.resolveAll(member);
      if (matches.length !== 1 || !slot.rows.some(row => sameRow(row, member)) || isTemplateRow(member)) return false;
      const row = matches[0];
      const pointer = item => item.__ptContext?.sourcePointer || contextOf(item).sourcePointer || '';
      if (rowFile(row) !== rowFile(member) || rowKey(row) !== rowKey(member)
          || text(rowValue(row, ['original', 'source'])) !== text(rowValue(member, ['original', 'source']))
          || pointer(row) !== pointer(member)) return false;
      const identity = rowIdentity(row);
      if (!identity || claimed.has(identity) || assignedRows.has(identity)) return false;
      claimed.add(identity);
      updates.push(makeUpdate(row, unchanged ? text(rowValue(row, ['translation', 'translated', 'target'])) : value));
      return true;
    };
    const samePath = (left, right) => left.length === right.length && left.every((part, index) => part === right[index]);
    let childFailure;
    const visit = (left, right, path = []) => {
      if (!right || left.type !== right.type) return false;
      const previous = path.reduce((node, part) => node?.[part], previousTarget);
      const children = (slot.childBodies || []).filter(child => {
        const childPath = slot.binding.childBodyPaths?.get(child);
        // Only an admitted complete child subtree has a flow path. AST array
        // windows with an empty path cannot be reverse-mapped as whole slots.
        return childPath?.length && samePath(childPath, path);
      });
      if (children.length) {
        if (children.length !== 1 || lookup.resolveAll(children[0]).length !== 1) return false;
        const child = children[0];
        if (serializeBraceExpr(parseBraceExpr(childExpandedSource(child))) !== serializeBraceExpr(left)) return false;
        const mapped = mapChildBody(child, serializeBraceExpr(right), allRows, assignedRows, 0,
          { ...options, __currentText: previous?.type === left.type ? serializeBraceExpr(previous) : undefined },
          ownerPath + '/child:' + slot.childBodies.indexOf(child));
        if (!mapped.ok) {
          childFailure = mapped;
          return false;
        }
        updates.push(...mapped.updates);
        return true;
      }
      const branch = branches.find(item => samePath(item.path, path));
      if (branch) {
        if ((left.type !== 'text' && (left.type !== 'sequence' || left.children.some(node => node.type !== 'text')
            || right.children.some(node => node.type !== 'text'))) || serializeBraceExpr(left) !== branch.source) return false;
        const edited = editedLeaf(serializeBraceExpr(right));
        const values = edited === null ? null : splitLiteralBranch(branch, edited);
        const displayed = previous?.type === left.type ? splitLiteralBranch(branch, serializeBraceExpr(previous)) : null;
        return !!values && branch.segments.every((segment, index) =>
          add(segment.row, values[index], displayed && values[index] === displayed[index]));
      }
      if (left.type === 'sequence' && left.children.every(node => node.type === 'text')
          && !branches.some(branch => branch.path.length > path.length
            && path.every((part, index) => branch.path[index] === part))) {
        if (right.children.some(node => node.type !== 'text')) return false;
        const original = serializeBraceExpr(left);
        const edited = serializeBraceExpr(right);
        if (!trim(original) || trim(original) === '∅') return !trim(edited) || trim(edited) === '∅';
        const matches = owned.filter(row => leafLayout(original, row));
        const row = matches.length === 1 ? matches[0] : null;
        const targetValue = editedLeaf(edited);
        if (!row) return false;
        const value = targetValue === null ? null : leafDraftValue(slot, row, targetValue);
        return value !== null && add(row, value);
      }
      const field = left.type === 'sequence' ? 'children' : 'options';
      if (!Array.isArray(left[field]) || left[field].length !== right[field]?.length) return false;
      return left[field].every((child, index) => visit(child, right[field][index], [...path, field, index]));
    };
    if (!visit(source, target)) return childFailure || fail();
    for (const identity of claimed) assignedRows.set(identity, slot.token);
    return resultOk(updates);
  }

  function leafVariants(value) {
    const source = trim(value);
    if (!source) return [];
    const scan = braceGroups(source);
    if (!scan.groups.length) return [source];
    const variants = [];
    const add = item => {
      const candidate = trim(item);
      if (candidate && !variants.includes(candidate)) variants.push(candidate);
    };
    for (const group of scan.groups) {
      for (const alternative of splitAlternatives(group.value)) {
        const nested = leafVariants(alternative);
        nested.forEach(add);
      }
    }
    // Preserve plain text around nested choices, e.g. `raises the sword ...`.
    if (scan.groups.length === 1) {
      const outside = `${source.slice(0, scan.groups[0].start)}${source.slice(scan.groups[0].end)}`;
      if (trim(outside)) add(outside);
    }
    return variants;
  }

  // The owner helper resolves one-level choices by their direct alternatives.
  // A slot can also contain choices inside its alternatives (for example an
  // outer six-way line whose branches each contain another choice). In that
  // shape the direct owner contract does not describe the flattened leaf
  // occurrences, so using it produces a sparse mapping and rejects a valid
  // complete sentence. Keep nested slots on the occurrence resolver, which
  // preserves their full source order and explicit row identities.
  function hasNestedChoice(value) {
    return braceGroups(value).groups.some(group =>
      braceGroups(group.value.slice(1, -1)).groups.length > 0);
  }

  function choiceLeaves(value) {
    // Structure selects occurrences; draft leaf bytes remain untouched.
    const source = text(value);
    const groups = braceGroups(source).groups.filter(group => !/^\{BuildingBlock:[^{}]+\}$/i.test(trim(group.value)));
    if (!groups.length) return source ? [source] : [];
    const leaves = [];
    for (const group of groups) {
      const nested = { groups: braceGroups(group.value.slice(1, -1)).groups
        .filter(item => !/^\{BuildingBlock:[^{}]+\}$/i.test(trim(item.value))) };
      if (nested.groups.length) nested.groups.forEach(item => leaves.push(...choiceLeaves(item.value)));
      else splitAlternatives(group.value).forEach(item => {
        const leaf = text(item);
        // `∅` is the source-side spelling of an empty alternative.  It is a
        // structural marker, not a translatable occurrence.
        if (leaf && trim(leaf) !== '∅') leaves.push(leaf);
      });
    }
    return leaves;
  }

  function contextOf(sentence) {
    const row = sentence?.row || sentence;
    const currentSource = trim(rowValue(row, ['original', 'source']))
      || trim(sentence?.source || sentence?.fullSentence);
    const raw = rowValue(row, ['context', 'rowContext']);
    const rawOverride = !raw && sentence !== row && typeof sentence?.context === 'string' && sentence.context;
    const structured = (sentence?.context && typeof sentence.context === 'object' && sentence.context)
      || (raw && typeof raw === 'object' && raw)
      || (!raw && !rawOverride && row?.__ptContext);
    const context = structured || parseRowContext(rawOverride ? { ...row, context: rawOverride } : row);
    const normalizeSlot = slot => {
      if (!slot || typeof slot !== 'object') return slot;
      const token = trim(rowValue(slot, ['token', 'slotToken', 'slot_token']));
      const hasExplicitSource = Object.prototype.hasOwnProperty.call(slot, 'sourceExpression')
        || Object.prototype.hasOwnProperty.call(slot, 'source_expression');
      const candidates = ['sourceExpression', 'source_expression', 'expression', 'source']
        .map(name => slot[name])
        .filter(value => value !== null && value !== undefined && trim(value) !== '')
        .map(normalizeEmptyMarkers)
        .filter(value => trim(value) !== '');
      const safe = candidates.find(value => !hasCjkOutsideTokens(value)) || '';
      // A few legacy UI projections expose only the translated fixed value in
      // `expression`, alongside an identical `targetExpression`.  It is not a
      // source expression to reverse-map, so keep it as target-only metadata;
      // an explicit sourceExpression remains fail-closed even in that shape.
      const targetOnly = !hasExplicitSource && Object.prototype.hasOwnProperty.call(slot, 'targetExpression')
        && candidates.length === 1 && trim(slot.expression) === trim(slot.targetExpression)
        && hasCjkOutsideTokens(candidates[0]);
      const unsafe = candidates.length > 0 && !safe && !targetOnly;
      // `targetExpression` is already the translated side and may (and often
      // should) contain Chinese.  Only source-side expression fields are
      // sanitized here.
      return {
        ...slot,
        ...(token ? { token } : {}),
        expression: safe,
        ...(['sourceExpression', 'source_expression', 'expression', 'source'].some(name => trim(slot[name]) === '∅')
          ? { __emptySource: true } : {}),
        ...(Object.prototype.hasOwnProperty.call(slot, 'sourceExpression')
          || Object.prototype.hasOwnProperty.call(slot, 'source_expression')
          ? { sourceExpression: safe } : {}),
        ...(unsafe ? { __unsafeSourceExpression: true } : {}),
      };
    };
    // The shared parser leaves rejected source-side text in targetSlots for
    // display. It must never authorize a complete-sentence writeback.
    const slots = (context.slots || []).map(slot => !structured && slot.expression === ''
      ? { ...slot, __emptySource: true } : normalizeSlot(slot));
    const unsafeSlotTokens = [...(context.unsafeSlotTokens || []),
      ...(structured ? [] : (context.targetSlots || []).map(slot => slot.token)),
      ...slots.filter(slot => slot?.__unsafeSourceExpression).map(slot => slot.token)].filter(Boolean);
    return {
      ...context,
      slots,
      sourceExpression: safeSourceExpression(normalizeEmptyMarkers(context.sourceExpression), currentSource),
      fullSentence: safeSourceExpression(normalizeEmptyMarkers(context.fullSentence), currentSource),
      ...(unsafeSlotTokens.length ? { unsafeSlotTokens: [...new Set(unsafeSlotTokens)] } : {}),
    };
  }

  // A sentence reconstructed from a file-wide index contains cloned row
  // objects. Resolving each clone with universe.find(sameRow) is quadratic in
  // large files when every slot repeats it. Keep duplicate buckets in source
  // order, then retain sameRow as the final authority for route/occurrence
  // identity and ambiguity semantics.
  function buildRowLookup(rows) {
    const universe = Array.isArray(rows) ? rows : [];
    const byId = new Map();
    const byKey = new Map();
    const byKeyIndex = new Map();
    const add = (map, key, row) => {
      if (!key) return;
      const bucket = map.get(key);
      if (bucket) bucket.push(row);
      else map.set(key, [row]);
    };
    for (const row of universe) {
      add(byId, rowId(row), row);
      const key = rowKey(row);
      add(byKey, key, row);
      const index = rowIndex(row);
      if (key && index !== null) add(byKeyIndex, `${key}\u0000${index}`, row);
    }
    const candidatesFor = row => {
      const id = rowId(row);
      if (id) return byId.get(id) || [];
      const key = rowKey(row);
      const index = rowIndex(row);
      return key && index !== null ? byKeyIndex.get(`${key}\u0000${index}`) || []
        : key ? byKey.get(key) || [] : [];
    };
    const resolveAll = row => {
      if (!row || typeof row !== 'object') return [];
      return candidatesFor(row).filter(candidate => sameRow(candidate, row));
    };
    return {
      universe,
      resolveAll,
      resolveReference(reference) {
        const needle = trim(reference);
        return [...new Set([...(byKey.get(needle) || []), ...(byId.get(needle) || [])])];
      },
      resolveMetadata(reference) {
        const key = rowKey(reference);
        if (!key) return [];
        return (byKey.get(key) || []).filter(row => {
          if (!sameLogicalFile(row, reference) || rowOriginal(row) !== rowOriginal(reference)) return false;
          if (rowId(reference) && rowId(row) !== rowId(reference)) return false;
          if (rowIndex(reference) !== null && rowIndex(row) !== rowIndex(reference)) return false;
          const pointer = rowPointer(reference), actual = rowPointer(row);
          return !pointer || !actual || pointer === actual
            || (isTemplateRow(row) && pointer.startsWith(`${actual}/`));
        });
      },
      resolve(row) {
        const matches = resolveAll(row);
        return matches.length ? matches[0] : null;
      },
    };
  }

  function sentenceRows(sentence, rows, lookup = null) {
    const members = Array.isArray(sentence?.rows) ? sentence.rows : [];
    const universe = Array.isArray(rows) ? rows : [];
    if (!members.length) return universe;
    const resolver = lookup || buildRowLookup(universe);
    return members.map(member => resolver.resolve(member) || member);
  }

  function templateRowFor(sentence, rows, lookup = null) {
    const resolver = lookup || buildRowLookup(rows);
    const universe = sentenceRows(sentence, rows, resolver);
    // A selected leaf can refer to a root, but only the root owns the skeleton.
    const sourceHint = trim(contextOf(sentence).sourceExpression || sentence?.source
      || sentence?.fullSentence || '');
    const canOwnSkeleton = candidate => {
      if (isTemplateRow(candidate)) return true;
      const original = trim(rowValue(candidate, ['original', 'source']));
      if (!original || (sourceHint && original !== sourceHint)) return false;
      const tokens = tokenList(original);
      if (!tokens.length) return false;
      return tokens.length > 1 || original.replace(tokens[0], '').trim() !== '';
    };
    const explicitReferences = [sentence?.row, sentence?.templateRow, sentence?.rootRow,
      sentence?.ownerRow, sentence?.root, sentence?.templateOwner].filter(Boolean);
    // A UI click may carry the selected leaf as `sentence.row`.  Keep that
    // occurrence out of the explicit owner set; a marked/structured root in
    // the same sentence must still be considered below.
    const scopeRows = explicitReferences.filter(reference => typeof reference === 'object').concat(universe);
    const scopes = scopeRows.filter(row => rowFile(row) || core.rowIdentity(row).route);
    const explicit = [];
    for (const reference of explicitReferences) {
      if (typeof reference === 'object') {
        const candidate = resolver.resolve(reference) || reference;
        if (canOwnSkeleton(candidate)) explicit.push(candidate);
        continue;
      }
      // Explicit owner keys refer to the loaded file, not just the leaves
      // visible in the current sentence. Retain route and cardinality checks:
      // equal keys in another file or another occurrence cannot become owners.
      const candidates = resolver.resolveReference(reference).filter(candidate => canOwnSkeleton(candidate)
        && (!scopes.length || scopes.some(scope => sameLogicalFile(candidate, scope))));
      if (candidates.length !== 1) return null;
      explicit.push(candidates[0]);
    }
    const distinctExplicit = explicit.filter((row, index) => explicit.findIndex(item => sameRow(item, row)) === index);
    if (distinctExplicit.length > 1) return null;
    if (distinctExplicit.length === 1) {
      const candidate = distinctExplicit[0];
      return canOwnSkeleton(candidate) ? candidate : null;
    }
    const marked = universe.filter(row => isTemplateRow(row));
    if (marked.length > 1) return null;
    if (marked.length === 1) return marked[0];

    // An unmarked root needs an explicit row reference and the exact source skeleton.
    const selected = sentence?.row;
    if (!selected) return null;
    const selectedRow = (lookup || buildRowLookup(universe)).resolve(selected) || selected;
    const context = contextOf(sentence);
    const source = trim(context.sourceExpression || sentence?.source || sentence?.fullSentence
      || rowValue(selectedRow, ['original', 'source']));
    const original = trim(rowValue(selectedRow, ['original', 'source']));
    if (!source || !original || original !== source || !canOwnSkeleton(selectedRow)) return null;
    return selectedRow;
  }

  function firstValue(item, names) {
    if (!item || typeof item !== 'object') return '';
    for (const name of names) {
      if (item[name] !== undefined && item[name] !== null && trim(item[name])) return trim(item[name]);
    }
    return '';
  }

  function ownerPathOf(item, fallback = 'root') {
    const explicit = firstValue(item, ['ownerPath', 'owner_path', 'ownerScope', 'owner_scope', 'pathHint']);
    return explicit || fallback;
  }

  function humanSlotLabel(token, index = 0) {
    let value = trim(token).replace(/^⟦|⟧$/g, '').replace(/:\d+$/, '');
    value = value.replace(/([a-z\d])([A-Z])/g, '$1 $2')
      .replace(/([A-Z]+)([A-Z][a-z])/g, '$1 $2')
      .replace(/[_.:\/-]+/g, ' ')
      .replace(/\s+/g, ' ')
      .trim();
    return value || `槽位 ${index + 1}`;
  }

  function displayText(value) {
    const leaves = choiceLeaves(value);
    if (!leaves.length) return '空分支';
    return leaves.join(' / ');
  }

  function slotRefOf(slot, index = 0, parentPath = 'root') {
    const explicit = firstValue(slot, ['slotRef', 'slot_ref', 'ref', 'ownerRef', 'owner_ref']);
    if (explicit) return explicit;
    return `slot:${ownerPathOf(slot, parentPath)}:${index}`;
  }

  function uniqueSlotRefs(slots, parentPath = 'root') {
    const seen = new Map();
    return slots.map((slot, index) => {
      const base = slotRefOf(slot, index, parentPath);
      const count = seen.get(base) || 0;
      seen.set(base, count + 1);
      return count ? `${base}:${count}` : base;
    });
  }

  function assignmentChoiceForGroup(group, groupIndex, slots, slotIndices, input, parentPath = 'root') {
    const raw = group?.value || '';
    const refs = uniqueSlotRefs(slots, parentPath);
    const candidates = (Array.isArray(slotIndices) ? slotIndices : []).map(slotIndex => {
      const slot = slots[slotIndex];
      const slotRef = refs[slotIndex] || slotRefOf(slot, slotIndex, parentPath);
      const ownerPath = ownerPathOf(slot, `${parentPath}/slot:${slotIndex}`);
      // Keep identity-bearing data together.  The UI may display only the
      // labels, but writeback and diagnostics must retain the distinction
      // between a slot occurrence, its choice group, and the leaf rows owned
      // by that slot.  In particular, a nested branch is one parent group;
      // its child leaves belong to nestedOwner and must not be flattened into
      // the parent's occurrence list.
      const expression = slot?.expression || slot?.targetExpression || raw;
      const expected = splitAlternatives(expression);
      const leafOccurrences = expected.map((value, occurrence) => ({
        occurrence,
        value: trim(value),
        empty: trim(value) === '' || trim(value) === '∅',
        nested: braceGroups(value).groups.length > 0,
      }));
      return {
        token: slot?.token || '',
        slotIndex,
        slotRef,
        candidateRef: `candidate:${groupIndex}:${slotIndex}`,
        displayText: displayText(slot?.targetExpression || slot?.expression || raw),
        sourceText: displayText(slot?.expression || ''),
        leafCount: leafOccurrences.length,
        parentPath,
        slotLabel: humanSlotLabel(slot?.token, slotIndex),
        ownerPath,
        slotIdentity: {
          slotRef,
          token: slot?.token || '',
          sourceIndex: slot?.sourceIndex ?? slotIndex,
          ownerPath,
        },
        choiceGroupIdentity: `group:${parentPath}:${groupIndex}`,
        leafOccurrences,
        nestedOwner: slot?.childBodies?.length ? {
          ownerPath: `${ownerPath}/nested`,
          childCount: slot.childBodies.length,
          children: slot.childBodies.map((child, childIndex) => ({
            childIndex,
            identity: rowIdentity(child),
            key: rowKey(child),
            sourceText: displayText(child.original || child.source || ''),
            targetText: displayText(child.translation || child.translated || ''),
          })),
        } : null,
      };
    });
    return {
      groupIndex, parentPath,
      raw,
      displayText: displayText(raw),
      ownerPath: `${parentPath}/group:${groupIndex}`,
      choiceGroupIdentity: `group:${parentPath}:${groupIndex}`,
      candidates,
    };
  }

  // Slot-centric projection used by callers that need an independent
  // candidate set for every template slot.  The historical group-centric
  // `assignmentChoices` shape remains for UI compatibility; this projection
  // prevents consumers from inferring slot identity from group count/order.
  function slotCandidateSets(groups, slots, choiceMatrix, parentPath = 'root') {
    return (Array.isArray(slots) ? slots : []).map((slot, slotIndex) => {
      const candidates = [];
      (Array.isArray(choiceMatrix) ? choiceMatrix : []).forEach((choice, groupIndex) => {
        if (!choice?.candidates?.some(candidate => candidate.slotIndex === slotIndex)) return;
        const candidate = choice.candidates.find(item => item.slotIndex === slotIndex);
        candidates.push({
          groupIndex,
          choiceGroupIdentity: choice.choiceGroupIdentity || `group:${parentPath}:${groupIndex}`,
          candidateRef: candidate.candidateRef,
          slotRef: candidate.slotRef,
          token: candidate.token,
          leafOccurrences: candidate.leafOccurrences || [],
          nestedOwner: candidate.nestedOwner || null,
        });
      });
      return {
        slotIndex,
        token: slot?.token || '',
        slotRef: slotRefOf(slot, slotIndex, parentPath),
        ownerPath: ownerPathOf(slot, `${parentPath}/slot:${slotIndex}`),
        candidates,
      };
    });
  }

  function slotsOf(sentence, parentPath = 'root') {
    const context = contextOf(sentence);
    // API sentence models may carry the authoritative slot list on
    // `slotBindings` while the compact context projection omits nested
    // slots (notably the fourth, double-brace slot).  Starting from context
    // alone silently drops that slot and lets its leaves be merged into the
    // preceding slot.  Union both representations by token/sourceIndex.
    const contextSlots = Array.isArray(context.slots) ? context.slots : [];
    const bindings = Array.isArray(sentence?.slotBindings) ? sentence.slotBindings : [];
    const base = contextSlots.slice();
    // A native row selection can point at a leaf, so that leaf has no context
    // text even though the sentence member set still contains its canonical
    // root. For tokenized template edits the root's explicit tokens are enough
    // to validate identity; do not infer any leaf text or ownership here.
    if (!base.length && !bindings.length && Array.isArray(sentence?.rows)) {
      const roots = sentence.rows.filter(row => isTemplateRow(row));
      const root = roots.length === 1 ? roots[0] : null;
      tokenList(rowValue(root, ['original', 'source'])).forEach(token => base.push({ token, expression: '' }));
    }
    for (const binding of bindings) {
      if (!binding || typeof binding !== 'object' || !trim(binding.token)) continue;
      const sourceIndex = Number(binding.sourceIndex);
      const already = base.some((slot, index) => trim(slot?.token) === trim(binding.token)
        && (!Number.isFinite(sourceIndex) || index === sourceIndex));
      if (already) continue;
      const insertAt = Number.isFinite(sourceIndex) && sourceIndex >= 0
        ? Math.min(sourceIndex, base.length) : base.length;
      const rawExpression = normalizeEmptyMarkers(binding.sourceExpression || binding.expression || '');
      const targetOnly = !binding.sourceExpression && !binding.source_expression
        && Object.prototype.hasOwnProperty.call(binding, 'targetExpression')
        && trim(binding.expression) === trim(binding.targetExpression)
        && rawExpression && hasCjkOutsideTokens(rawExpression);
      const expression = rawExpression && !hasCjkOutsideTokens(rawExpression) ? rawExpression : '';
      base.splice(insertAt, 0, {
        token: binding.token,
        expression,
        ...(rawExpression && !expression && !targetOnly ? { __unsafeSourceExpression: true } : {}),
      });
    }
    return base.map((slot, sourceIndex) => {
      const binding = bindings.find(item => item?.token === slot.token && (item.sourceIndex == null || item.sourceIndex === sourceIndex));
      const targetExpression = trim(binding?.targetExpression || slot.targetExpression || '');
      const rows = Array.isArray(binding?.rows) ? binding.rows.slice() : [];
      const childBodies = immediateChildBodies(Array.isArray(binding?.childBodies) ? binding.childBodies : []);
      const ownerPath = ownerPathOf(binding, ownerPathOf(slot, `${parentPath}/slot:${sourceIndex}`));
      const slotRef = slotRefOf(binding, sourceIndex, ownerPath) || slotRefOf(slot, sourceIndex, ownerPath);
      return {
        ...slot, sourceIndex, binding, targetExpression, rows, childBodies,
        ownerPath, slotRef, slotLabel: humanSlotLabel(slot.token, sourceIndex),
      };
    });
  }

  function targetOrder(sentence, templateRow, slots) {
    const template = trim(sentence?.templateTranslation || sentence?.slotTemplate
      || rowValue(templateRow, ['translation', 'translated']));
    const order = tokenList(template);
    const byToken = new Map();
    slots.forEach((slot, index) => {
      const token = trim(slot?.token);
      if (!token) return;
      const values = byToken.get(token) || [];
      values.push(slot);
      byToken.set(token, values);
    });
    const ordered = order.map(token => {
      const values = byToken.get(token) || [];
      return values.shift() || null;
    }).filter(Boolean);
    for (const slot of slots) if (!ordered.includes(slot)) ordered.push(slot);
    return ordered;
  }

  // Infer slot identity from the target alternatives when the complete input
  // does not carry explicit ⟦Token⟧ markers.  Position alone is unsafe once a
  // translated template has reordered slots, so only a unique assignment is
  // accepted; otherwise the caller receives an ambiguity diagnostic.
  function inferSlotOrder(groups, slots, sentence, allRows) {
    const expected = slots.map(slot => splitAlternatives(slot.targetExpression || slot.expression));
    const groupValues = groups.map(group => splitAlternatives(group.value));
    const compatible = (groupIndex, slotIndex) => {
      const actual = groupValues[groupIndex];
      const wanted = expected[slotIndex];
      if (actual.length !== wanted.length) return false;
      for (let index = 0; index < actual.length; index += 1) {
        if (!trim(wanted[index]) && trim(actual[index])) return false;
        if (trim(wanted[index]) && !trim(actual[index])) return false;
      }
      // A changed translation may have no textual overlap with the old one;
      // preserve only the structural emptiness pattern here.  If multiple
      // slots share that pattern the assignment remains ambiguous and fails
      // closed below.
      return true;
    };
    const candidates = groupValues.map((_, groupIndex) => slots
      .map((_, slotIndex) => slotIndex)
      .filter(slotIndex => compatible(groupIndex, slotIndex)));
    if (candidates.some(value => value.length === 0)) return { order: null, ambiguous: false };
    const assignments = [];
    const visit = (groupIndex, used, path) => {
      if (assignments.length > 2) return;
      if (groupIndex === candidates.length) {
        assignments.push(path.slice());
        return;
      }
      for (const slotIndex of candidates[groupIndex]) {
        if (used.has(slotIndex)) continue;
        used.add(slotIndex); path.push(slotIndex);
        visit(groupIndex + 1, used, path);
        path.pop(); used.delete(slotIndex);
      }
    };
    visit(0, new Set(), []);
    if (assignments.length !== 1) return { order: null, ambiguous: assignments.length > 1 };
    return { order: assignments[0].map(index => slots[index]), ambiguous: false };
  }

  function resolveRows(slot, allRows, sentence, lookup = null) {
    const universe = Array.isArray(allRows) ? allRows : [];
    const resolver = lookup || buildRowLookup(universe);
    const members = sentenceRows(sentence, universe, resolver);
    const bound = slot.rows.length
      ? slot.rows.map(member => resolver.resolve(member) || member)
      : [];
    const sourceAlternatives = leafVariants(slot.expression).map(trim).filter(Boolean);
    const token = trim(slot.token);
    const seeds = bound.length ? bound : members;
    const expanded = [];
    const visit = row => {
      if (!row || expanded.some(item => sameRow(item, row))) return;
      expanded.push(row);
      const original = trim(rowValue(row, ['original', 'source']));
      if (!tokenList(original).length) return;
      const key = rowKey(row);
      const prefix = key.replace(TEMPLATE_SUFFIX_RE, '');
      if (!prefix) return;
      universe.filter(candidate => candidate !== row && rowKey(candidate).startsWith(prefix + '.'))
        .forEach(candidate => visit(candidate));
    };
    seeds.forEach(visit);
    const candidates = expanded.filter(row => {
      const original = trim(rowValue(row, ['original', 'source']));
      if (!original || TOKEN_ONE_RE.test(original) || tokenList(original).length) return false;
      return !sourceAlternatives.length || sourceAlternatives.includes(original) || original === token
        || (bound.some(member => sameRow(member, row)) && sourceAlternatives.some(value => leafLayout(value, row)));
    });
    const unique = [];
    for (const row of candidates) if (!unique.some(item => sameRow(item, row))) unique.push(row);
    return unique.sort((left, right) => {
      const li = rowIndex(left); const ri = rowIndex(right);
      return (li === null ? Number.MAX_SAFE_INTEGER : li) - (ri === null ? Number.MAX_SAFE_INTEGER : ri);
    });
  }

  function makeUpdate(row, translation) {
    const value = text(translation);
    // A reverse-mapping draft is an ordinary translation edit.  Do not copy
    // the row's current review stage into it: the UI's compatibility path
    // uses nullish fallback to the row, so an explicit empty value is needed
    // to distinguish "leave stage unchanged" from "stage was not supplied".
    // The API adapter omits this empty marker from both single and batch
    // translation payloads.  Review transitions use reviewString explicitly
    // and never originate from this mapper.
    const stage = '';
    return {
      row,
      identity: rowIdentity(row),
      id: rowId(row) || undefined,
      key: rowKey(row) || undefined,
      fileId: rowFile(row) || undefined,
      rowIndex: rowIndex(row),
      translation: value,
      value,
      stage,
    };
  }

  function findExistingTranslation(row) {
    return trim(rowValue(row, ['translation', 'translated', 'target']));
  }

  function multisetScore(actual, expected) {
    const wanted = expected.map(normalizedText).filter(Boolean);
    const seen = new Set();
    let score = 0;
    for (const value of actual.map(normalizedText)) {
      const index = wanted.findIndex((candidate, position) => !seen.has(position) && candidate === value);
      if (index >= 0) { seen.add(index); score += 10; }
    }
    return score;
  }

  function anchorScore(input, group, template, token) {
    const at = template.indexOf(token);
    if (at < 0) return 0;
    const before = template.slice(0, at);
    const after = template.slice(at + token.length);
    const actualBefore = input.slice(0, group.start);
    const actualAfter = input.slice(group.end);
    let prefix = 0;
    for (let left = 1; left <= Math.min(before.length, actualBefore.length); left += 1) {
      if (normalizedText(before.slice(-left)) === normalizedText(actualBefore.slice(-left))) prefix = left;
    }
    let suffix = 0;
    for (let right = 1; right <= Math.min(after.length, actualAfter.length); right += 1) {
      if (normalizedText(after.slice(0, right)) === normalizedText(actualAfter.slice(0, right))) suffix = right;
    }
    return prefix + suffix;
  }

  // Solve the group-to-slot order as a weighted matching. Keeping two best
  // witnesses is enough for the confirmation contract and avoids factorial
  // traversal when many slots share the same shape.
  function maxScoredMatching(rows, targetCount, targetOf, scoreOf, blocked = new Set()) {
    const count = Array.isArray(rows) ? rows.length : 0;
    if (count !== targetCount) return null;
    if (!count) return { path: [], score: 0 };
    const weights = Array.from({ length: count }, () => Array(count).fill(null));
    let maximum = -Infinity;
    let minimum = Infinity;
    for (let rowIndex = 0; rowIndex < count; rowIndex += 1) {
      for (const entry of (rows[rowIndex] || [])) {
        const targetIndex = Number(targetOf(entry));
        if (!Number.isInteger(targetIndex) || targetIndex < 0 || targetIndex >= count
            || blocked.has(`${rowIndex}:${targetIndex}`)) continue;
        const score = Number(scoreOf(entry));
        if (!Number.isFinite(score)) continue;
        if (weights[rowIndex][targetIndex] === null
            || score > weights[rowIndex][targetIndex]) weights[rowIndex][targetIndex] = score;
        if (score > maximum) maximum = score;
        if (score < minimum) minimum = score;
      }
    }
    if (!Number.isFinite(maximum) || !Number.isFinite(minimum)) return null;
    const span = Math.max(1, maximum - minimum);
    const invalidWeight = minimum - (count + 1) * span - 1;
    const invalidCost = maximum - invalidWeight;
    const costs = weights.map(row => row.map(score => score === null ? invalidCost : maximum - score));
    const u = Array(count + 1).fill(0);
    const v = Array(count + 1).fill(0);
    const p = Array(count + 1).fill(0);
    const way = Array(count + 1).fill(0);
    for (let row = 1; row <= count; row += 1) {
      p[0] = row;
      let column0 = 0;
      const minv = Array(count + 1).fill(Infinity);
      const used = Array(count + 1).fill(false);
      do {
        used[column0] = true;
        const row0 = p[column0];
        let delta = Infinity;
        let column1 = 0;
        for (let column = 1; column <= count; column += 1) {
          if (used[column]) continue;
          const current = costs[row0 - 1][column - 1] - u[row0] - v[column];
          if (current < minv[column]) {
            minv[column] = current;
            way[column] = column0;
          }
          if (minv[column] < delta) {
            delta = minv[column];
            column1 = column;
          }
        }
        if (delta === Infinity) return null;
        for (let column = 0; column <= count; column += 1) {
          if (used[column]) {
            u[p[column]] += delta;
            v[column] -= delta;
          } else minv[column] -= delta;
        }
        column0 = column1;
      } while (p[column0] !== 0);
      do {
        const previous = way[column0];
        p[column0] = p[previous];
        column0 = previous;
      } while (column0 !== 0);
    }
    const path = Array(count).fill(-1);
    for (let column = 1; column <= count; column += 1) {
      const row = p[column];
      if (row > 0) path[row - 1] = column - 1;
    }
    if (path.some((targetIndex, rowIndex) => targetIndex < 0 || weights[rowIndex][targetIndex] === null)) return null;
    return { path, score: path.reduce((total, targetIndex, rowIndex) => total + weights[rowIndex][targetIndex], 0) };
  }

  function bestScoredAssignments(candidates, limit = 2) {
    const rows = (Array.isArray(candidates) ? candidates : [])
      .map(row => (Array.isArray(row) ? row : []).filter(Boolean));
    const count = rows.length;
    const best = maxScoredMatching(rows, count,
      candidate => candidate.slotIndex, candidate => candidate.score);
    if (!best) return { assignments: [], bestScore: -Infinity, truncated: false };
    const assignments = [best.path];
    for (let groupIndex = 0; groupIndex < best.path.length && assignments.length < limit; groupIndex += 1) {
      const alternate = maxScoredMatching(rows, count,
        candidate => candidate.slotIndex, candidate => candidate.score,
        new Set([`${groupIndex}:${best.path[groupIndex]}`]));
      if (alternate && alternate.score === best.score) assignments.push(alternate.path);
    }
    return { assignments, bestScore: best.score, truncated: assignments.length >= limit };
  }
  // Assign rendered groups to slots without relying on their ordinal.  Shape
  // and arity are hard constraints; current leaf translations and fixed text
  // anchors provide the score.  Ties are surfaced to the caller instead of
  // silently choosing a positional interpretation.
  function assignGroups(input, groups, slots, template, parentPath = 'root') {
    const values = groups.map(group => choiceLeaves(group.value));
    const candidates = groups.map((group, groupIndex) => slots.map((slot, slotIndex) => {
      // Existing translations may be missing or have damaged delimiters.
      // Only the source expression defines reversible topology and arity;
      // target text contributes evidence after this structural check.
      const source = slot.expression || slot.targetExpression;
      const expected = choiceLeaves(slot.targetExpression || source);
      const shapeOk = structuralShape(group.value) === structuralShape(source);
      if (!shapeOk || choiceLeaves(source).length !== values[groupIndex].length) return null;
      const rows = slot.rows.filter(row => trim(rowValue(row, ['original', 'source'])));
      const translations = rows.map(findExistingTranslation).filter(Boolean);
      const score = multisetScore(values[groupIndex], expected)
        + multisetScore(values[groupIndex], translations)
        + anchorScore(input, group, template, slot.token);
      return { slotIndex, score };
    }));
    const choiceMatrix = candidates.map((list, groupIndex) => {
      const choice = assignmentChoiceForGroup(
        groups[groupIndex], groupIndex, slots,
        list.filter(Boolean).map(candidate => candidate.slotIndex), input, parentPath,
      );
      choice.candidates.forEach(candidate => {
        const edge = list.find(item => item?.slotIndex === candidate.slotIndex);
        candidate.score = edge?.score ?? null;
      });
      return choice;
    });
    if (candidates.some(list => !list.some(Boolean))) {
      return { order: null, ambiguous: false, candidates: choiceMatrix, assignmentChoices: choiceMatrix,
        slotCandidates: slotCandidateSets(groups, slots, choiceMatrix, parentPath) };
    }
    const search = bestScoredAssignments(candidates);
    const assignments = search.assignments;
    const bestScore = search.bestScore;
    if (assignments.length !== 1) {
      return {
        order: null,
        ambiguous: assignments.length > 1,
        candidates: choiceMatrix,
          assignmentChoices: choiceMatrix,
          slotCandidates: slotCandidateSets(groups, slots, choiceMatrix, parentPath),
          allAssignments: assignments.map(path => path.map((slotIndex, groupIndex) => ({
           groupIndex,
           token: slots[slotIndex]?.token || '',
           slotRef: choiceMatrix[groupIndex]?.candidates?.find(candidate => candidate.slotIndex === slotIndex)?.slotRef,
           score: candidates[groupIndex]
             .find(candidate => candidate?.slotIndex === slotIndex)?.score || 0,
         }))),
      };
    }
    return {
      order: assignments[0].map(index => slots[index]), ambiguous: false,
      candidates: choiceMatrix, assignmentChoices: choiceMatrix,
      slotCandidates: slotCandidateSets(groups, slots, choiceMatrix, parentPath),
    };
  }

  function assignmentsForOwner(values, ownerPath) {
    if (!Array.isArray(values)) return values;
    const ordinary = values.filter(value => !value?.nestedBranches
      && !/^nested:/.test(value?.candidateRef || ''));
    if (!ordinary.some(value => value?.parentPath)) return ownerPath === 'root' ? ordinary : [];
    return ordinary.filter(value => value?.parentPath === ownerPath).sort((a, b) => a.groupIndex - b.groupIndex);
  }

  function explicitGroupAssignment(values, groups, slots, parentPath = 'root') {
    if (!Array.isArray(values) || !values.length) return null;
    if (values.length !== groups.length) return { order: null, ambiguous: false, candidates: [], slotCandidates: [] };
    const order = [];
    const used = new Set();
    const refs = uniqueSlotRefs(slots, parentPath);
    const choices = groups.map((group, groupIndex) => assignmentChoiceForGroup(
      group, groupIndex, slots, slots.map((_slot, slotIndex) => slotIndex), '', parentPath,
    ));
    for (let groupIndex = 0; groupIndex < values.length; groupIndex += 1) {
      const raw = values[groupIndex];
      const token = raw && typeof raw === 'object'
        ? (raw.token || raw.slotToken || raw.slot_token || raw.value || '') : raw;
      const candidateRef = raw && typeof raw === 'object'
        ? firstValue(raw, ['candidateRef', 'candidate_ref']) : '';
      const ref = raw && typeof raw === 'object'
        ? firstValue(raw, ['slotRef', 'slot_ref', 'rootSlotRef', 'root_slot_ref', 'ref', 'ownerRef', 'owner_ref']) : '';
      const ownerPath = raw && typeof raw === 'object'
        ? firstValue(raw, ['ownerPath', 'owner_path', 'ownerScope', 'owner_scope']) : '';
      let slotIndex = ref ? refs.findIndex(candidate => candidate === ref)
        : ownerPath ? slots.findIndex((slot, index) => ownerPathOf(slot, `${parentPath}/slot:${index}`) === ownerPath
          && trim(slot?.token) === text(token).trim()) : -1;
      if (!ref && !ownerPath) {
        const matching = slots.map((slot, index) => ({ slot, index }))
          .filter(item => trim(item.slot?.token) === text(token).trim());
        const shapeMatching = candidateRef
          ? slots.map((slot, index) => ({ slot, index })).filter(item => {
            const groupValue = groups[groupIndex]?.value || groups[groupIndex] || '';
            const slotValue = item.slot?.expression || item.slot?.targetExpression || '';
            return structuralShape(groupValue) === structuralShape(slotValue)
              && choiceLeaves(groupValue).length === choiceLeaves(slotValue).length;
          }) : [];
        if (candidateRef && shapeMatching.length === 1) slotIndex = shapeMatching[0].index;
        else if (matching.length === 1) slotIndex = matching[0].index;
        else if (matching.length > 1) {
          return { order: null, ambiguous: true, candidates: choices, assignmentChoices: choices,
            slotCandidates: slotCandidateSets(groups, slots, choices, parentPath) };
        }
      }
      if (slotIndex < 0 || used.has(slotIndex)) return {
        order: null, ambiguous: false, candidates: choices, assignmentChoices: choices,
        slotCandidates: slotCandidateSets(groups, slots, choices, parentPath),
      };
      const groupValue = groups[groupIndex]?.value || groups[groupIndex] || '';
      const slotValue = slots[slotIndex]?.expression || slots[slotIndex]?.targetExpression || '';
      if (structuralShape(groupValue) !== structuralShape(slotValue)
        || choiceLeaves(groupValue).length !== choiceLeaves(slotValue).length) {
        return { order: null, ambiguous: false, candidates: choices, assignmentChoices: choices,
          slotCandidates: slotCandidateSets(groups, slots, choices, parentPath) };
      }
      used.add(slotIndex); order.push(slots[slotIndex]);
    }
    return {
      order, ambiguous: false, candidates: order.map((slot, groupIndex) => ({
        groupIndex, raw: groups[groupIndex]?.value || '', displayText: displayText(groups[groupIndex]?.value || ''),
        ownerPath: `${parentPath}/group:${groupIndex}`,
        candidates: [{
          token: slot.token, slotIndex: slots.indexOf(slot), slotRef: refs[slots.indexOf(slot)],
          candidateRef: `candidate:${groupIndex}:${slots.indexOf(slot)}`,
          displayText: displayText(groups[groupIndex]?.value || ''),
          slotLabel: humanSlotLabel(slot.token, slots.indexOf(slot)),
          ownerPath: ownerPathOf(slot, `${parentPath}/slot:${slots.indexOf(slot)}`), score: null,
        }],
      })),
      assignmentChoices: order.map((slot, groupIndex) => ({
        groupIndex, raw: groups[groupIndex]?.value || '', displayText: displayText(groups[groupIndex]?.value || ''),
        ownerPath: `${parentPath}/group:${groupIndex}`,
        candidates: [{
          token: slot.token, slotIndex: slots.indexOf(slot), slotRef: refs[slots.indexOf(slot)],
          candidateRef: `candidate:${groupIndex}:${slots.indexOf(slot)}`,
          displayText: displayText(groups[groupIndex]?.value || ''),
          slotLabel: humanSlotLabel(slot.token, slots.indexOf(slot)),
          ownerPath: ownerPathOf(slot, `${parentPath}/slot:${slots.indexOf(slot)}`), score: null,
        }],
      })),
      slotCandidates: slotCandidateSets(groups, slots, choices, parentPath),
      explicit: true,
    };
  }

  function childRowsFor(child, childSlot, allRows, lookup = null) {
    const explicit = childSlot.rows.filter(Boolean);
    if (explicit.length) return explicit;
    const context = contextOf({ row: child });
    if (Array.isArray(context.templateMembers)) {
      const pointer = context.templateSlotSources?.find(item => item.token === childSlot.token)?.source_pointer;
      return context.templateMembers.flatMap(reference => {
        if (pointer && reference.source_pointer && reference.source_pointer !== pointer
            && !reference.source_pointer.startsWith(`${pointer}/`)) return [];
        const matches = lookup?.resolveMetadata ? lookup.resolveMetadata(reference).filter(row =>
          sameLogicalFile(child, row))
          : (Array.isArray(allRows) ? allRows : []).filter(row =>
            sameLogicalFile(child, row) && rowKey(row) === reference.key
            && text(rowValue(row, ['original', 'source'])) === text(reference.original));
        if (matches.length !== 1 || isTemplateRow(matches[0])) return [];
        const row = matches[0];
        const owners = contextOf({ row }).templateOwners;
        if (!Array.isArray(owners) || !owners.some(owner => owner.key === rowKey(child)
            && text(owner.original) === text(rowValue(child, ['original', 'source']))
            && (!owner.source_pointer || !context.sourcePointer
              || owner.source_pointer === context.sourcePointer
              || owner.source_pointer.startsWith(`${context.sourcePointer}/`)))) return [];
        return leafVariants(childSlot.expression).some(source => leafLayout(source, row)) ? [row] : [];
      });
    }
    const qualified = (Array.isArray(allRows) ? allRows : []).filter(row =>
      !isTemplateRow(row) && leafVariants(childSlot.expression).some(source => leafLayout(source, row))
      && ownerApi.compactOwnedBy(row, child, allRows, childSlot));
    if (qualified.length) return qualified;
    // Legacy exports label leaves with their owning slot token even though
    // child template and leaf keys use different naming systems. Admit these
    // exact member occurrences only when this child is the unique template
    // declaring that slot expression in the supplied sentence member set.
    const declaredOwners = (Array.isArray(allRows) ? allRows : []).filter(row =>
      isTemplateRow(row) && sameLogicalFile(child, row)
      && tokenList(rowValue(row, ['original', 'source'])).includes(childSlot.token)
      && contextOf({ row }).slots.some(slot => slot.token === childSlot.token
        && trim(slot.expression) === trim(childSlot.expression)));
    if (declaredOwners.length !== 1 && (Array.isArray(allRows) ? allRows : []).some(row =>
      !isTemplateRow(row) && sameLogicalFile(child, row)
      && contextOf({ row }).ownerTokens?.includes(childSlot.token)
      && leafVariants(childSlot.expression).some(source => leafLayout(source, row)))) {
      childSlot.__unresolvedOwnerProof = true;
      return [];
    }
    if (declaredOwners.length === 1 && sameRow(declaredOwners[0], child)) {
      const ownerSource = trim(rowValue(child, ['original', 'source']));
      const expandedSource = trim(childExpandedSource(child));
      const labeled = (Array.isArray(allRows) ? allRows : []).filter(row => {
        if (isTemplateRow(row) || !sameLogicalFile(child, row)) return false;
        const leafContext = contextOf({ row });
        const tokens = leafContext.ownerTokens || [];
        // Slot tokens are local to a body. Two siblings may both declare
        // Spell:01 while their expressions overlap on spell/magic. Retain
        // the legacy slot proof, but also honor the leaf's exact parent
        // skeleton (or complete source) before passing canonical rows to
        // the owner validator.
        const raw = typeof row.context === 'string' ? row.context : '';
        const parent = raw.match(/(?:^|\n)\s*所属模板\s*[:：]\s*([^\n]*)/);
        if (parent && trim(parent[1]) !== ownerSource) return false;
        if (!parent && leafContext.fullSentence && expandedSource
            && trim(leafContext.fullSentence) !== expandedSource) return false;
        return tokens.length === 1 && tokens[0] === childSlot.token
          && leafVariants(childSlot.expression).some(source => leafLayout(source, row));
      });
      if (labeled.length) return labeled;
    }
    const key = rowKey(child);
    const prefix = key.replace(TEMPLATE_SUFFIX_RE, '');
    const sourceValues = leafVariants(childSlot.expression).map(normalizedText).filter(Boolean);
    if (!prefix) return [];
    const found = (Array.isArray(allRows) ? allRows : []).filter(row => {
      if (row === child || !sameLogicalFile(child, row) || !rowKey(row).startsWith(`${prefix}.`)) return false;
      const original = normalizedText(rowValue(row, ['original', 'source']));
      return original && !tokenList(original).length && sourceValues.includes(original);
    }).sort((left, right) => {
      const li = rowIndex(left); const ri = rowIndex(right);
      return (li === null ? Number.MAX_SAFE_INTEGER : li) - (ri === null ? Number.MAX_SAFE_INTEGER : ri);
    });
    return found;
  }

  // A rebuilt binding may contain its whole descendant subtree. Only the
  // immediate template occurrences belong to this slot; deeper bodies are
  // discovered by their own owner during recursive mapping.
  function immediateChildBodies(bodies) {
    const unique = bodies.filter((body, index) => body && bodies.findIndex(other => sameRow(other, body)) === index);
    const addresses = new Map(unique.map(body => [body, templateAddress(body)]));
    return unique.filter(body => !unique.some(ancestor => ancestor !== body
      && sameLogicalFile(ancestor, body)
      && (addressContains(addresses.get(ancestor), addresses.get(body)) || ownerApi.keyUnder(ancestor, body))));
  }

  // Nested template keys encode their owning choice by the odd-numbered
  // source path segment: local slot 0 -> .1, slot 1 -> .3, and so on.
  // This retains fixed-only child ownership when translated prose around its
  // literal prevents a full-string source match.
  function childTemplateSlotIndex(owner, child) {
    const ownerBase = rowKey(owner).replace(TEMPLATE_SUFFIX_RE, '');
    const childKey = rowKey(child);
    if (!ownerBase || !sameLogicalFile(owner, child) || !childKey.startsWith(ownerBase + '.')) return null;
    const relative = childKey.slice(ownerBase.length + 1);
    const match = /^(\d+)\./.exec(relative);
    if (!match) return null;
    const pathOrdinal = Number(match[1]);
    return pathOrdinal >= 1 && pathOrdinal % 2 === 1 ? (pathOrdinal - 1) / 2 : null;
  }

  function childSentence(child, allRows, parentPath = 'root', lookup = null) {
    const context = contextOf({ row: child });
    const rawBindings = Array.isArray(child?.slotBindings) ? child.slotBindings : [];
    const original = trim(rowValue(child, ['original', 'source']));
    const ownTokens = new Set(tokenList(original));
    // Child rows commonly inherit the parent's full context string.  Restrict
    // inherited slots to tokens physically present in this child template;
    // this prevents parent/descendant choices from being flattened together.
    const slots = (Array.isArray(context.slots) ? context.slots : [])
      .filter(slot => !ownTokens.size || ownTokens.has(slot?.token));
    // A real API child row can expose an inherited/partial context whose
    // nested slot is present only in slotBindings.  Keep that binding visible
    // instead of flattening its leaves into the previous slot.
    for (const binding of rawBindings) {
      if (!binding || typeof binding !== 'object' || !trim(binding.token)) continue;
      if (ownTokens.size && !ownTokens.has(binding.token)) continue;
      if (slots.some(slot => trim(slot?.token) === trim(binding.token))) continue;
      slots.push({
        token: binding.token,
        expression: binding.sourceExpression || binding.expression || '',
      });
    }
    const bindings = slots.map((slot, sourceIndex) => {
      const bound = rawBindings.find(item => item?.token === slot.token
        && (item.sourceIndex == null || item.sourceIndex === sourceIndex));
      return {
        token: slot.token,
        sourceIndex,
        targetExpression: trim(bound?.targetExpression || ''),
        rows: Array.isArray(bound?.rows) ? bound.rows.slice() : [],
        childBodies: Array.isArray(bound?.childBodies) ? bound.childBodies.slice() : [],
      };
    });
    const ownerPath = ownerPathOf(child, parentPath);
    const sentence = {
      kind: 'template', row: child, rows: allRows,
      context: { ...context, slots, sourceExpression: original || context.sourceExpression },
      templateTranslation: trim(rowValue(child, ['translation', 'translated'])),
      slotBindings: bindings,
      ownerPath,
    };
    const childPrefix = rowKey(child).replace(TEMPLATE_SUFFIX_RE, '');
    const memberRows = Array.isArray(context.templateMembers) && lookup?.resolveMetadata
      ? context.templateMembers.flatMap(reference => {
        const matches = lookup.resolveMetadata(reference);
        return matches.length === 1 ? matches : [];
      }) : [];
    const prefixChildren = (Array.isArray(allRows) ? allRows : []).filter(row => {
      if (!row) return false;
      const key = rowKey(row);
      return childPrefix && key.startsWith(`${childPrefix}.`) && isTemplateRow(row)
        && !sameRow(row, child) && tokenList(rowValue(row, ['original', 'source'])).length > 0;
    });
    const discoveredChildren = prefixChildren.concat(memberRows.filter(isTemplateRow));
    const slotsWithRows = slotsOf(sentence, ownerPath).map(slot => ({
      ...slot,
      rows: childRowsFor(child, slot, allRows, lookup),
      __explicitOwnerMetadata: Array.isArray(context.templateMembers) || slot.__unresolvedOwnerProof,
      childBodies: slot.childBodies.length ? slot.childBodies : immediateChildBodies(discoveredChildren).filter(body => {
        const expanded = normalizedText(childExpandedSource(body));
        const exactAlternative = splitAlternatives(slot.expression || '').some(option => normalizedText(option) === expanded);
        const slotPointer = context.templateSlotSources?.find(item => item.token === slot.token)?.source_pointer || '';
        const bodyOwners = contextOf({ row: body }).templateOwners;
        const owner = Array.isArray(bodyOwners) ? bodyOwners.find(item =>
          item?.key === rowKey(child)
          && text(item.original) === text(rowValue(child, ['original', 'source']))) : null;
        const ownerPointer = text(owner?.source_pointer) || text(contextOf({ row: body }).sourcePointer);
        const pointerMatches = Boolean(slotPointer && ownerPointer) && (ownerPointer === slotPointer
          || ownerPointer.startsWith(`${slotPointer}/`));
        // A nested body may wrap fixed prose around its slot expression, so an
        // exact expanded-string comparison is insufficient. Its Template
        // owners metadata is an exact parent occurrence relation; use it to
        // admit that immediate body while retaining the slot pointer guard.
        const ownedByChild = Boolean(owner && pointerMatches);
        return exactAlternative || childTemplateSlotIndex(child, body) === slot.sourceIndex
          || ownedByChild;
      }),
      targetExpression: slot.targetExpression || slot.expression,
    }));
    return { sentence, slots: slotsWithRows, template: sentence.templateTranslation };
  }

  function expandedTemplate(template, slots) {
    let output = text(template);
    for (const slot of slots) {
      if (!slot?.token) continue;
      output = output.split(slot.token).join(slot.targetExpression || slot.expression || '');
    }
    return output;
  }

  function replaceFixedSlotLiterals(skeleton, slots) {
    let output = text(skeleton);
    for (const slot of slots) {
      if (braceGroups(slot.expression || slot.targetExpression).groups.length || !slot.token) continue;
      if (output.includes(slot.token)) continue;
      const literals = [...new Set([slot.targetExpression, slot.expression].map(trim))]
        .filter(value => value && value !== '∅' && value !== slot.token);
      const matches = literals.flatMap(literal => {
        const first = output.indexOf(literal);
        if (first < 0 || output.indexOf(literal, first + literal.length) >= 0) return [];
        return [{ start: first, end: first + literal.length }];
      });
      const distinct = matches.filter((match, index) => matches.findIndex(other => other.start === match.start && other.end === match.end) === index);
      // Several possible literals cannot identify the occurrence safely.
      if (distinct.length !== 1) continue;
      const { start, end } = distinct[0];
      output = output.slice(0, start) + slot.token + output.slice(end);
    }
    return output;
  }

  function restoreMissingFixedSlotTokens(skeleton, slots, template) {
    let output = text(skeleton);
    const reference = text(template);
    if (!reference) return output;
    const fixed = (Array.isArray(slots) ? slots : []).filter(slot => {
      const expression = trim(slot?.targetExpression || slot?.expression);
      return slot?.token && expression && expression !== '∅'
        && !braceGroups(expression).groups.length
        && !slot.rows?.length && !slot.childBodies?.length
        && expression !== trim(slot.token);
    });
    for (const slot of fixed) {
      if (output.includes(slot.token)) continue;
      const marker = reference.indexOf(slot.token);
      if (marker < 0) continue;
      const missing = new Set(fixed.filter(item => !output.includes(item.token)).map(item => item.token));
      const stripMissing = value => [...missing].reduce((result, token) => result.split(token).join(''), value);
      const prefix = stripMissing(reference.slice(0, marker));
      const suffix = stripMissing(reference.slice(marker + slot.token.length));
      const prefixPositions = [];
      if (!prefix) prefixPositions.push(0);
      else {
        let cursor = 0;
        while (true) {
          const position = output.indexOf(prefix, cursor);
          if (position < 0) break;
          prefixPositions.push(position);
          cursor = position + Math.max(1, prefix.length);
        }
      }
      const candidates = [];
      for (const position of prefixPositions) {
        const insertion = position + prefix.length;
        if (!suffix) {
          candidates.push(insertion);
          continue;
        }
        let cursor = insertion;
        while (true) {
          const end = output.indexOf(suffix, cursor);
          if (end < 0) break;
          candidates.push(insertion);
          cursor = end + Math.max(1, suffix.length);
        }
      }
      // The translator may have rewritten the fixed prefix.  A unique
      // unchanged suffix still gives an exact insertion boundary, so retain
      // the token identity instead of dropping this fixed slot from root.
      if (!candidates.length && suffix) {
        let cursor = 0;
        while (true) {
          const end = output.indexOf(suffix, cursor);
          if (end < 0) break;
          candidates.push(end);
          cursor = end + Math.max(1, suffix.length);
        }
      }
      const unique = [...new Set(candidates)];
      if (unique.length !== 1) continue;
      const insertion = unique[0];
      output = output.slice(0, insertion) + slot.token + output.slice(insertion);
    }
    return output;
  }

  function childExpandedSource(child) {
    const context = contextOf({ row: child });
    const original = text(rowValue(child, ['original', 'source']));
    // Rebuilt child rows inherit the parent's parsed `__ptContext`; their own
    // original row is the authoritative child template source and must win
    // over that inherited full-sentence context.
    let source = tokenList(original).length
      ? original : text(context.sourceExpression || context.fullSentence || original);
    for (const slot of Array.isArray(context.slots) ? context.slots : []) {
      if (slot?.token && slot.expression && !/^\{BuildingBlock:[^{}]+\}$/i.test(trim(slot.expression)))
        source = source.split(slot.token).join(slot.expression);
    }
    return source;
  }

  function nestedAssignmentChoices(slot, nestedMatches, group, groupIndex, ownerPath, slotIndex) {
    const parentSlotRef = slotRefOf(slot, slotIndex, ownerPath);
    const slotLabel = slot.slotLabel || humanSlotLabel(slot.token, slotIndex);
    const candidates = nestedMatches.map((item, candidateIndex) => ({
      token: slot.token || '',
      slotRef: `${parentSlotRef}/child:${candidateIndex}`,
      rootSlotRef: parentSlotRef,
      candidateRef: `nested:${ownerPath}:${groupIndex}:${candidateIndex}`,
      displayText: displayText(item.option),
      sourceText: displayText(item.body?.original || item.body?.source || item.option),
      leafCount: choiceLeaves(item.option).length,
      slotLabel,
      ownerPath: `${ownerPath}/child:${candidateIndex}`,
      childIndex: candidateIndex,
    }));
    return {
      groupIndex,
      parentPath: ownerPath,
      raw: group?.value || '',
      displayText: displayText(group?.value || ''),
      ownerPath: `${ownerPath}/group:${groupIndex}`,
      candidates,
    };
  }

  function explicitNestedAssignment(assignments, groupIndex, choices) {
    if (!Array.isArray(assignments) || !choices) return null;
    const raw = assignments[groupIndex];
    if (!raw || typeof raw !== 'object') return null;
    const ref = firstValue(raw, ['candidateRef', 'candidate_ref', 'childRef', 'child_ref', 'slotRef', 'slot_ref', 'ref']);
    if (!ref) return null;
    return choices.candidates.find(candidate => candidate.candidateRef === ref || candidate.slotRef === ref
      || candidate.ownerPath === ref) || null;
  }

  // A multi-owner choice is a permutation of branch occurrences, never a
  // selection of one owner.  Keep each branch intact while recursively mapping
  // its child skeleton and leaves; no flattened leaf list participates here.
  function mapNestedOwners(slot, group, groupIndex, ownerPath, allRows, assignedRows, depth, options, ownerTemplate = null) {
    const alternatives = splitAlternatives(group.value);
    let ranges = alternativeRanges(group.value);
    const descendants = new Set();
    slot.childBodies.forEach((body, childIndex) => {
      const bound = slot.binding?.childBindings?.get(body);
      for (const row of bound?.rows || []) descendants.add(rowIdentity(row));
      const child = childSentence(body, allRows, `${ownerPath}/slot:${slot.sourceIndex}/child:${childIndex}`, options.__rowLookup);
      child.slots.forEach(childSlot => childSlot.rows.forEach(row => descendants.add(rowIdentity(row))));
    });
    const directSources = leafVariants(slot.expression).filter(value =>
      !braceGroups(value).groups.length && trim(value) && trim(value) !== '∅');
    const owners = slot.childBodies.map((body, childIndex) => ({
      body, childIndex, source: childExpandedSource(body),
    })).concat((slot.rows || []).flatMap((row, rowIndex) => {
      if (isTemplateRow(row) || descendants.has(rowIdentity(row))
          || slot.childBodies.some(body => sameLogicalFile(body, row)
            && rowKey(row).startsWith(rowKey(body).replace(TEMPLATE_SUFFIX_RE, '') + '.'))) return [];
      // Admission is restricted to this already-bound occurrence and an exact
      // immediate source branch layout. Descendant text is never promoted to
      // a top-level owner simply because it occurs somewhere in slot.rows.
      if (!directSources.some(source => leafLayout(source, row))) return [];
      return [{ row, rowIndex, source: text(rowValue(row, ['original', 'source'])) }];
    }));
    // An implicit conditional wrapper can contain several immediate physical
    // owners. Descend only a complete choice wrapper until an exact owner
    // topology is reached; fixed prose remains inside its owner occurrence.
    const physicalRanges = expression => {
      const output = [];
      const collect = (value, start) => {
        const shape = structuralShape(value);
        const reachesOwner = owners.some(owner => normalizedText(owner.source) === normalizedText(value)
          || structuralShape(owner.source) === shape);
        const trimmed = trim(value);
        if (!reachesOwner && choiceBounds(trimmed)) {
          const leading = text(value).indexOf(trimmed);
          for (const range of alternativeRanges(trimmed)) collect(range.value, start + leading + range.start);
        } else output.push({ value, start, end: start + value.length });
      };
      alternativeRanges(expression).forEach(range => collect(range.value, range.start));
      return output;
    };
    ranges = physicalRanges(group.value);
    alternatives.splice(0, alternatives.length, ...ranges.map(range => range.value));
    const branches = alternatives.flatMap((value, branchIndex) =>
      trim(value) && trim(value) !== '∅' ? [{ branchIndex, displayText: displayText(value) }] : []);
    const parentSlotRef = slotRefOf(slot, slot.sourceIndex, ownerPath);
    const candidates = owners.map((owner, index) => ({
      token: slot.token || '', rootSlotRef: parentSlotRef,
      slotRef: `${parentSlotRef}/owner:${index}`,
      candidateRef: `nested:${ownerPath}:${groupIndex}:${index}`,
      ownerPath: `${ownerPath}/slot:${slot.sourceIndex}/${owner.body ? `child:${owner.childIndex}` : `leaf:${owner.rowIndex}`}`,
      sourceText: displayText(owner.source),
      displayText: displayText(rowValue(owner.body || owner.row, ['translation', 'translated']) || owner.source),
      leafCount: choiceLeaves(owner.source).length,
      slotLabel: slot.slotLabel || humanSlotLabel(slot.token, slot.sourceIndex),
    }));
    branches.forEach(branch => {
      branch.compatibleCandidateRefs = candidates.filter((_candidate, index) =>
        structuralShapeContains(alternatives[branch.branchIndex], structuralShape(owners[index].source)))
        .map(candidate => candidate.candidateRef);
    });
    const templateIdentity = rowIdentity(ownerTemplate);
    const templateKey = rowKey(ownerTemplate);
    const templateRowIndex = rowIndex(ownerTemplate);
    const choice = { groupIndex, parentPath: ownerPath, ownerPath: `${ownerPath}/group:${groupIndex}`,
      raw: group.value, displayText: displayText(group.value), fullNestedAssignments: true, branches, candidates,
      templateIdentity, templateKey, templateRowIndex };
    const fail = message => resultWithAssignmentChoices([], [choice], [diagnostics('ambiguous', message, {
      assignmentCandidates: candidates, assignmentChoices: [choice], ownerPath,
      templateIdentity, templateKey, templateRowIndex,
    })]);
    if (branches.length !== owners.length) return fail('nested branches do not cover every owner occurrence exactly once');
    const compatible = (branchIndex, ownerIndex) => {
      const actual = normalizedText(alternatives[branchIndex]);
      const exactOwners = owners.map(owner => normalizedText(owner.source) === actual);
      if (exactOwners.some(Boolean)) return exactOwners[ownerIndex];
      return structuralShapeContains(alternatives[branchIndex], structuralShape(owners[ownerIndex].source));
    };
    const supplied = (Array.isArray(options.assignments) ? options.assignments : [])
      .filter(value => value?.parentPath === ownerPath && value?.groupIndex === groupIndex && value?.nestedBranches);
    let pairs = null;
    if (supplied.length) {
      if (supplied.length !== 1 || !Array.isArray(supplied[0].nestedBranches)
          || supplied[0].nestedBranches.length !== branches.length) return fail('nested branch assignment is incomplete');
      const seenBranches = new Set();
      const seenOwners = new Set();
      pairs = [];
      for (const entry of supplied[0].nestedBranches) {
        const ownerIndex = candidates.findIndex(candidate => candidate.candidateRef === entry?.candidateRef);
        if (!branches.some(branch => branch.branchIndex === entry?.branchIndex)
            || ownerIndex < 0 || seenBranches.has(entry.branchIndex) || seenOwners.has(ownerIndex)
            || !compatible(entry.branchIndex, ownerIndex)) return fail('nested branch assignment has a missing, duplicate, or incompatible occurrence');
        seenBranches.add(entry.branchIndex); seenOwners.add(ownerIndex);
        pairs.push({ branchIndex: entry.branchIndex, ownerIndex });
      }
    } else {
      const candidateRows = branches.map(branch => owners.flatMap((_owner, ownerIndex) =>
        compatible(branch.branchIndex, ownerIndex) ? [{ slotIndex: ownerIndex, score: 0 }] : []));
      const matching = bestScoredAssignments(candidateRows);
      if (matching.assignments.length !== 1) return fail('nested child branches require a complete owner permutation');
      pairs = matching.assignments[0].map((ownerIndex, index) => ({
        branchIndex: branches[index].branchIndex, ownerIndex,
      }));
    }
    // A renderer may show a source fallback for a physical author row omitted
    // from its reconstructed member list. Carry the exact editor snapshot
    // through the same unique owner topology; it is preservation evidence,
    // never an extra ownership or structural admission rule.
    const snapshot = slot.__currentExpression ?? (slot.binding?.targetExpression ? slot.targetExpression : '');
    const currentRanges = snapshot ? physicalRanges(snapshot) : [];
    const currentCandidates = currentRanges.flatMap((range, branchIndex) => trim(range.value)
      ? [{ branchIndex, candidates: owners.flatMap((owner, ownerIndex) =>
        structuralShapeContains(range.value, structuralShape(owner.source)) ? [{ slotIndex: ownerIndex, score: 0 }] : []) }] : []);
    const currentMatching = currentCandidates.length === owners.length
      ? bestScoredAssignments(currentCandidates.map(branch => branch.candidates)) : null;
    const currentOwners = new Map();
    if (currentMatching?.assignments.length === 1) currentMatching.assignments[0].forEach((ownerIndex, index) => {
      const value = currentRanges[currentCandidates[index].branchIndex].value;
      currentOwners.set(ownerIndex, structuralOwnerValue(value, owners[ownerIndex].source) || value);
    });
    const updates = [];
    for (const pair of pairs) {
      const owner = owners[pair.ownerIndex];
      const value = alternatives[pair.branchIndex];
      if (owner.body) {
        const branchValue = structuralOwnerValue(value, owner.source) || value;
        const nested = mapChildBody(owner.body, branchValue, allRows, assignedRows, depth + 1, { ...options, __currentText: currentOwners.get(pair.ownerIndex), __inputOffset: (options.__inputOffset || 0) + group.start
            + ranges[pair.branchIndex].start },
          candidates[pair.ownerIndex].ownerPath);
        if (!nested.ok) return nested;
        updates.push(...nested.updates);
      } else {
        const canonical = options.__rowLookup?.resolveAll(owner.row) || [];
        if (canonical.length !== 1) return fail('nested direct leaf does not resolve to one canonical occurrence');
        const proof = ownerApi?.assignLeafRows(ownerTemplate,
          { ...slot, rows: canonical }, allRows,
          { childBodies: [], claimedRows: [...assignedRows.keys()], resolvedExplicitRows: canonical });
        const scopeProved = proof?.validatedExplicitRows?.length === 1
          && proof.validatedExplicitRows[0] === canonical[0]
          && proof.diagnostics?.length > 0
          && proof.diagnostics.every(item => item.code === 'unresolved-owner-leaf');
        // This is one direct branch of a multi-owner slot. The owner helper
        // may report its other branches missing while still proving this exact
        // canonical leaf's scope; no other failed validation is admissible.
        if (!proof?.ok && !scopeProved) return fail('nested direct leaf does not belong to its exact template owner');
        owner.row = canonical[0];
        const identity = rowIdentity(owner.row);
        if (!identity || assignedRows.has(identity)) return fail('one exact leaf occurrence belongs to multiple branches');
        assignedRows.set(identity, candidates[pair.ownerIndex].ownerPath);
        const translation = leafDraftValue(slot, owner.row, value);
        if (translation === null) return fail('source-owned nested leaf layout changed');
        updates.push(makeUpdate(owner.row, translation));
      }
    }
    if (new Set(updates.map(update => update.identity)).size !== updates.length)
      return fail('nested owners resolve to overlapping row occurrences');
    return resultOk(updates);
  }

  // If an untranslated fixed placeholder is pasted without an adjacent source
  // fragment from its unique child template, retain that fragment. This is
  // limited to exact source literals and exact surrounding anchors; localized
  // prose is left entirely under the editor's control.
  function restoreOmittedFixedAnchor(skeleton, actual, slots, template) {
    if (hasCjkOutsideTokens(actual)) return text(skeleton);
    let output = text(skeleton);
    for (const slot of slots) {
      const literal = trim(slot.expression || slot.targetExpression);
      if (!slot.token || !literal || literal === '∅' || braceGroups(literal).groups.length) continue;
      if (text(actual).indexOf(literal) < 0 || text(actual).indexOf(literal) !== text(actual).lastIndexOf(literal)) continue;
      if (text(template).indexOf(slot.token) < 0 || text(template).indexOf(slot.token) !== text(template).lastIndexOf(slot.token)) continue;
      const tokenAt = output.indexOf(slot.token);
      const markerAt = text(template).indexOf(slot.token);
      if (tokenAt < 0 || output.indexOf(slot.token, tokenAt + slot.token.length) >= 0) continue;
      const sourcePrefix = text(template).slice(0, markerAt);
      const sourceSuffix = text(template).slice(markerAt + slot.token.length);
      const actualPrefix = output.slice(0, tokenAt);
      const actualSuffix = output.slice(tokenAt + slot.token.length);
      if (!actualPrefix && sourcePrefix && actualSuffix === sourceSuffix) output = sourcePrefix + output;
      else if (!actualSuffix && sourceSuffix && actualPrefix === sourcePrefix) output += sourceSuffix;
    }
    return output;
  }

  function mapChildBody(child, actualText, allRows, assignedRows, depth = 0, options = {}, ownerPath = 'root') {
    const rowLookup = options.__rowLookup || buildRowLookup(allRows);
    if (!child) return { ok: false, updates: [], diagnostics: [diagnostics('ambiguous', 'nested child owner is missing')] };
    const canonicalChildren = rowLookup.resolveAll(child);
    if (canonicalChildren.length !== 1 || !isTemplateRow(canonicalChildren[0])) {
      return resultOk([], [diagnostics('ambiguous', 'nested child owner does not resolve to one canonical template row')]);
    }
    child = canonicalChildren[0];
    const childIdentity = rowIdentity(child);
    if (!childIdentity) {
      return resultOk([], [diagnostics('ambiguous', 'nested child owner has no exact occurrence identity')]);
    }
    const activeOwners = options.__ownerStack instanceof Set ? options.__ownerStack : new Set();
    if (activeOwners.has(childIdentity)) {
      return resultOk([], [diagnostics('ambiguous', 'nested owner identity cycle detected', {
        ownerPath, ownerIdentity: childIdentity,
      })]);
    }
    if (assignedRows.has(childIdentity)) {
      return resultOk([], [diagnostics('ambiguous', 'one exact child owner occurrence is assigned more than once')]);
    }
    const nextOwnerStack = new Set(activeOwners);
    nextOwnerStack.add(childIdentity);
    assignedRows.set(childIdentity, ownerPath);
    const model = childSentence(child, allRows, ownerPath, rowLookup);
    if (model.sentence.context?.unsafeSlotTokens?.length) {
      return resultOk([], [diagnostics('unsafe-context', 'nested source slot expression contains translated text', {
        tokens: model.sentence.context.unsafeSlotTokens,
      })]);
    }
    const slots = model.slots;
    if (typeof options.__currentText === 'string') {
      const current = braceGroups(options.__currentText);
      const currentChoices = slots.filter(slot => !isOpaqueRuntimeSlot(slot)
        && braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
      const currentAssignment = !current.unbalanced && assignGroups(options.__currentText, current.groups,
        currentChoices, model.template, model.sentence.ownerPath || ownerPath);
      if (currentAssignment?.order) currentAssignment.order.forEach((slot, index) => {
        slot.__currentExpression = current.groups[index].value;
      });
    }
    const opaqueError = opaqueRuntimeTokenError(slots, actualText);
    if (opaqueError) return resultOk([], [opaqueError]);
    const scanned = braceGroups(actualText);
    if (scanned.unbalanced) return { ok: false, updates: [], diagnostics: [diagnostics('irreversible', 'nested child input has unbalanced braces')] };
    const choiceSlots = slots.filter(slot => !isOpaqueRuntimeSlot(slot)
      && braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
    if (!choiceSlots.length) {
      const skeleton = restoreOmittedFixedAnchor(restoreMissingFixedSlotTokens(
        replaceFixedSlotLiterals(trim(actualText), slots), slots, model.template,
      ), actualText, slots, model.template);
      return resultOk([makeUpdate(child, skeleton)]);
    }
    const scopedAssignments = assignmentsForOwner(options.assignments, model.sentence.ownerPath || ownerPath);
    const assignment = explicitGroupAssignment(scopedAssignments, scanned.groups, choiceSlots, model.sentence.ownerPath || ownerPath)
      || assignGroups(actualText, scanned.groups, choiceSlots, model.template, model.sentence.ownerPath || ownerPath);
    if (!assignment.order) {
      return resultWithAssignmentChoices([], assignment.assignmentChoices || assignment.candidates, [assignmentFailure(
        scanned.groups, choiceSlots, assignment,
        { ownerPath: model.sentence.ownerPath || ownerPath, templateIdentity: rowIdentity(child),
          templateKey: rowKey(child), templateRowIndex: rowIndex(child) }, options.__inputOffset || 0, true)]);
    }
    const updates = [];
    const skeletonParts = [];
    let cursor = 0;
    const groups = scanned.groups;
    for (let groupIndex = 0; groupIndex < groups.length; groupIndex += 1) {
      const group = groups[groupIndex];
      const slot = assignment.order[groupIndex];
      skeletonParts.push(text(actualText).slice(cursor, group.start));
      skeletonParts.push(slot.token);
      cursor = group.end;
      const nestedChildren = slot.childBodies || [];
      if (nestedChildren.length > 1) {
        const nested = mapNestedOwners(slot, group, groupIndex, model.sentence.ownerPath || ownerPath,
          allRows, assignedRows, depth, { ...options, __rowLookup: rowLookup, __ownerStack: nextOwnerStack }, child);
        if (!nested.ok) return nested;
        updates.push(...nested.updates);
        continue;
      }
      const alternatives = splitAlternatives(group.value);
      const nestedMatches = [];
      for (let childIndex = 0; childIndex < nestedChildren.length; childIndex += 1) {
        const body = nestedChildren[childIndex];
        const expectedShape = structuralShape(childExpandedSource(body));
        const expandedSource = normalizedText(childExpandedSource(body));
        const sourceAlternatives = splitAlternatives(slot.expression || '');
        const sourceIndex = sourceAlternatives.findIndex(value => normalizedText(value) === expandedSource);
        const optionIndex = sourceIndex >= 0 && sourceAlternatives.length === alternatives.length
          ? sourceIndex
          : alternatives.findIndex(option => structuralShape(option) === expectedShape);
        if (optionIndex >= 0) nestedMatches.push({ body, option: alternatives[optionIndex], optionIndex, childIndex });
      }
      const nestedChoices = nestedMatches.length > 1
        ? nestedAssignmentChoices(slot, nestedMatches, group, groupIndex, model.sentence.ownerPath || ownerPath, slot.sourceIndex)
        : null;
      const selectedNested = explicitNestedAssignment(scopedAssignments, groupIndex, nestedChoices);
      if (nestedMatches.length > 1) {
        if (selectedNested) {
          const selectedIndex = nestedChoices.candidates.indexOf(selectedNested);
          if (selectedIndex >= 0) nestedMatches.splice(0, nestedMatches.length, nestedMatches[selectedIndex]);
        } else {
          return resultWithAssignmentChoices([], [nestedChoices], [diagnostics('ambiguous', 'nested child template matches multiple alternatives', {
            assignmentCandidates: nestedChoices.candidates,
            assignmentChoices: [nestedChoices],
          })]);
        }
      }
      if (nestedMatches.length === 1) {
        const nestedResult = mapChildBody(nestedMatches[0].body, nestedMatches[0].option, allRows, assignedRows,
          depth + 1, { ...options, __ownerStack: nextOwnerStack,
            __currentText: slot.__currentExpression
              ? splitAlternatives(slot.__currentExpression)[nestedMatches[0].optionIndex] : undefined,
            __inputOffset: (options.__inputOffset || 0) + group.start
              + alternativeRanges(group.value)[nestedMatches[0].optionIndex].start }, `${model.sentence.ownerPath || ownerPath}/slot:${slot.sourceIndex}/child:${nestedMatches[0].childIndex}`);
        if (!nestedResult.ok) return nestedResult;
        updates.push(...nestedResult.updates);
        const direct = mapDirectAlternatives(slot, group.value, assignedRows,
          new Set([nestedMatches[0].optionIndex]));
        if (direct.error) return resultOk([], [direct.error]);
        updates.push(...direct.updates);
        continue;
      }
      const values = choiceLeaves(group.value);
      // Assignment UI edits are occurrence-local.  When provided, those
      // translated leaf values take precedence over the corresponding
      // alternatives from the complete sentence draft.
      const assignmentEdit = Array.isArray(scopedAssignments)
        ? scopedAssignments[groupIndex] : null;
      const editedValues = assignmentEdit?.texts || assignmentEdit?.leafTexts;
      if (Array.isArray(editedValues)) editedValues.forEach((value, index) => {
        if (index < values.length && trim(value)) values[index] = text(value);
      });
      const expectedValues = choiceLeaves(slot.expression || slot.targetExpression);
      if (values.length !== expectedValues.length) {
        const nestedChoice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], actualText, model.sentence.ownerPath || ownerPath);
        return resultWithAssignmentChoices([], [nestedChoice], [diagnostics('irreversible', 'nested child alternative count changed', {
          assignmentCandidates: nestedChoice.candidates,
          assignmentChoices: [nestedChoice],
        })]);
      }
      const runtimeOccurrences = runtimeLiteralOccurrences(slot, expectedValues);
      const runtimeError = runtimeLiteralError(slot, expectedValues, values, runtimeOccurrences);
      if (runtimeError) return resultOk([], [runtimeError]);
      const ownerMapping = ownerApi && typeof ownerApi.assignLeafRows === 'function'
        && !slot.childBodies.length && (!hasNestedChoice(slot.expression) || slot.__explicitOwnerMetadata)
        ? ownedLeafMapping(child, slot, allRows, assignedRows, rowLookup)
        : null;
      // An exact owner mapping already contains the complete occurrence list.
      // Avoid resolving the same child against the full file a second time;
      // that fallback expands every template descendant and can become
      // quadratic on the live Sorcery2 row pool.
      const candidates = ownerMapping ? [] : resolveRows(slot, allRows, model.sentence, rowLookup);
      const rows = (ownerMapping || candidates).filter(row => row && trim(rowValue(row, ['original', 'source'])));
      for (let index = 0; index < values.length; index += 1) {
        if (!trim(expectedValues[index]) || runtimeOccurrences.has(index)) continue;
        const row = ownerMapping ? ownerMapping[index] : occurrenceRow(rows, expectedValues, index, runtimeOccurrences);
        if (!row) {
          const nestedChoice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], actualText, model.sentence.ownerPath || ownerPath);
          return resultWithAssignmentChoices([], [nestedChoice], [diagnostics('ambiguous', 'non-empty nested alternative has no uniquely owned row', {
            occurrence: index,
            assignmentCandidates: nestedChoice.candidates,
            assignmentChoices: [nestedChoice],
          })]);
        }
        const identity = rowIdentity(row);
        const previousToken = assignedRows.get(identity);
        if (identity && previousToken && previousToken !== slot.token) {
          const nestedChoice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], actualText, model.sentence.ownerPath || ownerPath);
          return resultWithAssignmentChoices([], [nestedChoice], [diagnostics('ambiguous', 'one exact nested row occurrence matches multiple slots', {
            assignmentCandidates: nestedChoice.candidates,
            assignmentChoices: [nestedChoice],
          })]);
        }
        if (identity) assignedRows.set(identity, slot.token);
        const currentValues = slot.__currentExpression ? choiceLeaves(slot.__currentExpression) : [];
        const unchanged = currentValues.length === values.length && values[index] === currentValues[index];
        const value = unchanged ? text(rowValue(row, ['translation', 'translated', 'target']))
          : leafDraftValue(slot, row, values[index]);
        if (value === null) return resultOk([], [diagnostics('irreversible', 'source-owned leaf layout changed')]);
        updates.push(makeUpdate(row, value));
      }
    }
    skeletonParts.push(text(actualText).slice(cursor));
    const skeleton = restoreMissingFixedSlotTokens(
      replaceFixedSlotLiterals(skeletonParts.join('').trim(), slots), slots, model.template,
    );
    if (skeleton !== model.template) updates.unshift(makeUpdate(child, skeleton));
    return resultOk(updates);
  }

  function isOpaqueRuntimeSlot(slot) {
    if (!slot?.token || slot.rows?.length || slot.childBodies?.length) return false;
    const expression = trim(slot.expression);
    return expression === slot.token || /^\{BuildingBlock:[^{}]+\}$/i.test(expression)
      || (!expression && !slot.__emptySource && (!trim(slot.targetExpression)
        || trim(slot.targetExpression) === slot.token
        || /^\{BuildingBlock:[^{}]+\}$/i.test(trim(slot.targetExpression))));
  }

  // Invert only a consumer-captured direct call occurrence, never an arbitrary
  // BuildingBlock-looking string. The UI edits the expanded display, while the
  // stored row must retain its exact token and opaque argument identity.
  function sourceQualifiedOpaqueInput(sentence, templateRow, slots, input) {
    const context = contextOf(sentence);
    const captured = Array.isArray(context.sourceSlots) ? context.sourceSlots : [];
    const sources = Array.isArray(context.templateSlotSources) ? context.templateSlotSources : [];
    const window = context.sourceWindow;
    let value = text(input), changed = false;
    const displays = new Set();
    for (const slot of slots.filter(isOpaqueRuntimeSlot)) {
      if (tokenList(value).includes(slot.token)) continue; // exact skeleton editor
      const proof = slot.binding?.sourceSlot;
      const node = proof?.source_node;
      if (!proof || !node || typeof node !== 'object' || Array.isArray(node)
          || typeof node.buildingBlock !== 'string' || !node.buildingBlock
          || Object.keys(node).some(key => !['buildingBlock', 'params'].includes(key))
          || proof.token !== slot.token || !proof.source_owner
          || !Array.isArray(window) || window.length !== 2
          || !window.every(Number.isInteger) || window[0] < 0 || window[1] <= window[0]
          || !context.sourcePointer || typeof proof.source_pointer !== 'string'
          || !proof.source_pointer.startsWith(context.sourcePointer + '/')
          || rowIdentity(slot.binding.ownerBody) !== rowIdentity(templateRow)
          || sources.filter(source => source.token === slot.token
            && source.source_pointer === proof.source_pointer).length !== 1
          || captured.filter(source => JSON.stringify(source) === JSON.stringify(proof)).length !== 1) {
        return { error: diagnostics('irreversible', 'expanded opaque call lacks exact current source occurrence evidence') };
      }
      const index = proof.source_pointer.slice(context.sourcePointer.length + 1);
      if (!/^(0|[1-9][0-9]*)$/.test(index) || Number(index) < window[0] || Number(index) >= window[1]) {
        return { error: diagnostics('irreversible', 'opaque call is outside its exact source window') };
      }
      const argument = item => JSON.stringify(item).replace(/[{}]/g,
        character => character === '{' ? '\\u007b' : '\\u007d');
      const params = node.params;
      const args = params && typeof params === 'object' && !Array.isArray(params)
        ? Object.entries(params).map(([key, item]) => key + '=' + argument(item)).join(', ')
        : params === undefined ? '' : argument(params);
      const display = '{BuildingBlock:' + node.buildingBlock + (args ? '(' + args + ')' : '') + '}';
      const start = value.indexOf(display);
      if (slot.targetExpression !== display || displays.has(display) || start < 0
          || value.indexOf(display, start + display.length) >= 0) {
        return { error: diagnostics('irreversible', 'opaque call display or argument occurrence changed') };
      }
      displays.add(display);
      value = value.slice(0, start) + slot.token + value.slice(start + display.length);
      changed = true;
    }
    if (!changed) return { value, changed: false };
    // Folding only changes the captured call display. Raw boundary characters
    // belong to the editor input and must survive inverse mapping unchanged.
    return { value, changed: true };
  }

  function opaqueRuntimeTokenError(slots, input) {
    const opaqueTokens = slots.filter(isOpaqueRuntimeSlot).map(slot => slot.token);
    if (!opaqueTokens.length) return null;
    const otherTokens = new Set(slots.filter(slot => !isOpaqueRuntimeSlot(slot)).map(slot => slot.token));
    let cursor = 0;
    const directTokens = [];
    for (const group of braceGroups(input).groups) {
      directTokens.push(...tokenList(text(input).slice(cursor, group.start)));
      cursor = group.end;
    }
    directTokens.push(...tokenList(text(input).slice(cursor)));
    return tokenIdentityError(opaqueTokens, directTokens.filter(token => !otherTokens.has(token)));
  }

  // An unchanged owned choice is already an exact inverse. Re-inverting its
  // display would reject intentional blank arms and unmaterialized calls.
  function foldUnchangedTargetSlots(sentence, templateRow, slots, input, rowLookup) {
    let value = text(input);
    const tokens = new Set();
    const targets = new Map(slots.map(slot => {
      const flow = slot.binding?.childBindings instanceof Map
        ? root.SorceryParaTranz?.flow || require('./40-flow.js') : null;
      const display = flow?.templateCompleteText({ ...sentence,
          context: { sourceExpression: slot.token }, sourceTemplate: slot.token, targetTemplate: slot.token,
          slotBindings: [{ ...slot.binding, sourceIndex: 0 }],
        });
      return [slot, text(display?.chinese || slot.targetExpression)];
    }));
    for (const slot of slots) {
      if (slot.binding?.literalBranches?.length
        || (slot.rows?.length && !slot.childBodies?.length && !hasNestedChoice(slot.expression))) continue;
      const target = targets.get(slot);
      if (!target || target === slot.token || !braceGroups(target).groups.length) continue;
      if (slots.some(other => other !== slot && targets.get(other) === target)) continue;
      const start = value.indexOf(target);
      if (start < 0 || value.indexOf(target, start + target.length) >= 0) continue;
      if (rowIdentity(slot.binding?.ownerBody) !== rowIdentity(templateRow)) continue;
      if ([...(slot.rows || []), ...slot.childBodies].some(member => {
        const matches = rowLookup.resolveAll(member);
        return matches.length !== 1 || rowIdentity(matches[0]) !== rowIdentity(member);
      })) return { error: diagnostics('ambiguous', 'unchanged choice members lack exact current occurrence identities') };
      value = value.slice(0, start) + slot.token + value.slice(start + target.length);
      tokens.add(slot.token);
    }
    return { value, tokens };
  }

  // Runtime references have no independent translation row. Keep their
  // source occurrence in the choice, but never borrow a neighbouring leaf.
  function runtimeLiteralOccurrences(slot, expected) {
    return new Set(expected.flatMap((value, index) => {
      const source = trim(value);
      const runtimeReference = /^\[[^\[\]\r\n]+\]$/.test(source)
        || /^(?:\s|<br\s*\/?>)*\{BuildingBlock:[^{}\r\n]+\}(?:\s|<br\s*\/?>)*$/i.test(source);
      return runtimeReference
        && !(slot.rows || []).some(row => leafLayout(source, row)) ? [index] : [];
    }));
  }

  function runtimeLiteralError(slot, expected, actual, occurrences) {
    for (const index of occurrences) {
      if (trim(actual[index]) !== trim(expected[index])) {
        return diagnostics('irreversible', 'runtime reference alternative changed', { token: slot.token, occurrence: index });
      }
    }
    return null;
  }

  function mapDirectAlternatives(slot, groupValue, assignedRows, excluded = new Set()) {
    const alternatives = splitAlternatives(groupValue);
    const directValues = alternatives
      .filter((_value, index) => !excluded.has(index))
      .filter(value => !braceGroups(value).groups.length && trim(value) && trim(value) !== '∅')
      .map(trim);
    const sourceDirect = splitAlternatives(slot.expression || '')
      .filter(value => !braceGroups(value).groups.length && trim(value) && trim(value) !== '∅')
      .map(normalizedText);
    const rows = (slot.rows || []).filter(row => {
      if (isTemplateRow(row)) return false;
      const original = normalizedText(rowValue(row, ['original', 'source']));
      return original && (!sourceDirect.length || sourceDirect.includes(original));
    });
    const updates = [];
    for (let index = 0; index < Math.min(directValues.length, rows.length); index += 1) {
      const row = rows[index];
      const identity = rowIdentity(row);
      const previousToken = assignedRows.get(identity);
      if (identity && previousToken && previousToken !== slot.token) return { error: diagnostics('ambiguous', 'one exact row occurrence matches multiple slots', { identity }) };
      if (identity) assignedRows.set(identity, slot.token);
      if (findExistingTranslation(row) !== directValues[index]) updates.push(makeUpdate(row, directValues[index]));
    }
    return { updates };
  }

  function occurrenceRow(rows, expectedValues, index, runtimeOccurrences = new Set()) {
    let rank = 0;
    for (let cursor = 0; cursor < index; cursor += 1) {
      if (trim(expectedValues[cursor]) && !runtimeOccurrences.has(cursor)) rank += 1;
    }
    return rows[rank] || null;
  }

  // Plain rows have no template root.  Keep this path deliberately narrow:
  // only an exact one-row sentence with no token or choice structure may write
  // directly to its own occurrence.
  function plainCompleteRowFor(sentence, rows, lookup = null) {
    if (sentence?.kind !== 'plain') return null;
    const members = Array.isArray(sentence.rows) ? sentence.rows : [];
    if (members.length !== 1) return null;
    const member = members[0];
    const hasExplicitUniverse = Array.isArray(rows);
    const universe = hasExplicitUniverse ? rows : [];
    const resolver = lookup || buildRowLookup(universe);
    const row = resolver.resolve(member) || member;
    if (!row || isTemplateRow(row) || !rowIdentity(row)) return null;
    const original = trim(rowValue(row, ['original', 'source']));
    const complete = trim(sentence.englishComplete || sentence.source || sentence.fullSentence
      || contextOf(sentence).fullSentence);
    if (!original || !complete || original !== complete) return null;
    if (tokenList(original).length || braceGroups(original).groups.length) return null;
    // If the row was cloned into the sentence, require exactly one matching
    // occurrence in the supplied universe before producing an update.
    const matches = universe.filter(candidate => sameRow(candidate, row));
    // A caller-provided API universe is the writeback authority.  An explicit
    // empty universe must not authorize a detached sentence member; only the
    // internal no-universe helper path may use the member itself.
    if (hasExplicitUniverse) return matches.length === 1 ? matches[0] : null;
    return row;
  }

  // A plain choice can own each of its non-empty physical branches. Only a single flat
  // choice with no fixed prose, nested choices, occurrence tokens, or runtime
  // references is eligible.  The row universe remains authoritative; cloned
  // sentence members must resolve to one and only one current API row.
  function leafChoiceSyntax(value) {
    const source = trim(value);
    if (!source || source === '∅') return false;
    if (tokenList(source).length) return true;
    // Runtime placeholders in source rows use square brackets.  A rootless
    // leaf mapper cannot preserve or validate their ownership, so keep them
    // read-only along with occurrence tokens.
    if (/\[[^\]\r\n]*\]/.test(source)) return true;
    const scan = braceGroups(source);
    return scan.unbalanced || scan.groups.length > 0;
  }

  function leafOnlyOptionDiagnostic(options) {
    const assignments = options?.assignments;
    const order = options?.rootTokenOrder;
    const hasAssignments = Array.isArray(assignments) ? assignments.length > 0 : assignments != null;
    const hasOrder = Array.isArray(order) ? order.length > 0 : order != null;
    if (!hasAssignments && !hasOrder) return null;
    return diagnostics('irreversible', 'rootless leaf group has no applicable ownership/order mapping', {
      unsupportedAssignments: hasAssignments,
      unsupportedRootTokenOrder: hasOrder,
    });
  }

  // UI eligibility usually needs only a few members from a large API file.
  // Collect their identity buckets in one current scan instead of indexing
  // every unrelated row. Do not cache the array: callers can replace/remove
  // rows or append duplicate occurrences without changing its identity.
  function leafChoiceRowLookup(universe, members) {
    const byId = new Map();
    const byKeyIndex = new Map();
    for (const member of members) {
      const id = rowId(member);
      if (id) byId.set(id, []);
      else {
        const key = rowKey(member);
        const index = rowIndex(member);
        if (key && index !== null) byKeyIndex.set(`${key}\u0000${index}`, []);
      }
    }
    for (const row of universe) {
      // The API's ordinary numeric/string id is the common path. Keep alias
      // and whitespace normalization compatible with buildRowLookup.
      const id = row?.id != null ? trim(row.id) || rowId(row) : rowId(row);
      const idBucket = byId.get(id);
      if (idBucket) idBucket.push(row);
      if (byKeyIndex.size) {
        const key = rowKey(row);
        const index = rowIndex(row);
        const bucket = key && index !== null ? byKeyIndex.get(`${key}\u0000${index}`) : null;
        if (bucket) bucket.push(row);
      }
    }
    return {
      resolveAll(member) {
        const id = rowId(member);
        const key = id ? '' : rowKey(member);
        const index = id ? null : rowIndex(member);
        const candidates = id ? byId.get(id)
          : key && index !== null ? byKeyIndex.get(`${key}\u0000${index}`) : null;
        return (candidates || []).filter(candidate => sameRow(candidate, member));
      },
    };
  }

  function plainChoiceRowsFor(sentence, rows, lookup = null) {
    if (sentence?.kind !== 'plain') return null;
    const members = Array.isArray(sentence.rows) ? sentence.rows : [];
    if (!members.length) return null;
    const rawSource = text(sentence.englishComplete || sentence.source || sentence.fullSentence
      || contextOf(sentence).fullSentence);
    const source = trim(rawSource);
    // Leading/trailing source text is fixed prose, even when it is whitespace.
    if (!source || rawSource !== source) return null;
    const scan = braceGroups(source);
    if (scan.unbalanced || scan.groups.length !== 1) return null;
    const group = scan.groups[0];
    if (group.start !== 0 || group.end !== source.length) return null;
    const expected = splitAlternatives(group.value);
    if (expected.length < 2 || expected.some(leafChoiceSyntax)) return null;
    const expectedRows = expected.map((value, index) => ({
      value: trim(value), index, empty: !trim(value) || trim(value) === '∅',
    })).filter(item => !item.empty);
    if (!expectedRows.length || members.length !== expectedRows.length) {
      return { error: diagnostics('ambiguous', 'plain choice branch rows are incomplete') };
    }
    const universe = Array.isArray(rows) ? rows : [];
    const resolver = lookup || leafChoiceRowLookup(universe, members);
    const usedMembers = new Set();
    const usedBranches = new Set();
    const branchRows = [];
    for (const member of members) {
      const memberIdentity = rowIdentity(member);
      if (!memberIdentity || usedMembers.has(memberIdentity)) {
        return { error: diagnostics('ambiguous', 'plain choice branch row identity is missing or duplicated') };
      }
      usedMembers.add(memberIdentity);
      const matches = resolver.resolveAll(member);
      if (matches.length !== 1) {
        return { error: diagnostics('ambiguous', 'plain choice branch does not resolve to one exact API row', {
          identity: memberIdentity, matches: matches.length,
        }) };
      }
      const row = matches[0];
      if (isTemplateRow(row) || !rowIdentity(row)) {
        return { error: diagnostics('ambiguous', 'plain choice branch resolved to an invalid API row', {
          identity: memberIdentity,
        }) };
      }
      const original = trim(rowValue(row, ['original', 'source']));
      const candidates = expectedRows.filter(item => !usedBranches.has(item.index)
        && item.value === original);
      if (candidates.length !== 1) {
        return { error: diagnostics('ambiguous', 'plain choice branch has no case-sensitive exact source row', {
          identity: memberIdentity, source: original,
        }) };
      }
      const expectedBranch = candidates[0];
      usedBranches.add(expectedBranch.index);
      branchRows.push({ row, index: expectedBranch.index });
    }
    if (usedBranches.size !== expectedRows.length) {
      return { error: diagnostics('ambiguous', 'plain choice branch rows are incomplete') };
    }
    const ordered = branchRows.sort((left, right) => left.index - right.index);
    return { rows: ordered, group, expected, source };
  }

  function exactLeafGroupAvailable(sentence, rows, lookup = null) {
    const mapping = plainChoiceRowsFor(sentence, rows, lookup);
    return Boolean(mapping && !mapping.error && mapping.rows?.length);
  }

  function mapPlainComplete(sentence, rows, input, lookup, options = {}) {
    const draft = (row, value) => {
      const baseline = rowValue(row, ['translation', 'translated', 'target']);
      const fallback = !text(baseline) && value === trim(rowValue(row, ['original', 'source']));
      return makeUpdate(row, fallback ? '' : value);
    };
    const plainRow = plainCompleteRowFor(sentence, rows, lookup);
    if (plainRow) return resultOk([draft(plainRow, text(input))]);
    const mapping = plainChoiceRowsFor(sentence, rows, lookup);
    if (!mapping) return null;
    if (mapping.error) return resultOk([], [mapping.error]);
    const unsupported = leafOnlyOptionDiagnostic(options);
    if (unsupported) return resultOk([], [unsupported]);
    const rawInput = text(input);
    const actualInput = trim(rawInput);
    if (!actualInput || rawInput !== actualInput) {
      return resultOk([], [diagnostics('irreversible', 'plain choice input cannot contain fixed text outside its only group')]);
    }
    const actualGroups = braceGroups(actualInput).groups;
    if (actualGroups.length !== 1 || actualGroups[0].start !== 0 || actualGroups[0].end !== actualInput.length) {
      return resultOk([], [diagnostics('irreversible', 'plain choice input must retain one balanced choice group')]);
    }
    const actual = splitAlternatives(actualGroups[0].value);
    const expected = mapping.expected;
    if (actual.length !== expected.length || actual.some(leafChoiceSyntax)) {
      return resultOk([], [diagnostics('irreversible', 'plain choice alternatives changed shape')]);
    }
    for (let index = 0; index < expected.length; index += 1) {
      const expectedEmpty = !trim(expected[index]) || trim(expected[index]) === '∅';
      const actualEmpty = !trim(actual[index]) || trim(actual[index]) === '∅';
      if (expectedEmpty !== actualEmpty) {
        return resultOk([], [diagnostics('irreversible', 'plain choice empty branches must remain empty', {
          branch: index,
        })]);
      }
    }
    return resultOk(mapping.rows.map(entry => draft(entry.row, trim(actual[entry.index]))));
  }

  function mapTemplate(sentence, rows, input, options = {}) {
    const rowLookup = options.__rowLookup || buildRowLookup(Array.isArray(rows) ? rows : sentenceRows(sentence, rows));
    const templateRow = templateRowFor(sentence, rows, rowLookup);
    if (!templateRow) return resultOk([], [diagnostics('missing-template', 'template row is unavailable')]);
    const slots = slotsOf(sentence);
    const opaque = sourceQualifiedOpaqueInput(sentence, templateRow, slots, input);
    if (opaque.error) return resultOk([], [opaque.error]);
    if (opaque.changed) input = opaque.value;
    const actual = tokenList(input);
    const expected = slots.map(slot => slot.token);
    // A tokenized template remains a cheap, exact root-only edit.  A complete
    // optional expression is deliberately routed through the structural
    // mapper below; this is what permits users to paste a Chinese `{...}`
    // sentence while editing the template column.
    // A token-only template edit is root-only by contract.  Once the input
    // also contains complete choice groups, however, it is a hybrid complete
    // sentence and must go through structural mapping so its leaves are
    // resolved as well.  Previously any remaining ⟦token⟧ short-circuited
    // this path and wrote the whole sentence into the template row.
    const tokenized = actual.length > 0;
    const hasCompleteChoices = braceGroups(input).groups.length > 0;
    if (tokenized && !hasCompleteChoices) {
      const error = tokenIdentityError(expected, actual);
      if (error) return resultOk([], [error]);
      return resultOk([makeUpdate(templateRow, input)]);
    }
    return mapComplete(sentence, rows, input, { ...options, templateMode: true, __rowLookup: rowLookup });
  }

  function mapComplete(sentence, rows, input, options = {}) {
    const rowLookup = options.__rowLookup || buildRowLookup(Array.isArray(rows) ? rows : sentenceRows(sentence, rows));
    const plainResult = mapPlainComplete(sentence, rows, input, rowLookup);
    if (plainResult) return plainResult;
    const templateRow = templateRowFor(sentence, rows, rowLookup);
    if (!templateRow) return resultOk([], [diagnostics('missing-template', 'template row is unavailable')]);
    const context = contextOf(sentence);
    // A source-side CJK slot expression is usually a copied translation.  It
    // has no lossless leaf identity, so never silently turn it into a fixed
    // zero-choice slot.  The root-only tokenized template editor remains
    // usable; complete-sentence mapping must stop here.
    if (context?.unsafeSlotTokens?.length) {
      return resultOk([], [diagnostics('unsafe-context', 'one or more source slot expressions contain translated text', {
        tokens: context.unsafeSlotTokens,
      })]);
    }
    const slots = slotsOf(sentence);
    const unsafeSlots = slots.filter(slot => slot?.__unsafeSourceExpression).map(slot => slot.token).filter(Boolean);
    if (unsafeSlots.length) {
      return resultOk([], [diagnostics('unsafe-context', 'one or more bound source slot expressions contain translated text', {
        tokens: unsafeSlots,
      })]);
    }
    // Complete and template editors show the same captured opaque call. Fold
    // only its exact SOURCE-qualified display before inverse mapping, so a
    // legal prefix edit is not rejected merely because it uses that display.
    const opaque = sourceQualifiedOpaqueInput(sentence, templateRow, slots, input);
    if (opaque.error) return resultOk([], [opaque.error]);
    input = opaque.value;
    const folded = foldUnchangedTargetSlots(sentence, templateRow, slots, input, rowLookup);
    if (folded.error) return resultOk([], [folded.error]);
    input = folded.value;
    if (!slots.length) {
      const owner = templateRow;
      return resultOk([makeUpdate(owner, trim(input))]);
    }
    // Self-bound opaque calls are dynamic even though they have no choices
    // or leaf rows.  Preserve their direct occurrences before any root or
    // leaf draft is produced, including when deleting the last template
    // token routes input here.  Tokens inside a choice belong to that child
    // structure and cannot replace an unconditional call on this root.
    const opaqueError = opaqueRuntimeTokenError(slots, input);
    if (opaqueError) return resultOk([], [opaqueError]);
    const choiceSlots = slots.filter(slot => !folded.tokens.has(slot.token) && !isOpaqueRuntimeSlot(slot)
      && braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
    // With no choice-bearing slots, all dynamic values are fixed or empty.
    // The complete sentence is therefore itself the reversible root payload:
    // no leaf occurrence needs to be guessed.  Keep grammar delimiters out of
    // this path so a user cannot accidentally introduce an unowned choice.
    if (!choiceSlots.length) {
      const scanned = braceGroups(input);
      if (scanned.unbalanced || scanned.groups.length) {
        return resultOk([], [diagnostics('irreversible', 'fixed/empty root input cannot introduce choice braces')]);
      }
      const skeleton = restoreMissingFixedSlotTokens(
        replaceFixedSlotLiterals(input, slots), slots, sentence?.templateTranslation || rowValue(templateRow, ['translation', 'translated']),
      );
      if (folded.tokens.size) {
        const error = tokenIdentityError(slots.map(slot => slot.token), tokenList(skeleton));
        if (error) return resultOk([], [error]);
      }
      return resultOk([makeUpdate(templateRow, skeleton)]);
    }
    // A complete sentence without any choice groups has lost the structural
    // delimiters needed to distinguish fixed text from leaves.  Never treat a
    // natural-language single-choice rendering as a safe writeback.
    if (!braceGroups(input).groups.length) {
      return resultOk([], [diagnostics('irreversible', 'single-choice complete text cannot be mapped back to slot occurrences')]);
    }
    const allRows = Array.isArray(rows) ? rows : sentenceRows(sentence, rows, rowLookup);
    const scanned = braceGroups(input);
    const currentTemplate = text(sentence?.templateTranslation || sentence?.slotTemplate
      || rowValue(templateRow, ['translation', 'translated']));
    const rootOwnerPath = ownerPathOf(sentence, 'root');
    const scopedAssignments = assignmentsForOwner(options.assignments, rootOwnerPath);
    // Only choice-bearing slots participate in group assignment.  Fixed-text
    // slots are represented by the surrounding skeleton and have no leaves;
    // including them here made their zero-arity shapes compete with real
    // groups, producing empty/incorrect assignment cards and rejecting valid
    // one-to-one mappings.  Keep the original slot objects (and their stable
    // occurrence refs) while filtering the candidate universe.
    const assignment = explicitGroupAssignment(scopedAssignments, scanned.groups, choiceSlots, rootOwnerPath)
      || assignGroups(input, scanned.groups, choiceSlots, currentTemplate, rootOwnerPath);
    if (!assignment.order) {
      return resultWithAssignmentChoices([], assignment.assignmentChoices || assignment.candidates, [assignmentFailure(
        scanned.groups, choiceSlots, assignment,
        { ownerPath: rootOwnerPath, templateIdentity: rowIdentity(templateRow),
          templateKey: rowKey(templateRow), templateRowIndex: rowIndex(templateRow) })]);
    }
    const orderedSlots = assignment.order;
    // Slots whose expression is fixed text (rather than a `{a|b}` choice) are
    // represented by the template row and intentionally have no leaf update.
    const assignedChoiceSlots = orderedSlots.filter(slot => braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
    if (scanned.unbalanced || scanned.groups.length !== assignedChoiceSlots.length) {
      return resultOk([], [diagnostics('irreversible', 'complete input must retain one balanced choice group per template slot', {
        expectedGroups: assignedChoiceSlots.length, actualGroups: scanned.groups.length,
      })]);
    }
    const ordered = assignedChoiceSlots;
    const updates = [];
    const skeletonParts = [];
    const assignedRows = new Map();
    let cursor = 0;
    for (let groupIndex = 0; groupIndex < scanned.groups.length; groupIndex += 1) {
      const group = scanned.groups[groupIndex];
      skeletonParts.push(text(input).slice(cursor, group.start));
      const slot = ordered[groupIndex];
      skeletonParts.push(slot.token);
      cursor = group.end;
      if (slot.binding?.literalBranches?.length) {
        const edit = Array.isArray(scopedAssignments) ? scopedAssignments[groupIndex] : null;
        const mapped = mapLiteralBranchSlot(templateRow, slot, allRows, group.value, assignedRows, edit?.texts || edit?.leafTexts,
          { ...options, __ownerStack: new Set([rowIdentity(templateRow)]), __inputOffset: group.start },
          `${rootOwnerPath}/slot:${slot.sourceIndex}`);
        if (!mapped.ok) return mapped;
        updates.push(...mapped.updates);
        continue;
      }
      if (slot.childBodies.length > 1) {
        const nested = mapNestedOwners(slot, group, groupIndex, rootOwnerPath, allRows, assignedRows, -1,
          { ...options, __ownerStack: new Set([rowIdentity(templateRow)]) }, templateRow);
        if (!nested.ok) return nested;
        updates.push(...nested.updates);
        continue;
      }
      if (slot.childBodies.length) {
        const alternatives = splitAlternatives(group.value);
        const nestedMatches = slot.childBodies.map((body, childIndex) => {
          const expectedShape = structuralShape(childExpandedSource(body));
          const expandedSource = normalizedText(childExpandedSource(body));
          const sourceAlternatives = splitAlternatives(slot.expression || '');
          const sourceIndex = sourceAlternatives.findIndex(value => normalizedText(value) === expandedSource);
          const optionIndex = sourceIndex >= 0 && sourceAlternatives.length === alternatives.length
            ? sourceIndex
            : alternatives.findIndex(value => structuralShape(value) === expectedShape);
          const option = optionIndex < 0 ? undefined : alternatives[optionIndex];
          return option === undefined ? null : { body, option, optionIndex, childIndex };
        }).filter(Boolean);
        const nestedChoices = nestedMatches.length > 1
          ? nestedAssignmentChoices(slot, nestedMatches, group, groupIndex, rootOwnerPath, slot.sourceIndex)
          : null;
        const selectedNested = explicitNestedAssignment(scopedAssignments, groupIndex, nestedChoices);
        if (nestedMatches.length > 1) {
          if (selectedNested) {
            const selectedIndex = nestedChoices.candidates.indexOf(selectedNested);
            if (selectedIndex >= 0) nestedMatches.splice(0, nestedMatches.length, nestedMatches[selectedIndex]);
          } else {
          return resultWithAssignmentChoices([], [nestedChoices], [diagnostics('ambiguous', 'nested child template matches multiple alternatives', {
            token: slot.token,
            assignmentCandidates: nestedChoices.candidates,
            assignmentChoices: [nestedChoices],
          })]);
          }
        }
        if (nestedMatches.length === 1) {
          const nestedResult = mapChildBody(nestedMatches[0].body, nestedMatches[0].option,
            allRows, assignedRows, 0, { ...options, __ownerStack: new Set([rowIdentity(templateRow)]),
              __currentText: slot.binding?.targetExpression
                ? splitAlternatives(slot.targetExpression)[nestedMatches[0].optionIndex] : undefined,
              __inputOffset: group.start
                + alternativeRanges(group.value)[nestedMatches[0].optionIndex].start },
            `${rootOwnerPath}/slot:${slot.sourceIndex}/child:${nestedMatches[0].childIndex}`);
          if (!nestedResult.ok) return nestedResult;
          updates.push(...nestedResult.updates);
          const direct = mapDirectAlternatives(slot, group.value, assignedRows,
            new Set([nestedMatches[0].optionIndex]));
          if (direct.error) return resultOk([], [direct.error]);
          updates.push(...direct.updates);
          continue;
        }
      }
      if (!slot.rows.length && !slot.childBodies.length && /\{[^{}]*\|[^{}]*\}/.test(slot.expression || '')
          && /\{[^{}]*\{/.test(slot.expression || '')) {
        const choice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], input, rootOwnerPath);
        return resultOk([], [diagnostics('ambiguous', 'nested child template has no unique direct leaf binding', {
          assignmentCandidates: choice.candidates,
          assignmentChoices: [{
            ...choice,
            candidates: choice.candidates.map(candidate => ({
              ...candidate,
              slotRef: `${candidate.slotRef}/nested-direct`,
              candidateRef: `nested-direct:${rootOwnerPath}:${groupIndex}`,
            })),
          }],
        })]);
      }
      const values = choiceLeaves(group.value);
      const assignmentEdit = Array.isArray(scopedAssignments)
        ? scopedAssignments[groupIndex] : null;
      const editedValues = assignmentEdit?.texts || assignmentEdit?.leafTexts;
      if (Array.isArray(editedValues)) editedValues.forEach((value, index) => {
        if (index < values.length && trim(value)) values[index] = text(value);
      });
      const expectedValues = choiceLeaves(slot.expression || slot.targetExpression);
      if (expectedValues.length !== values.length) {
        return resultOk([], [diagnostics('irreversible', 'choice alternative count changed; occurrence mapping is unsafe', {
          token: slot.token, expected: expectedValues.length, actual: values.length,
        })]);
      }
      const runtimeOccurrences = runtimeLiteralOccurrences(slot, expectedValues);
      const runtimeError = runtimeLiteralError(slot, expectedValues, values, runtimeOccurrences);
      if (runtimeError) return resultOk([], [runtimeError]);
      const ownerMapping = ownerApi && typeof ownerApi.assignLeafRows === 'function'
        && slot.rows.length && !slot.childBodies.length && !hasNestedChoice(slot.expression)
        ? ownedLeafMapping(templateRow, slot, allRows, assignedRows, rowLookup) : null;
      // The explicit binding is authoritative. Only discover rows when no
      // exact owner mapping exists, avoiding a duplicate full-file expansion.
      const candidates = ownerMapping ? [] : resolveRows(slot, allRows, sentence, rowLookup).filter(row => !isTemplateRow(row));
      const nonEmptyRows = candidates.filter(row => trim(rowValue(row, ['original', 'source'])));
      if (!ownerMapping && !nonEmptyRows.length && values.some((value, index) => trim(value) && !runtimeOccurrences.has(index))) {
        return resultOk([], [diagnostics('ambiguous', 'slot does not resolve to enough exact leaf occurrences', {
          token: slot.token, expected: values.length, candidates: nonEmptyRows.length,
        })]);
      }
      if (ownerMapping && expectedValues.some((value, index) => trim(value) && !runtimeOccurrences.has(index) && !ownerMapping[index])) {
        return resultOk([], [diagnostics('ambiguous', 'non-empty alternative has no uniquely owned row', {
          token: slot.token,
        })]);
      }
      for (let index = 0; index < values.length; index += 1) {
        if (!trim(expectedValues[index]) || runtimeOccurrences.has(index)) continue;
        const row = ownerMapping ? ownerMapping[index] : occurrenceRow(nonEmptyRows, expectedValues, index, runtimeOccurrences);
        if (!row) return resultOk([], [diagnostics('ambiguous', 'leaf occurrence cannot be resolved', { token: slot.token, occurrence: index })]);
        if (!ownerMapping && hasNestedChoice(slot.expression) && !leafLayout(expectedValues[index], row)) {
          return resultOk([], [diagnostics('ambiguous', 'nested source occurrence does not match its exact leaf layout', { token: slot.token, occurrence: index })]);
        }
        const identity = rowIdentity(row);
        const previousToken = assignedRows.get(identity);
        if (identity && previousToken && previousToken !== slot.token) {
          return resultOk([], [diagnostics('ambiguous', 'one exact row occurrence matches multiple slots', {
            token: slot.token, previousToken, identity,
          })]);
        }
        if (identity) assignedRows.set(identity, slot.token);
        const value = leafDraftValue(slot, row, values[index]);
        if (value === null) return resultOk([], [diagnostics('irreversible', 'source-owned leaf layout changed', { token: slot.token })]);
        // Keep every resolved occurrence in the draft result, including a
        // value equal to the current translation.  Callers can decide whether
        // unchanged rows should be persisted, while retaining this complete
        // occurrence mapping is important for duplicate source leaves.
        updates.push(makeUpdate(row, value));
      }
    }
    skeletonParts.push(text(input).slice(cursor));
    const skeleton = restoreMissingFixedSlotTokens(
      replaceFixedSlotLiterals(skeletonParts.join(''), slots), slots, currentTemplate,
    );
    const hasFixedSlotLiteral = slots.some(slot => {
      if (braceGroups(slot.expression || slot.targetExpression).groups.length) return false;
      const literal = trim(slot.targetExpression || slot.expression);
      return literal && literal !== '∅' && text(input).includes(literal);
    });
    // Keep a logical root draft when a direct fixed slot was supplied in the
    // complete sentence, even if canonical tokenization produces the same
    // persisted skeleton.  Callers may filter unchanged PUTs separately.
    if (skeleton !== currentTemplate || hasFixedSlotLiteral) updates.unshift(makeUpdate(templateRow, skeleton));
    const output = resultOk(updates);
    output.assignment = assignment;
    output.assignmentEvidence = assignment.candidates;
    output.assignmentChoices = assignment.assignmentChoices || assignment.candidates;
    output.slotCandidates = assignment.slotCandidates || slotCandidateSets(scanned.groups, choiceSlots,
      assignment.assignmentChoices || assignment.candidates, rootOwnerPath);
    return output;
  }

  function occurrenceAdmissionWithLookup(sentence, rows, lookup) {
    const denied = reason => ({ allowed: false, reason });
    if (!sentence || !Array.isArray(rows)) return denied('missing-canonical-rows');
    const references = [sentence.row, ...(sentence.rows || []), ...(sentence.consumedRows || []),
      ...(sentence.slotBindings || []).flatMap(slot => [...(slot.rows || []), ...(slot.childBodies || [])])]
      .filter(row => row && typeof row === 'object' && rowIdentity(row));
    const members = new Set();
    for (const reference of references) {
      const canonical = lookup.resolveAll(reference);
      if (canonical.length !== 1) return denied('ambiguous-current-occurrence');
      members.add(canonical[0]);
    }
    const owner = templateRowFor(sentence, rows, lookup);
    if (owner) {
      const canonical = lookup.resolveAll(owner);
      if (canonical.length !== 1) return denied('ambiguous-current-owner');
      members.add(canonical[0]);
    }
    const explicitOwner = [sentence.templateRow, sentence.rootRow, sentence.ownerRow,
      sentence.root, sentence.templateOwner].some(value => value != null);
    const plain = !owner && !explicitOwner && members.size === 1
      && !sentence.slotBindings?.length && plainCompleteRowFor(sentence, rows, lookup);
    if (plain) return { allowed: true };
    if (!owner && (explicitOwner || sentence.kind !== 'plain'))
      return denied('missing-exact-template-owner');
    if (!members.size) return denied('missing-current-owner');
    return { allowed: true };
  }

  function occurrenceAdmissionDiagnostic(admission) {
    const code = admission.reason === 'missing-exact-template-owner' ? 'missing-template' : 'ambiguous';
    return diagnostics(code,
      'current exact occurrence or template owner is unavailable', { reason: admission.reason });
  }

  function reverseMapInput(sentence, rows, inputText, inputMode = 'complete', options = {}) {
    const mode = trim(inputMode || 'complete').toLowerCase();
    const assignmentMode = ['full', 'compatible', 'simple'].includes(trim(options?.assignmentMode).toLowerCase())
      ? trim(options.assignmentMode).toLowerCase() : 'compatible';
    // Empty-alternative markers are interpreted by the owning choice mapper,
    // not erased from fixed prose, including whitespace and literal ∅.
    const input = text(inputText);
    if (!sentence || !Array.isArray(rows) || !input.trim()) {
      const result = resultOk([], [diagnostics('invalid-input', 'sentence, rows, and input text are required')]);
      result.assignmentMode = assignmentMode;
      return result;
    }
    let result;
    const rowLookup = buildRowLookup(rows);
    const mapperOptions = { ...options, __rowLookup: rowLookup };
    const currentTemplate = mode === 'template' || mode === 'complete'
      ? templateRowFor(sentence, rows, rowLookup) : null;
    const admission = occurrenceAdmissionWithLookup(sentence, rows, rowLookup);
    if (!admission.allowed) {
      const denied = resultOk([], [occurrenceAdmissionDiagnostic(admission)]);
      denied.assignmentMode = assignmentMode;
      return locateDiagnostics(denied, sentence, input, text(inputText));
    }
    const currentCompleteView = text(sentence.chineseComplete ?? sentence.translation ?? sentence.translated);
    // The exact editor snapshot is a pure no-op even when nested ownership is
    // intentionally unresolved. Do not demand a speculative reverse mapping
    // merely to preserve the already stored rows and review stages.
    const currentMembers = Array.isArray(sentence?.rows) ? sentence.rows : [];
    const exactMembersResolve = currentMembers.length > 0
      && currentMembers.every(member => rowLookup.resolveAll(member).length === 1);
    const exactNoopView = Boolean(currentTemplate && rowLookup.resolveAll(currentTemplate).length === 1
      && exactMembersResolve && (text(inputText) === currentCompleteView
        || (mode === 'template' && text(inputText) === text(rowValue(currentTemplate, ['translation', 'translated', 'target'])))));
    const scanned = braceGroups(input);
    const needsLeafMapping = options.assignments?.length || sentence.slotBindings?.some(slot =>
      slot.literalBranches?.some(branch => branch.segments.length > 1 || branch.segments.some(({row}) =>
        rowValue(row, ['translation', 'translated', 'target']) && sentence.fallback?.leaves?.includes(rowOriginal(row)))));
    if (exactNoopView && !needsLeafMapping) result = resultOk([]);
    else if (scanned.unbalanced) {
      const row = templateRowFor(sentence, rows);
      result = resultOk([], [diagnostics('irreversible', 'input has unbalanced braces', {
        summary: `括号错误 · ${scanned.errors.length} 处`, locations: scanned.errors,
        templateIdentity: rowIdentity(row), templateKey: rowKey(row),
      })]);
    }
    else if ((mode === 'template' || mode === 'complete')
        && exactLeafGroupAvailable(sentence, rows, rowLookup)) {
      // A plain choice writes only to its exact leaf occurrences.
      result = mapPlainComplete(sentence, rows, input, rowLookup, mapperOptions);
    }
    else if (mode === 'template') result = mapTemplate(sentence, rows, input, { ...mapperOptions, assignmentMode });
    else if (mode === 'complete') result = mapComplete(sentence, rows, input, { ...mapperOptions, assignmentMode });
    else result = resultOk([], [diagnostics('invalid-mode', `unsupported input mode: ${inputMode}`)]);
    // Keep the UI mode in the pure payload so callers can verify that the
    // selected editor contract (full/compatible/simple) reached writeback.
    if (result.ok) {
      const currentAdmission = occurrenceAdmissionWithLookup(sentence, rows, rowLookup);
      if (!currentAdmission.allowed) result = resultOk([], [occurrenceAdmissionDiagnostic(currentAdmission)]);
    }
    if (result.ok) {
      // An unchanged complete view can contain a source fallback for a
      // rejected author target. It is not an edit of that exact author row.
      const unchangedCompleteInput = mode === 'complete' && !options.assignments?.length
        && text(inputText) === text(sentence.chineseComplete ?? sentence.translation ?? sentence.translated);
      const canonicalUpdates = [];
      for (const update of result.updates || []) {
        const matches = rowLookup.resolveAll(update.row);
        if (matches.length !== 1) {
          result = resultOk([], [diagnostics('ambiguous', 'draft update does not resolve to one current API row', {
            identity: update.identity,
          })]);
          break;
        }
        const row = matches[0];
        const baseline = text(rowValue(row, ['translation', 'translated', 'target']));
        const next = text(update.translation ?? update.value);
        const original = text(rowValue(row, ['original', 'source']));
        // Complete views show source text for untranslated occurrences. Keep
        // that exact fallback empty until the user actually edits it.
        const unchangedFallback = baseline === '' && (next === original || next === original.trim());
        const canonicalUpdate = { ...update, row,
          ...(unchangedCompleteInput ? { translation: baseline, value: baseline }
            : unchangedFallback ? { translation: '', value: '' } : {}) };
        canonicalUpdates.push(canonicalUpdate);
      }
      if (result.ok) result.updates = canonicalUpdates;
    }
    result.assignmentMode = assignmentMode;
    return locateDiagnostics(result, sentence, input, text(inputText));
  }

  // Stable UI projection; hides row ids while making diffs and stale-row
  // conflicts explicit for the confirmation surface.
  function previewPlan(plan) {
    const updates = Array.isArray(plan?.updates) ? plan.updates : [];
    return updates.map((update, index) => {
      const row = update?.row || {};
      const current = text(row.translation ?? row.translated ?? '');
      const next = text(update.translation ?? update.value ?? '');
      const baseline = update?.baseline == null ? current : text(update.baseline);
      return {
        index: index + 1,
        source: text(row.original ?? row.source ?? ''), current, next,
        changed: current !== next,
        conflict: baseline !== current,
        status: baseline !== current ? 'conflict' : (current === next ? 'unchanged' : 'ready'),
      };
    });
  }

  function templateDiagnostic(item, index = 0) {
    const code = String(item?.code || item?.kind || '');
    const message = String(item?.message || item?.detail || '');
    const number = Number.isInteger(item?.templateIndex) ? item.templateIndex + 1 : index + 1;
    if (item?.summary) return `模板 ${number}：${item.summary}`;
    if (code === 'ambiguous' && /permutation|assignment|multiple.*(?:owner|template)/i.test(message)) {
      return `模板 ${number}：请确认槽位或子模板的对应关系`;
    }
    if (/nested|structure|brace|branch|choice|empty|topology/i.test(code + ' ' + message)) {
      return `模板 ${number}：嵌套或可选结构发生变化`;
    }
    return `模板 ${number}：原词条数据不完整`;
  }

  return {
    reverseMapInput,
    contextOf,
    normalizeEmptyMarkers,
    rowIdentity,
    sameRow,
    braceGroups,
    // Exposed for fixture-level verification; callers should treat these as
    // opaque identity records rather than reconstructing slot/group links
    // from array positions.
    assignmentChoiceForGroup,
    slotCandidateSets,
    previewPlan,
    templateDiagnostic,
    exactLeafGroupAvailable,
  };
});

/* ---- 50-ui-panel.js ---- */
// sorcery-paratranz-review:module=50-ui-panel
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const ROOT_ID = 'sorcery-paratranz-review';
  const STYLE_ID = `${ROOT_ID}-style`;
  const UI_KEY = '__sorceryParaTranzReviewUI';
  const LIFECYCLE_KEY = '__sorceryParaTranzReviewLifecycle';
  const FILE_CACHE_SIZE = 2;
  const translationOf = row => String(row?.translation ?? row?.translated ?? '');
  const fileIdOf = row => row?.fileId ?? row?.file_id ?? row?.__fileId ?? row?.file?.id;
  const pathname = location => location?.pathname || String(location?.href || location || '').replace(/^[^:]+:\/\/[^/]+/, '').split(/[?#]/, 1)[0];
  const projectFromLocation = location => Number(/^\/projects\/(\d+)(?:\/|$)/.exec(pathname(location))?.[1]) || null;
  const isStringsRoute = location => /^\/projects\/\d+\/strings(?:\/|$)/.test(pathname(location));
  const reviewVersion = () => String(namespace.bundle?.VERSION || '开发版');

  const styles = `
    #${ROOT_ID}{--pt-panel:#fff;--pt-ink:#242b38;--pt-muted:#536174;--pt-line:#d4dae3;--pt-accent:#2367b5;
      box-sizing:border-box;display:flex;flex-direction:column;flex:1 1 auto;min-height:0;height:100%;max-height:100%;
      color:var(--pt-ink);background:var(--pt-panel);font:14px/1.5 system-ui,sans-serif}
    #${ROOT_ID}[data-viewport-limited="true"]{max-height:calc(100dvh - 3rem)}
    #${ROOT_ID}[data-theme="dark"]{--pt-panel:#202631;--pt-ink:#edf1f9;--pt-muted:#bdc9da;--pt-line:#465269;--pt-accent:#92c6fc;color-scheme:dark}
    #${ROOT_ID} [hidden]{display:none!important}
    #${ROOT_ID} button:not(.pt-flow-control),#${ROOT_ID} input:not([data-flow-zoom]),#${ROOT_ID} select{font:inherit;color:inherit;background:var(--pt-panel);border:1px solid var(--pt-line);border-radius:4px;max-width:100%}
    #${ROOT_ID} button:not(.pt-flow-control){padding:.15rem .45rem;cursor:pointer;transition:background-color .12s,border-color .12s}
    #${ROOT_ID} button:not(:disabled):hover,#${ROOT_ID} button:focus-visible{border-color:var(--pt-accent)}
    #${ROOT_ID} button:disabled{opacity:.48;cursor:default}
    #${ROOT_ID} .pt-head{display:flex;align-items:center;gap:.4rem;padding:.4rem .6rem;border-bottom:1px solid var(--pt-line)}
    #${ROOT_ID} .pt-head strong{flex:1}
    #${ROOT_ID} .pt-body{flex:1;min-height:0;overflow:auto;overscroll-behavior:contain}
    #${ROOT_ID} .pt-card{padding:.55rem .7rem;border-bottom:1px solid var(--pt-line)}
    #${ROOT_ID} .pt-label{font-size:.82em;color:var(--pt-muted);margin-top:.25rem}
    #${ROOT_ID} .pt-source,#${ROOT_ID} .pt-translation{font-size:1.1em;white-space:pre-wrap;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-translation[contenteditable="true"]{border:1px solid var(--pt-line);border-radius:4px;padding:.25rem;min-height:1.5em}
    #${ROOT_ID} mark{background:transparent;color:inherit;border-bottom:2px solid var(--slot-color)}
    #${ROOT_ID} mark[role="button"]{cursor:pointer}
    #${ROOT_ID} mark.is-current-entry{background:color-mix(in srgb,var(--slot-color) 26%,transparent)}
    #${ROOT_ID} .pt-settings{overflow:auto;max-height:42dvh;padding:.55rem .7rem;border-bottom:1px solid var(--pt-line);transition:opacity .12s,transform .12s}
    #${ROOT_ID} .pt-settings section{display:flex;align-items:center;flex-wrap:wrap;gap:.4rem .65rem;margin-bottom:.55rem}
    #${ROOT_ID} .pt-settings strong{min-width:2em}
    #${ROOT_ID} [data-state="error"],#${ROOT_ID} [data-error="true"]{color:#b53832}
    #${ROOT_ID}[data-theme="dark"] [data-state="error"],#${ROOT_ID}[data-theme="dark"] [data-error="true"]{color:#ffaba6}
    #${ROOT_ID} [data-field="fallback-status"]:not(:empty){padding:.3rem .7rem;color:var(--pt-muted)}
    #${ROOT_ID} .pt-flow-tools{position:relative;z-index:6;overflow:visible;display:flex;flex:0 0 auto;flex-wrap:wrap;
      align-items:center;justify-content:space-between;gap:.4rem;padding:.35rem .6rem;border-bottom:1px solid var(--pt-line);background:var(--pt-panel)}
    #${ROOT_ID} .pt-flow-tools>div{display:contents}
    #${ROOT_ID} .pt-writeback-dialog{position:fixed;inset:0;z-index:1050;display:grid;place-items:center;background:#0006}
    #${ROOT_ID} .pt-writeback-dialog section[role="dialog"]{width:min(42rem,92vw);max-height:85vh;overflow:auto;
      background:var(--pt-panel);border:1px solid var(--pt-line);border-radius:8px;padding:1rem}
    #${ROOT_ID} .pt-writeback-dialog article{white-space:pre-wrap;padding:.5rem;border:1px solid var(--pt-line);margin:.4rem 0}
    #${ROOT_ID} .pt-preselection-ui{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:.5rem}
    #${ROOT_ID} .pt-preselection-ui>.pt-preselection-card{margin:0}
    #${ROOT_ID} .pt-preselection-card{display:flex;align-items:flex-start;gap:.6rem;touch-action:none;user-select:none;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-preselection-card[data-drop-target="true"]{border-color:var(--pt-accent)}
    #${ROOT_ID} .pt-preselection-card[data-dragging="true"]{opacity:.35}
    #${ROOT_ID} .pt-preselection-handle{cursor:grab}
    #${ROOT_ID} .pt-preselection-batch-heading,#${ROOT_ID} .pt-preselection-batch-progress,#${ROOT_ID} .pt-preselection-batch-nav,
    #${ROOT_ID} .pt-preselection-error,#${ROOT_ID} .pt-preselection-unmatched{grid-column:1/-1}
    #${ROOT_ID} .pt-preselection-source{color:var(--pt-muted);font-size:.9em}
    #${ROOT_ID} .pt-preselection-batch-nav{display:flex;justify-content:space-between}
    .sorcery-layout-resize-handle{position:absolute;top:0;bottom:0;right:var(--pt-sidebar-right-width,320px);width:6px;z-index:5;cursor:col-resize;touch-action:none}
    .sorcery-layout-resize-handle:hover,.sorcery-layout-resize-handle:focus-visible{background:#5086c2}
    @starting-style{#${ROOT_ID} .pt-settings{opacity:0;transform:translateY(-.2rem)}}
    @media(prefers-reduced-motion:reduce){#${ROOT_ID} button,#${ROOT_ID} .pt-settings{transition:none}}
  `;

  function themeOf(document, setting, view) {
    if (setting !== 'auto') return setting;
    for (const node of [document.documentElement, document.body]) {
      const theme = node?.dataset?.theme || node?.dataset?.bsTheme;
      if (theme === 'light' || theme === 'dark') return theme;
      const classes = String(node?.className || '').split(/\s+/);
      if (classes.includes('theme-dark') || classes.includes('dark')) return 'dark';
      if (classes.includes('theme-light') || classes.includes('light')) return 'light';
    }
    const body = document.body;
    const color = view?.getComputedStyle?.(body)?.backgroundColor || body?.style?.backgroundColor || '';
    const rgb = color.match(/^rgba?\(\s*([\d.%]+)[,\s]+([\d.%]+)[,\s]+([\d.%]+)(?:[,\s/]+([\d.%]+))?\s*\)$/i);
    if (!rgb) return 'light';
    const [red, green, blue] = rgb.slice(1, 4).map(value => parseFloat(value) * (value.endsWith('%') ? 2.55 : 1));
    const alpha = rgb[4] ? parseFloat(rgb[4]) / (rgb[4].endsWith('%') ? 100 : 1) : 1;
    const brightness = (0.2126 * red + 0.7152 * green + 0.0722 * blue) * alpha + 255 * (1 - alpha);
    return brightness < 128 ? 'dark' : 'light';
  }

  function findRow(index, query, core) {
    if (!index || !query) return null;
    if (index.rowPos?.has(query)) return query;
    const wanted = core.rowIdentity(query);
    const file = fileIdOf(query);
    const byId = wanted.id ? index.byId.get(wanted.id) : null;
    const values = byId || (wanted.key ? index.byKey.get(wanted.key) : index.keylessByOccurrence?.get(wanted.index));
    const matches = (Array.isArray(values) ? values : values ? [values] : []).filter(row => {
      const actual = core.rowIdentity(row);
      const otherFile = fileIdOf(row);
      if (file != null && otherFile != null && String(file) !== String(otherFile)) return false;
      if (wanted.id && actual.id && actual.id !== wanted.id) return false;
      if (wanted.key && actual.key !== wanted.key) return false;
      if (wanted.original && actual.original.trim() !== wanted.original.trim()) return false;
      if (wanted.index !== null && actual.index !== null && actual.index !== wanted.index) return false;
      return !wanted.route || !actual.route || core.routeKey(actual.route) === core.routeKey(wanted.route);
    });
    return matches.length === 1 ? matches[0] : null;
  }

  function flowSentenceOptions(sentence, complete = {}) {
    const template = sentence.kind === 'template';
    const sourceTemplate = sentence.sourceTemplate || sentence.row?.original || sentence.source;
    const targetTemplate = sentence.targetTemplate ?? sentence.templateTranslation ?? '';
    const source = template ? sourceTemplate : complete.english ?? sentence.englishComplete ?? sentence.source ?? '';
    const translation = template ? targetTemplate || source
      : complete.chinese ?? sentence.chineseComplete ?? sentence.translation ?? source;
    return { ...sentence, sentence, version: sentence.version, source, translation, context: sentence.context,
      slotBindings: sentence.slotBindings || [], sourceTemplate: template ? sourceTemplate : undefined,
      targetTemplate: template ? targetTemplate : undefined, currentRowOverlay: null };
  }

  // Keep shared row references when moving the current sentence to the pop-out.
  function packFlowSentence(sentence) {
    if (!sentence) return null;
    const rows = [];
    const refs = new Map();
    const context = value => value && typeof value === 'object' ? ({
      sourceExpression: value.sourceExpression, fullSentence: value.fullSentence, slotLabels: value.tokens,
      slots: value.slots?.map(slot => ({ label: slot.token, expression: slot.expression })),
    }) : value;
    const ref = row => {
      if (!row) return -1;
      if (!refs.has(row)) {
        const { id, key, original, index, route, physical } = namespace.core.rowIdentity(row);
        refs.set(row, rows.length);
        rows.push({ id, key, original, stage: row.stage, rowIndex: index ?? undefined, logicalRoute: route,
          __file: route || !fileIdOf(row) ? physical : '',
          __fileId: fileIdOf(row), translation: translationOf(row), context: context(row.context), __ptContext: context(row.__ptContext) });
      }
      return refs.get(row);
    };
    const pack = value => ({ kind: value.kind, version: value.version, source: value.source, translation: value.translation,
      displayTemplate: value.displayTemplate, opaqueDisplay: value.opaqueDisplay, expandedTarget: value.expandedTarget,
      englishComplete: value.englishComplete, chineseComplete: value.chineseComplete, sourceTemplate: value.sourceTemplate,
      targetTemplate: value.targetTemplate, context: context(value.context), row: ref(value.row), members: (value.rows || []).map(ref),
      slotBindings: (value.slotBindings || []).map(binding => ({ label: binding.token, sourceIndex: binding.sourceIndex,
        sourceExpression: binding.sourceExpression, targetExpression: binding.targetExpression, rows: (binding.rows || []).map(ref),
        children: (binding.childBodies || []).map(ref), paths: [...(binding.childBodyPaths || [])].map(([row, path]) => [ref(row), path]),
        targetPaths: [...(binding.childTargetBodyPaths || [])].map(([row, path]) => [ref(row), path]),
        bindings: [...(binding.childBindings || [])].map(([row, child]) => [ref(row), pack(child)]),
      })),
    });
    return { value: pack(sentence), rows };
  }

  function unpackFlowSentence(snapshot) {
    if (!snapshot?.value) return null;
    const context = value => value && typeof value === 'object' ? ({ ...value, tokens: value.slotLabels,
      slots: value.slots?.map(slot => ({ token: slot.label, expression: slot.expression })) }) : value;
    const rows = snapshot.rows.map(row => ({ ...row, context: context(row.context), __ptContext: context(row.__ptContext) }));
    const unpack = value => ({ ...value, context: context(value.context), row: rows[value.row], rows: value.members.map(index => rows[index]),
      slotBindings: value.slotBindings.map(binding => ({ token: binding.label, sourceIndex: binding.sourceIndex,
        sourceExpression: binding.sourceExpression, targetExpression: binding.targetExpression, rows: binding.rows.map(index => rows[index]),
        childBodies: binding.children.map(index => rows[index]), childBodyPaths: new Map(binding.paths.map(([index, path]) => [rows[index], path])),
        childTargetBodyPaths: new Map(binding.targetPaths.map(([index, path]) => [rows[index], path])),
        childBindings: new Map(binding.bindings.map(([index, child]) => [rows[index], unpack(child)])),
      })),
    });
    return unpack(snapshot.value);
  }

  function createUI(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc?.body || !doc.createElement) return null;
    const existing = win[UI_KEY];
    if (existing && !existing.destroyed) return existing;
    const deps = { ...namespace, ...options.deps };
    const { api, core, flow, layout, popout, routes, sentences, site } = deps;
    const settingsApi = namespace.uiSettings;
    const writebackApi = namespace.uiWriteback;
    const readOnly = Boolean(options.isPopoutChild);
    const settings = options.settings ? settingsApi.normalizeSettings(options.settings) : settingsApi.loadSettings();
    const host = options.host || doc.createElement('section');
    host.id = ROOT_ID;
    host.className = 'tab sorcery-review-tab';
    host.dataset.theme = themeOf(doc, settings.theme, win);
    if (!doc.getElementById?.(STYLE_ID)) {
      const style = doc.createElement('style');
      style.id = STYLE_ID;
      style.textContent = styles;
      (doc.head || doc.body).appendChild(style);
    }
    host.innerHTML = `<div class="pt-head"><strong>Sorcery校对</strong>
      <button type="button" data-action="manual-refresh" title="刷新当前文件" aria-label="刷新当前文件" aria-busy="false">↻</button>
      <button type="button" data-action="open-popout" aria-label="独立窗口">↗</button>
      <button type="button" data-action="settings" aria-label="设置" aria-expanded="false">⚙</button></div>
      ${settingsApi.markup}
      <div class="pt-flow-tools" data-field="flow-tools"><div data-field="flow-language-controls"></div><div data-field="flow-navigation-controls"></div></div>
      <div class="pt-body"><div data-field="fallback-status" role="status"></div>
      <div class="pt-card" role="group" aria-label="完整句对照">
        <section data-complete-language="english"><div class="pt-label">原文</div><div class="pt-source" data-field="sentence"></div></section>
        <section data-complete-language="chinese"><div class="pt-label">译文</div><div class="pt-translation" data-field="translation"
          role="textbox" aria-label="完整中文译文" aria-multiline="true" spellcheck="false"></div>${writebackApi.markup}</section>
      </div>
      <div class="pt-flow" data-field="flow"></div></div>`;
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const english = field('sentence');
    const chinese = field('translation');
    const graph = field('flow');
    const graphTools = field('flow-tools');
    const panelStatus = field('fallback-status');
    const body = host.querySelector('.pt-body');
    const state = { window: win, host, deps, settings, rows: [], fileCache: new Map(), activeRow: null, activeSentence: null,
      resolvedRow: null, loadedFile: null, loadingFile: null, requestSerial: 0, error: '', tokenStatus: '', destroyed: false };
    win[UI_KEY] = state;
    let entry = null;
    let request = null;
    let inventory = null;
    let stopCurrent = null;
    let observing = false;
    let lastRenderKey = null;
    let lastFlowSentence = null;
    let lastFlowMode = '';
    let complete = null;
    let targets = new WeakMap();
    let highlighted = [];
    let shownRow = null;
    let markNodes = new Map();
    let liveEdit = null;
    let layoutSession = null;
    let popoutChild = null;
    let publishedSentence = null;
    const activeFile = () => String(site?.currentFileId?.(win.location) ?? fileIdOf(state.activeRow) ?? state.loadedFile ?? '');
    const setStatus = () => {
      settingsController.setApiStatus(state.error || state.tokenStatus, state.error);
      const message = state.error || (state.loadingFile ? '正在读取当前文件…' : '');
      if (panelStatus && panelStatus.textContent !== message) panelStatus.textContent = message;
    };

    function navigate(row) {
      if (!row || readOnly) return;
      const canonical = findRow(entry?.fastIndex, row, core);
      if (!canonical) return;
      const fileId = String(fileIdOf(canonical) ?? activeFile());
      if (core.rowIdentity(canonical).id) {
        onCurrent(canonical, { optimistic: true });
        site?.navigateTo?.({ candidates: [canonical] }, { fileId, document: doc });
      } else {
        const position = core.rowIdentity(canonical).index ?? entry.fastIndex.rowPos.get(canonical);
        if (fileId === activeFile() && site?.clickVisibleString?.(null, doc, canonical)) return;
        if (position != null) site?.setQuery?.(win.location, { file: fileId, page: Math.floor(position / 100) + 1 });
      }
    }

    function paint(element, value, language) {
      if (!element) return;
      const model = state.flowController?.model;
      const leaves = model?.languageLeaves?.[language] || [];
      const chunks = [];
      let leafIndex = 0;
      function walk(node) {
        if (node.type === 'sequence') { node.children.forEach(walk); return; }
        if (node.type === 'choice' || node.type === 'branch') {
          const fence = node.type === 'branch' ? '{{' : '{';
          chunks.push(fence);
          node.options.forEach((branch, index) => { if (index) chunks.push('|'); walk(branch); });
          chunks.push(fence.replaceAll('{', '}'));
          return;
        }
        const leaf = leaves[leafIndex++];
        const text = node.type === 'token' ? `⟦${node.value}⟧` : String(node.value ?? '');
        chunks.push(leaf?.templateToken ? { text, leaf } : text);
      }
      if (model?.[language] && leaves.length) walk(model[language]);
      const rendered = chunks.map(chunk => typeof chunk === 'string' ? chunk : chunk.text).join('');
      if (!chunks.some(chunk => typeof chunk !== 'string') || rendered.trim() !== value.trim()) {
        element.textContent = value;
        return;
      }
      // The sentence retains the authored boundary whitespace even when its
      // flow template uses a different amount of padding.
      const keepBoundary = rendered === value;
      const start = keepBoundary ? 0 : rendered.length - rendered.trimStart().length;
      const end = keepBoundary ? rendered.length : rendered.trimEnd().length;
      let offset = 0;
      const nodes = chunks.map(chunk => {
        const raw = typeof chunk === 'string' ? chunk : chunk.text;
        const text = raw.slice(Math.max(start - offset, 0), Math.max(end - offset, 0));
        offset += raw.length;
        if (typeof chunk === 'string' || !text) return text;
        const { leaf } = chunk;
        const mark = doc.createElement('mark');
        mark.textContent = text;
        mark.dataset.slot = leaf.templateToken;
        mark.style.setProperty('--slot-color', leaf.templateColor || '#4b91d1');
        markNodes.set(`${language}:${leaf.path}`, mark);
        if (!readOnly && leaf.templateRows?.length === 1) {
          mark.tabIndex = 0;
          mark.setAttribute('role', 'button');
          mark.addEventListener('click', () => navigate(leaf.templateRows[0]));
          mark.addEventListener('keydown', event => {
            if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); navigate(leaf.templateRows[0]); }
          });
        }
        return mark;
      });
      if (keepBoundary) element.replaceChildren(...nodes);
      else element.replaceChildren(value.match(/^\s*/)[0], ...nodes, value.slice(value.trimEnd().length));
    }

    function highlight() {
      const { resolvedRow: row, activeSentence: sentence, flowController } = state;
      if (row && sentence && flowController?.model && !targets.has(row)) {
        targets.set(row, sentences.flowTargetForRow?.(sentence, row, flowController.model, sentence.rows, settings.flowLanguage));
      }
      const target = row && targets.get(row);
      state.flowController?.highlightCurrent?.(target?.paths || []);
      for (const mark of highlighted) mark.classList.toggle('is-current-entry', false);
      highlighted = (target?.paths || []).map(path => markNodes.get(path)).filter(Boolean);
      for (const mark of highlighted) mark.classList.toggle('is-current-entry', true);
    }

    function render() {
      if (state.destroyed) return;
      setStatus();
      const sentence = state.activeSentence;
      const viewChanged = lastRenderKey !== sentence || !complete;
      if (viewChanged) {
        targets = new WeakMap();
        lastRenderKey = sentence;
        complete = sentence ? sentences.completeSentenceView(sentence) : { english: '等待当前词条', chinese: '' };
        writeback.show(sentence, complete.chinese);
      }
      if (graph && graph.hidden === settings.flowEnabled) graph.hidden = !settings.flowEnabled;
      if (graphTools && graphTools.hidden === settings.flowEnabled) graphTools.hidden = !settings.flowEnabled;
      const theme = host.dataset.theme;
      const mode = core.compositeKey(settings.flowLanguage, theme);
      let flowChanged = false;
      if (graph && sentence && settings.flowEnabled && (lastFlowSentence !== sentence || lastFlowMode !== mode)) {
        const input = flowSentenceOptions(sentence, complete);
        const graphOptions = { mode: settings.flowLanguage, theme, externalVerticalScroll: true, externalScrollElement: body,
          languageControlsHost: field('flow-language-controls'), navigationControlsHost: field('flow-navigation-controls'),
          onModeChange(language) {
            if (settings.flowLanguage === language) return;
            if (readOnly) settings.flowLanguage = language;
            else Object.assign(settings, settingsApi.saveSettings({ ...settings, flowLanguage: language }));
            lastFlowMode = core.compositeKey(language, host.dataset.theme);
            targets = new WeakMap();
            highlight();
          },
          onSelect(_path, hit) {
            const row = sentences.rowsForFlowEntry?.(state.activeSentence, hit, state.activeSentence.rows)?.[0];
            navigate(row);
          },
        };
        try {
          if (state.flowController?.render) state.flowController.render({ ...input, ...graphOptions });
          else state.flowController = flow?.render?.(graph, input, graphOptions);
        } catch (_) {
          state.flowController?.destroy?.();
          state.flowController = null;
          graph.textContent = '流程图不可用';
        }
        lastFlowSentence = sentence;
        lastFlowMode = mode;
        targets = new WeakMap();
        flowChanged = true;
      } else if ((!sentence || !settings.flowEnabled) && state.flowController) {
        state.flowController.destroy?.();
        state.flowController = null;
        lastFlowSentence = null;
        targets = new WeakMap();
      }
      if (viewChanged || (flowChanged && !markNodes.size)) {
        markNodes = new Map();
        paint(english, complete.english, 'english');
        if (!writeback.editable) paint(chinese, complete.chinese, 'chinese');
      }
      if (viewChanged || shownRow !== state.resolvedRow || flowChanged) highlight();
      shownRow = state.resolvedRow;
      publishPopout();
    }

    function fallback(row) {
      return { kind: 'fallback', source: core.rowIdentity(row).original, translation: translationOf(row), row, rows: [row] };
    }

    function select() {
      const row = state.resolvedRow = findRow(entry?.fastIndex, state.activeRow, core);
      state.activeSentence = (row && sentences.rebuildCurrent(entry.rows, row, { fastIndex: entry.fastIndex }))
        || (state.activeRow ? fallback(state.activeRow) : null);
      render();
      writeback.applyDraft();
    }

    function patch(target, translation, fileEntry = entry, saved = false) {
      if (!fileEntry) return false;
      const row = findRow(fileEntry.fastIndex, target, core);
      if (!row) return false;
      if (saved) fileEntry.baselines.delete(row);
      else if (!fileEntry.baselines.has(row)) fileEntry.baselines.set(row, translationOf(row));
      return sentences.patchRowTranslation(fileEntry.fastIndex, row, translation);
    }

    function cancelRequest() {
      state.requestSerial++;
      request?.controller.abort();
      request = null;
      state.loadingFile = null;
      const button = action('manual-refresh');
      if (button) { button.disabled = false; button.setAttribute('aria-busy', 'false'); }
    }

    function useEntry(fileId, nextEntry) {
      state.fileCache.delete(nextEntry);
      state.fileCache.set(nextEntry, nextEntry);
      while (state.fileCache.size > FILE_CACHE_SIZE) state.fileCache.delete(state.fileCache.keys().next().value);
      entry = nextEntry;
      state.rows = entry.rows;
      state.loadedFile = fileId;
      state.loadingFile = null;
      state.error = '';
      if (liveEdit?.fileId === fileId) patch(liveEdit.row, liveEdit.translation);
      select();
    }

    async function loadFile(value, options = {}) {
      const fileId = String(value ?? '');
      if (!fileId || !api?.fileStrings || readOnly || state.destroyed) return { ok: false };
      if (!options.force && request?.fileId === fileId) return request.promise;
      cancelRequest();
      const cached = [...state.fileCache.values()].find(item => item.ids.has(fileId));
      if (!options.force && cached) { useEntry(fileId, cached); return { ok: true, rows: cached.rows }; }
      if (state.loadedFile !== fileId) { entry = null; state.rows = []; state.loadedFile = null; }
      const work = request = { fileId, controller: new AbortController() };
      const { signal } = work.controller;
      state.loadingFile = fileId;
      state.error = '';
      state.tokenStatus = '';
      const promise = work.promise = (async () => {
        try {
          if (!inventory || options.force) inventory = Promise.resolve(api.files?.()).catch(() => []);
          const fetchOptions = { signal, force: Boolean(options.force) };
          const first = api.fileStrings(fileId, fetchOptions);
          let group = [];
          const groupRows = inventory.then(files => {
            if (request !== work || state.destroyed || !routes) return first;
            group = routes.siblingFiles(files, fileId);
            return routes.loadFileGroup(api, fileId, first, files, { ...fetchOptions, siblings: group });
          });
          const [, rows] = await Promise.all([first, groupRows]);
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          if (!Array.isArray(rows)) throw new Error('无法读取当前文件');
          const ids = new Set([fileId, ...group.map(file => String(file.id ?? file.file_id ?? file.fileId))]);
          if (cached) state.fileCache.delete(cached);
          useEntry(fileId, { ids, rows, fastIndex: sentences.buildFastIndex(rows), baselines: new WeakMap() });
          return { ok: true, rows };
        } catch (error) {
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          state.loadingFile = null;
          state.error = error?.message || '无法读取当前文件';
          select();
          return { ok: false, error };
        } finally {
          if (request === work) request = null;
        }
      })();
      select();
      return promise;
    }

    function onCurrent(row, event = {}) {
      if (state.destroyed || readOnly || event.state === 'ambiguous') return;
      if (event.state === 'loading-file') { const file = activeFile(); if (file) void loadFile(file); return; }
      const previous = state.activeRow;
      state.activeRow = row;
      if (!core.sameRow(previous, row)) { liveEdit = null; writeback.selectionChanged(); }
      if (!row) { select(); return; }
      const file = activeFile();
      const live = typeof row.translation === 'string' || typeof row.translated === 'string';
      if (event.reason === 'editor-change' && live) liveEdit = { fileId: file, row, translation: translationOf(row) };
      if (file && file !== state.loadedFile) { void loadFile(file); return; }
      const resolved = findRow(entry?.fastIndex, row, core);
      if (liveEdit?.row === row && resolved) patch(resolved, liveEdit.translation);
      select();
    }

    function onSetting(key) {
      for (const language of ['english', 'chinese']) {
        const element = host.querySelector(`[data-complete-language="${language}"]`);
        if (element) element.hidden = !settings[language === 'english' ? 'showEnglishSentence' : 'showChineseSentence'];
      }
      host.dataset.theme = themeOf(doc, settings.theme, win);
      if (key === 'reverseMappingEnabled' || key === 'writebackSubmitMode') {
        writeback.hide();
        complete = null;
      }
      render();
    }

    const settingsController = settingsApi.mount({ host, window: win, document: doc, deps, settings, readOnly, onChange: onSetting,
      onTokenChange() {
        const file = activeFile();
        cancelRequest();
        inventory = null;
        entry = null;
        state.fileCache.clear();
        liveEdit = null;
        state.rows = [];
        state.loadedFile = null;
        if (file) void loadFile(file, { force: true });
        else select();
      },
    });
    const writeback = writebackApi.mount({ host, window: win, document: doc, deps, settings, readOnly,
      currentRow: () => entry?.ids.has(activeFile()) ? findRow(entry.fastIndex, state.activeRow, core) : null,
      resolveUpdateRow: row => findRow(entry?.fastIndex, row, core),
      baselineForRow: row => entry?.baselines.get(row) ?? translationOf(row),
      onSaved(update, result) {
        if (liveEdit && core.sameRow(liveEdit.row, update.row)) liveEdit = null;
        for (const cached of state.fileCache.values()) patch(update.row, result.translation, cached, true);
      },
      afterSave: select,
    });

    function stopLayout() {
      layoutSession?.controller?.destroy?.();
      layoutSession?.handle.remove?.();
      layoutSession = null;
    }

    function syncLayout() {
      if (readOnly || !layout?.createLayoutController || !layout.isSupportedLayout) return;
      const sidebar = doc.querySelector?.('.sidebar-right');
      const native = site?.currentEditorState?.(doc);
      const parentOf = node => node?.parentElement || node?.parentNode;
      const parent = parentOf(sidebar);
      let editor = native?.root;
      while (editor && editor !== parent && parentOf(editor) !== parent) editor = parentOf(editor);
      const compact = win.innerWidth > 0 && win.innerWidth < 1200;
      const sameColumns = layoutSession && layoutSession.sidebar === sidebar && layoutSession.editor === editor && layoutSession.parent === parent;
      const supported = () => !compact && layout.isSupportedLayout({ document: doc, editor, sidebar, container: parent });
      if (sameColumns && parentOf(layoutSession.handle) === parent && supported()) return;
      stopLayout();
      if (!supported()) return;
      const handle = doc.createElement('div');
      handle.className = 'sorcery-layout-resize-handle';
      handle.setAttribute('data-sorcery-layout-resize', 'true');
      handle.setAttribute('role', 'separator');
      handle.setAttribute('aria-label', '调整编辑器与校对栏宽度');
      handle.tabIndex = 0;
      parent.insertBefore(handle, sidebar);
      const controller = layout.createLayoutController({ document: doc, editor, sidebar, container: parent, handle, storage: settingsApi.storage,
        onInvalid: stopLayout,
      });
      if (controller) layoutSession = { sidebar, editor, parent, handle, controller };
      else handle.remove();
    }

    function begin() {
      if (observing || readOnly || state.destroyed) return;
      observing = true;
      stopCurrent = site?.subscribeCurrent?.(onCurrent, { document: doc })
        || site?.onSentenceChange?.(onCurrent, { document: doc, raw: true });
      syncLayout();
    }

    function publishPopout() {
      if (!popoutChild || popoutChild.destroyed) return;
      const row = state.resolvedRow || state.activeRow;
      const key = row ? core.rowIdentityKey(row) : null;
      if (publishedSentence !== state.activeSentence) {
        publishedSentence = state.activeSentence;
        popoutChild.stateFromParent(packFlowSentence(publishedSentence), key, settings);
      } else popoutChild.highlightFromParent(key, settings);
    }

    const popoutManager = readOnly ? null : popout?.createPopout?.({ window: win, document: doc, role: 'parent',
      onShellReady(childDocument, childHost, childWindow) {
        if (!childDocument?.body || !childHost || !childWindow) return;
        if (popoutChild?.window === childWindow && !popoutChild.destroyed) return;
        popoutChild?.destroy();
        popoutChild = createUI({ document: childDocument, host: childHost, window: childWindow, deps: { ...deps, api: null }, settings,
          standalone: true, isPopoutChild: true });
        publishedSentence = undefined;
        publishPopout();
      },
    });
    state.popoutManager = popoutManager;
    state.stateFromParent = (snapshot, key, viewSettings) => {
      if (!readOnly) return;
      state.activeSentence = unpackFlowSentence(snapshot);
      state.rows = state.activeSentence?.rows || [];
      state.popoutRows = new Map(state.rows.map(row => [core.rowIdentityKey(row), row]));
      state.highlightFromParent(key, viewSettings);
    };
    state.highlightFromParent = (key, viewSettings) => {
      if (!readOnly || state.destroyed) return;
      state.resolvedRow = state.popoutRows?.get(key) || state.activeSentence?.row;
      if (Object.keys(settings).some(name => settings[name] !== viewSettings[name])) {
        Object.assign(settings, viewSettings);
        onSetting();
      } else render();
    };
    action('open-popout')?.addEventListener('click', () => {
      if (!popoutManager?.open()) {
        state.error = '浏览器未能打开独立窗口。';
        setStatus();
      }
    });
    const refresh = action('manual-refresh');
    if (readOnly) {
      if (refresh) refresh.hidden = true;
      const button = action('open-popout');
      if (button) button.hidden = true;
    }
    refresh?.addEventListener('click', async () => {
      const file = activeFile();
      if (!file || refresh.disabled || readOnly) return;
      const pending = state.loadFile(file, { force: true, reason: 'manual-refresh' });
      const serial = state.requestSerial;
      refresh.disabled = true;
      refresh.setAttribute('aria-busy', 'true');
      state.tokenStatus = '正在刷新当前文件译文…';
      setStatus();
      try {
        const result = await pending;
        if (state.destroyed || serial !== state.requestSerial || activeFile() !== file) return;
        state.tokenStatus = result?.ok ? '已刷新当前文件译文。' : '';
        if (!result?.ok && !result?.cancelled) state.error ||= result?.error?.message || '刷新失败';
      } finally {
        if (!state.destroyed && serial === state.requestSerial) {
          refresh.disabled = false;
          refresh.setAttribute('aria-busy', 'false');
          setStatus();
        }
      }
    });

    state.render = render;
    state.onCurrent = onCurrent;
    state.loadFile = loadFile;
    state.syncLayout = syncLayout;
    state.syncTheme = () => onSetting('theme');
    const onExit = event => { if (!event?.persisted) state.destroy(); };
    state.destroy = () => {
      if (state.destroyed) return;
      state.destroyed = true;
      cancelRequest();
      if (typeof stopCurrent === 'function') stopCurrent();
      else stopCurrent?.disconnect?.();
      state.flowController?.destroy?.();
      settingsController.destroy();
      writeback.destroy();
      popoutChild?.destroy();
      popoutManager?.close?.();
      stopLayout();
      win.removeEventListener?.('pagehide', onExit);
      win.removeEventListener?.('resize', syncLayout);
      state.mountController?.destroy?.();
      host.remove?.();
      state.fileCache.clear();
      if (win[UI_KEY] === state) win[UI_KEY] = null;
    };
    win.addEventListener?.('pagehide', onExit);
    win.addEventListener?.('resize', syncLayout);
    state.mount = () => {
      if (state.destroyed || state.mountController) return state.mountController;
      if (!options.standalone && site?.mountPanel) {
        state.mountController = site.mountPanel({ document: doc, element: host, reference: options.reference, onShow: begin });
        if (!state.mountController && !options.host) { state.destroy(); return null; }
      }
      if (!state.mountController) {
        if (!options.host) doc.body.appendChild(host);
        host.dataset.viewportLimited = String(!site?.hasPanelHeight?.(host.parentElement || host.parentNode, doc));
        begin();
      }
      return state.mountController;
    };
    if (!options.deferMount) state.mount();
    onSetting();
    return state.destroyed ? null : state;
  }

  function autoMount(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    const existing = win[UI_KEY];
    if (projectFromLocation(win.location) !== 14173 || !isStringsRoute(win.location)) {
      existing?.destroy?.();
      return null;
    }
    if (!doc?.body) return null;
    const site = options.deps?.site || namespace.site;
    const sidebar = doc.querySelector?.('.sidebar-right');
    const connected = node => Boolean(node && (sidebar?.contains?.(node) ?? doc.body.contains?.(node) ?? node.isConnected));
    if (existing && !existing.destroyed) {
      if (connected(existing.host) && (!existing.mountController?.tab || connected(existing.mountController.tab))) {
        existing.syncLayout();
        existing.syncTheme();
        return existing;
      }
      existing.destroy();
    }
    const reference = site?.findTabReference?.(doc, sidebar);
    if (!reference) return null;
    return createUI({ ...options, document: doc, window: win, reference });
  }

  function installLifecycle(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc) return null;
    if (win[LIFECYCLE_KEY]) return win[LIFECYCLE_KEY];
    let queued = false;
    let destroyed = false;
    let observer = null;
    const history = win.history;
    const restoreHistory = [];
    const schedule = () => {
      if (queued || destroyed) return;
      queued = true;
      const enqueue = win.queueMicrotask || (callback => Promise.resolve().then(callback));
      enqueue(() => {
        queued = false;
        if (destroyed) return;
        if (projectFromLocation(win.location) !== 14173 || !isStringsRoute(win.location)) {
          observer?.disconnect();
          observer = null;
          autoMount({ ...options, document: doc, window: win });
          return;
        }
        if (!observer && doc.documentElement && win.MutationObserver) {
          observer = new win.MutationObserver(records => {
            const mounted = win[UI_KEY];
            const sidebar = mounted?.host?.closest?.('.sidebar-right');
            if (!mounted || !sidebar || !mounted.host.isConnected || mounted.mountController?.tab?.isConnected === false
              || records.some(record => record.type === 'attributes'
                && (record.target === doc.body || record.target === doc.documentElement))) schedule();
          });
          observer.observe(doc.documentElement, { childList: true, subtree: true, attributes: true,
            attributeFilter: ['class', 'role', 'data-theme', 'data-bs-theme'] });
          if (doc.body) observer.observe(doc.body, { attributes: true, attributeFilter: ['style'] });
        }
        autoMount({ ...options, document: doc, window: win });
      });
    };
    for (const name of ['pushState', 'replaceState']) {
      const original = history?.[name];
      if (typeof original !== 'function') continue;
      const wrapped = function (...args) { const result = original.apply(this, args); schedule(); return result; };
      history[name] = wrapped;
      restoreHistory.push(() => { if (history[name] === wrapped) history[name] = original; });
    }
    const events = ['popstate', 'hashchange'];
    for (const name of events) win.addEventListener?.(name, schedule);
    doc.addEventListener?.('DOMContentLoaded', schedule);
    doc.addEventListener?.('readystatechange', schedule);
    const lifecycle = { schedule, destroy() {
      destroyed = true;
      observer?.disconnect();
      for (const name of events) win.removeEventListener?.(name, schedule);
      doc.removeEventListener?.('DOMContentLoaded', schedule);
      doc.removeEventListener?.('readystatechange', schedule);
      restoreHistory.forEach(restore => restore());
      win[UI_KEY]?.destroy?.();
      if (win[LIFECYCLE_KEY] === lifecycle) win[LIFECYCLE_KEY] = null;
    } };
    win[LIFECYCLE_KEY] = lifecycle;
    schedule();
    return lifecycle;
  }

  const api = { ROOT_ID, createUI, autoMount, installLifecycle, reviewVersion, projectFromLocation, isStringsRoute,
    flowSentenceOptions, packFlowSentence, unpackFlowSentence };
  namespace.ui = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

/* ---- 51-ui-writeback.js ---- */
// sorcery-paratranz-review:module=51-ui-writeback
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const DRAFTS_KEY = 'sorcery-paratranz-writeback-drafts';
  const markup = `<div data-writeback-actions hidden>
    <button type="button" data-action="writeback-preview" disabled>预览写回</button>
  </div><div class="pt-writeback-dialog" data-field="writeback-dialog" hidden>
    <section role="dialog" aria-modal="true" aria-label="写回确认">
      <header>确认写回 <button type="button" data-action="writeback-close" aria-label="关闭">×</button></header>
      <div data-field="writeback-status" role="status"></div>
      <div data-field="writeback-assignments" hidden></div>
      <div data-field="writeback-preview"></div>
      <button type="button" data-action="writeback-apply" disabled>确认</button>
    </section>
  </div>`;

  const modeFor = sentence => sentence?.kind === 'template' ? 'template' : 'complete';
  const translationOf = row => String(row?.translation ?? row?.translated ?? '');
  const targetOf = update => String(update?.translation ?? update?.value ?? '');
  const idOf = update => Number(namespace.core.rowIdentity(update?.row).id || update?.id);

  async function writebackUpdates(api, updates, session, onSaved) {
    const ids = updates.map(idOf);
    if (ids.some(id => !Number.isSafeInteger(id) || id <= 0) || new Set(ids).size !== ids.length) {
      throw new Error('写回需要唯一的有效词条 ID');
    }
    if (updates.some(update => Number(update.row?.stage) === 5)) throw new Error('词条已审核，未提交译文。');
    const outcomes = [];
    for (let start = 0; start < updates.length; start += 3) {
      const batch = updates.slice(start, start + 3);
      const results = await Promise.allSettled(batch.map(async (update, offset) => {
        const id = ids[start + offset];
        const baseline = update.baseline ?? translationOf(update.row);
        const result = await api.saveStringAsCurrentUser({ id, baseline }, targetOf(update), session);
        if (!result?.writebackReceipt?.accountName) {
          throw Object.assign(new Error('服务器未确认修改账号，请刷新核对结果。'), { uncertain: true });
        }
        return result;
      }));
      for (const [offset, result] of results.entries()) {
        const update = batch[offset];
        outcomes.push({ update, ...result });
        if (result.status === 'fulfilled') onSaved?.(update, result.value);
      }
      if (results.some(result => result.status === 'rejected')) {
        for (const update of updates.slice(start + batch.length)) outcomes.push({ update, status: 'skipped' });
        break;
      }
    }
    return outcomes;
  }

  function fillTargetMatches(target, editor, core = namespace.core) {
    if (!target || !editor) return false;
    if (target === editor) return true;
    const a = core.rowIdentity(target);
    const b = core.rowIdentity(editor);
    const file = row => String(row.fileId ?? row.file_id ?? row.__fileId ?? row.file?.id ?? '');
    if (a.id && b.id && a.id !== b.id) return false;
    if (a.key && b.key && a.key !== b.key) return false;
    if (a.original && b.original && a.original.trim() !== b.original.trim()) return false;
    if (file(target) && file(editor) && file(target) !== file(editor)) return false;
    if (a.index !== null && b.index !== null && a.index !== b.index) return false;
    if (a.id && b.id) return true;
    return Boolean(a.key && b.key && a.original && b.original
      && (a.index === null || b.index !== null || file(target) && file(target) === file(editor)));
  }

  function mount({ host, window: win, document: doc, deps, settings, readOnly,
    currentRow, resolveUpdateRow, baselineForRow, onSaved, afterSave, onEditorMode }) {
    const { core, sentences, site, api, writeback, owner, assignmentUi } = deps;
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const editor = field('translation');
    const actions = host.querySelector('[data-writeback-actions]');
    const preview = action('writeback-preview');
    const apply = action('writeback-apply');
    const dialog = field('writeback-dialog');
    const details = field('writeback-preview');
    const assignmentHost = field('writeback-assignments');
    const status = field('writeback-status');
    const project = '14173';
    const storage = namespace.uiSettings.storage;
    let sentence = null;
    let complete = '';
    let draft = null;
    let plan = null;
    let cards = null;
    let confirmed = [];
    let composing = false;
    let submitting = false;
    let editable = false;
    let destroyed = false;
    let applied = null;
    let draftTimer = null;

    const setStatus = (message, state = '') => {
      if (status) { status.textContent = message; status.dataset.state = state; }
    };
    const hide = () => {
      if (dialog) dialog.hidden = true;
      cards?.destroy();
      cards = null;
      confirmed = [];
      plan = null;
    };
    const destroy = () => { destroyed = true; win.clearTimeout?.(draftTimer); hide(); };
    const scopedDrafts = () => storage.get(DRAFTS_KEY, {}) || {};
    const identity = row => {
      const { route, index, key, id, original } = core.rowIdentity(row);
      return core.compositeKey(route, index, key, /^\d+$/.test(id) ? id : '', original.replace(/\r\n?/g, '\n').trim());
    };

    function applyDraft(retry = true) {
      if (destroyed || readOnly || !settings.reverseMappingEnabled || settings.writebackSubmitMode !== 'draft') return;
      const row = currentRow();
      if (!row || Number(row.stage) === 5 || applied === row) return;
      const entry = scopedDrafts()[project]?.[identity(row)];
      if (typeof entry?.translation !== 'string') return;
      const native = site.currentEditorRow?.(doc) || site.currentEditorState?.(doc);
      if (!native?.control || !fillTargetMatches(row, native, core) || resolveUpdateRow(native) !== row) {
        if (retry && draftTimer === null) draftTimer = win.setTimeout?.(() => {
          draftTimer = null;
          applyDraft(false);
        }, 40) ?? null;
        return;
      }
      if (translationOf(native) !== entry.translation && translationOf(native) !== entry.current) return;
      applied = row;
      if (translationOf(native) === entry.translation) return;
      native.control.value = entry.translation;
      native.control.dispatchEvent(new win.Event('input', { bubbles: true }));
    }

    function show(nextSentence, chinese) {
      const previous = sentence;
      if (previous !== nextSentence || complete !== chinese) {
        const sameOwner = previous && nextSentence && core.sameRow(previous.row, nextSentence.row);
        if (!sameOwner || !composing) { draft = null; composing = false; }
        sentence = nextSentence;
        complete = chinese;
        if (!submitting) hide();
      }
      const enabled = Boolean(!readOnly && settings.reverseMappingEnabled && sentence && sentence.kind !== 'fallback');
      const rows = sentence?.rows || [];
      editable = Boolean(enabled && (sentence.kind !== 'template' || !owner?.rootTemplate
        || owner.rootTemplate(sentence, rows).available || writeback?.exactLeafGroupAvailable?.(sentence, rows)));
      if (actions) actions.hidden = !editable;
      if (editor) {
        editor.dataset.writebackEditor = String(editable);
        editor.setAttribute('contenteditable', String(editable));
        editor.setAttribute('aria-readonly', String(!editable));
        if (editable && !composing && editor.textContent !== (draft ?? complete)) editor.textContent = draft ?? complete;
      }
      if (preview) preview.disabled = !editable || composing || !(draft ?? complete).trim();
      onEditorMode?.(editable);
    }

    function readInput() {
      return String(editor?.innerText ?? editor?.textContent ?? '').replace(/\r\n?/g, '\n');
    }

    function compute(assignments = []) {
      const rows = sentence?.rows || [];
      const result = writeback.reverseMapInput(sentence, rows, draft ?? complete, modeFor(sentence), {
        assignmentMode: 'compatible', ...(assignments.length ? { assignments } : {}),
      });
      const pending = (result?.updates || []).filter(update => translationOf(update.row) !== targetOf(update));
      const updates = pending.map(update => {
        const row = resolveUpdateRow(update.row);
        return row ? { ...update, row, baseline: baselineForRow(row) } : null;
      });
      return { result, updates: updates.filter(Boolean), missing: updates.includes(null) };
    }

    function refreshPlan() {
      const assignments = cards?.valid ? cards.getAssignments() : [];
      const scopes = new Set(assignments.map(item => item.parentPath || ''));
      const accepted = [...confirmed.filter(item => !scopes.has(item.parentPath || '')), ...assignments];
      try {
        plan = compute(accepted);
      } catch (error) {
        if (apply) apply.disabled = true;
        setStatus(error?.message || '无法生成写回计划', 'error');
        return;
      }
      const { result, updates, missing } = plan;
      const blocked = missing || updates.some(update => Number(update.row.stage) === 5);
      const diagnostics = result?.diagnostics || [];
      const choices = result?.assignmentChoices || [];
      if (apply) apply.disabled = submitting || !result?.ok || !updates.length || blocked || diagnostics.length > 0;
      details?.replaceChildren();
      const display = writeback.previewPlan?.({ updates }) || [];
      for (const item of display) {
        if (!item.changed) continue;
        const card = doc.createElement('article');
        card.textContent = `${item.source}\n${item.current} → ${item.next}`;
        details?.appendChild(card);
      }
      const diagnostic = diagnostics.map((item, index) => item.summary || writeback.templateDiagnostic?.(item, index)).filter(Boolean).join('；');
      setStatus(blocked ? (missing ? '词条身份已变化，请重新预览。' : '词条已审核')
        : diagnostic || (updates.length ? '' : '没有需要写回的修改。'), blocked || diagnostics.length ? 'error' : '');
      if (!result?.ok && choices.length && !blocked && assignmentUi?.mountPreselectionCards) {
        const key = core.compositeKey(...choices.map(item => `${item.parentPath || ''}:${item.groupIndex ?? ''}`));
        if (assignments.length && cards?.choiceKey !== key) confirmed = accepted;
        if (!cards || cards.choiceKey !== key) {
          cards?.destroy();
          if (assignmentHost) assignmentHost.hidden = false;
          cards = assignmentUi.mountPreselectionCards(assignmentHost, choices, { document: doc, onChange: refreshPlan });
          cards.choiceKey = key;
        }
      } else if (result?.ok && assignments.length) confirmed = accepted;
    }

    function editorChanged() {
      if (composing || !editable || destroyed) return;
      draft = readInput();
      hide();
      preview.disabled = !draft.trim();
    }

    editor?.addEventListener('compositionstart', () => {
      if (!editable) return;
      composing = true;
      hide();
      if (preview) preview.disabled = true;
    });
    editor?.addEventListener('compositionend', () => { composing = false; editorChanged(); });
    editor?.addEventListener('input', event => { if (!event.isComposing) editorChanged(); });
    preview?.addEventListener('click', () => {
      if (!editable || composing || submitting || destroyed) return;
      hide();
      dialog.hidden = false;
      if (assignmentHost) assignmentHost.hidden = true;
      refreshPlan();
      apply?.focus?.();
    });
    action('writeback-close')?.addEventListener('click', hide);
    dialog?.addEventListener('keydown', event => { if (event.key === 'Escape') hide(); });
    apply?.addEventListener('click', async () => {
      if (!editable || !plan || apply.disabled || submitting || destroyed) return;
      refreshPlan();
      if (!plan || apply.disabled) return;
      const updates = plan.updates;
      if (settings.writebackSubmitMode === 'draft') {
        const store = scopedDrafts();
        const entries = { ...store[project] };
        for (const { row, ...update } of updates) {
          const key = identity(row);
          entries[key] = { identity: key, current: translationOf(row), translation: targetOf(update), savedAt: Date.now() };
        }
        storage.set(DRAFTS_KEY, { ...store, [project]: entries });
        hide();
        applied = null;
        applyDraft();
        return;
      }
      submitting = true;
      apply.disabled = true;
      setStatus('正在提交译文…');
      const account = site.currentUserIdentity?.(doc);
      const session = {
        requestAsCurrentUser: site.requestAsCurrentUser,
        currentUserIdentity() {
          const current = site.currentUserIdentity?.(doc);
          return account?.id != null && String(current?.id) === String(account.id) ? current : null;
        },
      };
      try {
        const outcomes = await writebackUpdates(api, updates, session, onSaved);
        if (destroyed) return;
        afterSave();
        const failures = outcomes.filter(item => item.status !== 'fulfilled');
        details?.replaceChildren();
        for (const [index, item] of outcomes.entries()) {
          const line = doc.createElement('p');
          const label = item.status === 'fulfilled' ? `已由 ${item.value.writebackReceipt.accountName} 更新`
            : item.status === 'skipped' ? '未提交' : item.reason?.message || '提交失败';
          line.textContent = `词条 ${index + 1}：${label}`;
          details?.appendChild(line);
        }
        setStatus(failures.length ? '部分词条尚未提交，请检查结果。' : '译文已更新。', failures.length ? 'error' : 'done');
      } catch (error) {
        if (!destroyed) setStatus(error?.message || '写回失败。', 'error');
      } finally {
        submitting = false;
        plan = null;
      }
    });

    return { show, hide, destroy, applyDraft, get editable() { return editable; },
      selectionChanged() { applied = null; if (!submitting) hide(); applyDraft(); } };
  }

  const api = { DRAFTS_KEY, markup, mount, fillTargetMatches, writebackUpdates };
  namespace.uiWriteback = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

/* ---- 52-ui-settings.js ---- */
// sorcery-paratranz-review:module=52-ui-settings
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const SETTINGS_KEY = 'sorcery-paratranz-settings';
  const DEFAULT = {
    theme: 'auto', showEnglishSentence: true, showChineseSentence: true,
    flowEnabled: true, flowLanguage: 'chinese', reverseMappingEnabled: false,
    writebackSubmitMode: 'draft', exportUntranslatedParts: false,
  };
  const getter = typeof GM_getValue === 'function' ? GM_getValue : root.GM_getValue;
  const setter = typeof GM_setValue === 'function' ? GM_setValue : root.GM_setValue;
  const storage = {
    get(key, fallback) {
      try { return getter?.(key, fallback) ?? fallback; } catch (_) { return fallback; }
    },
    set(key, value) {
      try { setter?.(key, value); } catch (_) { /* Settings remain available in this panel. */ }
    },
  };

  function normalizeSettings(value = {}) {
    const settings = { ...DEFAULT };
    for (const key of Object.keys(DEFAULT)) {
      if (typeof DEFAULT[key] === 'boolean' && value?.[key] != null) {
        settings[key] = [true, 'true', 1, '1'].includes(value[key]);
      }
    }
    if (['auto', 'light', 'dark'].includes(value?.theme)) settings.theme = value.theme;
    if (['english', 'chinese', 'bilingual'].includes(value?.flowLanguage)) settings.flowLanguage = value.flowLanguage;
    if (value?.writebackSubmitMode === 'api') settings.writebackSubmitMode = 'api';
    return settings;
  }

  function loadSettings() { return normalizeSettings(storage.get(SETTINGS_KEY, {})); }
  function saveSettings(value) {
    const settings = normalizeSettings(value);
    storage.set(SETTINGS_KEY, settings);
    return settings;
  }

  const markup = `<div class="pt-settings" data-field="settings" hidden>
    <section data-settings-group="sentence"><strong>阅读</strong>
      <label><input type="checkbox" data-setting="showEnglishSentence"> 原文</label>
      <label><input type="checkbox" data-setting="showChineseSentence"> 译文</label>
      <label><input type="checkbox" data-setting="flowEnabled"> 流程图</label>
      <label>主题 <select data-setting="theme"><option value="auto">跟随网站</option><option value="light">浅色</option><option value="dark">深色</option></select></label>
    </section>
    <section data-settings-group="writeback"><strong>写回</strong>
      <label><input type="checkbox" data-setting="reverseMappingEnabled"> 允许写回</label>
      <label>方式 <select data-setting="writebackSubmitMode"><option value="draft">译文框草稿</option><option value="api">当前账号直接提交</option></select></label>
    </section>
    <section data-settings-group="api"><strong>数据</strong>
      <label>Token <input type="password" data-token-input autocomplete="off" spellcheck="false"></label>
      <label><input type="checkbox" data-token-remember> 记住</label>
      <button type="button" data-action="save-token">保存</button><button type="button" data-action="clear-token">清除</button>
      <div data-field="api-status" role="status"></div>
    </section>
    <section data-settings-group="export"><strong>导出</strong>
      <label><input type="checkbox" data-setting="exportUntranslatedParts"> 另列未译片段</label>
      <button type="button" data-action="export-review">导出完整句</button>
      <button type="button" data-action="cancel-export" hidden>取消导出</button>
      <span data-field="export-status" role="status"></span>
    </section>
    <small data-field="review-version"></small>
  </div>`;

  async function runReviewExport(options) {
    const { api, exporter, window, ...rest } = options;
    if (!api?.token) throw new Error('请先保存 ParaTranz Token');
    if (typeof exporter?.exportAll !== 'function') throw new Error('完整句导出模块不可用');
    const directoryHandle = typeof window?.showDirectoryPicker === 'function'
      ? await window.showDirectoryPicker({ mode: 'readwrite' }) : null;
    return exporter.exportAll({ ...rest, api, directoryHandle });
  }

  function mount({ host, window: win, document: doc, deps, settings, onChange, onTokenChange, readOnly }) {
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const { api, reviewExport: exporter, sentences } = deps;
    const panel = field('settings');
    const toggle = action('settings');
    const token = host.querySelector('[data-token-input]');
    const remember = host.querySelector('[data-token-remember]');
    const status = field('api-status');
    const exportButton = action('export-review');
    const cancelButton = action('cancel-export');
    const exportStatus = field('export-status');
    const downloads = [];
    let request = null;
    let destroyed = false;
    const clearDownloads = () => {
      for (const link of downloads.splice(0)) {
        if (link.href?.startsWith('blob:')) win.URL?.revokeObjectURL?.(link.href);
        link.remove?.();
      }
    };
    const setExportStatus = (message, state = 'running') => {
      if (!exportStatus) return;
      exportStatus.textContent = message;
      exportStatus.dataset.state = state;
    };
    if (field('review-version')) field('review-version').textContent = `版本 ${namespace.ui.reviewVersion()}`;
    if (token && !readOnly) token.value = api?.token || '';
    if (remember) remember.checked = Boolean(token?.value);
    if (readOnly && toggle) toggle.hidden = true;
    toggle?.addEventListener('click', () => {
      panel.hidden = !panel.hidden;
      toggle.setAttribute('aria-expanded', String(!panel.hidden));
    });
    const controls = [...(panel?.querySelectorAll('[data-setting]') || [])];
    const syncControls = () => {
      for (const control of controls) {
        if (control.type === 'checkbox') control.checked = settings[control.dataset.setting];
        else control.value = settings[control.dataset.setting];
      }
    };
    const change = (key, value) => {
      Object.assign(settings, saveSettings({ ...settings, [key]: value }));
      syncControls();
      onChange(key);
    };
    syncControls();
    for (const control of controls) control.addEventListener('change', () => {
      change(control.dataset.setting, control.type === 'checkbox' ? control.checked : control.value);
    });
    action('save-token')?.addEventListener('click', () => {
      if (readOnly) return;
      if (!remember?.checked) api?.clearToken?.();
      api?.setToken?.(token?.value, Boolean(remember?.checked));
      if (token) token.value = api?.token || '';
      onTokenChange();
    });
    action('clear-token')?.addEventListener('click', () => {
      if (readOnly) return;
      api?.clearToken?.();
      if (token) token.value = '';
      if (remember) remember.checked = false;
      onTokenChange();
    });
    exportButton?.addEventListener('click', async () => {
      if (request || destroyed || readOnly) return;
      const controller = request = new AbortController();
      exportButton.disabled = true;
      if (cancelButton) cancelButton.hidden = false;
      clearDownloads();
      setExportStatus('正在准备导出…');
      try {
        const files = [];
        const result = await runReviewExport({ window: win, api, exporter, sentences,
          projectId: 14173, signal: controller.signal, exportUntranslatedParts: settings.exportUntranslatedParts,
          onProgress: progress => { if (!destroyed && !controller.signal.aborted) setExportStatus(progress.message); },
          download: (name, text) => files.push({ name, text }),
        });
        if (destroyed) return;
        if (controller.signal.aborted) { setExportStatus('已取消导出。', 'cancelled'); return; }
        const partial = Boolean(result.failures?.length) || result.status === 'PARTIAL';
        const destination = result.mode === 'directory' ? `已写入 ${result.directoryName}` : 'TXT 已准备，可点击下载';
        setExportStatus(partial ? `导出不完整。${destination}` : destination, partial ? 'partial' : 'done');
        for (const { name, text } of files) {
          const link = exporter.createDownloadLink?.(doc, win, name, text, exportStatus);
          if (link) downloads.push(link);
        }
      } catch (error) {
        if (destroyed) return;
        if (controller.signal.aborted || error?.name === 'AbortError') setExportStatus('已取消导出。', 'cancelled');
        else setExportStatus(`导出失败：${error?.message || error}`, 'error');
      } finally {
        request = null;
        if (!destroyed) {
          exportButton.disabled = false;
          if (cancelButton) cancelButton.hidden = true;
        }
      }
    });
    cancelButton?.addEventListener('click', () => request?.abort());
    return { change, setApiStatus(message, error) {
      if (status && status.textContent !== message) status.textContent = message;
      if (status && status.dataset.error !== String(Boolean(error))) status.dataset.error = String(Boolean(error));
    }, destroy() { destroyed = true; request?.abort(); clearDownloads(); } };
  }

  const api = { SETTINGS_KEY, DEFAULT, storage, normalizeSettings, loadSettings, saveSettings, runReviewExport, markup, mount };
  namespace.uiSettings = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
  if (root.document) namespace.ui?.installLifecycle();
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

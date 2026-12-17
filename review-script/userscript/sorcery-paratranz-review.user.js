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

(function (root) {
  'use strict';
  const VERSION = '0.4.24';
  const ns = root.SorceryParaTranz ||= {};
  ns.bundle = {
    VERSION,
    MODULE_FILES: ["15-core.js", "20-api.js", "25-routes.js", "28-topology-delta.js", "30-sentences.js", "40-flow.js", "45-site.js", "46-layout.js", "47-popout.js", "49-structured-edit.js", "50-ui-panel.js", "51-ui-writeback.js", "52-ui-settings.js"],
    mount: () => ns.ui.autoMount(),
    readToken: () => ns.core.readToken(),
    writeToken: value => ns.core.writeToken(value),
  };
  root.__SORCERY_PARATRANZ_REVIEW_RUNTIME__ = { version: VERSION };
  if (typeof unsafeWindow !== 'undefined' && unsafeWindow !== root) {
    unsafeWindow.__SORCERY_PARATRANZ_REVIEW_RUNTIME__ = { version: VERSION };
    unsafeWindow.SorceryParaTranz = { ui: { reviewVersion: () => VERSION } };
  }
  root.console?.info('[Sorcery ParaTranz] userscript loaded', VERSION);
})(globalThis);

/* ---- 15-core.js ---- */
// sorcery-paratranz-review:module=15-core
(function installCore() {
  'use strict';

  const TOKEN_KEY = 'sorcery-paratranz-token';
  const getGM = typeof GM_getValue === 'function' ? GM_getValue : globalThis.GM_getValue;
  const setGM = typeof GM_setValue === 'function' ? GM_setValue : globalThis.GM_setValue;
  const normalize = value => String(value ?? '').trim().replace(/^Bearer(?:\s+|$)/i, '').trim();
  const rowKey = row => row?.key ?? '';
  function sameRow(left, right) {
    const key = rowKey(left);
    return Boolean(key && key === rowKey(right)
      && (left.id == null || right.id == null || String(left.id) === String(right.id))
      && (left.original == null || right.original == null || left.original === right.original));
  }
  const storage = {
    get(key, fallback) {
      if (typeof getGM !== 'function') return fallback;
      const value = getGM(key, fallback);
      return value === undefined ? fallback : value;
    },
    set(key, value) {
      if (typeof setGM === 'function') setGM(key, value);
      return value;
    },
  };
  let token = normalize(storage.get(TOKEN_KEY, ''));
  const readToken = () => token;
  function writeToken(value) {
    token = normalize(value);
    return storage.set(TOKEN_KEY, token);
  }
  const api = { rowKey, sameRow, readToken, writeToken, storage };

  globalThis.SorceryParaTranz ||= {};
  globalThis.SorceryParaTranz.core = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})();

/* ---- 20-api.js ---- */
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

/* ---- 25-routes.js ---- */
// sorcery-paratranz-review:module=25-routes
(function installRoutes() {
  'use strict';

  const SHARD_RE = /^(.+)\.__ptpart-(\d+)-of-(\d+)\.json(?:\.json)?$/i;
  const pathOf = name => name.replace(/\\/g, '/').replace(/^\/+/, '');
  const isTemplate = key => key.endsWith('.__template__') || key.endsWith('.__body_template__');
  const OWNER_LABEL = '所属模板：';
  const SLOT_LABEL = '所属槽位：';

  function indexOriginals(templates) {
    const originals = new Map();
    for (const { key, original } of templates) {
      if (isTemplate(key)) originals.set(original, originals.has(original) ? null : key);
    }
    return originals;
  }

  function indexRows(rows, route) {
    const byKey = new Map();
    const templates = [];
    const declared = [];
    for (const row of rows) {
      const key = row.key;
      if (typeof key !== 'string' || !key) throw new Error('ParaTranz 词条键缺失。');
      byKey.set(key, row);
      if (key.endsWith('__')) templates.push(row);
      const ctx = row.context;
      if (ctx && ctx.charCodeAt(ctx.length - 1) === 0x27e7) declared.push(row);
    }
    if (byKey.size !== rows.length) throw new Error('ParaTranz 词条键重复。');

    const directChildrenByOwnerSlot = new Map();
    const ownerByKey = new Map();
    const prefix = route && route + '::';
    let templatesByOriginal;
    for (const row of declared) {
      const ctx = row.context;
      const slotLine = ctx.lastIndexOf('\n');
      if (slotLine < 0 || !ctx.startsWith(SLOT_LABEL, slotLine + 1)) continue;
      const ownerEnd = ctx[slotLine - 1] === '\r' ? slotLine - 1 : slotLine;
      const label = ctx.lastIndexOf(OWNER_LABEL, ownerEnd - OWNER_LABEL.length);
      if (label < 0 || (label > 0 && ctx.charCodeAt(label - 1) !== 10)) continue;
      const ownerStart = label + OWNER_LABEL.length;
      const token = ctx.slice(slotLine + 1 + SLOT_LABEL.length).trimStart();
      let ownerKey;
      if (prefix && ctx.startsWith(prefix, ownerStart)) {
        ownerKey = byKey.get(ctx.slice(ownerStart + prefix.length, ownerEnd))?.key;
        if (!ownerKey || !isTemplate(ownerKey)) continue;
      } else {
        const reference = ctx.slice(ownerStart, ownerEnd);
        const separator = reference.indexOf('::');
        if (separator > 0 && isTemplate(reference)) {
          if (prefix) continue;
          ownerKey = byKey.get(reference.slice(separator + 2))?.key;
        } else {
          templatesByOriginal ||= indexOriginals(templates);
          ownerKey = templatesByOriginal.get(reference);
        }
      }
      const key = row.key;
      if (!ownerKey || ownerKey === key) continue;
      ownerByKey.set(key, ownerKey);
      let slots = directChildrenByOwnerSlot.get(ownerKey);
      if (!slots) directChildrenByOwnerSlot.set(ownerKey, slots = new Map());
      const children = slots.get(token);
      if (children) children.push(row);
      else slots.set(token, [row]);
    }
    byKey.directChildrenByOwnerSlot = directChildrenByOwnerSlot;
    byKey.ownerByKey = ownerByKey;
    return byKey;
  }

  async function loadRoute(client, selectedId) {
    const files = await client.files();
    const selected = files.find(file => String(file.id) === String(selectedId));
    if (!selected) throw new Error(`ParaTranz 文件不存在：${selectedId}`);
    const path = pathOf(selected.name);
    const shard = SHARD_RE.exec(path);
    const read = async id => {
      const rows = await client.fileStrings(id);
      // Navigation uses the physical file ID, including for rows from sibling shards.
      for (const row of rows) row.fileId = id;
      return rows;
    };
    if (!shard) {
      const route = /\.(?:csv|json)\.json$/i.test(path) ? path : path + '.json';
      return { route, rowsByKey: indexRows(await read(selected.id), route) };
    }

    const route = shard[1] + '.json';
    const stem = shard[1].toLowerCase();
    const total = Number(shard[3]);
    const parts = new Map();
    for (const file of files) {
      const match = SHARD_RE.exec(pathOf(file.name));
      if (!match || Number(match[3]) !== total || match[1].toLowerCase() !== stem) continue;
      const part = Number(match[2]);
      if (!Number.isSafeInteger(total) || part < 1 || part > total || parts.has(part)) {
        throw new Error('ParaTranz 文件分片编号冲突。');
      }
      parts.set(part, file.id);
    }
    // A merge can retain its destination's numbered name. Read the parts still listed.
    const group = [...parts].sort(([left], [right]) => left - right);
    const rows = await Promise.all(group.map(([, id]) => read(id)));
    return { route, rowsByKey: indexRows([].concat(...rows), route) };
  }

  const api = { indexRows, loadRoute };
  globalThis.SorceryParaTranz ||= {};
  globalThis.SorceryParaTranz.routes = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})();

/* ---- 28-topology-delta.js ---- */
// sorcery-paratranz-review:module=28-topology-delta
(function (ns) {
  'use strict';
  const packed = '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';
  let pending;
  async function unpack() {
    const raw = atob(packed);
    const bytes = new Uint8Array(raw.length);
    for (let i = 0; i < raw.length; i++) bytes[i] = raw.charCodeAt(i);
    const stream = new DecompressionStream('gzip');
    const writer = stream.writable.getWriter();
    const reader = stream.readable.getReader();
    const writing = writer.write(bytes).then(() => writer.close());
    const decoder = new TextDecoder();
    let text = '';
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      text += decoder.decode(value, { stream: true });
    }
    await writing;
    return JSON.parse(text + decoder.decode());
  }
  ns.topologyDelta = { load: () => pending ||= unpack() };
})(globalThis.SorceryParaTranz ||= {});

/* ---- 30-sentences.js ---- */
// sorcery-paratranz-review:module=30-sentences
(function (ns) {
  'use strict';
  const { rowKey } = ns.core || require('./15-core.js');
  const isTemplate = key => key.endsWith('.__template__') || key.endsWith('.__body_template__');
  const operations = { cycle: 'cyc', random: 'rnd', sequence: 'seq', cyc: 'cyc', rnd: 'rnd', seq: 'seq' };
  const topologyByIndex = new WeakMap();

  function marker(row) {
    // Earlier segments of the extracted branch path belong to ancestors.
    return rowKey(row).match(/\.(cycle|cyc|random|rnd|sequence|seq|then|else|otherwise)(?:\.\d+){1,2}$/)?.[1];
  }
  function deriveOp(row, token, children = []) {
    const context = row.context || row.__ptContext?.context || '';
    const prefix = token + ' = ';
    const start = context.indexOf('\n' + prefix) + 1;
    const end = context.indexOf('\n', start);
    const expr = context.startsWith(prefix, start) ? context.slice(start + prefix.length, end < 0 ? undefined : end).trim() : '';
    if (expr.startsWith('{BuildingBlock:')) return 'bb:' + expr.slice(15, -1);
    if (expr.startsWith('[') && expr.endsWith(']')) return 'tag:' + expr.slice(1, -1);
    if (expr === 'doFuncs') return 'doFuncs';
    const first = children.length ? marker(children[0]) : undefined;
    if (operations[first]) return operations[first];
    if (first === 'then' || first === 'else' || first === 'otherwise') {
      const count = children.filter(child => marker(child) === 'then').length;
      return 'cond:' + count + (count === children.length && expr.endsWith('|∅}') ? '?' : '');
    }
    return 'seq';
  }

  function expand(key, suffix) {
    return suffix.startsWith('~') ? key.slice(0, key.lastIndexOf('.') + 1) + suffix.slice(1) : suffix;
  }
  function topologyFor(index, route, table) {
    const existing = topologyByIndex.get(index);
    if (existing && existing.route === route && existing.table === table) return existing;
    const owners = new Map();
    for (const key in table) {
      if (!index.has(key)) continue;
      for (const [, , refs] of table[key]) {
        if (refs) for (const ref of refs) owners.set(expand(key, ref), key);
      }
    }
    const topology = { route, table, owners, replaced: new Map(), nodes: new Map() };
    topologyByIndex.set(index, topology);
    return topology;
  }

  function scanParts(text) {
    const parts = [];
    let cursor = 0;
    while (true) {
      const start = text.indexOf('⟦', cursor);
      if (start < 0) break;
      const end = text.indexOf('⟧', start + 1);
      if (end < 0) break;
      parts.push(text.slice(cursor, start), text.slice(start, end + 1));
      cursor = end + 1;
    }
    parts.push(text.slice(cursor));
    return parts;
  }

  function defaultOwner(index, key, { table, replaced }) {
    const owner = index.ownerByKey.get(key);
    if (!owner) return;
    const entries = table?.[owner];
    if (!entries) return owner;
    let removed = replaced.get(owner);
    if (!removed) {
      removed = new Set();
      let source;
      const slots = index.directChildrenByOwnerSlot.get(owner);
      for (const [slotIndex, , refs] of entries) {
        if (!refs) continue;
        source ||= scanParts(index.get(owner).original);
        for (const row of slots?.get(source[slotIndex * 2 + 1]) || []) removed.add(rowKey(row));
      }
      replaced.set(owner, removed);
    }
    return removed.has(key) ? undefined : owner;
  }

  function makeSlot(row, slot, topology, bindings) {
    const { token, slotIndex, rows, override } = slot;
    const op = override ?? deriveOp(row, token, rows);
    const count = op.startsWith('cond:') ? parseInt(op.slice(5), 10) : -1;
    const leaves = [];
    const children = rows.map((child, i) => {
      const branchLabel = count < 0 ? String(i + 1) : i < count ? 'then' : 'otherwise';
      const node = topology.nodes.get(rowKey(child));
      if (node) return { kind: 'template', node, branchLabel };
      const leaf = { rowId: child.id, key: rowKey(child), original: child.original,
        translation: child.translation, stage: child.stage, branchLabel };
      const item = { kind: 'leaf', ...leaf };
      bindings.push({ child, leaf, item });
      leaves.push(leaf);
      return item;
    });
    return { kind: 'slot', token, slotIndex, op, children, leaves };
  }

  function translatedParts(translation, source, slots) {
    if (!translation) return source;
    const parts = scanParts(translation);
    if (parts.length !== source.length) return source;
    const used = new Set();
    for (let i = 1; i < parts.length; i += 2) {
      const token = parts[i];
      if (!slots.has(token) || used.has(token)) return source;
      used.add(token);
    }
    return parts;
  }

  function makeNode(index, rootRow, topology) {
    const key = rowKey(rootRow);
    const existing = topology.nodes.get(key);
    if (existing) return existing;
    const { original, id } = rootRow;
    const source = scanParts(original);
    const slots = new Map();
    const members = new Set([rootRow]);
    const entries = topology.table?.[key];
    const defaults = index.directChildrenByOwnerSlot.get(key);
    for (let i = 1; i < source.length; i += 2) {
      const token = source[i];
      const slotIndex = (i - 1) / 2;
      const entry = entries?.find(item => item[0] === slotIndex);
      const rows = entry?.[2] ? entry[2].map(ref => index.get(expand(key, ref))).filter(Boolean) : defaults?.get(token) || [];
      slots.set(token, { token, slotIndex, rows, override: entry?.[1] });
      for (const row of rows) {
        if (!isTemplate(rowKey(row))) members.add(row);
        else for (const member of makeNode(index, row, topology).rows) members.add(member);
      }
    }
    const bindings = [];
    let parts, lastTranslation;
    const node = { route: topology.route, rootRow, rows: [...members],
      get parts() {
        if (!parts) {
          for (const [token, slot] of slots) slots.set(token, makeSlot(rootRow, slot, topology, bindings));
        }
        for (const { child, leaf, item } of bindings) {
          leaf.translation = item.translation = child.translation;
          leaf.stage = item.stage = child.stage;
        }
        const translation = rootRow.translation;
        if (parts && lastTranslation === translation) return parts;
        const translated = translatedParts(translation, source, slots);
        const next = [];
        for (let i = 0; i < translated.length; i += 2) {
          const text = translated[i];
          const origText = source[i];
          if (text || origText) next.push({ kind: 'literal', text, origText, rowId: id });
          if (i + 1 < translated.length) next.push(slots.get(translated[i + 1]));
        }
        if (next.every(part => part.kind === 'slot')) next.unshift({ kind: 'literal', text: '', origText: '', rowId: id });
        lastTranslation = translation;
        parts = next;
        return parts;
      },
    };
    topology.nodes.set(key, node);
    return node;
  }

  function buildSentence(route, index, targetRow, delta) {
    const topology = topologyFor(index, route, delta?.d?.[route]);
    let key = rowKey(targetRow);
    while (true) {
      const owner = topology.owners.get(key) ?? defaultOwner(index, key, topology);
      if (owner == null) break;
      key = owner;
    }
    const rootRow = index.get(key) || targetRow;
    if (isTemplate(key)) return makeNode(index, rootRow, topology);
    const { original, translation, id } = rootRow;
    const literal = { kind: 'literal', text: translation || original, origText: original, rowId: id };
    return { route, rootRow, rows: [rootRow], parts: [literal] };
  }
  ns.sentences = { buildSentence, deriveOp };
  if (typeof module === 'object' && module.exports) module.exports = ns.sentences;
})(globalThis.SorceryParaTranz ||= {});

/* ---- 40-flow.js ---- */
// sorcery-paratranz-review:module=40-flow

(function installFlow(root, factory) {
  'use strict';
  const api = factory();
  const namespace = root.SorceryParaTranz ||= {};
  namespace.flow = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis, function createFlowApi() {
  'use strict';

  const text = value => value == null ? '' : String(value);
  const CARD_WIDTH = 220;
  const LINE_HEIGHT = 17;

  function wrapLabel(label) {
    const wrapped = [];
    let start = 0;
    for (;;) {
      const newline = label.indexOf('\n', start);
      let end = newline < 0 ? label.length : newline;
      if (newline > start && label.charCodeAt(end - 1) === 13) end--;
      let width = 0;
      for (let i = start; i < end; i++) {
        const code = label.charCodeAt(i);
        const advance = code > 0xff ? 15 : 10;
        if (width + advance > CARD_WIDTH - 24) {
          wrapped.push(label.slice(start, i));
          start = i;
          width = 0;
        }
        if (code >= 0xd800 && code <= 0xdbff && i + 1 < end) {
          const next = label.charCodeAt(i + 1);
          if (next >= 0xdc00 && next <= 0xdfff) i++;
        }
        width += advance;
      }
      wrapped.push(label.slice(start, end));
      if (newline < 0) return wrapped;
      start = newline + 1;
    }
  }

  function operationLabel(value) {
    const op = text(value);
    return /^cond:\d+(?:_then)?\?$/.test(op) ? `${op} ∅` : op;
  }

  function leafLabel(leaf) {
    const original = text(leaf.original);
    const translation = text(leaf.translation);
    const body = translation && translation !== original ? `${original}\n${translation}` : original || translation;
    return leaf.branchLabel ? `${leaf.branchLabel}\n${body}` : body || `行 ${text(leaf.rowId)}`;
  }

  function literalLabel(part) {
    const original = text(part.origText);
    const value = text(part.text);
    return original && value && original !== value ? `${original}\n${value}` : value || original || `行 ${text(part.rowId)}`;
  }

  function buildGraph(sentence) {
    const graph = {
      route: text(sentence.route),
      rootRow: sentence.rootRow,
      sentence,
      nodes: [],
      edges: [],
      nodeById: new Map(),
      highlighted: new Set(),
      highlightedRowId: null,
    };

    function addNode(data, parent, id) {
      const node = {
        ...data,
        id,
        kind: data.kind,
        label: text(data.label),
        rowId: data.rowId ?? null,
        parent: parent?.id || null,
        children: [],
        depth: parent ? parent.depth + 1 : 0,
      };
      graph.nodes.push(node);
      graph.nodeById.set(id, node);
      if (parent) {
        parent.children.push(node);
        graph.edges.push({ from: parent.id, to: id });
      }
      return node;
    }

    function addLeaf(child, parent, id) {
      return addNode({
        kind: 'leaf', rowId: child.rowId, key: text(child.key),
        original: text(child.original), translation: text(child.translation), stage: child.stage,
        branchLabel: text(child.branchLabel), label: leafLabel(child),
      }, parent, id);
    }

    function addTemplate(child, parent, id) {
      const label = text(child.branchLabel);
      const template = addNode({
        kind: 'template', rowId: child.node.rootRow.id, branchLabel: label, label: label || '模板',
      }, parent, id);
      child.node.parts.forEach((part, index) => addPart(part, template, `${id}.p${index}`));
    }

    function addSlot(part, parent, id) {
      const slot = addNode({
        kind: 'slot', token: text(part.token), slotIndex: part.slotIndex,
        op: text(part.op), label: [text(part.token), operationLabel(part.op)].filter(Boolean).join('\n'),
      }, parent, id);
      part.children.forEach((child, index) => {
        const childId = `${id}.c${index}`;
        if (child.kind === 'leaf') addLeaf(child, slot, childId);
        else addTemplate(child, slot, childId);
      });
      return slot;
    }

    function addPart(part, parent, id) {
      if (part.kind === 'literal') {
        return addNode({
          kind: 'literal', rowId: part.rowId, text: text(part.text), origText: text(part.origText),
          label: literalLabel(part),
        }, parent, id);
      }
      return addSlot(part, parent, id);
    }

    const root = addNode({ kind: 'root', rowId: graph.rootRow?.id, label: graph.route || '句子' }, null, 'root');
    sentence.parts.forEach((part, index) => addPart(part, root, `p${index}`));

    let nextY = 24;
    graph.width = 520;
    function place(node, depth) {
      node.depth = depth;
      node.x = 24 + depth * (CARD_WIDTH + 40);
      node.width = CARD_WIDTH;
      node.labelLines = wrapLabel(node.label);
      node.height = Math.max(48, node.labelLines.length * LINE_HEIGHT + 22);
      const top = nextY;
      node.children.forEach(child => place(child, depth + 1));
      const bottom = Math.max(nextY, top + node.height + 24);
      node.y = (top + bottom - 24 - node.height) / 2;
      nextY = bottom;
      graph.width = Math.max(graph.width, node.x + node.width + 24);
    }
    place(root, 0);
    graph.height = Math.max(140, nextY);
    return graph;
  }

  function highlight(graph, rowIdValue) {
    const active = new Set();
    const wanted = rowIdValue == null ? null : String(rowIdValue);
    graph.nodes.forEach(node => { node.highlighted = false; });
    if (wanted !== null) {
      graph.nodes.forEach(node => {
        if (node.rowId == null || String(node.rowId) !== wanted) return;
        let current = node;
        while (current) {
          if (active.has(current.id)) break;
          active.add(current.id);
          current = graph.nodeById.get(current.parent) || null;
        }
      });
    }
    graph.nodes.forEach(node => { node.highlighted = active.has(node.id); });
    graph.highlighted = active;
    graph.highlightedRowId = rowIdValue == null ? null : rowIdValue;
    return active;
  }

  function svgElement(documentLike, name) {
    return documentLike.createElementNS('http://www.w3.org/2000/svg', name);
  }

  function attr(node, name, value) {
    node.setAttribute(name, String(value));
  }

  function render(container, graph, onSelectRowId) {
    if (!container) throw new TypeError('flow container is required');
    const documentLike = container.ownerDocument || globalThis.document;
    if (!documentLike) throw new TypeError('flow document is required');
    const model = graph;
    const viewport = documentLike.createElement('div');
    viewport.className = 'pt-flow-viewport';
    viewport.style.overflow = 'auto';
    viewport.style.position = 'relative';
    const svg = svgElement(documentLike, 'svg');
    attr(svg, 'class', 'pt-flow-svg');
    attr(svg, 'role', 'group');
    attr(svg, 'aria-label', '句子流程图');
    attr(svg, 'viewBox', `0 0 ${model.width} ${model.height}`);
    const edgeLayer = svgElement(documentLike, 'g');
    attr(edgeLayer, 'class', 'flow-edges');
    const nodeLayer = svgElement(documentLike, 'g');
    attr(nodeLayer, 'class', 'flow-nodes');
    const nodeElements = new Map();
    const edgeElements = [];
    let scale = 1;
    let destroyed = false;

    model.edges.forEach(edge => {
      const from = model.nodeById.get(edge.from);
      const to = model.nodeById.get(edge.to);
      const path = svgElement(documentLike, 'path');
      const x1 = from.x + from.width;
      const y1 = from.y + from.height / 2;
      const x2 = to.x;
      const y2 = to.y + to.height / 2;
      const middle = x1 + Math.max(18, (x2 - x1) / 2);
      attr(path, 'class', 'flow-edge');
      attr(path, 'd', `M${x1},${y1} C${middle},${y1} ${middle},${y2} ${x2},${y2}`);
      edgeLayer.appendChild(path);
      edgeElements.push({ edge, element: path });
    });

    model.nodes.forEach(node => {
      const group = svgElement(documentLike, 'g');
      attr(group, 'class', 'pt-flow-node');
      attr(group, 'data-flow-node-id', node.id);
      attr(group, 'data-flow-kind', node.kind);
      if (node.rowId != null) attr(group, 'data-flow-row-id', node.rowId);
      attr(group, 'transform', `translate(${node.x},${node.y})`);
      const rect = svgElement(documentLike, 'rect');
      attr(rect, 'width', node.width); attr(rect, 'height', node.height); attr(rect, 'rx', 10);
      const label = svgElement(documentLike, 'text');
      attr(label, 'x', 12); attr(label, 'y', 22);
      node.labelLines.forEach((line, index) => {
        const span = svgElement(documentLike, 'tspan');
        attr(span, 'x', 12); attr(span, 'dy', index ? LINE_HEIGHT : 0);
        span.textContent = line;
        label.appendChild(span);
      });
      group.append(rect, label);
      if (node.rowId != null && onSelectRowId) {
        attr(group, 'role', 'button');
        attr(group, 'tabindex', 0);
        const select = event => {
          if (destroyed) return;
          event.preventDefault?.();
          event.stopPropagation?.();
          paint(highlight(model, node.rowId));
          onSelectRowId(node.rowId);
        };
        group.addEventListener('click', select);
        group.addEventListener('keydown', event => {
          if (event.key === 'Enter' || event.key === ' ') select(event);
        });
      }
      nodeLayer.appendChild(group);
      nodeElements.set(node.id, group);
    });
    svg.append(edgeLayer, nodeLayer);
    viewport.appendChild(svg);
    container.replaceChildren(viewport);

    const style = documentLike.createElement('style');
    style.dataset.flowStyle = 'true';
    style.textContent = `
      .pt-flow-viewport { width:100%; min-height:180px; max-height:100%; background:Canvas }
      .pt-flow .pt-flow-viewport { max-height:65dvh }
      .pt-flow-svg { display:block; max-width:none; font:13px system-ui,sans-serif; fill:CanvasText }
      .pt-flow-svg text { white-space:pre }
      .flow-edge { fill:none; stroke:#b7c1cc; stroke-width:2 }
      .pt-flow-node rect { fill:Canvas; stroke:#aeb8c3; stroke-width:1.2 }
      .pt-flow-node[data-flow-kind="slot"] rect { fill:color-mix(in srgb,Canvas 85%,#6b92c2); stroke:#6b92c2 }
      .pt-flow-node[data-flow-kind="root"] rect { fill:color-mix(in srgb,Canvas 85%,#698c83); stroke:#698c83 }
      .pt-flow-node[role="button"] { cursor:pointer }
      .pt-flow-node.is-highlighted rect, .pt-flow-node:focus-visible rect { stroke:#b66c00; stroke-width:2 }
      .pt-flow-node.is-highlighted rect { fill:color-mix(in srgb,Canvas 67%,#ffbc3f) }
      .pt-flow-node.is-dimmed { opacity:.35 }
      .flow-edge.is-highlighted { stroke:#b66c00; stroke-width:3 }
      .flow-edge.is-dimmed { opacity:.3 }
    `;
    documentLike.head?.appendChild(style);

    function paint(active = model.highlighted) {
      const hasHighlight = active.size > 0;
      nodeElements.forEach((element, id) => {
        element.classList.toggle('is-highlighted', active.has(id));
        element.classList.toggle('is-dimmed', hasHighlight && !active.has(id));
      });
      edgeElements.forEach(({ edge, element }) => {
        const selected = active.has(edge.from) && active.has(edge.to);
        element.classList.toggle('is-highlighted', selected);
        element.classList.toggle('is-dimmed', hasHighlight && !selected);
      });
    }

    function applyScale() {
      attr(svg, 'width', model.width * scale);
      attr(svg, 'height', model.height * scale);
      attr(svg, 'data-zoom', Math.round(scale * 100));
    }

    const onWheel = event => {
      if (!event.ctrlKey && !event.altKey) return;
      event.preventDefault?.();
      const delta = event.deltaY * (event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? viewport.clientHeight : 1);
      const next = Math.max(.5, Math.min(2.5, scale * Math.exp(-delta * .001)));
      if (next === scale) return;
      const rect = viewport.getBoundingClientRect();
      const x = event.clientX - rect.left;
      const y = event.clientY - rect.top;
      const ratio = next / scale;
      const left = (viewport.scrollLeft + x) * ratio - x;
      const top = (viewport.scrollTop + y) * ratio - y;
      scale = next;
      applyScale();
      viewport.scrollLeft = left;
      viewport.scrollTop = top;
    };
    viewport.addEventListener?.('wheel', onWheel, { passive: false });
    applyScale();
    paint();

    return {
      highlight(rowIdValue) {
        const active = highlight(model, rowIdValue);
        paint(active);
        return active;
      },
      destroy() {
        if (destroyed) return;
        destroyed = true;
        viewport.removeEventListener?.('wheel', onWheel);
        style.remove?.();
        viewport.remove();
      },
    };
  }

  return { buildGraph, highlight, render };
});

/* ---- 45-site.js ---- */
// sorcery-paratranz-review:module=45-site
(function installSite(root, factory) {
  'use strict';
  const api = factory(root);
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  namespace.site = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis, function createSite(global) {
  'use strict';

  const core = global.SorceryParaTranz?.core
    || (typeof require === 'function' ? require('./15-core.js') : {});
  const TAB_MARKER = 'sorcery-paratranz-review-tab';
  const MARKER = `data-${TAB_MARKER}`;
  const ORIGIN = 'https://paratranz.cn';
  const ROWS = '.string,[data-string-row],[role="row"],[role="listitem"]';
  const FILE_PARAMS = ['file', 'fileId', 'file_id'];

  const text = value => value == null ? '' : String(value);
  const number = value => /^\d+$/.test(text(value).trim()) ? Number(value) : null;
  const attr = (node, name) => text(node?.getAttribute?.(name) ?? node?.[name]);
  const classes = node => text(node?.className || attr(node, 'class')).split(/\s+/).filter(Boolean);
  const parent = node => node?.parentElement || node?.parentNode || null;
  const query = (root, selector) => root?.querySelector?.(selector) || null;
  const queryAll = (root, selector) => Array.from(root?.querySelectorAll?.(selector) || []);
  const documentLocation = doc => doc?.location || doc?.defaultView?.location || global.location;
  const pageWindow = doc => typeof unsafeWindow !== 'undefined' && unsafeWindow.document === doc
    ? unsafeWindow : doc?.defaultView || global;
  const semanticCurrent = node => classes(node).includes('active')
    || ['true', 'page'].includes(attr(node, 'aria-current'))
    || attr(node, 'aria-selected') === 'true' || attr(node, 'data-active') === 'true';

  function visible(node) {
    for (let current = node; current; current = parent(current)) {
      if (current.hidden || attr(current, 'aria-hidden') === 'true'
          || current.style?.display === 'none' || classes(current).includes('d-none')) return false;
    }
    return Boolean(node);
  }

  function locationUrl(locationLike = global.location) {
    const value = locationLike?.href
      || `${locationLike?.pathname || '/'}${locationLike?.search || ''}`;
    return new URL(value, ORIGIN);
  }

  function projectIdFromLocation(locationLike = global.location) {
    const url = locationUrl(locationLike);
    if (url.origin !== ORIGIN) return null;
    const match = url.pathname.match(/^\/projects\/(\d+)(?:\/|$)/);
    return number(match?.[1]);
  }

  function currentFileId(locationLike = global.location) {
    const params = locationUrl(locationLike).searchParams;
    for (const name of FILE_PARAMS) {
      const value = number(params.get(name));
      if (value != null) return value;
    }
    return null;
  }

  function rowId(row) {
    return number(row?.id ?? row?.stringId ?? row?.string_id ?? row?.['data-string-id']);
  }

  const elementId = node => number(attr(node, 'data-string-id') || attr(node, 'data-id') || attr(node, 'data-csv-id'));
  const elementKey = node => attr(node, 'data-key') || attr(node, 'data-string-key');
  const elementSource = node => node?.getAttribute('data-original') ?? node?.getAttribute('data-source') ?? undefined;
  const elementFile = node => number(attr(node, 'data-file-id') || attr(node, 'data-file'));

  function controlValue(node) {
    if (typeof node?.value === 'string') return node.value;
    return node.getAttribute('value') ?? text(node.textContent);
  }

  function rowFromElement(node, file, active = false) {
    const title = attr(node, 'title').replace(/\r\n?/g, '\n').split('\n');
    const key = elementKey(node) || title[0] || '';
    const original = elementSource(node) ?? title[1];
    const translation = node.getAttribute('data-translation') ?? title[2] ?? '';
    const id = elementId(node);
    const row = {
      key,
      original,
      source: original,
      translation,
      element: node,
      active,
    };
    if (id != null) row.id = id;
    const fileId = elementFile(node) ?? file;
    if (fileId != null) row.fileId = fileId;
    return row.key || row.id != null ? row : null;
  }

  function translationControl(root) {
    const controls = queryAll(root,
      'textarea.translation,textarea[name="translation"],textarea[data-field="translation"],textarea[data-translation],[contenteditable="true"][data-field="translation"]')
      .filter(visible);
    if (!controls.length) controls.push(...queryAll(root, 'textarea')
      .filter(node => visible(node) && !classes(node).includes('original')
        && !['original', 'source', 'context', 'comment'].includes(attr(node, 'data-field') || attr(node, 'name'))));
    return controls.find(node => node === root?.ownerDocument?.activeElement) || controls[0] || null;
  }

  function editorRow(documentLike) {
    const roots = queryAll(documentLike, '.editor,[data-string-editor],[data-editor],.string-editor').filter(visible);
    const location = documentLocation(documentLike);
    const file = currentFileId(location);
    const wantedId = number(locationUrl(location).searchParams.get('id'));
    let fallback = null;
    for (const root of roots) {
      const control = translationControl(root);
      if (!control) continue;
      const component = classes(root).includes('string-editor') ? root : query(root, '.string-editor');
      const viewModel = component?.__vue__;
      const item = viewModel?.item || viewModel?.value || {};
      const editor = control.closest?.('.editor-core')?.__vue__;
      const controlId = elementId(control) ?? number(editor?.tid);
      const itemId = number(item.id);
      const currentItem = controlId == null || itemId === controlId ? item : {};
      const id = controlId ?? itemId ?? elementId(root);
      const rootId = elementId(root);
      const rootMatches = rootId == null ? itemId == null || currentItem === item : rootId === id;
      const key = elementKey(control) || text(currentItem.key) || (rootMatches ? elementKey(root) : '');
      const original = elementSource(control) ?? currentItem.original ?? currentItem.source ?? editor?.original
        ?? (rootMatches ? elementSource(root) : undefined);
      const nativeFile = elementFile(control) ?? number(currentItem.fileId ?? currentItem.file_id
        ?? currentItem.file?.id ?? currentItem.file) ?? elementFile(root);
      if (file != null && nativeFile != null && file !== nativeFile) continue;
      if (!key && id == null) continue;
      const row = {
        key,
        original,
        source: original,
        translation: controlValue(control),
        control,
        root,
        element: root,
        active: true,
        authoritative: true,
      };
      if (id != null) row.id = id;
      const fileId = nativeFile ?? file;
      if (fileId != null) row.fileId = fileId;
      if (control === documentLike.activeElement || (wantedId != null && id === wantedId)) return row;
      fallback ||= row;
    }
    return fallback;
  }

  function currentStringRow(documentLike = global.document) {
    const native = editorRow(documentLike);
    if (native) return native;
    const file = currentFileId(documentLocation(documentLike));
    for (const node of queryAll(documentLike, ROWS)) {
      if (!semanticCurrent(node) || !visible(node)) continue;
      const row = rowFromElement(node, file, true);
      if (row && (file == null || row.fileId === file)) return row;
    }
    return null;
  }

  function click(node) {
    if (typeof node?.click !== 'function') return false;
    node.click();
    return true;
  }

  function observeCurrent(options = {}) {
    const documentLike = options.document || global.document;
    const view = pageWindow(documentLike);
    const onChange = typeof options.onChange === 'function' ? options.onChange : () => {};
    let stopped = false;
    let queued = false;

    const emit = () => {
      queued = false;
      if (!stopped) onChange(currentStringRow(documentLike));
    };
    const schedule = () => {
      if (queued || stopped) return;
      queued = true;
      const enqueue = view.queueMicrotask || global.queueMicrotask;
      if (enqueue) enqueue.call(view, emit);
      else Promise.resolve().then(emit);
    };

    const Observer = options.MutationObserver || view.MutationObserver || global.MutationObserver;
    const inReview = node => {
      for (let current = node; current; current = parent(current)) {
        const marker = attr(current, MARKER);
        if (marker === 'panel' || marker === 'tab') return true;
      }
      return false;
    };
    const observer = Observer && documentLike ? new Observer(records => {
      if (records.some(record => !inReview(record.target))) schedule();
    }) : null;
    observer?.observe?.(documentLike.documentElement || documentLike.body, {
      childList: true,
      subtree: true,
      attributes: true,
      attributeFilter: ['class', 'hidden', 'title', 'data-key', 'data-string-key', 'data-id', 'data-string-id',
        'data-csv-id', 'data-file-id', 'data-file', 'data-active', 'data-original', 'data-source', 'data-translation',
        'aria-current', 'aria-selected', 'aria-hidden'],
    });

    const events = ['click', 'input', 'change', 'compositionend'];
    const onPageEvent = event => { if (!inReview(event.target)) schedule(); };
    for (const name of events) documentLike?.addEventListener?.(name, onPageEvent, true);

    const restoreHistory = [];
    for (const name of ['pushState', 'replaceState']) {
      const original = view.history?.[name];
      if (typeof original !== 'function') continue;
      const wrapped = function (...args) {
        const result = original.apply(this, args);
        schedule();
        return result;
      };
      view.history[name] = wrapped;
      restoreHistory.push(() => {
        if (view.history[name] === wrapped) view.history[name] = original;
      });
    }
    for (const name of ['popstate', 'hashchange']) view.addEventListener?.(name, schedule);

    schedule();
    return () => {
      stopped = true;
      observer?.disconnect?.();
      for (const name of events) documentLike?.removeEventListener?.(name, onPageEvent, true);
      for (const name of ['popstate', 'hashchange']) view.removeEventListener?.(name, schedule);
      restoreHistory.forEach(restore => restore());
    };
  }

  function findTabReference(documentLike = global.document, sidebar) {
    const shell = sidebar === undefined ? query(documentLike, '.sidebar-right') : sidebar;
    if (!shell) return null;
    const labels = /^(history|histories|glossary|terminology|comment|comments|历史|历史记录|术语|注释|评论)$/i;
    return queryAll(shell, '[role="tab"],.nav-link,button,a,[role="button"]')
      .find(node => labels.test(text(node.textContent).trim() || attr(node, 'aria-label').trim())) || null;
  }

  function panelParent(documentLike, reference, sidebar) {
    const controlled = attr(reference, 'aria-controls') || attr(reference, 'data-target')
      || attr(reference, 'href').match(/^#(.+)/)?.[1];
    if (controlled) {
      const panel = documentLike?.getElementById?.(controlled.replace(/^#/, ''));
      if (panel && (!sidebar || contains(sidebar, panel))) {
        return panel.matches('.tab-content,.tabs,.ant-tabs-content') ? panel : parent(panel);
      }
    }
    return parent(query(sidebar, '[role="tabpanel"],.tab-pane,.ant-tabs-tabpane'))
      || query(sidebar, '.tab-content,.tabs,.ant-tabs-content');
  }

  function contains(ancestor, node) {
    for (let current = node; current; current = parent(current)) {
      if (current === ancestor) return true;
    }
    return false;
  }

  function mountPanel(options = {}) {
    const documentLike = options.document || global.document;
    if (!documentLike?.createElement) return null;
    const sidebar = query(documentLike, '.sidebar-right');
    const reference = options.reference || findTabReference(documentLike, sidebar);
    if (!reference || (sidebar && !contains(sidebar, reference))) return null;

    const source = parent(reference);
    const wrapper = source?.tagName?.toLowerCase() === 'li' || attr(source, 'role') === 'presentation'
      ? source.cloneNode(false) : null;
    const tab = reference.cloneNode(false);
    if (wrapper) {
      wrapper.removeAttribute('id');
      wrapper.appendChild(tab);
    }
    for (const name of ['href', 'data-toggle', 'data-bs-toggle', 'data-target', 'data-bs-target']) {
      tab.removeAttribute(name);
    }
    tab.setAttribute('id', `${TAB_MARKER}-button`);
    tab.textContent = options.label || 'Sorcery校对';
    tab.type = 'button';
    tab.setAttribute('role', 'tab');
    tab.setAttribute('tabindex', '0');
    tab.setAttribute(MARKER, 'tab');

    const panel = options.element || documentLike.createElement('section');
    const tabParent = wrapper ? parent(source) : source;
    const contentParent = options.panelParent || panelParent(documentLike, reference, sidebar);
    if (!tabParent || !contentParent || contains(contentParent, tabParent)
        || (sidebar && !contains(sidebar, contentParent))) return null;

    const panelId = attr(panel, 'id') || `${TAB_MARKER}-panel`;
    panel.setAttribute('id', panelId);
    panel.setAttribute('role', 'tabpanel');
    panel.setAttribute('aria-labelledby', attr(tab, 'id'));
    panel.setAttribute(MARKER, 'panel');
    tab.setAttribute('aria-controls', panelId);

    const conceal = documentLike.createElement('style');
    const review = `[${MARKER}="panel"]`;
    conceal.textContent = `[${MARKER}="content"]:has(> ${review}:not([hidden])) > :not(${review}) {display:none!important}`;
    panel.appendChild(conceal);
    contentParent.setAttribute(MARKER, 'content');

    const nativeTabs = () => queryAll(tabParent, '[role="tab"],.nav-link,button,a')
      .filter(node => !contains(wrapper || tab, node));
    const setActive = (node, active) => {
      node.setAttribute('aria-selected', String(active));
      node.classList.toggle('active', active);
    };
    const setShown = value => {
      setActive(tab, value);
      panel.hidden = !value;
      panel.setAttribute('aria-hidden', String(!value));
      panel.style.display = value ? 'flex' : 'none';
    };
    setShown(false);
    tabParent.insertBefore(wrapper || tab, (wrapper ? source : reference).nextSibling);
    contentParent.appendChild(panel);

    let shown = false;
    let savedNative = [];
    const show = () => {
      if (shown) return controller;
      shown = true;
      savedNative = nativeTabs().map(node => {
        const selected = node.getAttribute('aria-selected');
        const active = classes(node).includes('active');
        setActive(node, false);
        return { node, selected, active };
      });
      setShown(true);
      options.onShow?.(panel);
      return controller;
    };
    const hide = () => {
      if (!shown) return controller;
      shown = false;
      setShown(false);
      if (!nativeTabs().some(semanticCurrent)) {
        for (const { node, selected, active } of savedNative) {
          if (selected == null) node.removeAttribute('aria-selected');
          else node.setAttribute('aria-selected', selected);
          node.classList.toggle('active', active);
        }
      }
      savedNative = [];
      return controller;
    };
    const onClick = event => {
      event?.preventDefault?.();
      event?.stopPropagation?.();
      show();
    };
    const onKey = event => {
      if (event.key === 'Enter' || event.key === ' ') onClick(event);
    };
    const onNativeClick = event => {
      if (contains(wrapper || tab, event?.target)) return;
      if (nativeTabs().some(node => contains(node, event?.target))) hide();
    };
    tab.addEventListener?.('click', onClick);
    tab.addEventListener?.('keydown', onKey);
    tabParent.addEventListener?.('click', onNativeClick, true);

    const controller = {
      tab,
      element: panel,
      panel,
      show,
      hide,
      toggle: () => shown ? hide() : show(),
      isVisible: () => shown,
      isCurrentActive: () => shown,
      destroy() {
        hide();
        tab.removeEventListener?.('click', onClick);
        tab.removeEventListener?.('keydown', onKey);
        tabParent.removeEventListener?.('click', onNativeClick, true);
        contentParent.removeAttribute(MARKER);
        (wrapper || tab).remove?.();
        panel.remove?.();
      },
    };
    if (options.visible) show();
    return controller;
  }

  function setQuery(locationLike, updates, options = {}) {
    const next = locationUrl(locationLike);
    for (const [key, value] of Object.entries(updates || {})) {
      if (value == null || value === '') next.searchParams.delete(key);
      else next.searchParams.set(key, text(value));
    }
    const value = `${next.pathname}${next.search}${next.hash}`;
    const view = options.view;
    const history = options.history || view.history;
    if (history?.pushState && options.reload !== true) {
      history.pushState({}, '', value);
      if (view.PopStateEvent) view.dispatchEvent(new view.PopStateEvent('popstate', { state: history.state }));
      return { method: 'history', url: value };
    }
    if (locationLike?.assign) locationLike.assign(value);
    else if (locationLike) locationLike.href = next.href;
    return { method: 'location', url: value };
  }

  function navigateTo(row, options = {}) {
    const documentLike = options.document || global.document;
    const locationLike = options.location || documentLocation(documentLike);
    const currentFile = currentFileId(locationLike);
    const fileId = number(row?.fileId ?? row?.file_id ?? row?.file?.id ?? row?.file);
    const id = rowId(row);
    if (projectIdFromLocation(locationLike) == null) return { status: 'missing', row };
    if (core.rowKey(row) && (fileId == null || currentFile == null || fileId === currentFile)) {
      const candidates = queryAll(documentLike, ROWS).filter(visible)
        .map(node => rowFromElement(node, currentFile))
        .filter(item => item?.key && core.sameRow(item, row)
          && (fileId == null || item.fileId == null || fileId === item.fileId));
      if (candidates.length === 1 && click(candidates[0].element)) return { status: 'clicked', row };
    }

    if (id == null) return { status: 'missing', row };
    const updates = { id, page: null, anchor: null };
    if (fileId != null) Object.assign(updates, { file: fileId, fileId: null, file_id: null });
    return {
      status: 'navigated',
      row,
      navigation: setQuery(locationLike, updates, { ...options, view: pageWindow(documentLike) }),
    };
  }

  return {
    TAB_MARKER,
    projectIdFromLocation,
    currentFileId,
    currentStringRow,
    observeCurrent,
    findTabReference,
    mountPanel,
    navigateTo,
  };
});

/* ---- 46-layout.js ---- */
// sorcery-paratranz-review:module=46-layout
(function installLayout(root, factory) {
  'use strict';
  const api = factory(root);
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  namespace.layout = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis, function createLayout(global) {
  'use strict';

  const WIDTH_KEY = 'sorcery-paratranz-sidebar-right-width';
  const DEFAULTS = Object.freeze({
    minWidth: 240,
    maxWidth: 560,
    minEditorWidth: 360,
    initialWidth: 320,
  });

  function finite(value, fallback) {
    return Number.isFinite(Number(value)) ? Number(value) : fallback;
  }

  function find(value, documentLike, selector) {
    if (typeof value === 'object' && value) return value;
    return documentLike?.querySelector?.(value || selector) || null;
  }

  function setStyle(node, property, value) {
    if (!node?.style) return;
    if (property.startsWith('--') && typeof node.style.setProperty === 'function') {
      node.style.setProperty(property, value);
    } else {
      node.style[property] = value;
    }
  }

  function viewport(options = {}) {
    const explicit = typeof options.viewportWidth === 'function'
      ? options.viewportWidth()
      : options.viewportWidth;
    if (Number(explicit) > 0) return Number(explicit);

    const rectWidth = Number(options.container?.getBoundingClientRect?.().width);
    const containerWidth = Number(options.container?.clientWidth);
    if (rectWidth > 0) return rectWidth;
    if (containerWidth > 0) return containerWidth;

    const documentLike = options.document || global.document;
    return Number(documentLike?.defaultView?.innerWidth
      || documentLike?.documentElement?.clientWidth
      || 0);
  }

  function clampSidebarWidth(width, options = {}) {
    const minimum = Math.max(0, finite(options.minWidth, DEFAULTS.minWidth));
    const maximum = Math.max(minimum, finite(options.maxWidth, DEFAULTS.maxWidth));
    const editorMinimum = Math.max(0,
      finite(options.minEditorWidth, DEFAULTS.minEditorWidth));
    const available = viewport(options) > 0
      ? Math.max(0, viewport(options) - editorMinimum)
      : maximum;
    const high = Math.min(maximum, available);
    const low = Math.min(minimum, high);
    return Math.min(high, Math.max(low, finite(width, low)));
  }

  function isSupportedLayout({ editor, sidebar, container, handle, document = global.document }) {
    if (!editor || !sidebar || !container || editor === sidebar) return false;
    const parent = node => node?.parentElement || node?.parentNode;
    if (parent(editor) !== container || parent(sidebar) !== container) return false;
    if (handle && parent(handle) !== container) return false;

    const view = document?.defaultView || global;
    const computed = view?.getComputedStyle?.(container) || container.style || {};
    if (computed.display && !['flex', 'inline-flex'].includes(computed.display)) return false;
    if (computed.flexDirection && !['row', 'row-reverse'].includes(computed.flexDirection)) return false;

    const columns = Array.from(container.children || []).filter(node => node !== handle
      && !node.hidden
      && node.style?.display !== 'none');
    return columns.length === 2 && columns.includes(editor) && columns.includes(sidebar);
  }

  function remember(node, properties) {
    const values = properties.map(property => {
      const cssName = property.replace(/[A-Z]/g, letter => `-${letter.toLowerCase()}`);
      const style = node?.style;
      return {
        property,
        cssName,
        value: style?.getPropertyValue?.(cssName) ?? style?.[property],
        priority: style?.getPropertyPriority?.(cssName),
      };
    });
    return () => {
      for (const value of values) {
        if (!node?.style) continue;
        if (typeof node.style.setProperty === 'function') {
          if (value.value) node.style.setProperty(value.cssName, value.value, value.priority);
          else node.style.removeProperty(value.cssName);
        } else {
          node.style[value.property] = value.value ?? '';
        }
      }
    };
  }

  function createLayoutController(options = {}) {
    const documentLike = options.document || global.document;
    const view = documentLike?.defaultView || global;
    const editor = find(options.editor, documentLike, '.editor');
    const sidebar = find(options.sidebar, documentLike, '.sidebar-right');
    const handle = find(options.handle, documentLike,
      '[data-sorcery-layout-resize],.sorcery-layout-resize-handle');
    const container = find(options.container, documentLike)
      || editor?.parentElement
      || editor?.parentNode;
    if (!isSupportedLayout({ editor, sidebar, container, handle, document: documentLike })) return null;

    const settings = { ...DEFAULTS, ...options, container };
    const storage = options.storage;
    const storageKey = options.storageKey || WIDTH_KEY;
    const stored = storage?.get ? storage.get(storageKey, DEFAULTS.initialWidth) : DEFAULTS.initialWidth;
    let preferredWidth = options.initialWidth ?? stored;
    let width = clampSidebarWidth(preferredWidth, settings);
    let activePointer = null;
    let startX = 0;
    let startWidth = width;
    let destroyed = false;

    const restore = [
      remember(editor, ['width', 'flexBasis', '--pt-sidebar-right-width']),
      remember(sidebar, ['width', 'flexBasis', 'maxWidth', '--pt-sidebar-right-width']),
      remember(handle, ['cursor', 'touchAction', 'left', 'right', '--pt-sidebar-right-width']),
    ];

    const apply = (next, persist = false) => {
      if (destroyed || !isSupportedLayout({ editor, sidebar, container, handle, document: documentLike })) {
        return width;
      }
      preferredWidth = next;
      width = clampSidebarWidth(preferredWidth, settings);
      const pixels = `${Math.round(width)}px`;
      setStyle(sidebar, 'width', pixels);
      setStyle(sidebar, 'flexBasis', pixels);
      setStyle(sidebar, 'maxWidth', pixels);
      setStyle(sidebar, '--pt-sidebar-right-width', pixels);
      setStyle(editor, 'width', `calc(100% - ${pixels})`);
      setStyle(editor, 'flexBasis', `calc(100% - ${pixels})`);
      setStyle(editor, '--pt-sidebar-right-width', pixels);
      setStyle(handle, '--pt-sidebar-right-width', pixels);
      options.onChange?.(width, {
        width,
        persisted: persist,
        source: persist ? 'pointerup' : 'programmatic',
      });
      if (persist && storage?.set) storage.set(storageKey, width);
      return width;
    };

    const onPointerDown = event => {
      if (event?.button != null && event.button !== 0) return;
      activePointer = event?.pointerId ?? 1;
      startX = finite(event?.clientX, 0);
      startWidth = width;
      handle?.setPointerCapture?.(activePointer);
      event?.preventDefault?.();
    };

    const onPointerMove = event => {
      if (activePointer == null || (event?.pointerId ?? 1) !== activePointer) return;
      const sidebarLeft = sidebar.getBoundingClientRect?.().left
        < editor.getBoundingClientRect?.().left;
      const movement = finite(event?.clientX, startX) - startX;
      apply(startWidth + (sidebarLeft ? movement : -movement));
      event?.preventDefault?.();
    };

    const finishPointer = (event, persist) => {
      if (activePointer == null
        || (event?.pointerId != null && event.pointerId !== activePointer)) return;
      const pointer = activePointer;
      activePointer = null;
      handle?.releasePointerCapture?.(pointer);
      if (persist && storage?.set) storage.set(storageKey, width);
    };

    const onPointerUp = event => finishPointer(event, true);
    const onPointerCancel = event => finishPointer(event, false);
    const onResize = () => apply(preferredWidth);

    apply(preferredWidth);
    handle?.addEventListener?.('pointerdown', onPointerDown);
    handle?.addEventListener?.('pointermove', onPointerMove);
    handle?.addEventListener?.('pointerup', onPointerUp);
    handle?.addEventListener?.('pointercancel', onPointerCancel);
    handle?.addEventListener?.('lostpointercapture', onPointerCancel);
    view.addEventListener?.('resize', onResize);

    return {
      editor,
      sidebar,
      handle,
      getWidth: () => width,
      setWidth: (next, setOptions = {}) => apply(next, Boolean(setOptions.persist)),
      clampWidth: next => clampSidebarWidth(next, settings),
      isDragging: () => activePointer != null,
      destroy() {
        if (destroyed) return;
        destroyed = true;
        handle?.removeEventListener?.('pointerdown', onPointerDown);
        handle?.removeEventListener?.('pointermove', onPointerMove);
        handle?.removeEventListener?.('pointerup', onPointerUp);
        handle?.removeEventListener?.('pointercancel', onPointerCancel);
        handle?.removeEventListener?.('lostpointercapture', onPointerCancel);
        view.removeEventListener?.('resize', onResize);
        if (activePointer != null) handle?.releasePointerCapture?.(activePointer);
        activePointer = null;
        restore.forEach(restoreStyles => restoreStyles());
      },
    };
  }

  return {
    WIDTH_KEY,
    DEFAULTS,
    clampSidebarWidth,
    isSupportedLayout,
    createLayoutController,
  };
});

/* ---- 47-popout.js ---- */
// sorcery-paratranz-review:module=47-popout
(function installPopout(root) {
  'use strict';
  let child = null;

  function isBlank(target) {
    try {
      return Boolean(target && !target.closed && target.location.href === 'about:blank' && target.document.body);
    } catch {
      return false;
    }
  }

  function open(options = {}) {
    const view = options.window || root;
    if (isBlank(child)) {
      child.focus?.();
      return child;
    }
    const opener = options.open || view.open;
    if (typeof opener !== 'function') return null;
    const target = opener.call(view, 'about:blank', '_blank', 'popup,width=1280,height=900,resizable=yes,scrollbars=yes');
    child = isBlank(target) ? target : null;
    return child;
  }

  function close(target = child) {
    if (target === child) child = null;
    if (isBlank(target)) target.close();
    return true;
  }
  const api = { open, close, isBlank };
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  namespace.popout = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis);

/* ---- 49-structured-edit.js ---- */
// sorcery-paratranz-review:module=49-structured-edit
(function (ns) {
  'use strict';
  const { rowKey } = ns.core || require('./15-core.js');
  const isSlot = part => part.kind === 'slot';
  const serialize = node => node.parts.map(part => isSlot(part) ? part.token : part.text).join('');

  const styles = `
    .spt-structured-edit, .spt-structured-edit__nested {
      display:flex; flex-wrap:wrap; align-items:center; gap:.35rem; min-width:0;
    }
    .spt-structured-edit textarea { vertical-align:middle; min-width:5rem; max-width:100% }
    .spt-structured-edit__slot {
      display:inline-flex; flex-wrap:wrap; align-items:center; gap:.25rem; max-width:100%;
      padding:.25rem; border:1px solid var(--accent); border-radius:.5rem;
    }
    .spt-structured-edit__token { cursor:grab; user-select:none }
    .spt-structured-edit__token:active { cursor:grabbing }
    .spt-structured-edit__branch { font-size:.85em; opacity:.8 }
  `;

  function createDraft(sentence) {
    const rows = new Map(sentence.rows.map(row => [rowKey(row), row]));
    const edits = new Map();

    function copyNode(source) {
      const key = rowKey(source.rootRow);
      if (edits.has(key)) return edits.get(key).node;
      const node = { ...source };
      edits.set(key, { row: rows.get(key), saved: serialize(source), node });
      node.parts = source.parts.map(part => {
        if (!isSlot(part)) return { ...part };
        const { leaves, ...slot } = part;
        slot.children = part.children.map(child => {
          if (child.kind === 'template') return { ...child, node: copyNode(child.node) };
          const key = rowKey(child);
          if (!edits.has(key)) {
            const translation = child.translation ?? '';
            edits.set(key, { row: rows.get(key), saved: translation, translation });
          }
          const edit = edits.get(key);
          return {
            ...child,
            get translation() { return edit.translation; },
            set translation(value) { edit.translation = value; },
          };
        });
        return slot;
      });
      return node;
    }

    const draft = copyNode(sentence);
    draft.edits = edits;
    return draft;
  }

  function* pendingEdits(draft) {
    for (const edit of draft.edits.values()) {
      const translation = edit.node ? serialize(edit.node) : edit.translation;
      if (translation !== edit.saved) yield { edit, translation };
    }
  }

  function collectChanges(draft) {
    return Array.from(pendingEdits(draft), ({ edit, translation }) => ({ id: edit.row.id, translation }));
  }

  function render(container, draft, onChange) {
    const doc = container.ownerDocument;
    const styleId = 'spt-structured-edit-style';
    if (!doc.getElementById(styleId)) {
      const style = doc.createElement('style');
      style.id = styleId;
      style.textContent = styles;
      doc.head.append(style);
    }
    container.classList.add('spt-structured-edit');
    container.replaceChildren();
    const inputs = new Map();
    const views = new Map();
    let dragged;
    container.ondrop = event => {
      if (dragged) event.preventDefault();
    };

    function input(part) {
      const literal = part.kind === 'literal';
      const field = literal ? 'text' : 'translation';
      const key = literal ? part : rowKey(part);
      const box = doc.createElement('textarea');
      box.rows = 1;
      box.dataset.kind = part.kind;
      box.dataset.rowId = String(part.rowId);
      box.value = part[field];
      box.title = literal ? part.origText : part.original;
      box.setAttribute('aria-label', literal ? '模板文字' : '分支译文');
      if (!literal) box.placeholder = '∅';
      const peers = inputs.get(key) || [];
      peers.push(box);
      inputs.set(key, peers);
      box.oninput = event => {
        part[field] = box.value;
        for (const peer of peers) if (peer !== box) peer.value = box.value;
        onChange(draft, event);
      };
      return box;
    }

    function branch(label) {
      const span = doc.createElement('span');
      span.className = 'spt-structured-edit__branch';
      span.textContent = label;
      return span;
    }

    function arrange(node, view) {
      let next = null;
      let lastSlot = true;
      for (let i = node.parts.length - 1; i >= 0; --i) {
        const part = node.parts[i];
        const { element, previous, following } = view.elements.get(part);
        if (following) {
          following.disabled = lastSlot;
          previous.disabled = false;
          lastSlot = false;
        }
        if (element.parentNode !== view.parent || element.nextSibling !== next) view.parent.insertBefore(element, next);
        next = element;
      }
      const first = node.parts.find(isSlot);
      if (first) view.elements.get(first).previous.disabled = true;
    }

    function move(node, part, target, event) {
      if (container.disabled || !target || part === target) return;
      const slots = node.parts.filter(isSlot);
      const targetIndex = slots.indexOf(target);
      slots.splice(slots.indexOf(part), 1);
      slots.splice(targetIndex, 0, part);
      let index = 0;
      for (let i = 0; i < node.parts.length; ++i) {
        if (isSlot(node.parts[i])) node.parts[i] = slots[index++];
      }
      for (const view of views.get(node)) arrange(node, view);
      onChange(draft, event);
    }

    function drawSlot(node, part, view) {
      const element = doc.createElement('span');
      element.className = 'spt-structured-edit__slot';
      element.dataset.kind = 'slot';
      const token = doc.createElement('span');
      token.className = 'spt-structured-edit__token';
      token.textContent = part.token;
      token.draggable = true;
      token.ondragstart = event => {
        if (container.disabled) {
          event.preventDefault();
          return;
        }
        dragged = { view, part };
        event.dataTransfer.effectAllowed = 'move';
        event.dataTransfer.setData('text/plain', part.token);
      };
      token.ondragend = () => { dragged = null; };
      element.ondragover = event => {
        if (!dragged) return;
        event.stopPropagation();
        event.preventDefault();
        event.dataTransfer.dropEffect = dragged.view === view && !container.disabled ? 'move' : 'none';
      };
      element.ondrop = event => {
        if (!dragged) return;
        event.stopPropagation();
        event.preventDefault();
        if (dragged.view !== view) return;
        const source = dragged.part;
        dragged = null;
        move(node, source, part, event);
      };

      function button(direction, symbol, label) {
        const control = doc.createElement('button');
        control.type = 'button';
        control.dataset.move = String(direction);
        control.textContent = symbol;
        control.title = label;
        control.setAttribute('aria-label', label);
        control.onclick = event => {
          const slots = node.parts.filter(isSlot);
          move(node, part, slots[slots.indexOf(part) + direction], event);
        };
        return control;
      }

      const previous = button(-1, '←', '前移槽位');
      const following = button(1, '→', '后移槽位');
      element.append(token, previous, following);
      for (const child of part.children) {
        if (child.kind === 'leaf') {
          const label = doc.createElement('label');
          label.append(branch(child.branchLabel), input(child));
          element.append(label);
        } else {
          const group = doc.createElement('span');
          group.className = 'spt-structured-edit__nested';
          group.append(branch(child.branchLabel));
          drawNode(child.node, group);
          element.append(group);
        }
      }
      if (part.op.startsWith('cond:') && part.op.endsWith('?')) element.append(branch('∅'));
      return { element, previous, following };
    }

    function drawNode(node, parent) {
      const view = { parent, elements: new Map() };
      const copies = views.get(node) || [];
      copies.push(view);
      views.set(node, copies);
      for (const part of node.parts) {
        view.elements.set(part, isSlot(part) ? drawSlot(node, part, view) : { element: input(part) });
      }
      arrange(node, view);
    }

    drawNode(draft, container);
  }

  ns.structuredEdit = { createDraft, collectChanges, pendingEdits, render };
  if (typeof module === 'object' && module.exports) module.exports = ns.structuredEdit;
})(globalThis.SorceryParaTranz ||= {});

/* ---- 50-ui-panel.js ---- */
// sorcery-paratranz-review:module=50-ui-panel
(function (ns) {
  'use strict';
  const ROOT_ID = 'sorcery-paratranz-review';
  const style = `
    .sorcery-layout-resize-handle { flex:0 0 6px; cursor:col-resize; touch-action:none }
    .sorcery-layout-resize-handle:hover { background:#438bd5 }
    #${ROOT_ID} { font:14px/1.6 system-ui,sans-serif; color:inherit; min-width:0; max-height:100%;
      overflow:auto; padding:12px; box-sizing:border-box; flex-direction:column; --accent:#207a72;
      --rule:color-mix(in srgb,currentColor 18%,transparent) }
    #${ROOT_ID} > * { flex:none }
    #${ROOT_ID}[data-theme=light] { background:#fff; color:#20292c; color-scheme:light }
    #${ROOT_ID}[data-theme=dark] { background:#1c2126; color:#e8e9eb; color-scheme:dark; --accent:#56c9b4 }
    #${ROOT_ID} [hidden] { display:none }
    #${ROOT_ID} :is(button,select,textarea,input) { font:inherit; box-sizing:border-box; color:inherit;
      max-width:100%; background:transparent; border:1px solid var(--rule); border-radius:5px; padding:3px 7px }
    #${ROOT_ID} button { cursor:pointer }
    #${ROOT_ID} button:hover:not(:disabled) { border-color:var(--accent); color:var(--accent) }
    #${ROOT_ID} button:disabled { opacity:.48; cursor:default }
    #${ROOT_ID} .pt-header, #${ROOT_ID} form { display:flex; align-items:center; gap:6px; flex-wrap:wrap }
    #${ROOT_ID} .pt-header strong { margin-right:auto }
    #${ROOT_ID} .pt-header button { min-width:32px; min-height:32px }
    #${ROOT_ID} .pt-settings { padding:10px 0; border-bottom:1px solid var(--rule) }
    #${ROOT_ID} .pt-settings label { margin-right:8px }
    #${ROOT_ID} form { margin:8px 0 }
    #${ROOT_ID} form input { min-width:100px; flex:1 }
    #${ROOT_ID} .pt-source { white-space:pre-wrap; overflow-wrap:anywhere; padding:12px 0 }
    #${ROOT_ID} .pt-status { font-size:13px; overflow-wrap:anywhere; margin-top:6px }
    #${ROOT_ID} .pt-flow { min-height:220px; margin-top:12px; overflow:hidden }
    #${ROOT_ID} .pt-edit { border:none; min-width:0; padding:0; margin:0; overflow-wrap:anywhere }
    #${ROOT_ID} textarea { resize:vertical }
    #${ROOT_ID} [aria-current=true] { outline:2px solid var(--accent) }
  `;

  function addStyle(doc) {
    if (doc.getElementById(ROOT_ID + '-style')) return;
    const sheet = doc.createElement('style');
    sheet.id = ROOT_ID + '-style';
    sheet.textContent = style;
    doc.head.append(sheet);
  }

  function createPanel(projectId, reference) {
    const { api, site, core, routes, sentences, flow, structuredEdit, popout } = ns;
    const host = document.createElement('section');
    host.id = ROOT_ID;
    host.className = 'tab sorcery-review-tab';
    addStyle(document);
    host.innerHTML = `
      <div class="pt-header">
        <strong>Sorcery 校对</strong>
        <button type="button" data-action="refresh" title="刷新文件" aria-label="刷新文件">↻</button>
        <button type="button" data-action="popout" title="独立流程图" aria-label="独立流程图">↗</button>
        <button type="button" data-action="settings" title="设置" aria-label="设置" aria-expanded="false">⚙</button>
        <button type="button" data-action="save" disabled>保存</button>
      </div>
      <div class="pt-settings" hidden></div>
      <div class="pt-status" role="status"></div>
      <div class="pt-source"></div>
      <fieldset class="pt-edit"></fieldset>
      <div class="pt-flow"></div>`;
    const action = key => host.querySelector(`[data-action="${key}"]`);
    const save = action('save');
    const editor = host.querySelector('.pt-edit');
    const status = host.querySelector('.pt-status');
    const source = host.querySelector('.pt-source');
    const diagram = host.querySelector('.pt-flow');
    let drafts = new Map();
    let client, file, delta, selected, active, draft, graph, camera, popup, popupCamera;
    let currentFile = '', generation = 0, loading = false, saving = false;
    let layout, handle;

    function navigate(id) {
      const row = file.byId.get(String(id));
      if (row) site.navigateTo(row);
    }

    function renderPopup() {
      if (!popout.isBlank(popup) || !graph) return;
      popupCamera?.destroy();
      const doc = popup.document;
      addStyle(doc);
      doc.title = 'Sorcery 校对';
      const area = doc.createElement('section');
      area.id = ROOT_ID;
      area.dataset.theme = host.dataset.theme;
      area.style.height = '96vh';
      doc.body.replaceChildren(area);
      popupCamera = flow.render(area, graph, navigate);
      popupCamera.highlight(selected.id);
    }

    function changed() {
      const changes = structuredEdit.collectChanges(draft);
      const key = core.rowKey(active.rootRow);
      if (changes.length) drafts.set(key, draft);
      else drafts.delete(key);
      save.disabled = saving || loading || !changes.length;
      save.textContent = changes.length ? `保存 (${changes.length})` : '保存';
    }

    function select(row, force = false) {
      if (!force && row === selected) return;
      selected = row;
      const sentence = sentences.buildSentence(file.route, file.rowsByKey, row, delta);
      if (force || !active || !core.sameRow(sentence.rootRow, active.rootRow)) {
        active = sentence;
        source.textContent = active.rootRow.original;
        draft = drafts.get(core.rowKey(active.rootRow)) || structuredEdit.createDraft(active);
        editor.replaceChildren();
        structuredEdit.render(editor, draft, changed);
        changed();
        camera?.destroy();
        graph = flow.buildGraph(active);
        camera = flow.render(diagram, graph, navigate);
        renderPopup();
      }
      camera.highlight(row.id);
      if (popout.isBlank(popup)) popupCamera.highlight(row.id);
      for (const input of editor.querySelectorAll('[data-row-id]')) {
        input.setAttribute('aria-current', String(input.dataset.rowId === String(row.id)));
      }
    }

    const pendingFiles = new Map();
    function sync() {
      if (host.hidden || !host.isConnected || saving) return;
      const current = site.currentStringRow(document);
      const fileId = String(site.currentFileId(location) || current?.fileId || '');
      if (fileId && fileId !== currentFile) {
        load(fileId);
        return;
      }
      if (!current || !file || loading || editor.disabled) return;
      const row = file.byId.get(String(current.id)) || file.rowsByKey.get(core.rowKey(current));
      if (row) select(row);
    }

    async function load(fileId, refresh = false) {
      const request = ++generation;
      currentFile = fileId;
      const nextClient = api.createClient(projectId);
      loading = true;
      status.textContent = '正在读取文件…';
      save.disabled = editor.disabled = true;
      try {
        const [route, data] = await Promise.all([
          routes.loadRoute(nextClient, fileId), ns.topologyDelta.load(),
        ]);
        if (request !== generation) return;
        if (drafts.size && file) pendingFiles.set(file.route, file);
        if (refresh) pendingFiles.delete(route.route);
        file = pendingFiles.get(route.route) || route;
        pendingFiles.delete(file.route);
        client = nextClient;
        drafts = file.drafts ||= new Map();
        file.byId = new Map();
        for (const row of file.rowsByKey.values()) {
          if (row.id != null) file.byId.set(String(row.id), row);
        }
        delta = data;
        loading = editor.disabled = false;
        status.textContent = '';
        camera?.destroy();
        camera = graph = active = draft = selected = null;
        source.textContent = '';
        editor.replaceChildren();
        diagram.replaceChildren();
        if (popout.isBlank(popup)) popup.document.body.replaceChildren();
        sync();
      } catch (error) {
        if (request !== generation) return;
        loading = false;
        status.textContent = error.message;
      }
    }

    function refresh() {
      if (!saving && currentFile && (!drafts.size || confirm('刷新会清除未保存的修改，继续吗？'))) load(currentFile, true);
    }

    save.onclick = async () => {
      const request = generation;
      saving = save.disabled = editor.disabled = true;
      editor.inert = true;
      status.textContent = '正在保存…';
      try {
        await ns.writeback.save(draft, client);
        if (request !== generation) return;
        drafts.delete(core.rowKey(active.rootRow));
        select(selected, true);
        status.textContent = '已保存';
      } catch (error) {
        if (request === generation) status.textContent = error.message;
      } finally {
        saving = false;
        if (request === generation) {
          editor.disabled = false;
          editor.inert = false;
          changed();
        }
        sync();
      }
    };

    action('refresh').onclick = refresh;
    action('popout').onclick = () => {
      popup = popout.open();
      if (!popup) status.textContent = '请允许本页打开独立窗口';
      else renderPopup();
    };
    ns.uiSettings.bind(host, refresh, theme => {
      if (popout.isBlank(popup) && popup.document.getElementById(ROOT_ID)) {
        popup.document.getElementById(ROOT_ID).dataset.theme = theme;
      }
    });
    const mount = site.mountPanel({ document, element: host, reference, onShow: sync });
    if (!mount) return null;
    const sidebar = host.closest('.sidebar-right');
    const parent = sidebar?.parentElement;
    const column = sidebar?.previousElementSibling;
    if (column && ns.layout.isSupportedLayout({ editor: column, sidebar, container: parent })) {
      handle = document.createElement('div');
      handle.className = 'sorcery-layout-resize-handle';
      handle.setAttribute('role', 'separator');
      handle.setAttribute('aria-label', '调整校对栏宽度');
      parent.insertBefore(handle, sidebar);
      layout = ns.layout.createLayoutController({
        document, editor: column, sidebar, container: parent, handle, storage: core.storage,
      });
    }
    return {
      projectId, host, tab: mount.tab, sync,
      destroy() {
        generation++;
        camera?.destroy();
        popupCamera?.destroy();
        popout.close();
        layout?.destroy();
        handle?.remove();
        mount.destroy();
        host.remove();
      },
    };
  }

  let stop;
  function autoMount() {
    if (stop) return stop;
    const { site } = ns;
    let panel;
    function update() {
      const projectId = site.projectIdFromLocation(location);
      const visible = projectId && /^\/projects\/\d+\/strings(?:\/|$)/.test(location.pathname);
      if (panel && (!visible || projectId !== panel.projectId || !panel.host.isConnected || !panel.tab.isConnected)) {
        panel.destroy();
        panel = null;
      }
      if (!visible) return;
      if (panel) return panel.sync();
      const reference = site.findTabReference(document, document.querySelector('.sidebar-right'));
      if (reference) panel = createPanel(projectId, reference);
    }
    const disconnect = site.observeCurrent({ document, onChange: update });
    stop = () => {
      disconnect();
      panel?.destroy();
      stop = null;
    };
    window.addEventListener('pagehide', stop, { once: true });
    update();
    return stop;
  }

  ns.ui = { autoMount, reviewVersion: () => ns.bundle.VERSION };
})(globalThis.SorceryParaTranz);

/* ---- 51-ui-writeback.js ---- */
// sorcery-paratranz-review:module=51-ui-writeback
(function installWriteback(root, factory) {
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const api = factory(namespace);
  namespace.writeback = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis, function (namespace) {
  'use strict';

  async function save(draft, api) {
    const pending = [...namespace.structuredEdit.pendingEdits(draft)];
    for (const { edit, translation } of pending) {
      await api.saveStringAsCurrentUser(edit.row.id, translation);
      edit.saved = edit.row.translation = translation;
    }
  }

  return { save };
});

/* ---- 52-ui-settings.js ---- */
// sorcery-paratranz-review:module=52-ui-settings
(function (ns) {
  'use strict';
  const key = 'sorcery-paratranz-settings';

  function bind(host, refresh, onTheme) {
    const { storage, readToken, writeToken } = ns.core;
    const values = storage.get(key, {});
    const settings = host.querySelector('.pt-settings');
    settings.innerHTML = `
      <label>主题 <select name="theme">
        <option value="auto">跟随页面</option><option value="light">浅色</option><option value="dark">深色</option>
      </select></label>
      <label><input type="checkbox" name="showEnglishSentence">原文</label>
      <label><input type="checkbox" name="flowEnabled">流程图</label>
      <form><input type="password" aria-label="ParaTranz API Token" autocomplete="off">
        <button type="submit">保存令牌</button><button type="button">清除</button>
      </form>
      <small data-field="review-version">Sorcery 校对 v${ns.ui.reviewVersion()}</small>`;
    const theme = settings.querySelector('select');
    const english = settings.querySelector('[name=showEnglishSentence]');
    const flow = settings.querySelector('[name=flowEnabled]');
    const form = settings.querySelector('form');
    const token = form.querySelector('input');
    theme.value = values.theme || 'auto';
    english.checked = values.showEnglishSentence !== false;
    flow.checked = values.flowEnabled !== false;

    function apply() {
      host.dataset.theme = theme.value;
      onTheme(theme.value);
      host.querySelector('.pt-source').hidden = !english.checked;
      host.querySelector('.pt-flow').hidden = !flow.checked;
      token.placeholder = readToken() ? '已保存令牌' : 'ParaTranz API Token';
    }
    settings.onchange = event => {
      if (event.target === token) return;
      storage.set(key, { theme: theme.value, showEnglishSentence: english.checked, flowEnabled: flow.checked });
      apply();
    };
    function setToken(value) {
      writeToken(value);
      token.value = '';
      apply();
      refresh();
    }
    form.onsubmit = event => {
      event.preventDefault();
      if (token.value.trim()) setToken(token.value);
    };
    form.querySelector('[type=button]').onclick = () => setToken('');
    const toggle = host.querySelector('[data-action=settings]');
    toggle.onclick = () => {
      settings.hidden = !settings.hidden;
      toggle.setAttribute('aria-expanded', String(!settings.hidden));
    };
    apply();
  }

  ns.uiSettings = { bind };
})(globalThis.SorceryParaTranz);

if (typeof document !== 'undefined') globalThis.SorceryParaTranz.ui.autoMount();

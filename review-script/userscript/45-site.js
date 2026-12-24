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
    while (current && current.nodeType !== 9) {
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
    const usable = candidates.filter(node => nodeAttribute(node, 'aria-disabled').toLowerCase() !== 'true'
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

  function editorRootAndControl(documentLike) {
    const candidates = editorRoots(documentLike);
    let best = null;
    let bestControl = null;
    let bestScore = -Infinity;
    for (const root of candidates) {
      const control = editorControl(documentLike, root);
      if (!control || !visibleNode(root)) continue;
      let score = 0;
      if (root === documentLike.activeElement || nodeWithin(documentLike.activeElement, root)) score += 100;
      if (semanticCurrent(root)) score += 20;
      // Keep DOM order as the tie-breaker, but always prefer a root with a
      // live, visible translation control over hidden Vue transition roots.
      if (score > bestScore) {
        best = root;
        bestControl = control;
        bestScore = score;
      }
    }
    return { root: best, control: bestControl };
  }

  function editorRoot(documentLike) {
    return editorRootAndControl(documentLike).root;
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

  function currentEditorState(documentLike = global.document, root, control, stringEditorNode) {
    if (root === undefined && control === undefined) {
      const resolved = editorRootAndControl(documentLike);
      root = resolved.root;
      control = resolved.control;
    } else if (control === undefined) {
      control = editorControl(documentLike, root);
    }
    if (!control) return null;
    const owner = root || control.parentElement || control.parentNode;
    // ParaTranz's native stringEditor keeps the selected StringItem in Vue;
    // its rendered textarea/header have no numeric id or key attributes.
    const component = (stringEditorNode && nodeWithin(stringEditorNode, owner) ? stringEditorNode : owner?.querySelector?.('.string-editor'))?.__vue__;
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

  function currentEditorRow(documentLike = global.document, root, control, stringEditorNode) {
    const editor = currentEditorState(documentLike, root, control, stringEditorNode);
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

  function hasTokenInLower(lower, token) {
    let pos = lower.indexOf(token);
    while (pos !== -1) {
      const beforeOk = pos === 0 || lower.charCodeAt(pos - 1) <= 32;
      const afterIdx = pos + token.length;
      const afterOk = afterIdx === lower.length || lower.charCodeAt(afterIdx) <= 32;
      if (beforeOk && afterOk) return true;
      pos = lower.indexOf(token, pos + 1);
    }
    return false;
  }

  function hasClassToken(node, token) {
    if (!node) return false;
    const cl = node.classList;
    if (cl && typeof cl.contains === 'function' && cl.contains(token)) return true;
    const raw = typeof node.className === 'string' ? node.className : nodeAttribute(node, 'class');
    if (!raw || raw.length < token.length) return false;
    return hasTokenInLower(raw.toLowerCase(), token);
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
    if (hasClassToken(node, 'active')) return true;
    const current = nodeAttribute(node, 'aria-current').toLowerCase();
    if (current === 'true' || current === 'page') return true;
    if (nodeAttribute(node, 'aria-selected').toLowerCase() === 'true') return true;
    return nodeAttribute(node, 'data-active').toLowerCase() === 'true';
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

  function nativeCurrentRow(documentLike, cachedHint) {
    const componentNode = documentLike?.querySelector?.('.string-editor');
    const component = componentNode?.__vue__;
    const nativeRow = component?.item || component?.value;
    if (numberId(nativeRow?.id) == null) return null;
    let editor = null;
    if (cachedHint?.authoritative && cachedHint.root && cachedHint.control
      && connectedElement(cachedHint.root, documentLike)
      && connectedElement(cachedHint.control, documentLike)
      && nodeWithin(componentNode, cachedHint.root)
      && visibleNode(cachedHint.control)) {
      editor = currentEditorRow(documentLike, cachedHint.root, cachedHint.control, componentNode);
    }
    if (!editor) editor = currentEditorRow(documentLike, undefined, undefined, componentNode);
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

  function activeListRow(documentLike = global.document) {
    if (!documentLike || typeof documentLike.querySelector !== 'function') return null;
    try {
      const active = documentLike.querySelector('.string.active');
      return active ? mergeEditorTranslation(rowFromElement(active, documentLike, true), documentLike) : null;
    } catch (_) {
      return null;
    }
  }

  function activeStringRow(documentLike = global.document, cachedHint) {
    if (!documentLike || typeof documentLike.querySelector !== 'function') return null;
    try {
      const native = nativeCurrentRow(documentLike, cachedHint);
      if (native) return native;
      return activeListRow(documentLike);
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
    if (!node) return false;
    if (cache && cache.has(node)) return cache.get(node);
    let current = node;
    let result = false;
    const trail = cache ? [] : null;
    while (current) {
      if (cache && cache.has(current)) { result = cache.get(current); break; }
      if (current.getAttribute?.(`data-${TAB_MARKER}`) === 'panel') { result = true; break; }
      if (trail) trail.push(current);
      current = parentOf(current);
    }
    if (trail) {
      for (let i = 0; i < trail.length; i += 1) cache.set(trail[i], result);
    }
    return result;
  }

  function isStringNode(node) {
    if (!node) return false;
    const cl = node.classList;
    if (cl && typeof cl.contains === 'function') {
      if (cl.contains('string') || cl.contains('string-list') || cl.contains('strings')) return true;
    }
    const raw = typeof node.className === 'string' ? node.className : nodeAttribute(node, 'class');
    if (!raw || raw.length < 6) return false;
    const lower = raw.toLowerCase();
    if (lower.indexOf('string') === -1) return false;
    return hasTokenInLower(lower, 'string') || hasTokenInLower(lower, 'string-list') || hasTokenInLower(lower, 'strings');
  }

  function hasStringDescendant(node) {
    if (!node || !node.children || !node.children.length) return false;
    const stack = Array.from(node.children);
    for (let index = 0; index < stack.length; index += 1) {
      const child = stack[index];
      if (isStringNode(child)) return true;
      if (child.children && child.children.length) {
        for (let i = 0; i < child.children.length; i += 1) stack.push(child.children[i]);
      }
    }
    return false;
  }

  function relevantStringAncestor(node, cache) {
    if (!node) return false;
    if (cache && cache.has(node)) return cache.get(node);
    let current = node;
    let result = false;
    const trail = cache ? [] : null;
    while (current) {
      if (cache && cache.has(current)) { result = cache.get(current); break; }
      if (isStringNode(current)) { result = true; break; }
      const tag = text(current.tagName).toLowerCase();
      if (tag === 'body' || tag === 'html' || tag === '#document') break;
      if (trail) trail.push(current);
      current = parentOf(current);
    }
    if (trail) {
      for (let i = 0; i < trail.length; i += 1) cache.set(trail[i], result);
    }
    return result;
  }

  function recordNodesMatch(record, predicate) {
    const added = record.addedNodes;
    if (added && added.length) {
      for (let i = 0; i < added.length; i += 1) if (predicate(added[i])) return true;
    }
    const removed = record.removedNodes;
    if (removed && removed.length) {
      for (let i = 0; i < removed.length; i += 1) if (predicate(removed[i])) return true;
    }
    return false;
  }

  function mutationCanChangeCurrent(record, cache) {
    if (!record || isReviewPanelNode(record.target, cache?.review)) return false;
    if (relevantStringAncestor(record.target, cache?.relevant)) return true;
    if (record.type === 'attributes') return false;
    return recordNodesMatch(record, node => isStringNode(node) || hasStringDescendant(node));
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
    if (record.type === 'attributes') return false;
    return recordNodesMatch(record, node => node === element || nodeWithin(element, node));
  }

  function mutationHasDirectStringSignal(record) {
    if (!record) return false;
    if (isStringNode(record.target)) return true;
    if (record.type === 'attributes') return false;
    return recordNodesMatch(record, isStringNode);
  }

  function mutationHasEditorSignal(record) {
    if (!record) return false;
    if (record.type === 'attributes') {
      return editorRootCandidate(record.target) || hasClassToken(record.target, 'string-editor');
    }
    return recordNodesMatch(record, node => editorRootCandidate(node) || hasClassToken(node, 'string-editor'));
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
    let cachedHref = null;
    let cachedRoute = null;
    const route = () => {
      const loc = documentLike?.location || documentLike?.defaultView?.location || global.location;
      const href = loc?.href || `${loc?.pathname || ''}${loc?.search || ''}`;
      if (cachedRoute && href === cachedHref) return cachedRoute;
      cachedHref = href;
      cachedRoute = {
        fileId: currentFileId(loc),
        page: currentPage(loc),
      };
      return cachedRoute;
    };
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
      const native = nativeCurrentRow(documentLike, lastRow);
      if (native) return native;
      const knownElement = lastRow?.element;
      if (preferKnown && connectedElement(knownElement, documentLike) && semanticCurrent(knownElement)) {
        return rowFromElement(knownElement, documentLike, true);
      }
      return activeListRow(documentLike);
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
      const lastElement = lastRow?.element || null;
      // If a frame/timer scan is already scheduled and we already know whether
      // the retained row element was touched (or have no retained element),
      // coalesce the burst in O(1) without inspecting redundant records.
      if (queued && (queuedKnownRowMutation || !lastElement)) return;
      if (queued) {
        for (let i = 0; i < records.length; i += 1) {
          const record = records[i];
          if (record && mutationTouchesElement(record, lastElement)) {
            queuedKnownRowMutation = true;
            return;
          }
        }
        return;
      }
      // Vue can deliver thousands of records sharing the same target during a
      // list render. Cache ancestor walks for this delivery so classification
      // remains linear in record count rather than repeating the same DOM walk.
      const classificationCache = { review: new WeakMap(), relevant: new WeakMap() };
      // Rendering the Sorcery panel must not cause the row observer to scan
      // the page again. Native list/tab mutations still schedule one scan.
      const nativeRow = lastRow?.authoritative === true;
      const connectedAnchor = connectedElement(lastElement, documentLike)
        ? lastElement : null;
      const stableElement = connectedAnchor && semanticCurrent(connectedAnchor)
        ? connectedAnchor : null;
      const stableNative = nativeRow ? connectedAnchor : null;
      let touchesKnown = false;
      let relevant = !records.length;
      for (let i = 0; i < records.length; i += 1) {
        const record = records[i];
        if (!record || isReviewPanelNode(record.target, classificationCache.review)) continue;
        const touches = !touchesKnown && lastElement ? mutationTouchesElement(record, lastElement) : false;
        if (touches) touchesKnown = true;
        if (relevant) {
          if (touchesKnown || !lastElement) break;
          continue;
        }
        const directString = mutationHasDirectStringSignal(record);
        const editorSignal = nativeRow && mutationHasEditorSignal(record);
        if ((stableElement || stableNative) && !touches && !directString && !editorSignal) continue;
        // A record touching the retained anchor is already sufficient to
        // re-read the current row.  Do not inspect its added subtree again;
        // editor/list replacement can carry a large transient subtree.
        if (touches || editorSignal) {
          relevant = true;
          if (touchesKnown || !lastElement) break;
          continue;
        }
        if (mutationCanChangeCurrent(record, classificationCache)) {
          relevant = true;
          if (touchesKnown || !lastElement) break;
        }
      }
      if (!relevant) return;
      queuedKnownRowMutation = queuedKnownRowMutation || touchesKnown;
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

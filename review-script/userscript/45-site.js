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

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

  function styleValue(node, property) {
    if (!node?.style) return undefined;
    if (typeof node.style.getPropertyValue === 'function' && property.startsWith('--')) {
      const value = node.style.getPropertyValue(property);
      return value || undefined;
    }
    return node.style[property];
  }

  function setStyle(node, property, value) {
    if (!node?.style) return;
    if (property.startsWith('--') && typeof node.style.setProperty === 'function') node.style.setProperty(property, value);
    else node.style[property] = value;
  }

  function restoreStyle(node, property, value) {
    if (!node?.style) return;
    if (value == null || value === '') {
      if (property.startsWith('--') && typeof node.style.removeProperty === 'function') node.style.removeProperty(property);
      else node.style[property] = '';
    } else setStyle(node, property, value);
  }

  function createLayoutController(options = {}) {
    const documentLike = options.document || global?.document;
    const view = documentLike?.defaultView || global;
    const editor = element(options.editor, documentLike, '.editor');
    const sidebar = element(options.sidebar, documentLike, '.sidebar-right');
    const handle = element(options.handle, documentLike, '[data-sorcery-layout-resize],.sorcery-layout-resize-handle');
    const container = element(options.container, documentLike, '.main > .row') || editor?.parentNode || null;
    const storage = options.storage || null;
    const key = options.storageKey || WIDTH_KEY;
    const settings = { ...DEFAULTS, ...options, container };
    const initial = clampSidebarWidth(options.initialWidth != null ? options.initialWidth : readStorage(storage, key, DEFAULTS.initialWidth), settings);
    const properties = ['width', 'flexBasis', 'maxWidth', 'minWidth', 'cursor', 'touchAction', '--pt-sidebar-right-width'];
    const saved = new Map();
    [editor, sidebar, handle].forEach(node => {
      if (!node) return;
      saved.set(node, new Map(properties.map(property => [property, styleValue(node, property)])));
    });
    let width = initial;
    let destroyed = false;
    let activePointer = null;
    let startWidth = width;
    let startX = 0;
    const change = typeof options.onChange === 'function' ? options.onChange : () => {};

    function apply(next, persist = false) {
      if (destroyed) return width;
      width = clampSidebarWidth(next, settings);
      const px = `${Math.round(width)}px`;
      // Keep both columns on the same explicit variable so a flex/grid site
      // can consume it without relying on a guessed ancestor selector.
      setStyle(sidebar, '--pt-sidebar-right-width', px);
      setStyle(editor, '--pt-sidebar-right-width', px);
      setStyle(sidebar, 'width', px);
      setStyle(sidebar, 'flexBasis', px);
      setStyle(sidebar, 'maxWidth', px);
      setStyle(editor, 'width', `calc(100% - ${px})`);
      setStyle(editor, 'flexBasis', `calc(100% - ${px})`);
      change(width, { width, persisted: Boolean(persist), source: persist ? 'pointerup' : 'programmatic' });
      if (persist) writeStorage(storage, key, width);
      return width;
    }
    function pointerIdOf(event) { return event?.pointerId == null ? 1 : event.pointerId; }
    function begin(event) {
      if (destroyed || !handle || (event?.button != null && event.button !== 0)) return;
      activePointer = pointerIdOf(event);
      startWidth = width;
      startX = finite(event?.clientX, 0);
      try { handle.setPointerCapture?.(activePointer); } catch (_) { /* unsupported in test DOM */ }
      setStyle(handle, 'cursor', 'col-resize');
      event?.preventDefault?.();
    }
    function move(event) {
      if (activePointer == null || pointerIdOf(event) !== activePointer) return;
      const next = startWidth + (startX - finite(event?.clientX, startX));
      apply(next, false);
      event?.preventDefault?.();
    }
    function finish(event, persist = true) {
      if (activePointer == null || (event?.pointerId != null && pointerIdOf(event) !== activePointer)) return;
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

    return {
      getWidth: () => width,
      setWidth: (next, setOptions = {}) => apply(next, Boolean(setOptions.persist)),
      clampWidth: next => clampSidebarWidth(next, settings),
      isDragging: () => activePointer != null,
      editor,
      sidebar,
      handle,
      destroy() {
        if (destroyed) return;
        destroyed = true;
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
        saved.forEach((values, node) => values.forEach((value, property) => restoreStyle(node, property, value)));
      },
    };

  }

  return { WIDTH_KEY, DEFAULTS, clampSidebarWidth, createLayoutController };
});

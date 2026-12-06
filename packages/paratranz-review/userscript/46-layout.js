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

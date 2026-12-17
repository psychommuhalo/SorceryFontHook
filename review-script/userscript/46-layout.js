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

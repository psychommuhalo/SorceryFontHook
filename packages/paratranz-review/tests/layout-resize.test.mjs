import assert from 'node:assert/strict';
import test from 'node:test';
import layout from '../userscript/46-layout.js';

class Element {
  constructor(ownerDocument, tagName = 'div') {
    this.ownerDocument = ownerDocument;
    this.tagName = tagName.toUpperCase();
    this.style = {
      setProperty: (name, value) => { this.style[name] = String(value); },
      removeProperty: (name) => { delete this.style[name]; },
    };
    this.listeners = {};
    this.attributes = {};
    this.parentNode = null;
    this.children = [];
    this.clientWidth = 1000;
    this.rect = { left: 0, top: 0, width: 1000, height: 700 };
    this.capture = [];
    this.released = [];
  }
  addEventListener(type, listener) { (this.listeners[type] ||= []).push(listener); }
  removeEventListener(type, listener) { this.listeners[type] = (this.listeners[type] || []).filter(item => item !== listener); }
  dispatch(type, event = {}) {
    const payload = { ...event, type, target: event.target || this, currentTarget: this };
    for (const listener of (this.listeners[type] || []).slice()) listener(payload);
  }
  setPointerCapture(id) { this.capture.push(id); }
  releasePointerCapture(id) { this.released.push(id); }
  setAttribute(name, value) { this.attributes[name] = String(value); }
  getAttribute(name) { return this.attributes[name] ?? null; }
  appendChild(child) { this.children.push(child); child.parentNode = this; return child; }
  insertBefore(child, before) {
    const index = before ? this.children.indexOf(before) : -1;
    if (index < 0) this.children.push(child); else this.children.splice(index, 0, child);
    child.parentNode = this;
    return child;
  }
  remove() { this.parentNode && (this.parentNode.children = this.parentNode.children.filter(item => item !== this)); this.parentNode = null; }
  getBoundingClientRect() { return { ...this.rect, right: this.rect.left + this.rect.width, bottom: this.rect.top + this.rect.height }; }
}

class Document extends Element {
  constructor(width = 1000) {
    super(null, 'document');
    this.ownerDocument = this;
    this.documentElement = { clientWidth: width };
    this.defaultView = { innerWidth: width, addEventListener: (...args) => this.addEventListener(...args), removeEventListener: (...args) => this.removeEventListener(...args) };
    this.body = new Element(this, 'body');
    this.body.clientWidth = width;
  }
  createElement(tagName) { return new Element(this, tagName); }
  querySelector(selector) {
    if (selector === '.editor') return this.editor || null;
    if (selector === '.sidebar-right') return this.sidebar || null;
    return null;
  }
}

function harness(options = {}) {
  const document = new Document(options.viewportWidth || 1000);
  const editor = new Element(document, 'main'); editor.className = 'editor'; editor.rect.width = 700;
  const sidebar = new Element(document, 'aside'); sidebar.className = 'sidebar-right'; sidebar.rect.width = 300;
  const handle = new Element(document, 'div'); handle.className = 'resize-handle';
  document.editor = editor; document.sidebar = sidebar;
  document.body.appendChild(editor); document.body.appendChild(handle); document.body.appendChild(sidebar);
  const storage = options.storage || { value: null, get(_key, fallback) { return this.value ?? fallback; }, set(_key, value) { this.value = value; } };
  return { document, editor, sidebar, handle, storage };
}

test('clamps width to viewport while preserving a usable editor on small screens', () => {
  assert.equal(layout.clampSidebarWidth(900, { viewportWidth: 1000, minWidth: 240, maxWidth: 700, minEditorWidth: 360 }), 640);
  assert.equal(layout.clampSidebarWidth(500, { viewportWidth: 540, minWidth: 240, maxWidth: 700, minEditorWidth: 360 }), 180);
});

test('clamp uses the inner editor row width when the page has a narrower main column', () => {
  const container = { clientWidth: 564, getBoundingClientRect: () => ({ width: 564 }) };
  assert.equal(layout.clampSidebarWidth(320, { container, minWidth: 240, maxWidth: 560, minEditorWidth: 360 }), 204);
  assert.equal(layout.clampSidebarWidth(100, { container, minWidth: 240, maxWidth: 560, minEditorWidth: 360 }), 204);
});

test('controller auto-binds the editor row as the clamp container', () => {
  const h = harness();
  const row = new Element(h.document, 'div'); row.rect.width = 564; row.clientWidth = 564;
  row.appendChild(h.editor); row.appendChild(h.handle); row.appendChild(h.sidebar);
  const controller = layout.createLayoutController({ document: h.document, editor: h.editor, sidebar: h.sidebar, handle: h.handle, initialWidth: 500, minEditorWidth: 360, minWidth: 240 });
  assert.equal(controller.getWidth(), 204);
  controller.destroy();
});

test('drag uses pointer capture and applies CSS width to editor and sidebar containers', () => {
  const h = harness();
  const controller = layout.createLayoutController({ document: h.document, editor: h.editor, sidebar: h.sidebar, handle: h.handle, viewportWidth: 1000, initialWidth: 300, minWidth: 240, maxWidth: 700, minEditorWidth: 300 });
  h.handle.dispatch('pointerdown', { button: 0, pointerId: 7, clientX: 700 });
  assert.deepEqual(h.handle.capture, [7]);
  h.handle.dispatch('pointermove', { pointerId: 7, clientX: 600, preventDefault() {} });
  assert.equal(controller.getWidth(), 400);
  assert.equal(h.sidebar.style.width, '400px');
  assert.equal(h.sidebar.style.flexBasis, '400px');
  assert.equal(h.sidebar.style['--pt-sidebar-right-width'], '400px');
  assert.equal(h.editor.style['--pt-sidebar-right-width'], '400px');
  h.handle.dispatch('pointerup', { pointerId: 7 });
  assert.deepEqual(h.handle.released, [7]);
  controller.destroy();
});

test('loads and saves width through an injected persistence adapter', () => {
  const h = harness({ storage: { value: 420, get(_key, fallback) { return this.value ?? fallback; }, set(_key, value) { this.value = value; } } });
  const controller = layout.createLayoutController({ document: h.document, editor: h.editor, sidebar: h.sidebar, handle: h.handle, viewportWidth: 1000, storage: h.storage, minWidth: 240, maxWidth: 700, minEditorWidth: 300 });
  assert.equal(controller.getWidth(), 420);
  h.handle.dispatch('pointerdown', { button: 0, pointerId: 8, clientX: 700 });
  h.handle.dispatch('pointermove', { pointerId: 8, clientX: 650, preventDefault() {} });
  h.handle.dispatch('pointerup', { pointerId: 8 });
  assert.equal(h.storage.value, 470);
  controller.destroy();
});

test('destroy removes pointer and viewport listeners and restores inline styles', () => {
  const h = harness();
  h.sidebar.style.width = '123px';
  const controller = layout.createLayoutController({ document: h.document, editor: h.editor, sidebar: h.sidebar, handle: h.handle, viewportWidth: 1000, initialWidth: 300 });
  assert.ok(h.handle.listeners.pointerdown?.length);
  controller.destroy();
  assert.equal(h.handle.listeners.pointerdown?.length || 0, 0);
  assert.equal(h.handle.listeners.pointermove?.length || 0, 0);
  assert.equal(h.sidebar.style.width, '123px');
});

test('pointer cancel and lost capture stop updates without persisting a transient width', () => {
  const h = harness({ storage: { value: null, get(_key, fallback) { return this.value ?? fallback; }, set(_key, value) { this.value = value; } } });
  const controller = layout.createLayoutController({ document: h.document, editor: h.editor, sidebar: h.sidebar, handle: h.handle, viewportWidth: 1000, initialWidth: 300, storage: h.storage });
  for (const finishEvent of ['pointercancel', 'lostpointercapture']) {
    h.handle.dispatch('pointerdown', { button: 0, pointerId: 11, clientX: 700 });
    h.handle.dispatch('pointermove', { pointerId: 11, clientX: 650, preventDefault() {} });
    const stoppedAt = controller.getWidth();
    h.handle.dispatch(finishEvent, { pointerId: 11 });
    h.handle.dispatch('pointermove', { pointerId: 11, clientX: 400, preventDefault() {} });
    assert.equal(controller.getWidth(), stoppedAt);
    assert.equal(h.storage.value, null);
  }
  controller.destroy();
});

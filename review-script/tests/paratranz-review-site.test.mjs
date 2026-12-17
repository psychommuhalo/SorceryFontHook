import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';
import core from '../userscript/15-core.js';
import popout from '../userscript/47-popout.js';

const source = fs.readFileSync(new URL('../userscript/45-site.js', import.meta.url), 'utf8');

class Node {
  constructor(document, tagName = 'div') {
    this.ownerDocument = document;
    this.tagName = tagName.toUpperCase();
    this.children = [];
    this.parentElement = null;
    this.attributes = {};
    this.listeners = {};
    this.style = {};
    this.className = '';
    this.textContent = '';
    this.hidden = false;
  }
  appendChild(child) { child.parentElement = this; this.children.push(child); return child; }
  insertBefore(child, before) { child.parentElement = this; const index = before ? this.children.indexOf(before) : -1; if (index < 0) this.children.push(child); else this.children.splice(index, 0, child); return child; }
  remove() { if (this.parentElement) this.parentElement.children = this.parentElement.children.filter(item => item !== this); this.parentElement = null; }
  setAttribute(name, value) { this.attributes[name] = String(value); }
  getAttribute(name) { return this.attributes[name] ?? null; }
  removeAttribute(name) { delete this.attributes[name]; }
  addEventListener(type, listener, capture = false) { (this.listeners[type] ||= []).push({ listener, capture }); }
  removeEventListener(type, listener) { this.listeners[type] = (this.listeners[type] || []).filter(item => item.listener !== listener); }
  dispatchEvent(event) {
    const payload = { ...event, target: event.target || this, preventDefault() {}, stopPropagation() {} };
    const path = [];
    for (let node = this; node; node = node.parentElement) path.push(node);
    for (const capture of [true, false]) {
      for (const node of capture ? path.slice().reverse() : path) {
        for (const entry of (node.listeners[payload.type] || []).slice()) {
          if (entry.capture === capture) entry.listener(payload);
        }
      }
    }
    return true;
  }
  click() { this.clicked = true; this.dispatchEvent({ type: 'click', target: this }); }
  cloneNode(deep = false) { const copy = new Node(this.ownerDocument, this.tagName); copy.textContent = this.textContent; copy.className = this.className; copy.hidden = this.hidden; copy.style = { ...this.style }; copy.attributes = { ...this.attributes }; if (deep) this.children.forEach(child => copy.appendChild(child.cloneNode(true))); return copy; }
  get classList() { return { toggle: (name, value) => { const values = new Set(this.className.split(/\s+/).filter(Boolean)); if (value) values.add(name); else values.delete(name); this.className = [...values].join(' '); } }; }
  matches(selector) {
    const value = selector.trim();
    if (!value) return false;
    const tag = value.match(/^[a-z][\w-]*/i)?.[0];
    if (tag && this.tagName.toLowerCase() !== tag.toLowerCase()) return false;
    for (const className of value.match(/\.([\w-]+)/g) || []) if (!this.className.split(/\s+/).includes(className.slice(1))) return false;
    for (const [, name, expected] of value.matchAll(/\[([\w-]+)(?:=["']?([^\]"']+)["']?)?\]/g)) {
      const actual = this.getAttribute(name);
      if (actual == null || (expected && actual !== expected)) return false;
    }
    return Boolean(tag || value.startsWith('.') || value.startsWith('['));
  }
  querySelectorAll(selector) {
    const selectors = selector.split(','); const result = [];
    const visit = node => { node.children.forEach(child => { if (selectors.some(part => child.matches(part))) result.push(child); visit(child); }); };
    visit(this); return result;
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
}

class Document extends Node {
  constructor(location) {
    super(null, '#document');
    this.ownerDocument = this;
    this.documentElement = this.appendChild(new Node(this, 'html'));
    this.body = new Node(this, 'body');
    this.documentElement.appendChild(this.body);
    this.location = location;
    this.listeners = {};
    this.defaultView = {
      location,
      history: {
        pushState: (_state, _title, value) => { location.href = `https://paratranz.cn${value}`; },
        replaceState: (_state, _title, value) => { location.href = `https://paratranz.cn${value}`; },
      },
      PopStateEvent: class { constructor(type, { state }) { this.type = type; this.state = state; } },
      addEventListener: (...args) => this.addEventListener(...args),
      removeEventListener: (...args) => this.removeEventListener(...args),
      dispatchEvent: event => this.dispatchEvent(event),
      queueMicrotask,
    };
  }
  createElement(tagName) { return new Node(this, tagName); }
  getElementById(id) { return this.querySelector(`[id="${id}"]`); }
}

function load(documentLike, location = documentLike.location) {
  const observers = [];
  class Observer {
    constructor(callback) { observers.push(this); this.callback = callback; }
    observe(node, options) { this.node = node; this.options = options; }
    disconnect() { this.disconnected = true; }
  }
  const context = { URL, console, document: documentLike, location, globalThis: null,
    MutationObserver: Observer, SorceryParaTranz: { core } };
  context.globalThis = context;
  vm.runInNewContext(source, context, { filename: '45-site.js' });
  return { site: context.SorceryParaTranz.site, observers };
}

const locationOf = () => ({ href: 'https://paratranz.cn/projects/42/strings?file=9&page=1', pathname: '/projects/42/strings', search: '?file=9&page=1' });

test('derives project and file identity from the current route', () => {
  const documentLike = new Document(locationOf()); const { site } = load(documentLike);
  assert.equal(site.projectIdFromLocation(documentLike.location), 42);
  assert.equal(site.currentFileId(documentLike.location), 9);
  assert.equal(typeof site.projectIdFromLocation, 'function');
  assert.equal(site.projectIdFromLocation({ href: 'https://paratranz.cn/projects/751/strings' }), 751);
  assert.equal(site.projectIdFromLocation({ href: 'https://example.com/projects/42/strings' }), null);
});

test('returns the active grid row with a numeric native id', () => {
  const documentLike = new Document(locationOf()); const row = documentLike.createElement('div');
  row.className = 'string active'; row.setAttribute('data-string-id', '73'); row.setAttribute('title', 'entry.key\nSource\n译文'); documentLike.body.appendChild(row);
  const { site } = load(documentLike); const current = site.currentStringRow(documentLike);
  assert.equal(current.key, 'entry.key');
  assert.equal(current.id, 73);
  assert.equal(typeof current.id, 'number');
  assert.equal(current.translation, '译文');
});

test('uses the native translation control while keeping editor identity', () => {
  const documentLike = new Document(locationOf()); const editor = documentLike.createElement('section'); editor.className = 'editor';
  const component = documentLike.createElement('div'); component.className = 'string-editor';
  component.__vue__ = { item: { id: 74, key: 'editor.key', original: 'Editor source', fileId: 9 } };
  const textarea = documentLike.createElement('textarea'); textarea.className = 'translation'; textarea.value = '当前译文';
  editor.appendChild(component); editor.appendChild(textarea); documentLike.body.appendChild(editor);
  const { site } = load(documentLike); const current = site.currentStringRow(documentLike);
  assert.equal(current.id, 74); assert.equal(current.key, 'editor.key'); assert.equal(current.translation, '当前译文');
});

test('observes native clicks, DOM mutations and SPA history through one observer', async () => {
  const documentLike = new Document(locationOf()); const first = documentLike.createElement('div'); const second = documentLike.createElement('div');
  first.className = 'string active'; first.setAttribute('title', 'first\nA\n甲'); first.setAttribute('data-string-id', '1');
  second.className = 'string'; second.setAttribute('title', 'second\nB\n乙'); second.setAttribute('data-string-id', '2'); documentLike.body.appendChild(first); documentLike.body.appendChild(second);
  const { site, observers } = load(documentLike);
  const history = documentLike.defaultView.history;
  const { pushState, replaceState } = history;
  const seen = [];
  const stop = site.observeCurrent({ document: documentLike, onChange: row => seen.push([row?.key, row?.fileId]) });
  assert.equal(observers.length, 1);
  const [observer] = observers;
  assert.equal(observer.node, documentLike.documentElement);
  await Promise.resolve(); assert.deepEqual(seen, [['first', 9]]);
  first.className = 'string'; second.className = 'string active'; second.click();
  observer.callback([{ type: 'attributes', target: second }]);
  await Promise.resolve(); assert.deepEqual(seen, [['first', 9], ['second', 9]]);
  history.pushState({}, '', '/projects/42/strings?file=10');
  await Promise.resolve(); assert.deepEqual(seen.at(-1), ['second', 10]);
  history.replaceState({}, '', '/projects/42/strings?file=11');
  await Promise.resolve(); assert.deepEqual(seen.at(-1), ['second', 11]);
  const mounted = documentLike.body.appendChild(documentLike.createElement('section'));
  mounted.setAttribute(`data-${site.TAB_MARKER}`, 'panel');
  const field = mounted.appendChild(documentLike.createElement('textarea'));
  field.dispatchEvent({ type: 'input' });
  observer.callback([{ type: 'childList', target: mounted }]);
  await Promise.resolve(); assert.equal(seen.length, 4);
  stop();
  assert.equal(observer.disconnected, true);
  assert.equal(history.pushState, pushState);
  assert.equal(history.replaceState, replaceState);
});

test('selects the live editor over a hidden transition and stale Vue identity', () => {
  const documentLike = new Document(locationOf());
  const hidden = documentLike.body.appendChild(documentLike.createElement('div'));
  hidden.hidden = true;
  const stale = hidden.appendChild(documentLike.createElement('div'));
  stale.className = 'string-editor';
  stale.__vue__ = { item: { id: 5, key: 'old.key', file: 9 } };
  stale.appendChild(documentLike.createElement('textarea'));
  const editor = documentLike.body.appendChild(documentLike.createElement('div'));
  editor.className = 'editor';
  editor.setAttribute('data-string-id', 6);
  editor.setAttribute('data-key', 'stale.root');
  const component = editor.appendChild(documentLike.createElement('div'));
  component.className = 'string-editor';
  component.__vue__ = { item: { id: 6, key: 'stale.root', file: 9 } };
  const control = component.appendChild(documentLike.createElement('textarea'));
  control.setAttribute('data-string-id', '7');
  control.setAttribute('data-string-key', 'live.key');
  control.value = '';
  const { site } = load(documentLike);
  const current = site.currentStringRow(documentLike);
  assert.equal(current.control, control);
  assert.equal(current.id, 7);
  assert.equal(current.key, 'live.key');
  assert.equal(current.translation, '');
  assert.equal(current.fileId, 9);
});

test('hides native tab content while review is shown and restores it on native tab click', () => {
  const documentLike = new Document(locationOf()); const sidebar = documentLike.createElement('aside'); sidebar.className = 'sidebar-right';
  const tabs = sidebar.appendChild(documentLike.createElement('div')); tabs.setAttribute('role', 'tablist');
  const history = tabs.appendChild(documentLike.createElement('button')); history.textContent = '历史'; history.setAttribute('role', 'tab'); history.setAttribute('aria-controls', 'history-panel'); history.setAttribute('aria-selected', 'true');
  const glossary = tabs.appendChild(documentLike.createElement('button')); glossary.textContent = '术语'; glossary.setAttribute('role', 'tab'); glossary.setAttribute('aria-controls', 'glossary-panel');
  const content = sidebar.appendChild(documentLike.createElement('div')); content.className = 'tab-content';
  const historyPanel = content.appendChild(documentLike.createElement('section')); historyPanel.setAttribute('id', 'history-panel'); historyPanel.setAttribute('role', 'tabpanel');
  const glossaryPanel = content.appendChild(documentLike.createElement('section')); glossaryPanel.setAttribute('id', 'glossary-panel'); glossaryPanel.setAttribute('role', 'tabpanel'); glossaryPanel.hidden = true;
  documentLike.body.appendChild(sidebar);
  const host = documentLike.createElement('section'); const { site } = load(documentLike); let shown = 0;
  assert.equal(site.findTabReference(documentLike, sidebar), history);
  const controller = site.mountPanel({ document: documentLike, element: host, reference: history, onShow: () => { shown += 1; } });
  assert.ok(controller?.destroy);
  assert.equal(controller.tab.getAttribute('aria-controls'), host.getAttribute('id'));
  assert.equal(controller.tab.getAttribute('aria-selected'), 'false');
  controller.tab.click();
  assert.equal(shown, 1); assert.equal(host.hidden, false);
  const marker = `data-${site.TAB_MARKER}`;
  assert.equal(content.getAttribute(marker), 'content');
  assert.equal(host.children[0].textContent, `[${marker}="content"]:has(> [${marker}="panel"]:not([hidden])) > :not([${marker}="panel"]) {display:none!important}`);
  assert.equal(host.parentElement, historyPanel.parentElement);
  assert.equal(host.parentElement, glossaryPanel.parentElement);
  assert.equal(historyPanel.hidden, false);
  assert.equal(glossaryPanel.hidden, true);
  const remounted = content.appendChild(documentLike.createElement('section'));
  assert.equal(remounted.parentElement, host.parentElement);
  assert.equal(remounted.getAttribute(marker), null);
  glossary.addEventListener('click', () => {
    assert.equal(host.hidden, true);
    assert.equal(history.getAttribute('aria-selected'), 'true');
  });
  glossary.click();
  assert.equal(host.hidden, true); assert.equal(historyPanel.hidden, false); assert.equal(glossaryPanel.hidden, true);
  controller.destroy(); assert.equal(host.parentElement, null);
  assert.equal(content.getAttribute(marker), null);
});

test('navigates by the shared row identity and uses the row file', () => {
  const documentLike = new Document(locationOf()); const history = documentLike.createElement('div'); history.className = 'string active'; history.setAttribute('data-key', 'known.key'); history.setAttribute('data-string-id', '8'); documentLike.body.appendChild(history);
  const { site } = load(documentLike); assert.equal(site.currentStringRow(documentLike).id, 8); assert.equal(typeof site.currentStringRow(documentLike).element.click, 'function'); const result = site.navigateTo({ key: 'known.key', id: 8, fileId: 9 });
  assert.equal(result.status, 'clicked'); assert.equal(history.clicked, true);
  history.clicked = false;
  let changes = 0;
  documentLike.defaultView.addEventListener('popstate', () => { changes += 1; });
  const other = site.navigateTo({ key: 'remote.key', id: 8, fileId: 9, element: history });
  assert.equal(other.status, 'navigated');
  assert.equal(history.clicked, false);
  assert.equal(changes, 1);
  assert.match(documentLike.location.href, /id=8/);
  assert.doesNotMatch(documentLike.location.href, /page=/);
  assert.equal(site.navigateTo({ key: 'known.key', id: 9, fileId: 10 }).status, 'navigated');
  assert.equal(history.clicked, false);
  assert.match(documentLike.location.href, /file=10/);
  assert.match(documentLike.location.href, /id=9/);
});

test('reuses only an accessible about:blank popout', () => {
  const opened = [];
  const child = () => ({
    location: { href: 'about:blank' }, document: { body: {} },
    focus() { this.focused = true; }, close() { this.closed = true; },
  });
  const open = (url, name, features) => {
    assert.equal(url, 'about:blank');
    assert.equal(name, '_blank');
    assert.doesNotMatch(features, /noopener|noreferrer/);
    const target = child();
    opened.push(target);
    return target;
  };
  assert.equal(popout.open({ open: () => null }), null);
  const first = popout.open({ open });
  assert.equal(first, opened[0]);
  assert.equal(popout.open({ open }), first);
  assert.equal(first.focused, true);
  assert.equal(opened.length, 1);
  Object.defineProperty(first, 'location', { get() { throw new Error('cross-origin'); } });
  const second = popout.open({ open });
  assert.equal(second, opened[1]);
  assert.equal(first.closed, undefined);
  popout.close();
  assert.equal(second.closed, true);
});

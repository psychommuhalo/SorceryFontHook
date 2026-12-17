import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';
const camel = name => name.replace(/-([a-z])/g, (_, char) => char.toUpperCase());
class Element {
  children = []; attributes = {}; dataset = {}; style = {}; listeners = {}; textContent = ''; value = '';
  constructor(doc, tag) { this.ownerDocument = doc; this.tagName = tag.toUpperCase(); }
  get isConnected() { return this === this.ownerDocument || Boolean(this.parentNode?.isConnected); }
  get nextSibling() { return this.parentNode.children[this.parentNode.children.indexOf(this) + 1] ?? null; }
  get classList() { return { add: name => this.classList.toggle(name, true), toggle: (name, on) => {
    const names = new Set((this.className || '').split(/\s+/).filter(Boolean));
    if (on) names.add(name); else names.delete(name);
    this.className = [...names].join(' ');
  } }; }
  setAttribute(name, value) {
    this.attributes[name] = String(value);
    if (name === 'class') this.className = value;
    if (name === 'id') this.id = value;
    if (name.startsWith('data-')) this.dataset[camel(name.slice(5))] = String(value);
    if (name === 'disabled' || name === 'hidden') this[name] = true;
  }
  getAttribute(name) {
    if (name.startsWith('data-')) return this.dataset[camel(name.slice(5))] ?? null;
    return (name === 'id' ? this.id : this.attributes[name]) ?? null;
  }
  removeAttribute(name) { delete this.attributes[name]; if (name.startsWith('data-')) delete this.dataset[camel(name.slice(5))]; }
  matches(selector) {
    return selector.split(',').some(part => {
      const tag = part.match(/^[\w-]+/)?.[0];
      return (!tag || this.tagName === tag.toUpperCase())
        && [...part.matchAll(/\.([\w-]+)/g)].every(([, name]) => this.className?.split(/\s+/).includes(name))
        && [...part.matchAll(/\[([\w-]+)(?:="?([^"\]]+)"?)?\]/g)].every(([, name, value]) =>
          value === undefined ? this.getAttribute(name) !== null : this.getAttribute(name) === value);
    });
  }
  closest(selector) { return this.matches(selector) ? this : this.parentNode?.closest(selector); }
  querySelectorAll(selector) { return this.children.flatMap(child => [...(child.matches(selector) ? [child] : []), ...child.querySelectorAll(selector)]); }
  querySelector(selector) { return this.querySelectorAll(selector)[0] ?? null; }
  insertBefore(child, before) {
    child.remove();
    this.children.splice(before ? this.children.indexOf(before) : this.children.length, 0, child);
    child.parentNode = this;
  }
  append(...children) { children.forEach(child => this.insertBefore(child, null)); }
  appendChild(child) { this.append(child); return child; }
  replaceChildren(...children) { [...this.children].forEach(child => child.remove()); this.append(...children); }
  remove() { if (this.parentNode) this.parentNode.children.splice(this.parentNode.children.indexOf(this), 1); this.parentNode = null; }
  cloneNode() { const copy = this.ownerDocument.createElement(this.tagName); Object.entries(this.attributes).forEach(pair => copy.setAttribute(...pair)); return copy; }
  addEventListener(type, fn, capture = false) { (this.listeners[type] ||= new Map()).set(fn, capture === true); }
  removeEventListener(type, fn) { this.listeners[type]?.delete(fn); }
  emit(type) {
    let stopped = false;
    const event = { target: this, defaultPrevented: false, stopPropagation() { stopped = true; }, preventDefault() { this.defaultPrevented = true; } };
    const path = [];
    for (let node = this; node; node = node.parentNode) path.push(node);
    for (const node of [...path].reverse()) for (const [fn, capture] of node.listeners[type] || []) if (capture && !stopped) fn(event);
    for (const node of path) {
      if (stopped) break;
      node['on' + type]?.(event);
      for (const [fn, capture] of node.listeners[type] || []) if (!capture && !stopped) fn(event);
    }
    return event;
  }
  set innerHTML(markup) {
    this.replaceChildren();
    const stack = [this];
    for (const token of markup.match(/<[^>]+>|[^<]+/g)) {
      if (token.startsWith('</')) stack.pop();
      else if (!token.startsWith('<')) stack.at(-1).textContent += token.trim();
      else {
        const [, tag, attrs] = token.match(/^<([\w-]+)([^>]*)>$/);
        const node = stack.at(-1).appendChild(this.ownerDocument.createElement(tag));
        for (const [, name, value] of attrs.matchAll(/([\w-]+)(?:="([^"]*)")?/g)) node.setAttribute(name, value ?? '');
        if (tag !== 'input') stack.push(node);
      }
    }
  }
}
const tick = () => new Promise(resolve => setImmediate(resolve));
const origin = 'https://paratranz.cn';
const row = (id, key, original, translation) => ({ id, key, original, translation, stage: 2 });
function mount(t) {
  const groups = { 17: [row(1, 'a.__template__', 'Go ⟦X⟧', '去⟦X⟧'), row(2, 'a.walk', 'walk', '走'), row(3, 'a.run', 'run', '跑')],
    18: [row(4, 'a.__template__', 'Return', '返回')] };
  const storage = new Map([['sorcery-paratranz-settings', { theme: 'dark', showEnglishSentence: false }]]);
  const document = new Element(null, 'document');
  document.ownerDocument = document;
  document.createElement = tag => new Element(document, tag);
  document.createElementNS = (_, tag) => document.createElement(tag);
  document.getElementById = id => document.querySelector('[id="' + id + '"]');
  document.innerHTML = '<head></head><body><aside class="sidebar-right"><div><button role="tab" aria-selected="true">历史</button></div><div class="tab-content"></div></aside><div class="string-editor"></div><div class="string active"></div></body>';
  document.head = document.querySelector('head');
  const location = new URL(origin + '/projects/9/strings?file=17');
  const reads = [], writes = [], failures = new Set();
  const lookup = path => Object.values(groups).flat().find(item => item.id === Number(path.split('/').at(-1)));
  document.querySelector('.string-editor').__vue__ = { user: { id: 5 }, $req: {
    async get(path) { return { ...lookup(path) }; },
    async put(path, body) {
      writes.push([path, { ...body }]);
      const item = lookup(path);
      if (failures.delete(item.id)) throw Object.assign(new Error('rejected'), { status: 403 });
      return { ...Object.assign(item, body), uid: 5 };
    },
  } };
  const context = vm.createContext({ document, location, URL, queueMicrotask, window: new EventTarget(),
    history: { pushState(_state, _title, url) { location.href = origin + url; } },
    GM_getValue: key => storage.get(key), GM_setValue: (key, value) => storage.set(key, structuredClone(value)),
    async fetch(url, { headers }) {
      reads.push([url, headers.Authorization]);
      const fileId = new URL(url).pathname.match(/\/files\/(\d+)\/translation$/)?.[1];
      const data = fileId ? groups[fileId] : [{ id: 17, name: 'A.csv' }, { id: 18, name: 'B.csv' }];
      return { ok: true, json: async () => structuredClone(data) };
    },
    SorceryParaTranz: { bundle: { VERSION: 'fixture' }, topologyDelta: { load: async () => ({ v: 3, d: {
      'A.csv.json': { 'a.__template__': [[0, 'seq', ['~walk', '~run']]] },
    } }) } },
  });
  for (const name of ['15-core', '20-api', '25-routes', '30-sentences', '40-flow', '45-site', '47-popout',
    '49-structured-edit', '50-ui-panel', '51-ui-writeback', '52-ui-settings']) {
    vm.runInContext(readFileSync(new URL('../userscript/' + name + '.js', import.meta.url), 'utf8'), context, { filename: name + '.js' });
  }
  function select(file, id) {
    document.querySelector('.string').setAttribute('data-id', id);
    context.history.pushState({}, '', '/projects/9/strings?file=' + file);
  }
  const stop = context.SorceryParaTranz.ui.autoMount();
  t.after(stop);
  select(17, 2);
  const host = document.getElementById('sorcery-paratranz-review');
  return { host, tab: document.querySelector('[data-sorcery-paratranz-review-tab=tab]'),
    query: selector => host.querySelector(selector), select, reads, writes, failures, storage };
}
test('mounts the native tab, restores drafts across files, and retries just the pending rows', async t => {
  const { host, tab, query, select, reads, writes, failures } = mount(t);
  assert.deepEqual([host.parentNode.className, tab.getAttribute('aria-controls'), host.hidden, reads], ['tab-content', host.id, true, []]);
  tab.emit('click'); await tick();
  assert.equal(host.hidden, false);
  assert.deepEqual([query('.pt-source').textContent, Boolean(query('.pt-flow-svg'))], ['Go ⟦X⟧', true]);
  const input = id => query('textarea[data-row-id=' + id + ']');
  const edit = (id, value) => { input(id).value = value; input(id).emit('input'); };
  const save = query('[data-action=save]');
  assert.deepEqual([input(2).getAttribute('aria-current'), save.disabled], ['true', true]);
  edit(1, '前往'); edit(2, '慢行'); edit(3, '');
  select(18, 4); await tick();
  assert.deepEqual([input(4).value, save.disabled], ['返回', true]);
  select(17, 3); await tick();
  assert.deepEqual([input(1).value, input(2).value, input(3).value], ['前往', '慢行', '']);
  assert.equal(save.textContent, '保存 (3)');
  const update = (id, translation) => ['/projects/9/strings/' + id, { translation }];
  failures.add(2); save.emit('click'); await tick();
  assert.deepEqual(writes, [update(1, '前往⟦X⟧'), update(2, '慢行')]);
  assert.match(query('.pt-status').textContent, /403/);
  assert.equal(save.textContent, '保存 (2)');
  save.emit('click'); await tick();
  assert.deepEqual(writes.slice(2), [update(2, '慢行'), update(3, '')]);
  assert.deepEqual([query('.pt-status').textContent, save.disabled], ['已保存', true]);
});
test('settings persist and token submit and clear refresh the mounted panel', async t => {
  const { host, tab, query, reads, storage } = mount(t);
  tab.emit('click'); await tick();
  assert.deepEqual([host.dataset.theme, query('.pt-source').hidden], ['dark', true]);
  const toggle = query('[data-action=settings]');
  toggle.emit('click');
  assert.equal(toggle.getAttribute('aria-expanded'), 'true');
  const theme = query('select'), flow = query('[name=flowEnabled]'), token = query('[type=password]');
  theme.value = 'light'; flow.checked = false; flow.emit('change');
  assert.deepEqual(storage.get('sorcery-paratranz-settings'), { theme: 'light', showEnglishSentence: false, flowEnabled: false });
  assert.deepEqual([host.dataset.theme, query('.pt-flow').hidden], ['light', true]);
  const before = reads.length;
  token.value = ' Bearer fixture-token '; token.emit('change');
  assert.deepEqual([reads.length, storage.has('sorcery-paratranz-token')], [before, false]);
  assert.equal(query('form').emit('submit').defaultPrevented, true); await tick();
  assert.equal(storage.get('sorcery-paratranz-token'), 'fixture-token');
  assert.deepEqual([token.value, token.placeholder], ['', '已保存令牌']);
  assert.deepEqual(reads.slice(before).map(([, auth]) => auth), ['Bearer fixture-token', 'Bearer fixture-token']);
  query('form').querySelector('[type=button]').emit('click'); await tick();
  assert.deepEqual([storage.get('sorcery-paratranz-token'), token.placeholder], ['', 'ParaTranz API Token']);
  assert.deepEqual(reads.slice(before + 2).map(([, auth]) => auth), [undefined, undefined]);
});

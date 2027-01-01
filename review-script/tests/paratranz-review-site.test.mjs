import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';

import { Document } from './fixtures/assignment-document.mjs';

const source = ['15-core', '45-site'].map(name => fs.readFileSync(new URL('../userscript/' + name + '.js', import.meta.url), 'utf8')).join('\n');

const url = 'https://paratranz.cn/projects/14173/strings?file=9&page=1';
function page(html = '', globals) {
  const document = new Document();
  document.location = new URL(url);
  const create = document.createElement.bind(document);
  document.createElement = tag => {
    const node = create(tag);
    node.style = {};
    Object.defineProperties(node, {
      parentElement: { get: () => node.parentNode },
      isConnected: { get: () => document.body.contains(node) },
    });
    node.click = () => {
      node.clicked = true;
      node.dispatchEvent({ type: 'click' });
    };
    return node;
  };
  Object.assign(document.defaultView, globals);
  document.body.innerHTML = html;
  const find = selector => document.body.querySelector(selector);
  document.querySelector = find;
  document.querySelectorAll = selector => document.body.querySelectorAll(selector);
  const window = { document, URL, location: document.location, ...globals };
  vm.runInNewContext(source, { window, ...window });
  const { site } = window.SorceryParaTranz;
  const current = () => site.currentStringRow(document);
  const editor = () => site.currentEditorState(document);
  const fire = (type, target, options) => document.dispatchEvent({ type, target, ...options });
  const vue = item => find('.string-editor').__vue__ = { item };
  return { document, site, find, current, editor, fire, vue };
}

function observe(t, { site }, options = {}) {
  const frames = [];
  const seen = [];
  let mutate;
  class MutationObserver {
    constructor(callback) { mutate = callback; }
    observe() {}
    disconnect() {}
  }

  const stop = site.subscribeCurrent((row, event) => seen.push({ ...row, ...event }), {
    MutationObserver, requestAnimationFrame: callback => frames.push(callback), ...options,
  });
  t.after(stop);
  const flush = () => {
    assert.equal(frames.length, 1);
    frames.shift()();
  };
  const change = (target, addedNodes = [], removedNodes = []) => mutate([{ type: 'childList', target, addedNodes, removedNodes }]);
  function update(...args) {
    change(...args);
    flush();
  }
  return { seen, last: () => seen.at(-1), change, update, mutate, frames, flush, stop };
}

const row = (key = 'new', value = '列表译文', attrs = '', active = 'active') =>
  '<div class="string ' + active + '" title="' + key + '\nSource\n' + value + '" ' + attrs + '></div>';
const input = '<textarea class="translation"></textarea>';
const component = '<div class="string-editor"></div>';
const native = '<div class="editor">' + input + component + '</div>';
const item = { id: 73, key: 'new', original: 'Source', file: 9, translation: '服务器译文' };

test('Vue identity follows typing, IME completion, row changes and clicks on a list without IDs', t => {
  const p = page(native + '<div class="string"><span>label</span></div>');
  const { document, find, fire, current } = p;
  const vue = p.vue(item);
  const control = document.activeElement = find('textarea');
  control.value = '尚未提交';
  assert.partialDeepStrictEqual(current(), { id: 73, key: 'new', original: 'Source', translation: '尚未提交' });
  const { last, seen, mutate, flush } = observe(t, p);

  const query = document.querySelectorAll;
  document.querySelectorAll = () => assert.fail('typing scanned the page');
  for (let i = 0; i < 20; i++) {
    control.value = '输入' + i;
    fire('input', control);
  }
  assert.equal(last().translation, '输入19');
  const count = seen.length;
  control.value = '组字';
  fire('input', control, { isComposing: true });
  assert.equal(seen.length, count);
  fire('compositionend', control);
  assert.equal(last().translation, '组字');
  document.querySelectorAll = query;
  const label = find('span');
  const editorText = find('.string-editor').appendChild(document.createTextNode('value'));
  for (const [type, target] of [['characterData', label.children[0]], ['childList', label], ['attributes', label], ['characterData', editorText]]) {
    vue.item = { ...item, id: last().id + 1 };
    mutate([{ type, target, attributeName: 'title' }]);
    flush();
    assert.equal(last().id, vue.item.id);
  }
  vue.item = item;
  fire('input', control);
  assert.equal(last().id, 73);
  find('.string').setAttribute('title', 'new\nSource\n列表译文');
  fire('click', find('.string'));
  mutate([{ type: 'attributes', target: find('.string'), attributeName: 'class' }]);
  flush();
  assert.equal(last().id, 73);
});

const edit = (attrs, body = input) => '<div class="editor" ' + attrs + '>' + body + '</div>';
const identity = 'data-key="new" data-original="Source"';
test('Vue editor identity survives nesting, read-only mode and multiple textareas', () => {
  for (const html of [native, '<div class="string-editor">' + edit('') + '</div>', '<div class="editor string-editor">' + input + '</div>']) {
    const { document, find, current, editor, vue } = page(html);
    const active = vue({ ...item, id: '105', file: '18', rowIndex: 104 });
    const control = find('textarea');
    control.value = '当前译文';
    assert.equal(current().translation, control.value);
    control.disabled = true;
    assert.partialDeepStrictEqual(current(), { id: 105, fileId: 18, rowIndex: 104, control: null,
      readOnly: true, authoritative: true, translation: item.translation });
    control.disabled = false;
    const another = find('.editor').appendChild(document.createElement('textarea'));
    another.className = 'translation active';
    assert.equal(current().control, null);
    document.activeElement = control;
    assert.equal(current().control, control);
    document.activeElement = null;
    active.item.id = 'invalid';
    another.className = 'translation';
    assert.equal(editor(), null);
  }
});

test('draft punctuation follows the visible editor until a different row is clicked', t => {
  for (const state of ['hidden', 'active', 'focused', 'semantic']) {
    const pair = ['hidden', 'active'].includes(state);
    const editors = pair ? edit('data-key="old"') + edit(identity) : edit(identity, input + input);
    const p = page(row() + row('next', '下一行', '', '') + editors);
    const { document, site, fire, find, current, editor } = p;
    const control = document.querySelectorAll('textarea')[1];
    const root = control.parentNode;
    if (pair) {
      if (state === 'hidden') find('.editor').hidden = true;
      else root.classList.add('active');
    } else {
      assert.equal(editor(), null);
      assert.equal(current().translation, '列表译文');
      if (state === 'focused') document.activeElement = control;
      else control.setAttribute('data-current', 'true');
    }
    const { last } = observe(t, p);
    for (const value of [',', '食人魔']) {
      control.value = value;
      fire('input', control);
      assert.partialDeepStrictEqual(last(), { key: 'new', translation: value, reason: 'editor-change' });
      assert.equal(current().translation, value);
      assert.partialDeepStrictEqual(site.currentEditorRow(document), { id: null, fileId: 9, key: 'new',
        original: 'Source', translation: value, control, root, authoritative: true });
    }
    fire('click', document.querySelectorAll('.string')[1]);
    assert.partialDeepStrictEqual(last(), { key: 'next', translation: '下一行', reason: 'row-click' });
  }
});

test('control identity overrides stale roots and excludes unrelated occurrences', () => {
  const attrs = 'data-string-id="71" data-row-index="12"';
  for (const other of ['', 'data-id="55" data-file-id="42"', 'data-string-id="71" data-row-index="13"']) {
    const { current, editor, find } = page(row('new', '列表', attrs) + edit(other));
    const control = find('textarea');
    control.value = '新';
    assert.equal(current().translation, '列表');
    if (other.includes('42')) assert.partialDeepStrictEqual(editor(), { id: 55, fileId: 42 });
    for (const [key, value] of Object.entries({ 'string-id': 71, key: 'new', original: 'Source', 'row-index': 12, 'file-id': 9 })) {
      control.setAttribute('data-' + key, value);
    }
    assert.partialDeepStrictEqual(editor(), { id: 71, key: 'new', original: 'Source' });
    assert.equal(current().translation, '新');
  }
});

test('session requests use the native Vue Axios client and only submit translation', async t => {
  const { site, vue } = page(native);
  const get = t.mock.fn(async () => ({ id: 12 }));
  const put = t.mock.fn(async (path, body) => ({ id: 12, ...body }));
  Object.assign(vue(item), { user: { id: 42, username: 'reviewer' }, $req: { get, put } });
  const path = '/projects/14173/strings/12';
  const save = (body, url = path) => site.requestAsCurrentUser(url, { method: 'PUT', body });
  assert.partialDeepStrictEqual(site.currentUserIdentity(), { id: '42', username: 'reviewer' });
  assert.equal((await site.requestAsCurrentUser(path, { method: 'GET' })).id, 12);
  assert.equal((await save({ translation: '新译文' })).translation, '新译文');
  await assert.rejects(save({ translation: '错行' }, '/projects/999/strings/12'), /项目或路径/);
  await assert.rejects(save({ translation: '新译文', stage: 5 }), /只允许修改译文/);
  for (const method of [get, put]) assert.equal(method.mock.callCount(), 1);
});

test('active row, explicit IDs and the legacy page index stay aligned', t => {
  const p = page('<div aria-current="true">String ID 41 source</div><div>ID: 42 source</div>');
  const { document, site, find, fire } = p;
  const query = document.querySelectorAll;
  document.querySelectorAll = () => document.body.children;
  assert.deepEqual([site.currentFileId(), site.currentPage(), site.currentStringId(document)], [9, 1, 41]);
  const ids = () => Array.from(site.visibleStringRows(document), row => row.id);
  assert.deepEqual(ids(), [41, 42]);
  const { seen, stop } = observe(t, p);
  fire('click', find('div'));
  assert.deepEqual(seen.map(row => row.id), [41]);
  stop();
  assert.equal(document.listeners.click.length, 0);
  document.querySelectorAll = query;
  document.body.innerHTML = row('key', '', 'data-string-id="77" data-id="88" data-csv-id="99"');
  find('.string').textContent = 'ID 123';
  assert.equal(site.currentStringId(document), 77);
  assert.deepEqual(ids(), [77]);
  document.location.search = '?file=9&page=2';
  document.body.innerHTML = Array.from({ length: 5 }, (_, i) =>
    row('k' + i, '', 'data-string-id="' + (101 + i) + '" data-row-index="' + (100 + i) + '"', i === 4 ? 'active' : '')).join('');
  const visible = site.visibleStringRows(document).at(-1);
  assert.deepEqual([visible.id, visible.rowIndex, visible.visibleIndex, visible.index], [105, 104, 4, undefined]);
  assert.equal(site.currentStringRow(document).rowIndex, 104);
  const indexes = [];
  const unsubscribe = site.onSentenceChange(index => indexes.push(index));
  assert.deepEqual(indexes, [4]);
  unsubscribe();
});

test('Vue mutations share a frame and skip unrelated subtrees for both row and editor', async t => {
  for (const html of [native, row()]) {
    const p = page(html);
    const { document, find, fire } = p;
    const anchor = find('div');
    if (html === native) p.vue(item);
    const { frames, seen, last, change, update, flush, mutate } = observe(t, p);
    const unrelated = document.createElement('div');
    let reads = 0;
    let tracking = true;
    const decoys = Array.from({ length: 10000 }, () => {
      const node = document.createElement('div');
      Object.defineProperty(node, 'className', { configurable: true, get: () => tracking ? String(++reads) : 'string' });
      return unrelated.appendChild(node);
    });
    const query = t.mock.method(document, 'querySelectorAll');
    const scans = () => query.mock.calls.filter(call => call.arguments[0].includes('.string')).length;
    change(document.body, [unrelated]);
    fire('input', document.createElement('input'));
    assert.ok(reads <= 4);
    assert.deepEqual([frames.length, seen.length, scans()], [0, 1, 0]);
    change(anchor, [unrelated]);
    assert.ok(reads <= 8);
    flush();
    assert.equal(seen.length, 1);
    unrelated.replaceChildren();
    document.body.replaceChildren(...decoys);
    const before = scans();
    update(document.body, [], [anchor]);
    assert.equal(scans(), before);
    assert.partialDeepStrictEqual(last(), { state: 'ambiguous', key: 'new' });
    tracking = false;
    for (const node of decoys) node.classList.add('string');
    for (const target of decoys.slice(0, 8)) {
      mutate([{ type: 'attributes', target, attributeName: 'class' }]);
      await Promise.resolve();
    }
    assert.equal(scans(), before);
    flush();
    assert.ok(scans() <= before + 1);
    document.body.innerHTML = row('next', '');
    update(document.body, [find('.string')]);
    assert.partialDeepStrictEqual(last(), { state: 'active', key: 'next', translation: '' });
    assert.equal(find('.string').clicked, undefined);
    const previous = find('.string');
    document.body.innerHTML = native;
    p.vue({ ...item, id: 74 });
    update(document.body, [find('.editor')], [previous]);
    assert.equal(last().id, 74);
  }
});

test('selection survives unrelated clicks, missing active class and route transitions until confirmed', t => {
  const p = page(row('first', '', '', '') + row('leaf', '第一', 'data-row-index="11"') + '<button>ID 992</button>');
  const { document, find, current, fire } = p;
  const timers = [];
  let empty = false;
  const { update, flush, last, seen, mutate } = observe(t, p, {
    setTimeout: callback => timers.push(callback), clearTimeout() {}, isExplicitNoSelection: () => empty,
  });
  const active = find('.active');
  Object.defineProperty(document.body, 'textContent', { get: () => assert.fail('read page text') });
  fire('click', find('button'));
  assert.equal(seen.length, 1);
  active.setAttribute('title', 'leaf\nSource\n第二');
  for (let i = 0; i < 100; i++) mutate([{ type: 'attributes', target: active, attributeName: 'title' }]);
  flush();
  assert.deepEqual(seen.map(r => [r.fileId, r.rowIndex, r.translation]), [[9, 11, '第一'], [9, 11, '第二']]);
  active.classList.remove('active');
  assert.equal(current(), null);
  mutate([{ type: 'attributes', target: active, attributeName: 'class' }]);
  flush();
  assert.partialDeepStrictEqual(last(), { state: 'ambiguous', key: 'leaf' });
  active.classList.add('active');
  for (const state of ['ambiguous', 'no-selection', 'loading-file']) {
    update(document.body, [active]);
    assert.equal(last().state, 'active');
    empty = state === 'no-selection';
    if (state === 'loading-file') document.location.search = '?file=10';
    active.remove();
    const marker = document.body.appendChild(document.createElement('div'));
    marker.setAttribute('data-no-current-string', 'true');
    update(document.body, [marker], [active]);
    assert.equal(last().state, state);
    assert.equal(!!last().confirmed, empty);
    if (!empty) assert.equal(last().key, 'leaf');
    document.body.appendChild(active);
  }
  active.remove();
  timers.at(-1)();
  assert.partialDeepStrictEqual(last(), { state: 'no-selection', confirmed: true });
  assert.partialDeepStrictEqual(observe(t, page()).last(), { state: 'no-selection', confirmed: true });
});

test('Vue page retries stop on editor changes, navigation, row clicks and teardown', () => {
  const { document, site, vue, fire, find } = page(component + '<button class="page-link">2</button><select name="file"></select>');
  document.defaultView = new EventTarget();
  const active = vue({ ...item, id: 5 });
  const timers = new Map();
  const seen = [];
  const stop = site.observeCurrent({ onChange: row => seen.push(row?.id),
    setTimeout(callback, delay) {
      timers.set(callback, delay);
      return callback;
    }, clearTimeout: callback => timers.delete(callback) });
  const delays = (...expected) => assert.deepEqual([...timers.values()], expected);
  function run() {
    const [callback] = timers.keys();
    timers.delete(callback);
    callback();
  }
  fire('click', find('button'));
  delays(80, 250, 600, 1200);
  run();
  delays(250, 600, 1200);
  active.item = { ...item, id: 105, key: 'next' };
  run();
  assert.deepEqual(seen, [5, 105]);
  delays();
  fire('change', find('select'));
  delays(80, 250, 600, 1200);
  for (const [type, suffix] of [['popstate', '?file=18'], ['hashchange', '#latest']]) {
    document.location.href = new URL(suffix, document.location).href;
    document.defaultView.dispatchEvent(new Event(type));
    delays(80, 250, 600, 1200);
  }
  document.location.hash = '#silent';
  run();
  delays();
  stop.notifyRouteChange();
  fire('click', Object.assign(document.createElement('div'), { textContent: 'ID 201', className: 'string' }));
  assert.equal(seen.at(-1), 201);
  delays();
  stop.refresh();
  assert.equal(seen.at(-1), 105);
  stop.notifyRouteChange();
  stop();
  document.defaultView.dispatchEvent(new Event('hashchange'));
  delays();
});

function sidebarPage(body, globals) {
  const p = page('<aside class="sidebar-right">' + body + '</aside>', globals);
  return { ...p, sidebar: p.find('aside'), reference: p.find('button') };
}

test('native tabs use scoped discovery, tooltips and visible controls', t => {
  const { document, site, sidebar, find } = sidebarPage('<ul class="nav nav-pills">' +
    '<li><a class="nav-link">First</a></li><li><button>Second</button></li></ul>');
  const [list, first, second] = ['ul', 'a', 'button'].map(find);
  for (const label of ['详情', '信息', '上下文', '备注', '建议', 'AI']) {
    second.textContent = label;
    assert.equal(site.findTabReference(document), second);
  }
  second.textContent = 'Second';
  for (const attribute of ['data-original-title', 'data-bs-original-title']) {
    second.setAttribute(attribute, '备注 (3)');
    assert.equal(site.findTabReference(document), second);
    second.removeAttribute(attribute);
  }
  for (const className of ['nav nav-pills', 'nav nav-tabs', '']) {
    list.className = className;
    if (!className) list.setAttribute('role', 'tablist');
    assert.equal(site.findTabReference(document), second);
    first.style.display = 'none';
    assert.equal(site.visibleNode(first), false);
    assert.equal(site.findTabReference(document), null);
    first.style.display = '';
  }
  document.querySelectorAll = () => assert.fail('full page scan');
  const lookup = t.mock.method(document, 'querySelector');
  second.textContent = '历史';
  for (const expected of [second, null]) {
    for (let i = 0; i < 100; i++) assert.equal(site.findTabReference(document), expected);
    sidebar.remove();
  }
  assert.deepEqual(lookup.mock.calls.map(call => call.arguments[0]), Array(200).fill('.sidebar-right'));
});

test('scrolling pills and regular tabs preserve native structure, host and column sizing', () => {
  for (const scroll of [true, false]) {
    const { document, site, find } = sidebarPage('<ul class="nav nav-pills ' + (scroll ? 'scroll' : '') + '">' +
      '<li class="nav-item"><a class="nav-link active">历史</a></li><li><a class="nav-link">术语</a></li></ul>' +
      '<div class="tabs mt-2"><div class="tab active"></div></div>');
    const parent = find('.tabs');
    const initial = { height: '480px', display: 'grid', minHeight: '24px', flexDirection: 'row' };
    Object.assign(parent.style, initial);
    const host = document.createElement('div');
    host.className = 'tab';
    let shown = 0;
    const controller = site.mountPanel({ document, reference: find('a'), element: host, onShow: () => shown++ });
    const { tab } = controller;
    assert.equal(tab.parentElement, find('ul').children[scroll ? 1 : 2]);
    assert.deepEqual([tab.parentElement.tagName, tab.tagName, tab.textContent], ['LI', 'A', 'Sorcery校对']);
    assert.match(tab.className, /nav-link/);
    assert.equal(controller.element, host);
    assert.equal(host.parentElement, parent);
    assert.equal(controller.isVisible(), false);
    controller.show();
    assert.equal(controller.isCurrentActive(), true);
    assert.equal(shown, 1);
    assert.partialDeepStrictEqual(parent.style, { height: '480px', display: 'flex', minHeight: '0', flexDirection: 'column' });
    assert.partialDeepStrictEqual(host.style, { height: '100%', maxHeight: '100%', minHeight: '0', display: 'flex', flex: '1 1 auto' });
    controller.hide();
    assert.partialDeepStrictEqual(parent.style, initial);
    parent.style.display = 'block';
    controller.show();
    controller.destroy();
    assert.partialDeepStrictEqual(parent.style, { ...initial, display: 'block' });
    assert.equal(host.isConnected, false);
  }
});

test('right sidebar repairs damaged tabs, constrains the panel and cancels late Vue recovery', t => {
  const { document, site, sidebar, find, reference } = sidebarPage('<div role="tablist">' +
    '<button aria-controls="outside">历史</button><button>Second</button><div role="tabpanel"><button>Action</button></div></div>');
  const outside = document.body.appendChild(document.createElement('div'));
  outside.setAttribute('role', 'tabpanel');
  document.getElementById = () => outside;
  const schedule = t.mock.fn(callback => callback);
  const cancel = t.mock.fn();
  Object.assign(document.defaultView, { setTimeout: schedule, clearTimeout: cancel });
  const mount = panelParent => site.mountPanel({ document, reference, panelParent });
  const list = find('div');
  const [, native, pane] = list.children;
  let controller = mount();
  assert.deepEqual(list.children, [reference, native, controller.tab, pane]);
  assert.equal(controller.panel.parentElement, sidebar);
  controller.tab.textContent = ' Sorcery校对 ';
  assert.equal(mount(), controller);
  for (const dirty of [() => { controller.tab.textContent = '历史'; }, () => { controller.tab.hidden = true; },
    () => document.body.appendChild(controller.panel), () => { controller.panel = null; }]) {
    const previous = controller;
    dirty();
    controller = mount(outside);
    assert.notEqual(controller, previous);
    assert.equal(previous.tab.isConnected, false);
    assert.equal(controller.tab.textContent, 'Sorcery校对');
    assert.equal(controller.panel.parentElement, sidebar);
  }
  controller.tab.click();
  assert.ok(controller.isCurrentActive());
  controller.tab.setAttribute('aria-selected', 'false');
  reference.setAttribute('aria-selected', 'true');
  controller.panel.hidden = true;
  const [restore, delay] = schedule.mock.calls.at(-1).arguments;
  assert.equal(delay, 0);
  restore();
  assert.ok(controller.isCurrentActive() && !controller.panel.hidden);
  assert.equal(reference.getAttribute('aria-selected'), 'false');
  for (const action of ['hide', 'destroy']) {
    controller.tab.click();
    const late = schedule.mock.calls.at(-1).result;
    controller[action]();
    assert.equal(cancel.mock.calls.at(-1).arguments[0], late);
    late();
    assert.ok(controller.panel.hidden);
  }
});

test('mounts a modern right tablist, snapshots current siblings, and hands native clicks to Vue', () => {
  let refreshPanels;
  class MutationObserver {
    constructor(callback) { refreshPanels = callback; }
    observe(node, options) {
      assert.equal(node, content);
      assert.deepEqual({ ...options }, { childList: true });
    }
    disconnect() { refreshPanels = null; }
  }
  const { document, site, find, reference: history } = sidebarPage('<div role="tablist">' +
    '<button aria-selected="true" aria-controls="history-panel">历史</button></div>' +
    '<div class="tab-content"><div id="history-panel" role="tabpanel"></div></div>', { MutationObserver });
  const leftHistory = document.body.appendChild(document.createElement('button'));
  leftHistory.textContent = '历史';

  const [tabs, content, historyPanel] = ['[role="tablist"]', '.tab-content', '#history-panel'].map(find);
  const concealment = `data-${site.TAB_MARKER}-concealed`;
  assert.equal(site.findTabReference(document), history);
  assert.equal(site.mountPanel({ document, reference: leftHistory }), null);
  const controller = site.mountPanel({ document });
  assert.equal(controller.tab.parentElement, tabs);
  assert.equal(controller.panel.parentElement, content);

  const glossary = tabs.appendChild(Object.assign(document.createElement('button'), { textContent: '术语' }));
  glossary.setAttribute('aria-selected', 'true');
  const glossaryPanel = content.appendChild(document.createElement('div'));
  glossaryPanel.style.display = 'block';
  const selected = tab => tab.getAttribute('aria-selected');
  const concealed = node => node.getAttribute(concealment);
  for (const active of [true, false, true]) {
    if (active) controller.show();
    else controller.hide();
    assert.equal(selected(glossary), String(!active));
    assert.equal(concealed(glossaryPanel), active ? 'true' : null);
    assert.equal(glossaryPanel.style.display, 'block');
    if (!active) assert.equal(glossaryPanel.getAttribute('aria-hidden'), null);
  }
  assert.equal(controller.panel.style.maxHeight, 'calc(100dvh - 3rem)');

  historyPanel.remove();
  const replacement = content.appendChild(document.createElement('div'));
  const added = content.appendChild(document.createElement('div'));
  refreshPanels();
  assert.deepEqual([historyPanel, replacement, added].map(concealed), [null, 'true', 'true']);
  glossary.setAttribute('aria-selected', 'true');
  glossaryPanel.style.display = 'flex';
  replacement.hidden = true;
  replacement.style.display = 'none';
  replacement.setAttribute('aria-hidden', 'true');
  glossary.click();
  assert.equal(controller.isVisible(), false);
  assert.deepEqual([glossary, history].map(selected), ['true', 'false']);
  assert.partialDeepStrictEqual(glossaryPanel, { hidden: false, style: { display: 'flex' } });
  assert.partialDeepStrictEqual(replacement, { hidden: true, style: { display: 'none' } });
  assert.equal(replacement.getAttribute('aria-hidden'), 'true');
  assert.deepEqual([replacement, added].map(concealed), [null, null]);
  assert.equal(refreshPanels, null);
  assert.equal(content.style.height, '');
});

test('visible keys distinguish duplicates without guessing by original text', () => {
  for (const duplicate of [true, false]) {
    const key = duplicate ? 'first' : 'second';
    const { site, document } = page(row('first', '', '', '') + row(key, '', '', ''));
    const rows = ['first', key].map((key, i) => ({ key, original: 'Source', id: 101 + i, translation: i ? '' : '译' }));
    const [first, second] = document.querySelectorAll('.string');
    assert.deepEqual(Array.from(site.findCandidates({ original: 'Source' }, rows)), []);
    assert.equal(site.navigateTo({ original: 'Source' }, { document, rows: [] }).status, 'missing');
    assert.equal(second.clicked, undefined);
    if (duplicate) assert.equal(site.clickVisibleString(null, document, { key }), null);
    else assert.equal(site.navigateTo({ key, translation: '' }, { document, rows }).status, 'clicked');
    assert.equal(first.clicked, undefined);
    assert.equal(second.clicked, duplicate ? undefined : true);
  }
});

test('same-tab navigation locates physical rows by file and ID across pages', () => {
  const { document, site } = page();
  const rows = [{ id: 33, key: 'shared', fileId: 9, rowIndex: 0 },
    { id: 777, key: 'shared', fileId: 10, rowIndex: 140 },
    { id: 888, key: 'leaf', fileId: 12, rowIndex: 140, translation: '', stage: 0 }];
  for (const { id, ...target } of rows) {
    let href;
    const history = { pushState(state, title, url) { href = url; } };
    const result = site.navigateTo(target, { document, rows, pageSize: 100, location: new URL(url), history });
    assert.deepEqual([result.status, result.row.id, result.page], ['navigated', id, 1]);
    const params = new URL(href, url).searchParams;
    assert.deepEqual(['file', 'id', 'anchor', 'page'].map(k => params.get(k)), [String(target.fileId), String(id), null, null]);
  }
  assert.equal(site.navigateTo({ candidates: rows }, { rows: [] }).status, 'multiple');
});

import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';

const source = fs.readFileSync(new URL('../userscript/45-site.js', import.meta.url), 'utf8');
const coreSource = fs.readFileSync(new URL('../userscript/15-core.js', import.meta.url), 'utf8');

class Node {
  constructor(document, text = '', tagName = 'DIV') {
    this.ownerDocument = document;
    this.textContent = text;
    this.children = [];
    this.parentElement = null;
    this.attributes = {};
    this.listeners = {};
    this.hidden = false;
    this.className = '';
    this.style = {};
    this.tagName = tagName.toUpperCase();
  }
  appendChild(child) { child.parentElement = this; this.children.push(child); return child; }
  insertBefore(child, before) {
    child.parentElement = this;
    const index = before ? this.children.indexOf(before) : -1;
    if (index < 0) this.children.push(child); else this.children.splice(index, 0, child);
    return child;
  }
  addEventListener(type, listener) { this.listeners[type] = listener; }
  removeEventListener(type) { delete this.listeners[type]; }
  setAttribute(name, value) { this.attributes[name] = String(value); }
  getAttribute(name) { return this.attributes[name] ?? null; }
  removeAttribute(name) { delete this.attributes[name]; }
  get nextSibling() { return this.parentElement?.children[this.parentElement.children.indexOf(this) + 1] || null; }
  click() { this.clicked = true; this.listeners.click?.({ target: this }); }
  querySelector(selector) {
    const matches = (node) => selector.split(',').some((part) => {
      const value = part.trim();
      if (value === '.nav-link') return node.className.split(/\s+/).includes('nav-link');
      if (value === '[role="tab"]') return node.getAttribute('role') === 'tab' || node.role === 'tab';
      if (value === '[data-sorcery-paratranz-review-tab="tab"]') return node.getAttribute('data-sorcery-paratranz-review-tab') === 'tab';
      return node.tagName.toLowerCase() === value;
    });
    const queue = [...this.children];
    while (queue.length) {
      const node = queue.shift();
      if (matches(node)) return node;
      queue.push(...node.children);
    }
    return null;
  }
  cloneNode(deep = false) {
    const clone = new Node(this.ownerDocument, this.textContent, this.tagName);
    clone.className = this.className;
    clone.attributes = { ...this.attributes };
    if (deep) this.children.forEach(child => clone.appendChild(child.cloneNode(true)));
    return clone;
  }
  remove() {
    this.removed = true;
    if (this.parentElement) this.parentElement.children = this.parentElement.children.filter(child => child !== this);
    this.parentElement = null;
  }
  get isConnected() {
    let current = this;
    while (current) {
      if (current === this.ownerDocument?.body || this.ownerDocument?.nodes?.includes(current)) return true;
      current = current.parentElement;
    }
    return false;
  }
}

class Document {
  constructor(rows = []) {
    this.body = new Node(this);
    this.nodes = rows;
    this.listeners = {};
    this.readyState = 'complete';
    this.queryCount = 0;
    this.fullScanCount = 0;
  }
  createElement(tagName = 'div') { return new Node(this, '', tagName); }
  addEventListener(type, listener) { this.listeners[type] = listener; }
  removeEventListener(type) { delete this.listeners[type]; }
  querySelectorAll(selector) {
    this.queryCount += 1;
    if (selector === '[role="tab"]') return this.nodes.filter(node => node.role === 'tab');
    if (selector.includes('.string')) this.fullScanCount += 1;
    return this.nodes;
  }
  querySelector(selector) {
    this.queryCount += 1;
    if (selector === '.string.active') {
      return this.nodes.find(node => {
        const classes = node.className.split(/\s+/);
        return classes.includes('string') && classes.includes('active');
      }) || null;
    }
    if (selector === '[data-current-string="none"],[data-no-current-string="true"]') {
      return this.nodes.find(node => node.getAttribute('data-current-string') === 'none'
        || node.getAttribute('data-no-current-string') === 'true') || null;
    }
    return null;
  }
}

function load(document, location = { href: 'https://paratranz.cn/projects/14173/strings?file=9&page=1', pathname: '/projects/14173/strings', search: '?file=9&page=1' }, globals = {}) {
  const context = { console, URL, document, location, history: { pushState() {} }, ...globals };
  context.window = context;
  context.globalThis = context;
  vm.runInNewContext(coreSource, context, { filename: '15-core.js' });
  vm.runInNewContext(source, context, { filename: '45-site.js' });
  return context.SorceryParaTranz.site;
}

function installTextareaControls(editor, controls) {
  controls.forEach(control => editor.appendChild(control));
  editor.querySelectorAll = selector => {
    if (selector === 'textarea.translation') {
      return controls.filter(control => control.className.split(/\s+/).includes('translation'));
    }
    if (selector === 'textarea[name="translation"]') {
      return controls.filter(control => control.getAttribute('name') === 'translation');
    }
    if (selector === 'textarea[data-field="translation"]') {
      return controls.filter(control => control.getAttribute('data-field') === 'translation');
    }
    if (selector === 'textarea[data-translation]') {
      return controls.filter(control => control.getAttribute('data-translation') != null);
    }
    if (selector === 'textarea') return controls;
    return [];
  };
  editor.querySelector = selector => editor.querySelectorAll(selector)[0] || null;
}

function isolateEditorQueries(document, editor) {
  document.querySelectorAll = selector => {
    if (selector === '.editor' || selector === '[data-string-editor]' || selector === '[data-editor]') return [editor];
    return [];
  };
}

test('reads exact string identity from the native Vue editor when DOM attributes are absent', () => {
  const document = new Document();
  const editor = new Node(document);
  editor.className = 'editor';
  document.nodes = [editor];
  const control = new Node(document, '', 'textarea');
  control.className = 'translation form-control';
  control.value = '尚未提交的译文';
  installTextareaControls(editor, [control]);
  const stringEditor = new Node(document);
  stringEditor.className = 'string-editor';
  stringEditor.__vue__ = { item: { id: 73, key: 'duplicate.key', original: 'Source', file: 9, translation: '服务器译文' } };
  editor.appendChild(stringEditor);
  const query = editor.querySelector;
  editor.querySelector = selector => selector === '.string-editor' ? stringEditor : query(selector);
  isolateEditorQueries(document, editor);
  const documentQuery = document.querySelector;
  document.querySelector = selector => selector === '.string-editor' ? stringEditor : documentQuery.call(document, selector);
  const site = load(document);
  const row = site.currentEditorRow(document);
  assert.equal(row.id, 73);
  assert.equal(row.key, 'duplicate.key');
  assert.equal(row.original, 'Source');
  assert.equal(row.translation, '尚未提交的译文', 'identity comes from Vue while the draft comes from the control');
  assert.equal(site.currentStringRow(document).id, 73, 'the subscribed current row also carries the native numeric id');
  const observed = [];
  const frames = [];
  let mutation;
  class Observer {
    constructor(callback) { mutation = callback; }
    observe() {}
    disconnect() {}
  }
  const stop = site.subscribeCurrent(row => observed.push(row), {
    MutationObserver: Observer,
    requestAnimationFrame: callback => { frames.push(callback); return frames.length; },
  });
  assert.equal(observed[0].id, 73);
  document.activeElement = control;
  let rootScans = 0;
  const queryAll = document.querySelectorAll.bind(document);
  document.querySelectorAll = selector => { rootScans++; return queryAll(selector); };
  for (let index = 0; index < 20; index++) {
    control.value = `输入${index}`;
    document.listeners.input({ target: control });
  }
  assert.equal(observed.at(-1).translation, '输入19');
  assert.equal(rootScans, 0, 'typing in the focused Vue editor should only read its live row');
  const priorCount = observed.length;
  control.value = '组字';
  document.listeners.input({ target: control, isComposing: true });
  assert.equal(observed.length, priorCount);
  document.listeners.compositionend({ target: control });
  assert.equal(observed.at(-1).translation, '组字');
  stringEditor.__vue__.item = { ...stringEditor.__vue__.item, id: 74, key: 'next.key' };
  control.value = '新行';
  document.listeners.input({ target: control });
  assert.equal(observed.at(-1).id, 74);
  stringEditor.__vue__.item = { ...stringEditor.__vue__.item, id: 73, key: 'duplicate.key' };
  control.value = '尚未提交的译文';
  document.listeners.input({ target: control });
  const listRow = new Node(document, 'Source');
  listRow.className = 'string active';
  listRow.setAttribute('data-key', 'duplicate.key');
  listRow.setAttribute('data-original', 'Source');
  document.nodes.push(listRow);
  document.listeners.click({ target: listRow });
  mutation([{ type: 'attributes', target: listRow, attributeName: 'class' }]);
  frames.shift()();
  assert.equal(observed.at(-1).id, 73, 'the known-row mutation fast path must retain the native id after a no-id list click');
  stop();
});

test('session requests use the native Vue Axios client and only submit translation', async () => {
  const document = new Document();
  const calls = [];
  const component = new Node(document);
  component.__vue__ = {
    user: { id: 42, username: 'reviewer', nickname: '校对者' },
    $req: {
      async get(path) { calls.push(['GET', path]); return { id: 12 }; },
      async put(path, body) { calls.push(['PUT', path, body]); return { id: 12, ...body }; },
    },
  };
  document.querySelector = selector => selector === '.string-editor' ? component : null;
  const site = load(document);
  assert.equal(site.currentUserIdentity().id, '42');
  assert.equal(site.currentUserIdentity().username, 'reviewer');
  assert.equal((await site.requestAsCurrentUser('/projects/14173/strings/12', { method: 'GET' })).id, 12);
  assert.equal((await site.requestAsCurrentUser('/projects/14173/strings/12', { method: 'PUT', body: { translation: '新译文' } })).translation, '新译文');
  await assert.rejects(() => site.requestAsCurrentUser('/projects/999/strings/12', { method: 'PUT', body: { translation: '错行' } }), /项目或路径/);
  await assert.rejects(() => site.requestAsCurrentUser('/projects/14173/strings/12', { method: 'PUT', body: { translation: '新译文', stage: 5 } }), /只允许修改译文/);
  assert.equal(calls.length, 2);
});

test('reads file and page IDs and extracts visible string IDs semantically', () => {
  const document = new Document();
  const first = new Node(document, 'String ID 41 source');
  first.setAttribute('aria-current', 'true');
  const second = new Node(document, 'ID: 42 source');
  document.nodes = [first, second];
  const site = load(document);
  assert.equal(site.currentFileId(), 9);
  assert.equal(site.currentPage(), 1);
  assert.equal(site.currentStringId(document), 41);
  assert.deepEqual(Array.from(site.visibleStringRows(document).map(row => row.id)), [41, 42]);
});

test('observes click and mutation changes without relying on class names', () => {
  const document = new Document();
  const row = new Node(document, 'ID 73');
  row.setAttribute('aria-current', 'true');
  document.nodes = [row];
  const observerCalls = [];
  class Observer {
    constructor(callback) { this.callback = callback; }
    observe() {}
    disconnect() { this.disconnected = true; }
  }
  const site = load(document);
  const stop = site.subscribeCurrent(value => observerCalls.push(value?.id ?? null), { MutationObserver: Observer });
  assert.deepEqual(observerCalls, [73]);
  document.listeners.click({ target: row });
  assert.deepEqual(observerCalls, [73]);
  row.textContent = 'ID 74';
  document.nodes = [row];
  stop();
  assert.ok(document.listeners.click == null);
});

test('coalesces mutation bursts and does not repeatedly scan the whole document', async () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'entry.key\nSource\nTranslation');
  document.nodes = [row];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe(_node, options) { this.options = options; }
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent(value => seen.push(value?.key), { MutationObserver: Observer });
  const baseline = document.queryCount;
  for (let index = 0; index < 100; index += 1) observer.callback([{ type: 'attributes', target: row, attributeName: 'class' }]);
  await Promise.resolve();
  await Promise.resolve();
  assert.ok(document.queryCount - baseline <= 3, `mutation burst performed ${document.queryCount - baseline} DOM queries`);
  assert.equal(observer.options.attributeFilter?.includes('class'), true);
  assert.deepEqual(seen, ['entry.key']);
  stop();
});

test('coalesces 10000-row Vue mutation batches into one animation-frame scan', async () => {
  const document = new Document();
  document.nodes = Array.from({ length: 10000 }, (_, index) => {
    const row = new Node(document, `ID ${index + 1}`);
    row.className = 'string';
    return row;
  });
  const frames = [];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const stop = site.subscribeCurrent(() => {}, {
    MutationObserver: Observer,
    requestAnimationFrame(callback) { frames.push(callback); return frames.length; },
  });
  const baseline = document.fullScanCount;
  for (let batch = 0; batch < 8; batch += 1) {
    observer.callback([{ type: 'attributes', target: document.nodes[batch], attributeName: 'class' }]);
    await Promise.resolve();
  }
  assert.equal(frames.length, 1, 'all Vue microtask batches share one animation frame');
  assert.equal(document.fullScanCount, baseline, 'no full scan runs before the frame');
  frames.shift()();
  assert.ok(document.fullScanCount - baseline <= 1, 'the frame performs at most one full scan');
  stop();
});

test('stable active row rejects an unrelated 10000-node addition in O(1)', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'stable.key\nStable source\n稳定译文');
  document.nodes = [row];
  const unrelated = new Node(document);
  let classReads = 0;
  for (let index = 0; index < 10000; index += 1) {
    const node = new Node(document);
    Object.defineProperty(node, 'className', {
      configurable: true,
      get() { classReads += 1; return ''; },
      set() {},
    });
    unrelated.appendChild(node);
  }
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  let emissions = 0;
  const stop = site.subscribeCurrent(() => { emissions += 1; }, { MutationObserver: Observer });
  const baseline = emissions;
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [unrelated], removedNodes: [] }]);
  assert.ok(classReads <= 4, `unrelated batch inspected ${classReads} descendant classes`);
  assert.equal(emissions, baseline);
  stop();
});

test('native editor anchor rejects unrelated additions and survives editor replacement', async () => {
  const document = new Document();
  let currentComponent = null;
  const makeEditor = (id, key) => {
    const editor = new Node(document);
    editor.className = 'editor';
    const control = new Node(document, '', 'TEXTAREA');
    control.className = 'translation';
    control.value = '当前译文';
    installTextareaControls(editor, [control]);
    const stringEditor = new Node(document);
    stringEditor.className = 'string-editor';
    stringEditor.__vue__ = { item: { id, key, original: 'Native source', file: 9 } };
    editor.appendChild(stringEditor);
    const query = editor.querySelector;
    editor.querySelector = selector => selector === '.string-editor' ? stringEditor : query(selector);
    return { editor, stringEditor };
  };

  const initial = makeEditor(73, 'native.key');
  currentComponent = initial.stringEditor;
  document.nodes = [initial.editor];
  const documentQuery = document.querySelector;
  document.querySelector = selector => selector === '.string-editor'
    ? currentComponent : documentQuery.call(document, selector);

  const unrelated = new Node(document);
  let classReads = 0;
  for (let index = 0; index < 10000; index += 1) {
    const node = new Node(document);
    Object.defineProperty(node, 'className', {
      configurable: true,
      get() { classReads += 1; return ''; },
      set() {},
    });
    unrelated.appendChild(node);
  }

  let observer;
  const frames = [];
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((row, event) => {
    seen.push([event.state, row?.id ?? null, row?.key || null]);
  }, {
    MutationObserver: Observer,
    requestAnimationFrame(callback) { frames.push(callback); return frames.length; },
  });
  assert.deepEqual(seen, [['active', 73, 'native.key']]);

  observer.callback([{ type: 'childList', target: document.body, addedNodes: [unrelated], removedNodes: [] }]);
  assert.ok(classReads <= 4, `native unrelated batch inspected ${classReads} descendant classes`);
  assert.equal(frames.length, 0, 'an unrelated body addition does not schedule a native scan');

  classReads = 0;
  observer.callback([{ type: 'childList', target: initial.editor, addedNodes: [unrelated], removedNodes: [] }]);
  assert.ok(classReads <= 4, `native anchor batch inspected ${classReads} descendant classes`);
  assert.equal(frames.length, 1, 'a mutation inside the native anchor still schedules a refresh');
  frames.shift()();

  const listRow = new Node(document);
  listRow.className = 'string active';
  listRow.setAttribute('title', 'direct.key\nDirect source\n直接译文');
  currentComponent = null;
  document.nodes = [listRow];
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [listRow], removedNodes: [initial.editor] }]);
  assert.equal(frames.length, 1, 'direct string and editor replacement signals remain observable');
  frames.shift()();
  assert.deepEqual(seen.at(-1), ['active', null, 'direct.key']);

  const replacement = makeEditor(74, 'replacement.key');
  currentComponent = replacement.stringEditor;
  document.nodes = [replacement.editor];
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [replacement.editor], removedNodes: [listRow] }]);
  assert.equal(frames.length, 1, 'a newly mounted editor schedules a native refresh');
  frames.shift()();
  assert.deepEqual(seen.at(-1), ['active', 74, 'replacement.key']);
  stop();
});

test('Vue transition uses the active-row fast path and still emits a new untranslated row', async () => {
  const document = new Document();
  const oldRow = new Node(document);
  oldRow.className = 'string active';
  oldRow.setAttribute('title', 'old.key\nOld source\n旧译文');
  const decoys = Array.from({ length: 10000 }, () => new Node(document));
  document.nodes = [oldRow, ...decoys];
  const frames = [];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((value, event) => {
    seen.push([event.state, value?.key || null, value?.translation ?? null]);
  }, {
    MutationObserver: Observer,
    requestAnimationFrame(callback) { frames.push(callback); return frames.length; },
  });
  const baseline = document.fullScanCount;
  document.nodes = decoys;
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [], removedNodes: [oldRow] }]);
  frames.shift()();
  assert.equal(document.fullScanCount, baseline, 'transient empty DOM does not trigger a candidate/textContent scan');
  assert.deepEqual(seen.at(-1), ['ambiguous', 'old.key', '旧译文']);

  const untranslated = new Node(document);
  untranslated.className = 'string active';
  untranslated.setAttribute('title', 'new.untranslated\nNew source\n');
  document.nodes = [untranslated, ...decoys];
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [untranslated], removedNodes: [] }]);
  frames.shift()();
  assert.deepEqual(seen.at(-1), ['active', 'new.untranslated', '']);
  assert.equal(untranslated.clicked, undefined, 'observer does not change navigation');
  stop();
});

test('ignores unrelated body/editor mutations instead of treating body as a string ancestor', async () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'entry.key\nSource\nTranslation');
  const editor = new Node(document);
  editor.className = 'editor';
  document.body.appendChild(editor);
  document.nodes = [row, editor];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  let calls = 0;
  const stop = site.subscribeCurrent(() => { calls += 1; }, { MutationObserver: Observer });
  const baseline = calls;
  observer.callback([{ type: 'attributes', target: editor, attributeName: 'class' }]);
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [editor], removedNodes: [] }]);
  await Promise.resolve();
  await Promise.resolve();
  assert.equal(calls, baseline);
  stop();
});

test('uses the active ParaTranz string row and title fields when no numeric id is in the DOM', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'entry.key\nA complete source sentence.\n');
  document.nodes = [row];
  const site = load(document);
  const current = site.currentStringRow(document);
  assert.equal(current.key, 'entry.key');
  assert.equal(current.original, 'A complete source sentence.');
  const observed = [];
  const stop = site.subscribeCurrent(value => observed.push(value?.key || null));
  assert.deepEqual(observed, ['entry.key']);
  stop();
});

test('current row prefers the live native translation textarea over a stale list title', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'the.ogre\nthe Ogre\n食人魔');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-key', 'the.ogre');
  editor.setAttribute('data-original', 'the Ogre');
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = ',';
  editor.querySelector = selector => selector === 'textarea.translation' ? textarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return editor;
    return null;
  };
  document.nodes = [row, editor];
  const site = load(document);
  const first = site.currentStringRow(document);
  assert.equal(first.key, 'the.ogre');
  assert.equal(first.translation, ',', 'the native textarea is the current source of truth');
  const editorRow = site.currentEditorRow(document);
  assert.equal(editorRow.id, null);
  assert.equal(editorRow.key, 'the.ogre');
  assert.equal(editorRow.original, 'the Ogre');
  assert.equal(editorRow.fileId, 9);
  assert.equal(editorRow.translation, ',');
  assert.equal(editorRow.control, textarea);
  assert.equal(editorRow.root, editor);
  assert.equal(editorRow.authoritative, true);
  textarea.value = '食人魔';
  assert.equal(site.currentStringRow(document).translation, '食人魔', 'subsequent reads do not use a cached title');
});

test('native editor input emits the refreshed value for the exact active row', async () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'and\nand\n一边');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-key', 'and');
  editor.setAttribute('data-original', 'and');
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = '一边';
  editor.querySelector = selector => selector === 'textarea.translation' ? textarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return editor;
    return null;
  };
  document.nodes = [row, editor];
  let observer;
  class Observer {
    constructor(callback) { observer = { callback }; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((current, event) => seen.push([current?.key, current?.translation, event.reason]), {
    MutationObserver: Observer,
  });
  textarea.value = ',';
  document.listeners.input({ target: textarea });
  await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['and', ',', 'editor-change']);
  assert.ok(observer, 'the current observer remains installed while editor values change');
  const unrelated = new Node(document, '', 'input');
  const scansBeforeUnrelatedInput = document.queryCount;
  document.listeners.input({ target: unrelated });
  assert.equal(document.queryCount, scansBeforeUnrelatedInput, 'unrelated inputs skip the retained editor scan');
  stop();
});

test('selects the visible current editor when a hidden Vue transition editor comes first', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'new.key\nNew source\n列表译文');
  const oldEditor = new Node(document);
  oldEditor.className = 'editor';
  oldEditor.hidden = true;
  oldEditor.setAttribute('data-key', 'old.key');
  oldEditor.setAttribute('data-original', 'Old source');
  const oldTextarea = new Node(document, '', 'TEXTAREA');
  oldTextarea.className = 'translation';
  oldTextarea.value = '旧编辑器译文';
  oldEditor.querySelector = selector => selector === 'textarea.translation' ? oldTextarea : null;
  const currentEditor = new Node(document);
  currentEditor.className = 'editor active';
  currentEditor.setAttribute('data-key', 'new.key');
  currentEditor.setAttribute('data-original', 'New source');
  const currentTextarea = new Node(document, '', 'TEXTAREA');
  currentTextarea.className = 'translation';
  currentTextarea.value = '当前编辑器译文';
  currentEditor.querySelector = selector => selector === 'textarea.translation' ? currentTextarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return oldEditor;
    return null;
  };
  document.nodes = [row, oldEditor, currentEditor];
  const site = load(document);
  const current = site.currentStringRow(document);
  assert.equal(current.translation, '当前编辑器译文');
  assert.equal(site.currentEditorRow(document).root, currentEditor);
});

test('selects the active Vue editor and its control when both transition editors remain visible', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'new.key\nNew source\n列表译文');
  const oldEditor = new Node(document);
  oldEditor.className = 'editor';
  oldEditor.setAttribute('data-key', 'old.key');
  oldEditor.setAttribute('data-original', 'Old source');
  const oldTextarea = new Node(document, '', 'TEXTAREA');
  oldTextarea.className = 'translation';
  oldTextarea.value = '旧编辑器译文';
  oldEditor.querySelector = selector => selector === 'textarea.translation' ? oldTextarea : null;
  const currentEditor = new Node(document);
  currentEditor.className = 'editor active';
  currentEditor.setAttribute('data-key', 'new.key');
  currentEditor.setAttribute('data-original', 'New source');
  const currentTextarea = new Node(document, '', 'TEXTAREA');
  currentTextarea.className = 'translation';
  currentTextarea.value = '当前编辑器译文';
  currentEditor.querySelector = selector => selector === 'textarea.translation' ? currentTextarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return oldEditor;
    return null;
  };
  document.nodes = [row, oldEditor, currentEditor];
  const site = load(document);
  const editor = site.currentEditorState(document);
  assert.equal(editor.root, currentEditor, 'semantic active state wins over DOM order');
  assert.equal(editor.control, currentTextarea, 'the selected row carries its exact native control');
  assert.equal(editor.translation, '当前编辑器译文');
});

test('current translation control identity outranks a stale editor-root identity', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-string-id', '202');
  row.setAttribute('title', 'new.key\nNew source\n列表译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-string-id', '101');
  editor.setAttribute('data-key', 'old.key');
  editor.setAttribute('data-original', 'Old source');
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = '当前编辑器译文';
  textarea.setAttribute('data-string-id', '202');
  textarea.setAttribute('data-key', 'new.key');
  textarea.setAttribute('data-original', 'New source');
  installTextareaControls(editor, [textarea]);
  isolateEditorQueries(document, editor);
  document.nodes = [row, editor];
  const site = load(document);
  const editorState = site.currentEditorState(document);
  assert.equal(editorState.id, 202, 'the live translation control carries the current occurrence id');
  assert.equal(editorState.key, 'new.key');
  assert.equal(editorState.original, 'New source');
  assert.equal(site.currentStringRow(document).translation, '当前编辑器译文');
});

test('same-root visible translation textareas prefer the focused current control', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-string-id', '202');
  row.setAttribute('title', 'new.key\nNew source\n列表译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-string-id', '202');
  editor.setAttribute('data-key', 'new.key');
  editor.setAttribute('data-original', 'New source');
  const oldTextarea = new Node(document, '', 'TEXTAREA');
  oldTextarea.className = 'translation';
  oldTextarea.value = '旧过渡控件';
  const currentTextarea = new Node(document, '', 'TEXTAREA');
  currentTextarea.className = 'translation';
  currentTextarea.value = '当前控件';
  installTextareaControls(editor, [oldTextarea, currentTextarea]);
  isolateEditorQueries(document, editor);
  document.activeElement = currentTextarea;
  document.nodes = [row, editor];
  const site = load(document);
  const editorState = site.currentEditorState(document);
  assert.equal(editorState.control, currentTextarea);
  assert.equal(editorState.translation, '当前控件');
  assert.equal(site.currentStringRow(document).translation, '当前控件');
});

test('same-root visible translation textareas use one semantic current control', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-string-id', '202');
  row.setAttribute('title', 'new.key\nNew source\n列表译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-string-id', '202');
  editor.setAttribute('data-key', 'new.key');
  editor.setAttribute('data-original', 'New source');
  const oldTextarea = new Node(document, '', 'TEXTAREA');
  oldTextarea.className = 'translation';
  oldTextarea.value = '旧过渡控件';
  const currentTextarea = new Node(document, '', 'TEXTAREA');
  currentTextarea.className = 'translation';
  currentTextarea.value = '语义当前控件';
  currentTextarea.setAttribute('data-current', 'true');
  installTextareaControls(editor, [oldTextarea, currentTextarea]);
  isolateEditorQueries(document, editor);
  document.nodes = [row, editor];
  const site = load(document);
  const editorState = site.currentEditorState(document);
  assert.equal(editorState.control, currentTextarea);
  assert.equal(editorState.translation, '语义当前控件');
});

test('same-root visible translation textareas without focus or semantic state are rejected', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-string-id', '202');
  row.setAttribute('title', 'new.key\nNew source\n列表译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-string-id', '202');
  editor.setAttribute('data-key', 'new.key');
  editor.setAttribute('data-original', 'New source');
  const firstTextarea = new Node(document, '', 'TEXTAREA');
  firstTextarea.className = 'translation';
  firstTextarea.value = '第一过渡控件';
  const secondTextarea = new Node(document, '', 'TEXTAREA');
  secondTextarea.className = 'translation';
  secondTextarea.value = '第二过渡控件';
  installTextareaControls(editor, [firstTextarea, secondTextarea]);
  isolateEditorQueries(document, editor);
  document.nodes = [row, editor];
  const site = load(document);
  assert.equal(site.currentEditorState(document), null);
  assert.equal(site.currentStringRow(document).translation, '列表译文', 'ambiguous controls cannot overwrite the exact list row');
});

test('row click never merges the old editor before Vue switches its active row', () => {
  const document = new Document();
  const oldRow = new Node(document);
  oldRow.className = 'string active';
  oldRow.setAttribute('title', 'old.key\nOld source\n旧行译文');
  const newRow = new Node(document);
  newRow.className = 'string';
  newRow.setAttribute('title', 'new.key\nNew source\n新行译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-key', 'old.key');
  editor.setAttribute('data-original', 'Old source');
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = '旧编辑器译文';
  editor.querySelector = selector => selector === 'textarea.translation' ? textarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return oldRow;
    if (selector === '.editor') return editor;
    return null;
  };
  document.nodes = [oldRow, newRow, editor];
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((current, event) => {
    seen.push([current?.key || null, current?.translation || '', event.reason]);
  });
  document.listeners.click({ target: newRow });
  assert.deepEqual(seen.at(-1), ['new.key', '新行译文', 'row-click']);
  stop();
});

test('does not merge an identity-less stale textarea into a newly active row', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'new.key\nNew source\n新译文');
  const editor = new Node(document);
  editor.className = 'editor';
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = '旧词条译文';
  editor.querySelector = selector => selector === 'textarea.translation' ? textarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return editor;
    return null;
  };
  document.nodes = [row, editor];
  const site = load(document);
  const current = site.currentStringRow(document);
  assert.equal(current.key, 'new.key');
  assert.equal(current.translation, '新译文');
});

test('prefers explicit data-string-id, data-id, and data-csv-id over textual ids', () => {
  const document = new Document();
  const row = new Node(document, 'ID 41 stale label');
  row.className = 'string active';
  row.setAttribute('data-string-id', '77');
  row.setAttribute('data-id', '88');
  row.setAttribute('data-csv-id', '99');
  row.setAttribute('title', 'the.ogre\nthe Ogre\n食人魔');
  document.nodes = [row];
  const site = load(document);
  assert.equal(site.currentStringId(document), 77);
  assert.equal(site.visibleStringRows(document)[0].id, 77);
});

test('editor identity attributes keep the exact id and editor file identity', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-string-id', '33');
  row.setAttribute('title', 'the.ogre\nthe Ogre\n列表译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-id', '55');
  editor.setAttribute('data-file-id', '42');
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = '编辑器译文';
  editor.querySelector = selector => selector === 'textarea.translation' ? textarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return editor;
    return null;
  };
  document.nodes = [row, editor];
  const site = load(document);
  // data-string-id on the selected row is exact; the editor's unrelated
  // data-id cannot be used to overwrite that row or its translation.
  assert.equal(site.currentStringRow(document).translation, '列表译文');
  const editorRow = site.currentEditorRow(document);
  assert.equal(editorRow.id, 55);
  assert.equal(editorRow.fileId, 42, 'native editor file identity is not replaced by route file=9');
});

test('does not merge an editor with the right id but a different occurrence', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-string-id', '71');
  row.setAttribute('data-row-index', '12');
  row.setAttribute('title', 'shared.key\nSame source\n当前行译文');
  const editor = new Node(document);
  editor.className = 'editor';
  editor.setAttribute('data-string-id', '71');
  editor.setAttribute('data-row-index', '13');
  const textarea = new Node(document, '', 'TEXTAREA');
  textarea.className = 'translation';
  textarea.value = '另一出现译文';
  editor.querySelector = selector => selector === 'textarea.translation' ? textarea : null;
  document.querySelector = selector => {
    if (selector === '.string.active') return row;
    if (selector === '.editor') return editor;
    return null;
  };
  document.nodes = [row, editor];
  const site = load(document);
  assert.equal(site.currentStringRow(document).translation, '当前行译文');
});

test('does not fall back to the first visible row while the active class is transiently absent', async () => {
  const document = new Document();
  const first = new Node(document);
  first.className = 'string';
  first.setAttribute('title', 'first.key\nFirst source\n第一行');
  const second = new Node(document);
  second.className = 'string active';
  second.setAttribute('title', 'second.key\nSecond source\n第二行');
  document.nodes = [first, second];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((row, event) => seen.push([event.state, row?.key || null]), {
    MutationObserver: Observer,
  });
  second.className = 'string';
  assert.equal(site.currentStringRow(document), null, 'no active semantic row means no current row');
  observer.callback([{ type: 'attributes', target: second, attributeName: 'class' }]);
  await Promise.resolve();
  await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['ambiguous', 'second.key'], 'the last exact row survives the Vue transition');
  stop();
});

test('ordinary editor clicks never manufacture a string row or read body textContent', () => {
  const document = new Document();
  const first = new Node(document);
  first.className = 'string';
  first.setAttribute('title', 'first.key\nFirst source\n第一行');
  const second = new Node(document);
  second.className = 'string active';
  second.setAttribute('title', 'second.key\nSecond source\n第二行');
  const editor = new Node(document, 'Editor ID 991');
  editor.className = 'editor';
  const idButton = new Node(document, 'Button ID 992', 'BUTTON');
  editor.appendChild(idButton);
  const plainEditor = new Node(document);
  plainEditor.className = 'editor';
  const plainButton = new Node(document, 'Save', 'BUTTON');
  plainEditor.appendChild(plainButton);
  document.body.appendChild(editor);
  document.body.appendChild(plainEditor);
  document.nodes = [first, second, editor, plainEditor];
  let bodyReads = 0;
  Object.defineProperty(document.body, 'textContent', {
    configurable: true,
    get() { bodyReads += 1; return 'Page chrome ID 993'; },
    set() {},
  });
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((row, event) => seen.push([event.state, row?.key || null, row?.id ?? null]), {
    MutationObserver: null,
  });
  document.listeners.click({ target: idButton });
  document.listeners.click({ target: plainButton });
  assert.deepEqual(seen, [['active', 'second.key', null]], 'non-row clicks keep the exact active row');
  assert.equal(bodyReads, 0, 'click identity never reads the page body text');
  stop();
});

test('includes DOM occurrence context and emits when the visible translation changes', async () => {
  const document = new Document();
  document.location = { href: 'https://paratranz.cn/projects/14173/strings?file=9&page=1' };
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-row-index', '11');
  row.setAttribute('title', 'shared.key\nSame source\n第一');
  document.nodes = [row];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent(value => seen.push([value?.fileId, value?.rowIndex, value?.translation]), { MutationObserver: Observer });
  row.setAttribute('title', 'shared.key\nSame source\n第二');
  observer.callback([{ type: 'attributes', target: row, attributeName: 'title' }]);
  await Promise.resolve();
  await Promise.resolve();
  assert.deepEqual(seen, [[9, 11, '第一'], [9, 11, '第二']]);
  stop();
});

test('retains the active occurrence across transient null bursts and confirms route absence after debounce', async () => {
  const document = new Document();
  document.location = { href: 'https://paratranz.cn/projects/14173/strings?file=9&page=1' };
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('data-row-index', '11');
  row.setAttribute('title', 'leaf.key\nLeaf source\n叶节点');
  document.nodes = [row];
  let observer;
  const timers = [];
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const events = [];
  const stop = site.subscribeCurrent((value, event) => {
    seen.push([event.state, value?.key || null]);
    events.push(event);
  }, {
    MutationObserver: Observer,
    setTimeout(callback) { timers.push(callback); return timers.length; },
    clearTimeout() {},
  });

  document.nodes = [];
  observer.callback([{ type: 'childList', target: row, addedNodes: [], removedNodes: [row] }]);
  await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['ambiguous', 'leaf.key']);
  assert.notEqual(events.at(-1).confirmed, true, 'transient ambiguity is never a confirmed clear');

  document.nodes = [row];
  observer.callback([{ type: 'childList', target: row, addedNodes: [row], removedNodes: [] }]);
  await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['active', 'leaf.key']);

  document.nodes = [];
  document.location.href = 'https://paratranz.cn/projects/14173/strings?file=10&page=1';
  observer.callback([{ type: 'childList', target: row, addedNodes: [], removedNodes: [row] }]);
  await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['loading-file', 'leaf.key']);
  assert.notEqual(events.at(-1).confirmed, true, 'route loading retains the active row');
  timers.shift()();
  assert.deepEqual(seen.at(-1), ['no-selection', null]);
  assert.equal(events.at(-1).confirmed, true, 'only stable route absence confirms no selection');
  stop();
});

test('initial genuine absence is an explicit no-selection state', () => {
  const document = new Document();
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((value, event) => seen.push([event.state, value, event.confirmed]), { MutationObserver: null });
  assert.deepEqual(seen, [['no-selection', null, true]]);
  stop();
});

test('the 105th row preserves its occurrence on page two and the legacy callback reports its page position', () => {
  const document = new Document();
  document.location = new URL('https://paratranz.cn/projects/14173/strings?file=9&page=2');
  document.nodes = Array.from({ length: 5 }, (_, index) => {
    const row = new Node(document);
    row.className = index === 4 ? 'string active' : 'string';
    row.setAttribute('data-string-id', 101 + index);
    row.setAttribute('data-row-index', 100 + index);
    return row;
  });
  const site = load(document);
  const visible = site.visibleStringRows(document).at(-1);
  assert.deepEqual([visible.id, visible.rowIndex, visible.visibleIndex, visible.index], [105, 104, 4, undefined]);
  assert.equal(site.currentStringRow(document).rowIndex, 104);
  const indexes = [];
  const stop = site.onSentenceChange(index => indexes.push(index));
  assert.deepEqual(indexes, [4]);
  stop();
});

test('Vue editor identity works with an inner, outer or combined string-editor and a read-only control', () => {
  for (const nesting of ['inner', 'outer', 'combined']) {
    const document = new Document();
    const editor = new Node(document);
    editor.className = nesting === 'combined' ? 'editor string-editor' : 'editor';
    const component = nesting === 'combined' ? editor : new Node(document);
    component.className = nesting === 'combined' ? editor.className : 'string-editor';
    if (nesting === 'inner') editor.appendChild(component);
    if (nesting === 'outer') component.appendChild(editor);
    document.nodes = [nesting === 'outer' ? component : editor];
    component.__vue__ = { item: { id: '105', file: '18', rowIndex: 104, key: 'vue', original: 'Source', translation: '服务器译文' } };
    const control = new Node(document, '', 'textarea');
    control.className = 'translation';
    control.value = '当前译文';
    const another = new Node(document, '', 'textarea');
    another.className = 'translation active';
    another.value = '不可借用';
    const controls = [control];
    installTextareaControls(editor, controls);
    if (nesting === 'outer') component.querySelectorAll = editor.querySelectorAll;
    isolateEditorQueries(document, editor);
    const query = document.querySelector.bind(document);
    document.querySelector = selector => selector === '.string-editor' ? component : query(selector);
    const site = load(document);
    assert.equal(site.currentStringRow(document).translation, '当前译文', nesting);
    control.disabled = true;
    const disabled = site.currentStringRow(document);
    assert.deepEqual([disabled.id, disabled.fileId, disabled.rowIndex, disabled.control, disabled.readOnly, disabled.authoritative,
      disabled.translation], [105, 18, 104, null, true, true, '服务器译文'], nesting);
    control.disabled = false;
    editor.appendChild(another);
    controls.push(another);
    assert.equal(site.currentStringRow(document).control, null, nesting);
    document.activeElement = control;
    assert.equal(site.currentStringRow(document).control, control, nesting);
    document.activeElement = null;
    component.__vue__.item.id = 'invalid';
    another.className = 'translation';
    assert.equal(site.currentEditorState(document), null, nesting);
  }
});

test('route and file signals retry an in-place Vue page update and stop on identity changes, row clicks or teardown', () => {
  const document = new Document();
  document.location = new URL('https://paratranz.cn/projects/14173/strings?file=9');
  document.defaultView = new EventTarget();
  const component = new Node(document);
  component.className = 'string-editor';
  component.__vue__ = { item: { id: 5, file: 9, key: 'first', original: 'First' } };
  document.nodes = [component];
  const query = document.querySelector.bind(document);
  document.querySelector = selector => selector === '.string-editor' ? component : query(selector);
  const timers = new Map();
  const seen = [];
  const site = load(document);
  const stop = site.observeCurrent({ onChange: row => seen.push(row?.id), setTimeout(callback, delay) {
    const ticket = { delay };
    timers.set(ticket, callback);
    return ticket;
  }, clearTimeout(ticket) { timers.delete(ticket); } });
  const delays = () => [...timers.keys()].map(ticket => ticket.delay);
  const retryDelays = [80, 250, 600, 1200];
  const run = delay => {
    const ticket = [...timers.keys()].find(value => value.delay === delay);
    const callback = timers.get(ticket);
    timers.delete(ticket);
    callback();
  };
  const next = new Node(document, '2', 'button');
  next.className = 'page-link';
  document.listeners.click({ target: next });
  assert.deepEqual(delays(), retryDelays);
  run(80);
  assert.deepEqual(delays(), [250, 600, 1200]);
  component.__vue__.item = { id: 105, file: 9, key: 'next', original: 'Next' };
  run(250);
  assert.deepEqual(seen, [5, 105]);
  assert.deepEqual(delays(), []);

  const select = new Node(document, '', 'select');
  select.setAttribute('name', 'file');
  document.listeners.change({ type: 'change', target: select });
  assert.deepEqual(delays(), retryDelays);
  document.location.search = '?file=18';
  document.defaultView.dispatchEvent(new Event('popstate'));
  assert.deepEqual(delays(), retryDelays);
  document.location.hash = '#latest';
  document.defaultView.dispatchEvent(new Event('hashchange'));
  assert.deepEqual(delays(), retryDelays);
  document.location.hash = '#silent';
  run(80);
  assert.deepEqual(delays(), []);
  stop.notifyRouteChange();
  const row = new Node(document, 'ID 201');
  row.className = 'string';
  document.listeners.click({ target: row });
  assert.equal(seen.at(-1), 201);
  assert.deepEqual(delays(), []);
  stop.refresh();
  assert.equal(seen.at(-1), 105);
  stop.notifyRouteChange();
  stop();
  document.defaultView.dispatchEvent(new Event('hashchange'));
  assert.deepEqual(delays(), []);
});

test('mutations inside retained Vue editor and list row descendants refresh the authoritative identity', () => {
  const document = new Document();
  const component = new Node(document);
  component.className = 'string-editor';
  component.__vue__ = { item: { id: 5, file: 9 } };
  const row = new Node(document);
  row.className = 'string';
  const label = row.appendChild(new Node(document));
  const text = label.appendChild(new Node(document, 'label', '#text'));
  const editorText = component.appendChild(new Node(document, 'value', '#text'));
  document.nodes = [component, row];
  const query = document.querySelector.bind(document);
  document.querySelector = selector => selector === '.string-editor' ? component : query(selector);
  let mutate;
  class Observer {
    constructor(callback) { mutate = callback; }
    observe(_target, options) { assert.equal(options.characterData, true); }
    disconnect() {}
  }
  const frames = [];
  const seen = [];
  const site = load(document);
  const stop = site.observeCurrent({ MutationObserver: Observer, onChange: value => seen.push(value.id),
    requestAnimationFrame(callback) { frames.push(callback); } });
  for (const [index, [type, target]] of [['characterData', text], ['childList', label], ['attributes', label],
    ['characterData', editorText]].entries()) {
    component.__vue__.item.id = 105 + index;
    mutate([{ type, target, attributeName: 'title' }]);
    assert.equal(frames.length, 1);
    frames.shift()();
  }
  assert.deepEqual(seen, [5, 105, 106, 107, 108]);
  stop();
});

test('an explicit site no-selection signal confirms a same-route clear', async () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'selected.key\nSelected\n已选择');
  document.nodes = [row];
  let observer;
  let explicitlyEmpty = false;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((value, event) => seen.push([event.state, value?.key || null, event.confirmed]), {
    MutationObserver: Observer,
    isExplicitNoSelection: () => explicitlyEmpty,
  });
  explicitlyEmpty = true;
  document.nodes = [];
  observer.callback([{ type: 'childList', target: row, addedNodes: [], removedNodes: [row] }]);
  await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['no-selection', null, true]);
  stop();
});

test('generic none-data nodes are not treated as a ParaTranz no-selection contract', async () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string active';
  row.setAttribute('title', 'selected.key\nSelected\n已选择');
  document.nodes = [row];
  let observer;
  class Observer {
    constructor(callback) { this.callback = callback; observer = this; }
    observe() {}
    disconnect() {}
  }
  const site = load(document);
  const seen = [];
  const stop = site.subscribeCurrent((value, event) => seen.push([event.state, value?.key || null, event.confirmed]), {
    MutationObserver: Observer,
  });
  const unrelatedEmptyState = new Node(document);
  unrelatedEmptyState.setAttribute('data-no-current-string', 'true');
  document.nodes = [unrelatedEmptyState];
  observer.callback([{ type: 'childList', target: document.body, addedNodes: [unrelatedEmptyState], removedNodes: [row] }]);
  await Promise.resolve(); await Promise.resolve();
  assert.deepEqual(seen.at(-1), ['ambiguous', 'selected.key', undefined]);
  stop();
});

test('does not click the first visible row when a duplicate key has no occurrence locator', () => {
  const document = new Document();
  const first = new Node(document, '');
  const second = new Node(document, '');
  first.className = second.className = 'string';
  first.setAttribute('title', 'shared.key\nSame source\n第一');
  second.setAttribute('title', 'shared.key\nSame source\n第二');
  document.nodes = [first, second];
  const site = load(document);
  assert.equal(site.clickVisibleString(null, document, { key: 'shared.key' }), null);
  assert.equal(first.clicked, undefined);
  assert.equal(second.clicked, undefined);
});

test('mounts a sibling sentence tab and exposes show/hide/current-active API', () => {
  const document = new Document();
  const tabs = new Node(document);
  const history = new Node(document, '历史');
  history.role = 'tab';
  tabs.appendChild(history);
  document.nodes = [history];
  const site = load(document);
  const controller = site.mountPanel({ document, reference: history });
  assert.ok(controller);
  assert.equal(controller.isVisible(), false);
  controller.show();
  assert.equal(controller.isCurrentActive(), true);
  controller.hide();
  assert.equal(controller.isCurrentActive(), false);
  assert.equal(tabs.children.length, 3);
  assert.equal(history.parentElement, tabs);
  assert.equal(tabs.children[0].textContent, '历史');
  assert.equal(tabs.children[1].textContent, 'Sorcery校对');
});

test('findTabReference stays in the native right-sidebar nav without repeated full-document scans', () => {
  const document = new Document();
  const shell = new Node(document, '', 'ASIDE');
  shell.className = 'sidebar-right';
  const nav = new Node(document, '', 'UL');
  nav.className = 'nav nav-pills nav-fill';
  const item = new Node(document, '', 'LI');
  item.className = 'nav-item';
  const history = new Node(document, '历史', 'A');
  history.className = 'nav-link';
  item.appendChild(history);
  nav.appendChild(item);
  shell.appendChild(nav);
  document.nodes = [shell, nav, item, history];

  const selectors = [];
  const originalQuery = document.querySelector.bind(document);
  document.querySelector = (selector) => {
    selectors.push(selector);
    if (selector === '.sidebar-right') return shell;
    return originalQuery(selector);
  };
  const site = load(document);
  for (let index = 0; index < 100; index += 1) {
    assert.equal(site.findTabReference(document), history);
  }

  assert.equal(document.queryCount, 0, 'right-sidebar discovery must not query the whole document repeatedly');
  assert.deepEqual(selectors, Array.from({ length: 100 }, () => '.sidebar-right'));
});

test('findTabReference does not rescan a native document while the sidebar is still absent', () => {
  const document = new Document();
  // A browser Document exposes a native element tree; querySelector(null) is
  // authoritative until Vue commits the sidebar.  The DOM-light Document
  // above intentionally omits documentElement/body selectors for legacy
  // fixture compatibility, so model the real API explicitly here.
  document.documentElement = { querySelectorAll() { throw new Error('unexpected full-tree scan'); } };
  const selectors = [];
  document.querySelector = (selector) => {
    selectors.push(selector);
    return null;
  };
  const site = load(document);
  for (let index = 0; index < 100; index += 1) {
    assert.equal(site.findTabReference(document), null);
  }
  assert.deepEqual(selectors, Array.from({ length: 100 }, () => '.sidebar-right'));
  assert.equal(document.queryCount, 0, 'missing right sidebar must not trigger a full querySelectorAll fallback');
});

test('clones ParaTranz native li and a tab structure instead of inserting a foreign button', () => {
  const document = new Document();
  const tabs = new Node(document, '', 'UL');
  const item = new Node(document, '', 'LI');
  item.className = 'nav-item';
  const history = new Node(document, '历史', 'A');
  history.role = 'tab';
  history.className = 'nav-link';
  history.setAttribute('role', 'tab');
  item.appendChild(history);
  tabs.appendChild(item);
  const panelParent = new Node(document, '', 'DIV');
  document.nodes = [history, item, tabs, panelParent];
  const site = load(document);
  const controller = site.mountPanel({ document, reference: history, panelParent });
  assert.ok(controller);
  assert.equal(tabs.children.length, 2);
  assert.equal(tabs.children[1].tagName, 'LI');
  assert.equal(tabs.children[1].className, 'nav-item');
  assert.equal(controller.tab.tagName, 'A');
  assert.equal(controller.tab.className, 'nav-link');
  assert.equal(controller.tab.textContent, 'Sorcery校对');
});

test('mountPanel accepts the UI host element and emits the visible row index', () => {
  const document = new Document();
  const tabs = new Node(document);
  const history = new Node(document, '历史');
  history.role = 'tab';
  tabs.appendChild(history);
  const host = new Node(document);
  const row = new Node(document, 'ID 91');
  row.className = 'string active';
  row.setAttribute('data-row-index', '0');
  document.nodes = [history, host, row];
  const site = load(document);
  const handle = site.mountPanel({ document, reference: history, element: host });
  assert.equal(handle.element, host);
  assert.equal(handle.tab.textContent, 'Sorcery校对');
  assert.equal(host.parentElement, tabs);
  let index = null;
  const stop = site.onSentenceChange(value => { index = value; });
  assert.equal(index, 0);
  stop();
});

test('recognizes current ParaTranz labels and tooltip attributes, and falls back to at least two visible native controls', () => {
  const document = new Document();
  const sidebar = document.body.appendChild(new Node(document));
  sidebar.className = 'sidebar-right';
  document.querySelector = () => sidebar;
  const site = load(document);
  const list = sidebar.appendChild(new Node(document, '', 'UL'));
  const first = list.appendChild(new Node(document, '', 'LI')).appendChild(new Node(document, 'First', 'A'));
  first.className = 'nav-link';
  const second = list.appendChild(new Node(document, '', 'LI')).appendChild(new Node(document, 'Second', 'BUTTON'));
  list.className = 'nav nav-pills';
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
});

test('inserts after the last native tab and keeps the panel within the right sidebar', () => {
  const document = new Document();
  const sidebar = document.body.appendChild(new Node(document));
  sidebar.className = 'sidebar-right';
  document.querySelector = () => sidebar;
  const outside = document.body.appendChild(new Node(document));
  outside.setAttribute('role', 'tabpanel');
  document.getElementById = () => outside;
  const list = sidebar.appendChild(new Node(document));
  list.setAttribute('role', 'tablist');
  const history = list.appendChild(new Node(document, '历史', 'BUTTON'));
  history.setAttribute('aria-controls', 'out-of-bounds');
  const native = list.appendChild(new Node(document, 'Second', 'BUTTON'));
  const nativePane = list.appendChild(new Node(document));
  nativePane.setAttribute('role', 'tabpanel');
  nativePane.appendChild(new Node(document, 'Panel action', 'BUTTON'));
  const site = load(document);
  const controller = site.mountPanel({ document, reference: history });
  assert.deepEqual(list.children, [history, native, controller.tab, nativePane]);
  assert.equal(controller.panel.parentElement, sidebar);
  controller.destroy();
  assert.equal(site.mountPanel({ document, reference: history, panelParent: outside }).panel.parentElement, sidebar);
});

test('reuses a visible controller with the trimmed label and repairs a dirty controller', () => {
  const document = new Document();
  const sidebar = document.body.appendChild(new Node(document));
  sidebar.className = 'sidebar-right';
  document.querySelector = () => sidebar;
  const reference = sidebar.appendChild(new Node(document, '历史', 'BUTTON'));
  const site = load(document);
  const options = { document, reference };
  let controller = site.mountPanel(options);
  controller.tab.textContent = ' Sorcery校对 ';
  assert.equal(site.mountPanel(options), controller);
  for (const dirty of [
    handle => { handle.tab.textContent = '历史'; },
    handle => { handle.tab.hidden = true; },
    handle => { handle.panel.remove(); document.body.appendChild(handle.panel); },
    handle => { handle.panel = null; },
  ]) {
    const previous = controller;
    dirty(previous);
    controller = site.mountPanel(options);
    assert.notEqual(controller, previous);
    assert.equal(previous.tab.isConnected, false);
    assert.equal(controller.tab.textContent, 'Sorcery校对');
    assert.equal(controller.panel.parentElement, sidebar);
  }
});

test('reapplies the shown state after Vue handles the click and clears the pending timer on destroy', () => {
  const document = new Document();
  const sidebar = document.body.appendChild(new Node(document));
  sidebar.className = 'sidebar-right';
  document.querySelector = () => sidebar;
  const reference = sidebar.appendChild(new Node(document, '历史', 'BUTTON'));
  const timers = new Map();
  let nextId = 0;
  document.defaultView = {
    setTimeout(callback, delay) { assert.equal(delay, 0); timers.set(++nextId, callback); return nextId; },
    clearTimeout(id) { timers.delete(id); },
  };
  const site = load(document);
  const controller = site.mountPanel({ document, reference });
  controller.tab.click();
  assert.equal(controller.isCurrentActive(), true);
  controller.tab.setAttribute('aria-selected', 'false');
  reference.setAttribute('aria-selected', 'true');
  controller.panel.hidden = true;
  const drain = () => {
    const [id, callback] = timers.entries().next().value;
    timers.delete(id);
    callback();
  };
  drain();
  assert.equal(controller.isCurrentActive(), true);
  assert.equal(controller.panel.hidden, false);
  assert.equal(reference.getAttribute('aria-selected'), 'false');
  controller.tab.click();
  const afterHide = timers.values().next().value;
  controller.hide();
  assert.equal(timers.size, 0);
  afterHide();
  assert.equal(controller.panel.hidden, true);
  controller.tab.click();
  const late = timers.values().next().value;
  controller.destroy();
  assert.equal(timers.size, 0);
  late();
  assert.equal(controller.panel.hidden, true);
});

test('mounted review panel sizes the right column only while shown', () => {
  const document = new Document();
  const tabs = new Node(document);
  const history = new Node(document, '历史');
  history.role = 'tab';
  tabs.appendChild(history);
  const panelParent = new Node(document);
  Object.assign(panelParent.style, { height: '480px', display: 'grid', minHeight: '24px', flexDirection: 'row' });
  const initialStyle = { ...panelParent.style };
  const host = new Node(document);
  document.nodes = [history, host, panelParent];
  const site = load(document);
  let shown = 0;
  const controller = site.mountPanel({ document, reference: history, panelParent, element: host, onShow: () => { shown += 1; } });
  assert.ok(controller);
  assert.deepEqual(panelParent.style, initialStyle);
  controller.show();
  assert.equal(panelParent.style.height, '480px');
  assert.equal(panelParent.style.display, 'flex');
  assert.equal(panelParent.style.minHeight, '0');
  assert.equal(panelParent.style.flexDirection, 'column');
  assert.equal(host.style.height, '100%');
  assert.equal(host.style.maxHeight, '100%');
  assert.equal(host.style.minHeight, '0');
  assert.equal(host.style.display, 'flex');
  assert.equal(host.style.flex, '1 1 auto');
  assert.equal(shown, 1, 'show notifies the UI after the panel becomes measurable');
  controller.hide();
  assert.deepEqual(panelParent.style, initialStyle);
  panelParent.style.display = 'block';
  controller.show();
  controller.destroy();
  assert.deepEqual(panelParent.style, { ...initialStyle, display: 'block' });
  assert.equal(host.removed, true);
});

test('mounts a modern right tablist, snapshots current siblings, and hands native clicks to Vue', () => {
  const document = new Document();
  const left = new Node(document);
  left.className = 'sidebar-left';
  const leftHistory = left.appendChild(new Node(document, '历史', 'BUTTON'));
  const right = new Node(document);
  right.className = 'sidebar-right';
  const tabs = right.appendChild(new Node(document));
  tabs.setAttribute('role', 'tablist');
  const history = tabs.appendChild(new Node(document, '历史', 'BUTTON'));
  history.setAttribute('aria-label', '历史');
  history.setAttribute('aria-selected', 'true');
  history.setAttribute('aria-controls', 'history-panel');
  const content = right.appendChild(new Node(document));
  content.className = 'tab-content';
  const historyPanel = content.appendChild(new Node(document));
  historyPanel.setAttribute('role', 'tabpanel');
  document.nodes = [left, leftHistory, right, tabs, history, content, historyPanel];
  document.getElementById = id => id === 'history-panel' ? historyPanel : null;
  let refreshPanels;
  class MutationObserver {
    constructor(callback) { refreshPanels = callback; }
    observe(node, options) { assert.equal(node, content); assert.deepEqual({ ...options }, { childList: true }); }
    disconnect() { refreshPanels = null; }
  }
  const site = load(document, undefined, { MutationObserver });
  const concealment = `data-${site.TAB_MARKER}-concealed`;
  assert.equal(site.findTabReference(document), history);
  assert.equal(site.mountPanel({ document, reference: leftHistory }), null);
  const controller = site.mountPanel({ document });
  assert.equal(controller.tab.parentElement, tabs);
  assert.equal(controller.panel.parentElement, content);

  const glossary = tabs.appendChild(new Node(document, '术语', 'BUTTON'));
  glossary.setAttribute('aria-selected', 'true');
  const glossaryPanel = content.appendChild(new Node(document));
  glossaryPanel.style.display = 'block';
  controller.show();
  assert.equal(glossary.getAttribute('aria-selected'), 'false');
  assert.equal(glossaryPanel.getAttribute(concealment), 'true');
  assert.equal(glossaryPanel.style.display, 'block');
  assert.equal(controller.panel.style.maxHeight, 'calc(100dvh - 3rem)');
  controller.hide();
  assert.equal(glossary.getAttribute('aria-selected'), 'true');
  assert.equal(glossaryPanel.style.display, 'block');
  assert.equal(glossaryPanel.getAttribute(concealment), null);
  assert.equal(glossaryPanel.getAttribute('aria-hidden'), null);

  controller.show();
  historyPanel.remove();
  const replacement = content.appendChild(new Node(document));
  const added = content.appendChild(new Node(document));
  refreshPanels();
  assert.equal(historyPanel.getAttribute(concealment), null);
  assert.equal(replacement.getAttribute(concealment), 'true');
  assert.equal(added.getAttribute(concealment), 'true');
  glossary.setAttribute('aria-selected', 'true');
  glossaryPanel.style.display = 'flex';
  replacement.hidden = true;
  replacement.style.display = 'none';
  replacement.setAttribute('aria-hidden', 'true');
  tabs.listeners.click({ target: glossary });
  assert.equal(controller.isVisible(), false);
  assert.equal(glossary.getAttribute('aria-selected'), 'true');
  assert.equal(history.getAttribute('aria-selected'), 'false');
  assert.equal(glossaryPanel.style.display, 'flex');
  assert.equal(glossaryPanel.hidden, false);
  assert.equal(replacement.hidden, true);
  assert.equal(replacement.style.display, 'none');
  assert.equal(replacement.getAttribute('aria-hidden'), 'true');
  assert.equal(replacement.getAttribute(concealment), null);
  assert.equal(added.getAttribute(concealment), null);
  assert.equal(refreshPanels, null);
  assert.equal(content.style.height, '');
});

test('mounts a real fourth tab beside untyped ParaTranz tabs and switches the content pane', () => {
  const document = new Document();
  const shell = new Node(document);
  const tabs = new Node(document);
  const history = new Node(document, '历史');
  const glossary = new Node(document, '术语');
  const comments = new Node(document, '注释');
  history.className = glossary.className = comments.className = 'pt-tab';
  tabs.appendChild(history);
  tabs.appendChild(glossary);
  tabs.appendChild(comments);
  const content = new Node(document);
  content.className = 'ant-tabs-content-holder';
  const nativePanel = new Node(document);
  nativePanel.className = 'ant-tabs-tabpane';
  content.appendChild(nativePanel);
  shell.appendChild(tabs);
  shell.appendChild(content);
  document.nodes = [history, glossary, comments, shell, tabs, content, nativePanel];
  const site = load(document);
  const host = new Node(document);
  const controller = site.mountPanel({ document, element: host });
  assert.ok(controller);
  assert.notEqual(controller.tab, history);
  assert.equal(controller.tab.parentElement, tabs);
  assert.equal(controller.tab.textContent, 'Sorcery校对');
  assert.equal(controller.element.parentElement, content);
  assert.equal(nativePanel.hidden, false);
  controller.show();
  assert.equal(controller.isCurrentActive(), true);
  assert.equal(host.hidden, false);
  assert.equal(nativePanel.getAttribute(`data-${site.TAB_MARKER}-concealed`), 'true');
  controller.hide();
  assert.equal(host.hidden, true);
  assert.equal(nativePanel.hidden, false);
  assert.equal(nativePanel.getAttribute(`data-${site.TAB_MARKER}-concealed`), null);
});

test('preserves the real PZAi li.nav-item and a.nav-link structure without role tab', () => {
  const document = new Document();
  const shell = new Node(document);
  shell.className = 'sidebar-right';
  const nav = new Node(document, '', 'ul');
  nav.className = 'nav nav-pills scroll';
  const item = new Node(document, '', 'li');
  item.className = 'nav-item';
  const history = new Node(document, '历史', 'a');
  history.className = 'nav-link active';
  item.appendChild(history);
  nav.appendChild(item);
  const panels = new Node(document);
  panels.className = 'tabs mt-2';
  const other = nav.appendChild(new Node(document, '', 'li'));
  other.appendChild(new Node(document, '术语', 'a')).className = 'nav-link';
  const nativePanel = new Node(document);
  nativePanel.className = 'tab active';
  panels.appendChild(nativePanel);
  shell.appendChild(nav);
  shell.appendChild(panels);
  document.nodes = [shell, nav, item, history, panels, nativePanel];
  const site = load(document);
  const host = new Node(document);
  host.className = 'tab';
  const controller = site.mountPanel({ document, reference: history, element: host });
  assert.equal(controller.tab.tagName, 'A');
  assert.match(controller.tab.className, /nav-link/);
  assert.equal(controller.tab.parentElement.tagName, 'LI');
  assert.equal(controller.tab.parentElement.parentElement, nav);
  assert.equal(item.nextSibling, controller.tab.parentElement);
  assert.equal(controller.tab.parentElement.nextSibling, other);
  assert.equal(host.parentElement, panels);
});

test('keeps navigation in the current tab and returns multiple candidates for UI selection', () => {
  const document = new Document();
  const historyCalls = [];
  const site = load(document);
  const history = { pushState(_state, _title, url) { historyCalls.push(url); } };
  const result = site.navigateTo({ id: 33, fileId: 9 }, {
    document,
    rows: [{ id: 11 }, { id: 22 }, { id: 33 }],
    pageSize: 2,
    location: { href: 'https://paratranz.cn/projects/14173/strings?file=9&page=1', pathname: '/projects/14173/strings', search: '?file=9&page=1' },
    history,
  });
  assert.equal(result.status, 'navigated');
  assert.match(historyCalls[0], /id=33/);
  assert.match(historyCalls[0], /file=9/);
  assert.doesNotMatch(historyCalls[0], /page=/);
  assert.doesNotMatch(historyCalls[0], /anchor=/);
  assert.equal(site.navigateTo({ candidates: [{ id: 1 }, { id: 2 }] }, { rows: [] }).status, 'multiple');
});

test('clicks a visible no-id ParaTranz row by key instead of refusing navigation', () => {
  const document = new Document();
  const row = new Node(document);
  row.className = 'string';
  row.setAttribute('title', 'entry.key\nComplete source\n');
  document.nodes = [row];
  const site = load(document);
  const result = site.navigateTo({ key: 'entry.key' }, {
    document,
    rows: [{ key: 'entry.key', original: 'Complete source' }],
  });
  assert.equal(result.status, 'clicked');
  assert.equal(row.clicked, true);
});

test('prioritizes exact API key and keeps an untranslated row clickable among duplicate fragments', () => {
  const document = new Document();
  const first = new Node(document);
  first.className = 'string';
  first.setAttribute('title', 'duplicate.one\nSame English sentence\n');
  const second = new Node(document);
  second.className = 'string';
  second.setAttribute('title', 'duplicate.two\nSame English sentence\n');
  document.nodes = [first, second];
  const site = load(document);
  const result = site.navigateTo({ key: 'duplicate.two', original: 'Same English sentence', translation: '' }, {
    document,
    rows: [
      { id: 101, key: 'duplicate.one', original: 'Same English sentence', translation: '已翻译' },
      { id: 102, key: 'duplicate.two', original: 'Same English sentence', translation: '' },
    ],
  });
  assert.equal(result.status, 'clicked');
  assert.equal(first.clicked, undefined);
  assert.equal(second.clicked, true);
});

test('never selects another entry by original/source text when key is unavailable', () => {
  const document = new Document();
  const first = new Node(document);
  first.className = 'string';
  first.setAttribute('title', 'duplicate.one\nSame source\n甲');
  const second = new Node(document);
  second.className = 'string';
  second.setAttribute('title', 'duplicate.two\nSame source\n乙');
  document.nodes = [first, second];
  const site = load(document);

  assert.deepEqual(Array.from(site.findCandidates({ original: 'Same source' }, [
    { key: 'duplicate.one', original: 'Same source' },
    { key: 'duplicate.two', original: 'Same source' },
  ])), []);
  assert.equal(site.navigateTo({ original: 'Same source' }, { document, rows: [] }).status, 'missing');
  assert.equal(first.clicked, undefined);
  assert.equal(second.clicked, undefined);
});

test('disambiguates the same key across files and pages without using its source text', () => {
  const document = new Document();
  const site = load(document);
  const rows = [
    { id: 501, key: 'shared.key', fileId: 9, rowIndex: 0, original: 'Same' },
    { id: 777, key: 'shared.key', fileId: 10, rowIndex: 140, original: 'Same' },
  ];
  const candidates = site.findCandidates({ key: 'shared.key', fileId: 10, rowIndex: 140, original: 'Wrong' }, rows);
  assert.deepEqual(Array.from(candidates.map(row => row.id)), [777]);
  const result = site.navigateTo({ key: 'shared.key', fileId: 10, rowIndex: 140 }, {
    document,
    rows,
    pageSize: 100,
    location: { href: 'https://paratranz.cn/projects/14173/strings?file=9&page=1' },
    history: { pushState() {} },
  });
  assert.equal(result.status, 'navigated');
  assert.equal(result.row.id, 777);
  assert.equal(result.page, 1, 'API id navigation does not depend on a guessed page number');
});

test('cross-file navigation keeps an untranslated leaf identity and uses file plus API id', () => {
  const document = new Document();
  const historyCalls = [];
  const site = load(document);
  const untranslated = {
    id: 888, key: 'choice.untranslated', fileId: 12, rowIndex: 140,
    original: 'same', translation: '', stage: 0,
  };
  const result = site.navigateTo(untranslated, {
    document,
    rows: [untranslated],
    location: { href: 'https://paratranz.cn/projects/14173/strings?file=9&page=1' },
    history: { pushState(_state, _title, url) { historyCalls.push(url); } },
  });
  assert.equal(result.status, 'navigated');
  assert.match(historyCalls[0], /file=12/);
  assert.match(historyCalls[0], /id=888/);
  assert.doesNotMatch(historyCalls[0], /page=/);
});

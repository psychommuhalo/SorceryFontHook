import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { createRequire } from 'node:module';
import { Document } from './fixtures/assignment-document.mjs';

const require = createRequire(import.meta.url);
const flow = require('../userscript/40-flow.js');
const sentences = require('../userscript/30-sentences.js');

test('par192 expands the translated child with omitted slots and no target path map', () => {
  const path = 'Sorcery1/Sorcery1_Localization.csv.json';
  const source = JSON.parse(fs.readFileSync(new URL(`../../utf8/模版句/${path}`, import.meta.url), 'utf8'));
  const roots = source.filter(row => row.key.includes('par192.stitches.__default_paragraph_12'));
  const rows = [...roots, ...source.filter(row => roots.some(root => row.context?.includes(`::${root.key}`)))]
    .map((row, index) => ({ ...row, id: index + 1, __file: path }));
  const [root, child] = rows;
  const sentence = sentences.rebuildCurrent(rows, root);
  const binding = sentence.slotBindings.find(slot => slot.childBodies.some(row => row.id === child.id));
  assert.ok(binding);
  const options = { ...sentence, slotBindings: sentence.slotBindings.map(slot => ({ ...slot, childTargetBodyPaths: undefined })) };
  const model = flow.buildModel(options);
  const chinese = flow.serialize(model.chinese);
  assert.equal(chinese, sentence.chineseComplete);
  assert.ok(chinese.includes('{ {她|他}看着正需要来上一杯。|}'));
  assert.equal(chinese.includes('⟦She:02⟧'), false);
  const leaf = model.languageLeaves.chinese.find(node => node.templateRows.some(row => row.original === 'She'));
  assert.equal(leaf?.value, '她');
  assert.equal(leaf.node.templateOwners.some(item => item.row.id === child.id), true);
});

test('the flow preserves a deleted ParaTranz target when the English line has content', () => {
  const path = 'Sorcery1/Sorcery1_Localization.csv.json';
  const source = JSON.parse(fs.readFileSync(new URL(`../../utf8/模版句/${path}`, import.meta.url), 'utf8'));
  const row = source.find(row => row.key === 'talk_to_cantopani_man.stitches.push.content.1.userInfo.message');
  assert.ok(row.stage > 0);
  assert.equal(row.translation, '');
  for (const target of [row, { ...row, stage: 0, translation: ' ' }]) {
    const model = flow.buildModel({ row: target, source: row.original, translation: '' });
    assert.equal(flow.serialize(model.english), row.original);
    assert.equal(flow.serialize(model.chinese), '');
  }
});

test('literal paragraph markup stays visible and only real newlines split flow labels', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const source = 'First.<br>\nSecond.';
  const controller = flow.render(container, { mode: 'english', source });
  const node = container.querySelectorAll('.pt-flow-node')[0];
  assert.deepEqual(node.children[1].children.map(line => line.textContent), ['First.<br>', 'Second.']);
  assert.equal(flow.serialize(controller.model.english), source);
});

test('flow ignores Chinese fixed text accidentally pasted into Source expression context', () => {
  const model = flow.buildModel({
    context: {
      sourceExpression: '中文固定 ⟦Action:01⟧',
      slots: [{ token: '⟦Action:01⟧', expression: '{a|b}' }],
    },
    row: { original: 'English fixed ⟦Action:01⟧', translation: '中文固定⟦Action:01⟧' },
    targetTemplate: '中文固定⟦Action:01⟧',
    slotBindings: [{
      token: '⟦Action:01⟧',
      sourceIndex: 0,
      sourceExpression: '{a|b}',
      targetExpression: '{甲|乙}',
      rows: [],
    }],
  });
  assert.equal(model.english.children[0].value, 'English fixed ');
});

test('flow rejects CJK in full-sentence and slot metadata fallbacks', () => {
  const model = flow.buildModel({
    context: {
      fullSentence: '中文固定 ⟦Choice:01⟧',
      slots: [{ token: '⟦Choice:01⟧', expression: '中文叶子' }],
    },
    row: { original: 'English fixed ⟦Choice:01⟧', translation: '中文固定⟦Choice:01⟧' },
  });
  assert.equal(flow.serialize(model.english), 'English fixed ⟦Choice:01⟧');
});

class FakeClassList {
  constructor() { this.values = new Set(); }
  add(...values) { values.forEach(value => this.values.add(value)); }
  remove(...values) { values.forEach(value => this.values.delete(value)); }
  contains(value) { return this.values.has(value); }
  toggle(value, force = !this.contains(value)) {
    if (force) this.add(value);
    else this.remove(value);
    return force;
  }
}

class FakeElement {
  constructor(ownerDocument, tagName) {
    this.ownerDocument = ownerDocument;
    this.tagName = String(tagName).toUpperCase();
    this.children = [];
    this.parentNode = null;
    this.dataset = {};
    this.classList = new FakeClassList();
    this.listeners = {};
    this.style = { setProperty: (name, value) => { this.style[name] = value; } };
    this.textContent = '';
    this.scrollLeft = 0;
    this.scrollTop = 0;
    this.clientWidth = 480;
    this.clientHeight = 320;
  }
  set className(value) { this._className = value; this.classList.add(...String(value).split(/\s+/).filter(Boolean)); }
  get className() { return this._className || ''; }
  append(...children) {
    children.forEach(child => { this.children.push(child); child.parentNode = this; });
  }
  appendChild(child) { this.append(child); return child; }
  insertBefore(child, before) {
    const index = this.children.indexOf(before);
    if (index < 0) return this.append(child);
    this.children.splice(index, 0, child);
    child.parentNode = this;
  }
  replaceChildren(...children) { this.children = []; this.append(...children); }
  remove() {
    if (!this.parentNode) return;
    this.parentNode.children = this.parentNode.children.filter(child => child !== this);
    this.parentNode = null;
  }
  addEventListener(type, listener) { this.listeners[type] = listener; }
  dispatchEvent(event = { type: 'click' }) {
    event.target ||= this;
    this.listeners[event.type]?.(event);
  }
  setAttribute(name, value) { this[name] = String(value); }
  scrollIntoView(options) { this.scrolledIntoView = options; }
  querySelectorAll(selector) {
    const result = [];
    const matches = node => {
      if (selector === '.pt-flow-node.is-selected') {
        return node.classList.contains('pt-flow-node') && node.classList.contains('is-selected');
      }
      if (selector === '.pt-flow-node.is-current-entry') {
        return node.classList.contains('pt-flow-node') && node.classList.contains('is-current-entry');
      }
      if (selector === '.pt-flow-node') return node.classList.contains('pt-flow-node');
      if (selector === '.pt-flow-options') return node.classList.contains('pt-flow-options');
      if (selector === '.pt-flow-lane') return node.classList.contains('pt-flow-lane');
      if (selector === '.pt-flow-decision') return node.classList.contains('pt-flow-decision');
      if (selector === '.pt-flow-junction') return node.classList.contains('pt-flow-junction');
      if (selector === '.pt-flow-rail') return node.classList.contains('pt-flow-rail');
      if (selector === '.pt-flow-option-label') return node.classList.contains('pt-flow-option-label');
      if (selector === '.pt-flow-decision-title') return node.classList.contains('pt-flow-decision-title');
      if (selector === '.flow-graph-svg') return node.classList.contains('flow-graph-svg');
      if (selector === '.pt-flow-graph') return node.classList.contains('pt-flow-graph');
      if (selector === '.flow-language-tree') return node.classList.contains('flow-language-tree');
      if (selector === '.pt-flow-template-hint') return node.classList.contains('pt-flow-template-hint');
      if (selector === '.pt-flow-recenter') return node.classList.contains('pt-flow-recenter');
      if (selector === '.pt-flow-zoom') return node.classList.contains('pt-flow-zoom');
      if (selector === '.edgePath') return node.classList.contains('edgePath');
      if (selector === '.junction') return node.classList.contains('junction');
      return false;
    };
    const visit = node => {
      node.children.forEach(child => { if (matches(child)) result.push(child); visit(child); });
    };
    visit(this);
    return result;
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
}

class FakeDocument {
  constructor() {
    this.elements = new Map();
    this.head = new FakeElement(this, 'head');
    this.body = new FakeElement(this, 'body');
  }
  createElement(tagName) { return new FakeElement(this, tagName); }
  createTextNode(value) {
    const node = new FakeElement(this, '#text');
    node.textContent = value;
    return node;
  }
  getElementById(id) { return this.elements.get(id) || null; }
}

test('prepared AST renders literal syntax and approved inline tags, and clicks the exact row', () => {
  const document = new FakeDocument();
  const container = document.createElement('div');
  const row = { key: 'one', original: 'A|{B} <b>bold</b><br><i>italic</i><t><script>literal</script>' };
  const other = { ...row, key: 'two' };
  const leaf = item => ({ type: 'text', value: item.original, row: item });
  const ast = { type: 'sequence', children: [leaf(row), leaf(other), { type: 'text', value: 'check()', silent: true }] };
  const sentence = { row, rows: [row, other], sentenceAST: { english: ast, chinese: ast } };
  const selected = [];
  const controller = flow.render(container, sentence, { mode: 'english', onSelect(_path, hit) {
    selected.push(sentences.rowsForFlowEntry(sentence, hit)[0]);
  } });
  const nodes = container.querySelectorAll('.pt-flow-node');
  assert.equal(nodes.length, 2);
  assert.equal(controller.model.languageLeaves.english[0].value, row.original);
  assert.equal(controller.model.languageLeaves.english[0].type, 'text');
  const label = nodes[0].children[1];
  assert.equal(label.children[0].children.find(run => run['font-weight'] === 'bold')?.textContent, 'bold');
  assert.equal(label.children[1].children.find(run => run['font-style'] === 'italic')?.textContent, 'italic');
  assert.match(label.children[1].children.at(-1).textContent, /<script>literal<\/script>/);
  nodes[1].dispatchEvent({ type: 'click', stopPropagation() {} });
  assert.deepEqual(selected, [other]);
});

for (const docked of [true, false]) {
  test(`flow controls work in the ${docked ? 'external hosts' : 'graph overlay'}`, t => {
    t.mock.timers.enable({ apis: ['setTimeout'] });
    const document = new Document();
    const graph = document.createElement('div');
    const languageHost = document.createElement('div');
    const navigationHost = document.createElement('div');
    document.body.append(languageHost, navigationHost, graph);
    const options = docked ? { languageControlsHost: languageHost, navigationControlsHost: navigationHost } : {};
    const controller = flow.render(graph, { mode: 'chinese', source: 'Start.', translation: '开始。', ...options });
    t.after(() => controller.destroy());
    const language = () => (docked ? languageHost : graph.querySelector('.pt-flow-overlay')).querySelector('.pt-flow-controls');
    const navigation = () => (docked ? navigationHost : graph.querySelector('.pt-flow-overlay')).querySelector('.pt-flow-zoom');
    const click = node => node.dispatchEvent({ type: 'click' });

    assert.equal(language().classList.contains('is-docked'), docked);
    assert.equal(navigation().classList.contains('is-docked'), docked);
    assert.equal(graph.querySelectorAll('.pt-flow-overlay .pt-flow-control').length, docked ? 0 : 6);

    const toggle = () => language().querySelector('[data-action="toggle-bilingual"]');
    assert.equal(language().getAttribute('aria-label'), '流程图语言');
    assert.equal(toggle().getAttribute('aria-label'), '双语对照');
    assert.equal(toggle().getAttribute('aria-pressed'), 'false');
    click(toggle());
    assert.equal(controller.mode, 'bilingual');
    assert.equal(toggle().getAttribute('aria-pressed'), 'true');
    assert.equal(graph.querySelectorAll('.flow-language-tree').length, 2);

    const zoom = navigation();
    const action = name => zoom.querySelector(`[data-action="${name}"]`);
    const selector = zoom.querySelector('.pt-flow-zoom-selector');
    const slider = zoom.querySelector('[data-flow-zoom]');
    const value = action('reset-zoom');
    assert.equal(zoom.getAttribute('role'), 'group');
    assert.equal(zoom.getAttribute('aria-label'), '流程图视图');
    assert.equal(slider.type, 'range');
    assert.ok(slider.getAttribute('aria-label'));
    assert.equal(value.getAttribute('aria-expanded'), 'false');
    assert.equal(slider.tabIndex, -1);
    selector.dispatchEvent({ type: 'focusin' });
    assert.equal(value.getAttribute('aria-expanded'), 'true');
    assert.equal(slider.tabIndex, 0);
    slider.dispatchEvent({ type: 'pointerdown', pointerId: 7 });
    selector.dispatchEvent({ type: 'focusout', relatedTarget: null });
    slider.value = '137';
    slider.dispatchEvent({ type: 'input' });
    t.mock.timers.tick(1000);
    assert.equal(slider.hasPointerCapture(7), true);
    assert.equal(value.getAttribute('aria-expanded'), 'true');
    assert.equal(value.textContent, '137%');
    assert.equal(graph.querySelector('.pt-flow-viewport').dataset.zoom, '137');
    slider.dispatchEvent({ type: 'pointerup', pointerId: 7 });
    assert.equal(slider.hasPointerCapture(7), false);
    t.mock.timers.tick(1000);
    assert.equal(value.getAttribute('aria-expanded'), 'false');
    assert.equal(slider.tabIndex, -1);

    click(value);
    assert.equal(value.textContent, '100%');
    click(action('zoom-out'));
    assert.equal(value.textContent, '95%');
    click(action('zoom-in'));
    assert.equal(value.textContent, '100%');
    click(action('zoom-in'));
    const viewport = graph.querySelector('.pt-flow-viewport');
    const svg = graph.querySelector('.flow-graph-svg');
    const rect = svg.getBoundingClientRect();
    svg.getBoundingClientRect = () => ({ ...rect, left: rect.left - viewport.scrollLeft, top: rect.top - viewport.scrollTop });
    viewport.scrollLeft = 10000;
    delete viewport.dataset.centerTarget;
    assert.equal(action('recenter').getAttribute('aria-label'), '回到当前语言树中心');
    click(action('recenter'));
    assert.equal(viewport.dataset.centerTarget, 'bilingual');
    assert.ok(viewport.scrollLeft < 10000);
    assert.equal(value.textContent, '100%');
    click(toggle());
    assert.equal(controller.mode, 'chinese');
    assert.equal(toggle().getAttribute('aria-pressed'), 'false');
  });
}

test('rendered CSS docks external controls and keeps overlay controls floating', t => {
  const document = new Document();
  const graph = document.createElement('div');
  const controller = flow.render(graph, { mode: 'chinese', source: 'Start.' });
  t.after(() => controller.destroy());
  const css = document.getElementById('sorcery-paratranz-flow-style').textContent;
  const docked = css.match(/\.pt-flow-controls\.is-docked,\.pt-flow-zoom\.is-docked\{([^}]+)\}/)?.[1];
  assert.ok(docked);
  for (const declaration of ['position:static', 'inset:auto', 'transform:none', 'box-shadow:none', 'max-width:100%',
    'flex-shrink:0', 'backdrop-filter:none', 'var(--pt-line,', 'var(--pt-panel,', 'var(--pt-ink,']) {
    assert.ok(docked.includes(declaration), declaration);
  }
  assert.match(css, /\.pt-flow-zoom\.is-docked \.pt-flow-zoom-drawer\{top:calc\(100% - 4px\);bottom:auto;left:50%;z-index:20;padding:8px 2px 0;transform:translate\(-50%,-4px\)\}/);
  assert.match(css, /\.pt-flow-zoom\.is-docked \.pt-flow-zoom-selector\.is-open \.pt-flow-zoom-drawer\{transform:translate\(-50%,0\)\}/);
  assert.match(css, /\.pt-flow-controls\{position:absolute;top:4px;right:4px/);
  assert.match(css, /\.pt-flow-zoom\{position:absolute;left:50%;bottom:4px/);
  assert.match(css, /\.pt-flow-zoom-drawer\{position:absolute;bottom:calc\(100% - 6px\)/);
});

test('flow model is vertical and keeps path, type, raw and fork direction', () => {
  const model = flow.buildFlowModel('Before {one|two} after ⟦Token:01⟧');
  assert.equal(model.orientation, 'vertical');
  assert.equal(model.forkDirection, 'horizontal');
  assert.ok(model.edges.some(edge => edge.direction === 'fork'));
  const token = model.nodes.find(node => node.type === 'token');
  assert.equal(token.path, 'root/token:3');
  assert.equal(token.raw, '⟦Token:01⟧');
  assert.equal(token.color.css, flow.tokenColor('Token:01').css);
});

test('token colors are stable for the same token name', () => {
  assert.deepEqual(flow.tokenColor('Hurry:01'), flow.tokenColor('Hurry:01'));
  assert.notEqual(flow.tokenColor('Hurry:01').hue, flow.tokenColor('Walk:01').hue);
});

test('flow model rejects duplicate full slot bindings with a diagnostic', () => {
  const model = flow.buildModel({
    sourceTemplate: 'A ⟦Shared:01⟧ Z',
    targetTemplate: '甲⟦Shared:01⟧乙',
    slotBindings: [
      { token: '⟦Shared:01⟧', sourceIndex: 0, sourceExpression: 'left' },
      { token: '⟦Shared:01⟧', sourceIndex: 1, sourceExpression: 'right' },
    ],
  });
  assert.equal(model.ok, false);
  assert.equal(model.valid, false);
  assert.equal(model.diagnostics[0].code, 'duplicate-slot-binding');
  assert.deepEqual(model.diagnostics[0].tokens, ['⟦Shared:01⟧']);
});

test('flow model rejects duplicate full template token occurrences', () => {
  const model = flow.buildModel({
    sourceTemplate: 'A ⟦Shared:01⟧ B ⟦Shared:01⟧',
    targetTemplate: '甲⟦Shared:01⟧乙⟦Shared:01⟧',
    slotBindings: [{ token: '⟦Shared:01⟧', sourceIndex: 0, sourceExpression: 'same' }],
  });
  assert.equal(model.ok, false);
  assert.equal(model.diagnostics[0].code, 'duplicate-template-token');
});

test('flow model keeps Shared:03 unmatched when only Shared:01 is bound', () => {
  const model = flow.buildModel({
    sourceTemplate: 'A ⟦Shared:03⟧ Z',
    targetTemplate: '甲⟦Shared:03⟧乙',
    slotBindings: [{ token: '⟦Shared:01⟧', sourceIndex: 0, sourceExpression: 'wrong occurrence' }],
  });
  assert.equal(model.ok, true);
  assert.equal(flow.serialize(model.english), 'A ⟦Shared:03⟧ Z');
  assert.equal(flow.serialize(model.chinese), '甲⟦Shared:03⟧乙');
});

test('exact current-row overlay refreshes punctuation, and, empty, and duplicate leaves', () => {
  const route = 'Sorcery2/Sorcery2.csv.json';
  const rows = [
    { key: 'body.__template__', original: '⟦Ogre:01⟧ ⟦And:02⟧ ⟦First:03⟧ ⟦Second:04⟧', translation: '模板', file: route },
    { key: 'ogre', original: 'the Ogre', translation: '食人魔', file: route },
    { key: 'and', original: 'and', translation: '并且', file: route },
    { key: 'first.same', original: 'same', translation: '第一处', file: route },
    { key: 'second.same', original: 'same', translation: '第二处', file: route },
  ];
  const sentence = {
    kind: 'template',
    row: rows[0],
    rows,
    sourceTemplate: rows[0].original,
    targetTemplate: '⟦Ogre:01⟧ ⟦And:02⟧ ⟦First:03⟧ ⟦Second:04⟧',
    context: { sourceExpression: rows[0].original, slots: [
      { token: '⟦Ogre:01⟧', expression: '{the Ogre|another Ogre}' },
      { token: '⟦And:02⟧', expression: '{and|but}' },
      { token: '⟦First:03⟧', expression: '{same|first}' },
      { token: '⟦Second:04⟧', expression: '{same|second}' },
    ] },
    slotBindings: [
      { token: '⟦Ogre:01⟧', sourceIndex: 0, sourceExpression: '{the Ogre|another Ogre}', targetExpression: '{食人魔|另一个食人魔}', rows: [rows[1]] },
      { token: '⟦And:02⟧', sourceIndex: 1, sourceExpression: '{and|but}', targetExpression: '{并且|但是}', rows: [rows[2]] },
      { token: '⟦First:03⟧', sourceIndex: 2, sourceExpression: '{same|first}', targetExpression: '{第一处|第一}', rows: [rows[3]] },
      { token: '⟦Second:04⟧', sourceIndex: 3, sourceExpression: '{same|second}', targetExpression: '{第二处|第二}', rows: [rows[4]] },
    ],
  };
  const ogreOverlay = { key: 'ogre', original: 'the Ogre', translation: ',', physicalRoute: `${route.replace(/\.json$/i, '')}.__ptpart-001-of-002.json` };
  const andOverlay = { key: 'and', original: 'and', translation: '一边', logicalRoute: route };
  const emptyOverlay = { key: 'second.same', original: 'same', translation: '', logicalRoute: route };
  const model = flow.buildModel({ ...sentence, currentRowOverlay: ogreOverlay });
  assert.ok(model.languageLeaves.chinese.some(leaf => leaf.value === ',' && leaf.templateToken === 'Ogre:01'));
  assert.equal(model.languageLeaves.chinese.some(leaf => leaf.value === '食人魔' && leaf.templateToken === 'Ogre:01'), false);

  const andModel = flow.buildModel({ ...sentence, currentRowOverlay: andOverlay });
  assert.ok(andModel.languageLeaves.chinese.some(leaf => leaf.value === '一边' && leaf.templateToken === 'And:02'));
  assert.equal(andModel.languageLeaves.chinese.some(leaf => leaf.value === '并且' && leaf.templateToken === 'And:02'), false);

  const emptyModel = flow.buildModel({ ...sentence, currentRowOverlay: emptyOverlay });
  assert.ok(emptyModel.languageLeaves.chinese.some(leaf => leaf.value === 'same' && leaf.templateToken === 'Second:04'));
  const target = sentences.flowTargetForRow(sentence, emptyOverlay, emptyModel, rows, 'chinese');
  assert.ok(target.paths.some(path => {
    const [language, rawPath] = path.split(/:(.*)/s);
    return language === 'chinese' && emptyModel.languageLeaves.chinese.find(leaf => leaf.path === rawPath)?.templateToken === 'Second:04';
  }));
});

test('overlay binds a reordered target alternative by exact leaf identity, never source AST path', () => {
  const route = 'Sorcery2/Sorcery2.csv.json';
  const body = {
    key: 'reordered.__body_template__', original: 'Pick ⟦Choice:01⟧.',
    translation: '选择⟦Choice:01⟧。', file: route,
    context: 'Source expression: Pick ⟦Choice:01⟧.\nSlots:\n⟦Choice:01⟧ = {same|other}',
  };
  const same = { key: 'choice.same', original: 'same', translation: '相同', file: route };
  const other = { key: 'choice.other', original: 'other', translation: '另一个', file: route };
  const sentence = {
    row: body, rows: [body, same, other], sourceTemplate: body.original,
    targetTemplate: body.translation, context: flowContext(body),
    slotBindings: [{
      token: '⟦Choice:01⟧', sourceIndex: 0, sourceExpression: '{same|other}',
      // The translator moved `other` before `same` in the target expression.
      targetExpression: '{另一个|相同}', rows: [same, other],
    }],
  };
  const overlay = { ...other, translation: '当前', logicalRoute: route };
  const model = flow.buildModel({ ...sentence, currentRowOverlay: overlay });
  const english = model.languageLeaves.english.filter(leaf => leaf.templateToken === 'Choice:01');
  const chinese = model.languageLeaves.chinese.filter(leaf => leaf.templateToken === 'Choice:01');
  assert.deepEqual(english.map(leaf => leaf.value), ['same', 'other']);
  assert.deepEqual(chinese.map(leaf => leaf.value), ['当前', '相同']);
  assert.notEqual(chinese.find(leaf => leaf.value === '当前').path, english.find(leaf => leaf.value === 'other').path,
    'the reordered target leaf intentionally has a different AST path');
  const pairs = model.leaves.filter(entry => entry.english?.templateToken === 'Choice:01');
  assert.equal(pairs.find(entry => entry.english.value === 'other').chinese.value, '当前',
    'synchronized leaves follow the exact row binding across different paths');
});

function flowContext(body) {
  return {
    sourceExpression: body.original,
    fullSentence: body.original,
    slots: [{ token: '⟦Choice:01⟧', expression: '{same|other}' }],
  };
}

test('overlay identity refuses duplicate keys without a shared occurrence locator', () => {
  const route = 'Sorcery2/Sorcery2.csv.json';
  const rows = [
    { key: 'the Ogre', original: 'the Ogre', file: route, rowIndex: 10, translation: '食人魔' },
    { key: 'the Ogre', original: 'the Ogre', file: route, rowIndex: 11, translation: '食人魔（另一处）' },
  ];
  const base = { key: 'the Ogre', original: 'the Ogre', file: route };
  const first = { ...base, rowIndex: 10, translation: '第一处' };
  const second = { ...base, rowIndex: 11, translation: '第二处' };
  assert.equal(sentences.sameRow(rows[0], rows[1]), false);
  assert.equal(sentences.sameRow(rows[0], first, rows), true);
  assert.equal(sentences.sameRow(rows[0], second, rows), false);
  assert.equal(sentences.sameRow(base, { ...base }, rows), false);
  assert.equal(sentences.sameRow(base, { ...base }), true);
  assert.equal(sentences.sameRow(base, { ...base, original: 'another Ogre' }), false);
});

test('shard and logical routes use the shared canonical route vocabulary', () => {
  const route = 'Sorcery2/Sorcery2.csv.json';
  const rows = [
    { key: 'and', original: 'and', file: route, translation: '并且' },
  ];
  const sentence = {
    kind: 'template', row: rows[0], rows,
    sourceTemplate: '⟦And:01⟧', targetTemplate: '⟦And:01⟧',
    context: { sourceExpression: '⟦And:01⟧', slots: [{ token: '⟦And:01⟧', expression: '{and|but}' }] },
    slotBindings: [{ token: '⟦And:01⟧', sourceIndex: 0, sourceExpression: '{and|but}', targetExpression: '{并且|但是}', rows: [rows[0]] }],
  };
  const overlay = {
    key: 'and', original: 'and', translation: '一边',
    physicalRoute: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json',
  };
  const model = flow.buildModel({ ...sentence, currentRowOverlay: overlay });
  assert.ok(model.languageLeaves.chinese.some(leaf => leaf.value === '一边' && leaf.templateToken === 'And:01'));
  assert.equal(model.languageLeaves.chinese.some(leaf => leaf.value === '并且' && leaf.templateToken === 'And:01'), false);
});

test('selection state serializes and resolves one choice combination', () => {
  const source = 'Start {one|two} then {{left|right}}.';
  const ast = flow.parse(source);
  const state = flow.createSelectionState();
  flow.selectOption(state, 'root/choice:1', 0);
  flow.selectOption(state, 'root/branch:3', 1);
  const serialized = flow.serializeSelection(state);
  assert.deepEqual(flow.deserializeSelection(serialized), state);
  assert.equal(flow.resolveSelection(ast, state), 'Start one then right.');
});

test('nested choices at a double-brace boundary parse as choices, not branches', () => {
  const fixtures = [
    'you {{rush|dive|charge} forward with|{swing|sweep|levy}} a {deep, heavy|masterful} {slash|swipe|blow}.',
    '[The monster] {{gnashes|snaps} {at the air|towards you}|{snarls|swipes} viciously}.',
    '{{Cleverly|Smartly|Quickly|With great skill,} you {read his intent|guess his move|read his footwork} and {attack efficiently|sting him}|{Relentlessly|Doggedly}, you {cut and thrust|maintain the pace}}.',
  ];

  for (const source of fixtures) {
    const ast = flow.parse(source);
    assert.equal(ast.type, 'sequence');
    assert.equal(flow.serialize(ast), source);
    const firstChoice = ast.children.find(node => node.type === 'choice' || node.type === 'branch');
    assert.equal(firstChoice?.type, 'choice');
  }
});

test('legacy adjacent double braces remain a branch when no outer choice text follows', () => {
  const ast = flow.parse('Start {{left|right}} end');
  const branch = ast.children.find(node => node.type === 'branch');
  assert.ok(branch);
  assert.equal(flow.serialize(ast), 'Start {{left|right}} end');
});

test('empty choice branches remain selectable', () => {
  const source = 'A {x||z} B';
  const state = flow.createSelectionState({ 'root/choice:1': 1 });
  assert.equal(flow.resolveSelection(source, state), 'A  B');
});

test('renders one bilingual SVG topology without navigating when a leaf is clicked', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  let selected = null;
  const controller = flow.render(container, { mode: 'bilingual',
    source: 'Before {one|two} then ⟦Token:01⟧.',
    translation: '之前 {一|二} 然后 ⟦Token:01⟧。',
  }, {
    theme: 'dark',
    onSelect: (path, entry) => { selected = { path, entry }; },
  });

  assert.equal(controller.model.mode, 'bilingual');
  const graph = container.children[0];
  assert.equal(graph.dataset.theme, 'dark');
  assert.equal(graph.classList.contains('pt-flow-graph'), true);
  assert.equal(graph.children.length, 2, 'scrolling viewport and fixed control overlay are separate siblings');
  assert.equal(graph.children[0].classList.contains('pt-flow-viewport'), true);
  assert.equal(graph.children[1].classList.contains('pt-flow-overlay'), true);
  assert.equal(graph.querySelectorAll('.flow-graph-svg').length, 1);
  assert.equal(graph.querySelectorAll('.pt-flow-options').length, 0);
  assert.equal(graph.querySelectorAll('.pt-flow-lane').length, 0);
  assert.equal(graph.querySelectorAll('.pt-flow-rail').length, 0, 'no duplicate rail DOM remains');
  assert.equal(graph.querySelectorAll('.junction').length, 4, 'both complete language trees keep explicit fork and merge junctions');
  assert.ok(graph.querySelectorAll('.edgePath').length >= 5, 'SVG owns all sequence and branch paths');
  assert.equal(graph.querySelectorAll('.pt-flow-option-label').length, 0, 'branches have no artificial option labels');
  assert.equal(graph.querySelectorAll('.pt-flow-decision-title').length, 0, 'decisions have no artificial title');
  const token = graph.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowToken === 'Token:01' && node.dataset.flowLanguage === 'english');
  assert.ok(token);
  token.dispatchEvent({ type: 'click', stopPropagation() {} });
  assert.equal(selected, null, 'flow node clicks must not navigate or change the current row');
});

test('template hint stays in the visible page body without selection navigation', () => {
  const visibleDocument = new FakeDocument();
  const sandboxDocument = new FakeDocument();
  const container = new FakeElement(visibleDocument, 'div');
  const previousDocument = globalThis.document;
  globalThis.document = sandboxDocument;
  let controller;
  try {
    controller = flow.render(container, { mode: 'bilingual',
      templateTranslation: '之前 ⟦Template:01⟧。',
      translation: '之前 ⟦Template:01⟧。',
      context: {
        sourceExpression: 'Before ⟦Template:01⟧.',
        slots: [{ token: '⟦Template:01⟧', expression: 'template value' }],
      },
    }, {
      onSelect: () => { throw new Error('flow node click must not invoke onSelect'); },
    });
    const token = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowTemplate === 'Template:01');
    assert.ok(token);
    token.dispatchEvent({ type: 'click', clientX: 120, clientY: 90, stopPropagation() {} });

    const hints = visibleDocument.body.querySelectorAll('.pt-flow-template-hint');
    assert.equal(hints.length, 1);
    assert.equal(hints[0].textContent, 'Template:01');
    assert.equal(hints[0].style.position, 'fixed');
    assert.equal(hints[0].style.opacity, '1');
    assert.equal(hints[0].style.pointerEvents, 'none');
    assert.equal(sandboxDocument.body.querySelectorAll('.pt-flow-template-hint').length, 0);
  } finally {
    globalThis.document = previousDocument;
    controller?.destroy();
  }
});

test('text measurement keeps short nodes compact and wraps long normal and branch nodes at their configured maxima', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  flow.render(container, { mode: 'bilingual',
    source: 'Hi then {tiny|This branch leaf is deliberately long enough to require several wrapped lines} then This ordinary node is deliberately long enough to require several wrapped lines.',
    translation: '嗨，然后{短|这个分支叶节点特意写得很长，因此必须换成多行显示}，然后这个普通节点也特意写得很长，因此必须换成多行显示。',
  }, {
    nodeMaxWidth: 180,
    branchLeafMaxWidth: 140,
  });

  const nodes = container.querySelectorAll('.pt-flow-node');
  const english = nodes.filter(node => node.dataset.flowLanguage === 'english');
  const chinese = nodes.filter(node => node.dataset.flowLanguage === 'chinese');
  const shortNode = english.find(node => node.children[1]?.children?.[0]?.textContent === 'Hi then ');
  const shortChineseNode = chinese.find(node => node.dataset.flowRaw === '嗨，然后');
  const branchLong = english.find(node => node.dataset.flowRaw.includes('branch leaf'));
  const normalLong = english.find(node => node.dataset.flowRaw.includes('ordinary node'));
  assert.ok(Number(shortNode.children[0].width) < 100, 'short text must not inherit a wide minimum box');
  assert.ok(Number(shortChineseNode.children[0].width) < 100, 'the Chinese tree uses the same compact measurement rule');
  assert.equal(Number(branchLong.children[0].width), 140, 'branch leaf uses its configured maximum width');
  assert.equal(Number(normalLong.children[0].width), 180, 'ordinary node uses its configured maximum width');
  assert.ok(branchLong.children[1].children.length > 1, 'long branch text wraps');
  assert.ok(normalLong.children[1].children.length > 1, 'long ordinary text wraps');
  assert.ok(nodes.every(node => node.children[1].fontSize === undefined), 'neither language tree gets per-node font scaling');
  assert.match(document.head.children[0].textContent, /\.flow-graph-svg \.nodeLabel\{[^}]*font:var\(--pt-flow-font,13px\) /,
    'all SVG labels share one configurable base font size');
});

test('nested choices and an empty option produce stable topology without placeholder points', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  flow.render(container, { mode: 'bilingual', source: 'A {x|{y|z}|} B', translation: '甲 {叉|{乙|丙}|} 终' });
  const graph = container.children[0];
  assert.equal(graph.querySelectorAll('.flow-graph-svg').length, 1);
  assert.equal(graph.querySelectorAll('.junction').length, 8, 'both independent trees only contain nested fork/merge pairs');
  assert.equal(graph.querySelectorAll('.pt-flow-node').length, 10, 'empty branches create no fake nodes in either tree');
  assert.equal(graph.querySelectorAll('.pt-flow-rail').length, 0);
  assert.ok(graph.querySelectorAll('.edgePath').length >= 10);
});

test('all TB edges use smooth cubic curves and preserve an empty fork-to-merge branch', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  flow.render(container, { mode: 'bilingual', source: 'A {x|} B', translation: '甲 {乙|} 丙' });
  const paths = container.children[0].querySelectorAll('.edgePath');
  assert.equal(paths.length, 10, 'each language tree keeps sequence, filled branch, and empty branch edges');
  assert.ok(paths.every((path) => /^M\s[-\d.]+\s[-\d.]+(?:\sC\s[-\d.]+\s[-\d.]+,\s[-\d.]+\s[-\d.]+,\s[-\d.]+\s[-\d.]+)+$/.test(path.d)),
    'every edge is one or more cubic Bezier segments');
  assert.ok(paths.every((path) => !/\sL\s/.test(path.d)), 'orthogonal line segments must not remain');
  const css = document.head.children[0].textContent;
  assert.match(css, /\.flow-graph-svg \.edgePath\{[^}]*stroke-linecap:round[^}]*shape-rendering:geometricPrecision/);
  assert.doesNotMatch(css, /\.flow-graph-svg \.edgePath\{[^}]*vector-effect/, 'curves and arrow markers must scale with the graph viewport');
});

test('left-button drag pans the single SVG scene without selecting the pressed leaf', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  let selected = null;
  flow.render(container, { mode: 'bilingual', source: 'A {x|y} B', translation: '甲 {乙|丙} 丁' }, {
    onSelect: (path) => { selected = path; },
  });
  const graph = container.children[0];
  const viewport = graph.children[0];
  const leaf = graph.querySelectorAll('.pt-flow-node')[0];
  viewport.scrollLeft = 80;
  viewport.scrollTop = 60;
  viewport.dispatchEvent({ type: 'pointerdown', button: 0, pointerId: 7, clientX: 100, clientY: 100, target: leaf });
  viewport.dispatchEvent({ type: 'pointermove', pointerId: 7, clientX: 70, clientY: 55, preventDefault() {} });
  viewport.dispatchEvent({ type: 'pointerup', pointerId: 7, clientX: 70, clientY: 55 });
  assert.equal(viewport.scrollLeft, 110);
  assert.equal(viewport.scrollTop, 105);
  leaf.dispatchEvent({ type: 'click', stopPropagation() {} });
  assert.equal(selected, null, 'the click produced by a drag is consumed');
});

test('template slots collapse into colored leaves and never render placeholder nodes', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  flow.render(container, { mode: 'bilingual',
    source: 'Before {quietly|} after {turns left|waits}.',
    templateTranslation: '先⟦Action:02⟧，再⟦Optional:01⟧。',
    translation: '先⟦Action:02⟧，再⟦Optional:01⟧。',
    context: {
      sourceExpression: 'Before ⟦Optional:01⟧ after ⟦Action:02⟧.',
      slots: [
        { token: '⟦Optional:01⟧', expression: '{quietly|}' },
        { token: '⟦Action:02⟧', expression: '{turns left|waits}' },
      ],
    },
    rows: [
      { original: 'quietly', translation: '悄悄地' },
      { original: 'turns left', translation: '向左转' },
      { original: 'waits', translation: '等待' },
    ],
  });
  const graph = container.children[0];
  const tokens = graph.querySelectorAll('.pt-flow-node').filter((node) => node.dataset.flowToken);
  assert.deepEqual(tokens, [], 'slot/template placeholders must not become visible graph nodes');
  const templateLeaves = graph.querySelectorAll('.pt-flow-node').filter((node) => node.dataset.flowTemplate);
  assert.ok(templateLeaves.length >= 6, 'the slot expressions remain visible as leaves');
  const optionalLeaves = templateLeaves.filter((node) => node.dataset.flowTemplate === 'Optional:01');
  const actionLeaves = templateLeaves.filter((node) => node.dataset.flowTemplate === 'Action:02');
  assert.ok(optionalLeaves.length >= 2);
  assert.ok(actionLeaves.length >= 4);
  assert.ok(optionalLeaves.every((node) => node.dataset.flowTemplateColor === '#d97757'));
  assert.ok(actionLeaves.every((node) => node.dataset.flowTemplateColor === '#6a9bcc'));
  assert.notEqual(optionalLeaves[0].dataset.flowTemplateColor, actionLeaves[0].dataset.flowTemplateColor,
    'different slots use different colors from the leaf palette');
  const anchors = graph.querySelectorAll('.junction');
  assert.ok(anchors.every(anchor => Number(anchor.r) === 2.5), 'junctions remain small supporting marks');
  optionalLeaves[0].dispatchEvent({ type: 'pointerenter', clientX: 100, clientY: 100 });
  assert.ok(anchors.some(anchor => anchor.classList.contains('is-emphasized')), 'hover reveals connected anchors');
  assert.ok(anchors.some(anchor => !anchor.classList.contains('is-emphasized')), 'unrelated anchors remain quiet');
  optionalLeaves[0].dispatchEvent({ type: 'pointerleave' });
  assert.ok(anchors.every(anchor => !anchor.classList.contains('is-emphasized')));
  const fixedNodes = graph.querySelectorAll('.pt-flow-node').filter((node) => (
    /^(Before | after |先|，再|\.|。)$/.test(node.dataset.flowRaw)
  ));
  assert.ok(fixedNodes.length >= 6);
  assert.ok(fixedNodes.every((node) => !node.dataset.flowTemplate && !node.style['--pt-flow-template-color']),
    'fixed sentence text remains visually neutral');
  optionalLeaves[0].dispatchEvent({ type: 'click', stopPropagation() {} });
  const hint = document.body.querySelector('.pt-flow-template-hint');
  assert.ok(hint, 'clicking a leaf shows a compact floating template-name hint');
  assert.equal(hint.textContent, 'Optional:01');
  assert.equal(graph.querySelectorAll('.junction').length, 8, 'both complete language trees retain both slot choice topologies');
  assert.equal(graph.querySelectorAll('.pt-flow-rail').length, 0);
  const svg = graph.querySelector('.flow-graph-svg');
  assert.ok(Number(svg.width) >= 700, 'the SVG canvas keeps generous drag space around a compact graph');
  assert.equal(graph.querySelector('.pt-flow-recenter').parentNode, graph.querySelector('.pt-flow-zoom'),
    'recenter shares the toolbar rather than overlapping the slider drawer');
});

test('slot bindings keep identical source leaves distinct by slot and exact row identity', () => {
  const first = { key: 'same.first', fileId: 7, rowIndex: 1, original: 'same', translation: '第一' };
  const second = { key: 'same.second', fileId: 7, rowIndex: 2, original: 'same', translation: '第二' };
  const model = flow.buildModel({
    row: { original: 'wrong duplicate' },
    targetTemplate: '⟦One:01⟧然后⟦Two:02⟧',
    context: {
      sourceExpression: '⟦One:01⟧ then ⟦Two:02⟧',
      slots: [
        { token: '⟦One:01⟧', expression: 'same' },
        { token: '⟦Two:02⟧', expression: 'same' },
      ],
    },
    slotBindings: [
      { token: '⟦One:01⟧', sourceIndex: 0, sourceExpression: 'same', targetExpression: '第一', rows: [first] },
      { token: '⟦Two:02⟧', sourceIndex: 1, sourceExpression: 'same', targetExpression: '第二', rows: [second] },
    ],
    rows: [first, second],
  });

  const englishSame = model.languageLeaves.english.filter(leaf => leaf.value === 'same');
  assert.deepEqual(englishSame.map(leaf => leaf.templateToken), ['One:01', 'Two:02']);
  const chineseLeaves = model.languageLeaves.chinese.filter(leaf => leaf.templateToken);
  assert.deepEqual(chineseLeaves.map(leaf => leaf.value), ['第一', '第二']);
  assert.equal(englishSame[0].templateRows[0], first);
  assert.equal(englishSame[1].templateRows[0], second);
  assert.equal(chineseLeaves[0].templateRows[0], first);
  assert.equal(chineseLeaves[1].templateRows[0], second);
  assert.deepEqual(englishSame.map(leaf => leaf.templateColor), ['#d97757', '#6a9bcc']);
});

test('unbound slots never borrow translations by equal original text', () => {
  const model = flow.buildModel({
    targetTemplate: '选择⟦Choice:01⟧。',
    context: {
      sourceExpression: 'Pick ⟦Choice:01⟧.',
      slots: [{ token: '⟦Choice:01⟧', expression: '{same|other}' }],
    },
    rows: [
      { key: 'unrelated.same', original: 'same', translation: '错误借译' },
      { key: 'unrelated.other', original: 'other', translation: '另一错误借译' },
    ],
  });

  assert.deepEqual(
    model.languageLeaves.chinese.filter(leaf => leaf.templateToken === 'Choice:01').map(leaf => leaf.value),
    ['same', 'other'],
  );
  assert.ok(model.languageLeaves.chinese.every(leaf => !leaf.value.includes('错误借译')));
});

test('translated slot reordering preserves source-slot color identity across both trees', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const controller = flow.render(container, { mode: 'bilingual',
    sourceTemplate: 'A ⟦First:01⟧ B ⟦Second:02⟧ C ⟦Third:03⟧.',
    targetTemplate: '丙⟦Third:03⟧，甲⟦First:01⟧，乙⟦Second:02⟧。',
    context: {
      sourceExpression: 'A ⟦First:01⟧ B ⟦Second:02⟧ C ⟦Third:03⟧.',
      slots: [
        { token: '⟦First:01⟧', expression: '{first one|first two}' },
        { token: '⟦Second:02⟧', expression: '{second one|second two}' },
        { token: '⟦Third:03⟧', expression: '{third one|third two}' },
      ],
    },
    rows: [
      { original: 'first one', translation: '甲一' }, { original: 'first two', translation: '甲二' },
      { original: 'second one', translation: '乙一' }, { original: 'second two', translation: '乙二' },
      { original: 'third one', translation: '丙一' }, { original: 'third two', translation: '丙二' },
    ],
  });

  const expected = new Map([
    ['First:01', '#d97757'], ['Second:02', '#6a9bcc'], ['Third:03', '#788c5d'],
  ]);
  const allLeaves = [...controller.model.languageLeaves.english, ...controller.model.languageLeaves.chinese]
    .filter(leaf => leaf.templateToken);
  for (const [templateToken, expectedColor] of expected) {
    const group = allLeaves.filter(leaf => leaf.templateToken === templateToken);
    assert.equal(group.length, 4, `${templateToken} has two leaves in each language tree`);
    assert.ok(group.every(leaf => leaf.templateColor === expectedColor),
      `${templateToken} keeps its source-slot palette color in every language leaf`);
    assert.equal(new Set(group.map(leaf => leaf.templateIndex)).size, 1,
      `${templateToken} keeps one source-slot index after translated reordering`);
  }

  const rendered = container.querySelectorAll('.pt-flow-node').filter(node => node.dataset.flowTemplate);
  for (const node of rendered) assert.equal(node.dataset.flowTemplateColor, expected.get(node.dataset.flowTemplate));

  const selected = rendered.find(node => node.dataset.flowLanguage === 'chinese' && node.dataset.flowTemplate === 'Third:03');
  selected.dispatchEvent({ type: 'click', clientX: 40, clientY: 50, stopPropagation() {} });
  assert.equal(selected.classList.contains('is-selected'), false,
    'clicking a template leaf does not change flow selection state');
  assert.equal(selected.style['--pt-flow-template-color'], '#788c5d');
  const css = document.head.children[0].textContent;
  assert.match(css, /\.node\.is-hovered:not\(\.is-current-entry\)/,
    'selection emphasis retains the slot group stroke instead of replacing it with the accent color');
});

test('template hint remains usable when leaf navigation is disabled', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const options = {
    source: 'Pick ⟦Choice:01⟧.',
    templateTranslation: '选择⟦Choice:01⟧。',
    context: {
      sourceExpression: 'Pick ⟦Choice:01⟧.',
      slots: [{ token: '⟦Choice:01⟧', expression: '{one|two}' }],
    },
  };
  const controller = flow.render(container, options, {
    onSelect: () => { throw new Error('flow node click must not invoke onSelect'); },
  });
  const leaf = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowTemplate === 'Choice:01');
  leaf.dispatchEvent({ type: 'click', clientX: 120, clientY: 90, stopPropagation() {} });
  const hint = document.body.querySelector('.pt-flow-template-hint');
  assert.ok(hint, 'the hint is portalled outside the graph without navigating');
  assert.equal(hint.textContent, 'Choice:01');
  assert.equal(hint.title, undefined, 'the compact portal does not add a second native tooltip');
  hint.dispatchEvent({ type: 'animationend' });
  assert.equal(document.body.querySelector('.pt-flow-template-hint'), null, 'animation completion removes the portal');

  const nextLeaf = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowTemplate === 'Choice:01');
  nextLeaf.dispatchEvent({ type: 'click', clientX: 120, clientY: 90, stopPropagation() {} });
  assert.ok(document.body.querySelector('.pt-flow-template-hint'));
  controller.destroy();
  assert.equal(document.body.querySelector('.pt-flow-template-hint'), null, 'destroy removes any live portal and timer');
});

test('hovering a template leaf for 250ms shows and tracks its portalled hint', () => {
  const scheduled = new Map();
  let nextTimer = 1;
  let now = 0;
  const previousSetTimeout = globalThis.setTimeout;
  const previousClearTimeout = globalThis.clearTimeout;
  globalThis.setTimeout = (callback, delay) => {
    const timer = nextTimer++;
    scheduled.set(timer, { callback, delay, dueAt: now + delay });
    return timer;
  };
  globalThis.clearTimeout = (timer) => scheduled.delete(timer);
  const advance = (milliseconds) => {
    const target = now + milliseconds;
    while (true) {
      const next = [...scheduled.entries()]
        .filter(([, timer]) => timer.dueAt <= target)
        .sort((left, right) => left[1].dueAt - right[1].dueAt)[0];
      if (!next) break;
      now = next[1].dueAt;
      scheduled.delete(next[0]);
      next[1].callback();
    }
    now = target;
  };
  try {
    const document = new FakeDocument();
    const container = new FakeElement(document, 'div');
    const controller = flow.render(container, { mode: 'bilingual',
      source: 'Pick ⟦Choice:01⟧.',
      templateTranslation: '选择⟦Choice:01⟧。',
      context: {
        sourceExpression: 'Pick ⟦Choice:01⟧.',
        slots: [{ token: '⟦Choice:01⟧', expression: '{one|two}' }],
      },
    });
    const leaf = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowTemplate === 'Choice:01');
    leaf.dispatchEvent({ type: 'pointerenter', clientX: 90, clientY: 80 });
    advance(249);
    assert.equal(document.body.querySelector('.pt-flow-template-hint'), null, '249ms does not reveal the hint');
    const hoverTimerEntry = [...scheduled.entries()].find(([, timer]) => timer.delay === 250);
    const hoverTimer = hoverTimerEntry?.[1];
    assert.ok(hoverTimer, 'pointerenter schedules the 250ms hover timer');
    leaf.dispatchEvent({ type: 'pointerleave' });
    assert.equal(scheduled.has(hoverTimerEntry[0]), false,
      'pointerleave before 250ms cancels the pending tooltip');
    assert.equal(document.body.querySelector('.pt-flow-template-hint'), null,
      'a cancelled short hover never shows a tooltip');

    leaf.dispatchEvent({ type: 'pointerenter', clientX: 90, clientY: 80 });
    advance(249);
    assert.equal(document.body.querySelector('.pt-flow-template-hint'), null, 'a fresh hover still waits through 249ms');
    advance(1);
    const hint = document.body.querySelector('.pt-flow-template-hint');
    assert.ok(hint, '250ms of hover reveals the concrete template name');
    assert.equal(hint.textContent, 'Choice:01');
    assert.equal(hint.title, undefined);
    const oldLeft = hint.style.left;
    leaf.dispatchEvent({ type: 'pointermove', clientX: 170, clientY: 95 });
    assert.notEqual(hint.style.left, oldLeft, 'pointer movement updates the portal anchor');
    leaf.dispatchEvent({ type: 'pointerleave' });
    assert.equal(document.body.querySelector('.pt-flow-template-hint'), null, 'pointerleave hides the hint');

    leaf.dispatchEvent({ type: 'pointerenter', clientX: 100, clientY: 80 });
    controller.render();
    assert.equal([...scheduled.values()].some(timer => timer.delay === 250), false,
      'a synchronous navigation rerender cancels the detached leaf hover');
    const nextLeaf = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowTemplate === 'Choice:01');
    nextLeaf.dispatchEvent({ type: 'pointerenter', clientX: 100, clientY: 80 });
    controller.destroy();
    assert.equal([...scheduled.values()].some(timer => timer.delay === 250), false,
      'destroy cancels a pending hover without leaking a timer');
  } finally {
    globalThis.setTimeout = previousSetTimeout;
    globalThis.clearTimeout = previousClearTimeout;
  }
});

test('current-row highlights do not move the viewport unless focus is explicitly requested', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const model = flow.buildModel({ source: 'first then second' });
  const secondPath = `english:${model.languageLeaves.english[0].path}`;
  flow.render(container, { mode: 'bilingual', source: 'first then second', activePaths: [secondPath] });
  let selected = container.querySelector('.pt-flow-node');
  assert.equal(selected.scrolledIntoView, undefined, 'ordinary row changes must not auto-center the graph');
  const controller = flow.render(container, { mode: 'bilingual', source: 'first then second' });
  controller.highlight([secondPath]);
  selected = container.querySelector('.pt-flow-node');
  assert.equal(selected.scrolledIntoView, undefined, 'default highlight preserves the current viewport');
  controller.highlight([secondPath], { focus: true });
  selected = container.querySelector('.pt-flow-node');
  assert.deepEqual(selected.scrolledIntoView, { block: 'center', inline: 'center' });
});

test('switching members inside one complete sentence preserves the SVG, viewport and zoom', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const controller = flow.render(container, { mode: 'bilingual', source: '{first|second}' });
  const viewport = container.children[0].children[0];
  const svg = container.querySelector('.flow-graph-svg');
  const [first, second] = controller.model.languageLeaves.english;
  controller.setZoom(125);
  viewport.scrollLeft = 73;
  viewport.scrollTop = 29;
  controller.highlightCurrent([`english:${first.path}`]);
  controller.highlightCurrent([`english:${second.path}`]);
  assert.ok(svg);
  assert.equal(container.querySelector('.flow-graph-svg'), svg);
  assert.equal(container.children[0].children[0], viewport);
  assert.equal(viewport.scrollLeft, 73);
  assert.equal(viewport.scrollTop, 29);
  assert.equal(controller.zoom, 125);
  assert.deepEqual(container.querySelectorAll('.pt-flow-node.is-current-entry').map(node => node.dataset.flowPath), [second.path]);
});

test('slot tokens nested inside a slot expression neither render nor consume layout space', () => {
  const document = new FakeDocument();
  const polluted = new FakeElement(document, 'div');
  const clean = new FakeElement(document, 'div');
  const base = {
    templateTranslation: '开头⟦Action:01⟧结尾',
    translation: '开头⟦Action:01⟧结尾',
    context: { sourceExpression: 'Start ⟦Action:01⟧ end' },
  };
  flow.render(polluted, {
    ...base,
    context: { ...base.context, slots: [{ token: '⟦Action:01⟧', expression: 'visible ⟦Action:01⟧' }] },
  });
  flow.render(clean, {
    ...base,
    context: { ...base.context, slots: [{ token: '⟦Action:01⟧', expression: 'visible ' }] },
  });

  const pollutedGraph = polluted.children[0];
  const pollutedSvg = pollutedGraph.querySelector('.flow-graph-svg');
  const cleanSvg = clean.children[0].querySelector('.flow-graph-svg');
  assert.deepEqual(pollutedGraph.querySelectorAll('.pt-flow-node').filter(node => node.dataset.flowToken), [],
    'a slot placeholder nested in its expression never becomes a node');
  assert.equal(pollutedSvg.width, cleanSvg.width, 'a collapsed placeholder adds no horizontal layout');
  assert.equal(pollutedSvg.height, cleanSvg.height, 'a collapsed placeholder adds no vertical layout');
});

test('a mapped nested slot expands to real leaves while retaining outer slot ownership', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const controller = flow.render(container, { mode: 'bilingual',
    templateTranslation: '⟦Outer:01⟧；⟦Inner:02⟧',
    translation: '⟦Outer:01⟧；⟦Inner:02⟧',
    context: {
      sourceExpression: '⟦Outer:01⟧; ⟦Inner:02⟧',
      slots: [
        { token: '⟦Outer:01⟧', expression: 'before ⟦Inner:02⟧ after' },
        { token: '⟦Inner:02⟧', expression: '{inner a|inner b}' },
      ],
    },
  });

  const outerLeaves = controller.model.languageLeaves.english
    .filter(leaf => leaf.templateToken === 'Outer:01')
    .map(leaf => leaf.value);
  assert.deepEqual(outerLeaves, ['before ', 'inner a', 'inner b', ' after'],
    'nested mapped content expands but inherits the outer template identity');
  assert.deepEqual(container.querySelectorAll('.pt-flow-node').filter(node => node.dataset.flowToken), [],
    'the nested placeholder itself remains absent');
});

test('nested body owners keep the parent fill and distinct child shadows without extra frames', () => {
  const document = new FakeDocument(), container = new FakeElement(document, 'div');
  const expression = '{before|{inner|{deep one|deep two}}|{sibling one|sibling two}}';
  const child = { original: '{inner|{deep one|deep two}}', __ptContext: { sourceExpression: '{inner|{deep one|deep two}}', tokens: ['⟦Child:01⟧'] } };
  const deep = { original: '{deep one|deep two}', __ptContext: { sourceExpression: '{deep one|deep two}', tokens: ['⟦Deep:01⟧'] } };
  const sibling = { original: '{sibling one|sibling two}', __ptContext: { sourceExpression: '{sibling one|sibling two}', tokens: ['⟦Sibling:01⟧'] } };
  flow.render(container, { mode: 'english', source: '⟦Parent:01⟧', templateSource: '⟦Parent:01⟧',
    context: { sourceExpression: '⟦Parent:01⟧' },
    slotBindings: [{ token: '⟦Parent:01⟧', sourceExpression: expression, targetExpression: expression, sourceIndex: 0, childBodies: [child, deep, sibling] }],
  });
  const nodes = container.querySelectorAll('.pt-flow-node');
  const before = nodes.find(node => node.dataset.flowRaw === 'before');
  const inner = nodes.find(node => node.dataset.flowRaw === 'inner');
  const nested = nodes.find(node => node.dataset.flowRaw === 'deep one');
  assert.equal(before.dataset.flowChildTemplate, undefined, 'ordinary parent leaves have no invented child frame');
  assert.equal(inner.dataset.flowChildTemplate, 'Child:01');
  assert.equal(nested.dataset.flowChildTemplate, 'Deep:01');
  const other = nodes.find(node => node.dataset.flowRaw === 'sibling one');
  assert.equal(inner.dataset.flowTemplateColor, nested.dataset.flowTemplateColor, 'the parent fill keeps one color');
  assert.notEqual(inner.dataset.flowChildColor, nested.dataset.flowChildColor);
  assert.equal(new Set([inner, nested, other].map(node => node.dataset.flowChildColor)).size, 3);
  assert.ok(nodes.every(node => node.children.filter(child => child.tagName.toLowerCase() === 'rect').length === 1),
    'child ownership is a shadow color, not a second inset frame');
  nested.dispatchEvent({ type: 'click', clientX: 120, clientY: 90, stopPropagation() {} });
  assert.equal(document.body.querySelector('.pt-flow-template-hint').textContent, '母模板：Parent:01\n子模板：Deep:01');
});

test('different child rows with repeated names and more than one palette retain distinct shadow colors', () => {
  const document = new FakeDocument(), container = new FakeElement(document, 'div');
  const children = Array.from({ length: 12 }, (_, index) => ({ key: `child-${index}`,
    original: `{leaf ${index} a|leaf ${index} b}`,
    __ptContext: { sourceExpression: `{leaf ${index} a|leaf ${index} b}`, tokens: ['⟦Shared:01⟧'] },
  }));
  const expression = `{${children.map(child => child.original).join('|')}}`;
  flow.render(container, { mode: 'english', source: '⟦Parent:01⟧', templateSource: '⟦Parent:01⟧',
    context: { sourceExpression: '⟦Parent:01⟧' },
    slotBindings: [{ token: '⟦Parent:01⟧', sourceExpression: expression, targetExpression: expression, sourceIndex: 0, childBodies: children }],
  });
  const nodes = container.querySelectorAll('.pt-flow-node');
  const colors = children.map((_, index) => nodes.find(node => node.dataset.flowRaw === `leaf ${index} a`).dataset.flowChildColor);
  assert.equal(new Set(colors).size, 12, 'row identity owns a shadow color even when template names repeat');
});

test('slot palette, neutral fixed text and compact hint share one visual model', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  let selected = null;
  flow.render(container, { mode: 'bilingual',
    templateTranslation: '甲⟦One:01⟧乙⟦Two:02⟧丙⟦Three:03⟧丁⟦Four:04⟧戊',
    translation: '甲⟦One:01⟧乙⟦Two:02⟧丙⟦Three:03⟧丁⟦Four:04⟧戊',
    context: {
      sourceExpression: 'A ⟦One:01⟧ B ⟦Two:02⟧ C ⟦Three:03⟧ D ⟦Four:04⟧ E',
      slots: [
        { token: '⟦One:01⟧', expression: 'one' },
        { token: '⟦Two:02⟧', expression: 'two' },
        { token: '⟦Three:03⟧', expression: 'three' },
        { token: '⟦Four:04⟧', expression: 'four' },
      ],
    },
    rows: [
      { original: 'one', translation: '一' }, { original: 'two', translation: '二' },
      { original: 'three', translation: '三' }, { original: 'four', translation: '四' },
    ],
  }, {
    onSelect: (path, entry) => { selected = { path, entry }; },
  });

  const graph = container.children[0];
  const nodes = graph.querySelectorAll('.pt-flow-node');
  const colorFor = name => nodes.find(node => node.dataset.flowLanguage === 'english'
    && node.dataset.flowTemplate === name)?.dataset.flowTemplateColor;
  assert.deepEqual(['One:01', 'Two:02', 'Three:03'].map(colorFor), ['#d97757', '#6a9bcc', '#788c5d']);
  assert.equal(colorFor('Four:04'), '#b08ac4', 'additional slots continue with a muted palette color');
  assert.ok(nodes.filter(node => !node.dataset.flowTemplate).every(node => !node.dataset.flowTemplateColor),
    'fixed template text remains neutral');

  const third = nodes.find(node => node.dataset.flowLanguage === 'english' && node.dataset.flowTemplate === 'Three:03');
  third.dispatchEvent({ type: 'click', clientX: 40, clientY: 50, stopPropagation() {} });
  assert.equal(selected, null, 'leaf click must not navigate through the callback');
  const hint = document.body.querySelector('.pt-flow-template-hint');
  assert.equal(hint.textContent, 'Three:03');
  assert.equal(hint.classList.contains('is-visible'), true, 'template name uses the compact reveal animation');
  const css = document.head.children[0].textContent;
  assert.match(css, /\.pt-flow-template-hint\{[^}]*max-width:[^}]*white-space:pre-wrap[^}]*overflow-wrap:anywhere/,
    'long parent and child names wrap inside the bounded compact hint');
  assert.ok(third.children.every(child => String(child.tagName).toLowerCase() !== 'title'),
    'the custom hint must not be accompanied by a second native SVG tooltip');
});

test('programmatic current-row highlight focuses one leaf without firing navigation', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  let navigations = 0;
  const controller = flow.render(container, { mode: 'bilingual', source: 'one ⟦Token:01⟧' }, { onSelect: () => { navigations += 1; } });
  const second = controller.model.languageLeaves.english[1].path;
  controller.highlight([`english:${second}`], { focus: true });
  assert.equal(container.querySelectorAll('.pt-flow-node.is-selected').length, 0);
  const selected = container.querySelectorAll('.pt-flow-node').filter(node => node.dataset.flowPath === 'root/token:1' && node.dataset.flowLanguage === 'english');
  assert.equal(selected.length, 1);
  assert.deepEqual(selected[0].scrolledIntoView, { block: 'center', inline: 'center' });
  assert.equal(navigations, 0, 'following the website row must not navigate back into the website');
});

test('current-entry glow is distinct, replaces the previous row, and never scrolls or navigates', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  let navigations = 0;
  const controller = flow.render(container, { mode: 'bilingual', source: '{one|two}' }, { onSelect: () => { navigations += 1; } });
  const [first, second] = controller.model.languageLeaves.english;
  controller.highlightCurrent([`english:${first.path}`], { focus: true });
  let glowing = container.querySelectorAll('.pt-flow-node.is-current-entry');
  assert.equal(glowing.length, 1);
  assert.equal(glowing[0].classList.contains('is-selected'), false, 'website row state is not click selection');
  assert.equal(glowing[0].scrolledIntoView, undefined, 'current-entry glow ignores focus-like options');

  controller.highlightCurrent([`english:${second.path}`]);
  glowing = container.querySelectorAll('.pt-flow-node.is-current-entry');
  assert.equal(glowing.length, 1, 'switching rows clears the previous glow');
  assert.equal(glowing[0].dataset.flowPath, second.path);
  assert.equal(navigations, 0);

  const css = document.head.children[0].textContent;
  assert.match(css, /\.node\.is-current-entry>rect:first-child\{[^}]*fill:color-mix[^}]*var\(--pt-flow-template-color,var\(--pt-flow-accent\)\)[^}]*filter:var\(--pt-current-glow,drop-shadow/,
    'current leaves use a stronger parent fill and the owner shadow');
  assert.doesNotMatch(css, /(?:\.node[^{}]*|\.pt-flow-graph\.is-current-template)\{[^}]*(?:stroke:(?!none)|stroke-width:[1-9]|box-shadow:inset)/,
    'default, hover, current leaf and current root states cannot reinstate a frame');
  assert.doesNotMatch(css, /(?:pt-flow-current-entry|pt-flow-current-label)/,
    'current-entry styling is static and has no pulsing glow');
});

test('bilingual current-entry glow marks both leaves without changing click selection', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const controller = flow.render(container, { mode: 'bilingual', source: 'one', translation: '一' });
  const english = controller.model.languageLeaves.english[0];
  const chinese = controller.model.languageLeaves.chinese[0];
  controller.highlightCurrent([`english:${english.path}`, `chinese:${chinese.path}`]);
  const glowing = container.querySelectorAll('.pt-flow-node.is-current-entry');
  assert.deepEqual(glowing.map(node => node.dataset.flowLanguage).sort(), ['chinese', 'english']);
  assert.equal(container.querySelectorAll('.pt-flow-node.is-selected').length, 0);
});

test('template root highlight marks the graph without choosing or focusing a misleading leaf', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const controller = flow.render(container, { mode: 'bilingual', source: 'one then two' });
  controller.highlight(['english:root'], { focus: true });
  const graph = container.querySelector('.flow-language-tree');
  assert.equal(graph.classList.contains('is-current-template'), false);
  assert.equal(container.querySelectorAll('.pt-flow-node.is-selected').length, 0);
  assert.deepEqual(graph.scrolledIntoView, { block: 'center', inline: 'center' });
});

test('template current-entry glow marks only the language label, not unrelated leaves', () => {
  const document = new FakeDocument();
  const container = new FakeElement(document, 'div');
  const controller = flow.render(container, { mode: 'bilingual', source: 'one then two', translation: '一然后二' });
  controller.highlightCurrent(['english:root', 'chinese:root']);
  const trees = container.querySelectorAll('.flow-language-tree');
  assert.equal(trees.filter(tree => tree.classList.contains('is-current-entry-root')).length, 2);
  assert.equal(container.querySelectorAll('.pt-flow-node.is-current-entry').length, 0);
  assert.ok(trees.every(tree => tree.scrolledIntoView === undefined));
});

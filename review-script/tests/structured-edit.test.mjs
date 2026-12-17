import assert from 'node:assert/strict';
import test from 'node:test';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const { indexRows } = require('../userscript/25-routes.js');
const { buildSentence } = require('../userscript/30-sentences.js');
const edit = require('../userscript/49-structured-edit.js');
const writeback = require('../userscript/51-ui-writeback.js');

const route = 'S1.json';
function sentence() {
  const root = { id: 10, key: 'scene.__body_template__', original: 'You⟦X⟧ or ⟦Z⟧⟦W⟧.', translation: '你⟦X⟧与⟦Z⟧⟦W⟧。', stage: 2 };
  const leaf = { id: 11, key: 'scene.walk', original: 'walk', translation: '走', stage: 2 };
  const nested = { id: 12, key: 'scene.arrive.__template__', original: 'to⟦Y⟧', translation: '到⟦Y⟧', stage: 2 };
  const empty = { id: 13, key: 'scene.arrive.empty', original: '', translation: '', stage: 2 };
  const delta = { v: 3, d: { [route]: {
    [root.key]: [[0, 'seq', ['~walk', '~arrive.__template__']], [1, 'seq', ['~walk']]],
    [nested.key]: [[0, 'cond:1?', ['~empty']]],
  } } };
  return buildSentence(route, indexRows([root, leaf, nested, empty]), root, delta);
}

class Element {
  constructor(ownerDocument) {
    this.ownerDocument = ownerDocument;
    this.children = [];
    this.dataset = {};
    this.classList = new Set();
  }
  get nextSibling() { return this.parentNode?.children[this.parentNode.children.indexOf(this) + 1] ?? null; }
  insertBefore(item, next) {
    if (item.parentNode) item.parentNode.children.splice(item.parentNode.children.indexOf(item), 1);
    const index = next ? this.children.indexOf(next) : this.children.length;
    assert.ok(index >= 0);
    this.children.splice(index, 0, item);
    item.parentNode = this;
  }
  append(...items) { for (const item of items) this.insertBefore(item, null); }
  replaceChildren() {
    for (const item of this.children) item.parentNode = null;
    this.children = [];
  }
  setAttribute(name, value) { this[name] = value; }
  emit(type, dataTransfer) {
    let bubble = true;
    const event = { type, dataTransfer, defaultPrevented: false,
      stopPropagation() { bubble = false; }, preventDefault() { this.defaultPrevented = true; } };
    for (let node = this; node && bubble; node = node.parentNode) node['on' + type]?.(event);
    return event;
  }
}
class Document {
  constructor() { this.head = new Element(this); }
  createElement() { return new Element(this); }
  getElementById(id) { return this.head.children.find(node => node.id === id); }
}
const all = node => [node, ...node.children.flatMap(all)];
const slots = container => container.children.filter(node => node.dataset.kind === 'slot');
const order = container => slots(container).map(node => node.children[0].textContent);

test('draft keeps fixed text, nested leaves, empty branches, and exact IDs', () => {
  const source = sentence();
  const draft = edit.createDraft(source);
  draft.parts[0].text = '您';
  draft.parts[1].children[0].translation = '跑';
  const nested = draft.parts[1].children[1].node;
  nested.parts[0].text = '抵达';
  assert.deepEqual(edit.collectChanges(draft), [
    { id: 10, translation: '您⟦X⟧与⟦Z⟧⟦W⟧。' }, { id: 11, translation: '跑' }, { id: 12, translation: '抵达⟦Y⟧' },
  ]);
  assert.equal(typeof edit.collectChanges(draft)[0].id, 'number');
  assert.equal(nested.parts[1].children[0].translation, '');
  assert.equal(source.parts[0].text, '你');
  assert.equal(source.parts[1].children[0].translation, '走');
});

test('input syncs repeated leaves and buttons and drag move slots across fixed text', () => {
  const container = new Document().createElement();
  const draft = edit.createDraft(sentence());
  const events = [];
  edit.render(container, draft, (_draft, event) => events.push(event.type));
  const [x, z, w] = slots(container);
  const literal = container.children[0];
  literal.value = '您'; literal.emit('input');
  const [leaf, peer] = all(container).filter(node => node.dataset.rowId === '11');
  leaf.value = ''; leaf.emit('input');
  assert.equal(peer.value, '');
  const empty = all(x).find(node => node.dataset.rowId === '13');
  assert.equal(empty.placeholder, '∅');
  empty.value = '补'; empty.emit('input');
  assert.ok(all(x).some(node => node.textContent === '∅'));
  x.children.find(node => node.dataset.move === '1').emit('click');
  assert.deepEqual(order(container), ['⟦Z⟧', '⟦X⟧', '⟦W⟧']);
  const transfer = { setData(type, value) { assert.deepEqual([type, value], ['text/plain', '⟦W⟧']); } };
  w.children[0].emit('dragstart', transfer);
  empty.emit('dragover', transfer);
  assert.equal(transfer.dropEffect, 'none');
  assert.equal(empty.emit('drop', transfer).defaultPrevented, true);
  assert.equal(literal.emit('drop', transfer).defaultPrevented, true);
  assert.deepEqual(order(container), ['⟦Z⟧', '⟦X⟧', '⟦W⟧']);
  assert.equal(z.emit('dragover', transfer).defaultPrevented, true);
  assert.equal(transfer.dropEffect, 'move');
  assert.equal(z.emit('drop', transfer).defaultPrevented, true);
  assert.deepEqual(order(container), ['⟦W⟧', '⟦Z⟧', '⟦X⟧']);
  container.disabled = true;
  assert.equal(w.children[0].emit('dragstart', transfer).defaultPrevented, true);
  assert.equal(container.children[0], literal);
  assert.deepEqual(events, ['input', 'input', 'input', 'click', 'drop']);
  assert.deepEqual(edit.collectChanges(draft), [
    { id: 10, translation: '您⟦W⟧与⟦Z⟧⟦X⟧。' }, { id: 11, translation: '' }, { id: 13, translation: '补' },
  ]);
});

test('save makes zero calls for pristine drafts, stops at the failure, and retries in order', async () => {
  const draft = edit.createDraft(sentence());
  const untranslated = { id: 20, key: 'untranslated', original: 'English', translation: '', stage: 0 };
  const standalone = edit.createDraft(buildSentence(route, indexRows([untranslated]), untranslated, { v: 3, d: {} }));
  assert.deepEqual(edit.collectChanges(standalone), []);
  await writeback.save(standalone, {});
  await writeback.save(draft, {});
  draft.parts[0].text = '您';
  draft.parts[1].children[0].translation = '跑';
  draft.parts[1].children[1].node.parts[0].text = '抵达';
  const calls = [];
  await assert.rejects(writeback.save(draft, { async saveStringAsCurrentUser(id, translation) {
    calls.push([id, translation]);
    if (id === 11) throw new Error('暂时失败');
  } }), /暂时失败/);
  assert.deepEqual(calls, [[10, '您⟦X⟧与⟦Z⟧⟦W⟧。'], [11, '跑']]);
  assert.equal(draft.rows[0].translation, '您⟦X⟧与⟦Z⟧⟦W⟧。');
  assert.equal(draft.rows[1].translation, '走');
  calls.length = 0;
  await writeback.save(draft, { async saveStringAsCurrentUser(id, translation) { calls.push([id, translation]); } });
  assert.deepEqual(calls, [[11, '跑'], [12, '抵达⟦Y⟧']]);
  assert.equal(draft.rows[1].translation, '跑');
  assert.deepEqual(edit.collectChanges(draft), []);
  await writeback.save(draft, {});
});

test('save only acknowledges the translation sent', async () => {
  const draft = edit.createDraft(sentence());
  draft.parts[0].text = '您';
  await writeback.save(draft, { async saveStringAsCurrentUser(id, translation) {
    assert.deepEqual([id, translation], [10, '您⟦X⟧与⟦Z⟧⟦W⟧。']);
    draft.parts[0].text = '阁下';
  } });
  assert.deepEqual(edit.collectChanges(draft), [{ id: 10, translation: '阁下⟦X⟧与⟦Z⟧⟦W⟧。' }]);
});

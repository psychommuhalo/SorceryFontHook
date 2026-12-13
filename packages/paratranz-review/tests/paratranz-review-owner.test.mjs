import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const owner = require('../userscript/49-owner.js');
const core = require('../userscript/15-core.js');
const writeback = require('../userscript/49-writeback.js');
const routes = require('../userscript/25-routes.js');
const sentences = require('../userscript/30-sentences.js');
const root = path.resolve(fileURLToPath(new URL('../../..', import.meta.url)));
const fixture = JSON.parse(fs.readFileSync(
  path.join(root, 'tests/fixtures/reverse_mapping_acceptance.json'), 'utf8',
));

function rowsFor(spec) {
  return spec.rows.map(row => ({ ...row }));
}

test('only the last complete key segment marks the writable template owner', () => {
  const leaves = ['root.__body_template__.leaf', 'root.body-template', 'root.leaf__template__']
    .map((key, index) => ({ key, id: index + 1, original: 'Wait.' }));
  assert.equal(owner.rootTemplate({}, leaves).available, false);
  for (const suffix of ['__template__', '__body_template__', '__postpositive_template__', '__body__']) {
    const root = { id: 5, key: `root.${suffix}`, original: 'Wait.' };
    assert.equal(owner.rootTemplate({}, [...leaves, root]).row, root);
    assert.equal(owner.templateBase(root), 'root');
  }
  for (const leaf of leaves) assert.equal(owner.templateBase(leaf), leaf.key);
});

test('choose_event skeleton ownership maps an exact leaf back to its ParaTranz file and row', async () => {
  const input = JSON.parse(fs.readFileSync(new URL(
    '../../../utf8/模版句/Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json', import.meta.url), 'utf8'));
  const rows = await routes.loadFileGroup({}, 17, input.filter(row => /^(BB\.choose_event\.1\.then\.17\.|s2\.buildingBlocks\.choose_event\.1\.then\.17\.then\.)/.test(row.key))
    .map((row, index) => ({ ...row, id: 100 + index })), []);
  const rootRow = rows.find(owner.isTemplateRow);
  const leaf = rows.find(row => row.original === 'outsmarted');
  const token = '⟦Outsmarted:01⟧';
  assert.equal(owner.compactOwnedBy(leaf, rootRow, rows, { token }), true);
  assert.equal(owner.compactOwnedBy(leaf, rootRow, rows, { token: '⟦Different:02⟧' }), false);
  const sibling = { ...rootRow, id: 999, key: rootRow.key.replace('.17.', '.15.') };
  assert.equal(owner.compactOwnedBy(leaf, sibling, [...rows, sibling], { token }), false);
  const otherFile = { ...rootRow, id: 998, __fileId: 18 };
  assert.equal(owner.compactOwnedBy(leaf, rootRow, [...rows, otherFile], { token }), true);
  assert.equal(owner.compactOwnedBy(leaf, otherFile, [...rows, otherFile], { token }), false);
  const sentence = sentences.rebuildCurrent(rows, rootRow);
  const edited = '智取了一位谜语人隐士';
  const plan = writeback.reverseMapInput(sentence, rows, sentence.chineseComplete.replace(leaf.translation, edited), 'complete');
  assert.ok(plan.ok, JSON.stringify(plan.diagnostics));
  const changed = plan.updates.filter(update => update.translation !== update.row.translation);
  assert.deepEqual(changed.map(update => [update.id, update.fileId, update.key, update.translation]),
    [[String(leaf.id), '17', leaf.key, edited]]);
});

function writebackModel(spec) {
  const rows = rowsFor(spec);
  const byId = new Map(rows.map(row => [row.id, row]));
  for (const child of spec.childModels || []) {
    const row = byId.get(child.rowId);
    if (!row) continue;
    row.context = child.context;
    row.slotBindings = (child.slotBindings || []).map(binding => ({
      ...binding,
      rows: (binding.rows || []).map(id => byId.get(id)),
      childBodies: (binding.childBodies || []).map(id => byId.get(id)),
    }));
  }
  const templateRow = byId.get(spec.templateRowId);
  const slots = spec.slots.map(slot => ({ token: slot.token, expression: slot.expression }));
  return {
    rows,
    sentence: {
      kind: 'template',
      row: templateRow,
      rows,
      context: { sourceExpression: spec.sourceExpression, slots },
      templateTranslation: templateRow.translation,
      slotBindings: spec.slots.map((slot, sourceIndex) => ({
        token: slot.token,
        sourceIndex,
        targetExpression: slot.targetExpression,
        rows: slot.rowIds.map(id => byId.get(id)),
        childBodies: (slot.childBodyIds || []).map(id => byId.get(id)),
      })),
    },
  };
}

test('assigns immediate nested copies by owner key prefix, not global row cursor', () => {
  const spec = fixture.complexSevenSlot;
  const rows = rowsFor(spec);
  const child = rows.find(row => row.id === 709);
  const slot = { token: '⟦Copies:01⟧', targetExpression: '{幻象|分身|五个幻象}' };
  const result = owner.assignImmediateLeafRows(child, slot, rows);
  assert.equal(result.ok, true);
  assert.deepEqual(result.rows.map(row => row.id), [710, 711, 712]);
  assert.deepEqual(result.mapping.map(row => row?.key), [
    'complex.forward.and.copies.0',
    'complex.forward.and.copies.1',
    'complex.forward.and.copies.2',
  ]);
});

test('rootTemplate resolves the explicit template owner and rejects leaf-only groups', () => {
  const root = { id: 1, fileId: 7, key: 'sentence.__template__', original: 'A ⟦Choice:01⟧.' };
  const leaf = { id: 2, fileId: 7, key: 'sentence.choice.0', original: 'one' };
  const sentence = { kind: 'template', row: root, rows: [root, leaf], context: {
    sourceExpression: root.original,
    slots: [{ token: '⟦Choice:01⟧', expression: '{one|two}' }],
  } };
  assert.equal(owner.rootTemplate(sentence, sentence.rows).row, root);

  // Selecting a leaf must not hide the marked root from reverse mapping.
  const selectedLeaf = { ...sentence, row: leaf };
  const selectedLeafPlan = writeback.reverseMapInput(
    selectedLeaf, selectedLeaf.rows, 'A ⟦Choice:01⟧.', 'template',
  );
  assert.equal(selectedLeafPlan.ok, true);
  assert.equal(selectedLeafPlan.updates[0].row, root);

  const leafOnly = { kind: 'template', row: leaf, rows: [leaf], context: {
    sourceExpression: '⟦Choice:01⟧', slots: [{ token: '⟦Choice:01⟧', expression: '{one|two}' }],
  } };
  const missing = owner.rootTemplate(leafOnly, leafOnly.rows);
  assert.equal(missing.available, false);
  assert.equal(missing.row, null);
});

test('rootTemplate reports ambiguity instead of selecting one of multiple template members', () => {
  const first = { id: 1, fileId: 7, key: 'outer.__template__', original: 'A ⟦Choice:01⟧' };
  const second = { id: 2, fileId: 7, key: 'outer.child.__template__', original: 'B ⟦Inner:01⟧' };
  const result = owner.rootTemplate({ kind: 'template', rows: [first, second] }, [first, second]);
  assert.equal(result.available, false);
  assert.equal(result.ambiguous, true);
});

test('postpositive review-only root is an exact owner even without physical leaves', () => {
  const root = {
    fileId: 'ptpart-001-of-002',
    key: 's2.buildingBlocks.person.1.then.__postpositive_template__',
    original: ' ⟦Article:01⟧ little girl ⟦YouMet:02⟧',
  };
  const result = owner.rootTemplate({ kind: 'template', row: root, rows: [root] }, [root]);
  assert.equal(result.available, true);
  assert.equal(result.row, root);
  assert.equal(owner.templateBase(root.key), 's2.buildingBlocks.person.1.then');
});

test('shared Copies wording under another owner remains a distinct occurrence', () => {
  const spec = fixture.complexSevenSlot;
  const rows = rowsFor(spec);
  const first = owner.assignLeafRows(
    rows.find(row => row.id === 709),
    { token: '⟦Copies:01⟧', targetExpression: '{幻象|分身|五个幻象}' }, rows,
  );
  const second = owner.assignLeafRows(
    rows.find(row => row.id === 717),
    { token: '⟦Copies:02⟧', targetExpression: '{幻象|分身}' }, rows,
  );
  assert.deepEqual(first.rows.map(row => row.id), [710, 711, 712]);
  assert.deepEqual(second.rows.map(row => row.id), [718, 719]);
  assert.notEqual(first.rows[0], second.rows[0]);
  assert.notEqual(owner.rowIdentity(first.rows[0]), owner.rowIdentity(second.rows[0]));
});

test('explicit binding rows override prefix discovery and preserve identity', () => {
  const rows = [
    { id: 1, fileId: 4, key: 'a.owner.__template__', rowIndex: 0 },
    { id: 2, fileId: 4, key: 'a.owner.words.0', rowIndex: 1, original: 'same', translation: '甲' },
    { id: 3, fileId: 4, key: 'b.owner.words.0', rowIndex: 2, original: 'same', translation: '乙' },
  ];
  const result = owner.assignLeafRows(
    rows[0], { token: '⟦Words:01⟧', targetExpression: '{甲}', rows: [rows[1]] }, rows,
  );
  assert.equal(result.ok, true);
  assert.deepEqual(result.rows.map(row => row.id), [2]);
});

test('part routes resolve to the same logical file without changing row identity', () => {
  assert.equal(core.normalizeRoute('Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json'), 'Sorcery2/Sorcery2.csv.json');
  assert.equal(owner.sameRoute('Sorcery2\\Sorcery2.csv.__ptpart-001-of-002.json', 'sorcery2/Sorcery2.csv.json'), true);
  const root = { id: 1, fileId: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json', key: 'line.__template__', rowIndex: 0 };
  const member = { id: 1, fileId: 'sorcery2/Sorcery2.csv.json', key: 'line.__template__', rowIndex: 0 };
  assert.equal(owner.sameRow(root, member), true);
  assert.match(owner.rowIdentity(root), /__ptpart-001-of-002/);
});

test('empty alternatives do not require a physical leaf row', () => {
  const rows = [
    { id: 1, key: 'optional.__template__' },
    { id: 2, key: 'optional.words.0', original: 'quietly', translation: '悄悄地' },
  ];
  const result = owner.assignLeafRows(
    rows[0], { token: '⟦Optional:01⟧', targetExpression: '{悄悄地|}', rows: [rows[1]] }, rows,
  );
  assert.equal(result.ok, true);
  assert.deepEqual(result.mapping.map(row => row?.id ?? null), [2, null]);
});

test('owner tree records explicit childBodies without promoting sibling prefix rows', () => {
  const rows = [
    { id: 1, key: 'complex.forward.__template__' },
    { id: 2, key: 'complex.forward.0', original: 'forward' },
    { id: 3, key: 'complex.forward.and.__template__' },
  ];
  const tree = owner.buildOwnerTree(rows[0], rows, [{
    token: '⟦Forward:01⟧', rows: [rows[1]], childBodies: [rows[2]],
  }]);
  assert.deepEqual(tree.slots[0].rows.map(row => row.id), [2]);
  assert.deepEqual(tree.children.map(child => child.row.id), [3]);
  assert.deepEqual(owner.descendants(tree).map(child => child.row.id), [3]);
});

test('buildOwnerTree accepts sentence-like owner descriptors and nested slot bindings', () => {
  const rows = [
    { id: 1, key: 'manticore.root.__template__' },
    { id: 2, key: 'manticore.root.child.__template__' },
    { id: 3, key: 'manticore.root.child.words.0', original: 'copies' },
  ];
  const child = {
    row: rows[1],
    slots: [{ token: '⟦Words:01⟧', targetExpression: '{幻象}', rows: [rows[2]] }],
  };
  const sentence = {
    row: rows[0],
    slots: [{ token: '⟦Child:01⟧', childBodies: [child] }],
  };
  const tree = owner.buildOwnerTree(sentence, rows);
  assert.equal(tree.row.id, 1);
  assert.equal(tree.children[0].row.id, 2);
  assert.equal(tree.children[0].slots[0].rows[0].id, 3);
});

test('assignOwnerTreeLeaves carries ancestor claims into descendant prefix discovery', () => {
  const rows = [
    { id: 1, key: 'complex.forward.__template__' },
    { id: 2, key: 'complex.forward.0', original: 'forward' },
    { id: 3, key: 'complex.forward.and.__template__' },
    { id: 4, key: 'complex.forward.and.copies.0', original: 'copies' },
    { id: 5, key: 'complex.forward.and.copies.1', original: 'clones' },
  ];
  const child = {
    row: rows[2],
    slots: [{ token: '⟦Copies:01⟧', targetExpression: '{copies|clones}' }],
  };
  const tree = owner.buildOwnerTree({ row: rows[0], slots: [{
    token: '⟦Forward:01⟧', targetExpression: '{forward}', rows: [rows[1]], childBodies: [child],
  }] }, rows);
  const result = owner.assignOwnerTreeLeaves(tree, rows);
  const copies = result.assignments.find(item => item.entry.token === '⟦Copies:01⟧');
  assert.equal(result.ok, true);
  assert.deepEqual(copies.rows.map(row => row.id), [4, 5]);
  assert.equal(copies.rows.some(row => row.id === 2), false);
});

test('real nested Forward/But owner tree keeps three and two-copy occurrences isolated', () => {
  const spec = fixture.complexSevenSlot;
  const rows = rowsFor(spec);
  const byId = new Map(rows.map(row => [row.id, row]));
  const copiesForward = {
    row: byId.get(709),
    slots: [{ token: '⟦Copies:01⟧', targetExpression: '{幻象|分身|五个幻象}', rows: [byId.get(710), byId.get(711), byId.get(712)] }],
  };
  const forward = {
    row: byId.get(708),
    slots: [{ token: '⟦AndYourCopies:01⟧', targetExpression: '{和你的 {幻象|分身|五个幻象}|}', childBodies: [copiesForward] }],
  };
  const copiesBut = {
    row: byId.get(717),
    slots: [{ token: '⟦Copies:02⟧', targetExpression: '{幻象|分身}', rows: [byId.get(718), byId.get(719)] }],
  };
  const but = {
    row: byId.get(716),
    slots: [{ token: '⟦AndYourCopies:01⟧', targetExpression: '{{和|以及} 你的 {幻象|分身}|}', childBodies: [copiesBut] }],
  };
  const tree = owner.buildOwnerTree(byId.get(700), rows, [
    { token: '⟦Forward:04⟧', rows: [byId.get(707)], childBodies: [forward] },
    { token: '⟦ButYouKeepYourself:07⟧', rows: [byId.get(715)], childBodies: [but] },
  ]);
  const result = owner.assignOwnerTreeLeaves(tree, rows);
  assert.equal(result.ok, true);
  const byToken = new Map(result.assignments.map(item => [item.entry.token, item]));
  assert.deepEqual(byToken.get('⟦Copies:01⟧').rows.map(row => row.id), [710, 711, 712]);
  assert.deepEqual(byToken.get('⟦Copies:02⟧').rows.map(row => row.id), [718, 719]);
});

test('writeback resolves child leaves by owner prefix when child bindings omit rows', () => {
  const spec = fixture.complexSevenSlot;
  const { sentence, rows } = writebackModel(spec);
  // Force the parser down key-prefix discovery for both nested Copies slots;
  // the only remaining identity is each child body's binding/key owner.
  rows.find(row => row.id === 709).slotBindings[0].rows = [];
  rows.find(row => row.id === 717).slotBindings[1].rows = [];
  const result = writeback.reverseMapInput(sentence, rows, spec.completeInput, 'template');
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.filter(update => [710, 711, 712, 718, 719].includes(update.row.id))
    .map(update => update.row.id), [710, 711, 712, 718, 719]);
});

test('root leaf rows use key occurrence suffix even when API row order is shuffled', () => {
  const spec = fixture.complexSevenSlot;
  const { sentence, rows } = writebackModel(spec);
  const bellowing = rows.filter(row => [701, 702, 703].includes(row.id));
  // Make rowIndex order disagree with the `.0/.1/.2` occurrence key. The
  // owner resolver must retain key identity rather than consume rowCursor.
  bellowing.forEach((row, index) => { row.rowIndex = bellowing.length - index; });
  const result = writeback.reverseMapInput(sentence, rows, spec.completeInput, 'template');
  assert.equal(result.ok, true);
  const byId = new Map(result.updates.map(update => [update.row.id, update.translation]));
  assert.equal(byId.get(701), '它怒吼着，那');
  assert.equal(byId.get(702), '它猛冲向前，那');
  assert.equal(byId.get(703), '在岩石上飞奔，那');
});

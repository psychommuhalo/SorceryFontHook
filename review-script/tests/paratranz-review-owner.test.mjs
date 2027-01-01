import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import owner from '../userscript/49-owner.js';
import core from '../userscript/15-core.js';
import writeback from '../userscript/49-writeback.js';
import routes from '../userscript/25-routes.js';
import sentences from '../userscript/30-sentences.js';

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
    '../../utf8/模版句/Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json', import.meta.url), 'utf8'));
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

test('leaf selection, missing roots and ambiguous groups', () => {
  const root = { id: 1, key: 'line.__template__', original: 'A ⟦Choice:01⟧.' };
  const leaf = { id: 2, key: 'line.word', original: 'one' };
  const rows = [root, leaf];
  const sentence = { kind: 'template', row: leaf, rows, context: { sourceExpression: root.original,
    slots: [{ token: '⟦Choice:01⟧', expression: '{one|two}' }] } };
  assert.equal(owner.rootTemplate(sentence, rows).row, root);
  assert.equal(writeback.reverseMapInput(sentence, rows, root.original, 'template').updates[0].row, root);
  assert.partialDeepStrictEqual(owner.rootTemplate({ ...sentence, rows: [leaf] }, [leaf]), { available: false, row: null });
  const roots = [root, { id: 3, key: 'child.__body_template__', original: 'B ⟦Inner:01⟧' }];
  assert.partialDeepStrictEqual(owner.rootTemplate({ rows: roots }, roots), { available: false, ambiguous: true });
});

test('part routes resolve to the same logical file without changing row identity', () => {
  assert.equal(core.normalizeRoute('Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json'), 'Sorcery2/Sorcery2.csv.json');
  assert.equal(owner.sameRoute('Sorcery2\\Sorcery2.csv.__ptpart-001-of-002.json', 'sorcery2/Sorcery2.csv.json'), true);
  const root = { id: 1, fileId: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json', key: 'line.__template__', rowIndex: 0 };
  const member = { id: 1, fileId: 'sorcery2/Sorcery2.csv.json', key: 'line.__template__', rowIndex: 0 };
  assert.equal(owner.sameRow(root, member), true);
  assert.match(owner.rowIdentity(root), /__ptpart-001-of-002/);
});

test('explicit assignments isolate empty alternatives and ancestor claims', () => {
  const rows = [
    { id: 1, key: 'complex.forward.__template__' },
    { id: 2, key: 'complex.forward.0', original: 'forward' },
    { id: 3, key: 'complex.forward.and.__template__' },
    { id: 4, key: 'complex.forward.and.copies.0', original: 'copies' },
    { id: 5, key: 'complex.forward.and.copies.1', original: 'clones' },
  ];
  const result = owner.assignLeafRows(rows[0], { token: '⟦Word:01⟧', targetExpression: '{forward|}', rows: [rows[1]] }, rows);
  assert.deepEqual(result.mapping.map(row => row?.id ?? null), [2, null]);
  for (const explicit of [true, false]) {
    const childSlot = { token: '⟦Copies:01⟧', targetExpression: '{copies|clones}' };
    if (explicit) childSlot.rows = rows.slice(3);
    const child = { row: rows[2], slots: [childSlot] };
    const slot = { token: '⟦Forward:01⟧', targetExpression: '{forward}', rows: [rows[1]], childBodies: [child] };
    const tree = owner.buildOwnerTree({ row: rows[0], slots: [slot] }, rows);
    assert.deepEqual(tree.slots[0].rows, [rows[1]]);
    assert.deepEqual(owner.descendants(tree).map(child => child.row.id), [3]);
    const assigned = owner.assignOwnerTreeLeaves(tree, rows);
    assert.ok(assigned.ok);
    assert.deepEqual(assigned.assignments.find(item => item.entry.token === childSlot.token).rows, rows.slice(3));
  }
});

test('real Forward and But branches retain distinct Copies and key order through writeback', () => {
  const url = new URL('../../tests/fixtures/reverse_mapping_acceptance.json', import.meta.url);
  const spec = JSON.parse(fs.readFileSync(url, 'utf8')).complexSevenSlot;
  const { rows, sourceExpression } = spec;
  const byId = new Map(rows.map(row => [row.id, row]));
  const resolve = (ids = []) => ids.map(id => byId.get(id));
  for (const child of spec.childModels) {
    const slotBindings = child.slotBindings.map(slot => ({ ...slot, rows: resolve(slot.rows), childBodies: resolve(slot.childBodies) }));
    Object.assign(byId.get(child.rowId), { context: child.context, slotBindings });
  }
  const row = byId.get(spec.templateRowId);
  const slotBindings = spec.slots.map((slot, sourceIndex) => ({ ...slot, sourceIndex,
    rows: resolve(slot.rowIds), childBodies: resolve(slot.childBodyIds) }));
  const sentence = { kind: 'template', row, rows, context: { sourceExpression, slots: spec.slots },
    templateTranslation: row.translation, slotBindings };
  const branches = [];
  for (const [parent, index, expected] of [[709, 0, [710, 711, 712]], [717, 1, [718, 719]]]) {
    const child = byId.get(parent);
    const slot = child.slotBindings[index];
    slot.rows = [];
    for (const assign of [owner.assignImmediateLeafRows, owner.assignLeafRows]) {
      assert.deepEqual(assign(child, slot, rows).rows, resolve(expected));
    }
    branches.push({ row: child, slots: [{ ...slot, rows: resolve(expected) }] });
  }
  const tree = owner.buildOwnerTree(row, rows, branches.map((child, i) => ({
    token: spec.slots[i ? 6 : 3].token, rows: resolve([i ? 715 : 707]), childBodies: [child],
  })));
  const assigned = owner.assignOwnerTreeLeaves(tree, rows);
  assert.ok(assigned.ok);
  for (const branch of branches) {
    const [slot] = branch.slots;
    assert.deepEqual(assigned.assignments.find(item => item.entry.token === slot.token).rows, slot.rows);
  }
  resolve([701, 702, 703]).forEach((row, index) => { row.rowIndex = 3 - index; });
  const result = writeback.reverseMapInput(sentence, rows, spec.completeInput, 'template');
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.filter(update => [710, 711, 712, 718, 719].includes(update.row.id))
    .map(update => update.row.id), [710, 711, 712, 718, 719]);
  const translations = new Map(result.updates.map(update => [update.row.id, update.translation]));
  assert.equal(translations.get(701), '它怒吼着，那');
  assert.equal(translations.get(702), '它猛冲向前，那');
  assert.equal(translations.get(703), '在岩石上飞奔，那');
});

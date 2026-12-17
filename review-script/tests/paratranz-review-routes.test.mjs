import assert from 'node:assert/strict';
import test from 'node:test';
import routes from '../userscript/25-routes.js';
import core from '../userscript/15-core.js';

test('indexRows keeps native IDs and indexes declared template slots', () => {
  const root = { id: 10, key: 'root.__body_template__', original: '⟦Name:01⟧', context: '包含槽位：\n⟦Name:01⟧ = {name}' };
  const leaf = { id: 11, key: 'BB.names.0.then.0', original: 'name', context: '所属模板：route::root.__body_template__\n所属槽位：⟦Name:01⟧' };
  const rowsByKey = routes.indexRows([root, leaf]);
  assert.equal(rowsByKey.get('root.__body_template__'), root);
  assert.equal(rowsByKey.get('BB.names.0.then.0').id, 11);
  assert.equal(rowsByKey.ownerByKey.get(leaf.key), root.key);
  assert.deepEqual(rowsByKey.directChildrenByOwnerSlot.get(root.key).get('⟦Name:01⟧'), [leaf]);
});

test('legacy owner text keeps whitespace and qualified links can point to parent templates', () => {
  const token = '⟦Word:01⟧';
  const parent = { id: 1, key: 'outer.__template__', original: ' first\n' + token + ' ' };
  const other = { id: 2, key: 'other.__template__', original: 'first\n' + token };
  const child = { id: 3, key: 'child.__body_template__', original: token,
    context: '例句：text\r\n所属模板：' + parent.original + '\r\n所属槽位：' + token };
  const leaf = { id: 4, key: 'leaf', context: '所属模板：story::child.__body_template__\n所属槽位：' + token };
  const foreign = { id: 5, key: 'foreign', context: '所属模板：other::child.__body_template__\n所属槽位：' + token };
  const index = routes.indexRows([child, leaf, other, foreign, parent], 'story');
  assert.deepEqual([...index.ownerByKey], [[child.key, parent.key], [leaf.key, child.key]]);
  assert.deepEqual(index.directChildrenByOwnerSlot.get(parent.key).get(token), [child]);
  assert.deepEqual(index.directChildrenByOwnerSlot.get(child.key).get(token), [leaf]);
});

test('row identity rejects different occurrences with the same key', () => {
  const row = { id: 12, key: 'x', original: ' source ' };
  assert.equal(core.sameRow(row, { ...row, id: '12' }), true);
  assert.equal(core.sameRow(row, { ...row, id: 13 }), false);
  assert.equal(core.sameRow(row, { ...row, original: 'source' }), false);
  assert.equal(core.sameRow({}, null), false);
  assert.throws(() => routes.indexRows([row, { ...row, id: 13 }]), /词条键重复/);
});

test('ambiguous skeletons remain unassigned while route-qualified keys resolve directly', () => {
  const a = { id: 1, key: 's2.buildingBlocks.round_a.0.__body_template__', original: '⟦Word:01⟧' };
  const b = { id: 2, key: 's2.buildingBlocks.round_b.0.__body_template__', original: '⟦Word:01⟧' };
  const ambiguous = { id: 3, key: 'BB.round_b.1.then.0', original: 'word', context: '所属模板：⟦Word:01⟧\n所属槽位：⟦Word:01⟧' };
  const dialect = { id: 4, key: 'leaf.4', original: 'word', context: '所属模板：route::s2.buildingBlocks.round_a.0.__body_template__\n所属槽位：⟦Word:01⟧' };
  const rowsByKey = routes.indexRows([a, b, ambiguous, dialect]);
  assert.equal(rowsByKey.ownerByKey.has(ambiguous.key), false);
  assert.equal(rowsByKey.ownerByKey.get(dialect.key), a.key);
});

test('loadRoute normalizes a leading slash and fetches surviving shard parts', async () => {
  const files = [
    { id: 22, name: '/Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json.json' },
    { id: 21, name: '\\Sorcery2\\Sorcery2.csv.__ptpart-001-of-002.json' },
  ];
  const calls = [];
  const client = {
    async files() { return files; },
    async fileStrings(id) { calls.push(id); return [{ id, key: `row.${id}`, original: String(id) }]; },
  };
  const result = await routes.loadRoute(client, 22);
  assert.equal(result.route, 'Sorcery2/Sorcery2.csv.json');
  assert.deepEqual(calls, [21, 22]);
  assert.deepEqual([...result.rowsByKey.values()].map(row => row.id), [21, 22]);
  assert.deepEqual([...result.rowsByKey.values()].map(row => row.fileId), [21, 22]);
});

test('loadRoute reads a merged destination and ignores other generations and logical files', async () => {
  const files = [
    { id: 22, name: '/Sorcery2/Sorcery2.csv.__ptpart-002-of-003.json' },
    { id: 23, name: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json' },
    { id: 24, name: 'Sorcery2/Sorcery2.csv.json' },
  ];
  const calls = [];
  const client = {
    async files() { return files; },
    async fileStrings(id) { calls.push(id); return [{ id, key: 'row' }]; },
  };
  const result = await routes.loadRoute(client, '22');
  assert.equal(result.route, 'Sorcery2/Sorcery2.csv.json');
  assert.deepEqual(calls, [22]);
  assert.equal(result.rowsByKey.get('row').id, 22);
  files.push({ id: 25, name: 'sorcery2/Sorcery2.csv.__ptpart-002-of-003.json' });
  await assert.rejects(() => routes.loadRoute(client, '22'), /分片编号冲突/);
  assert.deepEqual(calls, [22]);
});

test('loadRoute maps a native CSV file name to its translation route', async () => {
  const files = [{ id: 17, name: '/Sorcery2/inventory_s2.csv' }];
  const row = { id: 42, key: 'native' };
  const client = { files: async () => files, fileStrings: async id => { assert.equal(id, 17); return [row]; } };
  const result = await routes.loadRoute(client, 17);
  assert.equal(result.route, 'Sorcery2/inventory_s2.csv.json');
  assert.equal(result.rowsByKey.get('native'), row);
  assert.equal(row.fileId, 17);
});

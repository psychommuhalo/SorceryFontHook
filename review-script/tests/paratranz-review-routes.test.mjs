import assert from 'node:assert/strict';
import test from 'node:test';
import vm from 'node:vm';
import routes from '../userscript/25-routes.js';
import fs from 'node:fs';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';
import core from '../userscript/15-core.js';

const csv = 'Sorcery2/Sorcery2.csv';
const logical = csv + '.json';
const part = (id, total = 2) => csv + '.__ptpart-00' + id + '-of-00' + total + '.json';
const files = [1, 2].map(id => ({ id, name: part(id) }));
const fixture = name => JSON.parse(fs.readFileSync(new URL('../../tests/fixtures/paratranz-r170-' + name + '.json', import.meta.url)));
const noFetch = { fileStrings: assert.fail };

test('shard paths normalize independently of physical transport identity', () => {
  const windows = id => part(id).replace('/', '\\');
  assert.deepEqual(routes.routeInfo(windows(1)), { physical: part(1), logical, sharded: true });
  assert.equal(routes.physicalRoute(windows(2)), part(2));
  assert.equal(routes.logicalRoute(part(2)), logical);
  for (const path of [logical, csv, csv + '.__ptpart.json']) assert.equal(routes.logicalRoute(path), path);
});

test('siblings start in parallel, keep duplicate rows distinct and propagate errors', async t => {
  const selected = Promise.withResolvers();
  const inventory = [...files.toReversed(), { id: 3, name: 'other/' + part(1) }, { id: 4, name: logical }];
  const row = { key: 'duplicate', original: 'same' };
  const input = [{ ...row, id: 102, translation: '乙' }];
  const fileStrings = t.mock.fn(async () => [{ ...row, id: 101, translation: '甲' }]);
  const siblings = routes.siblingFiles(inventory, 2);
  const pending = routes.loadFileGroup({ fileStrings }, 2, selected.promise, inventory, { siblings });
  assert.deepEqual(fileStrings.mock.calls.map(call => call.arguments[0]), [1]);
  selected.resolve(input);
  const result = await pending;
  assert.deepEqual(result.map(row => [row.id, row.__fileId, row.__rowIndex, row.__file, row.translation]),
    [[101, 1, 0, part(1), '甲'], [102, 2, 0, part(2), '乙']]);
  assert.equal(input[0].__fileId, undefined);
  assert.throws(() => routes.siblingFiles([files[0], { id: 2, name: part(1) }], 1), /分片编号冲突/);
  const failed = { fileStrings: async () => { throw new Error('network'); } };
  await assert.rejects(routes.loadFileGroup(failed, 1, [], files), /network/);
  await assert.rejects(routes.loadFileGroup(noFetch, 1, [], files, { signal: { aborted: true } }), { name: 'AbortError' });
});

test('case-insensitive and partially merged shards keep exact file positions', async t => {
  const input = fixture('merged-dream').map((row, i) => ({ ...row, id: 501 + i }));
  for (const [first, last] of [['Sorcery2/Story.__ptpart-001-of-002.json', 'sorcery2/story.__PTPART-002-OF-002.JSON'], [part(1, 3), part(3, 3)]]) {
    const inventory = [{ id: 11, name: first }, { id: 13, name: last }, { id: 19, name: 'Other/' + last }];
    const fileStrings = t.mock.fn(async () => [input[3]]);
    const rows = await routes.loadFileGroup({ fileStrings }, 11, input.slice(0, 3), inventory);
    assert.deepEqual(fileStrings.mock.calls.map(call => call.arguments[0]), [13]);
    assert.deepEqual(rows.map(row => [row.id, row.__fileId, row.__rowIndex]), [[501, 11, 0], [502, 11, 1], [503, 11, 2], [504, 13, 0]]);
    assert.equal(rows[3].__file, last);
    assert.equal(core.routeKey(rows[3].logicalRoute), core.routeKey(rows[0].logicalRoute));
    const anonymous = { ...rows[0], id: undefined };
    assert.notEqual(core.rowIdentityKey(anonymous), core.rowIdentityKey({ ...anonymous, __file: last, __fileId: 13 }));
    const sentence = sentences.rebuildCurrent(rows, rows[1]);
    for (const text of ['一匹身披闪亮盔甲的狼', '送来一记飞吻']) assert.ok(sentence.chineseComplete.includes(text));
  }
});

test('ordinary and merged uploads retain missing leaf fallback without fetching unrelated files', async () => {
  const [sample] = fixture('review');
  for (const [name, missing] of [[logical], [part(1, 3)], ['模板句/' + part(1, 3)], [part(1, 3), true]]) {
    const input = sample.rows.filter(row => !missing || row.original !== 'aching').map((row, i) => ({ ...row, id: i + 1 }));
    const rows = await routes.loadFileGroup(noFetch, 12, input, [{ id: 12, name }, { id: 99, name: 'other/' + part(2, 3) }]);
    const sentence = sentences.rebuildCurrent(rows, rows.find(row => row.key === sample.rootKey));
    assert.equal(sentence.chineseComplete.includes('隐隐作痛'), !missing);
    assert.ok(sentence.chineseComplete.includes('正啃噬'));
    if (missing) assert.match(sentence.chineseComplete, /aching/);
    else assert.equal(rows.find(row => row.original === 'aching').__fileId, 12);
    assert.equal(flow.serialize(flow.buildModel(sentence).chinese), sentence.chineseComplete);
  }
});

test('ordinary API responses preserve a row path or file id when the file list is unavailable', async () => {
  const rows = await routes.loadFileGroup({}, 17, [{ id: 1, file: { id: 17, path: 'Sorcery1/Story.json' } }, { id: 2 }], []);
  assert.deepEqual(rows.map(row => [row.__file, row.logicalRoute, row.__fileId, row.__rowIndex]), [
    ['Sorcery1/Story.json', 'Sorcery1/Story.json', 17, 0], ['', '', 17, 1],
  ]);
  assert.equal(core.rowIdentity(rows[1]).route, '');
  assert.equal(core.rowIdentity(rows[1]).physical, '17');
});

test('large file-group preparation yields to input and can be cancelled between slices', async () => {
  const source = Array.from({ length: 900 }, (_, index) => ({ id: index + 1, key: `line.${index}`, original: 'Source' }));
  const queue = [];
  const signal = { aborted: false };
  const pending = routes.loadFileGroup({}, 9, source, [{ id: 9, path: 'x.csv.json' }], {
    signal, schedule(callback) { queue.push(callback); },
  });
  assert.equal(queue.length, 1, 'return to the event loop before annotating a large API response');
  queue.shift()();
  await Promise.resolve();
  assert.equal(queue.length, 1, 'prepare only a bounded slice per callback');
  signal.aborted = true;
  queue.shift()();
  await assert.rejects(pending, error => error.name === 'AbortError');
  assert.ok(source.every(row => row.__rowIndex === undefined), 'cancelled preparation never annotates API input');
});

test('default file-group scheduling yields through MessageChannel even with throttled timers', async t => {
  const source = fs.readFileSync(new URL('../userscript/25-routes.js', import.meta.url), 'utf8');
  const post = t.mock.method(MessagePort.prototype, 'postMessage');
  let elapsed = 0;
  const sandbox = { module: { exports: {} }, SorceryParaTranz: { core }, MessageChannel,
    performance: { now: () => elapsed += 13 }, setTimeout: assert.fail };
  vm.runInNewContext(source, sandbox);
  const rows = Array.from({ length: 25_000 }, (_, id) => ({ id, key: 'row.' + id }));
  const loaded = await sandbox.module.exports.loadFileGroup({}, 1, rows, [{ id: 1, name: 'test.json' }]);
  assert.equal(loaded.length, rows.length);
  assert.equal(loaded.at(-1).__rowIndex, rows.length - 1);
  assert.ok(post.mock.callCount() > 0);
});

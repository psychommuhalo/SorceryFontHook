import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import reviewExport from '../userscript/48-export.js';
import sentences from '../userscript/30-sentences.js';

const part = (id, number) => ({ id, path: 'Sorcery2/Sorcery2.csv.__ptpart-00' + number + '-of-002.json' });
const files = [part(41, 1), part(42, 2)];
const [fixture] = JSON.parse(readFileSync(new URL('../../tests/fixtures/paratranz-r170-review.json', import.meta.url)));
const rows = fixture.rows.map((row, i) => ({ ...row, id: i + 100 }));
const byId = { 41: rows.slice(0, 1), 42: rows.slice(1) };
const ordinary = { id: 50, path: 'one.json' };
const single = () => [{ key: 'one', original: 'Only survivor', translation: '唯一' }];
function publish(inventory, fileStrings, options) {
  const api = { token: 'test-only', files: async () => inventory, fileStrings };
  return reviewExport.exportAll({ api, sentences, download: assert.fail, ...options });
}

test('split S2 exports match the unsplit file for both entry points in numeric part order', async t => {
  const expected = await reviewExport.buildExport([{ id: 40, path: 'Sorcery2/Sorcery2.csv.json' }], { 40: rows }, sentences);
  const read = t.mock.fn(async id => {
    await new Promise(resolve => setTimeout(resolve, id === 41 ? 4 : 1));
    return byId[id];
  });
  const download = t.mock.fn();
  const published = await publish(files.toReversed(), read, { download });
  assert.deepEqual(read.mock.calls.map(call => call.arguments[0]).sort(), [41, 42]);
  assert.equal(download.mock.callCount(), 1);
  assert.equal(published.fetchedFiles, 2);
  for (const result of [published, await reviewExport.buildExport(files, byId, sentences)]) {
    assert.deepEqual(result.artifacts, expected.artifacts);
    assert.equal(result.sentences, 1);
    assert.match(result.artifacts[0].text, /隐隐作痛/);
    assert.match(result.artifacts[0].text, /糟糕透顶/);
  }
  const merged = await reviewExport.buildExport([files[0]], { 41: single() }, sentences);
  assert.equal(merged.artifacts[0].text, 'Only survivor\n唯一\n');
});

test('logical reconstruction positions keep exact physical identities and isolate duplicate key/source', async t => {
  const byId = {
    41: [{ id: 101, fileId: 41, key: 'duplicate', original: 'Another', translation: '第一', rowIndex: 0 }],
    42: [{ id: 102, fileId: 42, key: 'duplicate', original: 'Another', translation: '', rowIndex: 0 }],
  };
  const snapshot = JSON.stringify(byId);
  const rebuildFile = t.mock.fn(sentences.rebuildFile);
  const result = await reviewExport.buildExport(files, byId, { ...sentences, rebuildFile });
  const [captured] = rebuildFile.mock.calls[0].arguments;
  assert.equal(result.artifacts[0].text, 'Another\n第一\n\nAnother\n');
  assert.equal(JSON.stringify(byId), snapshot, 'API rows are not mutated');
  assert.deepEqual(captured.map(row => [row.id, row.fileId, row.__fileId, row.__file, row.__physicalRowIndex]), [
    [101, 41, 41, files[0].path, 0], [102, 42, 42, files[1].path, 0],
  ]);
});

test('invalid input and failed parts withhold affected artifacts and report partial exports', async t => {
  await assert.rejects(publish({ error: 'not files' }, assert.fail), /文件列表/);
  await assert.rejects(publish([files[0], part(42, 1)], assert.fail), /分片编号冲突/);
  await assert.rejects(publish([ordinary], () => ({ error: 'not rows' })), error => {
    assert.match(error.message, /PARTIAL/);
    assert.partialDeepStrictEqual(error.result, { failedFiles: 1, status: 'PARTIAL' });
    return true;
  });
  const download = t.mock.fn();
  const result = await publish([...files, ordinary], async id => {
    if (id === 42) throw new Error('part missing');
    return id === 50 ? single() : byId[id];
  }, { download });
  assert.deepEqual(result.artifacts.map(item => item.sourcePath), [ordinary.path]);
  assert.partialDeepStrictEqual(result, { status: 'PARTIAL', failedFiles: 1 });
  for (const text of [result.index, download.mock.calls[0].arguments[1]]) assert.match(text, /status=PARTIAL/);
});

test('cancelled reconstruction, aborted directory writes and failed downloads never publish completion', async t => {
  const controller = new AbortController();
  const rebuildFileAsync = t.mock.fn((rows, options) => {
    controller.abort();
    return sentences.rebuildFileAsync(rows, options);
  });
  await assert.rejects(publish(files, id => byId[id], { signal: controller.signal,
    sentences: { ...sentences, rebuildFileAsync }, directoryHandle: { getDirectoryHandle: assert.fail } }), { name: 'AbortError' });
  assert.equal(rebuildFileAsync.mock.callCount(), 1);
  const writing = new AbortController();
  const calls = [];
  const writer = { write: () => writing.abort(), close: assert.fail, abort: () => calls.push('abort') };
  const directoryHandle = { getDirectoryHandle() { return this; }, getFileHandle(name) {
    calls.push(name);
    return { createWritable: () => writer };
  } };
  await assert.rejects(publish([ordinary], single, { signal: writing.signal, directoryHandle }), { name: 'AbortError' });
  assert.deepEqual(calls, ['one_review.txt', 'abort']);
  const progress = [];
  const download = async () => { throw new Error('download failed'); };
  await assert.rejects(publish([ordinary], single, { download, onProgress: event => progress.push(event.phase) }), /download failed/);
  assert.ok(!progress.includes('done'));
});

test('equal leaf source under a different key in another part cannot supply its translation', async () => {
  const root = {
    id: 101, key: 'root.__template__', original: 'A ⟦Leaf:01⟧.', translation: '一个⟦Leaf:01⟧。',
    context: '完整句子：A Another.\n包含叶子：\n⟦Leaf:01⟧ = Another\nTemplate members: [{"key":"target","original":"Another"}]',
  };
  const target = { id: 102, key: 'target', original: 'Another', translation: '',
    context: 'Template owners: [{"key":"root.__template__","original":"A ⟦Leaf:01⟧."}]' };
  const unrelated = { id: 103, key: 'other', original: 'Another', translation: '不能借译' };
  const result = await reviewExport.buildExport(files, {
    41: [root], 42: [target, unrelated],
  }, sentences);
  assert.equal(result.artifacts[0].text, 'A Another.\n一个Another。\n\nAnother\n不能借译\n');
});

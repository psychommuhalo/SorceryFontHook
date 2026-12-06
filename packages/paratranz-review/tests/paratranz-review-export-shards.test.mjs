import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import test from 'node:test';

const require = createRequire(import.meta.url);
const reviewExport = require('../userscript/48-export.js');
const sentences = require('../userscript/30-sentences.js');
const part = (id, number) => ({ id, path: `Sorcery2/Sorcery2.csv.__ptpart-${String(number).padStart(3, '0')}-of-002.json` });
const fixture = JSON.parse(readFileSync(new URL('../../../tests/fixtures/paratranz-r170-review.json', import.meta.url), 'utf8'))[0];

function splitFixture() {
  const rows = fixture.rows.map((row, index) => ({ ...row, id: 100 + index }));
  return { rows, files: [part(41, 1), part(42, 2)], byId: { 41: rows.slice(0, 1), 42: rows.slice(1) } };
}

test('real S2 root and nested leaves split across transport parts export exactly the unsplit sentence', async () => {
  const { rows, files, byId } = splitFixture();
  const expected = await reviewExport.buildExport([{ id: 40, path: 'Sorcery2/Sorcery2.csv.json' }], { 40: rows }, sentences);
  const result = await reviewExport.buildExport(files, byId, sentences);
  assert.deepEqual(result.artifacts, expected.artifacts);
  assert.equal(result.sentences, 1);
  assert.match(result.artifacts[0].text, /隐隐作痛/);
  assert.match(result.artifacts[0].text, /糟糕透顶/);
});

test('async export fetches parts once and reassembles before publishing in numeric part order', async () => {
  const { rows, files, byId } = splitFixture();
  const expected = await reviewExport.buildExport([{ id: 40, path: 'Sorcery2/Sorcery2.csv.json' }], { 40: rows }, sentences);
  const requests = [];
  const downloads = [];
  const result = await reviewExport.exportAll({
    api: { token: 'test-only', files: async () => files.slice().reverse(), fileStrings: async id => {
      requests.push(id);
      await new Promise(resolve => setTimeout(resolve, id === 41 ? 4 : 1));
      return byId[id];
    } },
    sentences, download: (name, text) => downloads.push({ name, text }),
  });
  assert.deepEqual(requests.slice().sort((a, b) => a - b), [41, 42]);
  assert.deepEqual(result.artifacts, expected.artifacts);
  assert.equal(result.fetchedFiles, 2);
  assert.equal(downloads.length, 1);
});

test('logical reconstruction positions keep exact physical identities and isolate duplicate key/source', async () => {
  const files = [part(41, 1), part(42, 2)];
  const byId = {
    41: [{ id: 101, fileId: 41, key: 'duplicate', original: 'Another', translation: '第一', rowIndex: 0 }],
    42: [{ id: 102, fileId: 42, key: 'duplicate', original: 'Another', translation: '', rowIndex: 0 }],
  };
  const snapshot = JSON.stringify(byId);
  let captured;
  const result = await reviewExport.buildExport(files, byId, {
    ...sentences,
    rebuildFile(rows, options) { captured = rows; return sentences.rebuildFile(rows, options); },
  });
  assert.equal(result.artifacts[0].text, 'Another\n第一\n\nAnother\n');
  assert.equal(JSON.stringify(byId), snapshot, 'API rows are not mutated');
  assert.deepEqual(captured.map(row => [row.id, row.fileId, row.__fileId, row.__file, row.__physicalRowIndex]), [
    [101, 41, 41, files[0].path, 0], [102, 42, 42, files[1].path, 0],
  ]);
});

test('failed part withholds the entire logical artifact and clearly marks remaining export PARTIAL', async () => {
  const { files, byId } = splitFixture();
  let downloaded = '';
  const result = await reviewExport.exportAll({
    api: { token: 'test-only', files: async () => [...files, { id: 50, path: 'ordinary.json' }],
      fileStrings: async id => { if (id === 42) throw new Error('part missing'); return id === 50 ? [{ key: 'ordinary', original: 'Visible', translation: '可见' }] : byId[id]; } },
    sentences, download: (_name, text) => { downloaded = text; },
  });
  assert.deepEqual(result.artifacts.map(item => item.sourcePath), ['ordinary.json']);
  assert.equal(result.status, 'PARTIAL');
  assert.match(result.index, /status=PARTIAL/);
  assert.match(downloaded, /status=PARTIAL/);
  assert.equal(result.failedFiles, 1);
});

test('malformed file payload counts as a failure instead of pretending to be an empty complete file', async () => {
  await assert.rejects(reviewExport.exportAll({
    api: { token: 'test-only', files: async () => [{ id: 1, path: 'bad.json' }], fileStrings: async () => ({ error: 'not rows' }) },
    sentences, download() { assert.fail('a wholly failed export must not publish a download'); },
  }), error => {
    assert.match(error.message, /PARTIAL/);
    assert.equal(error.result.failedFiles, 1);
    assert.equal(error.result.status, 'PARTIAL');
    return true;
  });
});

test('malformed inventory is rejected before publishing an empty complete export', async () => {
  await assert.rejects(reviewExport.exportAll({
    api: { token: 'test-only', files: async () => ({ error: 'not files' }), fileStrings() { assert.fail('no files'); } },
    sentences, download() { assert.fail('malformed inventory cannot publish'); },
  }), /文件列表/);
});

test('conflicting part inventory is rejected before fetching or publishing', async () => {
  await assert.rejects(reviewExport.exportAll({
    api: { token: 'test-only', files: async () => [part(41, 1), part(42, 1)],
      fileStrings() { assert.fail('invalid inventory must not be fetched'); } },
    sentences, download() { assert.fail('invalid inventory must not be published'); },
  }), /分片编号冲突/);
});

test('a surviving part set may retain pre-merge of-N names without requiring absent obsolete files', async () => {
  const files = [part(41, 1)];
  const result = await reviewExport.buildExport(files, { 41: [{ id: 101, key: 'one', original: 'Only survivor', translation: '唯一' }] }, sentences);
  assert.equal(result.artifacts[0].text, 'Only survivor\n唯一\n');
});

test('cancellation during part reconstruction publishes neither directory files nor download', async () => {
  const { files, byId } = splitFixture();
  const controller = new AbortController();
  let rebuilds = 0;
  await assert.rejects(reviewExport.exportAll({
    api: { token: 'test-only', files: async () => files, fileStrings: async id => byId[id] },
    sentences: { ...sentences, async rebuildFileAsync(rows, options) {
      rebuilds += 1; controller.abort();
      return sentences.rebuildFileAsync(rows, options);
    } },
    signal: controller.signal,
    directoryHandle: { getDirectoryHandle() { assert.fail('cancelled reconstruction cannot publish'); } },
    download() { assert.fail('cancelled reconstruction cannot publish'); },
  }), error => error.name === 'AbortError');
  assert.equal(rebuilds, 1);
});

test('cancellation during a directory write aborts the writer before closing or publishing index', async () => {
  const controller = new AbortController();
  const calls = [];
  const directory = {
    async getDirectoryHandle() { return this; },
    async getFileHandle(name) {
      calls.push(name);
      return { async createWritable() { return {
        async write() { controller.abort(); },
        async close() { assert.fail('cancelled file must not commit'); },
        async abort() { calls.push('abort'); },
      }; } };
    },
  };
  await assert.rejects(reviewExport.exportAll({
    api: { token: 'test-only', files: async () => [{ id: 1, path: 'one.json' }],
      fileStrings: async () => [{ key: 'one', original: 'One', translation: '一' }] },
    sentences, signal: controller.signal, directoryHandle: directory,
  }), error => error.name === 'AbortError');
  assert.deepEqual(calls, ['one_review.txt', 'abort']);
});

test('an asynchronous publication failure cannot report successful completion', async () => {
  const progress = [];
  await assert.rejects(reviewExport.exportAll({
    api: { token: 'test-only', files: async () => [{ id: 1, path: 'one.json' }],
      fileStrings: async () => [{ key: 'one', original: 'One', translation: '一' }] },
    sentences, download: async () => { throw new Error('download failed'); },
    onProgress: event => progress.push(event),
  }), /download failed/);
  assert.equal(progress.some(event => event.phase === 'done'), false);
});

test('equal leaf source under a different key in another part cannot supply its translation', async () => {
  const root = {
    id: 101, key: 'root.__template__', original: 'A ⟦Leaf:01⟧.', translation: '一个⟦Leaf:01⟧。',
    context: '完整句子：A Another.\n包含叶子：\n⟦Leaf:01⟧ = Another\nTemplate members: [{"key":"target","original":"Another"}]',
  };
  const target = { id: 102, key: 'target', original: 'Another', translation: '',
    context: 'Template owners: [{"key":"root.__template__","original":"A ⟦Leaf:01⟧."}]' };
  const unrelated = { id: 103, key: 'other', original: 'Another', translation: '不能借译' };
  const result = await reviewExport.buildExport([part(41, 1), part(42, 2)], {
    41: [root], 42: [target, unrelated],
  }, sentences);
  assert.equal(result.artifacts[0].text, 'A Another.\n一个Another。\n\nAnother\n不能借译\n');
});

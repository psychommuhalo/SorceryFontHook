import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import reviewExport from '../userscript/48-export.js';
import sentenceRebuild from '../userscript/30-sentences.js';
import { Document } from './fixtures/assignment-document.mjs';

const inventory = paths => paths.map((path, i) => ({ id: i + 1, path }));
const line = (original, translation = '') => ({ original, translation, stage: translation ? 2 : 0 });
function publish(paths, fileStrings, options) {
  const api = { token: 'saved', files: async () => inventory(paths), fileStrings };
  return reviewExport.exportAll({ api, sentences: sentenceRebuild, download() {}, ...options });
}

test('merged paths keep inventory order, escaped newlines and an index published last', async t => {
  const paths = ['Sorcery2/empty.csv', 'Sorcery1/story.csv.json', 'Sorcery1/story.csv.json'];
  const rows = { 1: [line('Skeleton')], 2: [line('A\ncomplete sentence.', '完整\n句子。')], 3: [line('Another line', '另一行')] };
  const result = await reviewExport.buildExport(inventory(paths), rows, sentenceRebuild);
  const index = 'files=2 sentences=3\nSorcery2/empty.csv\t1\nSorcery1/story.csv.json\t2\n';
  const expected = [['Sorcery2/empty_review.txt', 'Skeleton\n'],
    ['Sorcery1/story.csv_review.txt', 'A\\ncomplete sentence.\n完整\\n句子。\n\nAnother line\n另一行\n']];
  assert.partialDeepStrictEqual(result, { files: 2, outputFiles: 2, sentences: 3, index });
  assert.deepEqual(result.artifacts.map(file => [file.path, file.text]), expected);
  assert.equal(result.artifacts[1].count, 2);
  const writes = [];
  const directoryHandle = {
    prefix: '',
    getDirectoryHandle(name) { return { ...this, prefix: this.prefix + name + '/' }; },
    getFileHandle(name) {
      const write = text => writes.push([this.prefix + name, text]);
      return { createWritable: () => ({ write, close() {} }) };
    },
  };
  const progress = [];
  const read = t.mock.fn(async id => rows[id]);
  const published = await publish(paths, read, { directoryHandle, outputDirectoryName: 'review', onProgress: event => progress.push(event) });
  assert.partialDeepStrictEqual(published, { mode: 'directory', inventoryFiles: 3, fetchedFiles: 3 });
  assert.deepEqual(read.mock.calls.map(call => call.arguments[0]).sort(), [1, 2, 3]);
  assert.deepEqual(writes, [...expected, ['index.txt', index]].map(([path, text]) => ['review/' + path, text]));
  assert.ok(progress.some(event => event.phase === 'file' && event.current === event.total));
  assert.equal(progress.at(-1).phase, 'done');
});

test('aggregate download preserves the complete text and waits for an explicit second click', async t => {
  const download = t.mock.fn();
  const result = await publish(['a.csv'], async () => [line('A', '甲')], { download });
  assert.equal(result.mode, 'download');
  assert.equal(download.mock.callCount(), 1);
  const [name, text] = download.mock.calls[0].arguments;
  assert.equal(name, 'Sorcery-ParaTranz-完整句中英对照.txt');
  assert.equal(text, 'files=1 sentences=1\na.csv\t1\n\n===== a_review.txt =====\nA\n甲\n');
  const document = new Document();
  document.createElement = () => ({ dataset: {}, click: assert.fail });
  const anchor = reviewExport.createDownloadLink(document, { Blob, URL: { createObjectURL: () => 'blob:review' } }, name, text);
  assert.partialDeepStrictEqual(anchor, { href: 'blob:review', download: name, textContent: '点击下载汇总 TXT' });
  assert.deepEqual(document.body.children, [anchor]);
});

test('pairs use complete views including empty targets', () => {
  const rows = [line('wrong', '错误'), line('also wrong', '错误')];
  const completeSentenceView = row => row === rows[0] ? { english: 'Hello', chinese: '你好' } : { english: 'Source only', chinese: '' };
  assert.deepEqual(reviewExport.pairsOf(rows, { completeSentenceView }), [['Hello', '你好'], ['Source only', 'Source only']]);
});

test('escaped markup and rootless rows export once in physical order', async () => {
  const context = '完整句子：Nothing translated yet. The next line.';
  const rows = [
    { ...line('<t> & <br> greeting', '你好 & 再见'), key: 'entity', context: '完整句子：&lt;t&gt; &amp; &lt;br&gt; greeting' },
    { ...line('Nothing translated yet.'), key: 'first', context }, { ...line('The next line.', '下一行。'), key: 'next', context },
  ];
  const result = await reviewExport.buildExport(inventory(['story.json']), { 1: rows }, sentenceRebuild);
  assert.equal(result.sentences, 3);
  assert.equal(result.artifacts[0].text, '<t> & <br> greeting\n你好 & 再见\n\nNothing translated yet.\n\nThe next line.\n下一行。\n');
});

test('bounded export releases rows, skips empty files and reports partial failures in inventory order', async () => {
  const paths = Array.from({ length: 14 }, (_, i) => 'inventory-' + (14 - i) + '.json');
  const progress = [];
  const live = new Set();
  let active = 0;
  let peak = 0;
  const result = await publish(paths, async (id, { signal }) => {
    assert.ok(!signal || signal instanceof AbortSignal);
    peak = Math.max(peak, ++active);
    await new Promise(resolve => setTimeout(resolve, id % 3));
    active--;
    if (id === 3) throw new Error('simulated network failure');
    if (id === 4) return [];
    const rows = [line('source-' + id, id % 2 ? '译-' + id : '')];
    live.add(rows);
    return rows;
  }, { onProgress: event => progress.push(event), sentences: { ...sentenceRebuild, async rebuildFileAsync(rows, options) {
    assert.equal(options.timeBudgetMs, 8);
    assert.ok(live.size <= 6);
    if (rows.length) assert.ok(live.delete(rows));
    return sentenceRebuild.rebuildFile(rows);
  } } });
  assert.ok(peak > 1 && peak <= 6);
  assert.equal(live.size, 0);
  assert.deepEqual(result.artifacts.map(a => a.sourcePath), paths.filter((_, i) => i !== 2 && i !== 3));
  assert.equal(result.artifacts[1].text, 'source-2\n');
  assert.partialDeepStrictEqual(result, { fetchedFiles: 13, failedFiles: 1 });
  assert.deepEqual(result.failures, [{ index: 2, id: 3, path: paths[2], message: 'simulated network failure' }]);
  assert.ok(progress.some(event => event.phase === 'error' && event.file === paths[2]));

  assert.equal(progress.at(-1).phase, 'done');
  assert.match(progress.at(-1).message, /1 个失败/);
});

for (const phase of ['before', 'during']) {
  test('abort ' + phase + ' export stops progress and publication', async () => {
    const controller = new AbortController();
    const progress = [];
    if (phase === 'before') controller.abort();
    const paths = Array.from({ length: 8 }, (_, i) => i + '.json');
    await assert.rejects(publish(paths, async (id, { signal }) => {
      await new Promise(resolve => setTimeout(resolve, id === 1 ? 1 : 10));
      if (id === 1) controller.abort();
      signal.throwIfAborted();
      return [line(String(id))];
    }, { signal: controller.signal, download: assert.fail, onProgress: value => progress.push(value) }), { name: 'AbortError' });
    const count = progress.length;
    await new Promise(resolve => setTimeout(resolve, 20));
    assert.equal(progress.length, count);
  });
}

test('real duplicate text remains isolated by file, key, and rowIndex during all-file export', async () => {
  const url = new URL('../../tests/fixtures/paratranz_real_key_collisions.json', import.meta.url);
  const { nestedLeafCollision } = JSON.parse(readFileSync(url));
  const files = [{ id: 45, path: 'Sorcery1/Sorcery1_Localization.csv.json' },
    { id: 87, path: 'Sorcery1/FightScenes/roach-pig_extract.csv.json' }, { id: 112, path: 'Sorcery2/FightScenes/sprite_pixie_extract.csv.json' }];
  const rows = new Map(files.map(({ id }) => [id, nestedLeafCollision.filter(row => row.fileId === id)]));
  const { artifacts } = await reviewExport.buildExport(files, rows, sentenceRebuild);
  assert.deepEqual(artifacts.map(item => item.sourcePath), files.map(file => file.path));
  assert.match(artifacts[0].text, /“\{再来\|试着再来\}一个回合。”/);
  assert.deepEqual(artifacts.slice(1).map(item => item.text), ['Another\n又是一记\n', 'Another\n']);
});

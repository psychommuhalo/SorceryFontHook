import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import test from 'node:test';

const require = createRequire(import.meta.url);
const reviewExport = require('../userscript/48-export.js');
const sentenceRebuild = require('../userscript/30-sentences.js');

test('buildExport matches the Python review text and index semantics', async () => {
  const files = [
    { id: 2, path: 'Sorcery2/empty.csv' },
    { id: 1, path: 'Sorcery1/story.csv.json' },
  ];
  const rowsById = {
    1: [{ fileId: 1 }],
    2: [{ fileId: 2 }],
  };
  const sentences = {
    rebuildFile(rows, file) {
      if (file.path.includes('empty')) return [{ source: 'Skeleton', translation: '' }];
      return [
        { source: 'A\ncomplete sentence.', translation: '完整\n句子。' },
        { source: 'Another line', translation: '另一行' },
      ];
    },
    completeSentenceView(sentence) {
      return { english: sentence.source, chinese: sentence.translation };
    },
  };

  const result = await reviewExport.buildExport(files, rowsById, sentences);
  assert.equal(result.files, 2);
  assert.equal(result.outputFiles, 2);
  assert.equal(result.sentences, 3);
  assert.equal(result.artifacts[0].path, 'Sorcery2/empty_review.txt');
  assert.equal(result.artifacts[0].text, 'Skeleton\n');
  assert.equal(result.artifacts[1].path, 'Sorcery1/story.csv_review.txt');
  assert.equal(result.artifacts[1].text, 'A\\ncomplete sentence.\n完整\\n句子。\n\nAnother line\n另一行\n');
  assert.equal(result.index, 'files=2 sentences=3\nSorcery2/empty.csv\t1\nSorcery1/story.csv.json\t2\n');
});

test('exportAll fetches every file once, writes a directory tree, and reports progress', async () => {
  const requests = [];
  const progress = [];
  const writes = new Map();
  const api = {
    token: 'saved-token',
    files: async () => [{ id: 9, path: 'common/spellbook.csv' }],
    fileStrings: async id => { requests.push(id); return [{ original: 'Spell', translation: '法术', stage: 2 }]; },
  };
  const sentences = {
    async rebuildFileAsync(rows) { return [{ source: rows[0].original, translation: rows[0].translation }]; },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  };
  const directoryHandle = {
    async getDirectoryHandle(name) { return { ...this, prefix: `${this.prefix || ''}${name}/` }; },
    async getFileHandle(name) {
      const path = `${this.prefix || ''}${name}`;
      return { async createWritable() { return { async write(text) { writes.set(path, text); }, async close() {} }; } };
    },
  };

  const result = await reviewExport.exportAll({ api, sentences, directoryHandle, outputDirectoryName: 'review-export', onProgress: value => progress.push(value) });
  assert.deepEqual(requests, [9]);
  assert.equal(result.mode, 'directory');
  assert.equal(writes.get('review-export/common/spellbook_review.txt'), 'Spell\n法术\n');
  assert.equal(writes.get('review-export/index.txt'), 'files=1 sentences=1\ncommon/spellbook.csv\t1\n');
  assert.equal([...writes.keys()].at(-1), 'review-export/index.txt', 'index is the completion marker and is written last');
  assert.equal(result.inventoryFiles, 1);
  assert.equal(result.fetchedFiles, 1);
  assert.ok(progress.some(value => value.phase === 'file' && value.current === 1 && value.total === 1));
  assert.equal(progress.at(-1).phase, 'done');
});

test('manifest merges duplicate source paths in the original file-list order', async () => {
  const files = [
    { id: 1, path: '模版句测试/z.csv' },
    { id: 2, path: 'a.csv' },
    { id: 3, path: 'a.csv' },
  ];
  const result = await reviewExport.buildExport(files, {
    1: [{ value: '中' }], 2: [{ value: '甲' }], 3: [{ value: '乙' }],
  }, {
    rebuildFile(rows) { return [{ source: rows[0].value, translation: `译${rows[0].value}` }]; },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  });
  assert.deepEqual(result.artifacts.map(item => item.sourcePath), ['模版句测试/z.csv', 'a.csv']);
  assert.equal(result.artifacts[1].count, 2);
  assert.equal(result.index, 'files=2 sentences=3\n模版句测试/z.csv\t1\na.csv\t2\n');
});

test('ptpart files share one reconstruction scope while preserving physical row routes', async () => {
  const files = [
    { id: 41, path: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json' },
    { id: 42, path: 'Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json' },
  ];
  const rowsById = {
    41: [{ original: 'first', translation: '甲' }],
    42: [{ original: 'second', translation: '乙' }],
  };
  const rebuildRoutes = [];
  const result = await reviewExport.buildExport(files, rowsById, {
    rebuildFile(rows, file) {
      rebuildRoutes.push(...rows.map(row => row.__file));
      assert.equal(file.path, '', 'cross-part reconstruction cannot filter to one physical file');
      return rows.map(row => ({ source: row.original, translation: row.translation }));
    },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  });
  assert.deepEqual(rebuildRoutes, [
    'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json',
    'Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json',
  ]);
  assert.deepEqual(result.artifacts.map(item => item.sourcePath), ['Sorcery2/Sorcery2.csv.json']);
  assert.equal(result.artifacts[0].count, 2);
  assert.equal(result.artifacts[0].text, 'first\n甲\n\nsecond\n乙\n');
});

test('exportAll falls back to one aggregate download and cancellation stops later requests', async () => {
  const downloads = [];
  const api = {
    token: 'saved-token',
    files: async () => [{ id: 1, name: 'a.csv' }],
    fileStrings: async () => [{ original: 'A', translation: '甲', stage: 2 }],
  };
  const sentences = {
    async rebuildFileAsync() { return [{ source: 'A', translation: '甲' }]; },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  };
  const result = await reviewExport.exportAll({
    api,
    sentences,
    download: (name, text) => downloads.push([name, text]),
  });
  assert.equal(result.mode, 'download');
  assert.equal(downloads.length, 1);
  assert.equal(downloads[0][0], 'Sorcery-ParaTranz-完整句中英对照.txt');
  assert.match(downloads[0][1], /^files=1 sentences=1\na\.csv\t1\n\n===== a_review\.txt =====\nA\n甲\n$/);

  const controller = new AbortController();
  controller.abort();
  await assert.rejects(
    reviewExport.exportAll({ api, sentences, signal: controller.signal, download() {} }),
    error => error?.name === 'AbortError',
  );
});

test('fallback creates a persistent real download link for a second user click', () => {
  const children = [];
  const document = {
    createElement() {
      return { click() { this.clicked = true; }, remove() {}, dataset: {} };
    },
    body: { appendChild(node) { children.push(node); } },
  };
  const windowLike = {
    Blob: class Blob { constructor(parts) { this.parts = parts; } },
    URL: { createObjectURL: () => 'blob:review-export' },
  };
  const anchor = reviewExport.createDownloadLink(document, windowLike, 'review.txt', 'body');
  assert.equal(anchor.href, 'blob:review-export');
  assert.equal(anchor.download, 'review.txt');
  assert.equal(anchor.textContent, '点击下载汇总 TXT');
  assert.equal(anchor.clicked, undefined, 'download waits for an explicit second user click');
  assert.deepEqual(children, [anchor]);
});

test('pairs use only the shared complete-sentence view and fall back to source for an empty target', () => {
  const misleading = [
    { source: 'wrong source', translation: '错误译文' },
    { source: 'also wrong', translation: '也错误' },
  ];
  const views = new Map([
    [misleading[0], { english: 'Rebuilt English', chinese: '重建中文' }],
    [misleading[1], { english: 'Source only', chinese: '' }],
  ]);
  assert.deepEqual(
    reviewExport.pairsOf(misleading, { completeSentenceView: sentence => views.get(sentence) }),
    [['Rebuilt English', '重建中文'], ['Source only', 'Source only']],
  );
});

test('export preserves translated rows when ParaTranz escapes source markup in context metadata', async () => {
  const rows = [
    {
      key: 's2.entity-context',
      original: '<t> & <br> greeting',
      translation: '你好 & 再见',
      stage: 3,
      context: '完整句子：&lt;t&gt; &amp; &lt;br&gt; greeting',
    },
  ];
  const result = await reviewExport.buildExport(
    [{ id: 1, path: 'Sorcery2/Sorcery2.csv.json' }],
    { 1: rows },
    sentenceRebuild,
  );
  assert.equal(result.artifacts[0].text,
    '<t> & <br> greeting\n你好 & 再见\n');
});

test('export uses the live sentence rebuild contract for reordered and partially translated templates', async () => {
  const rows = [
    {
      id: 501, key: 'aching.__body_template__', rowIndex: 0,
      original: '⟦TheAchingInYour:01⟧ ⟦Empty:02⟧ ⟦Belly:03⟧ ⟦GnawsAtYouWith:04⟧.',
      translation: '⟦TheAchingInYour:01⟧ ⟦GnawsAtYouWith:04⟧ ⟦Belly:03⟧ ⟦Empty:02⟧。', stage: 2,
      context: [
        'Source expression: ⟦TheAchingInYour:01⟧ ⟦Empty:02⟧ ⟦Belly:03⟧ ⟦GnawsAtYouWith:04⟧.',
        'Slots:',
        '⟦TheAchingInYour:01⟧ = the aching in your',
        '⟦Empty:02⟧ = empty',
        '⟦Belly:03⟧ = belly',
        '⟦GnawsAtYouWith:04⟧ = gnaws at you with',
      ].join('\n'),
    },
    { id: 502, key: 'aching.01', rowIndex: 1, original: 'the aching in your', translation: '你腹中的疼痛', stage: 2 },
    { id: 503, key: 'aching.02', rowIndex: 2, original: 'empty', translation: '空荡荡的', stage: 2 },
    { id: 504, key: 'aching.03', rowIndex: 3, original: 'belly', translation: '肚子', stage: 2 },
    { id: 505, key: 'aching.04', rowIndex: 4, original: 'gnaws at you with', translation: '啃噬着你', stage: 2 },
    {
      id: 506, key: 'partial.__body_template__', rowIndex: 5,
      original: 'A ⟦Move:01⟧ then ⟦Mood:02⟧.', translation: '先⟦Move:01⟧，然后⟦Mood:02⟧。', stage: 2,
      context: 'Source expression: A ⟦Move:01⟧ then ⟦Mood:02⟧.\nSlots:\n⟦Move:01⟧ = {turn|wait}\n⟦Mood:02⟧ = {quietly|boldly}',
    },
    { id: 507, key: 'partial.turn', rowIndex: 6, original: 'turn', translation: '转身', stage: 2 },
    { id: 508, key: 'partial.wait', rowIndex: 7, original: 'wait', translation: '', stage: 0 },
    { id: 509, key: 'partial.quietly', rowIndex: 8, original: 'quietly', translation: '悄悄地', stage: 2 },
    { id: 510, key: 'partial.boldly', rowIndex: 9, original: 'boldly', translation: '', stage: 0 },
  ];
  for (const [owner, members] of [[rows[0], rows.slice(1, 5)], [rows[5], rows.slice(6)]]) {
    owner.context += '\nTemplate members: ' + JSON.stringify(members.map(({ key, original }) => ({ key, original })));
  }

  const current = sentenceRebuild.rebuildFile(rows);
  const result = await reviewExport.buildExport(
    [{ id: 45, path: 'Sorcery1/Sorcery1_Localization.csv.json' }],
    new Map([[45, rows]]),
    sentenceRebuild,
  );

  assert.equal(result.sentences, current.length);
  assert.match(result.artifacts[0].text, /你腹中的疼痛啃噬着你肚子空荡荡的。/);
  assert.match(result.artifacts[0].text, /先\{转身\|wait\}，然后\{悄悄地\|boldly\}。/);
  assert.ok(
    result.artifacts[0].text.indexOf('你腹中的疼痛') < result.artifacts[0].text.indexOf('先{转身|wait}'),
    'file-local row order follows key + file + rowIndex occurrence order',
  );
});

test('full export keeps rootless rows separate and emits untranslated text once', async () => {
  const context = '完整句子：Nothing translated yet. The next line.';
  const rows = [
    { id: 700, key: 'plain.untranslated', fileId: 45, rowIndex: 17,
      original: 'Nothing translated yet.', translation: '', stage: 0, context },
    { id: 701, key: 'plain.translated', fileId: 45, rowIndex: 18,
      original: 'The next line.', translation: '下一行。', stage: 2, context },
  ];
  const result = await reviewExport.buildExport(
    [{ id: 45, path: 'Sorcery1/Sorcery1_Localization.csv.json' }],
    { 45: rows },
    sentenceRebuild,
  );

  assert.equal(result.files, 1);
  assert.equal(result.sentences, 2);
  assert.equal(result.artifacts[0].text, 'Nothing translated yet.\n\nThe next line.\n下一行。\n');
});

test('exportAll uses bounded concurrency, preserves inventory order, and does not retain all row arrays before rebuilding', async () => {
  const fileCount = 14;
  let active = 0;
  let maxActive = 0;
  let rebuilt = 0;
  const liveRows = new Set();
  const api = {
    token: 'saved-token',
    files: async () => Array.from({ length: fileCount }, (_, index) => ({
      id: index + 1,
      path: `inventory-${String(fileCount - index).padStart(2, '0')}.json`,
    })),
    async fileStrings(id, options) {
      assert.ok(options.signal === undefined || options.signal instanceof AbortSignal);
      active += 1;
      maxActive = Math.max(maxActive, active);
      await new Promise(resolve => setTimeout(resolve, id % 3));
      active -= 1;
      const rows = [{ id, original: `source-${id}`, translation: id % 2 ? `译-${id}` : '' }];
      liveRows.add(rows);
      return rows;
    },
  };
  const sentences = {
    async rebuildFileAsync(rows, options) {
      assert.equal(options.timeBudgetMs, 8);
      rebuilt += 1;
      assert.ok(liveRows.size <= 6, 'only bounded worker-local row arrays may remain live');
      liveRows.delete(rows);
      return rows.map(row => ({ source: row.original, translation: row.translation }));
    },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  };

  const result = await reviewExport.exportAll({ api, sentences, download() {} });
  assert.ok(maxActive > 1, `expected concurrent requests, observed ${maxActive}`);
  assert.ok(maxActive <= 6, `expected concurrency at most 6, observed ${maxActive}`);
  assert.equal(rebuilt, fileCount);
  assert.equal(liveRows.size, 0);
  assert.deepEqual(
    result.artifacts.map(artifact => artifact.sourcePath),
    Array.from({ length: fileCount }, (_, index) => `inventory-${String(fileCount - index).padStart(2, '0')}.json`),
  );
  assert.equal(result.artifacts[1].text, 'source-2\n', 'untranslated ordinary rows remain source-only');
});

test('one failed file is reported while other files continue exporting', async () => {
  const progress = [];
  const api = {
    token: 'saved-token',
    files: async () => [
      { id: 1, path: 'first.json' },
      { id: 2, path: 'broken.json' },
      { id: 3, path: 'last.json' },
    ],
    async fileStrings(id) {
      if (id === 2) throw new Error('simulated network failure');
      return [{ original: `source-${id}`, translation: `译-${id}` }];
    },
  };
  const sentences = {
    async rebuildFileAsync(rows) { return rows.map(row => ({ source: row.original, translation: row.translation })); },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  };

  const result = await reviewExport.exportAll({ api, sentences, download() {}, onProgress: value => progress.push(value) });
  assert.deepEqual(result.artifacts.map(artifact => artifact.sourcePath), ['first.json', 'last.json']);
  assert.equal(result.fetchedFiles, 2);
  assert.equal(result.failedFiles, 1);
  assert.deepEqual(result.failures, [{ index: 1, id: 2, path: 'broken.json', message: 'simulated network failure' }]);
  assert.ok(progress.some(value => value.phase === 'error' && value.file === 'broken.json'));
  assert.equal(progress.at(-1).phase, 'done');
  assert.match(progress.at(-1).message, /1 个失败/);
});

test('empty data files produce no TXT while every file with visible source does', async () => {
  const api = {
    token: 'saved-token',
    files: async () => [
      { id: 1, path: 'empty.json' },
      { id: 2, path: 'visible.json' },
    ],
    async fileStrings(id) {
      return id === 1 ? [] : [{ original: 'Visible but untranslated', translation: '' }];
    },
  };
  const sentences = {
    async rebuildFileAsync(rows) { return rows.map(row => ({ source: row.original, translation: row.translation })); },
    completeSentenceView(sentence) { return { english: sentence.source, chinese: sentence.translation }; },
  };
  const result = await reviewExport.exportAll({ api, sentences, download() {} });
  assert.deepEqual(result.artifacts.map(artifact => artifact.sourcePath), ['visible.json']);
  assert.equal(result.artifacts[0].text, 'Visible but untranslated\n');
});

test('cancellation stops stale progress and prevents output publication', async () => {
  const controller = new AbortController();
  const progress = [];
  let downloads = 0;
  const api = {
    token: 'saved-token',
    files: async () => Array.from({ length: 8 }, (_, index) => ({ id: index + 1, path: `${index + 1}.json` })),
    async fileStrings(id, { signal }) {
      await new Promise(resolve => setTimeout(resolve, id === 1 ? 1 : 10));
      if (id === 1) controller.abort();
      if (signal.aborted) throw Object.assign(new Error('aborted'), { name: 'AbortError' });
      return [{ original: String(id), translation: '' }];
    },
  };
  const sentences = {
    async rebuildFileAsync(rows) { return rows; },
    completeSentenceView(sentence) { return { english: sentence.original, chinese: sentence.translation }; },
  };
  await assert.rejects(
    reviewExport.exportAll({
      api,
      sentences,
      signal: controller.signal,
      download() { downloads += 1; },
      onProgress(value) { progress.push(value); },
    }),
    error => error?.name === 'AbortError',
  );
  const countAtRejection = progress.length;
  await new Promise(resolve => setTimeout(resolve, 20));
  assert.equal(progress.length, countAtRejection, 'settled workers do not emit stale progress');
  assert.equal(downloads, 0);
});

test('real duplicate text remains isolated by file, key, and rowIndex during all-file export', async () => {
  const fixture = JSON.parse(readFileSync(
    new URL('../../tests/fixtures/paratranz_real_key_collisions.json', import.meta.url),
    'utf8',
  ));
  const rows = fixture.nestedLeafCollision;
  const files = [
    { id: 45, path: 'Sorcery1/Sorcery1_Localization.csv.json' },
    { id: 87, path: 'Sorcery1/FightScenes/roach-pig_extract.csv.json' },
    { id: 112, path: 'Sorcery2/FightScenes/sprite_pixie_extract.csv.json' },
  ];
  const rowsById = new Map(files.map(file => [file.id, rows.filter(row => row.fileId === file.id)]));

  const result = await reviewExport.buildExport(files, rowsById, sentenceRebuild);
  const bySource = new Map(result.artifacts.map(artifact => [artifact.sourcePath, artifact.text]));
  assert.match(bySource.get('Sorcery1/Sorcery1_Localization.csv.json'), /“\{再来\|试着再来\}一个回合。”/);
  assert.equal(bySource.get('Sorcery1/FightScenes/roach-pig_extract.csv.json'), 'Another\n又是一记\n');
  assert.equal(bySource.get('Sorcery2/FightScenes/sprite_pixie_extract.csv.json'), 'Another\n');
});

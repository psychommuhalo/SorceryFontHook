import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import test from 'node:test';

const require = createRequire(import.meta.url);
const { copyAnchoredSentence, normalizeSmartPaste, reverseMapInput } = require('../userscript/49-writeback.js');

function fixture() {
  const row = (id, key, original, translation) => ({ id, key, original, translation, __fileId: 1, __rowIndex: id });
  const first = '⟦First:01⟧';
  const second = '⟦Second:01⟧';
  const inner = '⟦Inner:01⟧';
  const root = row(1, 'scene.__template__', 'Begin ' + first + second, '开头' + first + second);
  const child = row(2, 'scene.0.__template__', 'Then ' + inner, '子句' + inner);
  const leaf = row(3, 'scene.0.0', 'Same', '相同');
  const other = row(4, 'scene.1.0', 'Same', '相同');
  const identical = row(5, 'scene.0.1', 'Same', '相同');
  const text = (value, metadata) => ({ type: 'text', value, ...metadata });
  const sequence = (children, metadata) => ({ type: 'sequence', children, ...metadata });
  const choice = (...options) => ({ type: 'choice', options: options.map(option => sequence(option)) });
  const slot = (ownerRow, slotToken, slotIndex, content) => sequence([content], { ownerRow, slotToken, slotIndex });
  const chinese = sequence([
    text('开头'),
    slot(root, first, 0, choice([
      sequence([text('子句'), slot(child, inner, 0, choice([
        text(leaf.translation, { row: leaf, occurrence: 0 }),
      ], [text(identical.translation, { row: identical, occurrence: 0 })]))], { ownerRow: child }),
    ], [text('[保留]')])),
    slot(root, second, 1, choice([text(other.translation, { row: other, occurrence: 0 })], [])),
  ], { ownerRow: root });
  const rows = [root, child, leaf, other, identical];
  const sentence = { row: root, rows, kind: 'template', version: 1, sentenceAST: { english: chinese, chinese } };
  return { sentence, rows, first, second, inner };
}

test('numbered clipboard text round trips into the exact nested owner and duplicate-text rows', () => {
  const { sentence, rows, first, second, inner } = fixture();
  const copy = copyAnchoredSentence(sentence);
  assert.equal(copy, '开头{#1 {{#2 子句{#3 {{#4 相同}|{#5 相同}}}}|[保留]}}{#6 {{#7 相同}|}}');
  const unchanged = reverseMapInput(sentence, rows, copy, 'complete');
  assert.equal(unchanged.ok, true, JSON.stringify(unchanged.diagnostics));
  assert.deepEqual(unchanged.updates, []);
  const pasted = '｛#6 ｛｛#7 另一个｝｜｝｝新开头\r\n\r\n｛#1 ｛｛#2 改子句｛#3 ｛｛#5 后叶｝｜｛#4 前叶｝｝｝｝｜[保留]｝｝';
  const result = reverseMapInput(sentence, rows, pasted, 'complete');
  assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
  assert.deepEqual(Object.fromEntries(result.updates.map(update => [update.id, update.translation])), {
    1: second + '新开头<br><br>' + first, 2: '改子句' + inner, 3: '前叶', 4: '另一个', 5: '后叶',
  });
});

test('the same per-sentence anchor verification rejects incomplete and foreign batch rows', () => {
  const { sentence, rows } = fixture();
  const copy = copyAnchoredSentence(sentence);
  for (const input of [
    copy.replace('{#4 相同}', '相同'),
    copy.replace('#4 ', '#5 '),
    copy.replace('#4 ', '#99 '),
    copy.replace('#4 ', '#04 '),
    copy.replace('[保留]', '[改变]'),
    copy.replace('#4 ', '#TEMP ').replace('#7 ', '#4 ').replace('#TEMP ', '#7 '),
  ]) {
    const result = reverseMapInput(sentence, rows, input, 'complete');
    assert.equal(result.ok, false, input);
    assert.deepEqual(result.updates, []);
  }
  const rejected = reverseMapInput(sentence, rows.filter(row => row.id !== 3), copy, 'complete');
  assert.equal(rejected.ok, false);
  assert.deepEqual(rejected.updates, []);
  const noMarkers = reverseMapInput(sentence, rows, '开头{{子句{相同|相同}}|[保留]}{相同|}', 'complete', {
    requireAnchors: true,
  });
  assert.equal(noMarkers.ok, false);
  assert.equal(noMarkers.diagnostics[0].code, 'invalid-anchor');
});

test('unnumbered clipboard text keeps its exact owners when unchanged unique slots are reordered', () => {
  const { sentence, rows, first, second } = fixture();
  const plain = '先{相同|}后{子句{相同|相同}|[保留]}';
  const result = reverseMapInput(sentence, rows, plain, 'complete');
  assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [[1, '先' + second + '后' + first]]);
});

test('warm row lookup still rejects a changed middle occurrence in the same rows array', () => {
  const { sentence, rows } = fixture();
  const copy = copyAnchoredSentence(sentence);
  assert.equal(reverseMapInput(sentence, rows, copy, 'complete').ok, true);
  rows[2] = { ...rows[3] };
  assert.equal(reverseMapInput(sentence, rows, copy, 'complete').ok, false);
});

test('clipboard normalization keeps single newlines and canonicalizes paragraph breaks', () => {
  assert.equal(normalizeSmartPaste('甲\r\n乙\r\n\r\n｛丙｜丁｝'), '甲\n乙<br><br>{丙|丁}');
});

const batchImport = require('../userscript/48-batch-import.js');
const routes = require('../userscript/25-routes.js');
const sentences = require('../userscript/30-sentences.js');
const writeback = require('../userscript/49-writeback.js');
const exporter = require('../userscript/48-export.js');

test('AIPE TXT links each sentence to its own project and physical file and isolates invalid entries', async () => {
  const files = [{ id: 9, name: 'a.json' }, { id: 10, name: 'b.json' }];
  const input = {
    9: [{ id: 71, key: 'first', original: 'Yes', translation: '好', stage: 1 }],
    10: [{ id: 72, key: 'first', original: 'Yes', translation: '可以', stage: 1 }],
  };
  const original = structuredClone(input);
  const result = await exporter.buildExport(files, input, sentences, { projectId: 13, aipe: batchImport });
  assert.equal(result.aipe.path, 'Sorcery-ParaTranz-带模板序列完整句.txt');
  assert.equal(result.aipe.text, '[13:9:71] 好\n[13:10:72] 可以\n');
  const edited = result.aipe.text.replace('好', '很好').replace('可以', '行');
  assert.match(edited, /\[13:9:71\] 很好/);
  assert.match(edited, /\[13:10:72\] 行/);
  const api = { files: async () => files, fileStrings: id => input[id] };
  const deps = { api, routes, sentences, writeback };
  const preview = await batchImport.preview(edited + '[19:9:71] 其他项目\n[13:10:71] 错文件\n格式损坏', 13, deps);
  assert.deepEqual(preview.updates.map(edit => [edit.row.id, edit.translation]), [[71, '很好'], [72, '行']]);
  assert.equal(preview.accepted, 2);
  assert.equal(preview.errors.length, 3);
  assert.deepEqual((await batchImport.preview(edited + edited, 13, deps)).updates, []);
  assert.deepEqual(input, original);
});

test('batch preview blocks damaged nested anchors before generating any draft for the sentence', async () => {
  const { rows, sentence } = fixture();
  const api = { files: async () => [{ id: 1, name: 'scene.json' }], fileStrings: () => rows };
  const deps = { api, routes, writeback, sentences: { ...sentences, rebuildCurrent: () => sentence } };
  const line = batchImport.record(sentence, 42, 1).replace('#4 相同', '#4 新句');
  const valid = await batchImport.preview(line, 42, deps);
  assert.deepEqual(valid.updates.map(edit => [edit.row.id, edit.translation]), [[3, '新句']]);
  const damaged = await batchImport.preview(line.replace('#5 ', ''), 42, deps);
  assert.equal(damaged.errors.length, 1);
  assert.deepEqual(damaged.updates, []);
});

test('leaf-only edits still require consistent copies of a repeated physical row', () => {
  const { sentence, rows } = fixture();
  const branches = sentence.sentenceAST.chinese.children[1].children[0].options;
  const repeated = branches[0].children[0].children[1].children[0].options;
  repeated[1].children[0].row = rows[2];
  const copy = copyAnchoredSentence(sentence);
  const first = copy.replace('#4 相同', '#4 合并');
  const conflict = reverseMapInput(sentence, rows, first);
  assert.equal(conflict.ok, false);
  assert.deepEqual(conflict.updates, []);
  const consistent = reverseMapInput(sentence, rows, first.replace('#5 相同', '#5 合并'));
  assert.equal(consistent.ok, true);
  assert.deepEqual(consistent.updates.map(edit => [edit.row.id, edit.translation]), [[3, '合并']]);
});

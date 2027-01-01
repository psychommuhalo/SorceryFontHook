import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import path from 'node:path';
import { performance } from 'node:perf_hooks';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import routes from '../userscript/25-routes.js';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';
import writeback from '../userscript/49-writeback.js';
import panel from '../userscript/50-ui-panel.js';

test('10,000 canonical rows stay within the index, selection and edit budgets', t => {
  const { buildFastIndex, rebuildCurrent, patchRowTranslation, completeSentenceView } = sentences;
  const rows = [];
  for (let group = 0; group < 5_000; group += 1) {
    const key = `story.scene${group}`;
    const pointer = `/story/scene${group}`;
    const root = { id: 2 * group + 1, key: `${key}.__body_template__`,
      original: 'You ⟦Action:01⟧.', translation: '你⟦Action:01⟧。', stage: 2 };
    const leaf = { id: root.id + 1, key: group >= 4998 ? 'story.wait' : key + '.wait', original: 'wait', translation: '等候', stage: 2 };
    const ref = ({ key, original }, source_pointer) => JSON.stringify([{ key, original, source_pointer }]);
    root.context = ['Source expression: ' + root.original, 'Slots:', '⟦Action:01⟧ = wait',
      'Source pointer: ' + pointer, 'Template members: ' + ref(leaf, pointer + '/0')].join('\n');
    leaf.context = 'Source pointer: ' + pointer + '/0\nTemplate owners: ' + ref(root, pointer);

    rows.push(root, leaf);
  }

  const [otherRoot, peer, root, leaf] = rows.slice(-4);
  const read = t.mock.fn(() => '稍等');
  Object.defineProperty(peer, 'translation', { get: read });
  const start = performance.now();
  const fastIndex = buildFastIndex(rows);
  const built = performance.now();
  const select = row => rebuildCurrent(rows, row, { fastIndex });
  const before = select({ ...leaf });
  const selected = performance.now();
  assert.equal(before.row.id, root.id);
  assert.deepEqual(before.rows.map(row => row.id).sort(), [root.id, leaf.id].sort());
  assert.equal(completeSentenceView(before).chinese, '你等候。');
  assert.equal(read.mock.callCount(), 0);
  assert.equal(select(peer).row.id, otherRoot.id);
  assert.equal(completeSentenceView(select(peer)).chinese, '你稍等。');
  const previousReads = read.mock.callCount();
  const edit = performance.now();
  const patched = patchRowTranslation(fastIndex, leaf, '等一会儿');
  const after = select(leaf);
  const elapsed = performance.now() - edit;
  assert.ok(patched && leaf.translation === '等一会儿');
  assert.equal(read.mock.callCount(), previousReads);
  assert.equal(completeSentenceView(select(peer)).chinese, '你稍等。');
  assert.equal(completeSentenceView(after).chinese, '你等一会儿。');
  for (const [name, ms, limit] of [['index', built - start, 80], ['select', selected - built, 40], ['edit', elapsed, 5]]) {
    assert.ok(ms < limit, name + ' took ' + ms.toFixed(2) + ' ms');
  }
});

async function measure(t, label, budget, count, run) {
  const samples = [];
  for (let i = 0; i < count; i++) {
    const start = performance.now();
    await run();
    samples.push(performance.now() - start);
  }
  const median = samples.sort((a, b) => a - b)[Math.floor(count / 2)];
  t.diagnostic(label + ' median ' + median.toFixed(2) + ' ms');
  if (process.env.SFH_H10_STRICT_PERF === '1') assert.ok(median < budget, label);
}

test('default file-group preparation handles 25,000 rows within the annotation budget', async t => {
  const source = Array.from({ length: 25_000 }, (_, id) => ({ id, key: 'row.' + id, original: 'Sample text', translation: '样例', stage: 2 }));
  await measure(t, '25,000 rows', 30, 5, async () => {
    const rows = await routes.loadFileGroup({}, 1, source, [{ id: 1, name: 'sorcery.json' }]);
    assert.equal(rows.length, source.length);
    assert.equal(rows.at(-1).__rowIndex, source.length - 1);
  });
});

const corpusOverride = process.env.SFH_H_CORPUS_ROOT;
const corpusPath = corpusOverride ?? fileURLToPath(new URL('../../utf8/模版句/', import.meta.url));
const shardNames = [1, 2].map(part => `Sorcery2/Sorcery2.csv.__ptpart-00${part}-of-002.json`);
const hasShards = shardNames.every(name => existsSync(path.join(corpusPath, name)));

test('Sorcery2 shard loading, highlighting and warm AIPE edits meet interactive budgets',
  { skip: !corpusOverride && !hasShards ? 'checkout has no Sorcery2 shards' : false }, async t => {
    const inventory = shardNames.map((name, index) => ({ id: index + 1, name }));
    let inputRowCount = 0;
    const payloads = shardNames.map((name, part) => {
      const input = JSON.parse(readFileSync(path.join(corpusPath, name), 'utf8').replace(/^\uFEFF/, ''));
      inputRowCount += input.length;
      for (const [index, row] of input.entries()) row.id = (part + 1) * 100_000 + index;
      return JSON.stringify(input);
    });
    const api = { fileStrings: async id => JSON.parse(payloads[id - 1]) };
    let rows, fastIndex;
    const select = row => sentences.rebuildCurrent(rows, row, { fastIndex });
    function highlight(sentence, row) {
      const options = panel.flowSentenceOptions(sentence, sentences.completeSentenceView(sentence));
      const model = flow.buildModel({ ...options, mode: 'chinese' });
      const hit = sentences.flowTargetForRow(sentence, row, model, sentence.rows, 'chinese');
      assert.ok(hit.paths.length);
      assert.equal(hit.row.id, row.id);
    }
    await measure(t, 'Sorcery2 decode, index and highlight', 300, 5, async () => {
      rows = await routes.loadFileGroup(api, 1, api.fileStrings(1), inventory);
      fastIndex = sentences.buildFastIndex(rows);
      highlight(select(rows[0]), rows[0]);
    });
    payloads.length = 0;
    assert.ok(inputRowCount >= 24_847);
    assert.equal(rows.length, inputRowCount);
    for (const [key, size] of [['progress_fight.0-6', 130], ['spell_goes_wrong.1-3', 133]]) {
      const row = rows.find(item => item.key === 's2.buildingBlocks.' + key + '.root.__body_template__');
      const first = select(row);
      assert.equal(first.rows.length, size);
      const leaf = first.rows.findLast(item => item !== first.row && !sentences.isTemplateRow(item));
      const selected = rows.find(item => item.id === leaf.id);
      warmEdits(t, key, rows, row, () => select(row));
      await measure(t, key + ' reconstruct and highlight', 25, 9, () => {
        fastIndex.rendered.delete(row);
        highlight(select(row), selected);
      });
    }
  });

function warmEdits(t, key, rows, row, select) {
  const sentence = select();
  assert.ok(sentence.sentenceAST?.chinese, key + ' must exercise the occurrence-bound AST');
  const copy = writeback.copyAnchoredSentence(sentence);
  assert.match(copy, /\{#[1-9]\d* /);
  const plain = sentences.completeSentenceView(sentence).chinese;
  const [, anchor, leafText] = copy.match(/(\{#[1-9]\d* )([^{}⟦⟧|\[\]\n]+)(?=\})/) || [];
  assert.ok(anchor && leafText, key + ' must contain an editable leaf');
  const edits = [
    ['unnumbered skeleton', n => '校订' + n + '。' + plain],
    ['AIPE leaf', n => copy.replace(anchor + leafText + '}', anchor + leafText + '｜校订' + n + '}')],
  ];
  for (const [label, edit] of edits) {
    const timings = [];
    const inputs = Array.from({ length: 50 }, (_, index) => edit(index));
    for (const [iteration, input] of inputs.entries()) {
      const start = performance.now();
      const result = writeback.reverseMapInput(select(), rows, input, 'complete');
      const elapsed = performance.now() - start;
      assert.equal(result.ok, true, key + ' ' + label + ' ' + JSON.stringify(result.diagnostics));
      assert.equal(result.updates.length, 1, key + ' ' + label);
      const [update] = result.updates;
      const skeleton = label === 'unnumbered skeleton';
      assert.equal(update.row === row, skeleton);
      assert.ok(skeleton ? update.translation.startsWith('校订' + iteration + '。') : update.translation.endsWith('|校订' + iteration));
      if (iteration >= 10) timings.push(elapsed);
    }
    timings.sort((left, right) => left - right);
    const p95 = timings[Math.ceil(timings.length * 0.95) - 1];
    t.diagnostic(key + ' ' + label + ' p95 ' + p95.toFixed(3) + ' ms');
    assert.ok(p95 < 2, key + ' ' + label + ' p95 ' + p95.toFixed(3) + ' ms (budget <2 ms)');
  }
}

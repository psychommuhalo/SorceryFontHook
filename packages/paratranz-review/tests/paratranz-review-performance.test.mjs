import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';
import { performance } from 'node:perf_hooks';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';
import routes from '../userscript/25-routes.js';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';
import panel from '../userscript/50-ui-panel.js';

test('10,000 canonical rows stay within the index, selection and edit budgets', () => {
  const { buildFastIndex, rebuildCurrent, patchRowTranslation, completeSentenceView } = sentences;
  const rows = [];
  for (let group = 0; group < 5_000; group += 1) {
    const key = `story.scene${group}`;
    const pointer = `/story/scene${group}`;
    const root = { id: 2 * group + 1, key: `${key}.__body_template__`,
      original: 'You ⟦Action:01⟧.', translation: '你⟦Action:01⟧。', stage: 2 };
    const leaf = { id: root.id + 1, key: `${key}.wait`, original: 'wait', translation: '等候', stage: 2 };
    root.context = [
      `Source expression: ${root.original}`,
      'Slots:', '⟦Action:01⟧ = wait',
      `Source pointer: ${pointer}`,
      `Template members: ${JSON.stringify([{ key: leaf.key, original: leaf.original, source_pointer: `${pointer}/0` }])}`,
    ].join('\n');
    leaf.context = [
      `Source pointer: ${pointer}/0`,
      `Template owners: ${JSON.stringify([{ key: root.key, original: root.original, source_pointer: pointer }])}`,
    ].join('\n');
    rows.push(root, leaf);
  }

  const root = rows.at(-2);
  const leaf = rows.at(-1);
  let started = performance.now();
  const fastIndex = buildFastIndex(rows);
  const indexMs = performance.now() - started;
  const options = { fastIndex };
  started = performance.now();
  const before = rebuildCurrent(rows, leaf, options);
  const rebuildMs = performance.now() - started;
  assert.equal(before?.row.id, root.id);
  assert.equal(completeSentenceView(before).chinese, '你等候。');

  started = performance.now();
  const patched = patchRowTranslation(fastIndex, leaf, '等一会儿');
  const after = rebuildCurrent(rows, leaf, options);
  const editMs = performance.now() - started;
  assert.equal(patched, true);
  assert.equal(completeSentenceView(after).chinese, '你等一会儿。');
  assert.ok(indexMs < 80, `buildFastIndex took ${indexMs.toFixed(2)}ms (budget <80ms)`);
  assert.ok(rebuildMs < 40, `rebuildCurrent took ${rebuildMs.toFixed(2)}ms (budget <40ms)`);
  assert.ok(editMs < 5, `patch and rebuild took ${editMs.toFixed(2)}ms (budget <5ms)`);
});

const median = samples => [...samples].sort((left, right) => left - right)[Math.floor(samples.length / 2)];
const targetBudgets = process.env.SFH_H10_STRICT_PERF === '1';

function reportBudget(t, label, samples, budget) {
  const measured = median(samples);
  t.diagnostic(`${label} ${samples.map(value => value.toFixed(2)).join(', ')} ms, median ${measured.toFixed(2)} ms`);
  if (targetBudgets) assert.ok(measured < budget, `${label} median ${measured.toFixed(2)} ms (budget <${budget} ms)`);
}

test('default file-group preparation handles 25,000 rows within the annotation budget', async t => {
  const source = Array.from({ length: 25_000 }, (_, id) => ({
    id, key: `row.${id}`, original: 'Sample text', translation: '样例', stage: 2,
  }));
  const files = [{ id: 1, name: 'sorcery.json' }];
  const samples = [];
  for (let run = 0; run < 5; run++) {
    const started = performance.now();
    const rows = await routes.loadFileGroup({}, 1, source, files);
    samples.push(performance.now() - started);
    assert.equal(rows.length, source.length);
    assert.equal(rows.at(-1).__rowIndex, source.length - 1);
  }
  reportBudget(t, '25,000 rows', samples, 30);
});

const corpusOverride = process.env.SFH_H_CORPUS_ROOT;
const corpusPath = corpusOverride ?? fileURLToPath(new URL('../../../utf8/模版句/', import.meta.url));
const shardNames = [1, 2].map(part => `Sorcery2/Sorcery2.csv.__ptpart-00${part}-of-002.json`);
const hasShards = shardNames.every(name => existsSync(path.join(corpusPath, name)));

test('Sorcery2 shard preparation and large-sentence highlighting stay within the interactive budgets',
  { skip: !corpusOverride && !hasShards ? 'checkout has no Sorcery2 shards' : false }, async t => {
    const inventory = shardNames.map((name, index) => ({ id: index + 1, name }));
    let inputRowCount = 0;
    const payloads = shardNames.map((name, part) => {
      const input = JSON.parse(readFileSync(path.join(corpusPath, name), 'utf8').replace(/^\uFEFF/, ''));
      inputRowCount += input.length;
      return JSON.stringify(input.map((row, index) => ({ ...row, id: (part + 1) * 100_000 + index })));
    });
    const decode = id => JSON.parse(payloads[id - 1]);
    const api = { fileStrings: async id => decode(id) };
    const startGroup = () => routes.loadFileGroup(api, 1, api.fileStrings(1), inventory);
    const modelOf = (sentence, graph = flow) => graph.buildModel({
      ...panel.flowSentenceOptions(sentence, sentences.completeSentenceView(sentence)), mode: 'chinese',
    });
    const select = (rows, row, fastIndex) => sentences.rebuildCurrent(rows, row, { fastIndex });
    const highlight = (sentence, row, model) => sentences.flowTargetForRow(sentence, row, model, sentence.rows, 'chinese');
    const loadSamples = [];
    let rows;
    for (let run = 0; run < 5; run++) {
      const started = performance.now();
      rows = await startGroup();
      const index = sentences.buildFastIndex(rows);
      const first = select(rows, rows[0], index);
      const model = modelOf(first);
      assert.ok(highlight(first, rows[0], model)?.paths.length);
      loadSamples.push(performance.now() - started);
    }
    assert.ok(inputRowCount >= 24_847);
    assert.equal(rows.length, inputRowCount);
    reportBudget(t, 'Sorcery2 local JSON decode, index and first flow model', loadSamples, 300);

    // Count real child builds without adding instrumentation to the release bundle.
    const flowSource = readFileSync(new URL('../userscript/40-flow.js', import.meta.url), 'utf8');
    const signature = /function templateTopology\([^\n]+\) \{\r?\n/;
    assert.ok(signature.test(flowSource), 'locate topology entry for call counting');
    const topologyRows = [];
    const sandbox = { module: { exports: {} }, Map,
      require: createRequire(new URL('../userscript/40-flow.js', import.meta.url)),
      countTopology: options => topologyRows.push(options.row?.key) };
    vm.runInNewContext(flowSource.replace(signature, '$&    countTopology(options);\n'), sandbox);
    const index = sentences.buildFastIndex(rows);
    for (const [key, size] of [['progress_fight.0-6', 117], ['spell_goes_wrong.1-3', 115]]) {
      const row = rows.find(item => item.key === `s2.buildingBlocks.${key}.root.__body_template__`);
      const first = select(rows, row, index);
      assert.equal(first.rows.length, size);
      const leaf = first.rows.findLast(item => item !== first.row && !sentences.isTemplateRow(item));
      const selected = rows.find(item => item.id === leaf.id);
      const samples = [];
      for (let run = 0; run < 9; run++) {
        index.rendered.delete(row);
        const started = performance.now();
        const sentence = select(rows, row, index);
        const model = modelOf(sentence);
        const hit = highlight(sentence, selected, model);
        samples.push(performance.now() - started);
        assert.equal(hit?.row.id, leaf.id);
        assert.ok(hit.paths.length);
      }
      reportBudget(t, `${key} reconstruct, build model and highlight`, samples, 25);
      if (size === 117) {
        topologyRows.length = 0;
        modelOf(select(rows, row, index), sandbox.module.exports);
        const children = topologyRows.slice(1);
        assert.ok(children.length > 0 && children.length <= 27, `child topology builds: ${children.length}`);
        assert.equal(new Set(children).size, children.length);
        t.diagnostic(`${key} child topology builds ${children.length}`);
      }
    }
  });

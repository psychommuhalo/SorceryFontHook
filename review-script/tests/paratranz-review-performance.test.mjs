import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createRequire } from 'node:module';
import { performance } from 'node:perf_hooks';
import test from 'node:test';
import core from '../userscript/15-core.js';
import routes from '../userscript/25-routes.js';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';

const route = 'Sorcery2/Sorcery2.csv.json';
const shardPaths = [1, 2].map(part => 'Sorcery2/Sorcery2.csv.__ptpart-00' + part + '-of-002.json');
const fightRoot = 's2.buildingBlocks.progress_fight.0-6.root.__body_template__';
const spellRoot = 's2.buildingBlocks.spell_goes_wrong.1-3.root.__body_template__';
const samples = [[fightRoot, 117, spellRoot], [spellRoot, 115, fightRoot]];
const require = createRequire(import.meta.url);

function checkBudget(t, failures, label, durations, limit) {
  const median = durations.sort((a, b) => a - b)[Math.floor(durations.length / 2)];
  const result = label + ' median ' + median.toFixed(3) + ' ms';
  t.diagnostic(result);
  if (!(median < limit)) failures.push(result + ' (budget <' + limit + ' ms)');
}

test('real Sorcery2 shards index and rebuild with selected-row highlighting', async t => {
  const failures = [];
  const deltaPath = require.resolve('../userscript/28-topology-delta.js');
  const loadDurations = [];
  let delta;
  for (let run = 0; run < 7; run++) {
    // Each sample measures the first load from a fresh module instance.
    delete require.cache[deltaPath];
    require(deltaPath);
    const { topologyDelta } = globalThis.SorceryParaTranz;
    const started = performance.now();
    delta = await topologyDelta.load();
    loadDurations.push(performance.now() - started);
    assert.equal(delta.v, 3);
    assert.ok(delta.d[route]?.[fightRoot]?.length);
    assert.ok(delta.d[route]?.[spellRoot]?.length);
  }
  checkBudget(t, failures, 'topologyDelta.load first call', loadDurations, 30);

  const shards = shardPaths.map(path => {
    const url = new URL('../../utf8/模版句/' + path, import.meta.url);
    return JSON.parse(readFileSync(url, 'utf8').replace(/^\uFEFF/, ''));
  });
  assert.deepEqual(shards.map(shard => shard.length), [19501, 5391]);
  const rows = shards.flat();
  for (let i = 0; i < rows.length; i++) rows[i].id = i + 1;
  assert.equal(rows.length, 24892);
  const indexDurations = [];
  const fileDurations = [];
  let index;
  for (let run = 0; run < 15; run++) {
    let started = performance.now();
    index = routes.indexRows(rows, route);
    indexDurations.push(performance.now() - started);
    assert.equal(index.size, rows.length);

    const rebuilt = new Array(rows.length);
    started = performance.now();
    for (let i = 0; i < rows.length; i++) {
      rebuilt[i] = sentences.buildSentence(route, index, rows[i], delta);
    }
    fileDurations.push(performance.now() - started);
    for (let i = 0; i < rows.length; i++) {
      assert.ok(rebuilt[i].rows.includes(rows[i]), core.rowKey(rows[i]));
    }
  }
  checkBudget(t, failures, 'Sorcery2 index (' + rows.length + ' rows)', indexDurations, 20);
  checkBudget(t, failures, 'Sorcery2 buildSentence (' + rows.length + ' rows)', fileDurations, 35);

  for (const [key, size, otherKey] of samples) {
    const root = index.get(key);
    const first = sentences.buildSentence(route, index, root, delta);
    assert.equal(first.rows.length, size);
    const graphRowIds = new Set(flow.buildGraph(first).nodes.map(node => node.rowId));
    for (const row of first.rows) assert.ok(graphRowIds.has(row.id), core.rowKey(row));
    const target = first.rows.findLast(row => {
      const owner = index.ownerByKey.get(core.rowKey(row));
      return owner && owner !== key;
    });
    assert.strictEqual(index.get(core.rowKey(target)), target);
    const durations = [];
    for (let run = 0; run < 9; run++) {
      const sceneIndex = routes.indexRows(rows, route);
      // Initialize route topology with the other scene before timing this scene's build.
      sentences.buildSentence(route, sceneIndex, sceneIndex.get(otherKey), delta);
      const started = performance.now();
      const sentence = sentences.buildSentence(route, sceneIndex, target, delta);
      const graph = flow.buildGraph(sentence);
      const active = flow.highlight(graph, target.id);
      durations.push(performance.now() - started);
      assert.strictEqual(sentence.rootRow, root);
      assert.equal(sentence.rows.length, size);
      const leaf = graph.nodes.find(node => node.kind === 'leaf' && node.rowId === target.id);
      assert.ok(leaf && active.has(leaf.id) && active.has(leaf.parent) && active.has('root'));
      assert.ok(active.size >= 5);
    }
    checkBudget(t, failures, key + ' (' + size + ' rows)', durations, 1.5);
  }
  assert.deepEqual(failures, []);
});

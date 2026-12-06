import assert from 'node:assert/strict';
import { performance } from 'node:perf_hooks';
import test from 'node:test';
import sentences from '../userscript/30-sentences.js';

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

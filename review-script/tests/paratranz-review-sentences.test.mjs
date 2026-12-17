import assert from 'node:assert/strict';
import test from 'node:test';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const core = require('../userscript/15-core.js');
const routes = require('../userscript/25-routes.js');
const sentences = require('../userscript/30-sentences.js');
const flow = require('../userscript/40-flow.js');

const route = 'Sorcery2/Sorcery2.csv.json';

function indexOf(rows, owners, slots) {
  const ownerByKey = new Map(owners);
  for (const [, values] of slots) {
    for (const [token, children] of values) {
      for (const child of children) {
        const owner = ownerByKey.get(core.rowKey(child));
        child.context += '\n所属模板：' + route + '::' + owner + '\n所属槽位：' + token;
      }
    }
  }
  return routes.indexRows(rows, route);
}

function row(id, key, original, translation = original, stage = 2, context = '') {
  return { id, key, original, translation, stage, context };
}

test('v3 uses the core identity and returns a root sentence for any member', () => {
  const token = '⟦Choice:01⟧';
  const root = row(10, 'scene.__body_template__', 'A ' + token + '.', '甲' + token + '。',
    1, '包含槽位：\n' + token + ' = {one|two}');
  const one = row(11, 'scene.0.then.0', 'one', '一');
  const two = row(12, 'scene.0.else.0', 'two', '二');
  const rows = indexOf([root, one, two], [
    [one.key, root.key], [two.key, root.key],
  ], [[root.key, [[token, [one, two]]]]]);

  const sentence = sentences.buildSentence(route, rows, { ...two });
  assert.equal(sentence.route, route);
  assert.strictEqual(sentence.rootRow, root);
  assert.deepEqual(sentence.rows.map(item => item.id), [10, 11, 12]);
  assert.equal(sentence.parts[0].text, '甲');
  assert.equal(sentence.parts[0].origText, 'A ');
  assert.equal(sentence.parts[1].op, 'cond:1');
  assert.deepEqual(sentence.parts[1].children.map(item => [item.key, item.branchLabel]), [
    [one.key, 'then'], [two.key, 'otherwise'],
  ]);
  assert.deepEqual(sentence.parts[1].leaves, sentence.parts[1].children.map(({ kind, ...item }) => item));
  assert.equal(typeof sentence.parts[1].leaves[0].rowId, 'number');
  assert.equal(core.sameRow(one, { key: one.key, id: String(one.id) }), true);
  assert.equal(core.sameRow(one, { key: one.key, id: 700 }), false);
  assert.equal(core.sameRow(one, two), false);
});

test('translated token order drives parts while slotIndex stays on source order', () => {
  const x = '⟦X:01⟧';
  const y = '⟦Y:02⟧';
  const root = row(1, 'swap.__template__', 'A ' + x + ' B ' + y + ' C',
    '甲' + y + '乙' + x + '丙', 2,
    '包含槽位：\n' + x + ' = {x}\n' + y + ' = {y}');
  const xRow = row(2, 'swap.x.0', 'x', 'X');
  const yRow = row(3, 'swap.y.0', 'y', 'Y');
  const rows = indexOf([root, xRow, yRow], [
    [xRow.key, root.key], [yRow.key, root.key],
  ], [[root.key, [[x, [xRow]], [y, [yRow]]]]]);
  const parts = sentences.buildSentence(route, rows, root, { v: 3, d: {} }).parts;
  assert.deepEqual(parts.map(part => part.kind), ['literal', 'slot', 'literal', 'slot', 'literal']);
  assert.deepEqual(parts.filter(part => part.kind === 'literal').map(part => [part.text, part.origText]), [
    ['甲', 'A '], ['乙', ' B '], ['丙', ' C'],
  ]);
  assert.deepEqual(parts.filter(part => part.kind === 'slot').map(part => [part.token, part.slotIndex]), [
    [y, 1], [x, 0],
  ]);
  root.translation = y + x + '丙';
  const updated = sentences.buildSentence(route, rows, root).parts;
  assert.deepEqual(updated.filter(part => part.kind === 'literal').map(part => [part.text, part.origText]), [
    ['', 'A '], ['', ' B '], ['丙', ' C'],
  ]);
});

test('v3 recursively materialises child templates, including each node rows', () => {
  const outerToken = '⟦Nested:01⟧';
  const innerToken = '⟦Word:01⟧';
  const root = row(1, 'outer.__body_template__', 'R ' + outerToken, '根' + outerToken,
    2, '包含槽位：\n' + outerToken + ' = {child}');
  const child = row(2, 'outer.child.__template__', innerToken, '',
    2, '包含槽位：\n' + innerToken + ' = {a|b}');
  const a = row(3, 'outer.child.a', 'a', '甲');
  const b = row(4, 'outer.child.b', 'b', '乙');
  const rows = indexOf([root, child, a, b], [
    [child.key, root.key], [a.key, root.key], [b.key, root.key],
  ], [
    [root.key, [[outerToken, [child]]]],
    [child.key, [[innerToken, [a, b]]]],
  ]);
  const delta = {
    v: 3,
    d: {
      [route]: {
        [root.key]: [[0, 'seq', ['~child.__template__']]],
        [child.key]: [[0, 'cyc', ['~b', '~a']]],
      },
    },
  };

  const sentence = sentences.buildSentence(route, rows, a, delta);
  assert.equal(sentence.rootRow.key, root.key);
  assert.deepEqual(sentence.rows.map(item => item.key), [root.key, child.key, b.key, a.key]);
  const outer = sentence.parts[1];
  assert.equal(outer.op, 'seq');
  assert.deepEqual(outer.children[0].node.rows.map(item => item.key), [child.key, b.key, a.key]);
  assert.deepEqual(outer.children[0].node.parts[1].children.map(item => item.key), [b.key, a.key]);
  const fromChild = sentences.buildSentence(route, rows, child, delta);
  assert.strictEqual(fromChild.rootRow, root);
  const graph = flow.buildGraph(fromChild);
  const hit = flow.highlight(graph, child.id);
  assert.ok(graph.nodes.some(item => item.rowId === child.id && hit.has(item.id)));
  const detached = { v: 3, d: { [route]: { [root.key]: [[0, 'seq', []]] } } };
  assert.strictEqual(sentences.buildSentence(route, rows, child, detached).rootRow, child);
  assert.strictEqual(sentences.buildSentence(route, rows, child, delta).rootRow, root);
});

test('op-only and ordered deltas preserve context ownership and show live row changes', () => {
  const token = '⟦Action:01⟧';
  const root = row(1, 'root.__body_template__', 'A ' + token, '', -1);
  const a = row(2, 'root.a', 'a', '', -1);
  const b = row(3, 'outside.b', 'b', '', -1);
  const index = indexOf([root, a, b], [[a.key, root.key], [b.key, root.key]], [
    [root.key, [[token, [a, b]]]],
  ]);
  const opOnly = { v: 3, d: { [route]: { [root.key]: [[0, 'rnd']] } } };
  const initial = sentences.buildSentence(route, index, b, opOnly);
  assert.equal(initial.parts[0].text, 'A ');
  assert.equal(initial.parts[1].op, 'rnd');
  assert.deepEqual(initial.parts[1].children.map(child => child.key), [a.key, b.key]);
  a.stage = 2;
  const staged = sentences.buildSentence(route, index, a, opOnly);
  assert.equal(staged.parts[1].children[0].stage, 2);
  root.translation = '甲' + token;
  a.translation = '一';
  const updated = sentences.buildSentence(route, index, a, opOnly);
  assert.equal(updated.parts[0].text, '甲');
  assert.equal(updated.parts[1].leaves[0].translation, '一');
  const ordered = { v: 3, d: { [route]: { [root.key]: [[0, 'seq', [b.key, b.key]]] } } };
  const replaced = sentences.buildSentence(route, index, b, ordered);
  assert.deepEqual(replaced.parts[1].children.map(child => child.key), [b.key, b.key]);
  assert.deepEqual(replaced.rows, [root, b]);
  assert.strictEqual(sentences.buildSentence(route, index, a, ordered).rootRow, a);
  assert.strictEqual(sentences.buildSentence(route, index, a, opOnly).rootRow, root);
  const empty = { v: 3, d: { [route]: { [root.key]: [[0, 'seq', []]] } } };
  assert.deepEqual(sentences.buildSentence(route, index, root, empty).parts[1].children, []);
});

test('deriveOp exposes the v3 operation vocabulary', () => {
  const token = '⟦X:01⟧';
  const make = expression => row(1, 'x.__body_template__', token, token, 1,
    '包含槽位：\n' + token + ' = ' + expression);
  assert.equal(sentences.deriveOp(make('[print_num]'), token), 'tag:print_num');
  assert.equal(sentences.deriveOp(make('{BuildingBlock:print_num}'), token), 'bb:print_num');
  assert.equal(sentences.deriveOp(make('doFuncs'), token), 'doFuncs');
  assert.equal(sentences.deriveOp(make('{a|b}'), token, [row(2, 'x.cyc.0.0', 'a')]), 'cyc');
  assert.equal(sentences.deriveOp(make('{a|b}'), token, [row(2, 'x.rnd.0', 'a')]), 'rnd');
  assert.equal(sentences.deriveOp(make('{a|b}'), token, [row(2, 'x.seq.0', 'a')]), 'seq');
  assert.equal(sentences.deriveOp(make('{a|∅}'), token, [
    row(2, 'x.0.then.0', 'a'), row(3, 'x.0.then.1', 'b'),
  ]), 'cond:2?');
  assert.equal(sentences.deriveOp(make('{{a|∅}|b}'), token, [
    row(2, 'x.0.then.0', 'a'), row(3, 'x.0.else.0', 'b'),
  ]), 'cond:1');
  assert.equal(sentences.deriveOp(make('{BuildingBlock:print_num}'), token, [
    row(2, 'x.0.then.0', 'a'),
  ]), 'bb:print_num');
});

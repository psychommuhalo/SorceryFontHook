import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { existsSync, readFileSync } from 'node:fs';
import path from 'node:path';
import { performance } from 'node:perf_hooks';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const writeback = require('../userscript/49-writeback.js');
const sentences = require('../userscript/30-sentences.js');
const routes = require('../userscript/25-routes.js');

const templateRow = {
  id: 100, key: 'line.__template__', fileId: 7, rowIndex: 0,
  original: 'Before ⟦Optional:01⟧ after ⟦Action:02⟧.',
  translation: '先⟦Action:02⟧，再⟦Optional:01⟧。',
};
const optional = [
  { id: 101, key: 'line.optional.0', fileId: 7, rowIndex: 1, original: 'quietly', translation: '悄悄地' },
  { id: 102, key: 'line.optional.1', fileId: 7, rowIndex: 2, original: 'quietly', translation: '轻声地' },
];
const action = [
  { id: 103, key: 'line.action.0', fileId: 7, rowIndex: 3, original: 'turns', translation: '转身' },
  { id: 104, key: 'line.action.1', fileId: 7, rowIndex: 4, original: 'waits', translation: '等待' },
];
const sentence = {
  kind: 'template', row: templateRow, rows: [templateRow, ...optional, ...action],
  context: {
    sourceExpression: 'Before ⟦Optional:01⟧ after ⟦Action:02⟧.',
    slots: [
      { token: '⟦Optional:01⟧', expression: '{quietly|}' },
      { token: '⟦Action:02⟧', expression: '{turns|waits}' },
    ],
  },
  templateTranslation: templateRow.translation,
  translation: '先{转身|等待}，再{悄悄地|}。',
  slotBindings: [
    { token: '⟦Optional:01⟧', sourceIndex: 0, targetExpression: '{悄悄地|}', rows: optional },
    { token: '⟦Action:02⟧', sourceIndex: 1, targetExpression: '{转身|等待}', rows: action },
  ],
};

test('numbered AIPE keeps literal pipes in the exact physical leaf', () => {
  const row = { id: 1, key: 'aipe.__template__', original: 'Before ⟦Choice:01⟧', translation: '此前⟦Choice:01⟧' };
  const left = { id: 2, key: 'aipe.left', original: 'left | right', translation: '左 | 右' };
  const right = { id: 3, key: 'aipe.right', original: 'other', translation: '另一项' };
  const rows = [row, left, right];
  const seq = (children, fields) => ({ type: 'sequence', children, ...fields });
  const txt = (value, row) => ({ type: 'text', value, row });
  const choice = { type: 'choice', options: [seq([txt(left.translation, left)]), seq([txt(right.translation, right)])] };
  const ast = seq([txt('此前'), seq([choice], { ownerRow: row, slotToken: '⟦Choice:01⟧', slotIndex: 0 })], { ownerRow: row });
  const sentence = { row, rows, kind: 'template', sentenceAST: { english: ast, chinese: ast } };
  const copy = writeback.copyAnchoredSentence(sentence);
  const editedLeaf = copy.replace('左 | 右', '↔｜左 / 右｜中');
  const plan = writeback.reverseMapInput(sentence, rows, editedLeaf, 'complete', { requireAnchors: true });
  assert.equal(plan.ok, true, JSON.stringify(plan.diagnostics));
  assert.deepEqual(plan.updates.map(update => [update.row, update.translation]), [[left, '↔|左 / 右|中']]);
  const structuralEdit = copy.replace('左 | 右', '{左|右}');
  const bad = writeback.reverseMapInput(sentence, rows, structuralEdit, 'complete', { requireAnchors: true });
  assert.equal(bad.ok, false);
  assert.deepEqual(bad.updates, []);
});

test('fallback folds only the AST slice for an unchanged nested slot', () => {
  const first = '⟦Nested:01⟧';
  const second = '⟦Direct:02⟧';
  const row = { id: 1, key: 'fold.__template__', original: 'Before ' + first + second,
    translation: '此前' + first + second };
  const left = { id: 2, key: 'fold.1.0', original: 'left', translation: '左' };
  const right = { id: 3, key: 'fold.1.1', original: 'right', translation: '右' };
  const rows = [row, left, right];
  const seq = (children, fields) => ({ type: 'sequence', children, ...fields });
  const txt = (value, row) => ({ type: 'text', value, row });
  const choice = (...options) => ({ type: 'choice', options: options.map(node => seq([node])) });
  const slot = (slotToken, slotIndex, node) => seq([node], { ownerRow: row, slotToken, slotIndex });
  const nested = choice(choice(txt('[call]'), txt('[fallback]')), txt('[skip]'));
  const ast = seq([txt('此前'), slot(first, 0, nested),
    slot(second, 1, choice(txt(left.translation, left), txt(right.translation, right)))], { ownerRow: row });
  const sentence = { row, rows, kind: 'template', templateTranslation: row.translation,
    sentenceAST: { english: ast, chinese: ast },
    slotBindings: [
      { token: first, sourceIndex: 0, sourceExpression: '{{[call]|[fallback]}|[skip]}', targetExpression: '{stale}',
        ownerBody: row, childBindings: new Map(), rows: [] },
      { token: second, sourceIndex: 1, sourceExpression: '{left|right}', targetExpression: '{左|右}', rows: [left, right] },
    ] };
  const plan = writeback.reverseMapInput(sentence, rows, '此后{{[call]|[fallback]}|[skip]}{左改|右改}', 'complete');
  assert.equal(plan.ok, true, JSON.stringify(plan.diagnostics));
  assert.deepEqual(plan.updates.map(update => [update.row.id, update.translation]), [
    [1, '此后' + first + second], [2, '左改'], [3, '右改'],
  ]);
});

const s2Corpus = process.env.SFH_H_CORPUS_ROOT ?? fileURLToPath(new URL('../../utf8/模版句/', import.meta.url));
const s2Shards = [1, 2].map(part => 'Sorcery2/Sorcery2.csv.__ptpart-00' + part + '-of-002.json');
const hasS2Shards = s2Shards.every(name => existsSync(path.join(s2Corpus, name)));

test('large Sorcery2 sentences map warm indexed edits under 2 ms',
  { skip: !process.env.SFH_H_CORPUS_ROOT && !hasS2Shards && 'checkout has no Sorcery2 shards' }, async t => {
    const files = s2Shards.map((name, index) => ({ name, id: index + 1 }));
    const payloads = s2Shards.map((name, index) =>
      JSON.parse(readFileSync(path.join(s2Corpus, name), 'utf8').replace(/^\uFEFF/, ''))
        .map((row, position) => ({ ...row, id: (index + 1) * 100_000 + position })));
    const api = { fileStrings: async id => payloads[id - 1] };
    const rows = await routes.loadFileGroup(api, 1, api.fileStrings(1), files);
    assert.ok(rows.length >= 24_847);
    const fastIndex = sentences.buildFastIndex(rows);

    for (const [key, members] of [['progress_fight.0-6', 130], ['spell_goes_wrong.1-3', 133]]) {
      const row = rows.find(item => item.key === 's2.buildingBlocks.' + key + '.root.__body_template__');
      const select = () => sentences.rebuildCurrent(rows, row, { fastIndex });
      const sentence = select();
      assert.equal(sentence.rows.length, members);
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
        const inputs = Array.from({ length: 50 }, (_, index) => edit(index));
        const timings = [];
        for (const [iteration, input] of inputs.entries()) {
          const start = performance.now();
          const result = writeback.reverseMapInput(select(), rows, input, 'complete');
          const elapsed = performance.now() - start;
          assert.equal(result.ok, true, key + ' ' + label + ' ' + JSON.stringify(result.diagnostics));
          assert.equal(result.updates.length, 1, key + ' ' + label);
          const [update] = result.updates;
          if (label === 'unnumbered skeleton') {
            assert.equal(update.row, row);
            assert.ok(update.translation.startsWith('校订' + iteration + '。'));
          } else {
            assert.notEqual(update.row, row);
            assert.ok(update.translation.endsWith('|校订' + iteration));
          }
          if (iteration >= 10) timings.push(elapsed);
        }
        timings.sort((left, right) => left - right);
        const p95 = timings[Math.ceil(timings.length * 0.95) - 1];
        t.diagnostic(key + ' ' + label + ' p95 ' + p95.toFixed(3) + ' ms');
        assert.ok(p95 < 2, key + ' ' + label + ' p95 ' + p95.toFixed(3) + ' ms (budget <2 ms)');
      }
    }
  });

test('template mode accepts repeated token occurrences when multiplicities match', () => {
  const row = { id: 200, key: 'repeat.__template__', fileId: 9, rowIndex: 0,
    original: 'A ⟦Same:01⟧ B ⟦Same:01⟧', translation: '甲⟦Same:01⟧乙⟦Same:01⟧' };
  const repeated = { kind: 'template', row, rows: [row],
    context: { sourceExpression: row.original, slots: [
      { token: '⟦Same:01⟧', expression: '{x|y}', slotRef: 'left' },
      { token: '⟦Same:01⟧', expression: '{m|n}', slotRef: 'right' },
    ] }, templateTranslation: row.translation };
  const result = writeback.reverseMapInput(repeated, [row], '⟦Same:01⟧ ⟦Same:01⟧', 'template');
  assert.equal(result.ok, true);
  assert.equal(result.updates[0].id, '200');
});

test('template mode updates only the exact template row and accepts reordered slots', () => {
  const result = writeback.reverseMapInput(
    sentence, [...sentence.rows], '先⟦Action:02⟧，然后⟦Optional:01⟧。', 'template',
  );
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => update.id), ['100']);
  assert.equal(result.updates[0].row, templateRow);
  assert.equal(result.updates[0].translation, '先⟦Action:02⟧，然后⟦Optional:01⟧。');
});

test('reverse-mapping drafts do not inherit review stages from source rows', () => {
  const root = {
    id: 110, key: 'staged.__template__', fileId: 8, rowIndex: 0,
    original: 'Before ⟦Choice:01⟧.', translation: '之前⟦Choice:01⟧。', stage: 3,
  };
  const leaf = {
    id: 111, key: 'staged.choice.0', fileId: 8, rowIndex: 1,
    original: 'quietly', translation: '悄悄地', stage: 2,
  };
  const model = {
    kind: 'template', row: root, rows: [root, leaf],
    context: { sourceExpression: root.original, slots: [
      { token: '⟦Choice:01⟧', expression: '{quietly|}' },
    ] },
    templateTranslation: root.translation,
    slotBindings: [{ token: '⟦Choice:01⟧', sourceIndex: 0,
      targetExpression: '{悄悄地|}', rows: [leaf] }],
  };

  const templateDraft = writeback.reverseMapInput(
    model, model.rows, '改为⟦Choice:01⟧。', 'template',
  );
  assert.equal(templateDraft.ok, true);
  assert.equal(templateDraft.updates.length, 1);
  assert.equal(templateDraft.updates[0].row, root);
  assert.equal(templateDraft.updates[0].stage, '', 'template translation must not carry stage 3');

  const completeDraft = writeback.reverseMapInput(
    model, model.rows, '改为{新的表达|}。', 'complete',
  );
  assert.equal(completeDraft.ok, true);
  assert.deepEqual(completeDraft.updates.map(update => [update.row.id, update.stage]), [
    [110, ''],
    [111, ''],
  ]);
});

test('complete mode maps each slot alternative by slot and occurrence, preserving duplicate identity', () => {
  const result = writeback.reverseMapInput(
    sentence, [...sentence.rows], '先{转身|等待}，再{安静地|}。', 'complete',
  );
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [
    [103, '转身'], [104, '等待'], [101, '安静地'],
  ]);
});

test('fixed text in complete mode belongs to the template row, never a leaf', () => {
  const result = writeback.reverseMapInput(
    sentence, [...sentence.rows], '改为{转身|等待}，再{悄悄地|}。', 'complete',
  );
  assert.equal(result.ok, true);
  assert.equal(result.updates.some(update => update.row === templateRow), true);
  assert.equal(result.updates.some(update => update.row === optional[0] && update.translation === '改为'), false);
});

test('BuildingBlock marker stays root-only when complete text includes its translated fixed literal', () => {
  const root = {
    id: 240, key: 'guard.__template__', fileId: 10, rowIndex: 0,
    original: 'The guard ⟦BuildingBlock:01⟧ sees ⟦Choice:02⟧.',
    translation: '守卫⟦BuildingBlock:01⟧看到⟦Choice:02⟧。',
  };
  const buildingBlock = {
    id: 241, key: 'guard.building-block', fileId: 10, rowIndex: 1,
    original: 'the Ogre', translation: '食人魔',
  };
  const choices = [
    { id: 242, key: 'guard.choice.0', fileId: 10, rowIndex: 2, original: 'strikes', translation: '攻击' },
    { id: 243, key: 'guard.choice.1', fileId: 10, rowIndex: 3, original: 'waits', translation: '等待' },
  ];
  const sentence = {
    kind: 'template', row: root, rows: [root, buildingBlock, ...choices],
    context: { sourceExpression: root.original, slots: [
      { token: '⟦BuildingBlock:01⟧', expression: 'the Ogre' },
      { token: '⟦Choice:02⟧', expression: '{strikes|waits}' },
    ] },
    templateTranslation: root.translation,
    slotBindings: [
      { token: '⟦BuildingBlock:01⟧', sourceIndex: 0, targetExpression: '食人魔', rows: [buildingBlock] },
      { token: '⟦Choice:02⟧', sourceIndex: 1, targetExpression: '{攻击|等待}', rows: choices },
    ],
  };
  const result = writeback.reverseMapInput(
    sentence, sentence.rows, '守卫食人魔看到{猛击|等待}。', 'complete',
  );
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [
    [root.id, '守卫⟦BuildingBlock:01⟧看到⟦Choice:02⟧。'],
    [choices[0].id, '猛击'], [choices[1].id, '等待'],
  ]);
  assert.equal(result.updates.some(update => update.row === buildingBlock), false,
    'a fixed BuildingBlock literal has no independent leaf writeback row');
});

test('template mode maps leaves when a complete choice group is mixed with an opaque token', () => {
  const root = {
    id: 245, key: 'hybrid.__template__', fileId: 10, rowIndex: 0,
    original: 'The guard ⟦BuildingBlock:01⟧ sees ⟦Choice:02⟧.',
    translation: '守卫⟦BuildingBlock:01⟧看到⟦Choice:02⟧。',
  };
  const buildingBlock = {
    id: 246, key: 'hybrid.building-block', fileId: 10, rowIndex: 1,
    original: 'the Ogre', translation: '食人魔',
  };
  const choices = [
    { id: 247, key: 'hybrid.choice.0', fileId: 10, rowIndex: 2, original: 'strikes', translation: '攻击' },
    { id: 248, key: 'hybrid.choice.1', fileId: 10, rowIndex: 3, original: 'waits', translation: '等待' },
  ];
  const model = {
    kind: 'template', row: root, rows: [root, buildingBlock, ...choices],
    context: { sourceExpression: root.original, slots: [
      { token: '⟦BuildingBlock:01⟧', expression: 'the Ogre' },
      { token: '⟦Choice:02⟧', expression: '{strikes|waits}' },
    ] },
    templateTranslation: root.translation,
    slotBindings: [
      { token: '⟦BuildingBlock:01⟧', sourceIndex: 0, targetExpression: '食人魔', rows: [buildingBlock] },
      { token: '⟦Choice:02⟧', sourceIndex: 1, targetExpression: '{攻击|等待}', rows: choices },
    ],
  };
  const result = writeback.reverseMapInput(
    model, model.rows, '守卫⟦BuildingBlock:01⟧看到{猛击|等待}。', 'template',
  );
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [
    [choices[0].id, '猛击'], [choices[1].id, '等待'],
  ]);
  assert.equal(result.updates.some(update => update.row === root), false,
    'an unchanged canonical template row does not create a redundant root update');
});

test('ambiguous or irreversible complete text fails closed with no updates', () => {
  const result = writeback.reverseMapInput(sentence, [...sentence.rows], '先转身，再悄悄地。', 'complete');
  assert.equal(result.ok, false);
  assert.equal(result.updates.length, 0);
  assert.ok(result.diagnostics.some(diagnostic => diagnostic.code === 'ambiguous' || diagnostic.code === 'irreversible'));
});

test('complete root with only fixed or empty slots accepts natural-language writeback', () => {
  const root = { id: 250, key: 'fixed.__template__', fileId: 10, rowIndex: 0,
    original: 'Before ⟦Fixed:01⟧ after ⟦Empty:02⟧.', translation: '之前固定之后。' };
  const sentence = {
    kind: 'template', row: root, rows: [root],
    context: { sourceExpression: root.original, slots: [
      { token: '⟦Fixed:01⟧', expression: 'fixed' },
      { token: '⟦Empty:02⟧', expression: '∅' },
    ] },
    templateTranslation: root.translation,
  };
  const result = writeback.reverseMapInput(sentence, sentence.rows, '改为固定之后。', 'complete');
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [[250, '改为固定之后。']]);
});

test('equal source text shared by unbound slots is ambiguous and produces no partial drafts', () => {
  const sharedRows = [
    templateRow,
    { id: 201, key: 'line.one', fileId: 7, rowIndex: 5, original: 'same', translation: '' },
    { id: 202, key: 'line.two', fileId: 7, rowIndex: 6, original: 'same', translation: '' },
  ];
  const unbound = {
    kind: 'template', row: templateRow, rows: sharedRows,
    context: { slots: [
      { token: '⟦One:01⟧', expression: '{same|}' },
      { token: '⟦Two:02⟧', expression: '{same|}' },
    ] },
    templateTranslation: '⟦One:01⟧⟦Two:02⟧',
  };
  const result = writeback.reverseMapInput(unbound, sharedRows, '{甲|}{乙|}', 'complete');
  assert.equal(result.ok, false);
  assert.deepEqual(result.updates, []);
  assert.equal(result.diagnostics[0].code, 'ambiguous');
  assert.ok(Array.isArray(result.diagnostics[0].assignmentChoices));
  assert.deepEqual(result.diagnostics[0].assignmentChoices.map(choice => choice.groupIndex), [0, 1]);
  assert.ok(result.diagnostics[0].assignmentChoices.every(choice => choice.raw && choice.candidates.length === 2));
});

test('an explicit UI assignment resolves a repeated-shape ambiguity by token identity', () => {
  const rows = [
    { id: 1, key: 'root', fileId: 2, rowIndex: 0, original: '⟦One:01⟧ ⟦Two:02⟧', translation: '⟦One:01⟧ ⟦Two:02⟧' },
    { id: 2, key: 'one.0', fileId: 2, rowIndex: 1, original: 'a', translation: '甲' },
    { id: 3, key: 'two.0', fileId: 2, rowIndex: 2, original: 'b', translation: '乙' },
  ];
  for (const leaf of rows.filter(row => !/\.__(?:body_template|template)__$/.test(row.key))) {
    if (['one.0', 'two.0', 'first.leaf', 'second.leaf', 'intro'].includes(leaf.key)) {
      leaf.context = `Template owners: ${JSON.stringify([{ key: rows[0].key, original: rows[0].original }])}`;
    }
  }
  const sentence = {
    kind: 'template', row: rows[0], rows,
    context: { sourceExpression: rows[0].original, slots: [
      { token: '⟦One:01⟧', expression: '{a}' },
      { token: '⟦Two:02⟧', expression: '{b}' },
    ] },
    templateTranslation: rows[0].translation,
    slotBindings: [
      { token: '⟦One:01⟧', sourceIndex: 0, targetExpression: '{甲}', rows: [rows[1]] },
      { token: '⟦Two:02⟧', sourceIndex: 1, targetExpression: '{乙}', rows: [rows[2]] },
    ],
  };
  const result = writeback.reverseMapInput(sentence, rows, '{新乙} {新甲}', 'complete', {
    assignments: ['⟦Two:02⟧', '⟦One:01⟧'],
  });
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [
    [1, '⟦Two:02⟧ ⟦One:01⟧'], [3, '新乙'], [2, '新甲'],
  ]);
});

test('rows lacking an occurrence index never collide by coerced zero identity', () => {
  const left = { key: 'duplicate', fileId: 3, original: 'same' };
  const right = { key: 'duplicate', fileId: 3, original: 'same' };
  assert.equal(writeback.rowIdentity(left), writeback.rowIdentity(right), 'display identity remains structural when index is missing');
  assert.equal(writeback.sameRow(left, right), false);
});

test('nested duplicate-token ambiguity exposes opaque assignment choices without row identities', () => {
  const rows = [
    { id: 500, key: 'root.__template__', fileId: 20, rowIndex: 0,
      original: '开始⟦Shared:01⟧。', translation: '开始⟦Shared:01⟧。' },
    { id: 501, key: 'owner-a.__body_template__', fileId: 20, rowIndex: 1,
      original: 'A ⟦Inner:01⟧', translation: '甲⟦Inner:01⟧' },
    { id: 502, key: 'owner-b.__body_template__', fileId: 20, rowIndex: 2,
      original: 'B ⟦Inner:01⟧', translation: '乙⟦Inner:01⟧' },
  ];
  const sentence = {
    kind: 'template', row: rows[0], rows,
    context: { sourceExpression: rows[0].original, slots: [
      { token: '⟦Shared:01⟧', expression: '{A ⟦Inner:01⟧|B ⟦Inner:01⟧}' },
    ] },
    templateTranslation: rows[0].translation,
    slotBindings: [{
      token: '⟦Shared:01⟧', sourceIndex: 0,
      targetExpression: '{甲⟦Inner:01⟧|乙⟦Inner:01⟧}', rows: [],
      childBodies: [rows[1], rows[2]],
    }],
  };
  const result = writeback.reverseMapInput(sentence, rows, '开始{新甲|新乙}。', 'complete');
  assert.equal(result.ok, false);
  assert.deepEqual(result.updates, []);
  const choice = result.diagnostics.find(item => item.code === 'ambiguous')?.assignmentChoices?.[0];
  assert.ok(choice, 'nested ambiguity must expose a choice group');
  assert.deepEqual(result.assignmentChoices, [choice], 'the same choices must be available at the result top level');
  assert.equal(choice.candidates.length, 2);
  assert.equal(new Set(choice.candidates.map(candidate => candidate.slotRef)).size, 2);
  assert.equal(new Set(choice.candidates.map(candidate => candidate.candidateRef)).size, 2);
  for (const candidate of choice.candidates) {
    assert.ok(candidate.displayText);
    assert.ok(candidate.slotLabel);
    assert.ok(candidate.ownerPath);
    assert.equal(Object.prototype.hasOwnProperty.call(candidate, 'id'), false);
    assert.equal(Object.prototype.hasOwnProperty.call(candidate, 'key'), false);
    assert.equal(candidate.displayText.includes('owner-a'), false);
    assert.equal(candidate.displayText.includes('owner-b'), false);
  }
});

test('nested branches require and preserve a complete owner permutation', () => {
  const rows = [
    { id: 510, key: 'root.__template__', fileId: 21, rowIndex: 0,
      original: '开始⟦Shared:01⟧。', translation: '开始⟦Shared:01⟧。' },
    { id: 511, key: 'owner-a.__body_template__', fileId: 21, rowIndex: 1,
      original: 'A ⟦Inner:01⟧', translation: '甲⟦Inner:01⟧' },
    { id: 512, key: 'owner-b.__body_template__', fileId: 21, rowIndex: 2,
      original: 'B ⟦Inner:01⟧', translation: '乙⟦Inner:01⟧' },
  ];
  const sentence = {
    kind: 'template', row: rows[0], rows,
    context: { sourceExpression: rows[0].original, slots: [
      { token: '⟦Shared:01⟧', expression: '{A ⟦Inner:01⟧|B ⟦Inner:01⟧}' },
    ] },
    templateTranslation: rows[0].translation,
    slotBindings: [{
      token: '⟦Shared:01⟧', sourceIndex: 0,
      targetExpression: '{甲⟦Inner:01⟧|乙⟦Inner:01⟧}', rows: [],
      childBodies: [rows[1], rows[2]],
    }],
  };
  const ambiguous = writeback.reverseMapInput(sentence, rows, '开始{新甲|新乙}。', 'complete');
  const choice = ambiguous.assignmentChoices[0];
  assert.equal(choice.fullNestedAssignments, true);
  assert.deepEqual(choice.branches.map(branch => branch.branchIndex), [0, 1]);
  const refs = choice.candidates.map(candidate => candidate.candidateRef);
  const map = nestedBranches => writeback.reverseMapInput(sentence, rows, '开始{新甲|新乙}。', 'complete', {
    assignments: [{ parentPath: choice.parentPath, groupIndex: choice.groupIndex, nestedBranches }],
  });
  const result = map([{ branchIndex: 0, candidateRef: refs[1] }, { branchIndex: 1, candidateRef: refs[0] }]);
  assert.equal(result.ok, true);
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [[512, '新甲'], [511, '新乙']]);
  for (const entries of [
    [{ branchIndex: 0, candidateRef: refs[0] }],
    [{ branchIndex: 0, candidateRef: refs[0] }, { branchIndex: 1, candidateRef: refs[0] }],
    [{ branchIndex: 0, candidateRef: refs[0] }, { branchIndex: 0, candidateRef: refs[1] }],
    [{ branchIndex: 0, candidateRef: refs[0] }, { branchIndex: 1, candidateRef: 'unknown' }],
  ]) {
    const rejected = map(entries);
    assert.equal(rejected.ok, false);
    assert.deepEqual(rejected.updates, []);
  }
  const legacy = writeback.reverseMapInput(sentence, rows, '开始{新甲|新乙}。', 'complete', {
    assignments: [{ candidateRef: refs[0] }],
  });
  assert.equal(legacy.ok, false, 'a single selected child must never discard its sibling branch');
  assert.deepEqual(legacy.updates, []);
});

test('duplicate top-level token occurrences use owner paths and opaque slot refs', () => {
  const rows = [
    { id: 520, key: 'root.__template__', fileId: 22, rowIndex: 0,
      original: '⟦Shared:01⟧ ⟦Shared:01⟧', translation: '⟦Shared:01⟧ ⟦Shared:01⟧' },
    { id: 521, key: 'first.leaf', fileId: 22, rowIndex: 1, original: 'same', translation: '' },
    { id: 522, key: 'second.leaf', fileId: 22, rowIndex: 2, original: 'same', translation: '' },
  ];
  for (const leaf of rows.filter(row => !/\.__(?:body_template|template)__$/.test(row.key))) {
    if (['one.0', 'two.0', 'first.leaf', 'second.leaf', 'intro'].includes(leaf.key)) {
      leaf.context = `Template owners: ${JSON.stringify([{ key: rows[0].key, original: rows[0].original }])}`;
    }
  }
  const sentence = {
    kind: 'template', row: rows[0], rows,
    context: { sourceExpression: rows[0].original, slots: [
      { token: '⟦Shared:01⟧', expression: '{same}', ownerPath: 'root/first' },
      { token: '⟦Shared:01⟧', expression: '{same}', ownerPath: 'root/second' },
    ] },
    templateTranslation: rows[0].translation,
    slotBindings: [
      { token: '⟦Shared:01⟧', sourceIndex: 0, ownerPath: 'root/first', targetExpression: '{same}', rows: [rows[1]] },
      { token: '⟦Shared:01⟧', sourceIndex: 1, ownerPath: 'root/second', targetExpression: '{same}', rows: [rows[2]] },
    ],
  };
  const ambiguous = writeback.reverseMapInput(sentence, rows, '{甲}{乙}', 'complete');
  assert.equal(ambiguous.ok, false);
  const choices = ambiguous.diagnostics.find(item => item.code === 'ambiguous')?.assignmentChoices;
  assert.ok(Array.isArray(choices));
  assert.equal(new Set(choices.flatMap(choice => choice.candidates.map(candidate => candidate.slotRef))).size, 2);
  const assignments = choices.map((choice, groupIndex) => ({
    slotRef: choice.candidates[groupIndex === 0 ? 1 : 0].slotRef,
  }));
  const result = writeback.reverseMapInput(sentence, rows, '{甲}{乙}', 'complete', { assignments });
  assert.equal(result.ok, true);
  assert.equal(result.updates.find(update => update.row.id === 521).translation, '乙');
  assert.equal(result.updates.find(update => update.row.id === 522).translation, '甲');
});

test('template writeback keeps fixed text on canonical template row when selected row is a leaf', () => {
  const template = { id: 610, key: 'picked.__template__', fileId: 31, rowIndex: 0,
    original: 'Before ⟦Choice:01⟧', translation: '之前⟦Choice:01⟧' };
  const leaf = { id: 611, key: 'picked.choice.0', fileId: 31, rowIndex: 1,
    original: 'old', translation: '旧' };
  const sentence = {
    kind: 'template', row: leaf, rows: [template, leaf],
    context: { sourceExpression: template.original, slots: [
      { token: '⟦Choice:01⟧', expression: '{old|new}' },
    ] },
    templateTranslation: template.translation,
    slotBindings: [{ token: '⟦Choice:01⟧', sourceIndex: 0,
      targetExpression: '{旧|新}', rows: [leaf] }],
  };
  const result = writeback.reverseMapInput(sentence, sentence.rows, '改前⟦Choice:01⟧', 'template');
  assert.equal(result.ok, true);
  assert.equal(result.updates.length, 1);
  assert.equal(result.updates[0].row.id, template.id);
  assert.equal(result.updates[0].translation, '改前⟦Choice:01⟧');
});

test('missing template root does not promote a tokenized leaf', () => {
  const leaf = { id: 701, key: 'legacy.choice.0', fileId: 32, rowIndex: 1,
    original: '⟦Choice:01⟧', translation: '旧' };
  const sentence = {
    kind: 'template', row: leaf, rows: [leaf],
    context: { sourceExpression: 'Before ⟦Choice:01⟧', slots: [
      { token: '⟦Choice:01⟧', expression: '{old|new}' },
    ] },
    templateTranslation: '之前⟦Choice:01⟧',
  };
  const result = writeback.reverseMapInput(sentence, [leaf], '改前⟦Choice:01⟧', 'template');
  assert.equal(result.ok, false);
  assert.deepEqual(result.updates, []);
  assert.equal(result.diagnostics[0].code, 'missing-template');
});

test('legacy FightScenes leaf remains read-only when its complete root is absent', () => {
  const leaf = {
    id: 721,
    key: 'Sorcery1.sightmaster-tutorial.situationContent.opening.plays.monsterLines.weak.0.0.2.then',
    fileId: 'Sorcery1/FightScenes/sightmaster-tutorial_extract.csv.__ptpart-001-of-002.json',
    rowIndex: 1,
    original: 'You dodge aside.',
    translation: '你闪到一旁。',
  };
  const sentence = {
    kind: 'template', row: leaf, rows: [leaf],
    context: { sourceExpression: 'The monster attacks. ⟦YouDodge:01⟧', slots: [
      { token: '⟦YouDodge:01⟧', expression: '{You dodge aside.|}' },
    ] },
    templateTranslation: '怪物发起攻击。⟦YouDodge:01⟧',
  };
  const result = writeback.reverseMapInput(sentence, [leaf], sentence.templateTranslation, 'template');
  assert.equal(result.ok, false);
  assert.deepEqual(result.updates, []);
  assert.equal(result.diagnostics[0].code, 'missing-template');
});

test('editing a standalone row leaves its former context siblings untouched', () => {
  const context = '完整句子：First line. Second line.';
  const rows = [
    { id: 723, key: 'first', original: 'First line.', translation: '第一行。', stage: 2, context },
    { id: 724, key: 'second', original: 'Second line.', translation: '第二行。', stage: 2, context },
  ];
  const view = sentences.rebuildCurrent(rows, rows[1], { fastIndex: sentences.buildFastIndex(rows) });
  assert.equal(view.englishComplete, rows[1].original);
  const result = writeback.reverseMapInput(view, rows, '改过的第二行。', 'complete');
  assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
  assert.deepEqual(result.updates.map(({ row, translation, stage }) => [row.id, translation, stage]), [
    [724, '改过的第二行。', ''],
  ]);
  assert.equal(rows[0].translation, '第一行。');
});

test('explicit unmarked complete root remains writable while leaf selection stays read-only', () => {
  const root = { id: 711, key: 'legacy.root', fileId: 33, rowIndex: 0,
    original: 'Before ⟦Choice:01⟧', translation: '之前⟦Choice:01⟧' };
  const leaf = { id: 712, key: 'legacy.root.choice.0', fileId: 33, rowIndex: 1,
    original: 'old', translation: '旧' };
  const sentence = {
    kind: 'plain', row: root, rows: [root, leaf], source: root.original,
    context: { sourceExpression: root.original, slots: [
      { token: '⟦Choice:01⟧', expression: '{old|new}' },
    ] },
    templateTranslation: root.translation,
    slotBindings: [{ token: '⟦Choice:01⟧', sourceIndex: 0,
      targetExpression: '{旧|新}', rows: [leaf] }],
  };
  const result = writeback.reverseMapInput(sentence, sentence.rows, '改前⟦Choice:01⟧', 'template');
  assert.equal(result.ok, true);
  assert.equal(result.updates[0].row.id, root.id);
});


test('sparse nested assignments preserve both child levels and fixed root text', () => {
  const rows = [
    { id: 600, key: 'multi.__template__', fileId: 23, rowIndex: 0,
      original: '⟦Intro:01⟧ 开始⟦Shared:02⟧。', translation: '⟦Intro:01⟧ 开始⟦Shared:02⟧。' },
    { id: 601, key: 'intro', fileId: 23, rowIndex: 1, original: 'intro', translation: '序' },
    ...['a', 'b'].flatMap((name, index) => {
      const base = 602 + index * 3;
      return [
        { id: base, key: `${name}.__body_template__`, fileId: 23, rowIndex: base,
          original: `${name} ⟦Inner:01⟧`, translation: `${name}⟦Inner:01⟧`,
          context: `Source expression: ${name} ⟦Inner:01⟧\nSlots:\n⟦Inner:01⟧ = {one|two}` },
        { id: base + 1, key: `${name}.one`, fileId: 23, rowIndex: base + 1, original: 'one', translation: '一' },
        { id: base + 2, key: `${name}.two`, fileId: 23, rowIndex: base + 2, original: 'two', translation: '二' },
      ];
    }),
  ];
  for (const index of [2, 5]) rows[index].slotBindings = [{ token: '⟦Inner:01⟧', sourceIndex: 0,
    targetExpression: '{一|二}', rows: [rows[index + 1], rows[index + 2]] }];
  for (const leaf of rows.filter(row => !/\.__(?:body_template|template)__$/.test(row.key))) {
    if (['one.0', 'two.0', 'first.leaf', 'second.leaf', 'intro'].includes(leaf.key)) {
      leaf.context = `Template owners: ${JSON.stringify([{ key: rows[0].key, original: rows[0].original }])}`;
    }
  }
  const sentence = { kind: 'template', row: rows[0], rows, templateTranslation: rows[0].translation,
    context: { sourceExpression: rows[0].original, slots: [
      { token: '⟦Intro:01⟧', expression: '{intro}' },
      { token: '⟦Shared:02⟧', expression: '{a {one|two}|b {one|two}}' },
    ] },
    slotBindings: [
      { token: '⟦Intro:01⟧', sourceIndex: 0, targetExpression: '{序}', rows: [rows[1]] },
      { token: '⟦Shared:02⟧', sourceIndex: 1, targetExpression: '{a{一|二}|b{一|二}}', rows: [], childBodies: [rows[2], rows[5]] },
    ],
  };
  const input = '{新序} 新开头{新甲{甲一|甲二}|新乙{乙一|乙二}}结束。';
  const initial = writeback.reverseMapInput(sentence, rows, input, 'complete');
  assert.equal(initial.ok, false);
  const choice = initial.assignmentChoices[0];
  assert.equal(choice.groupIndex, 1);
  const result = writeback.reverseMapInput(sentence, rows, input, 'complete', { assignments: [{
    parentPath: choice.parentPath, groupIndex: choice.groupIndex,
    nestedBranches: choice.branches.map((branch, index) => ({ branchIndex: branch.branchIndex,
      candidateRef: choice.candidates[index].candidateRef })),
  }] });
  assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
  assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [
    [600, '⟦Intro:01⟧ 新开头⟦Shared:02⟧结束。'], [601, '新序'],
    [602, '新甲⟦Inner:01⟧'], [603, '甲一'], [604, '甲二'],
    [605, '新乙⟦Inner:01⟧'], [606, '乙一'], [607, '乙二'],
  ]);
});


test('real repeat branches expose only direct owner cards and update the exact child leaves', () => {
  const fixture = JSON.parse(readFileSync(new URL('../../tests/fixtures/reverse_mapping_real_repeat.json', import.meta.url), 'utf8'));
  const rows = fixture.rows;
  const byId = new Map(rows.map(row => [row.id, row]));
  const root = byId.get(4);
  const source = '/repeat/content';
  const opening = `${source}/0`;
  const guard = `${source}/3`;
  const pointers = new Map([[4, source], [5, `${opening}/cycle/0`], [6, `${opening}/cycle/1`], [9, `${opening}/cycle/2`]]);
  const ownership = [[4, [5, 6, 9, 19, 20, 21, 22]], [6, [7, 8]], [9, [10, 11, 12, 13, 14, 15, 16, 17, 18]]];
  for (const [parent, children] of ownership.slice(1)) {
    children.forEach((id, index) => pointers.set(id, `${pointers.get(parent)}/${index}`));
  }
  [19, 20, 21, 22].forEach((id, index) => pointers.set(id, `${guard}/cycle/${index}`));
  const reference = id => ({ key: byId.get(id).key, original: byId.get(id).original, source_pointer: pointers.get(id) });
  root.context = [
    `Source expression: ${root.original}`, 'Slots:',
    "⟦YouNod:01⟧ = {You nod.|'{Another|Let's try another} round.'|You {indicate|motion|gesture|wave} for him to {take his|move into|get back into} {place|position}.}",
    '⟦ReadyYourGuard:02⟧ = {Ready your guard.|Engage me.|Show me what you can do.|I am ready.}',
    `Template slot sources: ${JSON.stringify([
      { token: '⟦YouNod:01⟧', source_pointer: opening }, { token: '⟦ReadyYourGuard:02⟧', source_pointer: guard },
    ])}`,
  ].join('\n');
  for (const row of rows) row.context += `\nSource pointer: ${pointers.get(row.id)}`;
  for (const [owner, members] of ownership) {
    byId.get(owner).context += `\nTemplate members: ${JSON.stringify(members.map(reference))}`;
    for (const id of members) byId.get(id).context += `\nTemplate owners: ${JSON.stringify([reference(owner)])}`;
  }

  const fastIndex = sentences.buildFastIndex(rows);
  const sentence = sentences.rebuildCurrent(rows, root, { fastIndex });
  assert.equal(sentence.kind, 'template');
  assert.equal(sentences.rebuildCurrent(rows, byId.get(fixture.selectedId), { fastIndex }), sentence);
  const expectedIds = [5, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22];
  assert.match(sentence.chineseComplete, /再来\|试着再来/);
  const input = sentence.chineseComplete.replace('再来|试着再来', '新甲|新乙');
  const plan = writeback.reverseMapInput(sentence, rows, input, 'complete');
  assert.equal(plan.ok, true, JSON.stringify(plan.diagnostics));
  assert.deepEqual(plan.updates.map(update => update.row.id), expectedIds);
  assert.deepEqual(plan.updates.filter(update => [7, 8].includes(update.row.id)).map(update => update.translation), ['新甲', '新乙']);
  const adjacentChoices = '{站到指定|进入指定|回到指定}{位置|阵地}';
  assert.ok(sentence.chineseComplete.includes(adjacentChoices));
  const spacedInput = input.replace(adjacentChoices, adjacentChoices.replace('}{', '}  {'));
  const spacedPlan = writeback.reverseMapInput(sentence, rows, spacedInput, 'complete');
  assert.equal(spacedPlan.ok, true, JSON.stringify(spacedPlan.diagnostics));
  assert.deepEqual(spacedPlan.updates.filter(update => update.row.id === 9).map(update => update.translation),
    [byId.get(9).translation.replace(' ⟦Place:03⟧', '  ⟦Place:03⟧')]);
  const choice = plan.assignmentChoices.find(item => item.parentPath === 'root' && item.groupIndex === 0);
  assert.deepEqual(choice.candidates.map(candidate => candidate.token), ['⟦YouNod:01⟧']);
  assert.deepEqual(choice.candidates[0].leafOccurrences.map(item => item.nested), [false, true, true]);
  assert.deepEqual(choice.candidates[0].nestedOwner.children.map(child => child.key), [byId.get(6).key, byId.get(9).key]);
  const ambiguous = writeback.reverseMapInput(sentence, [...rows, { ...byId.get(7) }], input, 'complete');
  assert.equal(ambiguous.ok, false, 'a duplicated physical child leaf makes its exact update unsafe');
  assert.deepEqual(ambiguous.updates, []);
});


test('source choice topology remains authoritative when current target choices are empty or damaged', () => {
  for (const targetExpression of ['{|||}', '{old}', '{}}', '旧的已展平译文']) {
    const row = { id: 800, key: 'empty.__template__', fileId: 80, rowIndex: 0,
      original: 'Before ⟦Choice:01⟧', translation: '此前⟦Choice:01⟧' };
    const leaves = ['first', 'second', 'third', 'fourth'].map((original, index) => ({
      id: 801 + index, key: `empty.leaf.${index}`, fileId: 80, rowIndex: 1 + index, original, translation: '',
    }));
    const sentence = { kind: 'template', row, rows: [row, ...leaves],
      context: { sourceExpression: row.original, slots: [{ token: '⟦Choice:01⟧', expression: '{first|second|third|fourth}' }] },
      templateTranslation: row.translation,
      slotBindings: [{ token: '⟦Choice:01⟧', sourceIndex: 0, targetExpression, rows: leaves }],
    };
    for (const options of [{}, { assignments: [{ parentPath: 'root', groupIndex: 0, token: '⟦Choice:01⟧' }] }]) {
      const result = writeback.reverseMapInput(sentence, sentence.rows, '此前{甲|乙|丙|丁}', 'complete', options);
      assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
      assert.deepEqual(result.updates.map(update => [update.row.id, update.translation]), [[801, '甲'], [802, '乙'], [803, '丙'], [804, '丁']]);
      for (const invalid of ['此前{甲|乙|丙}', '此前{{甲|乙}|丙|丁}', '此前{甲||丙|丁}']) {
        const rejected = writeback.reverseMapInput(sentence, sentence.rows, invalid, 'complete', options);
        assert.equal(rejected.ok, false);
        assert.deepEqual(rejected.updates, []);
      }
    }
  }
});

test('unconfirmed nested ownership is explained as confirmation rather than damaged structure', () => {
  assert.equal(writeback.templateDiagnostic({ code: 'ambiguous', message: 'nested child branches require a complete owner permutation' }),
    '模板 1：请确认槽位或子模板的对应关系');
  assert.equal(writeback.templateDiagnostic({ code: 'ambiguous', message: 'nested choice groups have multiple valid slot assignments' }),
    '模板 1：请确认槽位或子模板的对应关系');
  assert.equal(writeback.templateDiagnostic({ code: 'irreversible', message: 'nested child alternative count changed' }),
    '模板 1：嵌套或可选结构发生变化');
});


test('circling Chinese reorders slots and retains runtime-only choice branches without leaf rows', () => {
  const { rows } = JSON.parse(readFileSync(new URL('../../tests/fixtures/reverse_mapping_circling_fixed.json', import.meta.url), 'utf8'));
  const rebuilt = require('../userscript/30-sentences.js').rebuildCurrent(rows, rows[0]);
  const draft = "你绕着 {[the monster]|这怪物|这头恶兽} 向 {左侧|右侧} {缓缓挪步|游走|慢慢移动}，将你的 {防备姿态|长剑|剑刃|防御态势|戒备心} 高高 {架起|提起}。 [MONSTER TEXT]";
  const assignments = [2, 1, 0, 3, 4].map((slotIndex, groupIndex) => ({ groupIndex, slotIndex, token: rebuilt.slotBindings[slotIndex].token, parentPath: 'root' }));
  const result = writeback.reverseMapInput(rebuilt, rows, draft, 'template', { assignments });
  assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
  assert.equal(result.updates.length, 15);
  assert.equal(result.updates[0].translation, '你绕着 ⟦TheMonster:03⟧ 向 ⟦Left:02⟧ ⟦Edge:01⟧，将你的 ⟦Guard:04⟧ 高高 ⟦Up:05⟧。 ⟦MONSTERTEXT:06⟧');
  assert.deepEqual(result.updates.filter(u => u.row.original === 'the creature' || u.row.original === 'the foul beast').map(u => u.translation), ['这怪物', '这头恶兽']);
  assert.equal(new Set(result.updates.map(u => u.identity)).size, 15);
  assert.equal(result.updates.some(u => u.row.original === '[the monster]'), false);
});

test('fixed runtime slots use source literals when stale target expansion differs', () => {
  const root = {id:801,key:'fixed.__template__',fileId:77,rowIndex:0,original:'⟦Monster:01⟧ attacks. ⟦Text:02⟧',translation:'⟦Monster:01⟧攻击。⟦Text:02⟧'};
  const model = {kind:'template',row:root,rows:[root],context:{slots:[{token:'⟦Monster:01⟧',expression:'[the monster]'},{token:'⟦Text:02⟧',expression:'[MONSTER TEXT]'}]},slotBindings:[{token:'⟦Monster:01⟧',sourceIndex:0,targetExpression:'怪物',rows:[]},{token:'⟦Text:02⟧',sourceIndex:1,targetExpression:'附加说明',rows:[]}],templateTranslation:root.translation};
  const result = writeback.reverseMapInput(model, [root], '[MONSTER TEXT] [the monster]扑来。', 'template');
  assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
  assert.equal(result.updates[0].translation, '⟦Text:02⟧ ⟦Monster:01⟧扑来。');
});


test('nested circling child restores fixed tokens and skips its runtime-only branch', () => {
  const { rows } = JSON.parse(readFileSync(new URL('../../tests/fixtures/reverse_mapping_circling_fixed.json', import.meta.url), 'utf8'));
  const source = "You {edge|circle|ease} {left|right} around {[the monster]|the creature|the foul beast}, keeping your {guard|sword|blade|defences|readiness} {up|high}. [MONSTER TEXT]";
  const parent = {id:699,fileId:77,rowIndex:99,key:'outer.__template__',original:'⟦Circling:01⟧',translation:'⟦Circling:01⟧'};
  const model = {kind:'template',row:parent,rows:[parent,...rows],context:{slots:[{token:'⟦Circling:01⟧',expression:'{'+source+'|}'}]},templateTranslation:parent.translation,slotBindings:[{token:'⟦Circling:01⟧',sourceIndex:0,rows:[],childBodies:[rows[0]]}]};
  const draft = '{'+"你绕着 {[the monster]|这怪物|这头恶兽} 向 {左侧|右侧} {缓缓挪步|游走|慢慢移动}，将你的 {防备姿态|长剑|剑刃|防御态势|戒备心} 高高 {架起|提起}。 [MONSTER TEXT]"+'|}';
  const assignments = [2,1,0,3,4].map((slotIndex,groupIndex)=>({groupIndex,slotIndex,token:['⟦Edge:01⟧','⟦Left:02⟧','⟦TheMonster:03⟧','⟦Guard:04⟧','⟦Up:05⟧'][slotIndex],parentPath:'root/slot:0/child:0'}));
  const result = writeback.reverseMapInput(model, model.rows, draft, 'template', {assignments});
  assert.equal(result.ok,true,JSON.stringify(result.diagnostics));
  assert.equal(result.updates.length,15);
  assert.equal(result.updates.find(u=>u.row.id===700).translation,'你绕着 ⟦TheMonster:03⟧ 向 ⟦Left:02⟧ ⟦Edge:01⟧，将你的 ⟦Guard:04⟧ 高高 ⟦Up:05⟧。 ⟦MONSTERTEXT:06⟧');
});

test('fixed-only nested child canonicalizes runtime placeholders without creating leaf writes', () => {
  const parent={id:810,key:'outer.__template__',fileId:77,rowIndex:0,original:'⟦Call:01⟧',translation:'⟦Call:01⟧'};
  const child={id:811,key:'outer.child.__template__',fileId:77,rowIndex:1,original:'⟦Monster:01⟧ attacks. ⟦Text:02⟧',translation:'⟦Monster:01⟧攻击。⟦Text:02⟧',context:'包含叶子：\n⟦Monster:01⟧ = [the monster]\n⟦Text:02⟧ = [MONSTER TEXT]'};
  const model={kind:'template',row:parent,rows:[parent,child],context:{slots:[{token:'⟦Call:01⟧',expression:'{[the monster] attacks. [MONSTER TEXT]|}'}]},templateTranslation:parent.translation,slotBindings:[{token:'⟦Call:01⟧',sourceIndex:0,rows:[],childBodies:[child]}]};
  const result=writeback.reverseMapInput(model,model.rows,'{[MONSTER TEXT] [the monster]扑来。|}','template');
  assert.equal(result.ok,true,JSON.stringify(result.diagnostics));
  assert.deepEqual(result.updates.map(u=>[u.row.id,u.translation]),[[811,'⟦Text:02⟧ ⟦Monster:01⟧扑来。']]);
});

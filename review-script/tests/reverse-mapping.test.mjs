import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import writeback from '../userscript/49-writeback.js';
import sentences from '../userscript/30-sentences.js';

const seq = (children, fields) => ({ type: 'sequence', children, ...fields });
const txt = (value, row) => ({ type: 'text', value, row });
const choice = (...options) => ({ type: 'choice', options: options.map(node => seq([node])) });
const alternatives = (...rows) => choice(...rows.map(row => txt(row.translation, row)));

test('AIPE literal pipes stay in the exact physical leaf', () => {
  const token = '⟦Choice:01⟧';
  const rows = records(1, 2, [['aipe.__template__', 'Before ' + token, '此前' + token],
    ['aipe.left', 'left | right', '左 | 右'], ['aipe.right', 'other', '另一项']]);
  const [row, left, right] = rows;
  const slot = seq([alternatives(left, right)], { ownerRow: row, slotToken: token, slotIndex: 0 });
  const ast = seq([txt('此前'), slot], { ownerRow: row });
  const sentence = { row, rows, kind: 'template', sentenceAST: { english: ast, chinese: ast } };
  const copy = writeback.copyAnchoredSentence(sentence);
  const paste = value => writeback.reverseMapInput(sentence, rows, copy.replace(left.translation, value), 'complete', { requireAnchors: true });
  const plan = paste('↔｜左 / 右｜中');
  updates(plan, [[2, '↔|左 / 右|中']]);
  assert.equal(plan.updates[0].row, left);
  rejected(paste('{左|右}'));
});

test('fallback folds only the AST slice for an unchanged nested slot', () => {
  const first = '⟦Nested:01⟧';
  const second = '⟦Direct:02⟧';
  const rows = records(1, 2, [['fold.__template__', 'Before ' + first + second, '此前' + first + second],
    ['fold.1.0', 'left', '左'], ['fold.1.1', 'right', '右']]);
  const [row, left, right] = rows;
  const slot = (slotToken, slotIndex, node) => seq([node], { ownerRow: row, slotToken, slotIndex });
  const nested = choice(choice(txt('[call]'), txt('[fallback]')), txt('[skip]'));
  const ast = seq([txt('此前'), slot(first, 0, nested), slot(second, 1, alternatives(left, right))], { ownerRow: row });
  const slotBindings = [
    { token: first, sourceIndex: 0, sourceExpression: '{{[call]|[fallback]}|[skip]}', targetExpression: '{stale}',
      ownerBody: row, childBindings: new Map(), rows: [] },
    { token: second, sourceIndex: 1, sourceExpression: '{left|right}', targetExpression: '{左|右}', rows: [left, right] },
  ];
  const sentence = { row, rows, kind: 'template', templateTranslation: row.translation, slotBindings, sentenceAST: { english: ast, chinese: ast } };
  updates(map(sentence, '此后{{[call]|[fallback]}|[skip]}{左改|右改}'), [[1, '此后' + first + second], [2, '左改'], [3, '右改']]);
});

function model(rows, specs) {
  const [row] = rows;
  const slots = specs.map(([token, expression, , , extra]) => ({ token, expression, ...extra }));
  const slotBindings = specs.map(([token, , targetExpression, members = [], extra], sourceIndex) =>
    ({ token, targetExpression, rows: members, sourceIndex, ...extra }));
  return { kind: 'template', row, rows, context: { sourceExpression: row.original, slots },
    templateTranslation: row.translation, slotBindings };
}
function records(id, fileId, data) {
  return data.map(([key, original, translation, stage], rowIndex) =>
    ({ key, id: id + rowIndex, fileId, rowIndex, original, translation, stage }));
}
function map(view, input, mode = 'complete', assignments) {
  return writeback.reverseMapInput(view, view.rows, input, mode, { assignments });
}
function updates(plan, expected) {
  assert.ok(plan.ok, JSON.stringify(plan.diagnostics));
  assert.deepEqual(plan.updates.map(({ row, translation }) => [row.id, translation]), expected);
}
function rejected(plan) {
  assert.equal(plan.ok, false);
  assert.deepEqual(plan.updates, []);
  return plan.diagnostics[0];
}
function owned([root, ...leaves]) {
  const context = 'Template owners: ' + JSON.stringify([{ key: root.key, original: root.original }]);
  for (const leaf of leaves) leaf.context = context;
}

test('reordered templates, duplicate leaves and fixed text write to physical rows without inheriting stage', () => {
  const { base } = JSON.parse(readFileSync(new URL('../../tests/fixtures/reverse_mapping_acceptance.json', import.meta.url)));
  const rows = base.rows.map(row => ({ ...row, stage: row.id === 100 ? 3 : 2 }));
  const view = model(rows, base.slots.map(slot => [slot.token, slot.expression, slot.targetExpression,
    rows.filter(row => slot.rowIds.includes(row.id))]));

  view.translation = '先{转身|等待}，再{悄悄地|}。';
  const draft = '先⟦Action:02⟧，然后⟦Optional:01⟧。';
  const template = map(view, draft, 'template');
  updates(template, [[100, draft]]);
  assert.equal(template.updates[0].row, rows[0]);
  const complete = map(view, '先{转身|等待}，再{安静地|}。');
  updates(complete, [[103, '转身'], [104, '等待'], [101, '安静地']]);
  const fixed = map(view, '改为{转身|等待}，再{悄悄地|}。');
  assert.ok(fixed.ok && fixed.updates.some(update => update.row === rows[0]));
  assert.ok(!fixed.updates.some(update => update.row === rows[1] && update.translation === '改为'));
  for (const result of [template, complete, fixed]) assert.ok(result.updates.every(update => update.stage === ''));
  assert.match(rejected(map(view, '先转身，再悄悄地。')).code, /^(ambiguous|irreversible)$/);
});

test('fixed BuildingBlock and opaque tokens retain root ownership in complete and mixed input', () => {
  const rows = records(240, 10, [
    ['guard.__template__', 'The guard ⟦BuildingBlock:01⟧ sees ⟦Choice:02⟧.', '守卫⟦BuildingBlock:01⟧看到⟦Choice:02⟧。'],
    ['guard.building-block', 'the Ogre', '食人魔'], ['guard.choice.0', 'strikes', '攻击'], ['guard.choice.1', 'waits', '等待'],
  ]);
  const view = model(rows, [['⟦BuildingBlock:01⟧', 'the Ogre', '食人魔', [rows[1]]],
    ['⟦Choice:02⟧', '{strikes|waits}', '{攻击|等待}', rows.slice(2)]]);
  const choices = [[242, '猛击'], [243, '等待']];
  updates(map(view, '守卫食人魔看到{猛击|等待}。'), [[240, rows[0].translation], ...choices]);
  updates(map(view, '守卫⟦BuildingBlock:01⟧看到{猛击|等待}。', 'template'), choices);
  const fixed = model(records(250, 10, [['fixed.__template__', 'Before ⟦Fixed:01⟧ after ⟦Empty:02⟧.', '之前固定之后。']]),
    [['⟦Fixed:01⟧', 'fixed'], ['⟦Empty:02⟧', '∅']]);
  delete fixed.slotBindings;
  updates(map(fixed, '改为固定之后。'), [[250, '改为固定之后。']]);
});

test('ambiguous equal slots require explicit assignments by token or occurrence', () => {
  const one = '⟦One:01⟧';
  const two = '⟦Two:02⟧';
  const shared = '⟦Shared:01⟧';
  const rows = records(1, 2, [['root', one + ' ' + two, one + ' ' + two], ['one.0', 'a', '甲'], ['two.0', 'b', '乙']]);
  owned(rows);
  const view = model(rows, [[one, '{a}', '{甲}', [rows[1]]], [two, '{b}', '{乙}', [rows[2]]]]);
  updates(map(view, '{新乙} {新甲}', 'complete', [two, one]), [[1, two + ' ' + one], [3, '新乙'], [2, '新甲']]);
  const skeleton = shared + ' ' + shared;
  const repeats = records(520, 22, [['root.__template__', skeleton, skeleton], ['first.leaf', 'same', ''], ['second.leaf', 'same', '']]);
  owned(repeats);
  const repeated = model(repeats, ['root/first', 'root/second'].map((ownerPath, i) =>
    [shared, '{same}', '{same}', [repeats[i + 1]], { ownerPath }]));
  updates(map(repeated, '改' + skeleton, 'template'), [[520, '改' + skeleton]]);
  const choices = rejected(map(repeated, '{甲}{乙}')).assignmentChoices;
  assert.equal(new Set(choices.flatMap(choice => choice.candidates.map(c => c.slotRef))).size, 2);
  const assignments = choices.map((choice, i) => ({ slotRef: choice.candidates[1 - i].slotRef }));
  updates(map(repeated, '{甲}{乙}', 'complete', assignments), [[520, shared + shared], [522, '甲'], [521, '乙']]);
  const unbound = { kind: 'template', row: rows[0], rows: [rows[0], ...repeats.slice(1)], templateTranslation: one + two,
    context: { slots: [one, two].map(token => ({ token, expression: '{same|}' })) } };
  const failure = rejected(map(unbound, '{甲|}{乙|}'));
  assert.equal(failure.code, 'ambiguous');
  assert.deepEqual(failure.assignmentChoices.map(choice => choice.groupIndex), [0, 1]);
  assert.ok(failure.assignmentChoices.every(choice => choice.raw && choice.candidates.length === 2));
});

test('rows lacking an occurrence index never collide by coerced zero identity', () => {
  const left = { key: 'duplicate', fileId: 3, original: 'same' };
  const right = { key: 'duplicate', fileId: 3, original: 'same' };
  assert.equal(writeback.rowIdentity(left), writeback.rowIdentity(right), 'display identity remains structural when index is missing');
  assert.equal(writeback.sameRow(left, right), false);
});

test('nested assignments expose opaque choices and require a complete owner permutation', () => {
  const rows = records(510, 21, [
    ['root.__template__', '开始⟦Shared:01⟧。', '开始⟦Shared:01⟧。'],
    ['owner-a.__body_template__', 'A ⟦Inner:01⟧', '甲⟦Inner:01⟧'],
    ['owner-b.__body_template__', 'B ⟦Inner:01⟧', '乙⟦Inner:01⟧'],
  ]);
  const view = model(rows, [['⟦Shared:01⟧', '{A ⟦Inner:01⟧|B ⟦Inner:01⟧}', '{甲⟦Inner:01⟧|乙⟦Inner:01⟧}',
    [], { childBodies: rows.slice(1) }]]);
  const apply = assignments => map(view, '开始{新甲|新乙}。', 'complete', assignments);
  const result = apply();
  const [choice] = rejected(result).assignmentChoices;
  assert.deepEqual(result.assignmentChoices, [choice], 'the same choices must be available at the result top level');
  assert.equal(choice.candidates.length, 2);
  assert.equal(new Set(choice.candidates.map(candidate => candidate.slotRef)).size, 2);
  assert.equal(new Set(choice.candidates.map(candidate => candidate.candidateRef)).size, 2);
  for (const candidate of choice.candidates) {
    assert.ok(candidate.displayText && candidate.slotLabel && candidate.ownerPath);
    assert.ok(!Object.hasOwn(candidate, 'id') && !Object.hasOwn(candidate, 'key'));
    assert.doesNotMatch(candidate.displayText, /owner-[ab]/);
  }
  assert.equal(choice.fullNestedAssignments, true);
  assert.deepEqual(choice.branches.map(branch => branch.branchIndex), [0, 1]);
  const refs = choice.candidates.map(candidate => candidate.candidateRef);
  const assign = nestedBranches => apply([{ parentPath: choice.parentPath, groupIndex: choice.groupIndex, nestedBranches }]);
  const branch = (branchIndex, candidateRef) => ({ branchIndex, candidateRef });
  updates(assign([branch(0, refs[1]), branch(1, refs[0])]), [[512, '新甲'], [511, '新乙']]);
  const first = branch(0, refs[0]);
  for (const other of [[], [branch(1, refs[0])], [branch(0, refs[1])], [branch(1, 'unknown')]]) {
    rejected(assign([first, ...other]));
  }
  rejected(apply([{ candidateRef: refs[0] }]));
});

test('canonical and unmarked roots own fixed text, orphan token and battle leaves stay read-only', () => {
  for (const marked of [true, false]) {
    const rows = records(610, 31, [[marked ? 'picked.__template__' : 'legacy.root', 'Before ⟦Choice:01⟧', '之前⟦Choice:01⟧'],
      ['picked.choice.0', 'old', '旧']]);
    const view = model(rows, [['⟦Choice:01⟧', '{old|new}', '{旧|新}', [rows[1]]]]);
    if (marked) view.row = rows[1];
    else Object.assign(view, { kind: 'plain', source: rows[0].original });
    updates(map(view, '改前⟦Choice:01⟧', 'template'), [[610, '改前⟦Choice:01⟧']]);
  }
  const leaf = {
    id: 721,
    key: 'Sorcery1.sightmaster-tutorial.situationContent.opening.plays.monsterLines.weak.0.0.2.then',
    fileId: 'Sorcery1/FightScenes/sightmaster-tutorial_extract.csv.__ptpart-001-of-002.json',
    rowIndex: 1,
    original: 'You dodge aside.',
    translation: '你闪到一旁。',
  };
  for (const [row, token, expression, source, target] of [
    [leaf, '⟦YouDodge:01⟧', '{You dodge aside.|}', 'The monster attacks. ', '怪物发起攻击。'],
    [{ id: 701, key: 'legacy.choice.0', original: '⟦Choice:01⟧', translation: '旧' }, '⟦Choice:01⟧', '{old|new}', 'Before ', '之前'],
  ]) {
    const view = { row, rows: [row], kind: 'template', templateTranslation: target + token,
      context: { sourceExpression: source + token, slots: [{ token, expression }] } };
    assert.equal(rejected(map(view, target + token, 'template')).code, 'missing-template');
  }
});

test('sparse nested assignments preserve both child levels and fixed root text', () => {
  const root = '⟦Intro:01⟧ 开始⟦Shared:02⟧。';
  const rows = records(600, 23, [['multi.__template__', root, root], ['intro', 'intro', '序']]);
  for (const name of ['a', 'b']) {
    const group = records(600 + rows.length, 23, [[name + '.__body_template__', name + ' ⟦Inner:01⟧', name + '⟦Inner:01⟧'],
      [name + '.one', 'one', '一'], [name + '.two', 'two', '二']]);
    group[0].context = 'Source expression: ' + group[0].original + '\nSlots:\n⟦Inner:01⟧ = {one|two}';
    group[0].slotBindings = [{ token: '⟦Inner:01⟧', sourceIndex: 0, targetExpression: '{一|二}', rows: group.slice(1) }];
    rows.push(...group);
  }

  owned(rows.slice(0, 2));
  const sentence = model(rows, [['⟦Intro:01⟧', '{intro}', '{序}', [rows[1]]],
    ['⟦Shared:02⟧', '{a {one|two}|b {one|two}}', '{a{一|二}|b{一|二}}', [], { childBodies: [rows[2], rows[5]] }]]);
  const input = '{新序} 新开头{新甲{甲一|甲二}|新乙{乙一|乙二}}结束。';
  const [choice] = rejected(map(sentence, input)).assignmentChoices;
  assert.equal(choice.groupIndex, 1);
  const nestedBranches = choice.branches.map(({ branchIndex }, i) => ({ branchIndex, candidateRef: choice.candidates[i].candidateRef }));
  updates(map(sentence, input, 'complete', [{ parentPath: choice.parentPath, groupIndex: 1, nestedBranches }]), [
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
    const leaves = ['first', 'second', 'third', 'fourth'];
    const rows = records(800, 80, [['empty.__template__', 'Before ⟦Choice:01⟧', '此前⟦Choice:01⟧'],
      ...leaves.map((name, i) => ['empty.leaf.' + i, name, ''])]);
    const view = model(rows, [['⟦Choice:01⟧', '{first|second|third|fourth}', targetExpression, rows.slice(1)]]);
    for (const assignments of [undefined, [{ parentPath: 'root', groupIndex: 0, token: '⟦Choice:01⟧' }]]) {
      const apply = input => map(view, input, 'complete', assignments);
      updates(apply('此前{甲|乙|丙|丁}'), [[801, '甲'], [802, '乙'], [803, '丙'], [804, '丁']]);
      for (const invalid of ['此前{甲|乙|丙}', '此前{{甲|乙}|丙|丁}', '此前{甲||丙|丁}']) rejected(apply(invalid));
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

function wrap(rows, expression) {
  const parent = { id: 699, fileId: 77, rowIndex: 99, key: 'outer.__template__', original: '⟦Call:01⟧', translation: '⟦Call:01⟧' };
  return model([parent, ...rows], [[parent.original, '{' + expression + '|}', undefined, [], { childBodies: [rows[0]] }]]);
}

test('circling Chinese reorders slots and retains runtime-only choice branches without leaf rows', () => {
  const { rows } = JSON.parse(readFileSync(new URL('../../tests/fixtures/reverse_mapping_circling_fixed.json', import.meta.url), 'utf8'));
  const rebuilt = sentences.rebuildCurrent(rows, rows[0]);
  const draft = "你绕着 {[the monster]|这怪物|这头恶兽} 向 {左侧|右侧} {缓缓挪步|游走|慢慢移动}，将你的 {防备姿态|长剑|剑刃|防御态势|戒备心} 高高 {架起|提起}。 [MONSTER TEXT]";
  const source = "You {edge|circle|ease} {left|right} around {[the monster]|the creature|the foul beast}, keeping your {guard|sword|blade|defences|readiness} {up|high}. [MONSTER TEXT]";
  for (const nested of [false, true]) {
    const view = nested ? wrap(rows, source) : rebuilt;
    const parentPath = nested ? 'root/slot:0/child:0' : 'root';
    const assignments = [2, 1, 0, 3, 4].map((slotIndex, groupIndex) =>
      ({ groupIndex, slotIndex, token: rebuilt.slotBindings[slotIndex].token, parentPath }));
    const result = writeback.reverseMapInput(view, nested ? view.rows : rows, nested ? '{' + draft + '|}' : draft, 'template', { assignments });
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
    assert.equal(result.updates.length, 15);
    assert.equal(result.updates[0].row.id, 700);
    assert.equal(result.updates[0].translation, '你绕着 ⟦TheMonster:03⟧ 向 ⟦Left:02⟧ ⟦Edge:01⟧，将你的 ⟦Guard:04⟧ 高高 ⟦Up:05⟧。 ⟦MONSTERTEXT:06⟧');
    assert.deepEqual(result.updates.filter(u => u.row.original === 'the creature' || u.row.original === 'the foul beast').map(u => u.translation), ['这怪物', '这头恶兽']);
    assert.equal(new Set(result.updates.map(u => u.identity)).size, 15);
    assert.equal(result.updates.some(u => u.row.original === '[the monster]'), false);
  }
});

test('fixed runtime slots restore canonical markers for stale targets and nested children', () => {
  const rows = records(811, 77, [['outer.child.__template__', '⟦Monster:01⟧ attacks. ⟦Text:02⟧', '⟦Monster:01⟧攻击。⟦Text:02⟧']]);
  const view = model(rows, [['⟦Monster:01⟧', '[the monster]', '怪物'], ['⟦Text:02⟧', '[MONSTER TEXT]', '附加说明']]);
  const input = '[MONSTER TEXT] [the monster]扑来。';
  const expected = [[811, '⟦Text:02⟧ ⟦Monster:01⟧扑来。']];
  updates(map(view, input, 'template'), expected);
  rows[0].context = '包含叶子：\n⟦Monster:01⟧ = [the monster]\n⟦Text:02⟧ = [MONSTER TEXT]';
  updates(map(wrap(rows, '[the monster] attacks. [MONSTER TEXT]'), '{' + input + '|}', 'template'), expected);
});

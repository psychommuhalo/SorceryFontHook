import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const {
  buildFastIndex,
  patchRowTranslation,
  currentRowContext,
  rebuildFile,
  rebuildFileAsync,
  rebuildCurrent,
  findSentenceCandidates,
  getSentenceContext,
  mapSentenceSlots,
  rowsForFlowEntry,
  flowTargetForRow,
  completeSentenceView,
  rowIdentityKey,
  sameRow,
} = require('../userscript/30-sentences.js');
const flow = require('../userscript/40-flow.js');

function declareMembers(owner, ...members) {
  const references = members.map(member => {
    member.key ??= owner.key + '.leaf.' + (member.id ?? member.original);
    return { key: member.key, original: member.original };
  });
  owner.context += '\nTemplate members: ' + JSON.stringify(references);
}

const slotBinding = (token, sourceExpression, rows, sourceIndex = 0) => ({ token, sourceExpression, rows, sourceIndex });

test('fast index selects the exact owner of a repeated leaf and edits only that sentence', () => {
  const makeGroup = (name, id, translation) => {
    const pointer = `/story/${name}`;
    const root = { id, key: `story.${name}.__body_template__`, original: 'You ⟦Action:01⟧.', translation: '你⟦Action:01⟧。', stage: 2 };
    const leaf = { id: id + 1, key: 'story.wait', original: 'wait', translation, stage: 2 };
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
    return { root, leaf };
  };
  const first = makeGroup('first', 11, '等候');
  const second = makeGroup('second', 21, '稍等');
  let otherTranslationReads = 0;
  Object.defineProperty(second.leaf, 'translation', {
    enumerable: true,
    get() { otherTranslationReads += 1; return '稍等'; },
  });
  const rows = [first.leaf, second.root, first.root, second.leaf];
  const fastIndex = buildFastIndex(rows);
  const current = row => rebuildCurrent(rows, row, { fastIndex });

  const before = current({ ...first.leaf });
  assert.equal(before.row.id, first.root.id);
  assert.deepEqual(new Set(before.rows.map(row => row.id)), new Set([first.root.id, first.leaf.id]));
  assert.equal(completeSentenceView(before).chinese, '你等候。');
  assert.equal(otherTranslationReads, 0);

  const other = current(second.leaf);
  assert.equal(other.row.id, second.root.id);
  assert.equal(completeSentenceView(other).chinese, '你稍等。');
  const previousReads = otherTranslationReads;
  patchRowTranslation(fastIndex, first.leaf, '等一会儿');
  assert.equal(first.leaf.translation, '等一会儿');
  assert.equal(completeSentenceView(current(first.leaf)).chinese, '你等一会儿。');
  assert.equal(otherTranslationReads, previousReads);
  assert.equal(completeSentenceView(current(second.leaf)).chinese, '你稍等。');
});

test('compact tutorial export finds the local template after a complete sentence context heading', () => {
  const route = 'Sorcery1/Sorcery1_Localization.csv.json';
  const file = { __file: `模版句/${route}` };
  const token = '⟦Hurry:01⟧';
  const original = `You ${token} with the Sergeant to the training ground, and he wraps the base of his staff in leather.`;
  const full = original.replace(token, '{hurry|walk}');
  const translation = `你随士长${token}训练场。抵达目的地后，他用皮革将手杖的底端仔细包裹起来。`;
  const root = {
    ...file, id: 1, key: 's1.stitches.toTutorialFight.0-3.root.__body_template__', original, translation, stage: 0,
    context: [`完整句子：${full}`, '上文：[Map] The Training Ground', '下文：[Option] Ready my sword',
      '包含槽位：', `${token} = {hurry|walk}`].join('\n'),
  };
  const leafContext = owner => [`完整句子：${full}`, '上文：[Map] The Training Ground',
    '下文：[Option] Ready my sword', `所属模板：${route}::${owner.key}`, `所属槽位：${token}`].join('\r\n');
  const hurry = { ...file, id: 2, key: 'L4_1_then_0', original: 'hurry', translation: '快步赶往', stage: 3, context: leafContext(root) };
  const walk = { ...file, id: 3, key: 'L4_1_else_0', original: 'walk', translation: '步行至', stage: 3, context: leafContext(root) };
  const otherRoot = { ...root, id: 4, key: 's1.stitches.otherTutorial.0-3.root.__body_template__' };
  let otherReads = 0;
  const otherLeaf = {
    ...hurry, id: 5, context: leafContext(otherRoot),
    get translation() { otherReads += 1; return '赶紧跑向'; },
  };
  const rows = [root, otherRoot, hurry, walk, otherLeaf];
  const expectedChinese = translation.replace(token, '{快步赶往|步行至}');
  for (const selected of [root, hurry, walk]) {
    const fastIndex = buildFastIndex(rows);
    const current = row => rebuildCurrent(rows, row, { fastIndex });
    const sentence = current({ ...selected });
    assert.equal(sentence.row.id, root.id);
    assert.equal(sentence.chineseComplete, expectedChinese);
    assert.deepEqual(sentence.slotBindings[0].rows.map(row => row.id), [hurry.id, walk.id]);
    assert.strictEqual(current(root), sentence);
    assert.strictEqual(current(hurry), sentence);
    assert.strictEqual(current(walk), sentence);
    assert.equal(otherReads, 0);
  }
});

test('template leaves remain complete when the API returns them before or after the root', () => {
  const makeRows = order => order.map((name, index) => ({
    ...(name === 'root' ? {
      id: 1, key: 'mixed.__body_template__', original: 'A ⟦X:01⟧.',
      translation: 'A⟦X:01⟧.', stage: 0,
      context: '完整句子：A {foo|bar}.\nSlots:\n⟦X:01⟧ = {foo|bar}',
    } : name === 'foo' ? {
      id: 2, key: 'mixed.foo', original: 'foo', translation: '甲', stage: 1,
      context: '完整句子：A {foo|bar}.',
    } : {
      id: 3, key: 'mixed.bar', original: 'bar', translation: '乙', stage: 1,
      context: '完整句子：A {foo|bar}.',
    }),
    __file: 'Sorcery1/FightScenes/mixed.json', __rowIndex: index,
  }));
  for (const order of [
    ['foo', 'root', 'bar'], ['bar', 'root', 'foo'],
    ['root', 'foo', 'bar'], ['root', 'bar', 'foo'],
    ['foo', 'bar', 'root'], ['bar', 'foo', 'root'],
  ]) {
    const rows = makeRows(order);
    declareMembers(rows.find(row => row.id === 1), ...rows.filter(row => row.id !== 1));
    const sentences = rebuildFile(rows);
    assert.equal(sentences.length, 1, order.join(','));
    const sentence = sentences[0];
    assert.equal(sentence.row.key, 'mixed.__body_template__');
    assert.deepEqual(new Set(sentence.rows.map(row => row.id)), new Set([1, 2, 3]));
    assert.match(sentence.chineseComplete, /甲/);
    assert.match(sentence.chineseComplete, /乙/);
    for (const row of rows) {
      const current = rebuildCurrent(rows, row);
      assert.ok(current);
      assert.equal(current.row.key, 'mixed.__body_template__', order.join(','));
      assert.match(current.chineseComplete, /甲/);
      assert.match(current.chineseComplete, /乙/);
    }
  }
});

test('rootless rows keep their own text even when they share a complete-sentence context', () => {
  const context = [
    '例句：Growling and muttering the Ogre struggles forward against the Barbarian.',
    '完整句子：{Growling|Muttering} and muttering the Ogre struggles forward against the Barbarian.',
  ].join('\n');
  const rows = [
    { key: 'BB.progress_fight.2.then.1.cyc.0.2', original: ' Ogre ', translation: '食人魔', stage: 2, fileId: 'ptpart-001', context },
    { key: 'BB.progress_fight.2.then.1.cyc.1.1', original: ' and ', translation: '一边', stage: 2, fileId: 'ptpart-001', context },
    { key: 'BB.progress_fight.2.then.1.cyc.1.3', original: ' the Ogre', translation: '，', stage: 2, fileId: 'ptpart-001', context },
  ];
  rows.forEach((row, index) => { row.__rowIndex = index; });
  const current = rows[2];
  const direct = rebuildCurrent(rows, current);
  assert.equal(direct.row.key, current.key);
  assert.equal(direct.translation, '，');

  const sentences = rebuildFile(rows, { path: 'ptpart-001' });
  assert.deepEqual(sentences.map(sentence => sentence.translation), ['食人魔', '一边', '，']);
  const selected = findSentenceCandidates(sentences, current)[0];
  assert.equal(selected.row.key, current.key);
  assert.equal(selected.translation, '，');
});

test('currentRowContext parses complete sentence and ordered Slots assignments', () => {
  const row = Object.freeze({
    context: '完整句子：You enter ⟦Name:01⟧.\nSlots:\n⟦Name:01⟧ = the tower\n⟦Verb:02⟧ = enter',
  });
  const context = currentRowContext(row);
  assert.strictEqual(currentRowContext(row), context);
  assert.equal(context.fullSentence, 'You enter ⟦Name:01⟧.');
  assert.deepEqual(context.tokens, ['⟦Name:01⟧', '⟦Verb:02⟧']);
  assert.deepEqual(context.slots, [
    { token: '⟦Name:01⟧', expression: 'the tower' },
    { token: '⟦Verb:02⟧', expression: 'enter' },
  ]);
});

test('currentRowContext parses structured examples while keeping the complete topology separate', () => {
  const context = currentRowContext({
    key: 'ordered.__body_template__',
    original: 'Before ⟦Optional:01⟧ after ⟦Action:02⟧.',
    context: [
      '例句：Before quietly after turns left.',
      '空值例句：Before  after turns left.',
      '完整句子：Before {quietly|} after {turns left|waits}.',
      '包含叶子：',
      '⟦Optional:01⟧ = {quietly|}',
      '⟦Action:02⟧ = {turns left|waits}',
    ].join('\n'),
  });
  assert.equal(context.example, 'Before quietly after turns left.');
  assert.equal(context.emptyExample, 'Before  after turns left.');
  assert.equal(context.fullSentence, 'Before {quietly|} after {turns left|waits}.');
  assert.equal(context.sourceExpression, '');
  assert.deepEqual(context.tokens, ['⟦Optional:01⟧', '⟦Action:02⟧']);
});

test('currentRowContext rejects CJK outside token markers in full sentence and slot metadata', () => {
  const context = currentRowContext({
    original: 'English fixed ⟦名字:01⟧',
    context: '完整句子：中文固定 ⟦名字:01⟧\nSlots:\n⟦名字:01⟧ = 中文叶子',
  });
  assert.equal(context.fullSentence, 'English fixed ⟦名字:01⟧');
  assert.equal(context.sourceExpression, '');
  assert.deepEqual(context.slots, []);
  assert.equal(context.tokens.length, 0);
});

test('CJK inside an occurrence token remains legal while raw source fallback stays English-only', () => {
  const context = currentRowContext({
    original: 'English ⟦名字:01⟧',
    context: 'Source expression: 中文固定 ⟦名字:01⟧\nSlots:\n⟦名字:01⟧ = {left|right}',
  });
  assert.equal(context.sourceExpression, 'English ⟦名字:01⟧');
  assert.equal(context.fullSentence, 'English ⟦名字:01⟧');
  assert.deepEqual(context.tokens, ['⟦名字:01⟧']);
  assert.deepEqual(context.slots, [{ token: '⟦名字:01⟧', expression: '{left|right}' }]);
});

test('fixed text from a translated template is preserved while token identities are replaced', () => {
  const rows = [
    {
      key: 'entrance.name', original: '⟦Name:01⟧', translation: '高塔', stage: 2,
      context: '所属槽位：⟦Name:01⟧',
    },
    {
      key: 'entrance.__template__', original: 'You enter ⟦Name:01⟧.', translation: '你进入⟦Name:01⟧。', stage: 2,
      context: '完整句子：You enter ⟦Name:01⟧.\nSlots:\n⟦Name:01⟧ = the tower',
    },
  ];
  declareMembers(rows[1], rows[0]);
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.translation, '你进入高塔。');
  assert.equal(sentence.row.key, 'entrance.__template__');
});

test('fixed token references without a direct leaf do not leak source brackets into Chinese', () => {
  const rows = [{
    id: 91, key: 'fixed.__body_template__',
    original: '⟦TheMonster:01⟧ rushes.',
    translation: '这个⟦TheMonster:01⟧冲来.', stage: 0,
    context: '完整句子：[The monster] rushes.\n包含叶子：\n⟦TheMonster:01⟧ = [The monster]',
    __file: 'fixed.json', __rowIndex: 0,
  }];
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.chineseComplete, '这个冲来.');
  assert.equal(sentence.slotBindings[0].targetExpression, '');
});

test('complete-sentence context alone does not declare positional slots or claim leaves', () => {
  const rows = [
    {
      key: 'legacy.__body_template__', original: 'You ⟦Name:01⟧ for ⟦Place:02⟧.',
      translation: '你前往⟦Place:02⟧，并向⟦Name:01⟧致意。', stage: 0,
      context: '完整句子：You {nod|wave} for {the tower|the camp}.',
    },
    { key: 'nod', original: 'nod', translation: '点头', stage: 2 },
    { key: 'wave', original: 'wave', translation: '挥手', stage: 2 },
    { key: 'tower', original: 'the tower', translation: '高塔', stage: 2 },
    { key: 'camp', original: 'the camp', translation: '营地', stage: 2 },
  ];
  const sentences = rebuildFile(rows);
  const [sentence] = sentences;
  assert.equal(sentence.translation, rows[0].translation);
  assert.equal(sentence.englishComplete, rows[0].original);
  assert.deepEqual(sentence.rows.map(row => row.key), [rows[0].key]);
  assert.deepEqual(sentences.slice(1).map(item => item.translation), ['点头', '挥手', '高塔', '营地']);
});

test('body template cannot omit a slot identity from its Chinese translation', () => {
  const rows = [{
    key: 'empty.__body_template__', original: 'You ⟦Name:01⟧.', translation: '你保持沉默。', stage: 0,
    context: 'Source expression: You ⟦Name:01⟧.\nSlots:\n⟦Name:01⟧ = {nod|wave}',
  }, { key: 'nod', original: 'nod', translation: '点头', stage: 2 }];
  declareMembers(rows[0], rows[1]);
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.equal(result[0].row.key, 'nod');
  assert.equal(result[0].translation, '点头');
});

test('structured template reorders complete fragment slots, merges leaves afterwards, and preserves empty branches', () => {
  const rows = [
    {
      id: 30, key: 'ordered.__body_template__',
      original: 'Before ⟦Optional:01⟧ after ⟦Action:02⟧.',
      translation: '先⟦Action:02⟧，再⟦Optional:01⟧。', stage: 3,
      context: [
        '例句：Before quietly after turns left.',
        '空值例句：Before  after turns left.',
        '完整句子：Before {quietly|} after {turns left|waits}.',
        '包含叶子：',
        '⟦Optional:01⟧ = {quietly|}',
        '⟦Action:02⟧ = {turns left|waits}',
      ].join('\n'),
    },
    { id: 31, original: 'quietly', translation: '悄悄地', stage: 3 },
    { id: 32, original: 'turns left', translation: '向左转', stage: 3 },
    { id: 33, original: 'waits', translation: '等待', stage: 3 },
  ];
  declareMembers(rows[0], ...rows.slice(1));
  const result = rebuildFile(rows);
  assert.equal(result.length, 1, 'leaf rows belong to the template and must not become standalone sentences');
  assert.equal(result[0].source, 'Before {quietly|} after {turns left|waits}.');
  assert.equal(result[0].translation, '先{向左转|等待}，再{悄悄地|}。');
  assert.equal(result[0].templateTranslation, '先⟦Action:02⟧，再⟦Optional:01⟧。');
  assert.deepEqual(completeSentenceView(result[0]), {
    english: 'Before {quietly|} after {turns left|waits}.',
    chinese: '先{向左转|等待}，再{悄悄地|}。',
  });
});

test('completeSentenceView prefers the expanded Chinese sentence over its token template', () => {
  assert.deepEqual(completeSentenceView({
    source: 'A {one|two}.',
    templateTranslation: '甲⟦Choice:01⟧。',
    translation: '甲{一|二}。',
  }), { english: 'A {one|two}.', chinese: '甲{一|二}。' });
});

test('real Slash template expands Chinese leaves only inside the Chinese fixed skeleton', () => {
  const rows = [
    {
      id: 401, key: 'Sorcery2.armoured_wolf.situationContent.opening.plays.playerLines.strong.0.0.__template__',
      original: 'you ⟦Slash:01⟧ ⟦Violently:02⟧ across his ⟦Chest:03⟧.',
      translation: '你将剑刃⟦Slash:01⟧ ⟦Violently:02⟧他的⟦Chest:03⟧上。', stage: 0,
      context: [
        '例句：you slash violently across his chest.',
        '完整句子：you {slash|cut} {violently|savagely} across his {chest|torso}.',
        '包含叶子：',
        '⟦Slash:01⟧ = {slash|cut}',
        '⟦Violently:02⟧ = {violently|savagely}',
        '⟦Chest:03⟧ = {chest|torso}',
      ].join('\n'),
    },
    { id: 402, original: 'slash', translation: '劈过', stage: 3 },
    { id: 403, original: 'cut', translation: '划过', stage: 3 },
    { id: 404, original: 'violently', translation: '狠狠地', stage: 3 },
    { id: 405, original: 'savagely', translation: '凶猛地', stage: 3 },
    { id: 406, original: 'chest', translation: '胸膛', stage: 3 },
    { id: 407, original: 'torso', translation: '躯干', stage: 3 },
  ];
  declareMembers(rows[0], ...rows.slice(1));
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  const sentence = result[0];
  assert.equal(sentence.kind, 'template');
  assert.equal(sentence.sourceTemplate, 'you ⟦Slash:01⟧ ⟦Violently:02⟧ across his ⟦Chest:03⟧.');
  assert.equal(sentence.targetTemplate, '你将剑刃⟦Slash:01⟧ ⟦Violently:02⟧他的⟦Chest:03⟧上。');
  assert.equal(sentence.englishComplete, 'you {slash|cut} {violently|savagely} across his {chest|torso}.');
  assert.equal(sentence.chineseComplete, '你将剑刃{劈过|划过}{狠狠地|凶猛地}他的{胸膛|躯干}上。');
  assert.deepEqual(completeSentenceView(sentence), {
    english: sentence.englishComplete,
    chinese: sentence.chineseComplete,
  });
  assert.doesNotMatch(sentence.chineseComplete, /\byou\b|across his/i);
  assert.ok(sentence.chineseComplete.indexOf('{劈过|划过}') < sentence.chineseComplete.indexOf('{狠狠地|凶猛地}'));
  assert.ok(sentence.chineseComplete.indexOf('{狠狠地|凶猛地}') < sentence.chineseComplete.indexOf('{胸膛|躯干}'));
});

test('adjacent optional fragments keep their own translated leaves and empty alternatives', () => {
  for (const [source, target] of [
    ['{One|}{Two|}', '{甲|}{乙|}'],
    ['{One|}{ Two|}', '{甲|}{ 乙|}'],
    ['{Other|{One|}{Two|}}', '{丙|{甲|}{乙|}}'],
  ]) {
    const token = '⟦Choice:01⟧';
    const rows = [{ id: 1, key: 'fight.__template__', original: `Pick ${token}.`, translation: `选${token}。`,
      stage: 3, context: `完整句子：Pick ${source}.\nSlots:\n${token} = ${source}` },
    ...[['One', '甲'], ['Two', '乙'], ['Other', '丙']].map(([original, translation], index) =>
      ({ id: index + 2, original, translation, stage: 3 }))];
    declareMembers(rows[0], ...rows.slice(1));
    const [sentence] = rebuildFile(rows);
    assert.deepEqual(completeSentenceView(sentence), { english: `Pick ${source}.`, chinese: `选${target}。` });
  }
});

test('nested combat fixture rebuilds the complete Chinese sentence from template leaves', () => {
  const context = [
    '完整句子：His {strike|blow} appears {less than full force|precise in measure}, but {already enough|more than enough}, enough to {{hit|force} you {staggering|backward|stumbling}|{draw blood|taste your own blood}}.',
    'Slots:',
    '⟦Strike:01⟧ = {strike|blow}',
    '⟦Effort:02⟧ = {less than full force|precise in measure}',
    '⟦Enough:03⟧ = {already enough|more than enough}',
    '⟦Result:04⟧ = {{hit|force} you {staggering|backward|stumbling}|{draw blood|taste your own blood}}',
  ].join('\n');
  const rows = [
    { key: 'fight.__template__', original: 'His ⟦Strike:01⟧ appears ⟦Effort:02⟧, but ⟦Enough:03⟧, enough to ⟦Result:04⟧.', translation: '他这⟦Strike:01⟧看似⟦Effort:02⟧，但⟦Enough:03⟧，足以⟦Result:04⟧。', stage: 3, context },
    { original: '⟦Strike:01⟧', translation: '{一击|一招}', stage: 3 },
    { original: '⟦Effort:02⟧', translation: '{未尽全力|分寸精准}', stage: 3 },
    { original: '⟦Enough:03⟧', translation: '{已经足够|绰绰有余}', stage: 3 },
    { original: '⟦Result:04⟧', translation: '{{打得|逼得}你{踉跄不稳|向后退去|跌跌撞撞}|{见血|尝到自己鲜血的滋味}}', stage: 3 },
  ];
  for (const row of rows.slice(1)) row.context = '所属槽位：' + row.original;
  declareMembers(rows[0], ...rows.slice(1));
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.chineseComplete, '他这{一击|一招}看似{未尽全力|分寸精准}，但{已经足够|绰绰有余}，足以{{打得|逼得}你{踉跄不稳|向后退去|跌跌撞撞}|{见血|尝到自己鲜血的滋味}}。');
});

test('malformed template translation falls back to its declared leaves without adopting an undeclared sentence', () => {
  const rows = [
    { id: 601, key: 'collapse.__template__', original: 'he ⟦Action:01⟧ now', translation: '割开', stage: 2,
      context: 'Source expression: he ⟦Action:01⟧ now\n完整句子：he {cuts|slashes} now\n包含叶子：\n⟦Action:01⟧ = {cuts|slashes}' },
    { id: 602, original: 'cuts', translation: '割开', stage: 2 },
    { id: 603, original: 'slashes', translation: '划过', stage: 2 },
    { id: 604, original: 'he cuts now', translation: '他割开了', stage: 2 },
  ];
  declareMembers(rows[0], rows[1], rows[2]);
  const [sentence, standalone] = rebuildFile(rows);
  assert.equal(sentence.kind, 'template');
  assert.equal(sentence.englishComplete, 'he {cuts|slashes} now');
  assert.equal(sentence.chineseComplete, 'he {割开|划过} now');
  assert.notEqual(sentence.chineseComplete, '割开');
  assert.equal(standalone.row.id, 604);
  assert.equal(standalone.chineseComplete, '他割开了');
});

test('token-only Chinese template preserves an explicit reordered slot sequence', () => {
  const rows = [
    {
      id: 501, key: 'aching.__body_template__',
      original: '⟦TheAchingInYour:01⟧ ⟦Empty:02⟧ ⟦Belly:03⟧ ⟦GnawsAtYouWith:04⟧',
      translation: '⟦TheAchingInYour:01⟧ ⟦GnawsAtYouWith:04⟧ ⟦Belly:03⟧ ⟦Empty:02⟧', stage: 2,
      context: [
        'Source expression: ⟦TheAchingInYour:01⟧ ⟦Empty:02⟧ ⟦Belly:03⟧ ⟦GnawsAtYouWith:04⟧',
        'Slots:',
        '⟦TheAchingInYour:01⟧ = the aching in your',
        '⟦Empty:02⟧ = empty',
        '⟦Belly:03⟧ = belly',
        '⟦GnawsAtYouWith:04⟧ = gnaws at you with',
      ].join('\n'),
    },
    { id: 502, original: 'the aching in your', translation: '你腹中的疼痛', stage: 2 },
    { id: 503, original: 'empty', translation: '空荡荡的', stage: 2 },
    { id: 504, original: 'belly', translation: '肚子', stage: 2 },
    { id: 505, original: 'gnaws at you with', translation: '啃噬着你', stage: 2 },
  ];
  declareMembers(rows[0], ...rows.slice(1));
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.kind, 'template');
  assert.equal(sentence.targetTemplate, '⟦TheAchingInYour:01⟧ ⟦GnawsAtYouWith:04⟧ ⟦Belly:03⟧ ⟦Empty:02⟧');
  assert.equal(sentence.chineseComplete, '你腹中的疼痛啃噬着你肚子空荡荡的');
  assert.ok(sentence.chineseComplete.indexOf('啃噬着你') < sentence.chineseComplete.indexOf('肚子'));
  assert.ok(sentence.chineseComplete.indexOf('肚子') < sentence.chineseComplete.indexOf('空荡荡的'));
  assert.equal(sentence.englishComplete, 'the aching in your empty belly gnaws at you with');
  assert.deepEqual(sentence.slotBindings.map(binding => binding.token), [
    '⟦TheAchingInYour:01⟧', '⟦GnawsAtYouWith:04⟧', '⟦Belly:03⟧', '⟦Empty:02⟧',
  ]);
  assert.deepEqual(sentence.slotBindings.map(binding => binding.sourceIndex), [0, 3, 2, 1]);
  assert.deepEqual(sentence.slotBindings.map(binding => binding.targetIndex), [0, 1, 2, 3]);
  assert.deepEqual(sentence.slotBindings.map(binding => binding.targetExpression), [
    '你腹中的疼痛', '啃噬着你', '肚子', '空荡荡的',
  ]);
  const model = flow.buildModel({
    ...sentence,
    source: sentence.sourceTemplate,
    templateTranslation: sentence.templateTranslation,
    mode: 'bilingual',
  });
  const slotOrder = language => [...new Set(model.languageLeaves[language]
    .map(leaf => leaf.templateToken).filter(Boolean))];
  assert.deepEqual(slotOrder('english'), [
    'TheAchingInYour:01', 'Empty:02', 'Belly:03', 'GnawsAtYouWith:04',
  ]);
  assert.deepEqual(slotOrder('chinese'), [
    'TheAchingInYour:01', 'GnawsAtYouWith:04', 'Belly:03', 'Empty:02',
  ]);
});

test('ordinary sentences keep a distinct source and translation complete pair', () => {
  const [sentence] = rebuildFile([{ original: 'A plain line.', translation: '普通的一句。', stage: 3 }]);
  assert.equal(sentence.kind, 'plain');
  assert.equal(sentence.sourceTemplate, undefined);
  assert.equal(sentence.targetTemplate, undefined);
  assert.equal(sentence.englishComplete, 'A plain line.');
  assert.equal(sentence.chineseComplete, '普通的一句。');
  assert.deepEqual(completeSentenceView(sentence), { english: 'A plain line.', chinese: '普通的一句。' });
});

test('canonical template without a target template stays visible using source template fallback', () => {
  const rows = [{
    key: 'Sorcery2.armoured_wolf.missing.__template__',
    original: 'you ⟦Slash:01⟧ across his chest.', translation: '', stage: 0,
    context: '完整句子：you {slash|cut} across his chest.\n包含叶子：\n⟦Slash:01⟧ = {slash|cut}',
  },
  { original: 'slash', translation: '劈过', stage: 3 },
  { original: 'cut', translation: '划过', stage: 3 }];
  declareMembers(rows[0], ...rows.slice(1));
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.equal(result[0].kind, 'template');
  assert.equal(result[0].targetTemplate, '');
  assert.equal(result[0].chineseComplete, 'you {劈过|划过} across his chest.');
  assert.equal(result[0].fallbackStatus, 'source-template');
  assert.deepEqual(result[0].fallback, { used: true, targetTemplate: true, leaves: [] });
});

test('partially translated template leaves preserve untranslated source choices in deterministic order', () => {
  const rows = [{
    key: 'partial.__template__', original: 'A ⟦Move:01⟧ then ⟦Mood:02⟧.',
    translation: '先⟦Move:01⟧，然后⟦Mood:02⟧。', stage: 0,
    context: '完整句子：A {turn|wait} then {quietly|boldly}.\n包含叶子：\n⟦Move:01⟧ = {turn|wait}\n⟦Mood:02⟧ = {quietly|boldly}',
  },
  { original: 'turn', translation: '转身', stage: 3 },
  { original: 'wait', translation: '', stage: 0 },
  { original: 'quietly', translation: '悄悄地', stage: 3 },
  { original: 'boldly', translation: '', stage: 0 }];
  declareMembers(rows[0], ...rows.slice(1));
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.chineseComplete, '先{转身|wait}，然后{悄悄地|boldly}。');
  assert.equal(sentence.fallbackStatus, 'partial-leaves');
  assert.deepEqual(sentence.fallback.leaves, ['wait', 'boldly']);
});

test('fully untranslated plain content remains visible with explicit fallback state', () => {
  const [sentence] = rebuildFile([{ key: 'plain', original: 'Nothing translated yet.', translation: '', stage: 0 }]);
  assert.equal(sentence.kind, 'plain');
  assert.equal(sentence.englishComplete, 'Nothing translated yet.');
  assert.equal(sentence.chineseComplete, 'Nothing translated yet.');
  assert.equal(sentence.fallbackStatus, 'untranslated');
  assert.deepEqual(sentence.fallback, { used: true, targetTemplate: false, leaves: ['Nothing translated yet.'] });
});

test('duplicate slot identity invalidates a translated template without hiding its visible leaves', () => {
  const rows = [{
    key: 'duplicate.__body_template__', original: '⟦One:01⟧ and ⟦Two:02⟧',
    translation: '⟦One:01⟧、⟦One:01⟧和⟦Two:02⟧', stage: 3,
    context: '完整句子：{one} and {two}\n包含叶子：\n⟦One:01⟧ = one\n⟦Two:02⟧ = two',
  }, { original: 'one', translation: '一', stage: 3 }, { original: 'two', translation: '二', stage: 3 }];
  declareMembers(rows[0], ...rows.slice(1));
  const result = rebuildFile(rows);
  assert.deepEqual(result.map(sentence => [sentence.source, sentence.translation]), [
    ['one', '一'],
    ['two', '二'],
  ]);
  assert.equal(result.authorDiagnostics[0].authorTargetIssues[0].reason, 'source-proof-required');
});

test('foreign slot identity invalidates a translated template without hiding its visible leaves', () => {
  const rows = [{
    key: 'foreign.__body_template__', original: '⟦One:01⟧ and ⟦Two:02⟧',
    translation: '⟦One:01⟧、⟦Two:02⟧和⟦Three:03⟧', stage: 3,
    context: '完整句子：{one} and {two}\n包含叶子：\n⟦One:01⟧ = one\n⟦Two:02⟧ = two',
  }, { original: 'one', translation: '一', stage: 3 }, { original: 'two', translation: '二', stage: 3 }];
  declareMembers(rows[0], ...rows.slice(1));
  assert.deepEqual(rebuildFile(rows).map(sentence => [sentence.source, sentence.translation]), [
    ['one', '一'],
    ['two', '二'],
  ]);
});

test('untranslated real-text leaf remains visible when its invalid template cannot materialize', () => {
  const rows = [{
    key: 'invalid.__body_template__', original: 'A ⟦One:01⟧', translation: '甲', stage: 3,
    context: '完整句子：A {one}\n包含叶子：\n⟦One:01⟧ = one',
  }, { key: 'invalid.one', original: 'one', translation: '', stage: 0 }];
  declareMembers(rows[0], rows[1]);
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.equal(result[0].row.key, 'invalid.one');
  assert.equal(result[0].fallbackStatus, 'untranslated');
});

test('translated real-text row remains visible when its invalid template cannot materialize', () => {
  const rows = [{
    key: 'invalid.__body_template__', original: 'A ⟦One:01⟧', translation: '甲', stage: 3,
    context: '完整句子：A one\n包含叶子：\n⟦One:01⟧ = one',
  }, {
    key: 'invalid.one', original: 'one', translation: '一', stage: 3,
    context: '完整句子：A one',
  }];
  declareMembers(rows[0], rows[1]);
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.equal(result[0].row.key, 'invalid.one');
  assert.equal(result[0].translation, '一');
});

test('an explicit empty-slot expression removes only its token', () => {
  const rows = [{
    key: 'empty-slot.__body_template__', original: 'A⟦Empty:01⟧B',
    translation: '甲⟦Empty:01⟧乙', stage: 3,
    context: '例句：AB\n空值例句：AB\n完整句子：AB\n包含叶子：\n⟦Empty:01⟧ = ∅',
  }];
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.translation, '甲乙');
});

test('only the draft skeleton falls back, approved identical and empty targets take effect', () => {
  const rows = [
    { original: '⟦Name:01⟧', translation: '⟦Name:01⟧', stage: 0, context: '完整句子：Hello ⟦Name:01⟧' },
    { original: 'Hello', translation: 'Hello', stage: 2, context: '完整句子：Hello' },
    { original: 'World', translation: '', stage: 2, context: '完整句子：World' },
  ];
  const result = rebuildFile(rows);
  assert.equal(result.length, 3);
  assert.deepEqual(result.map(sentence => sentence.chineseComplete), ['⟦Name:01⟧', 'Hello', '']);
  assert.deepEqual(result.map(sentence => sentence.fallbackStatus), ['untranslated', 'none', 'none']);
  assert.deepEqual(result.map(sentence => sentence.fallback.used), [true, false, false]);
});

test('rebuildFile accepts API wrappers and groups by file', () => {
  const page = { results: [
    { original: 'Hello', translation: '你好', stage: 2, file: 'a.txt', context: '完整句子：Hello' },
    { original: 'Bye', translation: '再见', stage: 2, file: 'b.txt', context: '完整句子：Bye' },
  ] };
  const result = rebuildFile(page);
  assert.equal(result.length, 2);
  assert.deepEqual(result.map(row => row.translation), ['你好', '再见']);
});

test('body template expands Hurry choices and preserves a separate row with the same source expression', () => {
  const bodySource = 'You ⟦Hurry:01⟧ with the Sergeant to the training ground, and he wraps the base of his staff in leather.';
  const rows = [
    {
      id: 1, key: 'tutorial.__body_template__', original: bodySource,
      translation: '你⟦Hurry:01⟧和士长前往训练场，他用皮革把手杖底部包裹起来。', stage: 2,
      context: `Source expression: ${bodySource}\nSlots:\n⟦Hurry:01⟧ = {hurry|walk}`,
    },
    { id: 2, key: 'hurry', original: 'hurry', translation: '快步赶往', stage: 2 },
    { id: 3, key: 'walk', original: 'walk', translation: '步行至', stage: 2 },
    {
      id: 4, key: 'separate', original: 'You {hurry|walk} with the Sergeant to the training ground, and he wraps the base of his staff in leather.',
      translation: '你随士长{快步赶往|步行至}前往训练场，他用皮革把手杖底部包裹起来。',
      stage: 2,
      context: '完整句子：You {hurry|walk} with the Sergeant to the training ground, and he wraps the base of his staff in leather.',
    },
  ];
  declareMembers(rows[0], rows[1], rows[2]);
  const result = rebuildFile(rows);
  assert.equal(result.length, 2);
  assert.equal(result[0].source, bodySource);
  assert.equal(result[0].translation, '你{快步赶往|步行至}和士长前往训练场，他用皮革把手杖底部包裹起来。');
  assert.equal(result[1].row.id, 4);
  assert.equal(result[1].translation, rows[3].translation);
});

test('nested YouNod and Indicate legacy templates are resolved into one Chinese parent', () => {
  const parentSource = '⟦YouNod:01⟧<br><br>“⟦ReadyYourGuard:02⟧”';
  const indicateSource = 'You {indicate|motion|gesture|wave} for him to {take his|move into|get back into} {place|position}.';
  const rows = [
    {
      id: 10, key: 'repeat.__body_template__', original: parentSource,
      translation: '⟦YouNod:01⟧<br><br>“⟦ReadyYourGuard:02⟧”', stage: 2,
      context: [
        `Source expression: ${parentSource}`, 'Slots:',
        "⟦YouNod:01⟧ = {You nod.|'{Another|Let's try another} round.'|You {indicate|motion|gesture|wave} for him to {take his|move into|get back into} {place|position}.}",
        '⟦ReadyYourGuard:02⟧ = {Ready your guard.|Engage me.}',
      ].join('\n'),
    },
    { id: 11, key: 'nod', original: 'You nod.', translation: '你点点头。', stage: 2 },
    { id: 12, key: 'guard', original: 'Ready your guard.', translation: '做好防御准备。', stage: 2 },
    { id: 13, key: 'engage', original: 'Engage me.', translation: '向我进攻。', stage: 2 },
    {
      id: 14, key: 'another', original: "'{Another|Let's try another} round.'", translation: "'{再来|再试一次}回合。'", stage: 2,
    },
    { id: 15, key: 'indicate', original: indicateSource, translation: '你{示意|打手势让|比划着让|挥手让}他{站到指定|进入指定|回到指定}{位置|阵地}。', stage: 2 },
  ];
  declareMembers(rows[0], ...rows.slice(1));
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.equal(result[0].source, parentSource);
  assert.equal(
    result[0].translation,
    "{你点点头。|'{再来|再试一次}回合。'|你{示意|打手势让|比划着让|挥手让}他{站到指定|进入指定|回到指定}{位置|阵地}。}<br><br>“{做好防御准备。|向我进攻。}”",
  );
});

test('nested body templates emit only the owning parent sentence', () => {
  const rows = [
    {
      id: 100, key: 'parent.__body_template__',
      original: 'A ⟦Outer:01⟧.', translation: '甲⟦Outer:01⟧。', stage: 2,
      context: [
        'Source expression: A ⟦Outer:01⟧.', 'Slots:',
        '⟦Outer:01⟧ = {B {x|y}|C}',
      ].join('\n'),
    },
    {
      id: 101, key: 'child.__body_template__',
      original: 'B ⟦Inner:01⟧', translation: '乙⟦Inner:01⟧', stage: 2,
      context: [
        'Source expression: B ⟦Inner:01⟧', 'Slots:',
        '⟦Inner:01⟧ = {x|y}',
      ].join('\n'),
    },
    { id: 102, original: 'x', translation: '艾', stage: 2 },
    { id: 103, original: 'y', translation: '伊', stage: 2 },
  ];
  declareMembers(rows[0], rows[1]);
  declareMembers(rows[1], rows[2], rows[3]);
  const result = rebuildFile(rows);
  assert.equal(result.length, 1, 'a child body is part of its parent, not another sentence');
  assert.equal(result[0].row.id, 100);
  assert.equal(result[0].translation, '甲{乙{艾|伊}|C}。');
  assert.deepEqual(result[0].rows.map(row => row.id), [100, 101, 102, 103]);
  const selected = rebuildCurrent(rows, rows[3], { fastIndex: buildFastIndex(rows) });
  assert.equal(selected.row.id, 100);
  assert.equal(selected.translation, result[0].translation);
  return rebuildFileAsync(rows, { schedule: callback => callback() }).then(asynchronous => {
    assert.equal(asynchronous.length, 1);
    assert.equal(asynchronous[0].row.id, 100);
    assert.deepEqual(asynchronous[0].rows.map(row => row.id), [100, 101, 102, 103]);
  });
});

test('YouSeemToRemember keeps an empty breathlessness branch', () => {
  const source = "'⟦YouSeemToRemember:01⟧,' the Sergeant says⟦Breathlessly:02⟧. '⟦Good:03⟧! Another round?'";
  const rows = [
    {
      id: 20, key: 'done.__body_template__', original: source,
      translation: '“⟦YouSeemToRemember:01⟧，”士长⟦Breathlessly:02⟧。“⟦Good:03⟧！再来一回合？”', stage: 2,
      context: [
        `Source expression: ${source}`, 'Slots:',
        '⟦YouSeemToRemember:01⟧ = {You seem to remember the basics|Good, good|You seem uncertain}',
        '⟦Breathlessly:02⟧ = {, breathlessly| with a smile|}',
        '⟦Good:03⟧ = {Good|Excellent}',
      ].join('\n'),
    },
    { original: 'You seem to remember the basics', translation: '看来你还记得基本功', stage: 2 },
    { original: 'Good, good', translation: '很好，很好', stage: 2 },
    { original: 'You seem uncertain', translation: '你看起来犹豫不决', stage: 2 },
    { original: ', breathlessly', translation: '，气喘吁吁地说道', stage: 2 },
    { original: ' with a smile', translation: '，脸上挂着微笑', stage: 2 },
    { original: 'Good', translation: '很好', stage: 2 },
    { original: 'Excellent', translation: '太棒了', stage: 2 },
  ];
  declareMembers(rows[0], ...rows.slice(1));
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.equal(
    result[0].translation,
    '“{看来你还记得基本功|很好，很好|你看起来犹豫不决}，”士长{，气喘吁吁地说道|，脸上挂着微笑|}。“{很好|太棒了}！再来一回合？”',
  );
});

test('sentence helpers resolve current row, proximity context, and slot leaf rows', () => {
  const rows = [
    { id: 10, key: 'first', original: 'First', translation: '第一句', stage: 2, context: '完整句子：First' },
    { id: 11, key: 'body.__body_template__', original: 'You ⟦Name:01⟧.', translation: '你⟦Name:01⟧。', stage: 2,
      context: 'Source expression: You ⟦Name:01⟧.\nSlots:\n⟦Name:01⟧ = {enter|leave}' },
    { id: 12, key: 'enter', original: 'enter', translation: '进入', stage: 2 },
    { id: 13, key: 'leave', original: 'leave', translation: '离开', stage: 2 },
    { id: 14, key: 'last', original: 'Last', translation: '最后一句', stage: 2, context: '完整句子：Last' },
  ];
  declareMembers(rows[1], rows[2], rows[3]);
  const sentences = rebuildFile(rows);
  const current = rows.find(row => row.id === 12);
  const candidates = findSentenceCandidates(sentences, current);
  assert.equal(candidates[0].row.id, 11);
  const context = getSentenceContext(sentences, candidates[0], 2);
  assert.equal(context.current, candidates[0]);
  assert.equal(context.total, sentences.length);
  const slots = mapSentenceSlots(candidates[0], rows);
  assert.equal(slots.byToken['⟦Name:01⟧'].row.id, 12);
  assert.deepEqual(slots.byToken['⟦Name:01⟧'].candidates.map(row => row.id), [12, 13]);
});

test('postpositive review-only roots remain visible without runtime leaf rows', () => {
  const root = {
    key: 's2.buildingBlocks.person.1.then.__postpositive_template__',
    original: ' ⟦Article:01⟧ little girl ⟦YouMet:02⟧',
    translation: '', stage: 0,
    context: [
      'Source expression: {BuildingBlock:article} little girl {you met|∅}',
      'Slots:',
      '⟦Article:01⟧ = {BuildingBlock:article}',
      '⟦YouMet:02⟧ = {you met|∅}',
    ].join('\n'),
  };
  const [sentence] = rebuildFile([root]);
  assert.equal(sentence.kind, 'template');
  assert.equal(sentence.row.key, root.key);
  assert.deepEqual(sentence.rows.map(row => row.key), [root.key]);
  assert.equal(sentence.sourceTemplate, root.original.trim());
  assert.equal(sentence.chineseComplete, '⟦Article:01⟧ little girl {you met|}');
});

test('candidate ordering remains stable for large sentence lists', () => {
  const rows = Array.from({ length: 1200 }, (_, index) => ({
    id: 10000 + index,
    key: `line-${index}`,
    original: `Line ${index}`,
    translation: `译文 ${index}`,
    stage: 2,
  }));
  const sentences = rebuildFile(rows);
  const current = rows[937];
  const candidates = findSentenceCandidates(sentences, current);
  assert.equal(candidates.length, 1);
  assert.equal(candidates[0].row.id, current.id);
});

test('flow nodes resolve token and fixed text rows without losing sentence order', () => {
  const rows = [
    { id: 10, key: 'body.__body_template__', original: 'You ⟦Name:01⟧.', translation: '你⟦Name:01⟧。', stage: 2,
      context: 'Source expression: You ⟦Name:01⟧.\nSlots:\n⟦Name:01⟧ = {enter|leave}' },
    { id: 11, key: 'enter', original: 'enter', translation: '进入', stage: 2 },
    { id: 12, key: 'leave', original: 'leave', translation: '离开', stage: 2 },
  ];
  declareMembers(rows[0], rows[1], rows[2]);
  const [sentence] = rebuildFile(rows);
  const tokenRows = rowsForFlowEntry(sentence, { english: { type: 'token', value: 'Name:01' } }, rows);
  assert.deepEqual(tokenRows.map(row => row.id), [11, 12]);
  const fixedRows = rowsForFlowEntry(sentence, { english: { type: 'text', value: 'You ' } }, rows);
  assert.equal(fixedRows[0].id, 10);
});

test('flow navigation keeps fixed nodes on the current template and token rows in sentence proximity', () => {
  const body = {
    id: 20, original: 'You ⟦Name:01⟧.', translation: '你⟦Name:01⟧。', __rowIndex: 80,
    context: 'Source expression: You ⟦Name:01⟧.\nSlots:\n⟦Name:01⟧ = {enter|leave}',
  };
  const nearby = { id: 21, original: 'enter', translation: '进入', __rowIndex: 81 };
  const duplicate = { id: 22, original: '⟦Name:01⟧', translation: '远处的名字', __rowIndex: 1 };
  const sentence = {
    row: body,
    rows: [body, nearby],
    slotBindings: [slotBinding('⟦Name:01⟧', '{enter|leave}', [nearby])],
    context: {
      sourceExpression: 'You ⟦Name:01⟧.',
      fullSentence: 'You ⟦Name:01⟧.',
      slots: [{ token: '⟦Name:01⟧', expression: '{enter|leave}' }],
    },
  };
  const tokenRows = rowsForFlowEntry(sentence, { english: { type: 'token', value: 'Name:01' } }, [duplicate]);
  assert.equal(tokenRows[0].id, 21);
  const fixedRows = rowsForFlowEntry(sentence, { english: { type: 'text', value: 'You ' } }, [
    { id: 23, original: 'You enter', translation: '重复片段' },
  ]);
  assert.equal(fixedRows[0].id, 20);
});

test('current template and untranslated slot rows map by key to root and all owned leaves', () => {
  const body = {
    id: 100, key: 'body.__body_template__', original: 'Pick ⟦Choice:01⟧.', translation: '选择⟦Choice:01⟧。', __rowIndex: 0,
    context: 'Source expression: Pick ⟦Choice:01⟧.\nSlots:\n⟦Choice:01⟧ = {same|other}',
  };
  const slot = { id: 101, key: 'choice.slot', original: '⟦Choice:01⟧', translation: '', stage: 0, __rowIndex: 1 };
  const same = { id: 102, key: 'choice.same', original: 'same', translation: '相同', __rowIndex: 2 };
  const sentence = { row: body, rows: [body, slot, same], context: currentRowContext(body),
    slotBindings: [slotBinding('⟦Choice:01⟧', '{same|other}', [slot, same])] };
  const model = flow.buildModel({ ...sentence, source: body.original, templateTranslation: body.translation, mode: 'bilingual' });

  const templateTarget = flowTargetForRow(sentence, { id: 999, key: 'body.__body_template__', original: 'wrong duplicate' }, model, [slot, same]);
  assert.deepEqual(new Set(templateTarget.paths), new Set([
    'english:root', 'chinese:root',
    ...model.languageLeaves.english.map(entry => `english:${entry.path}`),
    ...model.languageLeaves.chinese.map(entry => `chinese:${entry.path}`),
  ]));
  const target = flowTargetForRow(sentence, { id: 999, key: 'choice.slot', original: 'same' }, model, [slot, same]);
  assert.equal(target.kind, 'slot');
  assert.equal(target.paths.length, 4);
  assert.ok(target.paths.every((path) => {
    const [language, rawPath] = path.split(/:(.*)/s);
    return model.languageLeaves[language].find(entry => entry.path === rawPath).templateToken === 'Choice:01';
  }));
});

test('duplicate leaf text selects the occurrence owned by the exact row identity', () => {
  const body = {
    id: 200, key: 'repeat.__body_template__', original: '⟦One:01⟧ then ⟦Two:02⟧', translation: '⟦One:01⟧然后⟦Two:02⟧', __rowIndex: 0,
    context: 'Source expression: ⟦One:01⟧ then ⟦Two:02⟧\nSlots:\n⟦One:01⟧ = {same|first}\n⟦Two:02⟧ = {same|second}',
  };
  const first = { id: 201, key: 'one.same', original: 'same', translation: '第一处', __rowIndex: 1 };
  const second = { id: 202, key: 'two.same', original: 'same', translation: '', stage: 0, __rowIndex: 3 };
  const rows = [body, first, { id: 203, key: 'one.first', original: 'first', translation: '第一', __rowIndex: 2 }, second];
  const sentence = { row: body, rows, context: currentRowContext(body), slotBindings: [
    slotBinding('⟦One:01⟧', '{same|first}', [first, rows[2]]), slotBinding('⟦Two:02⟧', '{same|second}', [second], 1),
  ] };
  const model = flow.buildModel({ ...sentence, source: body.original, templateTranslation: body.translation, mode: 'bilingual' });
  const sameLeaves = model.leaves.filter(entry => entry.english?.type === 'text' && entry.english.value === 'same');
  assert.equal(sameLeaves.length, 2);
  const target = flowTargetForRow(sentence, { id: 999, key: 'two.same', original: 'same' }, model, rows);
  assert.equal(target.paths.length, 2);
  assert.ok(target.paths.some(path => path === `english:${sameLeaves[1].english.path}`));
  assert.ok(target.paths.every(path => {
    const [language, rawPath] = path.split(/:(.*)/s);
    return model.languageLeaves[language].find(entry => entry.path === rawPath).templateToken === 'Two:02';
  }), 'duplicate source text remains constrained to the exact row slot in both languages');
  assert.equal(flowTargetForRow(sentence, { id: 202, key: 'missing.key', original: 'same' }, model, rows), null,
    'a numeric page id cannot override a mismatching ParaTranz key');
  assert.equal(flowTargetForRow(sentence, { original: 'same' }, model, rows), null,
    'source text alone is never a row identity');
});

test('sentence candidates require key or explicit id and never fall back to equal original text', () => {
  const sentences = [
    { row: { id: 301, key: 'same.one', original: 'Same English', translation: '译文一' }, rows: [{ id: 301, key: 'same.one', original: 'Same English' }] },
    { row: { id: 302, key: 'same.two', original: 'Same English', translation: '译文二' }, rows: [{ id: 302, key: 'same.two', original: 'Same English' }] },
  ];
  assert.equal(findSentenceCandidates(sentences, { id: 999, key: 'same.two', original: 'Same English' })[0], sentences[1]);
  assert.deepEqual(findSentenceCandidates(sentences, { original: 'Same English' }), []);
  assert.deepEqual(findSentenceCandidates(sentences, { id: 301, original: 'Wrong source' }), [],
    'API ids are navigation metadata, not reconstruction identity');
});

test('slot navigation retains an untranslated key and excludes equal-source rows with other keys', () => {
  const body = {
    id: 400, key: 'choice.__body_template__', original: 'Pick ⟦Choice:01⟧.', translation: '选择⟦Choice:01⟧。', __rowIndex: 0,
    context: 'Source expression: Pick ⟦Choice:01⟧.\nSlots:\n⟦Choice:01⟧ = same',
  };
  const untranslated = { id: 401, key: 'choice.same', original: 'same', translation: '', stage: 0, __rowIndex: 1 };
  const collision = { id: 402, key: 'other.same', original: 'same', translation: '另一句译文', __rowIndex: 2 };
  const sentence = { row: body, rows: [body, untranslated], context: currentRowContext(body),
    slotBindings: [slotBinding('⟦Choice:01⟧', 'same', [untranslated])] };
  const rows = rowsForFlowEntry(sentence, { english: { type: 'token', value: 'Choice:01' } }, [untranslated, collision]);
  assert.deepEqual(rows.map(row => row.key), ['choice.same']);
  assert.equal(rows[0].translation, '');
});

test('same key across pages is disambiguated by fileId and rowIndex in slot ownership', () => {
  const body = {
    key: 'body.__body_template__', fileId: 12, rowIndex: 100, original: '⟦Choice:01⟧', translation: '⟦Choice:01⟧',
    context: 'Source expression: ⟦Choice:01⟧\nSlots:\n⟦Choice:01⟧ = same',
  };
  const owned = { key: 'shared.same', fileId: 12, rowIndex: 101, original: 'same', translation: '' };
  const otherPage = { key: 'shared.same', fileId: 13, rowIndex: 1, original: 'same', translation: '错误页' };
  const sentence = { row: body, rows: [body, owned], context: currentRowContext(body),
    slotBindings: [slotBinding('⟦Choice:01⟧', 'same', [owned])] };
  const mapped = mapSentenceSlots(sentence, [otherPage, owned]);
  assert.deepEqual(mapped.byToken['⟦Choice:01⟧'].candidates.map(row => [row.fileId, row.rowIndex]), [[12, 101]]);
  const model = flow.buildModel({ ...sentence, source: body.original, templateTranslation: body.translation, mode: 'bilingual' });
  const target = flowTargetForRow(sentence, { ...owned, translation: '当前页' }, model, [otherPage, owned]);
  assert.ok(target.paths.every(path => !path.includes('错误页')));
  assert.deepEqual(new Set(target.paths.map(path => path.split(':', 1)[0])), new Set(['english', 'chinese']));
});

test('current row maps translated and untranslated fallback leaves in single-language mode', () => {
  const body = {
    id: 500, key: 'choice.__body_template__', original: '⟦Choice:01⟧', translation: '⟦Choice:01⟧', __rowIndex: 0,
    context: 'Source expression: ⟦Choice:01⟧\nSlots:\n⟦Choice:01⟧ = {ready|waiting}',
  };
  const translated = { id: 501, key: 'choice.ready', original: 'ready', translation: '就绪', __rowIndex: 1 };
  const fallback = { id: 502, key: 'choice.waiting', original: 'waiting', translation: '', stage: 0, __rowIndex: 2 };
  const rows = [body, translated, fallback];
  const sentence = {
    row: body,
    rows,
    context: currentRowContext(body),
    slotBindings: [{
      token: '⟦Choice:01⟧',
      sourceIndex: 0,
      sourceExpression: '{ready|waiting}',
      targetExpression: '{就绪|waiting}',
      rows: [translated, fallback],
    }],
  };
  const chineseModel = flow.buildModel({ ...sentence, source: body.original, templateTranslation: body.translation, mode: 'chinese' });

  const translatedTarget = flowTargetForRow(sentence, translated, chineseModel, rows, 'chinese');
  const fallbackTarget = flowTargetForRow(sentence, fallback, chineseModel, rows, 'chinese');
  assert.equal(translatedTarget.paths.length, 1);
  assert.equal(fallbackTarget.paths.length, 1);
  assert.match(translatedTarget.paths[0], /^chinese:/);
  assert.match(fallbackTarget.paths[0], /^chinese:/);
  const translatedPath = translatedTarget.paths[0].replace(/^chinese:/, '');
  const fallbackPath = fallbackTarget.paths[0].replace(/^chinese:/, '');
  assert.equal(chineseModel.languageLeaves.chinese.find(leaf => leaf.path === translatedPath).value, '就绪');
  assert.equal(chineseModel.languageLeaves.chinese.find(leaf => leaf.path === fallbackPath).value, 'waiting');

  const englishModel = flow.buildModel({ ...sentence, source: body.original, templateTranslation: body.translation, mode: 'english' });
  const englishTarget = flowTargetForRow(sentence, translated, englishModel, rows, 'chinese');
  assert.equal(englishTarget.paths.length, 1);
  assert.match(englishTarget.paths[0], /^english:/, 'single-language mode follows the visible tree, not stale language state');
});

test('every visible non-structural row is claimed by identity or emitted as its own fallback', async () => {
  const context = [
    '完整句子：Go ⟦Move:01⟧ now.',
    'Slots:',
    '⟦Move:01⟧ = {left|right}',
  ].join('\n');
  const rows = [
    {
      id: 700, key: 'move.__body_template__', original: 'Go ⟦Move:01⟧ now.',
      translation: '现在⟦Move:01⟧。', stage: 2, context,
    },
    { id: 701, key: 'move.left', original: 'left', translation: '向左', stage: 2, context },
    { id: 702, key: 'move.right', original: 'right', translation: '', stage: 0, context },
    { fileId: 44, original: 'Visible fixed text.', translation: '可见固定文本。', stage: 2 },
    { id: 704, key: 'review.only', original: 'Review-only fixed text.', translation: '', stage: -1 },
    { id: 705, key: 'repeat.first', original: 'Repeated fixed text.', translation: '第一处。', stage: 2 },
    { id: 706, key: 'repeat.second', original: 'Repeated fixed text.', translation: '', stage: 0 },
    { id: 707, key: 'blank.source', original: '', translation: '不可见', stage: 2 },
  ];
  declareMembers(rows[0], rows[1], rows[2]);
  const expectedIdentity = index => rowIdentityKey({ ...rows[index], __rowIndex: index });
  const assertCoverage = rebuilt => {
    const covered = rebuilt.flatMap(sentence => sentence.rows).map(row => rowIdentityKey(row));
    assert.deepEqual(new Set(covered), new Set([0, 1, 2, 3, 4, 5, 6].map(expectedIdentity)));
    assert.equal(covered.length, new Set(covered).size, 'no equal-source row is claimed twice');
    const fallbacks = rebuilt.filter(sentence => sentence.kind === 'plain');
    assert.deepEqual(fallbacks.map(sentence => rowIdentityKey(sentence.row)), [3, 4, 5, 6].map(expectedIdentity));
    assert.deepEqual(fallbacks.map(sentence => sentence.chineseComplete), [
      '可见固定文本。',
      'Review-only fixed text.',
      '第一处。',
      'Repeated fixed text.',
    ]);
  };

  const synchronous = rebuildFile(rows);
  assertCoverage(synchronous);
  const keyless = synchronous.find(sentence => sentence.row.fileId === 44).row;
  assert.equal(sameRow(keyless, { fileId: 44, rowIndex: 3, original: 'different text' }), true);
  assert.equal(sameRow(keyless, { fileId: 44, rowIndex: 4, original: keyless.original }), false);
  const asynchronous = await rebuildFileAsync(rows, { schedule: callback => callback() });
  assertCoverage(asynchronous);
});

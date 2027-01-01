import test from 'node:test';
import assert from 'node:assert/strict';
import writeback from '../userscript/49-writeback.js';
import flow from '../userscript/40-flow.js';
import sentences from '../userscript/30-sentences.js';
import reviewExport from '../userscript/48-export.js';

const { buildFastIndex, currentRowContext, rebuildFile, rebuildFileAsync, rebuildCurrent,
  findSentenceCandidates, getSentenceContext, mapSentenceSlots, rowsForFlowEntry, flowTargetForRow,
  completeSentenceView, rowIdentityKey, sameRow } = sentences;

function declareMembers(owner, ...members) {
  const references = members.map(member => {
    member.key ??= owner.key + '.leaf.' + (member.id ?? member.original);
    return { key: member.key, original: member.original };
  });
  owner.context += '\nTemplate members: ' + JSON.stringify(references);
}

function group(original, translation, expressions, leaves, options = {}) {
  const tokens = original.match(/⟦[^⟧]+⟧/g);
  const slots = tokens.map((token, i) => token + ' = ' + expressions[i]);
  const full = original.replace(/⟦[^⟧]+⟧/g, token => expressions[tokens.indexOf(token)]);
  const heading = options.legacy ? 'Source expression: ' + original : '完整句子：' + full;
  const context = [options.example, heading, 'Slots:', ...slots].filter(Boolean).join('\n');
  const root = { id: 1, key: options.key || 'line.__body_template__', original, translation, stage: options.stage ?? 3, context };
  const members = leaves.map(([original, translation, extra], index) =>
    ({ id: index + 2, original, translation, stage: translation ? 3 : 0, ...extra }));
  if (members.length && !options.bindings) declareMembers(root, ...members);
  return [root, ...members];
}

test('all six API orders resolve both leaves and root to one complete sentence', () => {
  for (const order of ['012', '021', '102', '120', '201', '210']) {
    const source = group('A ⟦X:01⟧.', 'A⟦X:01⟧.', ['{foo|bar}'], [['foo', '甲'], ['bar', '乙']], { stage: 0 });
    const rows = Array.from(order, (i, __rowIndex) => ({ ...source[i], __rowIndex, __file: 'Sorcery1/FightScenes/mixed.json' }));
    const result = rebuildFile(rows);
    assert.equal(result.length, 1);
    for (const sentence of [...result, ...rows.map(row => rebuildCurrent(rows, row))]) {
      assert.equal(sentence.row.id, 1);
      assert.deepEqual(sentence.rows.map(r => r.id).sort(), [1, 2, 3]);
      assert.match(sentence.chineseComplete, /甲/);
      assert.match(sentence.chineseComplete, /乙/);
    }
  }
});

test('shared headings keep standalone battle rows and punctuation in API order', () => {
  const context = '例句：Growling and muttering the Ogre.\n完整句子：{Growling|Muttering} and muttering the Ogre.';
  const rows = [['0.2', ' Ogre ', '食人魔'], ['1.1', ' and ', '一边'], ['1.3', ' the Ogre', '，']]
    .map(([suffix, original, translation], __rowIndex) => ({ key: 'BB.progress_fight.2.then.1.cyc.' + suffix,
      original, translation, context, stage: 2, fileId: 'ptpart-001', __rowIndex }));
  const result = rebuildFile(rows, { path: 'ptpart-001' });
  const current = rebuildCurrent(rows, rows[2], { fastIndex: buildFastIndex(rows) });
  assert.equal(current.englishComplete, rows[2].original);
  const plan = writeback.reverseMapInput(current, rows, '改过的第二行。', 'complete');
  assert.ok(plan.ok);
  assert.deepEqual(plan.updates.map(update => [update.row.key, update.translation, update.stage]), [[rows[2].key, '改过的第二行。', '']]);
  assert.equal(rows[0].translation, '食人魔');
  assert.deepEqual(result.map(sentence => sentence.translation), ['食人魔', '一边', '，']);
  for (const hit of [rebuildCurrent(rows, rows[2]), findSentenceCandidates(result, rows[2])[0]]) {
    assert.partialDeepStrictEqual(hit, { row: { key: rows[2].key }, translation: '，' });
  }
});

test('ordered slot context, examples and English fallback distinguish CJK token names from values', () => {
  const original = 'English ⟦名字:01⟧';
  for (const [heading, expression, sourceExpression, tokens] of [
    ['完整句子：', '中文叶子', '', []], ['Source expression: ', '{left|right}', original, ['⟦名字:01⟧']],
  ]) {
    const row = Object.freeze({ original, context: heading + '中文固定 ⟦名字:01⟧\nSlots:\n⟦名字:01⟧ = ' + expression });
    const context = currentRowContext(row);
    assert.equal(currentRowContext(row), context);
    assert.partialDeepStrictEqual(context, { fullSentence: original, sourceExpression });
    assert.deepEqual(context.tokens, tokens);
    assert.deepEqual(context.slots, tokens.map(token => ({ token, expression })));
  }
  const rows = group('Before ⟦Optional:01⟧ after ⟦Action:02⟧.', '先⟦Action:02⟧，再⟦Optional:01⟧。',
    ['{quietly|}', '{turns left|waits}'], [['quietly', '悄悄地'], ['turns left', '向左转'], ['waits', '等待']],
    { example: '例句：Before quietly after turns left.\n空值例句：Before  after turns left.' });
  const english = 'Before {quietly|} after {turns left|waits}.';
  const chinese = '先{向左转|等待}，再{悄悄地|}。';
  assert.partialDeepStrictEqual(currentRowContext(rows[0]), { fullSentence: english, sourceExpression: '',
    example: 'Before quietly after turns left.', emptyExample: 'Before  after turns left.', tokens: ['⟦Optional:01⟧', '⟦Action:02⟧'] });
  const result = rebuildFile(rows);
  assert.equal(result.length, 1);
  assert.partialDeepStrictEqual(result[0], { source: english, translation: chinese, templateTranslation: rows[0].translation });
  assert.deepEqual(completeSentenceView(result[0]), { english, chinese });
});

test('literal and empty slots, combat and fallback templates keep exact bilingual output', () => {
  const cases = [
    ['You enter ⟦Name:01⟧.', '你进入⟦Name:01⟧。', ['the tower'],
      [['⟦Name:01⟧', '高塔', { context: '所属槽位：⟦Name:01⟧' }]], '你进入高塔。'],
    ['⟦TheMonster:01⟧ rushes.', '这个⟦TheMonster:01⟧冲来.', ['[The monster]'], [], '这个冲来.'],
    ['A⟦Empty:01⟧B', '甲⟦Empty:01⟧乙', ['∅'], [], '甲乙'],
    ['you ⟦Slash:01⟧ ⟦Violently:02⟧ across his ⟦Chest:03⟧.', '你将剑刃⟦Slash:01⟧ ⟦Violently:02⟧他的⟦Chest:03⟧上。',
      ['{slash|cut}', '{violently|savagely}', '{chest|torso}'], [['slash', '劈过'], ['cut', '划过'],
        ['violently', '狠狠地'], ['savagely', '凶猛地'], ['chest', '胸膛'], ['torso', '躯干']],
      '你将剑刃{劈过|划过}{狠狠地|凶猛地}他的{胸膛|躯干}上。'],
    ['you ⟦Slash:01⟧ across his chest.', '', ['{slash|cut}'], [['slash', '劈过'], ['cut', '划过']],
      'you {劈过|划过} across his chest.', 'source-template', []],
    ['A ⟦Move:01⟧ then ⟦Mood:02⟧.', '先⟦Move:01⟧，然后⟦Mood:02⟧。', ['{turn|wait}', '{quietly|boldly}'],
      [['turn', '转身'], ['wait', ''], ['quietly', '悄悄地'], ['boldly', '']], '先{转身|wait}，然后{悄悄地|boldly}。',
      'partial-leaves', ['wait', 'boldly']],
  ];
  for (const [original, translation, slots, leaves, chinese, status, missing] of cases) {
    const rows = group(original, translation, slots, leaves, { key: leaves.length ? 'fight.__template__' : 'fixed.__body_template__', stage: 0 });
    const result = rebuildFile(rows);
    assert.equal(result.length, 1, original);
    const [sentence] = result;
    assert.equal(sentence.kind, 'template');
    assert.equal(sentence.chineseComplete, chinese, original);
    assert.equal(completeSentenceView(sentence).chinese, chinese);
    if (status) {
      assert.equal(sentence.fallbackStatus, status);
      assert.deepEqual(sentence.fallback, { used: true, targetTemplate: !translation, leaves: missing });
    }
  }
});

test('optional groups and nested combat expressions preserve each alternative', () => {
  for (const [source, target] of [
    ['{One|}{Two|}', '{甲|}{乙|}'], ['{One|}{ Two|}', '{甲|}{ 乙|}'], ['{Other|{One|}{Two|}}', '{丙|{甲|}{乙|}}'],
  ]) {
    const rows = group('Pick ⟦Choice:01⟧.', '选⟦Choice:01⟧。', [source], [['One', '甲'], ['Two', '乙'], ['Other', '丙']]);
    assert.deepEqual(completeSentenceView(rebuildFile(rows)[0]), { english: 'Pick ' + source + '.', chinese: '选' + target + '。' });
  }
  const original = 'His ⟦Strike:01⟧ appears ⟦Effort:02⟧, but ⟦Enough:03⟧, enough to ⟦Result:04⟧.';
  const target = '他这⟦Strike:01⟧看似⟦Effort:02⟧，但⟦Enough:03⟧，足以⟦Result:04⟧。';
  const translations = ['{一击|一招}', '{未尽全力|分寸精准}', '{已经足够|绰绰有余}', '{{打得|逼得}你{踉跄不稳|向后退去|跌跌撞撞}|{见血|尝到自己鲜血的滋味}}'];
  const leaves = original.match(/⟦[^⟧]+⟧/g).map((token, i) => [token, translations[i], { context: '所属槽位：' + token }]);
  const rows = group(original, target, ['{strike|blow}', '{less than full force|precise in measure}', '{already enough|more than enough}',
    '{{hit|force} you {staggering|backward|stumbling}|{draw blood|taste your own blood}}'], leaves, { key: 'fight.__template__' });
  assert.equal(rebuildFile(rows)[0].chineseComplete, '他这{一击|一招}看似{未尽全力|分寸精准}，但{已经足够|绰绰有余}，足以{{打得|逼得}你{踉跄不稳|向后退去|跌跌撞撞}|{见血|尝到自己鲜血的滋味}}。');
});

test('a malformed translation falls back to declared leaves and preserves its standalone neighbor', () => {
  const rows = group('he ⟦Action:01⟧ now', '割开', ['{cuts|slashes}'], [['cuts', '割开'], ['slashes', '划过']],
    { legacy: true, key: 'collapse.__template__' });
  rows.push({ id: 604, original: 'he cuts now', translation: '他割开了', stage: 2 });
  const [sentence, standalone] = rebuildFile(rows);
  assert.partialDeepStrictEqual(sentence, { kind: 'template', englishComplete: 'he {cuts|slashes} now', chineseComplete: 'he {割开|划过} now' });
  assert.partialDeepStrictEqual(standalone, { row: { id: 604 }, chineseComplete: '他割开了' });
});

test('token-only translation reorders the Chinese graph and preserves source indices through export', async () => {
  const source = ['⟦TheAchingInYour:01⟧', '⟦Empty:02⟧', '⟦Belly:03⟧', '⟦GnawsAtYouWith:04⟧'];
  const order = [0, 3, 2, 1];
  const target = order.map(i => source[i]);
  const leaves = [['the aching in your', '你腹中的疼痛'], ['empty', '空荡荡的'], ['belly', '肚子'], ['gnaws at you with', '啃噬着你']];
  const rows = group(source.join(' '), target.join(' '), leaves.map(pair => pair[0]), leaves, { legacy: true });
  const [sentence] = rebuildFile(rows);
  assert.equal(sentence.targetTemplate, target.join(' '));
  assert.equal(sentence.chineseComplete, '你腹中的疼痛啃噬着你肚子空荡荡的');
  assert.equal(sentence.englishComplete, 'the aching in your empty belly gnaws at you with');
  assert.deepEqual(sentence.slotBindings.map(s => [s.token, s.sourceIndex, s.targetIndex, s.targetExpression]),
    order.map((i, j) => [source[i], i, j, leaves[i][1]]));
  const model = flow.buildModel({ ...sentence, source: sentence.sourceTemplate, mode: 'bilingual' });
  const slotOrder = language => [...new Set(model.languageLeaves[language]
    .map(leaf => leaf.templateToken).filter(Boolean))];
  assert.deepEqual(slotOrder('english'), source.map(token => token.slice(1, -1)));
  assert.deepEqual(slotOrder('chinese'), target.map(token => token.slice(1, -1)));
  const partial = group('A ⟦Move:01⟧ then ⟦Mood:02⟧.', '先⟦Move:01⟧，然后⟦Mood:02⟧。', ['{turn|wait}', '{quietly|boldly}'],
    [['turn', '转身'], ['wait', ''], ['quietly', '悄悄地'], ['boldly', '']], { key: 'partial.__body_template__', legacy: true });
  const file = [...rows, ...partial].map((row, rowIndex) => ({ ...row, id: 501 + rowIndex, rowIndex }));
  const result = await reviewExport.buildExport([{ id: 45, path: 'story.json' }], new Map([[45, file]]), sentences);
  assert.equal(result.sentences, 2);
  assert.match(result.artifacts[0].text, /你腹中的疼痛啃噬着你肚子空荡荡的.*先\{转身\|wait\}，然后\{悄悄地\|boldly\}。/s);
});

test('invalid, missing and extra slots leave visible members available individually', () => {
  for (const target of ['⟦One:01⟧、⟦One:01⟧和⟦Two:02⟧', '⟦One:01⟧、⟦Two:02⟧和⟦Three:03⟧']) {
    const rows = group('⟦One:01⟧ and ⟦Two:02⟧', target, ['one', 'two'], [['one', '一'], ['two', '二']]);
    const result = rebuildFile(rows);
    assert.deepEqual(result.map(s => [s.source, s.translation]), [['one', '一'], ['two', '二']]);
    assert.equal(result.authorDiagnostics[0].authorTargetIssues[0].reason, 'source-proof-required');
  }
  for (const translation of ['', '一']) {
    const rows = group('A ⟦One:01⟧', '甲', ['one'], [['one', translation]]);
    assert.deepEqual(rebuildFile(rows).map(s => [s.row.key, s.translation]), [[rows[1].key, translation || 'one']]);
  }
});

test('a complete-sentence heading alone leaves positional fragments independent', () => {
  const rows = group('You ⟦Name:01⟧ for ⟦Place:02⟧.', '你前往⟦Place:02⟧，并向⟦Name:01⟧致意。',
    ['{nod|wave}', '{the tower|the camp}'], [['nod', '点头'], ['wave', '挥手'], ['the tower', '高塔'], ['the camp', '营地']], { stage: 0 });
  rows[0].context = '完整句子：You {nod|wave} for {the tower|the camp}.';
  const [root, ...plain] = rebuildFile(rows);
  assert.partialDeepStrictEqual(root, { translation: rows[0].translation, englishComplete: rows[0].original });
  assert.deepEqual(root.rows.map(row => row.key), [rows[0].key]);
  assert.deepEqual(plain.map(item => item.translation), ['点头', '挥手', '高塔', '营地']);
});

test('API file groups distinguish draft fallback, identical approvals and empty approvals', () => {
  const results = [['⟦Name:01⟧', '⟦Name:01⟧', 0], ['Hello', 'Hello', 2], ['World', '', 2], ['Bye', '再见', 2]]
    .map(([original, translation, stage], i) => ({ original, translation, stage, file: i + '.txt', context: '完整句子：' + original }));
  const rebuilt = rebuildFile({ results });
  assert.deepEqual(rebuilt.map(s => [s.chineseComplete, s.fallbackStatus, s.fallback.used]), [
    ['⟦Name:01⟧', 'untranslated', true], ['Hello', 'none', false], ['', 'none', false], ['再见', 'none', false],
  ]);
});

test('legacy tutorial choices expand nested phrases and an optional empty breathlessness branch', () => {
  const repeat = '⟦YouNod:01⟧<br><br>“⟦ReadyYourGuard:02⟧”';
  const indicate = 'You {indicate|motion|gesture|wave} for him to {take his|move into|get back into} {place|position}.';
  const another = "'{Another|Let's try another} round.'";
  const ready = '“⟦YouSeemToRemember:01⟧，”士长⟦Breathlessly:02⟧。“⟦Good:03⟧！再来一回合？”';
  for (const [original, target, slots, leaves, expected] of [
    [repeat, repeat, ['{You nod.|' + another + '|' + indicate + '}', '{Ready your guard.|Engage me.}'],
      [['You nod.', '你点点头。'], ['Ready your guard.', '做好防御准备。'], ['Engage me.', '向我进攻。'],
        [another, "'{再来|再试一次}回合。'"], [indicate, '你{示意|打手势让|比划着让|挥手让}他{站到指定|进入指定|回到指定}{位置|阵地}。']],
      "{你点点头。|'{再来|再试一次}回合。'|你{示意|打手势让|比划着让|挥手让}他{站到指定|进入指定|回到指定}{位置|阵地}。}<br><br>“{做好防御准备。|向我进攻。}”"],
    ["'⟦YouSeemToRemember:01⟧,' the Sergeant says⟦Breathlessly:02⟧. '⟦Good:03⟧! Another round?'", ready,
      ['{You seem to remember the basics|Good, good|You seem uncertain}', '{, breathlessly| with a smile|}', '{Good|Excellent}'],
      [['You seem to remember the basics', '看来你还记得基本功'], ['Good, good', '很好，很好'], ['You seem uncertain', '你看起来犹豫不决'],
        [', breathlessly', '，气喘吁吁地说道'], [' with a smile', '，脸上挂着微笑'], ['Good', '很好'], ['Excellent', '太棒了']],
      '“{看来你还记得基本功|很好，很好|你看起来犹豫不决}，”士长{，气喘吁吁地说道|，脸上挂着微笑|}。“{很好|太棒了}！再来一回合？”'],
  ]) {
    const result = rebuildFile(group(original, target, slots, leaves, { legacy: true, stage: 2 }));
    assert.deepEqual(result.map(sentence => [sentence.source, sentence.translation]), [[original, expected]]);
  }
});

test('nested body ownership agrees for synchronous, indexed and asynchronous reads', async () => {
  const rows = group('A ⟦Outer:01⟧.', '甲⟦Outer:01⟧。', ['{B {x|y}|C}'], [], { legacy: true });
  const child = group('B ⟦Inner:01⟧', '乙⟦Inner:01⟧', ['{x|y}'], [['x', '艾'], ['y', '伊']],
    { legacy: true, key: 'child.__body_template__' });
  rows.push(...child);
  rows.forEach((row, i) => { row.id = i + 100; });
  declareMembers(rows[0], rows[1]);
  for (const result of [rebuildFile(rows), await rebuildFileAsync(rows), [rebuildCurrent(rows, rows[3], { fastIndex: buildFastIndex(rows) })]]) {
    assert.equal(result.length, 1, 'a child body is part of its parent, not another sentence');
    assert.equal(result[0].row.id, 100);
    assert.equal(result[0].translation, '甲{乙{艾|伊}|C}。');
    assert.deepEqual(result[0].rows.map(row => row.id), [100, 101, 102, 103]);
  }
});

test('proximity maps the fixed text to its root and the token to both leaves', () => {
  const [root, enter, leave] = group('You ⟦Name:01⟧.', '你⟦Name:01⟧。', ['{enter|leave}'], [['enter', '进入'], ['leave', '离开']], { legacy: true });
  const rows = [{ id: 10, key: 'first', original: 'First' }, root, enter, leave, { id: 14, key: 'last', original: 'Last' }];
  const sentences = rebuildFile(rows);
  const [candidate] = findSentenceCandidates(sentences, enter);
  assert.equal(candidate.row.id, root.id);
  const context = getSentenceContext(sentences, candidate, 2);
  assert.equal(context.current, candidate);
  assert.equal(context.total, sentences.length);
  const slot = mapSentenceSlots(candidate, rows).byToken['⟦Name:01⟧'];
  assert.equal(slot.row.id, enter.id);
  const entry = english => rowsForFlowEntry(candidate, { english }, [{ id: 23, original: 'You enter' }]);
  for (const hits of [slot.candidates, entry({ type: 'token', value: 'Name:01' })]) {
    assert.deepEqual(hits.map(row => row.id), [enter.id, leave.id]);
  }
  assert.equal(entry({ type: 'text', value: 'You ' })[0].id, root.id);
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

test('large candidate lists resolve by key and ignore a duplicate source or stale numeric id', () => {
  const rows = Array.from({ length: 1200 }, (_, i) => ({ id: 10000 + i, key: 'line-' + i, original: 'Line ' + i, translation: '译文 ' + i, stage: 2 }));
  rows[936].original = rows[937].original;
  const sentences = rebuildFile(rows);
  const current = rows[937];
  for (const row of [current, { ...current, id: 999 }]) {
    assert.deepEqual(findSentenceCandidates(sentences, row).map(hit => hit.row.id), [current.id]);
  }
  for (const row of [{ original: current.original }, { id: current.id, original: 'Wrong source' }]) {
    assert.deepEqual(findSentenceCandidates(sentences, row), []);
  }
});

function navigation(original, translation, specs, mode = 'bilingual') {
  const rows = group(original, translation, specs.map(spec => spec[0]), specs.flatMap(spec => spec[1]), { legacy: true, bindings: true });
  rows.forEach((row, index) => Object.assign(row, { __rowIndex: index, key: row.key || 'leaf.' + index }));
  const [row, ...leaves] = rows;
  const context = currentRowContext(row);
  const slotBindings = specs.map(([sourceExpression, members, targetExpression], sourceIndex) => ({
    token: context.tokens[sourceIndex], sourceExpression, rows: leaves.splice(0, members.length), sourceIndex,
    ...(targetExpression && { targetExpression }),
  }));
  const sentence = { row, rows, context, slotBindings };
  const model = flow.buildModel({ ...sentence, mode, source: original, templateTranslation: translation });
  const target = hit => flowTargetForRow(sentence, hit, model, rows.slice(1), mode === 'bilingual' ? undefined : 'chinese');
  const paths = token => Object.entries(model.languageLeaves).flatMap(([language, entries]) =>
    entries.filter(entry => !token || entry.templateToken === token).map(entry => language + ':' + entry.path));
  return { sentence, model, target, paths };
}

test('template and untranslated token target both languages by key', () => {
  const { target, paths, sentence } = navigation('Pick ⟦Choice:01⟧.', '选择⟦Choice:01⟧。',
    [['{same|other}', [['⟦Choice:01⟧', '', { key: 'slot' }], ['same', '相同']]]]);
  const root = target({ id: 999, key: sentence.row.key, original: 'wrong duplicate' });
  assert.deepEqual(new Set(root.paths), new Set(['english:root', 'chinese:root', ...paths()]));
  const slot = target({ id: 999, key: 'slot', original: 'same' });
  assert.equal(slot.kind, 'slot');
  assert.equal(slot.paths.length, 4);
  assert.deepEqual(new Set(slot.paths), new Set(paths('Choice:01')));
});

test('duplicate text selects only its own slot in each language', () => {
  const { model, target, paths, sentence } = navigation('⟦One:01⟧ then ⟦Two:02⟧', '⟦One:01⟧然后⟦Two:02⟧', [
    ['{same|first}', [['same', '第一处'], ['first', '第一']]], ['{same|second}', [['same', '', { key: 'two.same' }]]],
  ]);
  const same = model.leaves.filter(entry => entry.english?.value === 'same');
  assert.equal(same.length, 2);
  const hit = target({ id: 999, key: 'two.same', original: 'same' });
  assert.equal(hit.paths.length, 2);
  assert.ok(hit.paths.includes('english:' + same[1].english.path));
  assert.ok(hit.paths.every(path => paths('Two:02').includes(path)));
  assert.equal(target({ id: sentence.rows.at(-1).id, key: 'missing', original: 'same' }), null);
  assert.equal(target({ original: 'same' }), null);
});

test('slot navigation excludes same-source peers across keys and physical pages', () => {
  const owned = { key: 'shared.same', fileId: 12, rowIndex: 101 };
  const { sentence, model } = navigation('⟦Choice:01⟧', '⟦Choice:01⟧', [['same', [['same', '', owned]]]]);
  const leaf = sentence.rows[1];
  for (const other of [{ key: 'other.same' }, { key: leaf.key, fileId: 13, rowIndex: 1 }]) {
    const rows = [{ ...other, original: 'same', translation: '错误页' }, leaf];
    const token = { english: { type: 'token', value: 'Choice:01' } };
    assert.deepEqual(rowsForFlowEntry(sentence, token, rows), [leaf]);
    assert.deepEqual(mapSentenceSlots(sentence, rows).byToken['⟦Choice:01⟧'].candidates, [leaf]);
    const hit = flowTargetForRow(sentence, { ...leaf, translation: '当前页' }, model, rows);
    assert.deepEqual(new Set(hit.paths.map(path => path.split(':')[0])), new Set(['english', 'chinese']));
  }
});

test('single-language navigation resolves translated leaves and source fallbacks', () => {
  for (const mode of ['chinese', 'english']) {
    const { model, target, sentence } = navigation('⟦Choice:01⟧', '⟦Choice:01⟧',
      [['{ready|waiting}', [['ready', '就绪'], ['waiting', '']], '{就绪|waiting}']], mode);
    for (const row of sentence.rows.slice(1)) {
      const value = mode === 'chinese' && row.translation || row.original;
      const leaf = model.languageLeaves[mode].find(leaf => leaf.value === value);
      assert.deepEqual(target(row).paths, [mode + ':' + leaf.path]);
    }
  }
});

test('every visible non-structural row is claimed by identity or emitted as its own fallback', async () => {
  const rows = group('Go ⟦Move:01⟧ now.', '现在⟦Move:01⟧。', ['{left|right}'], [['left', '向左'], ['right', '']]);
  rows.push(
    { fileId: 44, original: 'Visible fixed text.', translation: '可见固定文本。', stage: 2 },
    { id: 704, key: 'review.only', original: 'Review-only fixed text.', translation: '', stage: -1 },
    { id: 705, key: 'repeat.first', original: 'Repeated fixed text.', translation: '第一处。', stage: 2 },
    { id: 706, key: 'repeat.second', original: 'Repeated fixed text.', translation: '', stage: 0 },
    { id: 707, key: 'blank.source', original: '', translation: '不可见', stage: 2 },
  );
  const expected = rows.slice(0, -1).map((row, __rowIndex) => rowIdentityKey({ ...row, __rowIndex }));
  for (const rebuilt of [rebuildFile(rows), await rebuildFileAsync(rows, { schedule: callback => callback() })]) {
    const covered = rebuilt.flatMap(sentence => sentence.rows.map(row => rowIdentityKey(row)));
    assert.deepEqual(covered.sort(), expected.toSorted());
    const plain = rebuilt.filter(sentence => sentence.kind === 'plain');
    assert.deepEqual(plain.map(sentence => rowIdentityKey(sentence.row)), expected.slice(3));
    assert.deepEqual(plain.map(s => s.chineseComplete), ['可见固定文本。', 'Review-only fixed text.', '第一处。', 'Repeated fixed text.']);
    assert.ok(sameRow(plain[0].row, { fileId: 44, rowIndex: 3, original: 'different text' }));
    assert.ok(!sameRow(plain[0].row, { fileId: 44, rowIndex: 4, original: plain[0].row.original }));
  }
});

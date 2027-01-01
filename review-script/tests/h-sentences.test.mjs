import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';

const {
  addressContains, approvedEmpty, buildFastIndex, completeSentenceView, currentRowContext,
  effectiveStage, isTemplateRow, rebuildCurrent, rebuildFile, rebuildFileAsync, rowUsesTranslation, templateAddress,
} = sentences;

const load = file => JSON.parse(readFileSync(new URL(`../../utf8/模版句/${file}`, import.meta.url), 'utf8'));
const s1 = () => load('Sorcery1/Sorcery1_Localization.csv.json');
const s2 = () => [
  ...load('Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json'),
  ...load('Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json'),
];
const find = (rows, pattern) => {
  const row = rows.find(value => pattern.test(value.key));
  assert.ok(row, String(pattern));
  return row;
};
const select = rows => {
  const fastIndex = buildFastIndex(rows);
  return row => rebuildCurrent(rows, row, { fastIndex });
};

test('translation stage preserves approved deletions, unchanged targets and nonblank drafts', () => {
  const cases = [
    [-1, '失效译文', false, false, 'Original'],
    [0, '', false, false, 'Original'],
    [0, ' ', true, true, ''],
    [0, '  ', false, false, 'Original'],
    [0, ' Original ', false, false, 'Original'],
    [0, ' 译稿 ', true, false, ' 译稿 '],
    [1, '', true, true, ''],
    [2, ' ', true, true, ''],
    [3, '\u0085\u3000', true, true, ''],
    [3, 'Original', true, false, 'Original'],
  ];
  for (const [stage, translation, used, empty, target] of cases) {
    const row = { key: 'scalar', original: 'Original', translation, stage };
    assert.equal(rowUsesTranslation(row), used, JSON.stringify(row));
    assert.equal(approvedEmpty(row), empty, JSON.stringify(row));
    assert.equal(completeSentenceView(select([row])(row)).chinese, target, JSON.stringify(row));
  }
  assert.equal(effectiveStage({ stage: 0, translation: ' ' }), 1);
});

const elvin = () => load('Sorcery1/FightScenes/elvin_extract.csv.json')
  .filter(row => /opening\.plays\.playerLines\.strong\.0\.0(?:\.|$)/.test(row.key));

test('authored battle text keeps English literals and spaces, reports mixed targets and removes Chinese gaps', () => {
  const rows = elvin();
  const root = find(rows, /\.0\.0\.__template__$/);
  const leaf = find(rows, /\.0\.0\.1\.then$/);
  assert.match(find(rows, /\.0\.0\.0$/).translation, /毫不迟疑/);
  const gap = '⟦BearDownOnHim:01⟧ ⟦ButHeIsToo:02⟧';
  const mixed = 'untranslated_fight_english';
  for (const [target, word, expected, warning] of [
    ['You waste no time, and ⟦BearDownOnHim:01⟧。接着，⟦ButHeIsToo:02⟧', leaf.translation, /^You waste no time, and \{猛地向他冲去\|直取他的咽喉\}/, mixed],
    ['你毫不迟疑，⟦BearDownOnHim:01⟧。⟦ButHeIsToo:02⟧', leaf.translation, /^你毫不迟疑/],
    [gap, leaf.translation, /\{猛地向他冲去\|直取他的咽喉\}\{可他的动作更快/],
    [gap, 'take aim', /\{take aim\|直取他的咽喉\} \{可他的动作更快/, mixed],
    [gap, ' ', /\{\|直取他的咽喉\}\{可他的动作更快/],
  ]) {
    root.translation = target;
    leaf.translation = word;
    if (word === ' ') leaf.stage = 0;
    const sentence = select(rows)(root);
    const display = completeSentenceView(sentence);
    assert.match(display.chinese, expected);
    assert.equal(display.warning?.reason, warning);
    if (target.startsWith('You')) assert.equal(sentence.authorTargetIssues.find(issue => issue.key === root.key)?.reason, 'mixed_fight_english');
  }
});

test('all eleven 255-character body keys retain their API identity and bind by topology', () => {
  const rows = s2().map((row, rowIndex) => ({ ...row, id: rowIndex + 1, fileId: 20, rowIndex }));
  const clipped = rows.filter(row => row.key.length === 255 && isTemplateRow(row));
  assert.equal(clipped.length, 11);
  const current = select(rows);
  for (const row of clipped) {
    const key = row.key;
    assert.ok(templateAddress(row)?.window, key);
    const preview = current(row);
    assert.equal(preview?.kind, 'template', key);
    assert.ok(preview.rows.some(member => member.key === key), key);
    assert.equal(row.key, key);
  }
  assert.equal(isTemplateRow({ key: 'x'.repeat(255) }), false);
  assert.equal(isTemplateRow({ key: clipped[0].key.slice(0, 254) + 'z' }), false);
});

test('a route-less single file claims exact fixed literals and exact leaves containing spell codes', () => {
  const rows = s1();
  const current = select(rows);
  const fixed = find(rows, /^L526_gone_0$/);
  const fixedView = current(fixed);
  assert.equal(fixedView.kind, 'template');
  assert.match(fixedView.row.key, /par299\.stitches\.gone/);
  assert.ok(fixedView.__claimedRows.some(row => row.key === fixed.key));
  assert.ok(fixedView.chineseComplete.startsWith(fixed.translation));
  for (const pattern of [/^L724_intro_4_then_0$/, /^L743_intro_6_then_0$/]) {
    const leaf = find(rows, pattern);
    assert.ok(current(leaf).chineseComplete.includes(leaf.translation), leaf.key);
  }
});

const legacy = () => elvin().filter(row => row.context && !/\.3\.else\.__template__$/.test(row.key))
  .map(row => ({ ...row, context: row.context.replace(/^所属模板：.*\n/gm, '') }));
const opening = (name, layout) => load('Sorcery1/FightScenes/' + name + '_extract.csv.json').filter(row => layout.test(row.key));
const branch = [/\.else\.__template__$/, /\.else\..*\.(then|else)(?:\.\d+)?$/];
for (const [name, source, members, expected] of [
  ['assassin', () => opening('assassin', /opening\.plays\.monsterLines\.strong\.0\.0/), branch, [/但他还是低估了你/]],
  ['elvin', () => opening('elvin', /opening\.plays\.playerLines\.weak\.0\.0/), branch, [/重重地撞在他的防御架势上/]],
  ['legacy Elvin', legacy, [/\.3\.else\.0\.else\.__template__$/, /\.3\.else\.0\.else\.1\.then$/],
    [/猛地向他冲去\|直取他的咽喉/, /趁他转身时击中了他的侧腹。\|将利刃深深刺入他的身体。/]],
]) {
  test(name + ' opens the same complete sentence from a route-less root, child and leaf', () => {
    const rows = source().reverse();
    const current = select(rows);
    const preview = current(find(rows, /\.0\.0\.__template__$/));
    for (const text of expected) assert.match(preview.chineseComplete, text);
    for (const pattern of members) assert.equal(current(find(rows, pattern)), preview, String(pattern));
  });
}

test('list_players binds three levels across key prefixes and keeps a same-source token target', () => {
  const rows = s2().filter(row => /\blist_players\./.test(row.key)).reverse();
  const parent = find(rows, /list_players\.4-14\.root/);
  const middle = find(rows, /list_players\.7\.then\.0-6/);
  const child = find(rows, /list_players\.7\.then\.4\.then\.__template__$/);
  const leaf = find(rows, /list_players\.7\.then\.4\.then\.1\.cyc\.0\.0$/);
  assert.ok(addressContains(templateAddress(parent), templateAddress(middle)));
  assert.ok(addressContains(templateAddress(middle), templateAddress(child)));
  const current = select(rows);
  const sentence = current(parent);
  for (const row of [middle, child, leaf]) assert.equal(current(row), sentence, row.key);
  assert.match(sentence.chineseComplete, /头发斑白的\|饱经风霜的/);
  const nested = sentence.slotBindings.flatMap(binding => binding.childViews).find(view => view.row.key === middle.key);
  const childView = nested.slotBindings.flatMap(binding => binding.childViews).find(view => view.row.key === child.key);
  assert.equal(childView.targetTemplate, child.translation.trim());
  assert.match(childView.chineseComplete, /头发斑白的/);
});

test('choose_event resolves unqualified skeleton claims and leaves an unresolved claim available', () => {
  const rows = s2().filter(row => /\bchoose_event\./.test(row.key));
  const claimed = rows.filter(row => /^BB\./.test(row.key) && /所属模板：[^\n]+\n/.test(row.context) && !row.context.includes('::'));
  assert.ok(claimed.length >= 25);
  const unresolved = { ...claimed[0], key: 'unrelated.leaf', context: claimed[0].context.replace(/所属模板：[^\n]+/, '所属模板：invalid skeleton') };
  rows.push(unresolved);
  const index = buildFastIndex(rows);
  for (const leaf of claimed) assert.equal(index.exactCompactOwners.get(leaf)?.size, 1, leaf.key);
  assert.equal(index.exactCompactOwners.has(unresolved), false);
  assert.equal(index.compactGroups.has(unresolved), false);
});

test('spell failures and dreams retain their owned translations across nested windows', () => {
  const first = load('Sorcery1/Sorcery1_trans.json.json');
  const second = s2();
  for (const [source, scene, root, nested, text] of [
    [first, /spell_goes_wrong/, /spell_goes_wrong\.1-3\.root/, /spell_goes_wrong\.1\.cycle\.2\.6\.cycle\.0\.__template__$/, /消耗了你的力量/],
    [first, /spell_missing_something/, /spell_missing_something\.2\.then\.__template__$/, /\.2\.then\.0\.cycle\.0\.12\.sequence\.0\.__template__$/, /随即在你周身消散了/],
    [first, /dream_sequence_day_2/, /day_2\.0-8\.root/, /day_2\.3\.otherwise\.0\.then\.0-2\.root/, /你感到自己被捆绑起来.*你身处某个炎热之地.*你被困在某个黑暗密闭的空间/],
    [second, /\bdream_one\./, /dream_one\.0-8\.root/, /dream_one\.5\.then\.1\.then\.1\.then\.0$/, /与此同时.*一头身披闪亮铠甲的狼.*对你眨了眨眼/],
  ]) {
    const rows = source.filter(row => scene.test(row.key));
    const current = select(rows);
    const parent = find(rows, root);
    const sentence = current(find(rows, nested));
    assert.equal(sentence, current(parent));
    assert.match(sentence.chineseComplete, text);
    if (parent.key.includes('dream')) assert.doesNotMatch(sentence.chineseComplete, /⟦|〔动态片段〕/);
    if (source === second) assert.equal(currentRowContext(parent).slots.filter(slot => slot.dynamicPlaceholder).length, 5);
  }
  const rows = second.filter(row => row.key.includes('wakefrompoison'));
  const sentence = select(rows)(find(rows, /__default_paragraph_6\.content\.0\.then\.2-7\.root/));
  assert.match(sentence.chineseComplete, /他突然跳起来.*<br><br>\{“这个也拿着.*木制面具/);
  assert.match(sentence.chineseComplete, /你注意到他的财物中也有一副黑色面具/);
});

test('approved omitted slots and deletions survive file, sentence and flow reconstruction', async () => {
  const source = s1();
  const backstory = source.filter(row => /par131backstory.*no_reflection/.test(row.key));
  const approved = find(backstory, /__body_template__$/);
  for (const file of [rebuildFile(backstory), await rebuildFileAsync(backstory)]) assert.equal(file[0].chineseComplete, approved.translation);
  const row = find(source, /^talk_to_cantopani_man\.stitches\.push\.content\.1\.userInfo\.message$/);
  assert.ok(row.stage > 0 && row.translation === '');
  for (const target of [row, { ...row, stage: 0, translation: ' ' }]) {
    const model = flow.buildModel({ row: target, source: row.original, translation: '' });
    assert.equal(flow.serialize(model.english), row.original);
    assert.equal(flow.serialize(model.chinese), '');
  }
  const rows = source.filter(row => /par192.*__default_paragraph_12/.test(row.key)).map((row, id) => ({ ...row, id: id + 1 }));
  const child = find(rows, /content\.5\.then\.0-5/);
  const preview = select(rows)(child);
  assert.match(preview.chineseComplete, /看着正需要来上一杯/);
  assert.doesNotMatch(preview.chineseComplete, /⟦She:02⟧/);
  const members = source.filter(row => rows.some(root => row.context?.includes('::' + root.key)));
  const all = [...rows, ...members].map((row, i) => ({ ...row, id: i + 1, __file: 'Sorcery1/Sorcery1_Localization.csv.json' }));
  const sentence = rebuildCurrent(all, all[0]);
  const binding = sentence.slotBindings.find(slot => slot.childBodies.some(row => row.id === child.id));
  assert.ok(binding);
  const options = { ...sentence, slotBindings: sentence.slotBindings.map(slot => ({ ...slot, childTargetBodyPaths: undefined })) };
  const model = flow.buildModel(options);
  const chinese = flow.serialize(model.chinese);
  assert.equal(chinese, sentence.chineseComplete);
  assert.ok(chinese.includes('{ {她|他}看着正需要来上一杯。|}'));
  assert.equal(chinese.includes('⟦She:02⟧'), false);
  const leaf = model.languageLeaves.chinese.find(node => node.templateRows.some(row => row.original === 'She'));
  assert.equal(leaf?.value, '她');
  assert.equal(leaf.node.templateOwners.some(item => item.row.id === child.id), true);
});

test('fruitvend translates an owned literal pipe as part of its leaf and keeps both arms', () => {
  const rows = s2().filter(row => /fruitvend.*rundownalley/.test(row.key));
  const leaf = find(rows, /rundownalley\.1\.else\.0$/);
  assert.ok(leaf.original.endsWith('|'));
  const sentence = select(rows)(leaf);
  assert.equal(sentence.chineseComplete,
    '你沿着一条小巷狂奔而去，{趁其他家伙还没来得及跟上来便溜之大吉。|身后追着几个家伙。好在他们离得够远，伤不到你！}<br><br>');
});

test('vlada_game_hub resolves a reciprocal child window that uses a local root execution path', () => {
  // Source keys, window and slots from vlada_game_hub.tables.9.then.
  const parentPointer = '/stitches/vlada_game_hub/stitches/tables/content/9/then';
  const childPointer = `${parentPointer}/5/cycle/1`;
  const parent = { key: 's2.stitches.vlada_game_hub.stitches.tables.content.9.then.0-7.root-then.__body_template__',
    original: 'On ⟦TheTable:01⟧, ⟦ListPlayers:02⟧ ⟦WaitingToPlay:03⟧.', stage: 0, translation: '' };
  const child = { key: 's2.stitches.vlada_game_hub.stitches.tables.content.9.then.5.cycle.1.0-3.root.__body_template__',
    original: '⟦Counting:01⟧ his chips ⟦WithGlee:02⟧', stage: 1, translation: '⟦WithGlee:02⟧⟦Counting:01⟧筹码' };
  const reference = ({ key, original }, pointer) => ({ key, original, source_pointer: pointer });
  const slot = (token, pointer) => ({ token, source_pointer: pointer });
  parent.context = [
    'Source owner: s2', `Source pointer: ${parentPointer}`, 'Source window: [0, 7]', 'Source execution path: root/then',
    'Slots:', '⟦TheTable:01⟧ = ', '⟦ListPlayers:02⟧ = ',
    '⟦WaitingToPlay:03⟧ = {waiting to play|{counting|stacking} his chips {with glee|∅|for the third time|∅}|waiting to be challenged}',
    `Template slot sources: ${JSON.stringify([slot('⟦WaitingToPlay:03⟧', `${parentPointer}/5`)])}`,
    `Template members: ${JSON.stringify([reference(child, `${childPointer}/0`)])}`,
  ].join('\n');
  child.context = [
    'Source owner: s2', `Source pointer: ${childPointer}`, 'Source window: [0, 3]', 'Source execution path: root',
    'Slots:', '⟦Counting:01⟧ = {counting|stacking}', '⟦WithGlee:02⟧ = {with glee|∅|for the third time|∅}',
    `Template owners: ${JSON.stringify([reference(parent, `${parentPointer}/0`)])}`,
  ].join('\n');
  const current = select([child, parent]);
  const preview = current(child);
  assert.equal(preview.row.key, parent.key);
  assert.equal(preview.chineseComplete, current(parent).chineseComplete);
  assert.match(preview.chineseComplete, /\{with glee\|\|for the third time\|\}\{counting\|stacking\}筹码/);
  const binding = preview.slotBindings.find(value => value.token === '⟦WaitingToPlay:03⟧');
  assert.deepEqual(binding.childBodyPaths.get(binding.childBodies[0]), ['children', 0, 'options', 1]);
});

test('battle plays use the selected leaf in the same scene without changing the editable sentence', () => {
  const rows = load('Sorcery1/FightScenes/assassin_extract.csv.json');
  const index = buildFastIndex(rows);
  const selected = find(rows, /playerDefends\.plays\.monsterLines\.strong\.0\.0\.1\.cycle\.1$/);
  const view = sentences.battleContext(index, selected);
  assert.match(view.format.chinese, /\[MONSTER TEXT\]/);
  assert.ok(view.example.includes(selected.translation));
  assert.doesNotMatch(view.example, /\[(?:PLAYER|MONSTER) TEXT\]/);
  assert.ok(view.current.rows.every(row => row.key.includes('playerDefends.plays.monsterLines.strong.0.0')));
  const opening = sentences.battleContext(index, find(rows, /opening\.plays\.playerLines\.weak\.0\.0$/));
  assert.ok(opening.example.includes(opening.current.chinese));
  assert.doesNotMatch(opening.example, /\[(?:PLAYER|MONSTER) TEXT\]/);
  assert.equal(sentences.battleContext(index, find(rows, /monstersPlan\.plays\.monsterLines\.strong\.0\.0\.__template__$/)).format, undefined);
});

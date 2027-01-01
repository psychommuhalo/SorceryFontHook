import test from 'node:test';
import assert from 'node:assert/strict';
import { Document } from './fixtures/assignment-document.mjs';
import flow from '../userscript/40-flow.js';
import sentences from '../userscript/30-sentences.js';

function scene(data, options) {
  const document = new Document();
  const create = document.createElement.bind(document);
  document.createElement = tag => {
    const node = create(tag);
    node.getBoundingClientRect = undefined;
    node.scrollIntoView = options => { node.scrolledIntoView = options; };
    return node;
  };
  const container = create('div');
  const controller = flow.render(container, { mode: 'bilingual', ...data }, options);
  const all = selector => container.querySelectorAll(selector);
  return { document, controller, all, nodes: all('.pt-flow-node'), svg: all('.flow-graph-svg')[0],
    viewport: all('.pt-flow-viewport')[0], hint: () => document.body.querySelector('.pt-flow-template-hint') };
}

test('literal markup, real line breaks and prepared AST row clicks', () => {
  const source = 'First.<br>\nSecond.';
  const literal = scene({ source, mode: 'english' });
  assert.deepEqual(literal.nodes[0].children[1].children.map(line => line.textContent), ['First.<br>', 'Second.']);
  assert.equal(flow.serialize(literal.controller.model.english), source);
  const row = { key: 'one', original: 'A|{B} <b>bold</b><br><i>italic</i><t><script>literal</script>' };
  const other = { ...row, key: 'two' };
  const leaf = item => ({ type: 'text', value: item.original, row: item });
  const ast = { type: 'sequence', children: [leaf(row), leaf(other), { type: 'text', value: 'check()', silent: true }] };
  const sentence = { row, rows: [row, other], sentenceAST: { english: ast, chinese: ast } };
  const selected = [];
  const { nodes, controller } = scene(sentence, { mode: 'english', onSelect(_path, hit) {
    selected.push(sentences.rowsForFlowEntry(sentence, hit)[0]);
  } });
  assert.equal(nodes.length, 2);
  assert.equal(controller.model.languageLeaves.english[0].value, row.original);
  assert.equal(controller.model.languageLeaves.english[0].type, 'text');
  const label = nodes[0].children[1];
  assert.equal(label.children[0].children.find(run => run.getAttribute?.('font-weight') === 'bold')?.textContent, 'bold');
  assert.equal(label.children[1].children.find(run => run.getAttribute?.('font-style') === 'italic')?.textContent, 'italic');
  assert.match(label.children[1].children.at(-1).textContent, /<script>literal<\/script>/);
  nodes[1].dispatchEvent({ type: 'click', stopPropagation() {} });
  assert.deepEqual(selected, [other]);
});

for (const docked of [true, false]) {
  test(`flow controls work in the ${docked ? 'external hosts' : 'graph overlay'}`, t => {
    t.mock.timers.enable({ apis: ['setTimeout'] });
    const document = new Document();
    document.body.innerHTML = '<div></div><aside></aside><section></section>';
    const [languageControlsHost, navigationControlsHost, graph] = document.body.children;
    const hosts = docked ? { languageControlsHost, navigationControlsHost } : {};
    const controller = flow.render(graph, { mode: 'chinese', source: 'Start.', translation: '开始。', ...hosts });
    t.after(() => controller.destroy());
    const find = selector => document.body.querySelector(selector);
    const action = name => find('[data-action="' + name + '"]');
    const click = name => action(name).dispatchEvent({ type: 'click' });
    for (const [selector, label, host] of [['.pt-flow-controls', '流程图语言', languageControlsHost], ['.pt-flow-zoom', '流程图视图', navigationControlsHost]]) {
      const group = find(selector);
      assert.equal(group.getAttribute('aria-label'), label);
      assert.equal(group.classList.contains('is-docked'), docked);
      assert.ok((docked ? host : find('.pt-flow-overlay')).contains(group));
    }
    assert.equal(graph.querySelectorAll('.pt-flow-overlay .pt-flow-control').length, docked ? 0 : 6);
    const toggle = 'toggle-bilingual';
    assert.equal(action(toggle).getAttribute('aria-label'), '双语对照');
    assert.equal(action(toggle).getAttribute('aria-pressed'), 'false');
    click(toggle);
    assert.equal(controller.mode, 'bilingual');
    assert.equal(action(toggle).getAttribute('aria-pressed'), 'true');
    assert.equal(graph.querySelectorAll('.flow-language-tree').length, 2);
    const selector = find('.pt-flow-zoom-selector');
    const slider = find('[data-flow-zoom]');
    const value = action('reset-zoom');
    assert.equal(find('.pt-flow-zoom').getAttribute('role'), 'group');
    assert.ok(slider.type === 'range' && slider.getAttribute('aria-label'));
    const expanded = open => assert.deepEqual([value.getAttribute('aria-expanded'), slider.tabIndex], [String(open), open ? 0 : -1]);
    expanded(false);
    selector.dispatchEvent({ type: 'focusin' });
    expanded(true);
    slider.dispatchEvent({ type: 'pointerdown', pointerId: 7 });
    selector.dispatchEvent({ type: 'focusout', relatedTarget: null });
    slider.value = '137';
    slider.dispatchEvent({ type: 'input' });
    t.mock.timers.tick(1000);
    assert.ok(slider.hasPointerCapture(7));
    expanded(true);
    assert.equal(find('.pt-flow-viewport').dataset.zoom, '137');
    assert.equal(value.textContent, '137%');
    slider.dispatchEvent({ type: 'pointerup', pointerId: 7 });
    assert.ok(!slider.hasPointerCapture(7));
    t.mock.timers.tick(1000);
    expanded(false);
    for (const [name, percent] of [['reset-zoom', 100], ['zoom-out', 95], ['zoom-in', 100], ['zoom-in', 105]]) {
      click(name);
      assert.equal(value.textContent, percent + '%');
    }

    const viewport = graph.querySelector('.pt-flow-viewport');
    const svg = graph.querySelector('.flow-graph-svg');
    const rect = svg.getBoundingClientRect();
    svg.getBoundingClientRect = () => ({ ...rect, left: rect.left - viewport.scrollLeft, top: rect.top - viewport.scrollTop });
    viewport.scrollLeft = 10000;
    delete viewport.dataset.centerTarget;
    assert.equal(action('recenter').getAttribute('aria-label'), '回到当前语言树中心');
    click('recenter');
    assert.equal(viewport.dataset.centerTarget, 'bilingual');
    assert.ok(viewport.scrollLeft < 10000);
    assert.equal(value.textContent, '100%');
    click(toggle);
    assert.equal(controller.mode, 'chinese');
    assert.equal(action(toggle).getAttribute('aria-pressed'), 'false');
  });
}

test('vertical graphs preserve token colors, raw paths, fork direction and unmatched occurrences', () => {
  const model = flow.buildFlowModel('Before {one|two} after ⟦Token:01⟧');
  assert.partialDeepStrictEqual(model, { orientation: 'vertical', forkDirection: 'horizontal' });
  assert.ok(model.edges.some(edge => edge.direction === 'fork'));
  const token = model.nodes.find(node => node.type === 'token');
  assert.partialDeepStrictEqual(token, { path: 'root/token:3', raw: '⟦Token:01⟧', color: { css: flow.tokenColor('Token:01').css } });
  assert.notEqual(flow.tokenColor('Hurry:01').hue, flow.tokenColor('Walk:01').hue);
  const name = '⟦Shared:01⟧';
  const binding = { token: name, sourceIndex: 0, sourceExpression: 'same' };
  const build = (sourceTemplate, slotBindings) => flow.buildModel({ sourceTemplate, targetTemplate: sourceTemplate, slotBindings });
  for (const [source, bindings, code] of [
    [name, [binding, { ...binding, sourceIndex: 1 }], 'duplicate-slot-binding'],
    [name + name, [binding], 'duplicate-template-token'],
  ]) {
    const invalid = build(source, bindings);
    assert.deepEqual([invalid.ok, invalid.valid, invalid.diagnostics[0].code], [false, false, code]);
    if (bindings.length === 2) assert.deepEqual(invalid.diagnostics[0].tokens, [name]);
  }
  const other = '⟦Shared:03⟧';
  const unmatched = build(other, [binding]);
  assert.ok(unmatched.ok);
  for (const tree of [unmatched.english, unmatched.chinese]) assert.equal(flow.serialize(tree), other);
});

function template(sourceTemplate, targetTemplate, specs) {
  const slotBindings = specs.map(([token, sourceExpression, targetExpression, rows = []], sourceIndex) =>
    ({ token, sourceExpression, targetExpression, rows, sourceIndex }));
  const slots = slotBindings.map(({ token, sourceExpression }) => ({ token, expression: sourceExpression }));
  const row = { key: 'body.__template__', original: sourceTemplate, translation: targetTemplate };
  return { kind: 'template', row, rows: [row, ...slotBindings.flatMap(slot => slot.rows)], sourceTemplate,
    targetTemplate, slotBindings, context: { sourceExpression: sourceTemplate, slots } };
}

test('CJK contamination of source, sentence and slot metadata falls back to English', () => {
  const source = 'English fixed ⟦Choice:01⟧';
  const data = template(source, '中文固定⟦Choice:01⟧', [['⟦Choice:01⟧', '{a|b}', '{甲|乙}']]);
  data.context.sourceExpression = data.row.translation;
  delete data.sourceTemplate;
  assert.equal(flow.buildModel(data).english.children[0].value, 'English fixed ');
  const context = { fullSentence: data.row.translation, slots: [{ token: '⟦Choice:01⟧', expression: '中文叶子' }] };
  assert.equal(flow.serialize(flow.buildModel({ context, row: data.row }).english), source);
});

test('current-row overlays track punctuation, cleared drafts, duplicate text and reordered choices by identity', () => {
  const file = 'Sorcery2/Sorcery2.csv.json';
  const logical = { logicalRoute: file };
  const physical = { physicalRoute: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json' };
  const specs = [
    ['Ogre:01', 'ogre', 'the Ogre', '食人魔', 'another Ogre', '另一个食人魔'],
    ['And:02', 'and', 'and', '并且', 'but', '但是'],
    ['First:03', 'first.same', 'same', '第一处', 'first', '第一'],
    ['Second:04', 'second.same', 'same', '第二处', 'second', '第二'],
  ];
  const source = specs.map(([name]) => '⟦' + name + '⟧').join(' ');
  const bindings = specs.map(([name, key, original, translation, alt, target]) => [
    '⟦' + name + '⟧', '{' + original + '|' + alt + '}', '{' + translation + '|' + target + '}', [{ key, original, translation, file }],
  ]);
  const sentence = template(source, source, bindings);
  sentence.row.file = file;
  for (const [index, translation, locator] of [[0, ',', physical], [1, '一边', logical], [1, '一边', physical], [3, '', logical]]) {
    const { key, original, translation: old } = sentence.rows[index + 1];
    const currentRowOverlay = { key, original, translation, ...locator };
    const model = flow.buildModel({ ...sentence, currentRowOverlay });
    const leaves = model.languageLeaves.chinese.filter(leaf => leaf.templateToken === specs[index][0]);
    const hit = leaves.find(leaf => leaf.value === (translation || original));
    assert.ok(hit && !leaves.some(leaf => leaf.value === old));
    const target = sentences.flowTargetForRow(sentence, currentRowOverlay, model, sentence.rows, 'chinese');
    assert.ok(target.paths.includes('chinese:' + hit.path));
  }
  const same = { key: 'choice.same', original: 'same', translation: '相同', file };
  const other = { key: 'choice.other', original: 'other', translation: '另一个', file };
  const reordered = template('Pick ⟦Choice:01⟧.', '选择⟦Choice:01⟧。', [['⟦Choice:01⟧', '{same|other}', '{另一个|相同}', [same, other]]]);
  const model = flow.buildModel({ ...reordered, currentRowOverlay: { ...other, translation: '当前', ...logical } });
  const choices = lang => model.languageLeaves[lang].filter(leaf => leaf.templateToken === 'Choice:01');
  assert.deepEqual(choices('english').map(leaf => leaf.value), ['same', 'other']);
  assert.deepEqual(choices('chinese').map(leaf => leaf.value), ['当前', '相同']);
  assert.notEqual(choices('chinese')[0].path, choices('english')[1].path);
  assert.equal(model.leaves.find(pair => pair.english?.value === 'other').chinese.value, '当前');
});

test('duplicate keys require shared occurrence information', () => {
  const row = { key: 'the Ogre', original: 'the Ogre', file: 'Sorcery2/Sorcery2.csv.json' };
  const rows = [10, 11].map(rowIndex => ({ ...row, rowIndex, translation: '食人魔' }));
  for (const other of rows) assert.equal(sentences.sameRow(rows[0], { ...other, translation: '新' }, rows), other === rows[0]);
  assert.equal(sentences.sameRow(rows[0], rows[1]), false);
  assert.equal(sentences.sameRow(row, { ...row }, rows), false);
  assert.ok(sentences.sameRow(row, { ...row }));
  assert.equal(sentences.sameRow(row, { ...row, original: 'another Ogre' }), false);
});

test('nested combat choices, legacy branches and empty selections round trip', () => {
  const sources = [
    'you {{rush|dive|charge} forward with|{swing|sweep|levy}} a {deep, heavy|masterful} {slash|swipe|blow}.',
    '[The monster] {{gnashes|snaps} {at the air|towards you}|{snarls|swipes} viciously}.',
    '{{Cleverly|Smartly|Quickly|With great skill,} you {read his intent|guess his move|read his footwork} and {attack efficiently|sting him}|{Relentlessly|Doggedly}, you {cut and thrust|maintain the pace}}.',
    'Start {{left|right}} end',
  ];
  for (const source of sources) {
    const ast = flow.parse(source);
    assert.equal(ast.type, 'sequence');
    assert.equal(flow.serialize(ast), source);
    const fork = ast.children.find(node => ['choice', 'branch'].includes(node.type));
    assert.equal(fork.type, source.startsWith('Start') ? 'branch' : 'choice');
  }
  const state = flow.createSelectionState();
  flow.selectOption(state, 'root/choice:1', 0);
  flow.selectOption(state, 'root/branch:3', 1);
  assert.deepEqual(flow.deserializeSelection(flow.serializeSelection(state)), state);
  assert.equal(flow.resolveSelection(flow.parse('Start {one|two} then {{left|right}}.'), state), 'Start one then right.');
  assert.equal(flow.resolveSelection('A {x||z} B', flow.createSelectionState({ 'root/choice:1': 1 })), 'A  B');
});

test('SVG topology keeps smooth empty branches, nested forks and draggable viewport', () => {
  for (const [source, translation, junctions, count] of [
    ['A {x|{y|z}|} B', '甲 {叉|{乙|丙}|} 终', 8, 10], ['A {x|} B', '甲 {乙|} 丙', 4, 6],
  ]) {
    const { all, nodes, viewport } = scene({ source, translation, theme: 'dark' }, { onSelect: () => assert.fail('drag selected leaf') });
    assert.equal(all('.flow-graph-svg').length, 1);
    assert.equal(all('.pt-flow-graph')[0].dataset.theme, 'dark');
    assert.equal(all('.junction').length, junctions);
    assert.equal(nodes.length, count);
    const paths = all('.edgePath').map(path => path.getAttribute('d'));
    if (count === 6) assert.equal(paths.length, 10);
    assert.ok(paths.length >= 10);
    assert.ok(paths.every(path => /^M .* C /.test(path) && !path.includes(' L ')));
    const leaf = nodes[0];
    viewport.scrollLeft = 80;
    viewport.scrollTop = 60;
    viewport.dispatchEvent({ type: 'pointerdown', button: 0, pointerId: 7, clientX: 100, clientY: 100, target: leaf });
    viewport.dispatchEvent({ type: 'pointermove', pointerId: 7, clientX: 70, clientY: 55, preventDefault() {} });
    viewport.dispatchEvent({ type: 'pointerup', pointerId: 7, clientX: 70, clientY: 55 });
    assert.equal(viewport.scrollLeft, 110);
    assert.equal(viewport.scrollTop, 105);
    leaf.dispatchEvent({ type: 'click', stopPropagation() {} });
  }
});

test('compact nodes and wrapped long labels in both languages', () => {
  const { nodes } = scene({
    source: 'Hi then {tiny|This branch leaf is deliberately long enough to require several wrapped lines} then This ordinary node is deliberately long enough to require several wrapped lines.',
    translation: '嗨，然后{短|这个分支叶节点特意写得很长，因此必须换成多行显示}，然后这个普通节点也特意写得很长，因此必须换成多行显示。',
  }, { nodeMaxWidth: 180, branchLeafMaxWidth: 140 });
  const leaf = text => nodes.find(node => node.dataset.flowRaw.includes(text));
  for (const label of ['Hi then ', '嗨，然后']) assert.ok(Number(leaf(label).children[0].getAttribute('width')) < 100);
  for (const [label, width] of [['branch leaf', 140], ['ordinary node', 180]]) {
    const [rect, text] = leaf(label).children;
    assert.equal(Number(rect.getAttribute('width')), width);
    assert.ok(text.children.length > 1);
  }
});

test('reordered slots retain leaf identity, palette and neutral fixed text', () => {
  const names = ['One:01', 'Two:02', 'Three:03', 'Four:04'];
  const colors = ['#d97757', '#6a9bcc', '#788c5d', '#b08ac4'];
  const rows = names.map((key, i) => ({ key, original: 'same', translation: '第' + i }));
  const tokens = names.map(name => '⟦' + name + '⟧');
  const data = template(tokens.join(' and '), tokens.toReversed().join('和'), tokens.map((token, i) =>
    [token, '{same|}', '{第' + i + '|}', [rows[i]]]));
  const { nodes, all, controller } = scene(data);
  assert.equal(nodes.some(node => node.dataset.flowToken), false);
  assert.ok(nodes.some(node => !node.dataset.flowTemplate));
  for (const node of nodes) {
    const index = names.indexOf(node.dataset.flowTemplate);
    assert.equal(node.dataset.flowTemplateColor, colors[index]);
  }
  for (const leaves of Object.values(controller.model.languageLeaves)) {
    for (const [index, name] of names.entries()) {
      const leaf = leaves.find(leaf => leaf.templateToken === name && leaf.value);
      assert.equal(leaf.templateRows[0], rows[index]);
      assert.equal(leaf.templateColor, colors[index]);
    }
  }
  const anchors = all('.junction');
  assert.ok(anchors.every(node => Number(node.getAttribute('r')) === 2.5));
  const emphasized = node => node.classList.contains('is-emphasized');
  nodes[0].dispatchEvent({ type: 'pointerenter' });
  assert.ok(anchors.some(emphasized) && !anchors.every(emphasized));
  nodes[0].dispatchEvent({ type: 'pointerleave' });
  assert.ok(!anchors.some(emphasized));
});

test('unbound slots ignore translations on unrelated keys', () => {
  const data = template('Pick ⟦Choice:01⟧.', '选择⟦Choice:01⟧。', [['⟦Choice:01⟧', '{same|other}']]);
  const rows = ['same', 'other'].map(original => ({ key: 'unrelated.' + original, original, translation: '错误借译' }));
  const model = flow.buildModel({ targetTemplate: data.targetTemplate, context: data.context, rows });
  const leaves = model.languageLeaves.chinese.filter(leaf => leaf.templateToken === 'Choice:01');
  assert.deepEqual(leaves.map(leaf => leaf.value), ['same', 'other']);
});

test('click and delayed hover share the page hint, cancelled by leave, render or destroy', t => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const sandbox = globalThis.document = new Document();
  t.after(() => { delete globalThis.document; });
  const data = template('Pick ⟦Choice:01⟧.', '选⟦Choice:01⟧。', [['⟦Choice:01⟧', '{a|b}', '{甲|乙}']]);
  const { controller, hint, all } = scene(data, { onSelect: () => assert.fail('unexpected navigation') });
  const fire = (type, clientX = 90) => all('.pt-flow-node').find(node => node.dataset.flowTemplate)
    .dispatchEvent({ type, clientX, clientY: 80, stopPropagation() {} });
  for (const cancel of [() => fire('pointerleave'), () => controller.render()]) {
    fire('pointerenter');
    t.mock.timers.tick(249);
    assert.equal(hint(), null);
    cancel();
    t.mock.timers.tick(1);
    assert.equal(hint(), null);
  }
  fire('pointerenter');
  t.mock.timers.tick(250);
  assert.equal(hint().textContent, 'Choice:01');
  const left = hint().style.left;
  fire('pointermove', 170);
  assert.notEqual(hint().style.left, left);
  fire('pointerleave');
  assert.equal(hint(), null);
  fire('click');
  assert.equal(sandbox.body.querySelector('.pt-flow-template-hint'), null);
  assert.partialDeepStrictEqual(hint().style, { position: 'fixed', opacity: '1', pointerEvents: 'none' });
  assert.equal(hint().title, undefined);
  hint().dispatchEvent({ type: 'animationend' });
  assert.equal(hint(), null);
  fire('click');
  fire('pointerenter');
  controller.destroy();
  t.mock.timers.tick(250);
  assert.equal(hint(), null);
});

test('current leaves and root labels preserve zoom and viewport until explicit focus', () => {
  const { controller, svg, viewport, all } = scene({ source: '{one|two}', translation: '{一|二}' },
    { onSelect: () => assert.fail('unexpected navigation') });
  const [first, second] = controller.model.languageLeaves.english.map(leaf => 'english:' + leaf.path);
  const chinese = 'chinese:' + controller.model.languageLeaves.chinese[0].path;
  const glowing = () => all('.pt-flow-node.is-current-entry');
  controller.setZoom(125);
  viewport.scrollLeft = 73;
  viewport.scrollTop = 29;
  controller.highlightCurrent([first, chinese], { focus: true });
  assert.deepEqual(glowing().map(node => node.dataset.flowLanguage).sort(), ['chinese', 'english']);
  assert.ok(glowing().every(node => !node.scrolledIntoView));
  controller.highlightCurrent([second]);
  assert.deepEqual(glowing().map(node => 'english:' + node.dataset.flowPath), [second]);
  assert.equal(all('.flow-graph-svg')[0], svg);
  assert.equal(all('.pt-flow-viewport')[0], viewport);
  assert.deepEqual([viewport.scrollLeft, viewport.scrollTop, controller.zoom], [73, 29, 125]);
  const leaf = glowing()[0];
  controller.highlight([second]);
  assert.equal(leaf.scrolledIntoView, undefined);
  controller.highlightCurrent(['english:root', 'chinese:root']);
  assert.equal(all('.flow-language-tree.is-current-entry-root').length, 2);
  assert.equal(glowing().length, 0);
  for (const [path, node] of [[second, leaf], ['english:root', all('.flow-language-tree')[0]]]) {
    controller.highlight([path], { focus: true });
    assert.deepEqual(node.scrolledIntoView, { block: 'center', inline: 'center' });
    assert.equal(all('.pt-flow-node.is-selected').length, 0);
  }
});

test('nested tokens only take space when expanded and inherit their parent slot', () => {
  const render = expression => scene({ context: { sourceExpression: 'Start ⟦Action:01⟧ end',
    slots: [{ token: '⟦Action:01⟧', expression }] }, templateTranslation: '开头⟦Action:01⟧结尾' });
  const clean = render('visible ');
  const nested = render('visible ⟦Action:01⟧');
  for (const attr of ['width', 'height']) assert.equal(nested.svg.getAttribute(attr), clean.svg.getAttribute(attr));
  const data = template('⟦Outer:01⟧; ⟦Inner:02⟧', '⟦Outer:01⟧；⟦Inner:02⟧', [
    ['⟦Outer:01⟧', 'before ⟦Inner:02⟧ after'], ['⟦Inner:02⟧', '{inner a|inner b}'],
  ]);
  const { controller, nodes } = scene({ context: data.context, templateTranslation: data.targetTemplate, translation: data.targetTemplate });
  const outer = controller.model.languageLeaves.english.filter(leaf => leaf.templateToken === 'Outer:01');
  assert.deepEqual(outer.map(leaf => leaf.value), ['before ', 'inner a', 'inner b', ' after']);
  assert.ok([...nodes, ...nested.nodes].every(node => !node.dataset.flowToken));
});

test('nested owners share the parent fill and keep distinct shadows even for repeated names', () => {
  function child(name, original, key) {
    return { key, original, __ptContext: { sourceExpression: original, tokens: ['⟦' + name + ':01⟧'] } };
  }
  const deep = child('Deep', '{deep one|deep two}');
  const inner = child('Child', '{inner|' + deep.original + '}');
  const sibling = child('Sibling', '{sibling one|sibling two}');
  const repeated = Array.from({ length: 12 }, (_, i) => child('Shared', `{leaf ${i} a|leaf ${i} b}`, 'child-' + i));
  const branches = [inner, sibling, ...repeated];
  const expression = '{before|' + branches.map(row => row.original).join('|') + '}';
  const data = template('⟦Parent:01⟧', '⟦Parent:01⟧', [['⟦Parent:01⟧', expression, expression]]);
  data.slotBindings[0].childBodies = [...branches, deep];
  const { nodes, hint } = scene({ ...data, mode: 'english' });
  const leaf = raw => nodes.find(node => node.dataset.flowRaw === raw);
  const nested = leaf('deep one');
  assert.equal(leaf('before').dataset.flowChildTemplate, undefined);
  assert.equal(leaf('inner').dataset.flowChildTemplate, 'Child:01');
  assert.equal(nested.dataset.flowChildTemplate, 'Deep:01');
  assert.equal(leaf('inner').dataset.flowTemplateColor, nested.dataset.flowTemplateColor);
  const names = ['inner', 'deep one', 'sibling one', ...repeated.map((_, i) => 'leaf ' + i + ' a')];
  assert.equal(new Set(names.map(raw => leaf(raw).dataset.flowChildColor)).size, names.length);
  assert.ok(nodes.every(node => node.children.filter(child => child.tagName.toLowerCase() === 'rect').length === 1));
  nested.dispatchEvent({ type: 'click', clientX: 120, clientY: 90, stopPropagation() {} });
  assert.equal(hint().textContent, '母模板：Parent:01\n子模板：Deep:01');
});

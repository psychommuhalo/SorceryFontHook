import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';
import { createRequire } from 'node:module';
import assignmentCards from '../userscript/49-assignment-ui.js';
import { Document as AssignmentDocument } from './fixtures/assignment-document.mjs';

const panelSource = fs.readFileSync(new URL('../userscript/50-ui-panel.js', import.meta.url), 'utf8');
const coreSource = fs.readFileSync(new URL('../userscript/15-core.js', import.meta.url), 'utf8');
const require = createRequire(import.meta.url);
const flow = require('../userscript/40-flow.js');
const routes = require('../userscript/25-routes.js');
const layout = require('../userscript/46-layout.js');
const sentences = require('../userscript/30-sentences.js');
const settingsSource = fs.readFileSync(new URL('../userscript/52-ui-settings.js', import.meta.url), 'utf8');
const writebackSource = fs.readFileSync(new URL('../userscript/51-ui-writeback.js', import.meta.url), 'utf8');
const writeback = require('../userscript/49-writeback.js');

function loadPanel(window = {}) {
  const context = { console, URL, AbortController, window };
  window.SorceryParaTranz ||= {};
  for (const [name, source] of [['15-core.js', coreSource], ['50-ui-panel.js', panelSource],
    ['51-ui-writeback.js', writebackSource], ['52-ui-settings.js', settingsSource]]) {
    vm.runInNewContext(source, context, { filename: name });
  }
  return window.SorceryParaTranz.ui;
}

function panelHarness({ getRows, settings, document = new AssignmentDocument(), initialFile = 17, popout,
  getFiles, completeView = sentences.completeSentenceView } = {}) {
  const createElement = document.createElement.bind(document);
  document.createElement = tag => {
    const element = createElement(tag);
    const replace = element.replaceChildren.bind(element);
    element.replaceChildren = (...nodes) => replace(...nodes.map(node => typeof node === 'string' ? document.createTextNode(node) : node));
    return element;
  };
  document.createElementNS = (_namespace, tag) => document.createElement(tag);
  const events = new EventTarget();
  const window = { URL, Event, AbortController, setTimeout, clearTimeout, queueMicrotask,
    addEventListener: events.addEventListener.bind(events), removeEventListener: events.removeEventListener.bind(events),
    dispatchEvent: events.dispatchEvent.bind(events),
    location: new URL(`https://paratranz.cn/projects/14173/strings?file=${initialFile}`) };
  const ui = loadPanel(window);
  window.document = document;
  const host = document.createElement('section');
  document.body.appendChild(host);
  let listener;
  let tab;
  let indexBuilds = 0;
  let completeViews = 0;
  const patches = [];
  const fetches = [];
  const fullBuilds = [];
  const deps = {
    api: { files: getFiles, async fileStrings(id, options) { fetches.push([String(id), Boolean(options?.force)]); return getRows(id, options); } },
    site: {
      currentFileId: location => Number(new URL(location.href).searchParams.get('file')),
      mountPanel(options) { tab = options; return { tab: host, destroy() {} }; },
      subscribeCurrent(callback) { listener = callback; return () => { listener = null; }; },
    },
    sentences: { ...sentences,
      buildFastIndex(rows) { indexBuilds += 1; return sentences.buildFastIndex(rows); },
      completeSentenceView(sentence) { completeViews += 1; return completeView(sentence); },
      patchRowTranslation(index, row, translation) { patches.push([row.id, translation]); return sentences.patchRowTranslation(index, row, translation); },
      rebuildFile() { fullBuilds.push('sync'); return []; },
      async rebuildFileAsync() { fullBuilds.push('async'); return []; },
    },
    flow, layout, popout, routes: getFiles ? routes : undefined,
  };
  const panel = ui.createUI({ document, window, host, deps, settings, deferMount: true });
  const field = name => host.querySelector(`[data-field="${name}"]`);
  const tick = () => new Promise(resolve => setImmediate(resolve));
  return { panel, ui, host, document, window, deps, field, tick, fetches, fullBuilds, patches,
    show() { panel.mount?.(); tab?.onShow?.(); },
    select(row, reason = 'row-click') {
      assert.equal(typeof listener, 'function', 'the visible tab subscribes to native row changes');
      return listener(row, { state: 'active', reason });
    },
    get indexBuilds() { return indexBuilds; }, get completeViews() { return completeViews; } };
}

function loadUiWriteback(store = new Map()) {
  const context = { console, GM_getValue: (key, fallback) => store.get(key) ?? fallback,
    GM_setValue: (key, value) => store.set(key, value) };
  vm.createContext(context);
  vm.runInContext(coreSource, context, { filename: '15-core.js' });
  vm.runInContext(writebackSource, context, { filename: '51-ui-writeback.js' });
  vm.runInContext(settingsSource, context, { filename: '52-ui-settings.js' });
  return context.SorceryParaTranz;
}

function writebackHarness({ enabled = true, mode = 'api', rows, api, site = {}, mapper = writeback } = {}) {
  const store = new Map();
  const { core, uiWriteback } = loadUiWriteback(store);
  const document = new AssignmentDocument();
  const host = document.createElement('section');
  host.innerHTML = `<div data-field="translation"></div>${uiWriteback.markup}`;
  const root = rows[0];
  const sentence = { kind: 'template', row: root, rows, templateTranslation: root.translation,
    context: { sourceExpression: root.original, slots: [{ token: '⟦Choice:01⟧', expression: 'wait' }] },
    slotBindings: [{ token: '⟦Choice:01⟧', sourceIndex: 0, targetExpression: '等候', rows: rows.slice(1) }] };
  const settings = { reverseMappingEnabled: enabled, writebackSubmitMode: mode };
  const updates = [];
  const controller = uiWriteback.mount({ host, window: { Event, setTimeout, clearTimeout }, document,
    deps: { core, writeback: mapper, api, site, assignmentUi: assignmentCards }, settings, currentRow: () => root,
    resolveUpdateRow: reference => rows.find(row => core.sameRow(reference, row)),
    baselineForRow: row => row.translation,
    onSaved: update => { updates.push(update); update.row.translation = update.translation; },
    afterSave() {} });
  const action = name => host.querySelector(`[data-action="writeback-${name}"]`);
  const field = name => host.querySelector(`[data-field="${name}"]`);
  const type = text => {
    const editor = field('translation');
    editor.textContent = text;
    editor.dispatchEvent({ type: 'input' });
  };
  const click = async name => {
    const button = action(name);
    for (const handler of button.listeners.click || []) await handler({ currentTarget: button });
  };
  controller.show(sentence, root.translation);
  return { host, action, field, type, click, controller, store, settings, updates,
    show() { controller.show(sentence, root.translation); }, draftsKey: uiWriteback.DRAFTS_KEY };
}

function settingsHarness({ api = {}, exporter = {}, picker, revokeObjectURL } = {}) {
  const saved = [];
  const changes = [];
  const context = { AbortController, GM_setValue: (key, value) => saved.push([key, value]) };
  context.SorceryParaTranz = { ui: { reviewVersion: () => 'test-version' } };
  vm.runInNewContext(settingsSource, context, { filename: '52-ui-settings.js' });
  const ui = context.SorceryParaTranz.uiSettings;
  const document = new AssignmentDocument();
  const host = document.createElement('section');
  host.innerHTML = `<button data-action="settings"></button>${ui.markup}`;
  for (const control of host.querySelectorAll('input')) control.type = control.getAttribute('type');
  const settings = ui.loadSettings();
  const controller = ui.mount({ host, document, window: { showDirectoryPicker: picker, URL: { revokeObjectURL } },
    deps: { api, reviewExport: exporter, sentences: {} }, settings,
    onChange: key => changes.push(key), onTokenChange: () => changes.push('token') });
  const action = name => host.querySelector(`[data-action="${name}"]`);
  const field = name => host.querySelector(`[data-field="${name}"]`);
  async function click(name) {
    const button = action(name);
    for (const handler of button.listeners.click || []) await handler({ currentTarget: button });
  }
  return { host, ui, settings, saved, changes, controller, action, field, click };
}

test('canonical writeback is opt-in, previews without submitting, and uses the current session on confirmation', async t => {
  const root = { id: 91, key: 'canonical.__template__', fileId: 17, rowIndex: 0,
    original: 'Please ⟦Choice:01⟧.', translation: '请⟦Choice:01⟧。', stage: 2 };
  const leaf = { id: 92, key: 'canonical.wait', fileId: 17, rowIndex: 1,
    original: 'wait', translation: '等候', stage: 2 };
  const calls = [];
  const user = { id: 42, username: 'reviewer' };
  const site = { currentUserIdentity: () => user, requestAsCurrentUser() {} };
  const harness = writebackHarness({ rows: [root, leaf], enabled: false, site,
    api: { async saveStringAsCurrentUser(update, value, session) {
      calls.push({ id: update.id, baseline: update.baseline, value });
      assert.equal(session.requestAsCurrentUser, site.requestAsCurrentUser);
      assert.equal(session.currentUserIdentity(), user);
      return { writebackReceipt: { accountName: user.username } };
    } } });
  t.after(() => harness.controller.destroy());
  const { action, field, type, click, settings, show } = harness;
  assert.equal(action('preview').disabled, true);
  settings.reverseMappingEnabled = true;
  show();
  type('请先⟦Choice:01⟧。');
  assert.deepEqual(calls, []);
  await click('preview');
  assert.equal(field('writeback-dialog').hidden, false);
  assert.equal(action('apply').disabled, false);
  const preview = field('writeback-preview').textContent;
  assert.match(preview, /请先/);
  assert.doesNotMatch(preview, /canonical\.__template__|\b91\b/);
  assert.deepEqual(calls, []);

  type('请再⟦Choice:01⟧。');
  assert.equal(field('writeback-dialog').hidden, true);
  await click('apply');
  assert.deepEqual(calls, []);

  await click('preview');
  root.stage = 5;
  await click('apply');
  assert.equal(action('apply').disabled, true);
  assert.match(field('writeback-status').textContent, /已审核/);
  assert.deepEqual(calls, []);

  root.stage = 2;
  await click('preview');
  await click('apply');
  assert.deepEqual(calls, [{ id: 91, baseline: '请⟦Choice:01⟧。', value: '请再⟦Choice:01⟧。' }]);
  assert.equal(root.translation, '请再⟦Choice:01⟧。');
  assert.equal(leaf.translation, '等候');
});

test('draft confirmation keeps an empty translation and fills only the matched native editor', async t => {
  const root = { id: 200, key: 'draft.__template__', fileId: 17, rowIndex: 1,
    original: 'Before ⟦Choice:01⟧', translation: '之前⟦Choice:01⟧', stage: 2 };
  const leaf = { id: 201, key: 'draft.wait', fileId: 17, rowIndex: 2,
    original: 'wait', translation: '等候', stage: 2 };
  let native = { ...root, id: 202, control: { value: '不相关' } };
  const inputs = [];
  const mapper = { ...writeback, reverseMapInput: () => ({ ok: true, updates: [{ row: root, translation: '' }] }) };
  const harness = writebackHarness({ rows: [root, leaf], mode: 'draft', site: { currentEditorRow: () => native }, mapper });
  t.after(() => harness.controller.destroy());
  harness.type('草稿');
  await harness.click('preview');
  await harness.click('apply');
  assert.equal(native.control.value, '不相关');
  const entry = Object.values(harness.store.get(harness.draftsKey)['14173'])[0];
  assert.equal(entry.translation, '');
  native = { ...root, control: { value: root.translation, dispatchEvent: event => inputs.push(event.type) } };
  harness.controller.applyDraft(false);
  assert.equal(native.control.value, '');
  assert.deepEqual(inputs, ['input']);
  assert.equal(root.translation, '之前⟦Choice:01⟧');
});

test('session submission stops later batches after uncertain results and never resends them', async () => {
  const { uiWriteback } = loadUiWriteback();
  const updates = Array.from({ length: 5 }, (_, index) => ({ row: { id: index + 1, stage: 2, translation: '旧' }, translation: '新' }));
  const calls = [];
  const saved = [];
  const session = { currentUserIdentity: () => ({ id: 42 }) };
  const outcomes = await uiWriteback.writebackUpdates({ async saveStringAsCurrentUser(row, translation, supplied) {
    calls.push(row.id);
    assert.equal(translation, '新');
    assert.equal(supplied, session);
    if (row.id === 2) throw Object.assign(new Error('unknown result'), { uncertain: true });
    return { writebackReceipt: { accountName: 'reviewer' } };
  } }, updates, session, update => saved.push(update.row.id));
  assert.deepEqual(calls, [1, 2, 3]);
  assert.deepEqual(saved, [1, 3]);
  assert.deepEqual(Array.from(outcomes, outcome => outcome.status), ['fulfilled', 'rejected', 'fulfilled', 'skipped', 'skipped']);
});

test('settings persist reading and export choices without starting export', async t => {
  let received;
  const { host, saved, changes, field, click, controller, settings } = settingsHarness({ api: { token: 'test-token' },
    exporter: { async exportAll(options) { received = options; return { mode: 'download' }; } } });
  t.after(() => controller.destroy());
  assert.deepEqual(host.querySelectorAll('[data-settings-group]').map(node => node.dataset.settingsGroup),
    ['sentence', 'writeback', 'api', 'export']);
  assert.equal(field('review-version').textContent, '版本 test-version');
  assert.equal(field('settings').hidden, true);
  await click('settings');
  assert.equal(field('settings').hidden, false);
  assert.equal(settings.reverseMappingEnabled, false);
  for (const [key, initial] of [['showEnglishSentence', true], ['showChineseSentence', true], ['flowEnabled', true], ['exportUntranslatedParts', false]]) {
    const control = host.querySelector(`[data-setting="${key}"]`);
    assert.equal(control.checked, initial);
    control.checked = !initial;
    control.dispatchEvent({ type: 'change' });
    assert.equal(saved.at(-1)[1][key], !initial);
    assert.equal(changes.at(-1), key);
  }
  assert.equal(received, undefined);
  await click('export-review');
  assert.equal(received.exportUntranslatedParts, true);
});

test('full export requires a token and obtains directory permission before API work', async t => {
  const calls = [];
  const directoryHandle = { name: 'review' };
  const api = { token: '' };
  const { click, field, controller } = settingsHarness({ api, picker: async () => {
    calls.push('picker'); return directoryHandle;
  }, exporter: { async exportAll(options) { calls.push('export');
    assert.equal(options.directoryHandle, directoryHandle);
    return { mode: 'directory', directoryName: 'review' };
  } } });
  t.after(() => controller.destroy());
  await click('export-review');
  assert.deepEqual(calls, []);
  assert.match(field('export-status').textContent, /保存 ParaTranz Token/);
  api.token = 'saved-token';
  await click('export-review');
  assert.deepEqual(calls, ['picker', 'export']);
  assert.equal(field('export-status').dataset.state, 'done');
});

test('export retains both TXT files, reports partial failure and releases replaced downloads', async () => {
  const links = [];
  const revoked = [];
  const exporter = {
    async exportAll(options) {
      options.download('完整句中英对照.txt', '正文');
      options.download('未翻译部分.txt', '缺译');
      return { mode: 'download', failures: [{ path: 'missing.json' }] };
    },
    createDownloadLink(_document, _window, name, text) {
      const link = { name, text, href: `blob:export-${links.length + 1}` };
      links.push(link);
      return link;
    },
  };
  const { click, action, field, controller } = settingsHarness({ api: { token: 'test-token' }, exporter,
    revokeObjectURL: url => revoked.push(url) });
  try {
    await click('export-review');
    assert.deepEqual(links.map(({ name, text }) => [name, text]), [['完整句中英对照.txt', '正文'], ['未翻译部分.txt', '缺译']]);
    assert.match(field('export-status').textContent, /导出不完整/);
    assert.equal(field('export-status').dataset.state, 'partial');
    assert.equal(action('export-review').disabled, false);
    assert.deepEqual(revoked, []);
    await click('export-review');
    assert.deepEqual(revoked, ['blob:export-1', 'blob:export-2']);
  } finally { controller.destroy(); }
  assert.deepEqual(revoked, ['blob:export-1', 'blob:export-2', 'blob:export-3', 'blob:export-4']);
});

test('cancel or destroy aborts export and discards a late download', async () => {
  for (const operation of ['cancel', 'destroy']) {
    let options;
    let finish;
    let created = 0;
    const { click, action, controller, field } = settingsHarness({ api: { token: 'test-token' }, exporter: {
      exportAll(value) { options = value; return new Promise(resolve => { finish = resolve; }); },
      createDownloadLink() { created += 1; },
    } });
    const inProgress = click('export-review');
    assert.equal(action('export-review').disabled, true);
    assert.equal(action('cancel-export').hidden, false);
    options.onProgress({ message: '已导出 1 个文件' });
    assert.equal(field('export-status').textContent, '已导出 1 个文件');
    if (operation === 'cancel') await click('cancel-export');
    else controller.destroy();
    assert.equal(options.signal.aborted, true);
    options.download('完整句中英对照.txt', '正文');
    finish({ mode: 'download' });
    await inProgress;
    assert.equal(created, 0);
    if (operation === 'cancel') {
      assert.equal(field('export-status').dataset.state, 'cancelled');
      assert.equal(action('export-review').disabled, false);
    }
    controller.destroy();
  }
});

test('saving a token delegates remember and notifies the panel only on explicit save', async () => {
  const applied = [];
  let tokenClears = 0;
  const api = {
    token: '',
    clearToken: () => { tokenClears += 1; },
    setToken(value, remember) { applied.push([value, remember]); this.token = value.replace(/^Bearer /, ''); },
  };
  const { host, click, changes, field, controller } = settingsHarness({ api });
  const input = host.querySelector('[data-token-input]');
  input.value = 'Bearer live-token';
  input.dispatchEvent({ type: 'input' });
  assert.deepEqual(applied, []);
  await click('save-token');
  assert.equal(tokenClears, 1, 'session-only save removes any previously remembered token');
  assert.deepEqual(applied, [['Bearer live-token', false]]);
  assert.deepEqual(changes, ['token']);
  assert.equal(input.value, 'live-token');
  controller.setApiStatus('读取失败', true);
  assert.equal(field('api-status').textContent, '读取失败');
  assert.equal(field('api-status').dataset.error, 'true');
});

test('panel builds one fast index, preserves the sentence and flow on slot switches, and patches only the edited row', async t => {
  const root = { id: 71, fileId: 17, rowIndex: 0, stage: 2, key: 'line.__body_template__',
    original: 'You ⟦Action:01⟧ then ⟦Place:02⟧.', translation: '你⟦Action:01⟧，然后⟦Place:02⟧。' };
  const action = { id: 72, fileId: 17, rowIndex: 1, stage: 2, key: 'line.wait', original: 'wait', translation: '等候' };
  const place = { id: 73, fileId: 17, rowIndex: 2, stage: 2, key: 'line.camp', original: 'camp', translation: '扎营' };
  const exact = (row, pointer) => ({ key: row.key, original: row.original, source_pointer: pointer });
  root.context = [
    `Source expression: ${root.original}`, 'Slots:', '⟦Action:01⟧ = wait', '⟦Place:02⟧ = camp', 'Source pointer: /line',
    `Template members: ${JSON.stringify([exact(action, '/line/0'), exact(place, '/line/1')])}`,
  ].join('\n');
  [action, place].forEach((row, index) => {
    row.context = `Source pointer: /line/${index}\nTemplate owners: ${JSON.stringify([exact(root, '/line')])}`;
  });
  const unrelated = { id: 74, fileId: 17, rowIndex: 3, stage: 2, key: 'line.other', original: 'Elsewhere.', translation: '别处。' };
  const rows = [root, action, place, unrelated];
  const harness = panelHarness({ getRows: async () => rows, settings: { flowLanguage: 'bilingual' } });
  const { panel, field, fetches, fullBuilds, patches } = harness;
  t.after(() => panel.destroy());
  assert.deepEqual(fetches, [], 'a hidden panel does not request rows');
  harness.show();
  harness.select({ ...action });
  await harness.tick();
  assert.deepEqual(fetches, [['17', false]]);
  assert.equal(harness.indexBuilds, 1);
  assert.equal(panel.activeSentence.row.id, root.id);
  assert.match(field('sentence').textContent, /You wait then camp\./);
  assert.match(field('translation').textContent, /你等候，然后扎营。/);
  const svg = field('flow').querySelector('.flow-graph-svg');
  assert.ok(svg);
  const text = field('translation').children[0];
  const before = panel.activeSentence;
  const rendered = harness.completeViews;
  harness.select({ ...place });
  assert.equal(panel.resolvedRow.id, place.id);
  assert.equal(panel.activeSentence, before);
  assert.equal(field('translation').children[0], text);
  assert.equal(field('flow').querySelector('.flow-graph-svg'), svg);
  assert.equal(harness.completeViews, rendered);
  assert.ok(field('flow').querySelectorAll('.pt-flow-node.is-current-entry').some(node => node.dataset.flowTemplate === 'Place:02'));

  harness.select({ ...place, translation: '安营' }, 'editor-change');
  await harness.tick();
  assert.deepEqual(patches, [[place.id, '安营']]);
  assert.equal(place.translation, '安营');
  assert.equal(unrelated.translation, '别处。');
  assert.match(field('translation').textContent, /你等候，然后安营。/);
  assert.equal(harness.completeViews, rendered + 1);
  assert.equal(harness.indexBuilds, 1);
  assert.deepEqual(fetches, [['17', false]]);
  assert.deepEqual(fullBuilds, []);
});

test('single-file ParaTranz responses show and highlight the active owned translation', async t => {
  const cases = [
    ['Sorcery1/Sorcery1_Localization.csv.json', 'L4_1_then_0', true],
    ['Sorcery1/FightScenes/assassin_extract.csv.json', 'Sorcery1.assassin.situationContent.opening.plays.playerLines.defend.0.0.1.then', false],
    ['Sorcery1/FightScenes/elvin_extract.csv.json', 'Sorcery1.elvin.situationContent.opening.plays.playerLines.strong.0.0.1.then', true],
  ];
  for (const [path, key, knownPath] of cases) await t.test(path, async t => {
    const source = JSON.parse(fs.readFileSync(new URL(`../../../utf8/模版句/${path}`, import.meta.url), 'utf8'));
    const leaf = source.find(row => row.key === key);
    const owner = leaf.context.match(/所属模板：[^\n]+::([^\n]+)/)[1].trim();
    const rows = source.filter(row => row.key === owner || row.context?.includes(`::${owner}`))
      .map((row, index) => ({ ...row, id: 100 + index }));
    const harness = panelHarness({ getRows: async () => rows,
      getFiles: async () => knownPath ? [{ id: 17, path: path.toLowerCase() }] : [],
      settings: { flowLanguage: 'bilingual' },
      completeView(sentence) {
        const view = sentences.completeSentenceView(sentence);
        return { ...view, chinese: `  ${view.chinese}\n` };
      },
    });
    const { panel, field } = harness;
    t.after(() => panel.destroy());
    harness.show();
    harness.select({ ...rows.find(row => row.key === key), ...(knownPath ? { relative_path: path } : {}) });
    await harness.tick();
    assert.equal(panel.activeSentence.row.key, owner);
    assert.equal(panel.resolvedRow.logicalRoute, knownPath ? path.toLowerCase() : '');
    assert.equal(String(panel.resolvedRow.__fileId), '17');
    assert.equal(panel.resolvedRow.__rowIndex, rows.findIndex(row => row.key === key));
    assert.equal(field('translation').textContent, `  ${panel.activeSentence.chineseComplete}\n`);
    assert.deepEqual(field('translation').querySelectorAll('.is-current-entry').map(mark => mark.textContent), [leaf.translation]);
    assert.ok(field('flow').querySelectorAll('.pt-flow-node.is-current-entry').length > 0);
  });
});

test('panel docks both flow groups between the header and scrolling body', async t => {
  const row = { id: 71, fileId: 17, rowIndex: 0, stage: 2, key: 'line', original: 'Start.', translation: '开始。' };
  const harness = panelHarness({ getRows: async () => [row], settings: { flowLanguage: 'chinese' } });
  const { panel, host, field, document } = harness;
  t.after(() => panel.destroy());
  harness.show();
  harness.select(row);
  await harness.tick();

  const head = host.querySelector('.pt-head');
  const tools = field('flow-tools');
  const body = host.querySelector('.pt-body');
  const sections = host.children.filter(node => node.nodeType === 1);
  assert.ok(tools.parentNode === host);
  assert.ok(sections.indexOf(head) < sections.indexOf(tools));
  assert.equal(sections.indexOf(body), sections.indexOf(tools) + 1);
  assert.ok(body.contains(field('flow')));
  assert.equal(tools.hidden, false);
  assert.ok(field('flow-language-controls').querySelector('.pt-flow-controls.is-docked'));
  assert.ok(field('flow-navigation-controls').querySelector('.pt-flow-zoom.is-docked'));
  assert.equal(field('flow').querySelector('.pt-flow-overlay').children.length, 0);

  const css = document.getElementById(`${host.id}-style`).textContent;
  const toolbar = css.match(/\.pt-flow-tools\{([^}]+)\}/)?.[1];
  assert.ok(toolbar);
  for (const declaration of ['position:relative', 'z-index:6', 'overflow:visible', 'display:flex', 'flex:0 0 auto',
    'align-items:center', 'flex-wrap:wrap', 'border-bottom:1px solid var(--pt-line)']) {
    assert.ok(toolbar.includes(declaration), declaration);
  }
});

test('panel resizes only visible sibling columns in a horizontal flex parent and releases its styles', t => {
  const { panel, host, document, window, deps, show } = panelHarness({ getRows: async () => [] });
  t.after(() => panel.destroy());
  document.defaultView = window;
  document.querySelector = document.body.querySelector.bind(document.body);
  window.innerWidth = 1360;
  window.getComputedStyle = node => node.style;
  let onMutation;
  const watched = new Map();
  window.MutationObserver = class {
    constructor(callback) { onMutation = callback; }
    observe(node, options) { watched.set(node, options); }
    disconnect() { watched.clear(); }
  };
  const parent = document.body.appendChild(document.createElement('div'));
  Object.assign(parent.style, { display: 'flex', flexDirection: 'row' });
  const editor = parent.appendChild(document.createElement('div'));
  const root = editor.appendChild(document.createElement('div'));
  const sidebar = parent.appendChild(document.createElement('aside'));
  sidebar.className = 'sidebar-right';
  sidebar.appendChild(host);
  const third = parent.appendChild(document.createElement('div'));
  third.style.display = 'none';
  deps.site.currentEditorState = () => ({ root });
  sidebar.style.width = '265px';
  sidebar.style.setProperty('--pt-sidebar-right-width', '18rem');
  editor.style.setProperty('--pt-sidebar-right-width', '24rem');
  const handle = () => parent.querySelector('[data-sorcery-layout-resize]');
  assert.equal(handle(), null);

  show();
  assert.ok(handle());
  assert.deepEqual([...watched.keys()], [parent, editor, sidebar, third]);
  assert.ok([...watched.values()].every(options => !options.subtree));
  for (const stop of [
    () => { parent.style.display = 'grid'; },
    () => { parent.style.flexDirection = 'column'; },
    () => { third.style.display = 'block'; },
    () => { document.body.appendChild(editor); },
  ]) {
    const detachedHandle = handle();
    assert.ok(detachedHandle.style.getPropertyValue('--pt-sidebar-right-width'));
    stop();
    panel.syncLayout();
    assert.equal(handle(), null);
    assert.equal(detachedHandle.style.getPropertyValue('--pt-sidebar-right-width'), '');
    assert.equal(sidebar.style.width, '265px');
    assert.equal(sidebar.style.getPropertyValue('--pt-sidebar-right-width'), '18rem');
    assert.equal(editor.style.getPropertyValue('--pt-sidebar-right-width'), '24rem');
    assert.equal(parent.style.position || '', '');
    parent.style.display = 'flex';
    parent.style.flexDirection = 'row';
    third.style.display = 'none';
    if (editor.parentNode !== parent) parent.insertBefore(editor, sidebar);
    panel.syncLayout();
    assert.ok(handle());
  }
  const added = parent.appendChild(document.createElement('div'));
  added.hidden = true;
  onMutation([{ type: 'childList', target: parent }]);
  assert.ok(handle());
  assert.ok(watched.has(added));
  added.hidden = false;
  onMutation([{ type: 'attributes', target: added }]);
  assert.equal(handle(), null);
  assert.equal(watched.size, 0);
});

test('automatic panel theme uses body background brightness after explicit site themes', t => {
  const { panel, host, document, window } = panelHarness({ getRows: async () => [], settings: { theme: 'auto' } });
  t.after(() => panel.destroy());
  window.getComputedStyle = node => node.style;
  document.body.style.backgroundColor = 'rgb(26, 32, 38)';
  panel.syncTheme();
  assert.equal(host.dataset.theme, 'dark');
  document.body.dataset.bsTheme = 'light';
  panel.syncTheme();
  assert.equal(host.dataset.theme, 'light');
  delete document.body.dataset.bsTheme;
  document.body.style.backgroundColor = 'rgba(0, 0, 0, 0)';
  panel.syncTheme();
  assert.equal(host.dataset.theme, 'light');
  document.body.dataset.theme = 'dark';
  panel.syncTheme();
  assert.equal(host.dataset.theme, 'dark');
});

test('a stale file response cannot replace the current panel or rebuild its index', async t => {
  const first = { id: 1, fileId: 17, rowIndex: 0, key: 'first', original: 'First.', translation: '第一句。', stage: 2 };
  const second = { id: 2, fileId: 18, rowIndex: 0, key: 'second', original: 'Second.', translation: '第二句。', stage: 2 };
  let finishFirst;
  let firstSignal;
  const harness = panelHarness({ settings: { flowEnabled: false }, getRows(id, options) {
    if (String(id) === '18') return [second];
    firstSignal = options.signal;
    return new Promise(resolve => { finishFirst = resolve; });
  } });
  const { panel, window, field } = harness;
  t.after(() => panel.destroy());
  harness.show();
  harness.select(first);
  window.location.search = '?file=18';
  harness.select(second);
  await harness.tick();
  assert.equal(firstSignal.aborted, true);
  assert.match(field('translation').textContent, /第二句。/);
  finishFirst([first]);
  await harness.tick();
  assert.equal(panel.activeSentence.row.id, second.id);
  assert.match(field('translation').textContent, /第二句。/);
  assert.equal(harness.indexBuilds, 1);
  assert.deepEqual(harness.fullBuilds, []);
});

test('manual refresh reports the current outcome and replaces the index only after success', async t => {
  const row = { id: 31, fileId: 17, key: 'refresh', original: 'Refresh.', translation: '刷新。', stage: 2 };
  let reject = false;
  const harness = panelHarness({ settings: { flowEnabled: false }, async getRows(_id, options) {
    if (reject) throw new Error('连接失败');
    return [{ ...row, translation: options.force ? '已刷新。' : row.translation }];
  } });
  const { panel, host, field } = harness;
  t.after(() => panel.destroy());
  harness.show();
  harness.select(row);
  await harness.tick();
  const button = host.querySelector('[data-action="manual-refresh"]');
  const click = () => button.listeners.click[0]({ currentTarget: button });
  await click();
  assert.equal(button.getAttribute('aria-busy'), 'false');
  assert.match(field('api-status').textContent, /已刷新/);
  assert.equal(field('translation').textContent, '已刷新。');
  assert.equal(harness.indexBuilds, 2);
  reject = true;
  await click();
  assert.match(field('api-status').textContent, /连接失败/);
  assert.equal(field('api-status').dataset.error, 'true');
  assert.equal(harness.indexBuilds, 2);
  assert.deepEqual(harness.fetches, [['17', false], ['17', true], ['17', true]]);
});

test('a popout reuses the current sentence and closes with its owning page', async t => {
  const row = { id: 41, fileId: 17, key: 'popout', original: 'In view.', translation: '当前内容。', stage: 2 };
  const popupDocument = new AssignmentDocument();
  const popupHost = popupDocument.createElement('section');
  const popupWindow = { document: popupDocument };
  popupDocument.body.appendChild(popupHost);
  let closes = 0;
  const harness = panelHarness({ settings: { flowEnabled: false }, getRows: async () => [row], popout: {
    createPopout({ onShellReady }) {
      return { open() { onShellReady(popupDocument, popupHost, popupWindow); return true; }, close() { closes += 1; } };
    },
  } });
  t.after(() => harness.panel.destroy());
  harness.show();
  harness.select(row);
  await harness.tick();
  harness.host.querySelector('[data-action="open-popout"]').dispatchEvent({ type: 'click' });
  assert.equal(popupHost.querySelector('[data-field="translation"]').textContent, '当前内容。');
  assert.equal(popupHost.querySelector('[data-action="manual-refresh"]').hidden, true);
  assert.deepEqual(harness.fetches, [['17', false]]);
  assert.deepEqual(harness.fullBuilds, []);
  harness.window.dispatchEvent(new Event('pagehide'));
  assert.equal(closes, 1);
  assert.equal(popupHost.parentNode, null);
  assert.equal(harness.host.parentNode, null);
});

test('SPA lifecycle waits for the native tab, remounts after replacement and respects the project route', async t => {
  const document = new AssignmentDocument();
  document.querySelector = selector => document.body?.querySelector(selector);
  const observers = [];
  class MutationObserver {
    constructor(callback) { this.callback = callback; observers.push(this); }
    observe() {}
    disconnect() { this.disconnected = true; }
  }
  const window = { location: new URL('https://paratranz.cn/projects/4/strings'), MutationObserver, queueMicrotask };
  window.history = { pushState(_state, _title, url) { window.location = new URL(url, window.location); } };
  const originalPush = window.history.pushState;
  const ui = loadPanel(window);
  window.document = document;
  const deps = { site: {
    findTabReference: (_doc, sidebar) => sidebar?.querySelector('[role="tab"]'),
    mountPanel({ element, reference }) {
      const sidebar = reference.parentNode;
      sidebar.appendChild(element);
      const tab = document.createElement('button');
      sidebar.appendChild(tab);
      return { tab, destroy() { tab.remove(); } };
    },
  } };
  const lifecycle = ui.installLifecycle({ document, window, deps });
  t.after(() => lifecycle.destroy());
  const tick = () => new Promise(resolve => setImmediate(resolve));
  const panel = () => document.getElementById(ui.ROOT_ID);
  const addSidebar = () => {
    const sidebar = document.createElement('aside');
    sidebar.className = 'sidebar-right';
    document.body.appendChild(sidebar);
    const nativeTab = document.createElement('button');
    nativeTab.setAttribute('role', 'tab');
    sidebar.appendChild(nativeTab);
    return sidebar;
  };
  await tick();
  assert.equal(panel(), null);
  window.history.pushState({}, '', '/projects/14173/strings');
  await tick();
  assert.equal(panel(), null, 'the route can arrive before the tab');
  const sidebar = addSidebar();
  observers[0].callback([{ type: 'childList', target: document.body, addedNodes: [sidebar] }]);
  await tick();
  const first = panel();
  assert.ok(first);
  assert.equal(first.parentNode, sidebar);
  assert.equal(ui.autoMount({ document, window, deps }).host, first);

  sidebar.remove();
  const replacement = addSidebar();
  observers[0].callback([{ type: 'childList', target: document.body, addedNodes: [replacement], removedNodes: [sidebar] }]);
  await tick();
  assert.ok(panel());
  assert.notEqual(panel(), first);
  assert.equal(panel().parentNode, replacement);
  assert.equal(first.parentNode, null);

  window.history.pushState({}, '', '/projects/14173/files');
  await tick();
  assert.equal(panel(), null);
  lifecycle.destroy();
  assert.equal(window.history.pushState, originalPush);
  assert.equal(observers[0].disconnected, true);
});

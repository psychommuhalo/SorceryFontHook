import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';
import assignmentCards from '../userscript/49-assignment-ui.js';
import { Document } from './fixtures/assignment-document.mjs';
import flow from '../userscript/40-flow.js';
import routes from '../userscript/25-routes.js';
import site from '../userscript/45-site.js';
import layout from '../userscript/46-layout.js';
import sentences from '../userscript/30-sentences.js';
import writeback from '../userscript/49-writeback.js';
import batchImport from '../userscript/48-batch-import.js';

const tick = () => new Promise(resolve => setImmediate(resolve));
const address = 'https://paratranz.cn/projects/14173/strings?file=17';
function load(window, files, globals = {}) {
  const context = vm.createContext({ console, URL, AbortController, ...globals, window });
  for (const name of files) {
    const source = fs.readFileSync(new URL('../userscript/' + name + '.js', import.meta.url), 'utf8');
    vm.runInContext(source, context, { filename: name });
  }
  return (window || context).SorceryParaTranz;
}
const loadPanel = window => load(window, ['15-core', '50-ui-panel', '51-ui-writeback', '52-ui-settings']).ui;
function controls(host, prefix = '') {
  const action = name => host.querySelector('[data-action="' + prefix + name + '"]');
  const field = name => host.querySelector('[data-field="' + name + '"]');
  async function click(name) {
    const button = action(name);
    for (const handler of button.listeners.click || []) await handler({ currentTarget: button });
  }
  return { action, field, click };
}
function panelHarness(t, { getRows = () => [], settings, getFiles, completeView = sentences.completeSentenceView } = {}) {
  const document = new Document();
  const window = Object.assign(new EventTarget(), { URL, Event, AbortController, setTimeout, clearTimeout,
    queueMicrotask, location: new URL(address) });
  const ui = loadPanel(window);
  window.document = document;
  const host = document.body.appendChild(document.createElement('section'));
  let listener, tab, currentRow;
  const select = (row, reason = 'row-click') => listener(row, { state: 'active', reason });
  const routeEvents = [];
  const inspect = reason => {
    routeEvents.push(reason);
    if (currentRow) select(currentRow, reason);
  };
  const fileStrings = t.mock.fn(getRows);
  const build = t.mock.fn(sentences.buildFastIndex);
  const view = t.mock.fn(completeView);
  const patch = t.mock.fn(sentences.patchRowTranslation);
  const deps = {
    api: { files: getFiles, fileStrings }, batchImport, writeback, flow, layout, routes: getFiles && routes,
    sentences: { ...sentences, buildFastIndex: build, completeSentenceView: view, patchRowTranslation: patch,
      rebuildFile: assert.fail, rebuildFileAsync: assert.fail },
    site: {
      currentFileId: location => location.searchParams.get('file'),
      mountPanel(options) {
        tab = options;
        return { tab: host, destroy() {} };
      },
      subscribeCurrent(callback) {
        listener = callback;
        return Object.assign(() => { listener = null; }, {
          refresh: () => inspect('refresh'), notifyRouteChange: () => inspect('route-change'),
        });
      },
    },
  };
  const panel = ui.createUI({ document, window, host, deps, settings, deferMount: true });
  t.after(() => panel.destroy());
  return { panel, host, document, window, deps, ...controls(host), select, patch, routeEvents,
    get fetches() { return fileStrings.mock.calls.map(({ arguments: [id, opts] }) => [String(id), !!opts?.force]); },
    get indexBuilds() { return build.mock.callCount(); },
    get completeViews() { return view.mock.callCount(); },
    setCurrent(row) { currentRow = row; },
    show() {
      panel.mount?.();
      tab?.onShow?.();
    },
  };
}

function loadUiWriteback(store = new Map()) {
  return load(undefined, ['15-core', '51-ui-writeback', '52-ui-settings'], {
    GM_getValue: (key, fallback) => store.get(key) ?? fallback, GM_setValue: (key, value) => store.set(key, value),
  });
}

function writebackHarness(t, { enabled = true, mode = 'api', api, site = {}, mapper = writeback, row }) {
  const store = new Map();
  const { core, uiWriteback } = loadUiWriteback(store);
  const document = new Document();
  const host = document.createElement('section');
  host.innerHTML = `<div data-field="translation"></div>${uiWriteback.markup}`;
  const root = row || { id: 91, key: 'canonical.__template__', fileId: 17, rowIndex: 0,
    original: 'Please ⟦Choice:01⟧.', translation: '请⟦Choice:01⟧。', stage: 2 };
  const leaf = { id: 92, key: 'canonical.wait', fileId: 17, rowIndex: 1, original: 'wait', translation: '等候', stage: 2 };
  const rows = row ? [row] : [root, leaf];
  const sentence = row ? sentences.rebuildCurrent(rows, row) : { kind: 'template', row: root, rows, templateTranslation: root.translation,
    context: { sourceExpression: root.original, slots: [{ token: '⟦Choice:01⟧', expression: 'wait' }] },
    slotBindings: [{ token: '⟦Choice:01⟧', sourceIndex: 0, targetExpression: '等候', rows: rows.slice(1) }] };
  const settings = { reverseMappingEnabled: enabled, writebackSubmitMode: mode };
  const controller = uiWriteback.mount({ host, window: { Event, setTimeout, clearTimeout,
    location: new URL('https://paratranz.cn/projects/14173/strings') }, document,
    deps: { core, batchImport, routes, sentences, writeback: mapper, api: { projectId: 14173, ...api }, site, assignmentUi: assignmentCards }, settings, currentRow: () => root,
    resolveUpdateRow: reference => rows.find(row => core.sameRow(reference, row)),
    baselineForRow: row => row.translation,
    onSaved: update => { update.row.translation = update.translation; },
    afterSave() {} });
  const buttons = controls(host, 'writeback-');
  function type(text) {
    const editor = buttons.field('translation');
    editor.textContent = text;
    editor.dispatchEvent({ type: 'input' });
  }
  const show = () => controller.show(sentence, root.translation);
  show();
  t.after(() => controller.destroy());
  const drafts = project => Object.values(store.get(uiWriteback.DRAFTS_KEY)?.[project] || {});
  return { ...buttons, host, root, leaf, type, controller, drafts, settings, show };
}

function settingsHarness({ api = {}, exporter = {}, picker, revokeObjectURL } = {}) {
  const saved = [];
  const changes = [];
  const window = { SorceryParaTranz: { ui: { reviewVersion: () => 'test-version' } } };
  const { uiSettings: ui } = load(window, ['52-ui-settings'], { GM_setValue: (key, value) => saved.push([key, value]) });
  const document = new Document();
  const host = document.createElement('section');
  host.innerHTML = `<button data-action="settings"></button>${ui.markup}`;
  for (const control of host.querySelectorAll('input')) control.type = control.getAttribute('type');
  const settings = ui.loadSettings();
  const controller = ui.mount({ host, document, window: { showDirectoryPicker: picker, URL: { revokeObjectURL } },
    deps: { api, reviewExport: exporter, batchImport, sentences }, settings,
    onChange: key => changes.push(key), onTokenChange: () => changes.push('token') });
  return { ...controls(host), host, settings, saved, changes, controller };
}

test('canonical writeback is opt-in, previews without submitting, and uses the current session on confirmation', async t => {
  const user = { id: 42, username: 'reviewer' };
  const site = { currentUserIdentity: () => user, requestAsCurrentUser() {} };
  const save = t.mock.fn(async () => ({ writebackReceipt: { accountName: user.username } }));
  const { action, field, type, click, settings, show, root, leaf } = writebackHarness(t, {
    enabled: false, site, api: { saveStringAsCurrentUser: save },
  });
  assert.equal(action('preview').disabled, true);
  settings.reverseMappingEnabled = true;
  show();
  type('请先⟦Choice:01⟧。');
  await click('preview');
  assert.equal(field('writeback-dialog').hidden, false);
  assert.equal(action('apply').disabled, false);
  const preview = field('writeback-preview').textContent;
  assert.match(preview, /请先/);
  assert.doesNotMatch(preview, /canonical\.__template__|\b91\b/);
  type('请再⟦Choice:01⟧。');
  assert.equal(field('writeback-dialog').hidden, true);
  await click('apply');
  await click('preview');
  root.stage = 5;
  await click('apply');
  assert.equal(action('apply').disabled, true);
  assert.match(field('writeback-status').textContent, /已审核/);
  assert.equal(save.mock.callCount(), 0);
  root.stage = 2;
  await click('preview');
  await click('apply');
  assert.equal(save.mock.callCount(), 1);
  const [update, value, session] = save.mock.calls[0].arguments;
  assert.deepEqual([update.id, update.baseline, value], [91, '请⟦Choice:01⟧。', '请再⟦Choice:01⟧。']);
  assert.equal(session.requestAsCurrentUser, site.requestAsCurrentUser);
  assert.equal(session.currentUserIdentity(), user);
  assert.equal(root.translation, '请再⟦Choice:01⟧。');
  assert.equal(leaf.translation, '等候');
});

test('draft confirmation keeps an empty translation and fills only the matched native editor', async t => {
  let native = { id: 202, control: { value: '不相关' } };
  const inputs = [];
  const mapper = { ...writeback, reverseMapInput: () => ({ ok: true, updates: [{ row: root, translation: '' }] }) };
  const { root, type, click, controller, drafts } = writebackHarness(t, { mode: 'draft', site: { currentEditorRow: () => native }, mapper });
  native = { ...root, ...native };
  type('草稿');
  await click('preview');
  await click('apply');
  assert.equal(native.control.value, '不相关');
  assert.equal(drafts(14173)[0].translation, '');
  native = { ...root, control: { value: root.translation, dispatchEvent: event => inputs.push(event.type) } };
  controller.applyDraft(false);
  assert.equal(native.control.value, '');
  assert.deepEqual(inputs, ['input']);
  assert.equal(root.translation, '请⟦Choice:01⟧。');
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

test('settings save the token explicitly and obtain directory permission before exporting', async t => {
  const calls = [];
  const directoryHandle = { name: 'review' };
  const api = { token: '', clearToken: () => calls.push('clear'), setToken(value, remember) {
    calls.push([value, remember]);
    this.token = value.replace(/^Bearer /, '');
  } };
  const { host, settings, field, saved, changes, click, controller } = settingsHarness({ api,
    picker: async () => {
      calls.push('picker');
      return directoryHandle;
    },
    exporter: { async exportAll(options) {
      assert.equal(options.directoryHandle, directoryHandle);
      assert.ok(options.exportUntranslatedParts && options.aipe === batchImport);
      calls.push('export');
      return { mode: 'directory', directoryName: 'review' };
    } },
  });
  t.after(() => controller.destroy());
  assert.equal(field('review-version').textContent, '版本 test-version');
  assert.equal(field('settings').hidden, true);
  await click('settings');
  assert.equal(field('settings').hidden, false);
  assert.equal(settings.reverseMappingEnabled, false);
  const projects = host.querySelector('[data-setting="projectIds"]');
  projects.value = '14，35, 14';
  projects.dispatchEvent({ type: 'change' });
  assert.equal(settings.projectIds, '14, 35');
  for (const [key, initial] of [['showEnglishSentence', true], ['showChineseSentence', true], ['flowEnabled', true], ['exportUntranslatedParts', false], ['exportAipe', false]]) {
    const control = host.querySelector(`[data-setting="${key}"]`);
    assert.equal(control.checked, initial);
    control.checked = !initial;
    control.dispatchEvent({ type: 'change' });
    assert.equal(saved.at(-1)[1][key], !initial);
    assert.equal(changes.at(-1), key);
  }
  const input = host.querySelector('[data-token-input]');
  input.value = 'Bearer live-token';
  input.dispatchEvent({ type: 'input' });
  await click('export-review');
  assert.match(field('export-status').textContent, /保存 ParaTranz Token/);
  assert.deepEqual(calls, []);
  await click('save-token');
  assert.equal(changes.at(-1), 'token');
  assert.equal(input.value, 'live-token');
  await click('export-review');
  assert.deepEqual(calls, ['clear', ['Bearer live-token', false], 'picker', 'export']);
  assert.equal(field('export-status').dataset.state, 'done');
});

test('export progress, partial downloads, replacement and late cancellation', async () => {
  const links = [];
  const revoked = [];
  let pending;
  const exporter = {
    exportAll(options) {
      pending = { ...Promise.withResolvers(), ...options };
      return pending.promise;
    },
    createDownloadLink(doc, win, name, text) {
      const link = { name, text, href: 'blob:' + links.length };
      links.push(link);
      return link;
    },
  };
  const { click, controller, field, action } = settingsHarness({ api: { token: 'saved' }, exporter,
    revokeObjectURL: url => revoked.push(url) });
  const status = field('export-status');
  const files = [['完整句中英对照.txt', '正文'], ['未翻译部分.txt', '缺译']];
  for (const step of ['first', 'replace', 'cancel', 'destroy']) {
    const done = click('export-review');
    assert.ok(action('export-review').disabled && !action('cancel-export').hidden);
    pending.onProgress({ message: '已导出 1 个文件' });
    assert.equal(status.textContent, '已导出 1 个文件');
    if (step === 'cancel') await click('cancel-export');
    if (step === 'destroy') controller.destroy();
    for (const pair of files) pending.download(...pair);
    pending.resolve({ mode: 'download', failures: [{ path: 'missing.json' }] });
    await done;
    if (step === 'destroy' || step === 'cancel') {
      assert.ok(pending.signal.aborted);
      if (step === 'cancel') assert.equal(status.dataset.state, 'cancelled');
    } else {
      assert.deepEqual(links.slice(-2).map(link => [link.name, link.text]), files);
      assert.equal(status.dataset.state, 'partial');
      assert.match(status.textContent, /导出不完整/);
      assert.deepEqual(revoked, step === 'first' ? [] : ['blob:0', 'blob:1']);
    }
    if (step !== 'destroy') assert.equal(action('export-review').disabled, false);
  }
  assert.equal(links.length, 4);
  assert.deepEqual(revoked, links.map(link => link.href));
});

for (const [path, key, knownPath] of [
  ['Sorcery1/Sorcery1_Localization.csv.json', 'L4_1_then_0', true],
  ['Sorcery1/FightScenes/assassin_extract.csv.json', 'Sorcery1.assassin.situationContent.opening.plays.playerLines.defend.0.0.1.then', false],
  ['Sorcery1/FightScenes/elvin_extract.csv.json', 'Sorcery1.elvin.situationContent.opening.plays.playerLines.strong.0.0.1.then', true],
]) {
  test('panel highlights, switches and edits one owned occurrence in ' + path, async t => {
    const source = JSON.parse(fs.readFileSync(new URL('../../utf8/模版句/' + path, import.meta.url)));
    const leaf = source.find(row => row.key === key);
    const owner = leaf.context.match(/所属模板：[^\n]+::([^\n]+)/)[1].trim();
    const rows = source.filter(row => row.key === owner || row.context?.includes('::' + owner))
      .map((row, index) => ({ ...row, id: 100 + index }));
    const harness = panelHarness(t, { getRows: () => rows, settings: { flowLanguage: 'bilingual' },
      getFiles: async () => knownPath ? [{ id: 17, path: path.toLowerCase() }] : [],
      completeView(sentence) {
        const view = sentences.completeSentenceView(sentence);
        return { ...view, chinese: '  ' + view.chinese + '\n' };
      },
    });
    const { panel, field, patch, select, show } = harness;
    assert.deepEqual(harness.fetches, []);
    show();
    const selected = rows.find(row => row.key === key);
    select({ ...selected, ...(knownPath ? { relative_path: path } : {}) });
    await tick();
    const { activeSentence, resolvedRow } = panel;
    assert.equal(activeSentence.row.key, owner);
    assert.equal(resolvedRow.logicalRoute, knownPath ? path.toLowerCase() : '');
    assert.equal(String(resolvedRow.__fileId), '17');
    assert.equal(resolvedRow.__rowIndex, rows.indexOf(selected));
    const body = field('translation');
    assert.equal(body.textContent, '  ' + activeSentence.chineseComplete + '\n');
    assert.deepEqual(body.querySelectorAll('.is-current-entry').map(mark => mark.textContent), [leaf.translation]);
    const highlighted = () => field('flow').querySelectorAll('.pt-flow-node.is-current-entry');
    assert.ok(highlighted().length);
    const tools = field('flow-tools');
    const sections = harness.host.children.filter(node => node.nodeType === 1);
    const index = sections.indexOf(tools);
    assert.ok(!tools.hidden && sections.indexOf(harness.host.querySelector('.pt-head')) < index);
    assert.equal(sections[index + 1], harness.host.querySelector('.pt-body'));
    assert.ok(sections[index + 1].contains(field('flow')));
    assert.equal(field('flow').querySelector('.pt-flow-overlay').children.length, 0);
    assert.ok(field('flow-language-controls').querySelector('.pt-flow-controls.is-docked'));
    assert.ok(field('flow-navigation-controls').querySelector('.pt-flow-zoom.is-docked'));
    const svg = field('flow').querySelector('.flow-graph-svg');
    const [text] = body.children;
    const rendered = harness.completeViews;
    const other = rows.find(row => row !== selected && row.key !== owner && row.translation && !sentences.isTemplateRow(row));
    select({ ...other });
    assert.equal(panel.resolvedRow.id, other.id);
    assert.equal(panel.activeSentence, activeSentence);
    assert.equal(body.children[0], text);
    assert.equal(field('flow').querySelector('.flow-graph-svg'), svg);
    assert.equal(harness.completeViews, rendered);
    assert.ok(highlighted().some(node => node.dataset.flowRaw === other.translation));
    select({ ...other, translation: '安营' }, 'editor-change');
    await tick();
    assert.deepEqual(patch.mock.calls.map(({ arguments: [, row, text] }) => [row.id, text]), [[other.id, '安营']]);
    assert.equal(selected.translation, leaf.translation);
    assert.match(body.textContent, /安营/);
    assert.equal(harness.completeViews, rendered + 1);
    assert.equal(harness.indexBuilds, 1);
    assert.deepEqual(harness.fetches, [['17', false]]);
  });
}

test('panel resizes only visible sibling columns in a horizontal flex parent and releases its styles', t => {
  const { panel, host, document, window, deps, show } = panelHarness(t);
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
  parent.innerHTML = '<div><div></div></div><aside class="sidebar-right"></aside><div></div>';
  const [editor, sidebar, third] = parent.children;
  const root = editor.children[0];
  const horizontal = { display: 'flex', flexDirection: 'row' };
  Object.assign(parent.style, horizontal);
  sidebar.appendChild(host);
  third.style.display = 'none';
  deps.site.currentEditorState = () => ({ root });
  sidebar.style.width = '265px';
  sidebar.style.setProperty('--pt-sidebar-right-width', '18rem');
  editor.style.setProperty('--pt-sidebar-right-width', '24rem');
  const handle = () => parent.querySelector('[data-sorcery-layout-resize]');
  show();
  for (const stop of [
    () => { parent.style.display = 'grid'; },
    () => { parent.style.flexDirection = 'column'; },
    () => { third.style.display = 'block'; },
    () => { document.body.appendChild(editor); },
  ]) {
    const detachedHandle = handle();
    stop();
    panel.syncLayout();
    assert.equal(handle(), null);
    assert.deepEqual([detachedHandle, sidebar, editor].map(node => node.style.getPropertyValue('--pt-sidebar-right-width')),
      ['', '18rem', '24rem']);
    assert.equal(sidebar.style.width, '265px');
    Object.assign(parent.style, horizontal);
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
  const { panel, host, document, window } = panelHarness(t, { settings: { theme: 'auto' } });
  window.getComputedStyle = node => node.style;
  for (const [backgroundColor, bsTheme, theme, expected] of [
    ['rgb(26, 32, 38)', '', '', 'dark'], ['rgb(26, 32, 38)', 'light', '', 'light'],
    ['rgba(0, 0, 0, 0)', '', '', 'light'], ['', '', 'dark', 'dark'],
  ]) {
    document.body.style.backgroundColor = backgroundColor;
    Object.assign(document.body.dataset, { theme, bsTheme });
    panel.syncTheme();
    assert.equal(host.dataset.theme, expected);
  }
});

test('Vue and route changes cancel stale requests, refresh replaces cached rows only on success', async t => {
  const first = { id: 1, file: 17, key: 'first', original: 'First.', translation: '第一句。', authoritative: true };
  const second = { id: 2, file: '18', key: 'second', original: 'Second.', translation: '第二句。', authoritative: true };
  const pending = new Map();
  let refreshed = false;
  const harness = panelHarness(t, { settings: { flowEnabled: false }, getRows(id, { signal, force }) {
    if (id !== '17') return new Promise(resolve => pending.set(id, { signal, resolve }));
    if (refreshed) throw new Error('连接失败');
    refreshed = force;
    return [{ ...first, translation: force ? '已刷新。' : first.translation }];
  } });
  const { panel, window, show, setCurrent, field, click } = harness;
  setCurrent(first);
  show();
  await tick();
  window.location.search = '?file=18';
  panel.syncRoute();
  assert.deepEqual(harness.fetches, [['17', false]]);
  setCurrent(second);
  show();
  assert.deepEqual(harness.routeEvents, ['refresh', 'route-change', 'refresh']);
  window.location.search = '?file=19';
  setCurrent({ ...second, authoritative: false });
  panel.syncRoute();
  assert.ok(pending.get('18').signal.aborted);
  window.location.search = '';
  setCurrent(first);
  show();
  assert.ok(pending.get('19').signal.aborted);
  pending.get('19').resolve([]);
  pending.get('18').resolve([second]);
  await tick();
  assert.equal(harness.indexBuilds, 1);
  assert.equal(panel.activeSentence.row.id, first.id);
  assert.equal(field('translation').textContent, first.translation);
  for (const message of [/已刷新/, /连接失败/]) {
    await click('manual-refresh');
    assert.match(field('api-status').textContent, message);
    assert.equal(field('translation').textContent, '已刷新。');
    assert.equal(harness.indexBuilds, 2);
  }
  assert.equal(field('api-status').dataset.error, 'true');
  assert.deepEqual(harness.fetches, [['17', false], ['18', false], ['19', false], ['17', true], ['17', true]]);
});

test('empty or failed file inventory is retried on the next file', async t => {
  const getFiles = t.mock.fn(async () => [{ id: 19, name: 'file.json' }]);
  getFiles.mock.mockImplementationOnce(async () => { throw new Error('暂不可用'); }, 0);
  getFiles.mock.mockImplementationOnce(async () => [], 1);
  const { show, window, panel } = panelHarness(t, { getFiles });
  show();
  for (const file of [18, 19, 20]) {
    await tick();
    window.location.search = '?file=' + file;
    panel.syncRoute();
  }
  await tick();
  assert.equal(getFiles.mock.callCount(), 3);
});

test('dropping AIPE TXT previews errors and writes only confirmed local drafts even in API mode', async t => {
  const row = { id: 29, fileId: 9, key: 'line', original: 'Hello', translation: '你好', stage: 2 };
  const api = { projectId: 34, files: async () => [{ id: 9, name: 'a.json' }], fileStrings: () => [row],
    saveStringAsCurrentUser() { assert.fail('TXT must only generate local drafts'); } };
  const line = '[34:9:29] 你好呀';
  assert.equal(batchImport.single(line, row, 34), '你好呀');
  assert.throws(() => batchImport.single(line, row, 35), /不匹配/);
  assert.throws(() => batchImport.single(line + '\n[34:9:30] 再见', row, 34), /多句/);
  const { host, field, drafts, action, click } = writebackHarness(t, { api, row });
  const file = { name: 'polished.txt', text: async () => '[34:9:29] 你好呀\n[34:9:50] 不存在' };
  await host.listeners.drop[0]({ dataTransfer: { files: [file] }, preventDefault() {} });
  assert.match(field('writeback-status').textContent, /通过 1 句，变更 1 条，拦截 1 句/);
  assert.deepEqual(drafts(34), []);
  assert.equal(action('apply').disabled, false);
  await click('apply');
  assert.match(field('aipe-status').textContent, /已生成 1 条本地草稿.*译文框草稿/);
  assert.deepEqual(drafts(34).map(item => item.translation), ['你好呀']);
  assert.equal(row.translation, '你好');
});

test('reading mode safely formats the battle text and separates adjacent rounds from the editor', async t => {
  const prefix = 'Sorcery1.skunkbear.situationContent.playerDefends.formatStrings.';
  const rows = [
    ['10.0', 'Next.', '之后'], ['1.10', 'round.', '<i>现在</i><br><b>加粗</b><t><script>'],
    ['0.0', 'Previous.', '之前'], ['1.2', 'Current ', '本轮'],
  ].map(([suffix, original, translation], i) => ({ id: 40 + i, fileId: 17, key: prefix + '0.0.' + suffix, original, translation, stage: 2 }));
  const selected = rows[1];
  const result = sentences.battleContext(sentences.buildFastIndex(rows), selected);
  assert.deepEqual([result.previous.id, result.current.id, result.next.id], ['0.0.0', '0.0.1', '0.0.10']);
  assert.equal(result.current.english, 'Current round.');
  assert.equal(result.current.sentenceAST.english.children[1].children[0].row.key, selected.key);
  const harness = panelHarness(t, { settings: { flowEnabled: false }, getRows: async () => rows });
  harness.show();
  harness.select(selected);

  await tick();
  const body = harness.field('translation');
  assert.equal(body.querySelector('i').textContent, '现在');
  assert.ok(body.querySelector('br'));
  assert.equal(body.querySelector('b').textContent, '加粗');
  assert.equal(body.querySelector('script'), null);
  assert.equal(body.textContent, '现在加粗\t<script>');
  assert.match(harness.field('battle').textContent, /上回合.*之前.*本回合.*现在.*下回合.*之后/);
  const { action } = harness;
  assert.equal(action('copy-complete'), null);
  assert.equal(action('copy-ai'), null);
  assert.equal(harness.host.querySelector('[data-writeback-actions]').hidden, true);
  assert.equal(action('writeback-preview').hidden, true);
});

test('SPA delays mounting, reuses the active panel on pagination, and releases it on project changes', async t => {
  const document = new Document();
  document.querySelector = selector => document.body.querySelector(selector);
  document.querySelectorAll = selector => document.body.querySelectorAll(selector);
  t.mock.timers.enable({ apis: ['setTimeout', 'setInterval'] });
  const frames = new Set();
  const observers = [];
  const window = Object.assign(new EventTarget(), {
    location: new URL('/projects/4/files', address), navigation: new EventTarget(),
    MutationObserver: class {
      constructor(callback) { observers.push({ callback, observer: this }); }
      observe() {}
      disconnect() { this.disconnected = true; }
    },
    requestAnimationFrame(callback) {
      frames.add(callback);
      return callback;
    },
    cancelAnimationFrame: callback => frames.delete(callback),
    setTimeout, clearTimeout, setInterval, clearInterval,
  });
  const navigate = (_, title, path) => { window.location = new URL(path, window.location); };
  window.history = { pushState: navigate, replaceState: navigate };
  const ui = loadPanel(window);
  document.defaultView = window;
  const row = { id: 105, file: 17, rowIndex: 104, key: 'row', original: 'In view.', translation: '当前内容。' };
  const popupDocument = new Document();
  const popupWindow = { document: popupDocument };
  const popupHost = popupDocument.body;
  let closes = 0;
  let stops = 0;
  const fileStrings = t.mock.fn(() => [row]);
  const deps = { sentences, api: { fileStrings }, site: { ...site, subscribeCurrent(callback) {
    callback({ ...row, authoritative: true });
    return () => stops++;
  } }, popout: { createPopout: ({ onShellReady }) => ({
    open() {
      onShellReady(popupDocument, popupHost, popupWindow);
      return true;
    },
    close: () => closes++,
  }) } };
  const options = { document, window, deps, projectIds: [14173, 273] };
  const lifecycle = ui.installLifecycle(options);
  t.after(() => lifecycle.destroy());
  async function frame(delay) {
    if (delay) t.mock.timers.tick(delay);
    await Promise.resolve();
    assert.equal(frames.size, 1);
    const [run] = frames;
    frames.delete(run);
    run();
    await tick();
  }
  const addSidebar = () => document.body.appendChild(Object.assign(document.createElement('aside'), { className: 'sidebar-right' }));
  await frame();
  assert.equal(document.getElementById(ui.ROOT_ID), null);
  window.location = new URL(address);
  await frame(500);
  const first = window.__sorceryParaTranzReviewUI;
  for (let i = 0; i < 6; i++) await frame(250);
  assert.equal(first.mountController, null);
  const [bodyObserver, themeObserver] = observers;
  const sidebar = addSidebar();
  sidebar.innerHTML = '<div><ul class="nav nav-tabs"><li><a class="nav-link">术语(3)</a></li></ul></div><div class="tabs"></div>';
  bodyObserver.callback([{ type: 'childList', target: document.body, addedNodes: [sidebar] }]);
  await frame();
  assert.equal(ui.autoMount(options), first);
  first.mountController.show();
  await tick();
  const { fileCache, host, activeSentence, resolvedRow } = first;
  const [entry] = fileCache.values();
  const { action, click } = controls(host);
  const settings = action('settings');
  await click('settings');
  await click('open-popout');
  assert.equal(settings.getAttribute('aria-expanded'), 'true');
  const popup = popupWindow.__sorceryParaTranzReviewUI;
  assert.equal(popup.activeSentence, activeSentence);
  document.documentElement.setAttribute('data-bs-theme', 'dark');
  themeObserver.callback();
  assert.equal(first.host.dataset.theme, 'dark');
  assert.equal(popupHost.querySelector('[data-field="translation"]').textContent, '当前内容。');
  assert.equal(popupHost.querySelector('[data-action="manual-refresh"]').hidden, true);
  window.history.pushState({}, '', '?file=17&page=2');
  lifecycle.schedule();
  host.style.display = 'none';
  first.mountController.tab.setAttribute('aria-selected', 'false');
  await frame();
  assert.equal(host.style.display, 'flex');
  assert.equal(first.mountController.isCurrentActive(), true);
  const previous = first.mountController.tab;
  previous.removeAttribute('data-sorcery-paratranz-review-tab');
  await frame(500);
  assert.notEqual(first.mountController.tab, previous);
  window.history.replaceState({}, '', '?file=17&page=3');
  document.body.insertBefore(addSidebar(), sidebar);
  sidebar.querySelector('.tabs').style.display = 'none';
  const pane = sidebar.appendChild(Object.assign(document.createElement('div'), { className: 'tabs' }));
  await frame();
  assert.equal(host.parentNode, pane);
  assert.equal(document.querySelectorAll('[data-sorcery-paratranz-review-tab="tab"]').length, 1);
  sidebar.hidden = true;
  const replacement = addSidebar();
  bodyObserver.callback([{ type: 'attributes', target: sidebar, attributeName: 'hidden' }]);
  await frame();
  assert.equal(first.mountController, null);
  assert.deepEqual([host.parentNode, closes, stops], [null, 0, 0]);
  replacement.innerHTML = '<button>术语</button>';
  const nextTab = replacement.children[0];
  await frame(250);
  assert.equal(first.mountController.isVisible(), true);
  for (const [key, value] of Object.entries({ fileCache, activeSentence, resolvedRow })) assert.equal(first[key], value);
  assert.equal([...fileCache.values()][0], entry);
  assert.equal(settings.getAttribute('aria-expanded'), 'true');
  assert.equal(popupWindow.__sorceryParaTranzReviewUI, popup);
  assert.equal(fileStrings.mock.callCount(), 1);
  first.mountController.hide();
  const closed = first.mountController;
  closed.tab.hidden = true;
  bodyObserver.callback([{ type: 'attributes', target: closed.tab, attributeName: 'hidden' }]);
  await frame();
  assert.notEqual(first.mountController, closed);
  assert.equal(first.mountController.isVisible(), false);
  nextTab.remove();
  bodyObserver.callback([{ type: 'childList', target: replacement, removedNodes: [nextTab] }]);
  await frame();
  assert.equal(first.mountController, null);
  replacement.appendChild(nextTab);
  await frame(250);
  assert.equal(first.mountController.isVisible(), false);
  window.history.replaceState({}, '', '/projects/273/strings?file=17');
  await frame();
  const otherProject = ui.autoMount(options);
  assert.deepEqual([first.destroyed, popup.destroyed, fileCache.size, stops, closes], [true, true, 0, 1, 1]);
  assert.equal(otherProject.mountController.isVisible(), false);
  assert.equal(otherProject.fileCache.size, 0);
  window.history.pushState({}, '', '/projects/14173/files');
  await frame();
  assert.equal(document.getElementById(ui.ROOT_ID), null);
  lifecycle.schedule();
  window.dispatchEvent(new Event('pagehide'));
  t.mock.timers.tick(1000);
  assert.equal(frames.size, 0);
  assert.ok(observers.every(({ observer }) => observer.disconnected));
  assert.equal(window.history.pushState, navigate);
  assert.equal(window.history.replaceState, navigate);
});

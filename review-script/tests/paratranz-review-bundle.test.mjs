import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import { gunzipSync } from 'node:zlib';

const bundleUrl = new URL('../userscript/sorcery-paratranz-review.user.js', import.meta.url);
const bundlePath = fileURLToPath(bundleUrl);
const source = fs.readFileSync(bundlePath, 'utf8');
const metadataVersion = source.match(/^\/\/\s*@version\s+(\S+)$/m)?.[1];

test('bundled userscript has installable ParaTranz metadata and no token', () => {
  assert.match(source, /@match\s+https:\/\/paratranz\.cn\/\*/);
  assert.match(source, /@grant\s+GM_getValue/);
  assert.match(source, /@grant\s+GM_setValue/);
  assert.match(source, /@grant\s+GM_deleteValue/);
  assert.match(source, /@grant\s+GM_xmlhttpRequest/);
  assert.match(source, /@grant\s+unsafeWindow/);
  const metadata = source.split('// ==/UserScript==', 1)[0];
  const connections = Array.from(metadata.matchAll(/^\/\/\s*@connect\b(.*)$/gm), match => match[1].trim());
  assert.deepEqual(connections, ['paratranz.cn']);
  assert.doesNotMatch(source, /github\.com/i);
  assert.doesNotMatch(source, /Bearer\s+[A-Za-z0-9._~+/=-]{20,}/i);
});

test('bundle publishes its ordered modules and runtime entry', async () => {
  await import(bundleUrl.href);
  const bundle = globalThis.SorceryParaTranz.bundle;
  assert.ok(bundle);
  assert.equal(bundle.VERSION, '0.4.24');
  assert.equal(bundle.VERSION, metadataVersion);
  assert.deepEqual(bundle.MODULE_FILES, [
    '15-core.js', '20-api.js', '25-routes.js', '28-topology-delta.js', '30-sentences.js', '40-flow.js',
    '45-site.js', '46-layout.js', '47-popout.js', '49-structured-edit.js',
    '50-ui-panel.js', '51-ui-writeback.js', '52-ui-settings.js',
  ]);
  const sections = Array.from(source.matchAll(/^\/\* ---- (.+\.js) ---- \*\/$/gm), match => match[1]);
  assert.deepEqual(sections, bundle.MODULE_FILES);
  assert.deepEqual(Object.keys(bundle).sort(), ['MODULE_FILES', 'VERSION', 'mount', 'readToken', 'writeToken']);
  assert.equal(typeof bundle.mount, 'function');
});

test('install bundle does not load SOURCE proof packages or run SOURCE hash admission', async () => {
  await import(bundleUrl.href);
  assert.equal(globalThis.SorceryParaTranzReviewProof, undefined);
  for (const name of ['importReviewProof', 'sourceAdmissionQuery', 'refreshSourceAdmission']) {
    assert.equal(globalThis.SorceryParaTranz.api[name], undefined, name);
  }
  assert.doesNotMatch(source, /32-review-proof|crypto\.subtle|packageSha256|identitySha256|source_fingerprint|__sourceProofQuarantine/);
});

test('installed bundle maps native template and branch edits to exact ParaTranz row IDs', async () => {
  const capture = JSON.parse(gunzipSync(fs.readFileSync(
    new URL('../../tests/fixtures/native-freeblim-unbound-owner-r28.json.gz', import.meta.url))));
  await import(bundleUrl.href);
  const { routes, sentences, structuredEdit, topologyDelta } = globalThis.SorceryParaTranz;
  const { rows } = capture;
  const before = structuredClone(rows);
  const route = 'Sorcery2/Sorcery2.csv.json';
  const delta = await topologyDelta.load();
  assert.equal(delta.v, 3);
  assert.ok(Object.keys(delta.d[route]).length > 0);
  const index = routes.indexRows(rows, route);
  const root = rows.find(row => row.id === 1090582755);
  const sentence = sentences.buildSentence(route, index, root, delta);
  assert.equal(sentence.rootRow, root);
  const draft = structuredEdit.createDraft(sentence);
  assert.deepEqual(structuredEdit.collectChanges(draft), []);
  assert.match(draft.parts[0].text, /^就在这时/);
  draft.parts[0].text = draft.parts[0].text.replace('就在这时', '就在此时');
  assert.deepEqual(structuredEdit.collectChanges(draft), [
    { id: root.id, translation: root.translation.replace('就在这时', '就在此时') },
  ]);

  const branch = rows.find(row => row.id === 1090582757);
  const parent = sentences.buildSentence(route, index, branch, delta);
  assert.equal(parent.rootRow.id, 1090582756);
  const branchDraft = structuredEdit.createDraft(parent);
  assert.deepEqual(structuredEdit.collectChanges(branchDraft), []);
  const leaf = branchDraft.parts.find(part => part.kind === 'slot').children[0];
  assert.equal(leaf.rowId, branch.id);
  assert.equal(leaf.translation, branch.translation);
  leaf.translation = '有意思。看来有些事还能改变……';
  assert.deepEqual(structuredEdit.collectChanges(branchDraft), [
    { id: branch.id, translation: '有意思。看来有些事还能改变……' },
  ]);
  assert.deepEqual(rows, before);
});

test('settings display reports the install metadata version', () => {
  const ui = globalThis.SorceryParaTranz.ui;
  assert.equal(ui.reviewVersion(), metadataVersion);
  assert.match(source, /data-field=["']review-version["']/);
});

test('Tampermonkey unsafeWindow runtime reports the installed bundle version', () => {
  // Tampermonkey exposes page modules through unsafeWindow while `window`
  // remains the userscript sandbox.  The bundle entry and UI must publish to
  // the same root or the real settings panel falls back to “开发版”.
  const page = {};
  const sandbox = { console, unsafeWindow: page };
  sandbox.window = sandbox;
  sandbox.globalThis = sandbox;
  vm.runInNewContext(source, sandbox, { filename: 'sorcery-paratranz-review.user.js' });
  assert.equal(page.SorceryParaTranz.ui.reviewVersion(), metadataVersion);
  assert.equal(page.__SORCERY_PARATRANZ_REVIEW_RUNTIME__?.version, metadataVersion);
});

test('bundle token helpers normalize Bearer prefix without persisting when unavailable', async () => {
  const bundle = globalThis.SorceryParaTranz.bundle;
  assert.equal(bundle.readToken(), '');
  assert.equal(bundle.writeToken('Bearer demo-token'), 'demo-token');
  assert.equal(bundle.readToken(), 'demo-token');
});

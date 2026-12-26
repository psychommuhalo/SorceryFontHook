import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { gunzipSync } from 'node:zlib';

const here = path.dirname(fileURLToPath(import.meta.url));
const bundlePath = process.env.SORCERY_REVIEW_TEST_BUNDLE
  ? path.resolve(process.env.SORCERY_REVIEW_TEST_BUNDLE)
  : path.resolve(here, '../userscript/sorcery-paratranz-review.user.js');
const source = fs.readFileSync(bundlePath, 'utf8');
const metadataVersion = source.match(/^\/\/\s*@version\s+(\S+)$/m)?.[1];

test('bundled userscript has installable ParaTranz metadata and no token', () => {
  assert.match(source, /@match\s+https:\/\/paratranz\.cn\/\*/);
  assert.match(source, /@grant\s+GM_getValue/);
  assert.match(source, /@grant\s+GM_setValue/);
  assert.match(source, /@grant\s+GM_deleteValue/);
  assert.match(source, /@grant\s+GM_xmlhttpRequest/);
  assert.match(source, /@grant\s+unsafeWindow/);
  assert.match(source, /@connect\s+paratranz\.cn/);
  assert.doesNotMatch(source, /Bearer\s+[A-Za-z0-9._~+/=-]{20,}/i);
});

test('bundle publishes ordered development modules and update entry', async () => {
  await import(pathToFileURL(bundlePath).href);
  const bundle = globalThis.SorceryParaTranz.bundle;
  assert.ok(bundle);
  assert.equal(bundle.VERSION, '0.5.0');
  assert.equal(bundle.VERSION, metadataVersion);
  assert.deepEqual(bundle.MODULE_FILES, ['15-core.js', '20-api.js', '25-routes.js', '28-topology.js', '28-topology-runtime.js', '30-sentences.js', '40-flow.js', '45-site.js', '46-layout.js', '47-popout.js', '48-export.js', '48-batch-import.js', '49-owner.js', '49-assignment-ui.js', '49-writeback.js', '50-ui-panel.js', '51-ui-writeback.js', '52-ui-settings.js']);
  assert.deepEqual(await bundle.loadModules(), bundle.MODULE_FILES);
  assert.equal(bundle.UPDATE_URL, 'https://paratranz.cn/projects');
  assert.equal(typeof bundle.mount, 'function');
  assert.equal(typeof bundle.loadModules, 'function');
});

test('install bundle does not load SOURCE proof packages or run SOURCE hash admission', async () => {
  await import(pathToFileURL(bundlePath).href);
  assert.equal(globalThis.SorceryParaTranzReviewProof, undefined);
  for (const name of ['importReviewProof', 'sourceAdmissionQuery', 'refreshSourceAdmission']) {
    assert.equal(globalThis.SorceryParaTranz.api[name], undefined, name);
  }
  assert.doesNotMatch(source, /32-review-proof|crypto\.subtle|packageSha256|identitySha256|source_fingerprint|__sourceProofQuarantine/);
});

test('installed bundle maps native template edits without SOURCE proof and preserves authors', () => {
  const capture = JSON.parse(gunzipSync(fs.readFileSync(
    new URL('../../tests/fixtures/native-freeblim-unbound-owner-r28.json.gz', import.meta.url))));
  const sandbox = { console };
  sandbox.window = sandbox;
  sandbox.globalThis = sandbox;
  vm.runInNewContext(source, sandbox, { filename: 'sorcery-paratranz-review.user.js' });
  const rows = structuredClone(capture.rows);
  const root = rows.find(row => row.id === 1090582755);
  const sentence = sandbox.SorceryParaTranz.sentences.rebuildCurrent(rows, root);
  assert.ok(sentence, 'the real native owner must still be readable');
  const before = JSON.stringify(rows);
  for (const draft of [root.translation, root.translation.replace('就在这时', '就在此时')]) {
    const result = sandbox.SorceryParaTranz.writeback.reverseMapInput(sentence, rows, draft, 'template');
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
    assert.ok(result.updates.every(update => update.row.id === root.id));
  }
  assert.equal(JSON.stringify(rows), before);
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



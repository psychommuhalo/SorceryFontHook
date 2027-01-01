import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import { pathToFileURL } from 'node:url';
import { gunzipSync } from 'node:zlib';

const bundlePath = process.env.SORCERY_REVIEW_TEST_BUNDLE
  ? pathToFileURL(process.env.SORCERY_REVIEW_TEST_BUNDLE)
  : new URL('../userscript/sorcery-paratranz-review.user.js', import.meta.url);

const source = fs.readFileSync(bundlePath, 'utf8');
const metadataVersion = source.match(/^\/\/\s*@version\s+(\S+)$/m)?.[1];

test('bundled userscript has installable ParaTranz metadata and no token', () => {
  assert.match(source, /@match\s+https:\/\/paratranz\.cn\/\*/);
  for (const grant of ['GM_getValue', 'GM_setValue', 'GM_deleteValue', 'GM_xmlhttpRequest', 'unsafeWindow']) {
    assert.match(source, new RegExp('@grant\\s+' + grant));
  }
  assert.match(source, /@connect\s+paratranz\.cn/);
  assert.doesNotMatch(source, /Bearer\s+[A-Za-z0-9._~+/=-]{20,}/i);
});

test('bundle publishes ordered development modules and update entry', async () => {
  await import(bundlePath.href);
  const { bundle, ui } = globalThis.SorceryParaTranz;
  assert.equal(ui.reviewVersion(), metadataVersion);
  assert.match(source, /data-field=["']review-version["']/);
  assert.equal(bundle.VERSION, '0.5.0');
  assert.equal(bundle.VERSION, metadataVersion);
  assert.deepEqual(bundle.MODULE_FILES, [
    '15-core.js', '20-api.js', '25-routes.js', '28-topology.js', '28-topology-runtime.js', '30-sentences.js',
    '40-flow.js', '45-site.js', '46-layout.js', '47-popout.js', '48-export.js', '48-batch-import.js',
    '49-owner.js', '49-assignment-ui.js', '49-writeback.js', '50-ui-panel.js', '51-ui-writeback.js', '52-ui-settings.js',
  ]);
  assert.deepEqual(await bundle.loadModules(), bundle.MODULE_FILES);
  assert.equal(bundle.UPDATE_URL, 'https://paratranz.cn/projects');
  assert.equal(typeof bundle.mount, 'function');
  assert.equal(bundle.readToken(), '');
  assert.equal(bundle.writeToken('Bearer demo-token'), 'demo-token');
  assert.equal(bundle.readToken(), 'demo-token');
});

test('installed bundle maps native template edits and preserves authors', () => {
  const capture = JSON.parse(gunzipSync(fs.readFileSync(
    new URL('../../tests/fixtures/native-freeblim-unbound-owner-r28.json.gz', import.meta.url))));
  const page = {};
  vm.runInNewContext(source, { console, unsafeWindow: page, window: {} });
  const { ui, sentences, writeback } = page.SorceryParaTranz;
  assert.equal(ui.reviewVersion(), metadataVersion);
  assert.equal(page.__SORCERY_PARATRANZ_REVIEW_RUNTIME__?.version, metadataVersion);
  const rows = capture.rows;
  const root = rows.find(row => row.id === 1090582755);
  const sentence = sentences.rebuildCurrent(rows, root);
  assert.ok(sentence, 'the real native owner must still be readable');
  const before = JSON.stringify(rows);
  for (const draft of [root.translation, root.translation.replace('就在这时', '就在此时')]) {
    const result = writeback.reverseMapInput(sentence, rows, draft, 'template');
    assert.equal(result.ok, true, JSON.stringify(result.diagnostics));
    assert.ok(result.updates.every(update => update.row.id === root.id));
  }
  assert.equal(JSON.stringify(rows), before);
});

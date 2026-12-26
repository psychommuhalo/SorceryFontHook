import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { crc32, deflateRawSync } from 'node:zlib';
import vm from 'node:vm';

const source = process.env.SORCERY_REVIEW_TEST_BUNDLE
  ? readFileSync(process.env.SORCERY_REVIEW_TEST_BUNDLE, 'utf8')
  : ['15-core.js', '25-routes.js', '28-topology.js', '28-topology-runtime.js', '30-sentences.js']
    .map(file => readFileSync(new URL('../userscript/' + file, import.meta.url), 'utf8')).join('\n');
const base = 'https://example.test/v1/';
const urlFor = volume => base + 'topology-s' + volume + '.bin';
const keyFor = volume => '/s' + volume + '_stub/Sorcery' + volume + '.json/stitches/x/content';

function payload(volume, literal = '') {
  const path = keyFor(volume);
  const root = path + '@0:2';
  const child = path + '/1/then/~h123456@0:2';
  const leaf = path + '/1/then/~habcdef@0:1';
  const fixed = path + '/0@0:1';
  const prefix = path.slice(0, path.indexOf('.'));
  const rows = [
    [child.slice(prefix.length + 1), [leaf]],
    [root.slice(prefix.length + 1), { s: [literal ? ['$', literal] : ['?', ['T', child]]], f: [fixed] }],
  ];
  const rawShard = Buffer.from(JSON.stringify(rows));
  const rawReverse = Buffer.from(JSON.stringify({ [prefix]: [0] }));
  const shard = deflateRawSync(rawShard);
  const reverse = deflateRawSync(rawReverse);
  const directory = Buffer.from(JSON.stringify({ volume, templates: rows.length, groups: { [prefix]: [0] },
    shards: [[rows.at(-1)[0], rawShard.length, shard.length]], reverse: [rawReverse.length, reverse.length] }));
  const header = Buffer.from('SFT1\0\0\0\0');
  header.writeUInt32LE(directory.length, 4);
  const body = Buffer.concat([header, directory, shard, reverse]);
  const footer = Buffer.alloc(4);
  footer.writeUInt32LE(crc32(body));
  return { bytes: Buffer.concat([body, footer]), root, child, leaf, fixed };
}

function memoryIndexedDb(values) {
  const store = {
    get(key) { return { result: values.get(key) }; },
    put(value, key) { values.set(key, value); return { result: key }; },
  };
  return { open() {
    const request = { result: { transaction() {
      const tx = { objectStore: () => store };
      queueMicrotask(() => tx.oncomplete());
      return tx;
    } } };
    queueMicrotask(() => request.onsuccess());
    return request;
  } };
}

function install(fetch, values = new Map()) {
  const page = { AbortController, DataView, TextDecoder, URL, fetch, indexedDB: memoryIndexedDb(values) };
  vm.runInNewContext(source, page);
  const tools = page.SorceryParaTranz;
  tools.topology.configure(base);
  return tools;
}

test('file-group loading waits for its volume and excludes the others', async () => {
  const s3 = payload(3);
  const s4 = payload(4);
  const urls = [];
  const { routes, topology, sentences } = install(async (url, options) => {
    urls.push(url);
    assert.equal(options.credentials, 'omit');
    return new Response(url === urlFor(3) ? s3.bytes : s4.bytes);
  });
  assert.equal(topology.stats().templates, 9163);
  assert.equal(topology.has('s2.buildingBlocks.progress_fight.0-6.root.__body_template__'), true);
  assert.deepEqual(urls, []);
  const files = [1, 2].map(id => ({ id, path: 'Sorcery3/Sorcery3.__ptpart-00' + id + '-of-002.json' }));
  const fixed = { key: s3.fixed, original: 'Fixed ', translation: '' };
  const root = { key: s3.root, original: 'Fixed ⟦Condition:01⟧', translation: '' };
  const child = { key: s3.child, original: '⟦Branch:01⟧', translation: '' };
  const leaf = { key: s3.leaf, original: 'visible leaf', translation: '' };
  const rows = await routes.loadFileGroup({ fileStrings: () => [child, leaf] }, 1, [fixed, root], files);
  assert.deepEqual(urls, [urlFor(3)]);
  assert.equal(topology.has(s4.root), false);
  assert.equal(topology.has(s3.root), true);
  assert.equal(sentences.isTemplateRow(leaf), false);
  assert.equal(sentences.isTemplateRow(child), true);
  assert.equal(child.key.replace(sentences.TEMPLATE_SUFFIX_RE, ''), keyFor(3) + '/1/then/~h123456');
  assert.deepEqual(Array.from(topology.ownersOf(s3.leaf)), [s3.child]);
  const rebuilt = sentences.rebuildCurrent(rows, rows[3], { fastIndex: sentences.buildFastIndex(rows) });
  assert.equal(rebuilt.row.key, s3.root);
  assert.match(rebuilt.englishComplete, /visible leaf/);
  await topology.ensureForRows([{ key: s4.root }]);
  assert.deepEqual(urls, [urlFor(3), urlFor(4)]);
  assert.equal(topology.has(s4.root), true);
});

test('bad downloads never replace valid cache and refresh updates cache across reloads', async () => {
  const good = payload(3);
  const changed = payload(3, 'updated');
  const bad = Buffer.from(changed.bytes);
  bad[10] ^= 1;
  const values = new Map([[urlFor(3), bad]]);
  const replies = [new Response(bad), new Response(good.bytes), new Response(bad), new Response(changed.bytes)];
  const options = [];
  const { topology } = install(async (_, option) => { options.push(option); return replies.shift(); }, values);
  const rows = [{ key: good.root }];
  await assert.rejects(topology.ensureForRows(rows), /读取卷拓扑失败/);
  assert.equal(topology.has(good.root), false);
  assert.equal(values.get(urlFor(3)), bad);
  await topology.ensureForRows(rows);
  assert.deepEqual(Buffer.from(values.get(urlFor(3))), good.bytes);
  await topology.ensureForRows(rows, '', { refresh: true });
  assert.deepEqual(Buffer.from(values.get(urlFor(3))), good.bytes);
  await topology.ensureForRows(rows, '', { refresh: true });
  assert.deepEqual(Buffer.from(values.get(urlFor(3))), changed.bytes);
  assert.equal(topology.get(good.root).slots[0].ast[1], 'updated');
  assert.deepEqual(options.map(value => value.cache), ['default', 'default', 'reload', 'reload']);
  const reloaded = install(() => assert.fail('read the valid cache first'), values).topology;
  await reloaded.ensureForRows(rows);
  assert.equal(reloaded.get(good.root).slots[0].ast[1], 'updated');
  await assert.rejects(reloaded.ensureForRows([{ key: payload(4).root }]), /读取卷拓扑失败.*S4/);
});

test('cancellation preserves a shared volume request and retries an abandoned volume', async () => {
  const s3 = payload(3);
  const files = [];
  const { topology } = install((url, { signal }) => new Promise((resolve, reject) => {
    files.push({ url, signal, resolve });
    signal.addEventListener('abort', () => reject(signal.reason), { once: true });
  }));
  const next = () => new Promise(resolve => setImmediate(resolve));
  const first = new AbortController();
  const cancelled = topology.ensureForRows([{ key: s3.root }], '', { signal: first.signal });
  const remaining = topology.ensureForRows([{ key: s3.root }]);
  await next();
  assert.equal(files.length, 1);
  first.abort();
  await assert.rejects(cancelled, { name: 'AbortError' });
  assert.equal(files[0].signal.aborted, false);
  files[0].resolve(new Response(s3.bytes));
  await remaining;
  const s4 = payload(4);
  const second = new AbortController();
  const abandoned = topology.ensureForRows([{ key: s4.root }], '', { signal: second.signal });
  await next();
  second.abort();
  await assert.rejects(abandoned, { name: 'AbortError' });
  assert.equal(files[1].signal.aborted, true);
  const retry = topology.ensureForRows([{ key: s4.root }]);
  await next();
  files[2].resolve(new Response(s4.bytes));
  await retry;
  assert.equal(topology.has(s4.root), true);
});

import assert from 'node:assert/strict';
import test from 'node:test';
import vm from 'node:vm';
import routes from '../userscript/25-routes.js';
import fs from 'node:fs';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';
import core from '../userscript/15-core.js';

test('normalizes an exchange shard to its canonical logical route', () => {
  assert.deepEqual(routes.routeInfo('Sorcery2\\Sorcery2.csv.__ptpart-001-of-002.json'), {
    physical: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json',
    logical: 'Sorcery2/Sorcery2.csv.json',
    sharded: true,
  });
  assert.equal(routes.logicalRoute('Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json'), 'Sorcery2/Sorcery2.csv.json');
});

test('ordinary routes remain distinct and physical names are retained', () => {
  assert.equal(routes.logicalRoute('Sorcery2/Sorcery2.csv.json'), 'Sorcery2/Sorcery2.csv.json');
  assert.equal(routes.logicalRoute('Sorcery2/Sorcery2.csv'), 'Sorcery2/Sorcery2.csv');
  assert.equal(routes.logicalRoute('Sorcery2/Sorcery2.csv.__ptpart.json'), 'Sorcery2/Sorcery2.csv.__ptpart.json');
  assert.equal(routes.physicalRoute('Sorcery2\\Sorcery2.csv.__ptpart-002-of-002.json'), 'Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json');
});

test('reads all explicit transport parts in order and preserves physical row identities', async () => {
  const files = [
    { id: 12, name: 'Sorcery2/Sorcery2.csv.__ptpart-002-of-002.json' },
    { id: 11, name: 'Sorcery2/Sorcery2.csv.__ptpart-001-of-002.json' },
    { id: 13, name: 'other/Sorcery2.csv.__ptpart-001-of-002.json' },
    { id: 14, name: 'Sorcery2/Sorcery2.csv.json' },
  ];
  const fetched = [];
  const selected = [{ id: 102, key: 'duplicate', original: 'same', translation: '乙' }];
  const result = await routes.loadFileGroup({ fileStrings: async id => {
    fetched.push(id);
    return [{ id: 101, key: 'duplicate', original: 'same', translation: '甲' }];
  } }, 12, selected, files);
  assert.deepEqual(fetched, [11]);
  assert.deepEqual(result.map(row => [row.id, row.__fileId, row.__rowIndex, row.translation]),
    [[101, 11, 0, '甲'], [102, 12, 0, '乙']]);
  assert.equal(result[0].__file, files[1].name);
  assert.equal(result[1].__file, files[0].name);
  assert.equal(selected[0].__fileId, undefined, 'does not mutate the API input');
});

test('duplicate part numbers remain ambiguous and a failed sibling read is not silently ignored', async () => {
  const a = { id: 1, name: 'x.csv.__ptpart-001-of-002.json' };
  assert.throws(() => routes.siblingFiles([a, { ...a, id: 2 }], 1), /分片编号冲突/);
  const b = { id: 2, name: 'x.csv.__ptpart-002-of-002.json' };
  await assert.rejects(routes.loadFileGroup({ fileStrings: async () => { throw new Error('network'); } },
    1, [], [a, b]), /network/);
});

test('ordinary files do not fetch similarly named files and aborted reads are discarded', async () => {
  const api = { fileStrings: async () => { throw new Error('unexpected fetch'); } };
  const result = await routes.loadFileGroup(api, 9, [{ id: 90 }], [{ id: 9, name: 'x.csv.json' }]);
  assert.equal(result[0].id, 90);
  await assert.rejects(routes.loadFileGroup(api, 9, [], [{ id: 9, name: 'x.csv.json' }],
    { signal: { aborted: true } }), error => error.name === 'AbortError');
});

test('non-CSV shard siblings compare routes case-insensitively and retain transport identity', async () => {
  const input = JSON.parse(fs.readFileSync(new URL('../../../tests/fixtures/paratranz-r170-merged-dream.json', import.meta.url), 'utf8'));
  const files = [
    { id: 17, name: 'Sorcery2/Story.__ptpart-001-of-002.json' },
    { id: 18, name: 'sorcery2/story.__PTPART-002-OF-002.JSON' },
    { id: 19, name: 'Other/Story.__ptpart-002-of-002.json' },
  ];
  const rows = await routes.loadFileGroup({ async fileStrings(id) {
    assert.equal(id, 18);
    return [input[3]];
  } }, 17, input.slice(0, 3), files);
  assert.deepEqual(rows.map(row => [row.__fileId, row.__rowIndex]), [[17, 0], [17, 1], [17, 2], [18, 0]]);
  assert.equal(rows[3].__file, files[1].name);
  assert.equal(core.routeKey(rows[3].logicalRoute), core.routeKey(rows[0].logicalRoute));
  assert.notEqual(core.rowIdentityKey(rows[0]), core.rowIdentityKey({ ...rows[0], __file: rows[3].__file, __fileId: 18 }));
});

test('ordinary API responses preserve a row path or file id when the file list is unavailable', async () => {
  const rows = await routes.loadFileGroup({}, 17, [{ id: 1, file: { id: 17, path: 'Sorcery1/Story.json' } }, { id: 2 }], []);
  assert.deepEqual(rows.map(row => [row.__file, row.logicalRoute, row.__fileId, row.__rowIndex]), [
    ['Sorcery1/Story.json', 'Sorcery1/Story.json', 17, 0], ['', '', 17, 1],
  ]);
  assert.equal(core.rowIdentity(rows[1]).route, '');
  assert.equal(core.rowIdentity(rows[1]).physical, '17');
});

test('large file-group preparation yields to input and can be cancelled between slices', async () => {
  const source = Array.from({ length: 900 }, (_, index) => ({ id: index + 1, key: `line.${index}`, original: 'Source' }));
  const queue = [];
  const signal = { aborted: false };
  let settled = false;
  const pending = routes.loadFileGroup({}, 9, source, [{ id: 9, path: 'x.csv.json' }], {
    signal, schedule(callback) { queue.push(callback); },
  }).finally(() => { settled = true; });
  assert.equal(queue.length, 1, 'return to the event loop before annotating a large API response');
  queue.shift()();
  await Promise.resolve();
  assert.equal(settled, false);
  assert.equal(queue.length, 1, 'prepare only a bounded slice per callback');
  signal.aborted = true;
  queue.shift()();
  await assert.rejects(pending, error => error.name === 'AbortError');
  assert.ok(source.every(row => row.__rowIndex === undefined), 'cancelled preparation never annotates API input');
});

test('default file-group scheduling yields through MessageChannel even with throttled timers', async () => {
  const source = fs.readFileSync(new URL('../userscript/25-routes.js', import.meta.url), 'utf8');
  let elapsed = 0;
  let messages = 0;
  let timers = 0;
  const sandbox = {
    module: { exports: {} }, SorceryParaTranz: { core },
    MessageChannel: class extends MessageChannel {
      constructor() {
        super();
        const post = this.port2.postMessage.bind(this.port2);
        this.port2.postMessage = value => { messages++; post(value); };
      }
    },
    performance: { now: () => elapsed += 13 },
    setTimeout(callback) { timers++; return setTimeout(callback, 1000); },
  };
  vm.runInNewContext(source, sandbox);
  const rows = Array.from({ length: 25_000 }, (_, id) => ({ id, key: `row.${id}` }));
  const loaded = await sandbox.module.exports.loadFileGroup({}, 1, rows, [{ id: 1, name: 'test.json' }]);
  assert.equal(loaded.length, rows.length);
  assert.equal(loaded.at(-1).__rowIndex, rows.length - 1);
  assert.equal(timers, 0);
  assert.ok(messages > 0);
});

test('sibling transport starts before the selected response settles', async () => {
  const files = [1, 2].map(id => ({ id, name: `story.__ptpart-00${id}-of-002.json` }));
  let releaseSelected;
  const selected = new Promise(resolve => { releaseSelected = resolve; });
  const started = [];
  const pending = routes.loadFileGroup({ fileStrings: async id => {
    started.push(id);
    return [{ id: 20 }];
  } }, 1, selected, files, { siblings: routes.siblingFiles(files, 1) });
  assert.deepEqual(started, [2]);
  releaseSelected([{ id: 10 }]);
  assert.deepEqual((await pending).map(row => [row.id, row.__fileId]), [[10, 1], [20, 2]]);
});

test('a merged upload retaining the destination part name reconstructs its complete sentence and graph', async () => {
  const fixture = JSON.parse(fs.readFileSync(new URL('../../../tests/fixtures/paratranz-r170-review.json', import.meta.url), 'utf8'))[0];
  const input = fixture.rows.map((row,index)=>({...row,id:100+index}));
  const api = {fileStrings:async()=>{throw new Error('the merged file already contains every row');}};
  for (const name of ['Sorcery2/Sorcery2.csv.json','Sorcery2/Sorcery2.csv.__ptpart-001-of-003.json',
    '模板句/Sorcery2/Sorcery2.csv.__ptpart-001-of-003.json']) {
    const rows=await routes.loadFileGroup(api,12,input,[{id:12,name}]);
    const root=rows.find(row=>row.key===fixture.rootKey);
    const sentence=sentences.rebuildCurrent(rows,root);
    assert.ok(sentence.chineseComplete.includes('隐隐作痛'),name);
    assert.ok(sentence.chineseComplete.includes('正啃噬'),name);
    assert.equal(flow.serialize(flow.buildModel(sentence).chinese),sentence.chineseComplete);
    assert.equal(rows.find(row=>row.original==='aching').__fileId,12);
  }
});

test('a partial platform merge joins the surviving numbered parts without rewriting API identities', async () => {
  const input=JSON.parse(fs.readFileSync(new URL('../../../tests/fixtures/paratranz-r170-merged-dream.json',import.meta.url),'utf8'));
  const files=[1,3].map(part=>({id:10+part,name:`Sorcery2/Sorcery2.csv.__ptpart-00${part}-of-003.json`}));
  const fetches=[];
  const rows=await routes.loadFileGroup({fileStrings:async id=>{
    fetches.push(id); return [{...input[3],id:504}];
  }},11,input.slice(0,3).map((row,index)=>({...row,id:501+index})),files);
  assert.deepEqual(fetches,[13]);
  assert.deepEqual(rows.map(row=>[row.id,row.__fileId]),[[501,11],[502,11],[503,11],[504,13]]);
  const sentence=sentences.rebuildCurrent(rows,rows[1]);
  assert.ok(sentence.chineseComplete.includes('一匹身披闪亮盔甲的狼'));
  assert.ok(sentence.chineseComplete.includes('送来一记飞吻'));
});

test('a genuinely absent leaf keeps its source fallback instead of borrowing a similarly named file', async () => {
  const fixture=JSON.parse(fs.readFileSync(new URL('../../../tests/fixtures/paratranz-r170-review.json',import.meta.url),'utf8'))[0];
  const rows=await routes.loadFileGroup({fileStrings:async()=>{throw new Error('unrelated file must not be read');}},12,
    fixture.rows.filter(row=>row.original!=='aching').map((row,index)=>({...row,id:index+1})),[
      {id:12,name:'Sorcery2/Sorcery2.csv.__ptpart-001-of-003.json'},
      {id:99,name:'other/Sorcery2.csv.__ptpart-002-of-003.json'},
    ]);
  const sentence=sentences.rebuildCurrent(rows,rows.find(row=>row.key===fixture.rootKey));
  assert.ok(!sentence.chineseComplete.includes('隐隐作痛'));
  assert.ok(sentence.chineseComplete.includes('aching'));
  assert.ok(sentence.chineseComplete.includes('正啃噬'));
});

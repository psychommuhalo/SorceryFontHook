import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';

const source = fs.readFileSync(new URL('../userscript/47-popout.js', import.meta.url), 'utf8');

const origin = 'https://paratranz.cn';
const kind = 'sorcery-paratranz-review';
function load(overrides = {}) {
  const window = Object.assign(new EventTarget(), { URL, crypto, BroadcastChannel,
    location: { origin, href: origin + '/projects/14173/strings?file=9&token=secret' }, ...overrides });
  vm.runInNewContext(source, { window, URL, crypto, BroadcastChannel });
  return window.SorceryParaTranz.popout;
}

test('mount, reuse and close an isolated shell with sanitized session messages', t => {
  const messages = [];
  const writes = [];
  const root = { id: kind };
  const document = {
    open() { this.opened = true; }, close() { this.closed = true; },
    write: value => writes.push(value), getElementById: id => writes.length && id === kind ? root : null,
  };
  const child = { document, focus() {}, postMessage: (packet, target) => messages.push([packet, target]) };
  const api = load({ open(url, name) {
    assert.deepEqual([url, name], ['', kind + '-popout']);
    return child;
  } });
  let mounts = 0;
  const manager = api.createPopout({ autoMonitor: false, onShellReady(doc, element, popup) {
    assert.ok(manager.channel);
    assert.equal(doc, document);
    assert.equal(element, root);
    assert.equal(popup, child);
    mounts++;
  } });
  t.after(() => manager.close());
  const { channelId, sessionId } = manager;
  assert.match(channelId, /^sorcery-review-/);
  assert.match(sessionId, /^session-/);
  assert.equal(manager.handleMessage({ data: { kind, type: 'hello', protocol: 1 }, origin, source: child }), false);
  const review = { english: 'A complete sentence', chinese: '完整句', row: { id: 7, key: 'row-7' }, settings: { theme: 'dark' } };
  manager.open({ ...review, accessToken: 'must-not-leak' });
  const html = writes.join('');
  assert.ok(document.opened && document.closed);
  assert.match(html, /id=["']sorcery-paratranz-review["']/);
  assert.match(html, /id=["']sorcery-paratranz-review-shell-style["']/);
  assert.doesNotMatch(html, /secret|must-not-leak|A complete sentence/);
  const [[init, target]] = messages;
  assert.equal(target, origin);
  assert.partialDeepStrictEqual(init, { type: 'init', channelId, sessionId });
  assert.deepEqual(structuredClone(init.payload.review), review);
  manager.open();
  assert.equal(writes.join(''), html);
  assert.equal(mounts, 2);
  const seen = [];
  manager.onState(state => seen.push(state));
  manager.mountReviewContent(review);
  assert.deepEqual(structuredClone(manager.reviewContent), review);
  const data = { kind, type: 'state', channelId, sessionId, payload: { chinese: '收到' } };
  manager.handleMessage({ data, origin: 'https://evil.test', source: child });
  manager.handleMessage({ data: { ...data, channelId: 'other' }, origin, source: child });
  assert.deepEqual(seen, []);
  manager.handleMessage({ data, origin, source: child });
  assert.deepEqual(structuredClone(seen), [data.payload]);
  manager.close();
  assert.partialDeepStrictEqual(manager, { closed: true, channel: null, popup: null });
});

test('inherited about:blank uses the opener origin and receives handshake identifiers', t => {
  const sent = [];
  const origin = 'https://review.example';
  const opener = { location: { origin }, postMessage: (packet, target) => sent.push([packet.type, target]) };
  const api = load({ location: { origin: 'null', href: 'about:blank' }, opener });
  const child = api.createPopout({ role: 'child', autoMonitor: false, autoConnect: false });
  t.after(() => child.close({ notify: false }));
  child.attach();
  assert.deepEqual(sent[0], ['hello', origin]);
  child.handleMessage({ origin, source: opener, data: { kind, type: 'handshake', protocol: 1,
    channelId: 'parent-channel', sessionId: 'parent-session' } });
  assert.deepEqual([child.channelId, child.sessionId], ['parent-channel', 'parent-session']);
  opener.closed = true;
  let disconnected = 0;
  child.onDisconnect(() => disconnected++);
  assert.equal(child.checkConnection(), false);
  assert.equal(disconnected, 1);
});

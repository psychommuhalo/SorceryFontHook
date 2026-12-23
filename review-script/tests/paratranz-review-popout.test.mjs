import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import test from 'node:test';

const source = fs.readFileSync(new URL('../userscript/47-popout.js', import.meta.url), 'utf8');

class FakeBroadcastChannel {
  static channels = new Map();
  constructor(name) {
    this.name = name;
    this.listeners = new Set();
    (FakeBroadcastChannel.channels.get(name) || FakeBroadcastChannel.channels.set(name, new Set()).get(name)).add(this);
  }
  addEventListener(type, listener) { if (type === 'message') this.listeners.add(listener); }
  removeEventListener(type, listener) { if (type === 'message') this.listeners.delete(listener); }
  postMessage(data) {
    for (const peer of FakeBroadcastChannel.channels.get(this.name) || []) {
      if (peer === this) continue;
      for (const listener of peer.listeners) listener({ data });
      peer.onmessage?.({ data });
    }
  }
  close() { FakeBroadcastChannel.channels.get(this.name)?.delete(this); this.closed = true; }
}

function load(overrides = {}) {
  const listeners = new Map();
  const context = {
    console,
    URL,
    crypto: { randomUUID: () => 'uuid-1' },
    location: { href: 'https://paratranz.cn/projects/14173/strings?file=9&token=secret', origin: 'https://paratranz.cn' },
    addEventListener(type, listener) { (listeners.get(type) || listeners.set(type, new Set()).get(type)).add(listener); },
    removeEventListener(type, listener) { listeners.get(type)?.delete(listener); },
    setInterval,
    clearInterval,
    BroadcastChannel: FakeBroadcastChannel,
    ...overrides,
  };
  context.window = context;
  context.globalThis = context;
  vm.runInNewContext(source, context, { filename: '47-popout.js' });
  return { api: context.SorceryParaTranz.popout, context, listeners };
}

class ShellDocument {
  constructor() {
    this.writes = [];
    this.opened = false;
    this.closed = false;
  }
  open() { this.opened = true; }
  write(value) { this.writes.push(String(value)); }
  close() { this.closed = true; }
}

test('an inherited about:blank shell uses its opener origin for the private session', () => {
  const sent=[];
  const opener={location:{origin:'https://review.example'},postMessage:(packet,origin)=>sent.push(origin)};
  const {api}=load({location:{origin:'null',href:'about:blank'},opener});
  const child=api.createPopout({role:'child',autoMonitor:false,autoConnect:false,channelId:'local-channel',sessionId:'local-session'});
  child.attach();
  assert.ok(sent.length>0);
  assert.ok(sent.every(origin=>origin==='https://review.example'));
  child.close({notify:false});
});

test('creates random channel/session ids and opens a blank same-origin shell without token query', () => {
  const opened = [];
  const document = new ShellDocument();
  const child = { document, postMessage(message, origin) { opened.push({ message, origin }); }, focus() {} };
  const { api } = load({ open: (url, name, features) => { opened.push({ url, name, features }); return child; } });
  const manager = api.createPopout({ autoMonitor: false });
  assert.match(manager.channelId, /^sorcery-review-/);
  assert.match(manager.sessionId, /^session-/);
  manager.open();
  assert.equal(opened[0].url, '');
  assert.equal(opened[0].name, 'sorcery-paratranz-review-popout');
  assert.equal(document.opened, true);
  assert.equal(document.closed, true);
  assert.match(document.writes.join(''), /id=["']sorcery-paratranz-review["']/);
  assert.match(document.writes.join(''), /id=["']sorcery-paratranz-review-shell-style["']/);
  assert.equal(document.writes.join('').includes('secret'), false);
  assert.equal(opened[1].origin, 'https://paratranz.cn');
  assert.equal(opened[1].message.type, 'init');
  assert.equal(opened[1].message.channelId, manager.channelId);
  assert.equal(opened[1].message.sessionId, manager.sessionId);
});

test('publishes existing review state and receives child state via postMessage/BroadcastChannel', () => {
  const childListeners = new Map();
  const child = {
    addEventListener(type, listener) { childListeners.set(type, listener); },
    removeEventListener() {},
    postMessage() {},
    focus() {},
  };
  const opened = [];
  const { api } = load({ open: url => { opened.push(url); return child; } });
  const manager = api.createPopout({ autoMonitor: false });
  const seen = [];
  manager.onState(value => seen.push(value));
  manager.open();
  const review = { english: 'Hello', chinese: '你好', rows: [{ key: 'x' }] };
  manager.mountReviewContent(review);
  assert.deepEqual(JSON.parse(JSON.stringify(manager.reviewContent)), review);
  const message = { data: { kind: 'sorcery-paratranz-review', type: 'state', channelId: manager.channelId, sessionId: manager.sessionId, payload: { chinese: '收到' } }, origin: 'https://paratranz.cn', source: child };
  manager.handleMessage(message);
  assert.deepEqual(JSON.parse(JSON.stringify(seen)), [{ chinese: '收到' }]);
});

test('sends the complete sanitized snapshot over the parent-child channel, never through shell HTML', () => {
  const messages = [];
  const child = {
    document: new ShellDocument(),
    postMessage(message, origin) { messages.push({ message, origin }); },
    focus() {},
  };
  const { api } = load({ open: () => child });
  const manager = api.createPopout({ autoMonitor: false });
  const snapshot = {
    english: 'A complete sentence',
    chinese: '完整句',
    row: { id: 7, key: 'row-7' },
    settings: { theme: 'dark' },
    accessToken: 'must-not-leak',
  };
  manager.open(snapshot);
  const init = messages.find(({ message }) => message.type === 'init');
  assert.deepEqual(JSON.parse(JSON.stringify(init.message.payload.review)), {
    english: 'A complete sentence',
    chinese: '完整句',
    row: { id: 7, key: 'row-7' },
    settings: { theme: 'dark' },
  });
  assert.equal(init.origin, 'https://paratranz.cn');
  assert.equal(child.document.writes.join('').includes('A complete sentence'), false);
  assert.equal(child.document.writes.join('').includes('must-not-leak'), false);
});

test('offers the isolated shell document/root to the UI mount hook', () => {
  const child = { document: new ShellDocument(), postMessage() {}, focus() {} };
  // ShellDocument models document.write; provide the minimal lookup needed by
  // the callback contract without exposing any parent/ParaTranz nodes.
  child.document.getElementById = id => id === 'sorcery-paratranz-review' ? { id } : null;
  const { api } = load({ open: () => child });
  let received;
  api.createPopout({ autoMonitor: false, onShellReady: (...args) => { received = args; } }).open();
  assert.equal(received[0], child.document);
  assert.deepEqual(received[1], { id: 'sorcery-paratranz-review' });
  assert.equal(received[2], child);
});

test('attaches parent listener before invoking the shell mount hook', () => {
  const order = [];
  const child = { document: new ShellDocument(), postMessage() {}, focus() {} };
  const { api } = load({ open: () => child });
  const manager = api.createPopout({ autoMonitor: false, onShellReady: () => order.push(manager.channel != null ? 'mounted-after-attach' : 'mounted-before-attach') });
  manager.open();
  assert.deepEqual(order, ['mounted-after-attach']);
});

test('reopening an existing popout preserves the mounted shell document', () => {
  const document = new ShellDocument();
  let shellPresent = false;
  document.getElementById = id => {
    if (id === 'sorcery-paratranz-review' && shellPresent) return { id };
    return null;
  };
  const child = { document, postMessage() {}, focus() {} };
  let mounts = 0;
  const { api } = load({ open: () => child });
  const manager = api.createPopout({ autoMonitor: false, onShellReady: () => { mounts += 1; shellPresent = true; } });
  manager.open();
  const writesAfterFirstOpen = document.writes.length;
  manager.open();
  assert.equal(document.writes.length, writesAfterFirstOpen);
  assert.equal(mounts, 2, 'existing shell remains eligible for the mount hook');
});

test('rejects cross-origin or wrong-channel messages and cleans channel/listeners on close', () => {
  const child = { postMessage() {}, close() { this.closed = true; }, focus() {} };
  const { api } = load({ open: () => child });
  const manager = api.createPopout({ autoMonitor: false });
  const seen = [];
  manager.onState(value => seen.push(value));
  manager.open();
  manager.handleMessage({ data: { kind: 'sorcery-paratranz-review', type: 'state', channelId: manager.channelId, sessionId: manager.sessionId, payload: { bad: true } }, origin: 'https://evil.test', source: child });
  manager.handleMessage({ data: { kind: 'sorcery-paratranz-review', type: 'state', channelId: 'other', sessionId: manager.sessionId, payload: { bad: true } }, origin: 'https://paratranz.cn', source: child });
  assert.deepEqual(seen, []);
  manager.close();
  assert.equal(manager.closed, true);
  assert.equal(manager.channel, null);
  assert.equal(manager.popup, null);
});

test('reports opener disconnect without requiring a real window object', () => {
  const { api } = load();
  const manager = api.createPopout({ role: 'child', autoMonitor: false, window: { opener: null, closed: false } });
  let disconnected = 0;
  manager.onDisconnect(() => { disconnected += 1; });
  assert.equal(manager.checkConnection(), false);
  assert.equal(disconnected, 1);
  manager.close({ closeWindow: false });
});

test('child performs hello handshake before accepting parent state', () => {
  const parentMessages = [];
  const opener = {
    closed: false,
    postMessage(message) {
      parentMessages.push(message);
      if (message.type === 'hello') {
        child.handleMessage({
          data: { kind: 'sorcery-paratranz-review', type: 'handshake', protocol: 1, channelId: 'parent-channel', sessionId: 'parent-session' },
          origin: 'https://paratranz.cn', source: opener,
        });
      }
    },
  };
  const { api } = load();
  const child = api.createPopout({ role: 'child', window: { opener, location: { href: 'https://paratranz.cn/projects/14173/strings?sorceryReview=popout', origin: 'https://paratranz.cn' }, addEventListener() {}, removeEventListener() {} }, autoMonitor: false, autoConnect: false });
  child.attach(opener);
  assert.equal(parentMessages[0].type, 'hello');
  assert.equal(child.channelId, 'parent-channel');
  assert.equal(child.sessionId, 'parent-session');
});

test('parent rejects same-origin hello when no owned popup exists', () => {
  const { api } = load({ addEventListener() {}, removeEventListener() {} });
  const manager = api.createPopout({ autoMonitor: false });
  const accepted = manager.handleMessage({
    data: { kind: 'sorcery-paratranz-review', type: 'hello', protocol: 1 },
    origin: 'https://paratranz.cn',
    source: { postMessage() {} },
  });
  assert.equal(accepted, false);
  assert.equal(manager.channelId.startsWith('sorcery-review-'), true);
});

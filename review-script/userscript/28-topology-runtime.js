// sorcery-paratranz-review:module=28-topology-runtime
(function installTopology(root) {
  'use strict';

  const commonJS = typeof module === 'object' && module.exports;
  const data = typeof SorceryReviewTopologyData === 'undefined'
    ? commonJS && require('./28-topology.js')
    : SorceryReviewTopologyData;

  /*!
   * Raw DEFLATE (RFC 1951), adapted from fflate 0.8.2's synchronous inflate.
   * https://github.com/101arrowz/fflate/blob/v0.8.2/src/index.ts
   * Copyright (c) 2020 Arjun Barrett
   * SPDX-License-Identifier: MIT
   *
   * Permission is hereby granted, free of charge, to any person obtaining a copy
   * of this software and associated documentation files (the "Software"), to deal
   * in the Software without restriction, including without limitation the rights
   * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
   * copies of the Software, and to permit persons to whom the Software is
   * furnished to do so, subject to the following conditions:
   *
   * The above copyright notice and this permission notice shall be included in all
   * copies or substantial portions of the Software.
   *
   * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
   * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
   * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
   * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
   * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
   * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
   * SOFTWARE.
   */

  const lengthBits = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0];
  const distanceBits = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13];
  const codeLengthOrder = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15];

  function bases(extraBits, next) {
    return extraBits.map(bits => {
      const base = next;
      next += 1 << bits;
      return base;
    });
  }

  const lengthBase = bases(lengthBits, 3);
  lengthBase[28] = 258;
  const distanceBase = bases(distanceBits, 1);

  let reversedBits;
  let fixedCodes;

  function reverseCodeTable() {
    const table = new Uint16Array(32768);
    for (let i = 1; i < table.length; i++) table[i] = (table[i >>> 1] >>> 1) | ((i & 1) << 14);
    return table;
  }

  function huffmanMap(lengths) {
    const reversed = reversedBits ??= reverseCodeTable();
    const maxLength = Math.max(...lengths);
    const counts = new Uint16Array(maxLength + 1);
    for (const length of lengths) if (length) counts[length]++;
    const nextCode = new Uint16Array(maxLength + 1);
    for (let length = 1; length <= maxLength; length++) {
      nextCode[length] = (nextCode[length - 1] + counts[length - 1]) << 1;
    }
    const codes = new Uint16Array(1 << maxLength);
    for (let symbol = 0; symbol < lengths.length; symbol++) {
      const length = lengths[symbol];
      if (!length) continue;
      const shift = maxLength - length;
      const start = nextCode[length]++ << shift;
      const end = start + (1 << shift);
      if (end > codes.length) throw new Error('Invalid DEFLATE Huffman tree');
      for (let code = start; code < end; code++) {
        codes[reversed[code] >>> (15 - maxLength)] = (symbol << 4) | length;
      }
    }
    return codes;
  }

  function fixedBlockCodes() {
    return [
      huffmanMap(new Uint8Array(288).fill(8).fill(9, 144, 256).fill(7, 256, 280)),
      huffmanMap(new Uint8Array(32).fill(5)),
    ];
  }

  function inflateRaw(input, size) {
    const output = new Uint8Array(size);
    let bit = 0;
    let length = 0;

    function peekBits() {
      const offset = bit >>> 3;
      return (input[offset] | (input[offset + 1] << 8) | (input[offset + 2] << 16)) >>> (bit & 7);
    }

    function advance(bits) {
      bit += bits;
      if (bit > input.length * 8) throw new Error('Truncated DEFLATE stream');
    }

    function readBits(bits) {
      const value = peekBits() & ((1 << bits) - 1);
      advance(bits);
      return value;
    }

    function readSymbol(codes) {
      const code = codes[peekBits() & (codes.length - 1)];
      if (!code) throw new Error('Invalid DEFLATE symbol');
      advance(code & 15);
      return code >>> 4;
    }

    function dynamicCodes() {
      const literalCount = readBits(5) + 257;
      const distanceCount = readBits(5) + 1;
      const codeLengthCount = readBits(4) + 4;
      const codeLengths = new Uint8Array(19);
      for (let i = 0; i < codeLengthCount; i++) codeLengths[codeLengthOrder[i]] = readBits(3);
      const codeLengthCodes = huffmanMap(codeLengths);
      const lengths = new Uint8Array(literalCount + distanceCount);
      for (let i = 0; i < lengths.length;) {
        const symbol = readSymbol(codeLengthCodes);
        if (symbol < 16) {
          lengths[i++] = symbol;
          continue;
        }
        const repeat = symbol === 18 ? readBits(7) + 11 : readBits(symbol === 16 ? 2 : 3) + 3;
        if (i + repeat > lengths.length || (symbol === 16 && i === 0)) {
          throw new Error('Invalid DEFLATE code lengths');
        }
        if (symbol === 16) lengths.fill(lengths[i - 1], i, i + repeat);
        i += repeat;
      }
      return [huffmanMap(lengths.subarray(0, literalCount)), huffmanMap(lengths.subarray(literalCount))];
    }

    let final;
    do {
      final = readBits(1);
      const type = readBits(2);
      if (type === 0) {
        bit = Math.ceil(bit / 8) * 8;
        const count = readBits(16);
        const complement = readBits(16);
        if ((count ^ complement) !== 65535) throw new Error('Invalid DEFLATE stored block');
        if (length + count > size) throw new Error('Invalid topology payload length');
        const offset = bit >>> 3;
        advance(count * 8);
        output.set(input.subarray(offset, offset + count), length);
        length += count;
        continue;
      }
      if (type === 3) throw new Error('Invalid DEFLATE block type');
      const [literals, distances] = type === 1 ? (fixedCodes ??= fixedBlockCodes()) : dynamicCodes();
      for (;;) {
        const symbol = readSymbol(literals);
        if (symbol === 256) break;
        if (length === size) throw new Error('Invalid topology payload length');
        if (symbol < 256) {
          output[length++] = symbol;
          continue;
        }
        const index = symbol - 257;
        if (index >= lengthBase.length) throw new Error('Invalid DEFLATE length');
        const count = lengthBase[index] + readBits(lengthBits[index]);
        const code = readSymbol(distances);
        if (code >= distanceBase.length) throw new Error('Invalid DEFLATE distance');
        const distance = distanceBase[code] + readBits(distanceBits[code]);
        if (distance > length) throw new Error('Invalid DEFLATE distance');
        const end = length + count;
        if (end > size) throw new Error('Invalid topology payload length');
        for (; length < end; length++) output[length] = output[length - distance];
      }
    } while (!final);

    if (length !== size || Math.ceil(bit / 8) !== input.length) {
      throw new Error('Invalid topology payload length');
    }
    return output;
  }

  const base64Digits = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';

  function decodeBase64(value) {
    if (value.length % 4 || !/^[A-Za-z0-9+/]*={0,2}$/.test(value)) {
      throw new Error('Invalid topology base64');
    }
    if (typeof Uint8Array.fromBase64 === 'function') return Uint8Array.fromBase64(value);
    if (typeof atob === 'function') {
      const text = atob(value);
      const bytes = new Uint8Array(text.length);
      for (let i = 0; i < text.length; i++) bytes[i] = text.charCodeAt(i);
      return bytes;
    }
    const paddingStart = value.indexOf('=');
    const end = paddingStart < 0 ? value.length : paddingStart;
    const bytes = new Uint8Array(Math.floor(end * 3 / 4));
    for (let i = 0, j = 0; i < end; i += 4) {
      const a = base64Digits.indexOf(value[i]);
      const b = base64Digits.indexOf(value[i + 1]);
      const c = base64Digits.indexOf(value[i + 2]);
      const d = base64Digits.indexOf(value[i + 3]);
      bytes[j++] = (a << 2) | (b >>> 4);
      if (c >= 0) bytes[j++] = (b << 4) | (c >>> 2);
      if (d >= 0) bytes[j++] = (c << 6) | d;
    }
    return bytes;
  }

  const utf8 = typeof TextDecoder === 'function' ? new TextDecoder('utf-8', { fatal: true }) : null;

  function decodeJson(bytes) {
    const text = utf8 ? utf8.decode(bytes) : decodeURIComponent(
      Array.from(bytes, byte => '%' + byte.toString(16).padStart(2, '0')).join('')
    );
    return JSON.parse(text);
  }

  function decodePayload(size, payload) {
    return decodeJson(inflateRaw(typeof payload === 'string' ? decodeBase64(payload) : payload, size));
  }

  const templateSuffix = /(?:\.\d+-\d+\.root[^.]*\.__body_template__|\.__template__)$/;
  const packedChars = data.shards.reduce((total, shard) => total + shard[2].length, data.reverse[1].length);
  const nativeKey = /^\/s([34])(?:_stub)?\/.+@\d+:\d+$/;
  const volumeRoute = /^Sorcery([1-4])\//i;
  const remote = new Map();
  const pending = new Map();
  let baseUrl = '';
  let cacheDb;

  function makeIndex(packed) {
    const prefixes = [];
    for (const [prefix, ids] of Object.entries(packed.groups)) for (const id of ids) prefixes[id] = prefix;
    return { packed, prefixes, shards: [], keyInfo: new Map(), expandedEntries: new Map(), reverse: null };
  }

  const embedded = makeIndex(data);

  function volumeOf(key) {
    return Number(nativeKey.exec(key)?.[1] || 0);
  }

  function indexFor(key) {
    if (typeof key !== 'string') return null;
    const volume = key[0] === '/' && volumeOf(key);
    return volume ? remote.get(volume) : embedded;
  }

  function loadShard(index, id) {
    if (!index.shards[id]) {
      const [, size, payload] = index.packed.shards[id];
      index.shards[id] = { entries: new Map(decodePayload(size, payload)) };
    }
    return index.shards[id];
  }

  function keyLocation(index, key) {
    if (!index) return null;
    const dot = key.indexOf('.');
    if (dot < 0) return null;
    const prefix = key.slice(0, dot);
    const { groups, shards } = index.packed;
    if (!Object.hasOwn(groups, prefix)) return null;
    const suffix = key.slice(dot + 1);
    for (const id of groups[prefix]) {
      if (suffix <= shards[id][0]) return { id, suffix };
    }
    return null;
  }

  function memberPrefix(key) {
    const first = key.indexOf('.');
    if (first < 0) return key;
    const second = key.indexOf('.', first + 1);
    return key.slice(0, second < 0 ? first : second);
  }

  function keyExpander(key) {
    const stem = key.replace(templateSuffix, '');
    const [game, section, ...path] = stem.split('.');
    let leafStem = stem;
    if (/^s[1-4]$/.test(game)) {
      if (section === 'buildingBlocks') leafStem = 'BB.' + path.join('.');
      if (section === 'stitches') leafStem = path.filter(part => part !== 'stitches' && part !== 'content').join('.');
    }
    return encoded => {
      if (encoded.startsWith('~')) return stem + '.' + encoded.slice(1);
      if (encoded.startsWith('^')) return leafStem + '.' + encoded.slice(1);
      return encoded;
    };
  }

  function visitMembers(node, expand, leaf, child) {
    if (typeof node === 'string') leaf(expand(node));
    else if (node) {
      const [tag] = node;
      if (tag === 'T') child(expand(node[1]));
      else if (tag !== '$' && tag !== 'G' && tag !== 'B' && tag !== 'F') {
        for (let i = 1; i < node.length; i++) visitMembers(node[i], expand, leaf, child);
      }
    }
  }

  function readEntry(key, entry) {
    const expand = keyExpander(key);
    if (Array.isArray(entry)) return { slots: entry, expand, fixed: [] };
    return { slots: entry.s, expand, fixed: entry.f.map(expand) };
  }

  function entryInfo(key) {
    const index = indexFor(key);
    const cached = index?.keyInfo.get(key);
    if (cached) return cached;
    const location = keyLocation(index, key);
    if (!location) return null;
    const shard = loadShard(index, location.id);
    const entry = shard.entries.get(location.suffix);
    if (!entry) return null;

    const { slots, expand, fixed } = readEntry(key, entry);
    const leaves = [];
    const children = [];
    const members = [];
    for (const slot of slots) {
      visitMembers(slot, expand, leaf => { leaves.push(leaf); members.push(leaf); },
        child => { children.push(child); members.push(child); });
    }
    members.push(...fixed);
    const info = { keys: { slotCount: slots.length, leaves, children, fixed }, members };
    index.keyInfo.set(key, info);
    return info;
  }

  function keysOf(key) {
    return entryInfo(key)?.keys ?? null;
  }

  function expandSlot(node, expand, leaves, children) {
    if (typeof node === 'string') {
      const leaf = expand(node);
      leaves.push(leaf);
      return leaf;
    }
    if (!node) return null;
    const [tag] = node;
    if (tag === 'T') {
      const child = expand(node[1]);
      children.push(child);
      return ['T', child];
    }
    if (tag === '$' || tag === 'G' || tag === 'B' || tag === 'F') return node;
    return [tag, ...node.slice(1).map(branch => expandSlot(branch, expand, leaves, children))];
  }

  function get(key) {
    const index = indexFor(key);
    const cached = index?.expandedEntries.get(key);
    if (cached) return cached;
    const location = keyLocation(index, key);
    if (!location) return null;
    const shard = loadShard(index, location.id);
    const entry = shard.entries.get(location.suffix);
    if (!entry) return null;

    const { slots, expand, fixed } = readEntry(key, entry);
    const leaves = [];
    const children = [];
    const expanded = slots.map(slot => {
      const slotLeaves = [];
      const slotChildren = [];
      const ast = expandSlot(slot, expand, slotLeaves, slotChildren);
      leaves.push(...slotLeaves);
      children.push(...slotChildren);
      return { ast, leaves: slotLeaves, children: slotChildren };
    });
    const result = { key, slots: expanded, fixed, leaves, children };
    index.expandedEntries.set(key, result);
    return result;
  }

  function membersOf(key) {
    return entryInfo(key)?.members ?? null;
  }

  function shardOwners(index, id) {
    const shard = loadShard(index, id);
    if (shard.owners) return shard.owners;
    const prefix = index.prefixes[id];
    const owners = new Map();
    for (const [suffix, entry] of shard.entries) {
      const key = prefix + '.' + suffix;
      const { slots, expand, fixed } = readEntry(key, entry);
      const add = member => {
        const keys = owners.get(member);
        if (!keys) owners.set(member, [key]);
        else if (keys[keys.length - 1] !== key) keys.push(key);
      };
      for (const slot of slots) visitMembers(slot, expand, add, add);
      for (const member of fixed) add(member);
    }
    shard.owners = owners;
    return owners;
  }

  function crc32(bytes) {
    let crc = -1;
    for (const byte of bytes) {
      crc ^= byte;
      for (let i = 0; i < 8; i++) crc = (crc >>> 1) ^ (0xedb88320 & -(crc & 1));
    }
    return (crc ^ -1) >>> 0;
  }

  function readVolume(buffer, volume) {
    const bytes = new Uint8Array(buffer);
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const end = bytes.length - 4;
    const fail = () => new Error('卷拓扑文件有误（S' + volume + '）');
    if (end < 8 || view.getUint32(0) !== 0x53465431 || view.getUint32(end, true) !== crc32(bytes.subarray(0, end))) throw fail();
    let offset = 8 + view.getUint32(4, true);
    if (offset > end) throw fail();
    const packed = decodeJson(bytes.subarray(8, offset));
    if (packed.volume !== volume || !Number.isSafeInteger(packed.templates) || packed.templates < 1
      || !Array.isArray(packed.shards) || !packed.shards.length || !packed.groups
      || typeof packed.groups !== 'object' || Array.isArray(packed.groups)) throw fail();
    const seen = new Set();
    for (const ids of Object.values(packed.groups)) {
      if (!Array.isArray(ids) || !ids.length) throw fail();
      let last = '';
      for (const id of ids) {
        if (!Number.isSafeInteger(id) || id < 0 || id >= packed.shards.length || seen.has(id)) throw fail();
        const suffix = packed.shards[id]?.[0];
        if (typeof suffix !== 'string' || suffix <= last) throw fail();
        last = suffix;
        seen.add(id);
      }
    }
    if (seen.size !== packed.shards.length) throw fail();
    const payload = (size, length) => {
      if (!Number.isSafeInteger(size) || size < 1 || !Number.isSafeInteger(length) || length < 1 || offset + length > end) throw fail();
      const start = offset;
      offset += length;
      return [size, bytes.subarray(start, offset)];
    };
    packed.shards = packed.shards.map(([last, size, length]) => [last, ...payload(size, length)]);
    packed.reverse = payload(...packed.reverse);
    if (offset !== end) throw fail();
    return makeIndex(packed);
  }

  function normalizeBaseUrl(value) {
    try {
      const url = new URL(String(value || '').trim());
      if (url.protocol !== 'https:' || url.username || url.password || url.search || url.hash) return '';
      return url.href.replace(/\/?$/, '/');
    } catch (_) { return ''; }
  }

  function configure(value) {
    const next = normalizeBaseUrl(value);
    if (next === baseUrl) return;
    baseUrl = next;
    remote.clear();
    for (const work of pending.values()) work.controller.abort();
    pending.clear();
    namespace.topology = { ...api };
  }

  function openCache() {
    return cacheDb ??= new Promise(resolve => {
      try {
        const request = root.indexedDB.open('sorcery-review-topology', 1);
        request.onupgradeneeded = () => request.result.createObjectStore('volumes');
        request.onsuccess = () => resolve(request.result);
        request.onerror = request.onblocked = () => resolve(null);
      } catch (_) { resolve(null); }
    });
  }

  async function cacheRequest(url, bytes) {
    const db = await openCache();
    if (!db) return null;
    return new Promise(resolve => {
      try {
        const transaction = db.transaction('volumes', bytes ? 'readwrite' : 'readonly');
        const store = transaction.objectStore('volumes');
        const request = bytes ? store.put(bytes, url) : store.get(url);
        transaction.oncomplete = () => resolve(request.result);
        transaction.onabort = transaction.onerror = () => resolve(null);
      } catch (_) { resolve(null); }
    });
  }

  async function readRemote(url, volume, signal, refresh) {
    const cached = await cacheRequest(url);
    signal.throwIfAborted();
    let fallback = remote.get(volume);
    if (cached) {
      try { fallback ??= readVolume(cached, volume); } catch (_) { /* refresh invalid cache */ }
    }
    if (fallback && !refresh) return fallback;
    try {
      const response = await root.fetch(url, { credentials: 'omit', signal, cache: refresh ? 'reload' : 'default' });
      if (!response.ok) throw new Error('HTTP ' + response.status);
      const bytes = await response.arrayBuffer();
      signal.throwIfAborted();
      const index = readVolume(bytes, volume);
      await cacheRequest(url, bytes);
      return index;
    } catch (error) {
      signal.throwIfAborted();
      if (fallback) return fallback;
      throw new Error('读取卷拓扑失败（S' + volume + '）' + (error?.message ? '：' + error.message : ''), { cause: error });
    }
  }

  async function loadVolume(volume, { signal, refresh }) {
    signal?.throwIfAborted();
    if (remote.has(volume) && !refresh) return;
    if (!baseUrl) throw new Error('请在设置中填写卷拓扑地址（S' + volume + '）');
    let work = pending.get(volume);
    if (!work || work.controller.signal.aborted) {
      const controller = new AbortController();
      work = { controller, users: 0, refresh };
      pending.set(volume, work);
      work.promise = readRemote(baseUrl + 'topology-s' + volume + '.bin', volume, controller.signal, refresh).then(index => {
        controller.signal.throwIfAborted();
        if (remote.has(volume) && remote.get(volume) !== index) namespace.topology = { ...api };
        remote.set(volume, index);
      }).finally(() => {
        if (pending.get(volume) === work) pending.delete(volume);
      });
    }
    work.users++;
    let abort;
    try {
      if (signal) {
        await Promise.race([work.promise, new Promise((_, reject) => {
          abort = () => reject(signal.reason);
          signal.addEventListener('abort', abort, { once: true });
        })]);
      } else await work.promise;
    } finally {
      if (abort) signal.removeEventListener('abort', abort);
      if (--work.users === 0 && pending.get(volume) === work) work.controller.abort();
    }
    if (refresh && !work.refresh) await loadVolume(volume, { signal, refresh });
  }

  async function ensureForRows(rows, route = '', options = {}) {
    options.signal?.throwIfAborted();
    const volume = Number(volumeRoute.exec(route)?.[1] || 0);
    if (volume > 2) return loadVolume(volume, options);
    if (volume) return;
    const volumes = new Set();
    for (const row of rows) {
      const found = typeof row?.key === 'string' && row.key[0] === '/' && volumeOf(row.key);
      if (found) volumes.add(found);
    }
    if (volumes.size) await Promise.all([...volumes].map(found => loadVolume(found, options)));
  }

  const api = {
    configure,
    normalizeBaseUrl,
    ensureForRows,
    volumeOf,
    has(key) {
      const index = indexFor(key);
      const location = keyLocation(index, key);
      return location !== null && loadShard(index, location.id).entries.has(location.suffix);
    },
    get,
    keysOf,
    ownersOf(key) {
      if (typeof key !== 'string' || !key) return null;
      const index = indexFor(key);
      if (!index) return null;
      const { packed } = index;
      if ((key.endsWith('.__body_template__') || key.endsWith('.__template__'))
        && !Object.hasOwn(packed.groups, key.slice(0, key.indexOf('.')))) return null;
      const reverse = index.reverse ??= decodePayload(...packed.reverse);
      const prefix = memberPrefix(key);
      if (!Object.hasOwn(reverse, prefix)) return null;
      const owners = [];
      for (const id of reverse[prefix]) {
        const result = shardOwners(index, id).get(key);
        if (result) owners.push(...result);
      }
      return owners.length ? owners : null;
    },
    childrenOf(key) {
      const info = keysOf(key);
      return info && info.children.length ? info.children : null;
    },
    membersOf,
    stats() { return { templates: data.templates, packedChars }; },
  };

  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  namespace.topology = api;
  if (commonJS) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis));

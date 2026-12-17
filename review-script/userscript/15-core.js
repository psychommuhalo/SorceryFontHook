// sorcery-paratranz-review:module=15-core
(function installCore() {
  'use strict';

  const TOKEN_KEY = 'sorcery-paratranz-token';
  const getGM = typeof GM_getValue === 'function' ? GM_getValue : globalThis.GM_getValue;
  const setGM = typeof GM_setValue === 'function' ? GM_setValue : globalThis.GM_setValue;
  const normalize = value => String(value ?? '').trim().replace(/^Bearer(?:\s+|$)/i, '').trim();
  const rowKey = row => row?.key ?? '';
  function sameRow(left, right) {
    const key = rowKey(left);
    return Boolean(key && key === rowKey(right)
      && (left.id == null || right.id == null || String(left.id) === String(right.id))
      && (left.original == null || right.original == null || left.original === right.original));
  }
  const storage = {
    get(key, fallback) {
      if (typeof getGM !== 'function') return fallback;
      const value = getGM(key, fallback);
      return value === undefined ? fallback : value;
    },
    set(key, value) {
      if (typeof setGM === 'function') setGM(key, value);
      return value;
    },
  };
  let token = normalize(storage.get(TOKEN_KEY, ''));
  const readToken = () => token;
  function writeToken(value) {
    token = normalize(value);
    return storage.set(TOKEN_KEY, token);
  }
  const api = { rowKey, sameRow, readToken, writeToken, storage };

  globalThis.SorceryParaTranz ||= {};
  globalThis.SorceryParaTranz.core = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})();

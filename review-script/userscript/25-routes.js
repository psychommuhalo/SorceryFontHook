// sorcery-paratranz-review:module=25-routes
(function installRoutes() {
  'use strict';

  const SHARD_RE = /^(.+)\.__ptpart-(\d+)-of-(\d+)\.json(?:\.json)?$/i;
  const pathOf = name => name.replace(/\\/g, '/').replace(/^\/+/, '');
  const isTemplate = key => key.endsWith('.__template__') || key.endsWith('.__body_template__');
  const OWNER_LABEL = '所属模板：';
  const SLOT_LABEL = '所属槽位：';

  function indexOriginals(templates) {
    const originals = new Map();
    for (const { key, original } of templates) {
      if (isTemplate(key)) originals.set(original, originals.has(original) ? null : key);
    }
    return originals;
  }

  function indexRows(rows, route) {
    const byKey = new Map();
    const templates = [];
    const declared = [];
    for (const row of rows) {
      const key = row.key;
      if (typeof key !== 'string' || !key) throw new Error('ParaTranz 词条键缺失。');
      byKey.set(key, row);
      if (key.endsWith('__')) templates.push(row);
      const ctx = row.context;
      if (ctx && ctx.charCodeAt(ctx.length - 1) === 0x27e7) declared.push(row);
    }
    if (byKey.size !== rows.length) throw new Error('ParaTranz 词条键重复。');

    const directChildrenByOwnerSlot = new Map();
    const ownerByKey = new Map();
    const prefix = route && route + '::';
    let templatesByOriginal;
    for (const row of declared) {
      const ctx = row.context;
      const slotLine = ctx.lastIndexOf('\n');
      if (slotLine < 0 || !ctx.startsWith(SLOT_LABEL, slotLine + 1)) continue;
      const ownerEnd = ctx[slotLine - 1] === '\r' ? slotLine - 1 : slotLine;
      const label = ctx.lastIndexOf(OWNER_LABEL, ownerEnd - OWNER_LABEL.length);
      if (label < 0 || (label > 0 && ctx.charCodeAt(label - 1) !== 10)) continue;
      const ownerStart = label + OWNER_LABEL.length;
      const token = ctx.slice(slotLine + 1 + SLOT_LABEL.length).trimStart();
      let ownerKey;
      if (prefix && ctx.startsWith(prefix, ownerStart)) {
        ownerKey = byKey.get(ctx.slice(ownerStart + prefix.length, ownerEnd))?.key;
        if (!ownerKey || !isTemplate(ownerKey)) continue;
      } else {
        const reference = ctx.slice(ownerStart, ownerEnd);
        const separator = reference.indexOf('::');
        if (separator > 0 && isTemplate(reference)) {
          if (prefix) continue;
          ownerKey = byKey.get(reference.slice(separator + 2))?.key;
        } else {
          templatesByOriginal ||= indexOriginals(templates);
          ownerKey = templatesByOriginal.get(reference);
        }
      }
      const key = row.key;
      if (!ownerKey || ownerKey === key) continue;
      ownerByKey.set(key, ownerKey);
      let slots = directChildrenByOwnerSlot.get(ownerKey);
      if (!slots) directChildrenByOwnerSlot.set(ownerKey, slots = new Map());
      const children = slots.get(token);
      if (children) children.push(row);
      else slots.set(token, [row]);
    }
    byKey.directChildrenByOwnerSlot = directChildrenByOwnerSlot;
    byKey.ownerByKey = ownerByKey;
    return byKey;
  }

  async function loadRoute(client, selectedId) {
    const files = await client.files();
    const selected = files.find(file => String(file.id) === String(selectedId));
    if (!selected) throw new Error(`ParaTranz 文件不存在：${selectedId}`);
    const path = pathOf(selected.name);
    const shard = SHARD_RE.exec(path);
    const read = async id => {
      const rows = await client.fileStrings(id);
      // Navigation uses the physical file ID, including for rows from sibling shards.
      for (const row of rows) row.fileId = id;
      return rows;
    };
    if (!shard) {
      const route = /\.(?:csv|json)\.json$/i.test(path) ? path : path + '.json';
      return { route, rowsByKey: indexRows(await read(selected.id), route) };
    }

    const route = shard[1] + '.json';
    const stem = shard[1].toLowerCase();
    const total = Number(shard[3]);
    const parts = new Map();
    for (const file of files) {
      const match = SHARD_RE.exec(pathOf(file.name));
      if (!match || Number(match[3]) !== total || match[1].toLowerCase() !== stem) continue;
      const part = Number(match[2]);
      if (!Number.isSafeInteger(total) || part < 1 || part > total || parts.has(part)) {
        throw new Error('ParaTranz 文件分片编号冲突。');
      }
      parts.set(part, file.id);
    }
    // A merge can retain its destination's numbered name. Read the parts still listed.
    const group = [...parts].sort(([left], [right]) => left - right);
    const rows = await Promise.all(group.map(([, id]) => read(id)));
    return { route, rowsByKey: indexRows([].concat(...rows), route) };
  }

  const api = { indexRows, loadRoute };
  globalThis.SorceryParaTranz ||= {};
  globalThis.SorceryParaTranz.routes = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})();

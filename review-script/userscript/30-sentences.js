// sorcery-paratranz-review:module=30-sentences
(function (ns) {
  'use strict';
  const { rowKey } = ns.core || require('./15-core.js');
  const isTemplate = key => key.endsWith('.__template__') || key.endsWith('.__body_template__');
  const operations = { cycle: 'cyc', random: 'rnd', sequence: 'seq', cyc: 'cyc', rnd: 'rnd', seq: 'seq' };
  const topologyByIndex = new WeakMap();

  function marker(row) {
    // Earlier segments of the extracted branch path belong to ancestors.
    return rowKey(row).match(/\.(cycle|cyc|random|rnd|sequence|seq|then|else|otherwise)(?:\.\d+){1,2}$/)?.[1];
  }
  function deriveOp(row, token, children = []) {
    const context = row.context || row.__ptContext?.context || '';
    const prefix = token + ' = ';
    const start = context.indexOf('\n' + prefix) + 1;
    const end = context.indexOf('\n', start);
    const expr = context.startsWith(prefix, start) ? context.slice(start + prefix.length, end < 0 ? undefined : end).trim() : '';
    if (expr.startsWith('{BuildingBlock:')) return 'bb:' + expr.slice(15, -1);
    if (expr.startsWith('[') && expr.endsWith(']')) return 'tag:' + expr.slice(1, -1);
    if (expr === 'doFuncs') return 'doFuncs';
    const first = children.length ? marker(children[0]) : undefined;
    if (operations[first]) return operations[first];
    if (first === 'then' || first === 'else' || first === 'otherwise') {
      const count = children.filter(child => marker(child) === 'then').length;
      return 'cond:' + count + (count === children.length && expr.endsWith('|∅}') ? '?' : '');
    }
    return 'seq';
  }

  function expand(key, suffix) {
    return suffix.startsWith('~') ? key.slice(0, key.lastIndexOf('.') + 1) + suffix.slice(1) : suffix;
  }
  function topologyFor(index, route, table) {
    const existing = topologyByIndex.get(index);
    if (existing && existing.route === route && existing.table === table) return existing;
    const owners = new Map();
    for (const key in table) {
      if (!index.has(key)) continue;
      for (const [, , refs] of table[key]) {
        if (refs) for (const ref of refs) owners.set(expand(key, ref), key);
      }
    }
    const topology = { route, table, owners, replaced: new Map(), nodes: new Map() };
    topologyByIndex.set(index, topology);
    return topology;
  }

  function scanParts(text) {
    const parts = [];
    let cursor = 0;
    while (true) {
      const start = text.indexOf('⟦', cursor);
      if (start < 0) break;
      const end = text.indexOf('⟧', start + 1);
      if (end < 0) break;
      parts.push(text.slice(cursor, start), text.slice(start, end + 1));
      cursor = end + 1;
    }
    parts.push(text.slice(cursor));
    return parts;
  }

  function defaultOwner(index, key, { table, replaced }) {
    const owner = index.ownerByKey.get(key);
    if (!owner) return;
    const entries = table?.[owner];
    if (!entries) return owner;
    let removed = replaced.get(owner);
    if (!removed) {
      removed = new Set();
      let source;
      const slots = index.directChildrenByOwnerSlot.get(owner);
      for (const [slotIndex, , refs] of entries) {
        if (!refs) continue;
        source ||= scanParts(index.get(owner).original);
        for (const row of slots?.get(source[slotIndex * 2 + 1]) || []) removed.add(rowKey(row));
      }
      replaced.set(owner, removed);
    }
    return removed.has(key) ? undefined : owner;
  }

  function makeSlot(row, slot, topology, bindings) {
    const { token, slotIndex, rows, override } = slot;
    const op = override ?? deriveOp(row, token, rows);
    const count = op.startsWith('cond:') ? parseInt(op.slice(5), 10) : -1;
    const leaves = [];
    const children = rows.map((child, i) => {
      const branchLabel = count < 0 ? String(i + 1) : i < count ? 'then' : 'otherwise';
      const node = topology.nodes.get(rowKey(child));
      if (node) return { kind: 'template', node, branchLabel };
      const leaf = { rowId: child.id, key: rowKey(child), original: child.original,
        translation: child.translation, stage: child.stage, branchLabel };
      const item = { kind: 'leaf', ...leaf };
      bindings.push({ child, leaf, item });
      leaves.push(leaf);
      return item;
    });
    return { kind: 'slot', token, slotIndex, op, children, leaves };
  }

  function translatedParts(translation, source, slots) {
    if (!translation) return source;
    const parts = scanParts(translation);
    if (parts.length !== source.length) return source;
    const used = new Set();
    for (let i = 1; i < parts.length; i += 2) {
      const token = parts[i];
      if (!slots.has(token) || used.has(token)) return source;
      used.add(token);
    }
    return parts;
  }

  function makeNode(index, rootRow, topology) {
    const key = rowKey(rootRow);
    const existing = topology.nodes.get(key);
    if (existing) return existing;
    const { original, id } = rootRow;
    const source = scanParts(original);
    const slots = new Map();
    const members = new Set([rootRow]);
    const entries = topology.table?.[key];
    const defaults = index.directChildrenByOwnerSlot.get(key);
    for (let i = 1; i < source.length; i += 2) {
      const token = source[i];
      const slotIndex = (i - 1) / 2;
      const entry = entries?.find(item => item[0] === slotIndex);
      const rows = entry?.[2] ? entry[2].map(ref => index.get(expand(key, ref))).filter(Boolean) : defaults?.get(token) || [];
      slots.set(token, { token, slotIndex, rows, override: entry?.[1] });
      for (const row of rows) {
        if (!isTemplate(rowKey(row))) members.add(row);
        else for (const member of makeNode(index, row, topology).rows) members.add(member);
      }
    }
    const bindings = [];
    let parts, lastTranslation;
    const node = { route: topology.route, rootRow, rows: [...members],
      get parts() {
        if (!parts) {
          for (const [token, slot] of slots) slots.set(token, makeSlot(rootRow, slot, topology, bindings));
        }
        for (const { child, leaf, item } of bindings) {
          leaf.translation = item.translation = child.translation;
          leaf.stage = item.stage = child.stage;
        }
        const translation = rootRow.translation;
        if (parts && lastTranslation === translation) return parts;
        const translated = translatedParts(translation, source, slots);
        const next = [];
        for (let i = 0; i < translated.length; i += 2) {
          const text = translated[i];
          const origText = source[i];
          if (text || origText) next.push({ kind: 'literal', text, origText, rowId: id });
          if (i + 1 < translated.length) next.push(slots.get(translated[i + 1]));
        }
        if (next.every(part => part.kind === 'slot')) next.unshift({ kind: 'literal', text: '', origText: '', rowId: id });
        lastTranslation = translation;
        parts = next;
        return parts;
      },
    };
    topology.nodes.set(key, node);
    return node;
  }

  function buildSentence(route, index, targetRow, delta) {
    const topology = topologyFor(index, route, delta?.d?.[route]);
    let key = rowKey(targetRow);
    while (true) {
      const owner = topology.owners.get(key) ?? defaultOwner(index, key, topology);
      if (owner == null) break;
      key = owner;
    }
    const rootRow = index.get(key) || targetRow;
    if (isTemplate(key)) return makeNode(index, rootRow, topology);
    const { original, translation, id } = rootRow;
    const literal = { kind: 'literal', text: translation || original, origText: original, rowId: id };
    return { route, rootRow, rows: [rootRow], parts: [literal] };
  }
  ns.sentences = { buildSentence, deriveOp };
  if (typeof module === 'object' && module.exports) module.exports = ns.sentences;
})(globalThis.SorceryParaTranz ||= {});

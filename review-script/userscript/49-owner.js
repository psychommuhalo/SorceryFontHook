// sorcery-paratranz-review:module=49-owner
// Pure ownership helpers for nested template writeback.  Real Sorcery 1&2
// templates resolve ownership directly from compiled Ink AST topology
// (28-topology-runtime.js); non-topology fixtures fall back to explicit metadata and
// owner key prefixes.
(function installOwner(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) (root.SorceryParaTranz ||= {}).owner = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createOwner(root) {
  'use strict';

  const text = value => value == null ? '' : String(value);
  const trim = value => text(value).trim();
  const core = root.SorceryParaTranz?.core || require('./15-core.js');
  const { decodeHtmlEntities, sourcePointer: rowPointer, sameLogicalFile } = core;
  const localTopology = typeof module === 'object' && module.exports ? require('./28-topology-runtime.js') : null;
  const getTopology = () => root?.SorceryParaTranz?.topology || localTopology;
  const { splitAlternatives, tokenList, TEMPLATE_SUFFIX_RE, isTemplateRow: isSentenceTemplateRow,
    compactOwnerContains, compactOwnerReference } =
    root.SorceryParaTranz?.sentences || require('./30-sentences.js');

  function rowField(row, names) {
    if (!row || typeof row !== 'object') return undefined;
    for (const name of names) if (row[name] !== undefined && row[name] !== null) return row[name];
    return undefined;
  }

  function firstArray(value, names) {
    if (!value || typeof value !== 'object') return null;
    for (const name of names) if (Array.isArray(value[name])) return value[name];
    return null;
  }

  const normalizeRoute = core.routeKey;
  const { cachedRouteKey } = root.SorceryParaTranz?.routes || require('./25-routes.js');
  const rowLogicalFile = row => core.rowIdentity(row).route;
  const rowKey = row => core.rowIdentity(row).key;
  function fastKey(row) {
    if (!row || typeof row !== 'object') return '';
    const k = row.key;
    if (typeof k === 'string' && k) {
      const a = k.charCodeAt(0), b = k.charCodeAt(k.length - 1);
      return (a > 32 && a < 127 && b > 32 && b < 127) ? k : k.trim();
    }
    return rowKey(row);
  }
  const rowId = row => core.rowIdentity(row).id;
  const rowOriginal = row => trim(core.rowIdentity(row).original);
  const rowIdentity = row => core.rowIdentityKey(row, 'writeback');
  function fastRowPointer(row) {
    if (!row || typeof row !== 'object') return '';
    if (row.sourcePointer || row.source_pointer || row.pointer) return rowPointer(row);
    if (row.__ptContext?.sourcePointer || row.__ptContext?.source_pointer) return rowPointer(row);
    const ctx = row.context;
    if (typeof ctx === 'string' && ctx.indexOf('Source pointer') < 0 && ctx.indexOf('source pointer') < 0) return '';
    return rowPointer(row);
  }

  function idOf(row) {
    if (!row || typeof row !== 'object') return '';
    const ptr = fastRowPointer(row);
    if (!ptr && typeof row.key === 'string' && row.key && typeof row.__file === 'string' && row.__file
        && typeof row.__rowIndex === 'number' && row.rowIndex == null && row.row_index == null
        && row.occurrence == null && row.occurrenceIndex == null && row.occurrence_index == null
        && row.rootRowIndex == null && row.root_row_index == null && row.index == null
        && !row.physicalRoute && !row.physical_route) {
      const k = fastKey(row);
      const phys = row.__file.indexOf('\\') < 0 ? row.__file.trim() : row.__file.trim().replace(/\\/g, '/');
      if (phys.indexOf('\u0000') < 0 && phys.indexOf('\u0001') < 0 && k.indexOf('\u0000') < 0 && k.indexOf('\u0001') < 0) {
        return `${phys}\u0000${k}\u0000${row.__rowIndex}\u0000\u0000`;
      }
    }
    return rowIdentity(row) || fastKey(row);
  }
  const rowLike = value => value && typeof value === 'object' && value.row && typeof value.row === 'object' ? value.row : value;
  const childReferences = slot => firstArray(slot, ['childBodies', 'childBodyRows', 'children', 'childOwners']);
  const explicitReferences = slot => firstArray(slot, ['rows', 'ownedRows', 'leafRows', 'members']);
  const slotToken = slot => trim(rowField(slot, ['token', 'slotToken', 'slot_token', 'name', 'id']));
  const templateBase = rowOrKey => (typeof rowOrKey === 'string' ? trim(rowOrKey) : fastKey(rowOrKey)).replace(TEMPLATE_SUFFIX_RE, '');
  function isTemplateRow(row) {
    return isSentenceTemplateRow(typeof row?.key === 'string' && row.key ? row : { key: fastKey(row) });
  }
  const prefixOf = rowOrKey => { const base = templateBase(rowOrKey); return base ? `${base}.` : ''; };
  const keyUnder = (owner, row) => { const prefix = prefixOf(owner); return Boolean(prefix && fastKey(row).startsWith(prefix)); };
  const terminalIndex = row => { const m = fastKey(row).match(/\.(\d+)$/); return m ? Number(m[1]) : null; };
  const sameRoute = (left, right) => !left || !right || left === right || cachedRouteKey(left) === cachedRouteKey(right);
  const referenceText = ref => typeof ref === 'string' || typeof ref === 'number' ? trim(ref) : fastKey(rowLike(ref));

  function normalize(value) {
    let result = trim(value);
    let nonAscii = false;
    for (let i = 0; i < result.length; i += 1) {
      if (result.charCodeAt(i) >= 128) { nonAscii = true; break; }
    }
    if (nonAscii) {
      try { result = result.normalize('NFKC'); } catch (_) { /* old engines */ }
    }
    return result.indexOf('  ') >= 0 || result.indexOf('\n') >= 0 || result.indexOf('\t') >= 0 || result.indexOf('\r') >= 0
      ? result.replace(/\s+/g, ' ') : result;
  }

  const directLeaves = expression => splitAlternatives(expression).map(v => normalize(v.replace(/\{[^{}]*\}/g, '')));

  function fastRouteString(row) {
    if (!row || typeof row !== 'object') return '';
    if (typeof row.logicalRoute === 'string' && row.logicalRoute) return row.logicalRoute;
    return core.rowIdentity(row).route;
  }

  // Keep positions, never translations or topology. A preview reads the live
  // row even when an edit replaces the object at the same position.
  const universeIndexCache = new WeakMap();
  const EMPTY_ARR = [];

  function addPosition(map, key, position) {
    const bucket = map.get(key);
    if (bucket) bucket.push(position);
    else map.set(key, [position]);
  }

  function getUniverseIndex(rows) {
    const length = rows.length;
    const first = rows[0], last = rows[length - 1];
    const cached = universeIndexCache.get(rows);
    if (cached && cached.length === length && cached.first === first && cached.last === last) return cached;
    const byKey = new Map(), byId = new Map();
    const templateCandidates = [];
    for (let i = 0; i < length; i += 1) {
      const row = rows[i];
      if (!row || typeof row !== 'object') continue;
      const key = fastKey(row);
      addPosition(byKey, key, i);
      const id = row.id == null || row.id === '' ? rowId(row) : trim(row.id);
      if (id) addPosition(byId, id, i);
      // Native keys depend on the currently loaded volume, even for the same rows.
      if (key.startsWith('/') || isTemplateRow(row)) templateCandidates.push(i);
    }
    const index = { length, first, last, byKey, byId, templateCandidates };
    universeIndexCache.set(rows, index);
    return index;
  }

  function rowsByKeyInFile(key, ownerRow, rows) {
    const positions = getUniverseIndex(rows).byKey.get(key);
    if (!positions) return EMPTY_ARR;
    return positions.map(i => rows[i]).filter(row => fastKey(row) === key && sameLogicalFile(ownerRow, row));
  }

  function sameRow(left, right, universe = null) {
    return core.sameRow(left, right, { owner: true, universe,
      count: row => rowsByKeyInFile(fastKey(row), row, universe).length });
  }

  function topologyEntry(ownerRow) {
    const topo = getTopology();
    const key = fastKey(ownerRow);
    if (!key || !topo?.has?.(key) || !topo?.get) return null;
    const entry = topo.get(key);
    if (!entry) return null;
    const orig = typeof ownerRow.original === 'string' ? ownerRow.original.trim() : rowOriginal(ownerRow);
    return (!orig || tokenList(orig).length === entry.slots.length) ? entry : null;
  }

  // Resolve direct leaves and child templates for a Sorcery 1&2 template from
  // ground-truth Ink AST topology.  When an intermediate wrapper template in
  // topology is absent from an older export's row universe, transparently
  // unfold its members into the enclosing owner slot.
  function topologyScope(ownerRow, universe, slot) {
    const entry = topologyEntry(ownerRow);
    if (!entry) return null;
    const wantedToken = slot ? slotToken(slot) : '';
    let selectedSlots = entry.slots;
    if (wantedToken) {
      const orig = typeof ownerRow.original === 'string' ? ownerRow.original.trim() : rowOriginal(ownerRow);
      if (!orig) return null;
      const tokens = tokenList(orig);
      selectedSlots = [];
      for (let i = 0; i < tokens.length; i += 1) {
        if (tokens[i] === wantedToken && entry.slots[i]) selectedSlots.push(entry.slots[i]);
      }
    }
    const leaves = [], children = [];
    const fixed = wantedToken ? [] : entry.fixed.slice();
    const seen = new Set([entry.key]);
    const topo = getTopology();
    const hasUniverse = universe.length > 0;
    const collectChildren = childKeys => {
      for (let ci = 0; ci < childKeys.length; ci += 1) {
        const childKey = childKeys[ci];
        if (seen.has(childKey)) continue;
        seen.add(childKey);
        if (hasUniverse && !rowsByKeyInFile(childKey, ownerRow, universe).length) {
          const missing = topo?.get?.(childKey);
          if (missing) {
            for (let li = 0; li < missing.leaves.length; li += 1) leaves.push(missing.leaves[li]);
            for (let fi = 0; fi < missing.fixed.length; fi += 1) leaves.push(missing.fixed[fi]);
            collectChildren(missing.children);
            continue;
          }
        }
        children.push(childKey);
      }
    };
    const slotAsts = new Array(selectedSlots.length);
    for (let si = 0; si < selectedSlots.length; si += 1) {
      const s = selectedSlots[si];
      slotAsts[si] = s.ast;
      for (let li = 0; li < s.leaves.length; li += 1) leaves.push(s.leaves[li]);
      collectChildren(s.children);
    }
    const leafSet = new Set([...leaves, ...fixed]);
    return { entry, slotAsts, leaves, leafSet, memberKeys: new Set([...leafSet, ...children]) };
  }

  function topologyContainsMember(ownerRow, targetKey) {
    const topo = getTopology();
    const ownerKey = fastKey(ownerRow);
    const direct = topo.membersOf(ownerKey);
    if (!direct || !targetKey) return false;
    if (direct.includes(targetKey)) return true;
    if (!topo.childrenOf(ownerKey)) return false;
    const pending = new Set([targetKey]);
    for (const key of pending) {
      for (const parent of topo.ownersOf(key) || EMPTY_ARR) {
        if (parent === ownerKey) return true;
        pending.add(parent);
      }
    }
    return false;
  }

  function unwrapMissing(node, ownerRow, universe, seen) {
    let cur = node;
    while (Array.isArray(cur) && cur[0] === 'T' && universe.length
        && !rowsByKeyInFile(cur[1], ownerRow, universe).length && !seen.has(cur[1])) {
      const missing = getTopology()?.get?.(cur[1]);
      if (missing?.slots?.length !== 1) return null;
      seen.add(cur[1]);
      cur = missing.slots[0].ast;
    }
    return cur;
  }

  function astArmLeaf(node, ownerRow, universe, seen) {
    const nextSeen = new Set(seen);
    const cur = unwrapMissing(node, ownerRow, universe, nextSeen);
    if (typeof cur === 'string') return cur;
    if (!Array.isArray(cur) || cur[0] !== 'S') return null;
    let found = null;
    for (let i = 1; i < cur.length; i += 1) {
      if (Array.isArray(cur[i]) && cur[i][0] === '$') continue;
      const leaf = astArmLeaf(cur[i], ownerRow, universe, nextSeen);
      if (!leaf || found) return null;
      found = leaf;
    }
    return found;
  }

  function astDirectBranchKeys(ast, ownerRow, universe, seen) {
    const nextSeen = new Set(seen);
    const cur = unwrapMissing(ast, ownerRow, universe, nextSeen);
    if (cur == null) return null;
    if (typeof cur === 'string') return [cur];
    if (!Array.isArray(cur)) return null;
    if (cur[0] === '?') {
      const arms = cur.length === 3 ? [cur[1], cur[2]] : [cur[1], null];
      return arms.map(arm => astArmLeaf(arm, ownerRow, universe, nextSeen));
    }
    if (cur[0] === 'C' || cur[0] === 'R' || cur[0] === 'Q') {
      return cur.slice(1).map(arm => astArmLeaf(arm, ownerRow, universe, nextSeen));
    }
    const single = astArmLeaf(cur, ownerRow, universe, nextSeen);
    return single ? [single] : null;
  }

  function templateOwnerReferences(row) {
    if (!row || typeof row !== 'object') return [];
    const context = row.__ptContext || (row.context && typeof row.context === 'object' ? row.context : null);
    if (Array.isArray(context?.templateOwners)) return context.templateOwners;
    const match = (typeof row.context === 'string' ? row.context : '').match(/(?:^|\n)\s*Template owners\s*[:：]\s*(.*)$/im);
    if (!match) return [];
    for (const candidate of new Set([match[1], match[1].replace(/&(?:quot|#34);/gi, '"')])) {
      try {
        const parsed = JSON.parse(candidate);
        return Array.isArray(parsed) ? parsed.map(ref => ref && typeof ref === 'object'
          ? { ...ref, ...(typeof ref.original === 'string' ? { original: decodeHtmlEntities(ref.original) } : {}) } : ref) : [];
      } catch (_) { /* try escaped punctuation */ }
    }
    return [];
  }

  function explicitlyOwnedBy(row, ownerRow) {
    const ownerKey = fastKey(ownerRow);
    if (!ownerKey) return false;
    const ownerRoute = rowLogicalFile(ownerRow), ownerOriginal = rowOriginal(ownerRow), ownerPtr = rowPointer(ownerRow);
    return templateOwnerReferences(row).some(ref => {
      if (!ref || typeof ref !== 'object' || fastKey(ref) !== ownerKey) return false;
      const refRoute = rowLogicalFile(ref);
      if (ownerRoute && refRoute && !sameRoute(ownerRoute, refRoute)) return false;
      const refPtr = rowPointer(ref);
      if (ownerPtr && refPtr && refPtr !== ownerPtr && !refPtr.startsWith(`${ownerPtr}/`)) return false;
      const refOriginal = rowOriginal(ref);
      return !(ownerOriginal || refOriginal) || refOriginal === ownerOriginal;
    });
  }

  const ownerContext = row => typeof row.context === 'string' ? row.context : row.__ptContext?.raw || '';
  const ownerLabels = raw => raw.matchAll(/(?:^|\n)\s*所属模板\s*[:：]\s*([^\n]*)/g);

  // Prefixes and compact labels are needed only for owners without Ink topology.
  function legacyCandidates(rows, index, owner) {
    if (!index.byOwner) {
      const byOwner = new Map();
      for (const [key, positions] of index.byKey) {
        for (let dot = key.indexOf('.'); dot >= 0; dot = key.indexOf('.', dot + 1)) {
          const prefix = key.slice(0, dot);
          for (const i of positions) addPosition(byOwner, prefix, i);
        }
        for (const i of positions) {
          for (const [, label] of ownerLabels(ownerContext(rows[i]))) {
            const reference = trim(label);
            addPosition(byOwner, compactOwnerReference(reference)?.key ?? reference, i);
            if (reference.includes('&')) addPosition(byOwner, trim(decodeHtmlEntities(reference)), i);
          }
        }
      }
      index.byOwner = byOwner;
    }
    const keys = [templateBase(owner), fastKey(owner), rowOriginal(owner)];
    const positions = new Set(keys.flatMap(key => index.byOwner.get(key) || EMPTY_ARR));
    return [...positions].sort((a, b) => a - b).map(i => rows[i]);
  }

  function compactOwnedBy(row, ownerRow, universe, slot) {
    if (!row || !ownerRow || !sameLogicalFile(row, ownerRow)) return false;
    const rows = Array.isArray(universe) ? universe : [];
    if (sameRow(row, ownerRow, rows)) return false;
    const topo = topologyScope(ownerRow, rows, slot);
    if (topo) {
      const memberKey = fastKey(row);
      if (!memberKey || !topo.memberKeys.has(memberKey)) return false;
      if (!rows.length) return true;
      const owners = rowsByKeyInFile(topo.entry.key, row, rows);
      let hit = null, count = 0;
      for (let i = 0; i < owners.length; i += 1) {
        if (isTemplateRow(owners[i])) { hit = owners[i]; if (++count > 1) return false; }
      }
      return count === 1 && sameRow(hit, ownerRow, rows);
    }
    const raw = ownerContext(row);
    const labels = [...ownerLabels(raw)];
    if (!labels.length) return false;
    const tokens = [...new Set([...raw.matchAll(/(?:^|\n)\s*所属槽位\s*[:：]\s*([^\n]*)/g)].flatMap(m => tokenList(m[1])))];
    if (slot && tokens.length && !tokens.includes(slotToken(slot))) return false;
    const index = getUniverseIndex(rows);
    return labels.some(([, label]) => {
      const reference = trim(label);
      const parsed = compactOwnerReference(reference);
      const wording = trim(decodeHtmlEntities(reference));
      const matches = candidate => {
        if (!parsed) {
          const source = rowOriginal(candidate);
          return reference === fastKey(candidate) || (wording === source
            && tokens.some(t => tokenList(source).includes(t)) && compactOwnerContains(candidate, row));
        }
        const uploadedRoute = normalizeRoute(rowLogicalFile(candidate) || rowLogicalFile(row));
        return parsed.route && (!uploadedRoute || uploadedRoute === parsed.route || uploadedRoute.endsWith('/' + parsed.route))
          && parsed.key === fastKey(candidate)
          && (parsed.original === null || parsed.original === trim(decodeHtmlEntities(rowOriginal(candidate))));
      };
      if (!matches(ownerRow)) return false;
      const positions = new Set(index.byKey.get(parsed?.key ?? reference));
      if (!parsed) {
        if (!index.bySource) {
          index.bySource = new Map();
          for (const i of index.templateCandidates) addPosition(index.bySource, rowOriginal(rows[i]), i);
        }
        for (const i of index.bySource.get(wording) || EMPTY_ARR) positions.add(i);
      }
      const owners = [...positions].map(i => rows[i]).filter(c => isTemplateRow(c) && sameLogicalFile(row, c) && matches(c));
      return owners.length === 1 && sameRow(owners[0], ownerRow, rows);
    });
  }

  function potentialUnmarkedRoot(row) {
    const value = rowOriginal(row);
    const tokens = tokenList(value);
    return tokens.length > 1 || (tokens.length === 1 && normalize(value.replace(tokens[0], '')) !== '');
  }

  function resolveReference(reference, rows, matchIdentity = false) {
    if (!reference) return null;
    const universe = Array.isArray(rows) ? rows : [];
    const idx = getUniverseIndex(universe);
    if (typeof reference === 'object') {
      const candidate = rowLike(reference);
      if (!universe.length) return candidate;
      const positions = idx.byKey.get(fastKey(candidate)) || EMPTY_ARR;
      const matches = positions.map(i => universe[i]).filter(row => sameRow(row, candidate, universe));
      return matches.length === 1 ? matches[0] : null;
    }
    const needle = trim(reference);
    if (!needle) return null;
    const matches = new Set();
    const collect = positions => {
      for (const i of positions || EMPTY_ARR) matches.add(universe[i]);
    };
    collect(idx.byKey.get(needle));
    collect(idx.byId.get(needle));
    if (matchIdentity && needle.includes('\u0000')) {
      if (!idx.byIdentity) {
        idx.byIdentity = new Map();
        for (const positions of idx.byKey.values()) {
          for (const i of positions) addPosition(idx.byIdentity, rowIdentity(universe[i]), i);
        }
      }
      collect(idx.byIdentity.get(needle));
    }
    return matches.size === 1 ? matches.values().next().value : null;
  }

  function resolveRootReference(reference, rows) {
    const resolved = resolveReference(reference, rows, true);
    return resolved && (isTemplateRow(resolved) || potentialUnmarkedRoot(resolved)) ? resolved : null;
  }

  function rootTemplate(sentence, rows) {
    if (sentence?.__legacyContextGroup) return { available: false, ambiguous: false, row: null, reason: 'context-without-root' };
    const universe = Array.isArray(rows) ? rows : [];
    const refValues = sentence && typeof sentence === 'object' ? [
      sentence.row, sentence.rootRow, sentence.templateRow, sentence.ownerRow, sentence.root,
      sentence.templateOwner, sentence.rootIdentity, sentence.sentenceRootIdentity, sentence.templateKey, sentence.rootKey,
    ].filter(v => v !== undefined && v !== null && v !== '') : [];
    const referenced = refValues.map(ref => resolveRootReference(ref, universe)).filter(Boolean);
    const explicit = referenced.filter((row, index, vals) => vals.findIndex(c => sameRow(c, row, universe)) === index);
    if (explicit.length > 1) return { available: false, ambiguous: true, row: null, reason: 'multiple-root-references' };
    if (explicit.length === 1) return { available: true, ambiguous: false, row: explicit[0], reason: 'explicit-reference' };
    const marked = [];
    const members = Array.isArray(sentence?.rows) && sentence.rows.length ? sentence.rows : null;
    for (const member of members || getUniverseIndex(universe).templateCandidates) {
      const row = members ? resolveReference(member, universe) : universe[member];
      if (isTemplateRow(row)) marked.push(row);
      if (marked.length > 1) return { available: false, ambiguous: true, row: null, reason: 'multiple-template-members' };
    }
    if (marked.length === 1) return { available: true, ambiguous: false, row: marked[0], reason: 'sentence-member' };
    const sentenceRow = sentence && typeof sentence === 'object' ? rowLike(sentence.row) : null;
    if (sentence?.kind === 'template' && sentenceRow && potentialUnmarkedRoot(sentenceRow)) {
      const positions = getUniverseIndex(universe).byKey.get(fastKey(sentenceRow)) || EMPTY_ARR;
      const exact = positions.map(i => universe[i]).filter(row => sameRow(row, sentenceRow, universe));
      if (exact.length === 1) return { available: true, ambiguous: false, row: exact[0], reason: 'legacy-explicit-row' };
    }
    return { available: false, ambiguous: false, row: null, reason: 'missing-root' };
  }

  function descendants(node) {
    const result = [];
    const visit = current => {
      for (const child of current?.children || []) { result.push(child); visit(child); }
    };
    visit(node);
    return result;
  }

  function claimedSet(value) {
    const set = new Set();
    for (const row of Array.isArray(value) ? value : []) {
      set.add(typeof row === 'string' || typeof row === 'number' ? trim(row) : idOf(row));
    }
    return set;
  }

  /**
   * Resolve one slot's direct leaves to rows.  Real Sorcery 1&2 templates use
   * compiled ground-truth Ink AST topology directly (unfolding absent
   * intermediate wrapper templates when needed); non-topology fixtures retain
   * explicit bindings and conservative owner-prefix discovery.
   */
  function assignLeafRows(owner, slot, rows, options = {}) {
    const universe = Array.isArray(rows) ? rows : [];
    const idx = getUniverseIndex(universe);
    const ownerRow = owner?.row && typeof owner.row === 'object' ? owner.row : owner;
    const validOwner = Boolean(!owner?.unresolvedOwner && ownerRow && typeof ownerRow === 'object');
    const rawExpectedExpression = rowField(slot, ['expression', 'sourceExpression', 'source', 'targetExpression', 'target_expression']) || '';
    const topo = validOwner ? topologyScope(ownerRow, universe, slot) : null;
    const rawBranchKeys = topo?.slotAsts.length === 1
      ? astDirectBranchKeys(topo.slotAsts[0], ownerRow, universe, new Set([topo.entry.key])) : null;
    const branchKeys = !rawExpectedExpression && topo && topo.leaves.length
      && (!rawBranchKeys || topo.leaves.some(k => !rawBranchKeys.includes(k)))
      ? topo.leaves : rawBranchKeys;
    const expected = rawExpectedExpression ? directLeaves(rawExpectedExpression)
      : (branchKeys ? branchKeys.map(key => {
        if (!key) return '';
        const found = rowsByKeyInFile(key, ownerRow, universe);
        return found.length === 1 ? normalize(rowOriginal(found[0])) : key;
      }) : directLeaves(''));
    const explicitRefs = explicitReferences(slot);
    const resolvedExplicitRefs = Array.isArray(options.resolvedExplicitRows) ? options.resolvedExplicitRows : null;
    const resolvedExplicit = resolvedExplicitRefs
      ? resolvedExplicitRefs.map(row => idx.byKey.get(fastKey(row))?.some(i => universe[i] === row) ? row : null)
      : (explicitRefs ? explicitRefs.map(ref => resolveReference(ref, universe)) : null);
    const explicit = resolvedExplicit ? resolvedExplicit.filter(Boolean) : [];
    const unresolvedRows = resolvedExplicit
      ? (resolvedExplicitRefs || explicitRefs).filter((_ref, i) => !resolvedExplicit[i]) : [];
    const rawChildren = Array.isArray(options.childBodies) ? options.childBodies : (childReferences(slot) || []);
    const resolvedChildren = rawChildren.map(ref => resolveReference(ref, universe));
    const children = resolvedChildren.filter(Boolean);
    const unresolvedChildren = rawChildren.filter((_ref, i) => !resolvedChildren[i]);
    const fail = (code, message, references = []) => ({
      ok: false, owner: ownerRow, slot, rows: [], mapping: [], candidates: [], expected,
      validatedExplicitRows: [],
      diagnostics: [{ code, message, owner: fastKey(ownerRow), token: slotToken(slot), references }],
    });
    if (!validOwner) return fail('ambiguous-owner-reference', 'the owner does not resolve to one exact row');
    if (unresolvedRows.length || unresolvedChildren.length) {
      return fail('ambiguous-owner-reference', 'an explicit owner reference does not resolve to one exact row',
        [...unresolvedRows, ...unresolvedChildren].map(referenceText));
    }
    if (resolvedExplicitRefs && new Set(explicit.map(idOf)).size !== explicit.length) {
      return fail('ambiguous-owner-reference', 'resolved explicit rows contain a duplicate occurrence', explicit.map(idOf));
    }

    const childRows = children.map(rowLike);
    const childPrefixes = childRows.map(prefixOf);
    const childOwns = row => {
      if (!childRows.length) return false;
      const targetKey = fastKey(row);
      for (let i = 0; i < childRows.length; i += 1) {
        const childRow = childRows[i];
        if (sameRow(row, childRow, universe) || topologyContainsMember(childRow, targetKey)
          || (childPrefixes[i] && targetKey.startsWith(childPrefixes[i]))) return true;
      }
      return false;
    };
    const ownerPrefix = prefixOf(ownerRow);
    const slotPointer = trim(rowField(slot, ['sourcePointer', 'source_pointer', 'pointer']));
    const pointerMatches = row => !slotPointer || (() => {
      const ptr = rowPointer(row); return Boolean(ptr && (ptr === slotPointer || ptr.startsWith(`${slotPointer}/`)));
    })();
    const routeMatches = row => sameLogicalFile(ownerRow, row);
    const foreignExplicit = explicit.filter(row => {
      if (!row || isTemplateRow(row) || sameRow(row, ownerRow, universe)
          || !routeMatches(row) || !pointerMatches(row)) return true;
      if (topo) return !topo.leafSet.has(fastKey(row)) && !explicitlyOwnedBy(row, ownerRow);
      return Boolean(ownerPrefix && !keyUnder(ownerRow, row) && !explicitlyOwnedBy(row, ownerRow)
        && !compactOwnedBy(row, ownerRow, universe, slot));
    });
    if (foreignExplicit.length) {
      return fail('foreign-owner-reference', 'an explicit leaf belongs to another owner or child template', foreignExplicit.map(idOf));
    }

    const childIds = new Set(children.map(idOf));
    const claimed = options.claimedRows instanceof Set ? options.claimedRows : claimedSet(options.claimedRows || options.claimed || []);
    const explicitMode = explicit.length > 0;
    let candidates = explicit.slice();
    if (!explicitMode) {
      const possible = topo
        ? [...topo.leafSet].flatMap(key => rowsByKeyInFile(key, ownerRow, universe))
        : legacyCandidates(universe, idx, ownerRow);
      candidates = possible.filter(row => {
        if (isTemplateRow(row) || !routeMatches(row) || !pointerMatches(row)) return false;
        const identity = idOf(row);
        if (!identity || claimed.has(identity) || childIds.has(identity) || sameRow(row, ownerRow, universe)) return false;
        if (childOwns(row)) return false;
        if (!topo && !keyUnder(ownerRow, row) && !compactOwnedBy(row, ownerRow, universe, slot)) return false;
        return Boolean(rowOriginal(row));
      });
    }

    // Non-topology fixtures may have multiple sibling slots under one prefix;
    // narrow discovery by numeric family and token name when unambiguous.
    let ambiguousFamilies = [];
    if (!explicitMode && !topo) {
      const neededIndexes = expected.map((v, i) => v ? i : null).filter(i => i !== null);
      const normName = v => trim(v).replace(/[⟦⟧]/g, '').replace(/:.*$/, '').replace(/[^a-zA-Z0-9]+/g, '').toLocaleLowerCase();
      const tokenName = normName(slotToken(slot));
      const families = new Map();
      for (const row of candidates) {
        const family = fastKey(row).replace(/\.\d+$/, '');
        (families.get(family) || families.set(family, []).get(family)).push(row);
      }
      const complete = [...families.entries()].filter(([, group]) =>
        neededIndexes.every(i => group.filter(row => terminalIndex(row) === i).length === 1));
      const matched = tokenName ? complete.filter(([family]) => normName(family.split('.').at(-1)) === tokenName) : [];
      const selected = matched.length ? matched : complete;
      if (selected.length > 1) ambiguousFamilies = selected;
      else if (selected.length === 1) candidates = selected[0][1];
    }

    const runtimeOccurrences = new Set();
    for (let i = 0; i < expected.length; i += 1) {
      const value = expected[i];
      if (/^\[[^\[\]\r\n]+\]$/.test(trim(value)) && !explicit.some(row => normalize(rowOriginal(row)) === normalize(value))) {
        runtimeOccurrences.add(i);
      }
    }

    const keyGroups = new Map();
    if (!explicitMode) {
      for (let i = 0; i < candidates.length; i += 1) {
        const row = candidates[i];
        const key = fastKey(row);
        if (!key) continue;
        const composite = `${cachedRouteKey(fastRouteString(row))}\u0000${key}`;
        let group = keyGroups.get(composite);
        if (!group) keyGroups.set(composite, group = []);
        group.push(row);
      }
    }
    const ambiguousKeys = [];
    for (const group of keyGroups.values()) if (group.length > 1) ambiguousKeys.push(group);
    const alignedBranchKeys = branchKeys && branchKeys.length === expected.length ? branchKeys : null;

    const candIds = candidates.map(idOf);
    const candKeys = candidates.map(fastKey);
    const used = new Set();
    let mapping = new Array(expected.length).fill(null);
    if (!ambiguousKeys.length && !ambiguousFamilies.length) {
      let candTerms = null, candNorms = null;
      for (let index = 0; index < expected.length; index += 1) {
        const value = expected[index];
        if (runtimeOccurrences.has(index) || !value) continue;
        if (alignedBranchKeys && alignedBranchKeys[index]) {
          const wantedKey = alignedBranchKeys[index];
          let hit = -1, count = 0;
          for (let j = 0; j < candidates.length; j += 1) {
            if (!used.has(candIds[j]) && candKeys[j] === wantedKey) { hit = j; if (++count > 1) break; }
          }
          if (count === 1) { used.add(candIds[hit]); mapping[index] = candidates[hit]; }
          continue;
        }
        if (!candTerms) candTerms = candidates.map(terminalIndex);
        let hit = -1, count = 0;
        for (let j = 0; j < candidates.length; j += 1) {
          if (!used.has(candIds[j]) && candTerms[j] === index) { hit = j; if (++count > 1) break; }
        }
        if (count === 1) { used.add(candIds[hit]); mapping[index] = candidates[hit]; continue; }
        if (!candNorms) candNorms = candidates.map(r => normalize(rowOriginal(r)));
        const wanted = normalize(value);
        hit = -1; count = 0;
        for (let j = 0; j < candidates.length; j += 1) {
          if (!used.has(candIds[j]) && candNorms[j] === wanted) { hit = j; if (++count > 1) break; }
        }
        if (count === 1) { used.add(candIds[hit]); mapping[index] = candidates[hit]; }
      }
    }

    const nonEmptyIndexes = [];
    for (let i = 0; i < expected.length; i += 1) if (expected[i] && !runtimeOccurrences.has(i)) nonEmptyIndexes.push(i);
    if (explicitMode) {
      const explicitIds = new Set(explicit.map(idOf));
      const exactTopoMapping = Boolean(alignedBranchKeys && nonEmptyIndexes.every(i =>
        mapping[i] && alignedBranchKeys[i] && fastKey(mapping[i]) === alignedBranchKeys[i]));
      const exactNumericMapping = nonEmptyIndexes.every(i => mapping[i]
        && terminalIndex(mapping[i]) === i && normalize(rowOriginal(mapping[i])) === normalize(expected[i]));
      if (!exactTopoMapping && !exactNumericMapping && !ambiguousKeys.length && !explicitIds.has('')
          && explicit.length === nonEmptyIndexes.length && explicitIds.size === explicit.length) {
        mapping = new Array(expected.length).fill(null);
        for (let position = 0; position < nonEmptyIndexes.length; position += 1) {
          mapping[nonEmptyIndexes[position]] = explicit[position];
        }
      }
    }

    const missing = [];
    for (let i = 0; i < mapping.length; i += 1) {
      if (!mapping[i] && expected[i] && !runtimeOccurrences.has(i)) missing.push(i);
    }
    let hasDuplicate = false;
    for (let i = 1; i < candidates.length && !hasDuplicate; i += 1) {
      const ki = candKeys[i];
      for (let j = 0; j < i; j += 1) {
        if (ki === candKeys[j] && sameRow(candidates[i], candidates[j], universe)) { hasDuplicate = true; break; }
      }
    }
    const ok = !missing.length && !hasDuplicate && !ambiguousKeys.length && !ambiguousFamilies.length
      && (!expected.length || mapping.length === expected.length);
    const diagnostics = [];
    if (missing.length) diagnostics.push({ code: 'unresolved-owner-leaf',
      message: 'one or more direct slot leaves have no uniquely owned row', owner: fastKey(ownerRow), token: slotToken(slot), missing });
    if (ambiguousKeys.length) diagnostics.push({ code: 'ambiguous-owner-leaf',
      message: 'multiple candidate rows share one owner key without an exact occurrence binding',
      owner: fastKey(ownerRow), token: slotToken(slot), keys: ambiguousKeys.map(group => group.map(idOf)) });
    if (ambiguousFamilies.length) diagnostics.push({ code: 'ambiguous-owner-leaf',
      message: 'multiple candidate key families can satisfy this owner slot',
      owner: fastKey(ownerRow), token: slotToken(slot), families: ambiguousFamilies.map(([, group]) => group.map(idOf)) });
    return { ok, owner: ownerRow, slot, rows: mapping.filter(Boolean), mapping, candidates, expected,
      validatedExplicitRows: explicit.slice(), runtimeOccurrences: [...runtimeOccurrences], diagnostics };
  }

  return {
    rowKey, rowId, rowIdentity, sameRow, normalizeRoute, sameRoute, sameLogicalFile,
    templateBase, isTemplateRow, potentialUnmarkedRoot, rootTemplate, resolveRootReference,
    prefixOf, keyUnder, terminalIndex, descendants, assignLeafRows, compactOwnedBy,
  };
});

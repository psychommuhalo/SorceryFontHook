// sorcery-paratranz-review:module=49-owner
// Pure ownership helpers for nested template writeback.  Real Sorcery 1&2
// templates resolve ownership directly from compiled Ink AST topology
// (28-topology.js); non-topology fixtures fall back to explicit metadata and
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
  const { decodeHtmlEntities, sourcePointer: rowPointer } = core;
  const localTopology = typeof require === 'function'
    ? (() => { try { return require('./28-topology.js'); } catch (_) { return null; } })() : null;
  const getTopology = () => root?.SorceryParaTranz?.topology || localTopology;
  const { splitAlternatives, tokenList, TEMPLATE_SUFFIX_RE, compactOwnerContains, compactOwnerReference } =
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
  const rowLogicalFile = row => core.rowIdentity(row).route;
  const rowKey = row => core.rowIdentity(row).key;
  const fastKey = row => (typeof row?.key === 'string' && row.key) ? row.key.trim() : rowKey(row);
  const rowId = row => core.rowIdentity(row).id;
  const rowOriginal = row => trim(core.rowIdentity(row).original);
  const rowIdentity = row => core.rowIdentityKey(row, 'writeback');
  const idOf = row => rowIdentity(row) || fastKey(row);
  const rowLike = value => value && typeof value === 'object' && value.row && typeof value.row === 'object' ? value.row : value;
  const slotsLike = value => firstArray(value, ['slots', 'slotBindings', 'bindings']) || [];
  const childReferences = slot => firstArray(slot, ['childBodies', 'childBodyRows', 'children', 'childOwners']);
  const explicitReferences = slot => firstArray(slot, ['rows', 'ownedRows', 'leafRows', 'members']);
  const slotToken = slot => trim(rowField(slot, ['token', 'slotToken', 'slot_token', 'name', 'id']));
  const templateBase = rowOrKey => (typeof rowOrKey === 'string' ? trim(rowOrKey) : fastKey(rowOrKey)).replace(TEMPLATE_SUFFIX_RE, '');
  const isTemplateRow = row => TEMPLATE_SUFFIX_RE.test(fastKey(row));
  const prefixOf = rowOrKey => { const base = templateBase(rowOrKey); return base ? `${base}.` : ''; };
  const keyUnder = (owner, row) => { const prefix = prefixOf(owner); return Boolean(prefix && fastKey(row).startsWith(prefix)); };
  const terminalIndex = row => { const m = fastKey(row).match(/\.(\d+)$/); return m ? Number(m[1]) : null; };
  const sameRoute = (left, right) => !left || !right || normalizeRoute(left) === normalizeRoute(right);
  const referenceText = ref => typeof ref === 'string' || typeof ref === 'number' ? trim(ref) : fastKey(rowLike(ref));

  function normalize(value) {
    let result = trim(value);
    try { result = result.normalize('NFKC'); } catch (_) { /* old engines */ }
    return result.replace(/\s+/g, ' ');
  }

  const directLeaves = expression => splitAlternatives(expression).map(v => normalize(v.replace(/\{[^{}]*\}/g, '')));

  function sameLogicalFile(left, right) {
    const a = core.rowIdentity(left);
    const b = core.rowIdentity(right);
    if (a.route && b.route) return sameRoute(a.route, b.route);
    const fileId = row => rowField(row, ['__fileId', 'fileId', 'file_id']) ?? row?.file?.id;
    const aId = fileId(left), bId = fileId(right);
    return aId == null || bId == null || String(aId) === String(bId);
  }

  function keyMultiplicity(rows, row) {
    if (!Array.isArray(rows)) return 0;
    const key = fastKey(row);
    if (!key) return 0;
    let count = 0;
    for (let i = 0; i < rows.length; i += 1) {
      if (rows[i] && fastKey(rows[i]) === key && sameLogicalFile(row, rows[i])) count += 1;
    }
    return count;
  }

  function sameRow(left, right, universe = null) {
    if (!left || !right) return false;
    if (left === right) return true;
    const a = core.rowIdentity(left), b = core.rowIdentity(right);
    const leftPtr = rowPointer(left), rightPtr = rowPointer(right);
    if (a.physical && b.physical && a.physical.toLowerCase() !== b.physical.toLowerCase()
        && !(a.id && a.id === b.id) && !(leftPtr && leftPtr === rightPtr)) return false;
    if (!Array.isArray(universe) && a.original && b.original && !a.id && !b.id && !leftPtr && !rightPtr) return false;
    return core.sameRow(left, right, { owner: true, universe, count: row => keyMultiplicity(universe, row) });
  }

  function rowsByKeyInFile(key, ownerRow, universe) {
    const matches = [];
    for (let i = 0; i < universe.length; i += 1) {
      if (fastKey(universe[i]) === key && sameLogicalFile(ownerRow, universe[i])) matches.push(universe[i]);
    }
    return matches;
  }

  function topologyEntry(ownerRow) {
    const topo = getTopology();
    const key = fastKey(ownerRow);
    if (!key || !topo?.has?.(key) || !topo?.get) return null;
    const entry = topo.get(key);
    if (!entry) return null;
    const orig = rowOriginal(ownerRow);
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
      const orig = rowOriginal(ownerRow);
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
    const collectChildren = childKeys => {
      for (const childKey of childKeys) {
        if (seen.has(childKey)) continue;
        seen.add(childKey);
        if (universe.length && !rowsByKeyInFile(childKey, ownerRow, universe).length) {
          const missing = topo?.get?.(childKey);
          if (missing) {
            leaves.push(...missing.leaves, ...missing.fixed);
            collectChildren(missing.children);
            continue;
          }
        }
        children.push(childKey);
      }
    };
    for (const s of selectedSlots) {
      leaves.push(...s.leaves);
      collectChildren(s.children);
    }
    const leafSet = new Set([...leaves, ...fixed]);
    const memberKeys = new Set([...leafSet, ...children]);
    return { entry, slotAsts: selectedSlots.map(s => s.ast), leaves, children, fixed, leafSet, memberKeys };
  }

  function topologyContainsMember(ownerRow, targetKey) {
    const topo = getTopology();
    const ownerKey = fastKey(ownerRow);
    if (!targetKey || !ownerKey || !topo?.has?.(ownerKey)) return false;
    const read = topo.keysOf || topo.get;
    const stack = [ownerKey], seen = new Set(stack);
    while (stack.length) {
      const info = read(stack.pop());
      if (!info) continue;
      if (info.leaves.includes(targetKey) || info.fixed.includes(targetKey)
          || info.children.includes(targetKey)) return true;
      for (const childKey of info.children) {
        if (!seen.has(childKey)) { seen.add(childKey); stack.push(childKey); }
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

  // Ground-truth topology handles real Sorcery 1&2 templates directly; non-
  // topology fixtures fall back to compact `所属模板` labels with a unique
  // owner occurrence in the loaded file.
  function compactOwnedBy(row, ownerRow, universe, slot) {
    if (!row || !ownerRow || !sameLogicalFile(row, ownerRow)) return false;
    const rows = Array.isArray(universe) ? universe : [];
    if (sameRow(row, ownerRow, rows)) return false;
    const topo = topologyScope(ownerRow, rows, slot);
    if (topo) {
      const memberKey = fastKey(row);
      if (!memberKey || !topo.memberKeys.has(memberKey)) return false;
      if (!rows.length) return true;
      const owners = rows.filter(c => fastKey(c) === topo.entry.key && isTemplateRow(c) && sameLogicalFile(row, c));
      return owners.length === 1 && sameRow(owners[0], ownerRow, rows);
    }
    const raw = typeof row.context === 'string' ? row.context : row.__ptContext?.raw || '';
    const labels = [...raw.matchAll(/(?:^|\n)\s*所属模板\s*[:：]\s*([^\n]*)/g)];
    if (!labels.length) return false;
    const tokens = [...new Set([...raw.matchAll(/(?:^|\n)\s*所属槽位\s*[:：]\s*([^\n]*)/g)].flatMap(m => tokenList(m[1])))];
    if (slot && tokens.length && !tokens.includes(slotToken(slot))) return false;
    const matches = (candidate, match) => {
      const reference = trim(match[1]);
      const parsed = compactOwnerReference(reference);
      if (!parsed) {
        const source = rowOriginal(candidate);
        return reference === fastKey(candidate) || (trim(decodeHtmlEntities(reference)) === source
          && tokens.some(t => tokenList(source).includes(t)) && compactOwnerContains(candidate, row));
      }
      const uploadedRoute = normalizeRoute(rowLogicalFile(candidate) || rowLogicalFile(row));
      return parsed.route && (!uploadedRoute || uploadedRoute === parsed.route || uploadedRoute.endsWith(`/${parsed.route}`))
        && parsed.key === fastKey(candidate)
        && (parsed.original === null || parsed.original === trim(decodeHtmlEntities(rowOriginal(candidate))));
    };
    return labels.filter(label => matches(ownerRow, label)).some(label => {
      const owners = rows.filter(c => isTemplateRow(c) && sameLogicalFile(row, c) && matches(c, label));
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
    if (typeof reference === 'object') {
      const candidate = rowLike(reference);
      const matches = universe.filter(row => sameRow(row, candidate, universe));
      return matches.length === 1 ? matches[0] : (matches.length || universe.length ? null : candidate);
    }
    const needle = trim(reference);
    if (!needle) return null;
    const matches = universe.filter(row => fastKey(row) === needle || rowId(row) === needle
      || (matchIdentity && rowIdentity(row) === needle));
    return matches.length === 1 ? matches[0] : null;
  }

  function resolveRootReference(reference, rows) {
    const resolved = resolveReference(reference, rows, true);
    return resolved && (isTemplateRow(resolved) || potentialUnmarkedRoot(resolved)) ? resolved : null;
  }

  function rootTemplate(sentence, rows) {
    if (sentence?.__legacyContextGroup) return { available: false, ambiguous: false, row: null, reason: 'context-without-root' };
    const universe = Array.isArray(rows) ? rows : [];
    const members = Array.isArray(sentence?.rows) && sentence.rows.length
      ? sentence.rows.map(member => resolveReference(member, universe)).filter(Boolean) : universe;
    const refValues = sentence && typeof sentence === 'object' ? [
      sentence.row, sentence.rootRow, sentence.templateRow, sentence.ownerRow, sentence.root,
      sentence.templateOwner, sentence.rootIdentity, sentence.sentenceRootIdentity, sentence.templateKey, sentence.rootKey,
    ].filter(v => v !== undefined && v !== null && v !== '') : [];
    const referenced = refValues.map(ref => resolveRootReference(ref, universe)).filter(Boolean);
    const explicit = referenced.filter((row, index, vals) => vals.findIndex(c => sameRow(c, row, universe)) === index);
    if (explicit.length > 1) return { available: false, ambiguous: true, row: null, reason: 'multiple-root-references' };
    if (explicit.length === 1) return { available: true, ambiguous: false, row: explicit[0], reason: 'explicit-reference' };
    const marked = members.filter(isTemplateRow);
    if (marked.length === 1) return { available: true, ambiguous: false, row: marked[0], reason: 'sentence-member' };
    if (marked.length > 1) return { available: false, ambiguous: true, row: null, reason: 'multiple-template-members' };
    const sentenceRow = sentence && typeof sentence === 'object' ? rowLike(sentence.row) : null;
    if (sentence?.kind === 'template' && sentenceRow && potentialUnmarkedRoot(sentenceRow)) {
      const exact = universe.filter(row => sameRow(row, sentenceRow, universe));
      if (exact.length === 1) return { available: true, ambiguous: false, row: exact[0], reason: 'legacy-explicit-row' };
    }
    return { available: false, ambiguous: false, row: null, reason: 'missing-root' };
  }

  function makeNode(row, slots, rows, seen) {
    const resolvedOwner = resolveReference(rowLike(row), rows);
    const ownerRow = resolvedOwner || rowLike(row) || {};
    const unresolvedOwner = Boolean(Array.isArray(rows) && rows.length && !resolvedOwner);
    const identity = idOf(ownerRow) || `unresolved:${seen.size}`;
    if (seen.has(identity)) return seen.get(identity);
    const node = { row: ownerRow, identity, key: fastKey(ownerRow), baseKey: templateBase(ownerRow),
      unresolvedOwner, slots: [], children: [], leaves: [] };
    seen.set(identity, node);
    const topoEntry = !unresolvedOwner ? topologyEntry(ownerRow) : null;
    const rawSlots = Array.isArray(slots) && slots.length
      ? slots : (topoEntry ? tokenList(rowOriginal(ownerRow)).map(token => ({ token })) : []);
    for (const slot of rawSlots) {
      const explicitChildRefs = childReferences(slot), explicitLeafRefs = explicitReferences(slot);
      const slotTopo = topoEntry && (explicitChildRefs === null || explicitLeafRefs === null)
        ? topologyScope(ownerRow, rows, slot) : null;
      const childPairs = [], unresolvedChildren = [], direct = [], unresolvedRows = [];
      if (explicitChildRefs !== null) {
        for (const ref of explicitChildRefs) {
          const resolved = resolveReference(ref, rows);
          if (resolved) childPairs.push([resolved, slotsLike(ref)]);
          else unresolvedChildren.push(ref);
        }
      } else if (slotTopo) {
        for (const childKey of slotTopo.children) {
          const matches = rowsByKeyInFile(childKey, ownerRow, rows);
          if (matches.length === 1) childPairs.push([matches[0], []]);
          else if (matches.length > 1) unresolvedChildren.push(childKey);
        }
      }
      const childNodes = childPairs.map(([child, refSlots]) =>
        makeNode(child, refSlots.length ? refSlots : slotsLike(child), rows, seen));
      if (explicitLeafRefs !== null) {
        for (const ref of explicitLeafRefs) {
          const resolved = resolveReference(ref, rows);
          if (resolved) direct.push(resolved);
          else unresolvedRows.push(ref);
        }
      } else if (slotTopo) {
        for (const leafKey of slotTopo.leaves) {
          const matches = rowsByKeyInFile(leafKey, ownerRow, rows);
          if (matches.length === 1) direct.push(matches[0]);
          else if (matches.length > 1) unresolvedRows.push(leafKey);
        }
      }
      node.slots.push({ slot, token: slotToken(slot), rows: direct, children: childNodes, unresolvedChildren, unresolvedRows });
      node.children.push(...childNodes);
      node.leaves.push(...direct);
    }
    return node;
  }

  /** Build a nested owner tree from a root row and slot bindings (or directly
   * from compiled Sorcery 1&2 topology when slots/children are omitted). */
  function buildOwnerTree(root, rows, slots) {
    const universe = Array.isArray(rows) ? rows : [];
    const rootRow = resolveReference(rowLike(root), universe) || rowLike(root);
    return makeNode(rootRow, Array.isArray(slots) ? slots : slotsLike(root), universe, new Map());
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
      ? resolvedExplicitRefs.map(row => row && typeof row === 'object' && universe.includes(row) ? row : null)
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

    const childOwns = row => {
      const targetKey = fastKey(row);
      return children.some(child => {
        const childRow = rowLike(child);
        return sameRow(row, childRow, universe) || topologyContainsMember(childRow, targetKey)
          || (prefixOf(childRow) && keyUnder(childRow, row));
      });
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
    const claimed = claimedSet(options.claimedRows || options.claimed || []);
    const explicitMode = explicit.length > 0;
    let candidates = explicitMode ? explicit.slice() : universe.filter(row => {
      if (topo && !topo.leafSet.has(fastKey(row))) return false;
      const identity = idOf(row);
      if (!identity || claimed.has(identity) || childIds.has(identity) || sameRow(row, ownerRow, universe)) return false;
      if (isTemplateRow(row) || !routeMatches(row) || !pointerMatches(row) || childOwns(row)) return false;
      if (!topo && !keyUnder(ownerRow, row) && !compactOwnedBy(row, ownerRow, universe, slot)) return false;
      return Boolean(rowOriginal(row));
    });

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

    const runtimeOccurrences = new Set(expected.map((value, index) =>
      /^\[[^\[\]\r\n]+\]$/.test(trim(value)) && !explicit.some(row => normalize(rowOriginal(row)) === normalize(value)) ? index : null,
    ).filter(index => index !== null));

    const keyGroups = new Map();
    if (!explicitMode) {
      for (const row of candidates) {
        const key = fastKey(row);
        if (!key) continue;
        const composite = `${normalizeRoute(rowLogicalFile(row))}\u0000${key}`;
        (keyGroups.get(composite) || keyGroups.set(composite, []).get(composite)).push(row);
      }
    }
    const ambiguousKeys = [...keyGroups.values()].filter(group => group.length > 1);
    const alignedBranchKeys = branchKeys && branchKeys.length === expected.length ? branchKeys : null;

    const used = new Set();
    let mapping = expected.map(() => null);
    if (!ambiguousKeys.length && !ambiguousFamilies.length) {
      mapping = expected.map((value, index) => {
        if (runtimeOccurrences.has(index) || !value) return null;
        const available = candidates.filter(row => !used.has(idOf(row)));
        if (alignedBranchKeys && alignedBranchKeys[index]) {
          const matched = available.filter(row => fastKey(row) === alignedBranchKeys[index]);
          if (matched.length === 1) { used.add(idOf(matched[0])); return matched[0]; }
          return null;
        }
        const numeric = available.filter(row => terminalIndex(row) === index);
        if (numeric.length === 1) { used.add(idOf(numeric[0])); return numeric[0]; }
        const wanted = normalize(value);
        const matches = available.filter(row => normalize(rowOriginal(row)) === wanted);
        if (matches.length === 1) { used.add(idOf(matches[0])); return matches[0]; }
        return null;
      });
    }

    const nonEmptyIndexes = expected.map((v, i) => v && !runtimeOccurrences.has(i) ? i : null).filter(i => i !== null);
    const explicitIds = new Set(explicit.map(idOf));
    const exactTopoMapping = Boolean(alignedBranchKeys && nonEmptyIndexes.every(i =>
      mapping[i] && alignedBranchKeys[i] && fastKey(mapping[i]) === alignedBranchKeys[i]));
    const exactNumericMapping = nonEmptyIndexes.every(i => mapping[i]
      && terminalIndex(mapping[i]) === i && normalize(rowOriginal(mapping[i])) === normalize(expected[i]));
    if (explicitMode && !exactTopoMapping && !exactNumericMapping && !ambiguousKeys.length && !explicitIds.has('')
        && explicit.length === nonEmptyIndexes.length && explicitIds.size === explicit.length) {
      mapping = expected.map(() => null);
      nonEmptyIndexes.forEach((index, position) => { mapping[index] = explicit[position]; });
    }

    const missing = mapping.map((row, i) => row || !expected[i] || runtimeOccurrences.has(i) ? null : i).filter(i => i !== null);
    const hasDuplicate = candidates.some((row, i) => candidates.slice(0, i).some(other => sameRow(row, other, universe)));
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

  const assignImmediateLeafRows = (owner, slot, rows, options) => assignLeafRows(owner, slot, rows, options);

  /** Resolve every direct slot in an owner tree, carrying explicit rows from
   * ancestors and siblings as claims into descendant discovery. */
  function assignOwnerTreeLeaves(tree, rows, options = {}) {
    const universe = Array.isArray(rows) ? rows : [];
    const allExplicit = [];
    const collectExplicit = node => {
      for (const entry of node?.slots || []) {
        allExplicit.push(...(entry.rows || []));
        for (const child of entry.children || []) collectExplicit(child);
      }
    };
    collectExplicit(tree);
    const assignments = [], assignedRows = [];
    const visit = node => {
      for (const entry of node?.slots || []) {
        const unresolved = [...(entry.unresolvedRows || []), ...(entry.unresolvedChildren || [])];
        if (node?.unresolvedOwner || unresolved.length) {
          assignments.push({ node, entry, ok: false, owner: node.row, slot: entry.slot,
            rows: [], mapping: [], candidates: [], expected: [], diagnostics: [{
              code: 'ambiguous-owner-reference',
              message: node?.unresolvedOwner ? 'the owner does not resolve to one exact row'
                : 'an explicit owner reference does not resolve to one exact row',
              owner: fastKey(node.row), token: slotToken(entry.slot), references: unresolved.map(referenceText),
            }] });
          continue;
        }
        const own = new Set((entry.rows || []).map(idOf));
        const claimedRows = [...allExplicit, ...assignedRows].filter(row => !own.has(idOf(row)));
        if ((entry.children || []).length && !(entry.rows || []).length) {
          assignments.push({ node, entry, ok: true, owner: node.row, slot: entry.slot,
            rows: [], mapping: [], candidates: [], expected: [], diagnostics: [] });
          for (const child of entry.children || []) visit(child);
          continue;
        }
        const result = assignLeafRows(node.row, entry.slot, universe, {
          ...options, claimedRows, childBodies: (entry.children || []).map(child => child.row),
        });
        assignments.push({ node, entry, ...result });
        if (result.ok) assignedRows.push(...(result.rows || []));
        for (const child of entry.children || []) visit(child);
      }
    };
    visit(tree);
    return {
      ok: assignments.every(item => item.ok),
      assignments,
      rows: assignments.flatMap(item => item.rows || []),
      diagnostics: assignments.flatMap(item => item.diagnostics || []),
    };
  }

  return {
    rowKey, rowId, rowIdentity, sameRow, normalizeRoute, sameRoute, sameLogicalFile,
    templateBase, isTemplateRow, potentialUnmarkedRoot, rootTemplate, resolveRootReference,
    prefixOf, keyUnder, terminalIndex, buildOwnerTree, descendants, assignLeafRows,
    compactOwnedBy, assignImmediateLeafRows, assignOwnerTreeLeaves,
  };
});

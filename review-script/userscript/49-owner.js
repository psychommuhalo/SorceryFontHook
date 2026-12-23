// sorcery-paratranz-review:module=49-owner
// Pure ownership helpers for nested template writeback.  Ownership follows
// explicit binding.childBodies and key prefixes; it never consumes a flat row
// cursor, so repeated source wording (for example two independent "copies"
// slots) remains occurrence-owned.
(function installOwner(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.owner = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createOwner(root) {
  'use strict';

  const text = value => value == null ? '' : String(value);
  const trim = value => text(value).trim();
  const core = root.SorceryParaTranz?.core || require('./15-core.js');
  const { decodeHtmlEntities, sourcePointer: rowPointer } = core;
  const { SLOT_LINE_RE, hasCjkOutsideTokens, splitAlternatives, tokenList, TEMPLATE_SUFFIX_RE, compactOwnerContains, compactOwnerReference } =
    root.SorceryParaTranz?.sentences || require('./30-sentences.js');

  function rowField(row, names) {
    if (!row || typeof row !== 'object') return undefined;
    for (const name of names) if (row[name] !== undefined && row[name] !== null) return row[name];
    return undefined;
  }

  const normalizeRoute = core.routeKey;
  const rowLogicalFile = row => core.rowIdentity(row).route;
  const rowKey = row => core.rowIdentity(row).key;
  const rowId = row => core.rowIdentity(row).id;
  const rowOriginal = row => trim(core.rowIdentity(row).original);
  const rowIdentity = row => core.rowIdentityKey(row, 'writeback');

  function sameRoute(left, right) {
    if (!left || !right) return true;
    return normalizeRoute(left) === normalizeRoute(right);
  }

  function sameLogicalFile(left, right) {
    const a = core.rowIdentity(left);
    const b = core.rowIdentity(right);
    if (a.route && b.route) return sameRoute(a.route, b.route);
    const fileId = row => rowField(row, ['__fileId', 'fileId', 'file_id']) ?? row?.file?.id;
    const aId = fileId(left);
    const bId = fileId(right);
    return aId == null || bId == null || String(aId) === String(bId);
  }

  // Template-owner metadata is an explicit occurrence binding emitted by the
  // sentence/context pipeline. It is allowed to cross the logical key prefix
  // boundary (canonical exports use a file-prefixed body key and route-less
  // leaf keys), but it must still match the exact owner identity. Source text
  // alone never authorizes this exception.
  function templateOwnerReferences(row) {
    if (!row || typeof row !== 'object') return [];
    const context = row.__ptContext
      || (row.context && typeof row.context === 'object' ? row.context : null);
    if (Array.isArray(context?.templateOwners)) return context.templateOwners;
    const raw = typeof row.context === 'string' ? row.context : '';
    const match = raw.match(/(?:^|\n)\s*Template owners\s*[:：]\s*(.*)$/im);
    if (!match) return [];
    // Try literal JSON before accepting HTML-escaped JSON punctuation. Only
    // the original field is context text; key/token/pointer stay unchanged.
    const candidates = [match[1], match[1].replace(/&(?:quot|#34);/gi, '"')];
    for (const candidate of [...new Set(candidates)]) {
      try {
        const parsed = JSON.parse(candidate);
        return Array.isArray(parsed) ? parsed.map(reference => reference && typeof reference === 'object'
          ? { ...reference, ...(typeof reference.original === 'string'
            ? { original: decodeHtmlEntities(reference.original) } : {}) } : reference) : [];
      } catch (_) { /* try escaped punctuation */ }
    }
    return [];
  }

  function explicitlyOwnedBy(row, ownerRow) {
    const ownerKey = rowKey(ownerRow);
    if (!ownerKey) return false;
    const ownerRoute = rowLogicalFile(ownerRow);
    const ownerOriginal = rowOriginal(ownerRow);
    return templateOwnerReferences(row).some(reference => {
      if (!reference || typeof reference !== 'object') return false;
      if (rowKey(reference) !== ownerKey) return false;
      const referenceRoute = rowLogicalFile(reference);
      if (ownerRoute && referenceRoute && !sameRoute(ownerRoute, referenceRoute)) return false;
      const ownerPointer = rowPointer(ownerRow);
      const referencePointer = rowPointer(reference);
      if (ownerPointer && referencePointer && referencePointer !== ownerPointer
          && !referencePointer.startsWith(`${ownerPointer}/`)) return false;
      const referenceOriginal = rowOriginal(reference);
      if (ownerOriginal || referenceOriginal) return referenceOriginal === ownerOriginal;
      return true;
    });
  }

  // Older compact contexts record the owner skeleton and slot. In either
  // format, require a single template occurrence inside the loaded file.
  function compactOwnedBy(row, ownerRow, universe, slot) {
    if (!sameLogicalFile(row, ownerRow)) return false;
    const raw = typeof row?.context === 'string' ? row.context : row?.__ptContext?.raw || '';
    const labels = [...raw.matchAll(/(?:^|\n)\s*所属模板\s*[:：]\s*([^\n]*)/g)];
    if (!labels.length) return false;
    const tokens = [...new Set([...raw.matchAll(/(?:^|\n)\s*所属槽位\s*[:：]\s*([^\n]*)/g)]
      .flatMap(match => tokenList(match[1])))];
    if (slot && tokens.length && !tokens.includes(slotToken(slot))) return false;
    const matches = (candidate, match) => {
      const reference = trim(match[1]);
      const parsed = compactOwnerReference(reference);
      if (!parsed) {
        const source = rowOriginal(candidate);
        return reference === rowKey(candidate) || (trim(decodeHtmlEntities(reference)) === source
          && tokens.some(token => tokenList(source).includes(token))
          && compactOwnerContains(candidate, row));
      }
      const referenceRoute = parsed.route;
      const uploadedRoute = normalizeRoute(rowLogicalFile(candidate) || rowLogicalFile(row));
      // ParaTranz may prepend an upload folder such as 模版句/; the full
      // exporter-relative route must still match, never just its basename.
      return referenceRoute && (!uploadedRoute || uploadedRoute === referenceRoute
        || uploadedRoute.endsWith(`/${referenceRoute}`))
        && parsed.key === rowKey(candidate)
        && (parsed.original === null || parsed.original === trim(decodeHtmlEntities(rowOriginal(candidate))));
    };
    const possible = labels.filter(label => matches(ownerRow, label));
    return possible.some(label => {
      const owners = universe.filter(candidate => isTemplateRow(candidate)
        && sameLogicalFile(row, candidate) && matches(candidate, label));
      return owners.length === 1 && sameRow(owners[0], ownerRow, universe);
    });
  }

  // Older exports have a slot label instead of Template owners. Admit that
  // exact canonical occurrence only if one physical template in this route
  // declares the same token and source expression. A competing declaration
  // removes this proof; text equality on its own never grants ownership.
  function legacySlotOwnedBy(row, ownerRow, slot, universe) {
    if (templateOwnerReferences(row).length) return false;
    const token = slotToken(slot);
    const raw = typeof row.context === 'string' ? row.context : '';
    const label = raw.match(/(?:^|\n)\s*所属槽位\s*[:：]\s*([^\n]*)/);
    const tokens = label ? tokenList(label[1]) : (row.__ptContext?.ownerTokens || []);
    const expression = trim(rowField(slot, ['expression', 'sourceExpression', 'source'])).replace(/∅/g, '');
    const labeled = tokens.length === 1 && tokens[0] === token;
    if (!labeled) {
      if (tokens.length) return false;
      const complete = raw.match(/(?:^|\n)\s*完整句(?:子)?\s*[:：]\s*([^\n]*)/);
      const source = complete ? trim(complete[1]).replace(/∅/g, '') : '';
      const position = source.indexOf(expression);
      const original = normalize(sourceValue(row));
      if (!expression || position < 0 || source.indexOf(expression, position + expression.length) >= 0
          || hasCjkOutsideTokens(source)
          || directLeaves(expression).filter(value => normalize(value) === original).length !== 1) return false;
    }
    const targetExpression = trim(slot.targetExpression);
    const declarations = universe.filter(candidate => {
      if (!isTemplateRow(candidate) || !sameLogicalFile(candidate, ownerRow)
          || !tokenList(rowOriginal(candidate)).includes(token)) return false;
      const context = candidate.context && typeof candidate.context === 'object' ? candidate.context : candidate.__ptContext;
      if (Array.isArray(context?.slots) && context.slots.some(item => slotToken(item) === token
          && trim(item.expression).replace(/∅/g, '') === expression)) return true;
      const rawContext = typeof candidate.context === 'string' ? candidate.context : context?.raw || '';
      const lines = rawContext.split(/\r?\n/);
      return lines.some(line => {
        const match = line.trim().match(SLOT_LINE_RE);
        return match && match[1] === token && (trim(match[2]).replace(/∅/g, '') === expression
          || (targetExpression && trim(match[2]) === targetExpression)
          || (!labeled && match[2].replace(/[^{}|]/g, '') === expression.replace(/[^{}|]/g, '')));
      });
    });
    return declarations.length === 1 && sameRow(declarations[0], ownerRow, universe);
  }

  function keyMultiplicity(rows, row) {
    if (!Array.isArray(rows)) return 0;
    const key = rowKey(row);
    if (!key) return 0;
    return rows.filter(candidate => {
      if (!candidate || rowKey(candidate) !== key) return false;
      return sameLogicalFile(row, candidate);
    }).length;
  }

  function sameRow(left, right, universe = null) {
    if (!left || !right) return false;
    if (left === right) return true;
    const a = core.rowIdentity(left);
    const b = core.rowIdentity(right);
    const leftPointer = rowPointer(left);
    const rightPointer = rowPointer(right);
    if (a.physical && b.physical && a.physical.toLowerCase() !== b.physical.toLowerCase()
        && !(a.id && a.id === b.id) && !(leftPointer && leftPointer === rightPointer)) return false;
    // A detached owner reference still needs an occurrence locator before it
    // can grant ownership of a row with the same key and source text.
    if (!Array.isArray(universe) && a.original && b.original && !a.id && !b.id
        && !leftPointer && !rightPointer) return false;
    return core.sameRow(left, right, { owner: true, universe, count: row => keyMultiplicity(universe, row) });
  }

  function rowLike(value) {
    return value && typeof value === 'object' && value.row && typeof value.row === 'object'
      ? value.row : value;
  }

  function slotsLike(value) {
    if (!value || typeof value !== 'object') return [];
    for (const name of ['slots', 'slotBindings', 'bindings']) {
      if (Array.isArray(value[name])) return value[name];
    }
    return [];
  }

  function templateBase(rowOrKey) {
    const key = typeof rowOrKey === 'string' ? trim(rowOrKey) : rowKey(rowOrKey);
    return key.replace(TEMPLATE_SUFFIX_RE, '');
  }

  function isTemplateRow(row) {
    return TEMPLATE_SUFFIX_RE.test(rowKey(row));
  }

  // An unmarked row can be treated as a root only when its original value
  // carries a real skeleton.  A lone `⟦Name:01⟧` is indistinguishable from a
  // leaf row and must remain unresolved until an explicit owner relation is
  // supplied.
  function potentialUnmarkedRoot(row) {
    const value = sourceValue(row);
    const tokens = tokenList(value);
    if (!tokens.length) return false;
    if (tokens.length > 1) return true;
    return normalize(value.replace(tokens[0], '')) !== '';
  }

  // Resolve the one row that owns a sentence's fixed skeleton.  This is
  // deliberately reference-based: a leaf's source text or a key prefix is
  // not enough to manufacture a root, because the legacy FightScenes files
  // contain many leaf-only groups.  Callers can use `available` to keep those
  // groups read-only instead of producing a misleading root update.
  function rootReferenceValues(sentence) {
    if (!sentence || typeof sentence !== 'object') return [];
    return [
      sentence.row,
      sentence.rootRow, sentence.templateRow, sentence.ownerRow,
      sentence.root, sentence.templateOwner, sentence.rootIdentity,
      sentence.sentenceRootIdentity, sentence.templateKey, sentence.rootKey,
    ].filter(value => value !== undefined && value !== null && value !== '');
  }

  function resolveRootReference(reference, rows) {
    if (!reference) return null;
    const candidate = rowLike(reference);
    const universe = Array.isArray(rows) ? rows : [];
    if (candidate && typeof candidate === 'object') {
      const exact = universe.filter(row => sameRow(row, candidate, universe));
      if (exact.length === 1) return (isTemplateRow(exact[0]) || potentialUnmarkedRoot(exact[0])) ? exact[0] : null;
      // With a supplied row universe, an unlisted clone is not an owner.  It
      // must not manufacture a writable root or borrow a sibling's prefix.
      if (universe.length) return null;
      return (isTemplateRow(candidate) || potentialUnmarkedRoot(candidate)) ? candidate : null;
    }
    const needle = trim(reference);
    if (!needle) return null;
    const exact = universe.filter(row => rowKey(row) === needle
      || rowId(row) === needle || rowIdentity(row) === needle);
    return exact.length === 1 && (isTemplateRow(exact[0]) || potentialUnmarkedRoot(exact[0])) ? exact[0] : null;
  }

  function rootTemplate(sentence, rows) {
    // A combined legacy context contains independently owned local windows;
    // its representative row is never a writable root for the whole context.
    if (sentence?.__legacyContextGroup) {
      return { available: false, ambiguous: false, row: null, reason: 'context-without-root' };
    }
    const universe = Array.isArray(rows) ? rows : [];
    const members = Array.isArray(sentence?.rows) && sentence.rows.length
      ? sentence.rows.map(member => resolveReference(member, universe)).filter(Boolean)
      : universe;
    const referenced = rootReferenceValues(sentence).map(reference => resolveRootReference(reference, universe)).filter(Boolean);
    const explicit = referenced.filter((row, index, values) =>
      values.findIndex(candidate => sameRow(candidate, row, universe)) === index);
    if (explicit.length > 1) {
      return { available: false, ambiguous: true, row: null, reason: 'multiple-root-references' };
    }
    if (explicit.length === 1) return { available: true, ambiguous: false, row: explicit[0], reason: 'explicit-reference' };
    const marked = members.filter(isTemplateRow);
    if (marked.length === 1) return { available: true, ambiguous: false, row: marked[0], reason: 'sentence-member' };
    if (marked.length > 1) return { available: false, ambiguous: true, row: null, reason: 'multiple-template-members' };
    // Legacy fixtures and older FightScenes exports sometimes carry the root
    // skeleton without the `.__template__` suffix.  Accept only an explicit
    // template sentence row with enough structure to distinguish it from a
    // single token leaf; never infer a root from a prefix or equal wording.
    const sentenceRow = sentence && typeof sentence === 'object' ? rowLike(sentence.row) : null;
    if (sentence?.kind === 'template' && sentenceRow && potentialUnmarkedRoot(sentenceRow)) {
      const exact = universe.filter(row => sameRow(row, sentenceRow, universe));
      if (exact.length === 1) return { available: true, ambiguous: false, row: exact[0], reason: 'legacy-explicit-row' };
    }
    return { available: false, ambiguous: false, row: null, reason: 'missing-root' };
  }

  function prefixOf(rowOrKey) {
    const base = templateBase(rowOrKey);
    return base ? `${base}.` : '';
  }

  function keyUnder(owner, row) {
    const prefix = prefixOf(owner);
    const key = rowKey(row);
    return Boolean(prefix && key.startsWith(prefix));
  }

  function terminalIndex(row) {
    const match = rowKey(row).match(/\.(\d+)$/);
    return match ? Number(match[1]) : null;
  }

  function sourceValue(row) {
    return rowOriginal(row);
  }

  function normalize(value) {
    let result = trim(value);
    try { result = result.normalize('NFKC'); } catch (_error) { /* old engines */ }
    return result.replace(/\s+/g, ' ');
  }

  function directLeaves(expression) {
    const values = splitAlternatives(expression);
    return values.map(value => normalize(value.replace(/\{[^{}]*\}/g, '')));
  }

  function resolveReference(reference, rows) {
    if (!reference) return null;
    const universe = Array.isArray(rows) ? rows : [];
    if (typeof reference === 'object') {
      const candidate = rowLike(reference);
      const matches = universe.filter(row => sameRow(row, candidate, universe));
      if (matches.length > 1) return null;
      if (matches.length === 1) return matches[0];
      // An object descriptor is only safe when it resolves to an exact row in
      // the supplied universe.  Returning the detached clone here allowed a
      // missing nested owner to enter prefix discovery and borrow another
      // branch's leaves.
      return universe.length ? null : candidate;
    }
    const needle = trim(reference);
    if (!needle) return null;
    const matches = universe.filter(row => rowId(row) === needle || rowKey(row) === needle);
    // A string key/id carries no occurrence locator. Never let API row order
    // decide which row a duplicated reference means.
    return matches.length === 1 ? matches[0] : null;
  }

  function childReferences(slot) {
    if (!slot || typeof slot !== 'object') return [];
    for (const name of ['childBodies', 'childBodyRows', 'children', 'childOwners']) {
      if (Array.isArray(slot[name])) return slot[name];
    }
    return [];
  }

  function explicitReferences(slot) {
    if (!slot || typeof slot !== 'object') return null;
    for (const name of ['rows', 'ownedRows', 'leafRows', 'members']) {
      if (Array.isArray(slot[name])) return slot[name];
    }
    return null;
  }

  function explicitRows(slot, rows) {
    const references = explicitReferences(slot);
    return references ? references.map(reference => resolveReference(reference, rows)).filter(Boolean) : [];
  }

  function slotToken(slot) {
    return trim(rowField(slot, ['token', 'slotToken', 'slot_token', 'name', 'id']));
  }

  function makeNode(row, slots, rows, seen) {
    const resolvedOwner = resolveReference(rowLike(row), rows);
    const ownerRow = resolvedOwner || rowLike(row) || {};
    const unresolvedOwner = Boolean(Array.isArray(rows) && rows.length && !resolvedOwner);
    const identity = rowIdentity(ownerRow) || rowKey(ownerRow) || `unresolved:${seen.size}`;
    if (seen.has(identity)) return seen.get(identity);
    const node = {
      row: ownerRow,
      identity,
      key: rowKey(ownerRow),
      baseKey: templateBase(ownerRow),
      unresolvedOwner,
      slots: [],
      children: [],
      leaves: [],
    };
    seen.set(identity, node);
    for (const slot of Array.isArray(slots) ? slots : []) {
      const childReferencesForSlot = childReferences(slot);
      const childRows = childReferencesForSlot.map(reference => resolveReference(reference, rows)).filter(Boolean);
      const unresolvedChildren = childReferencesForSlot.filter(reference => !resolveReference(reference, rows));
      const childNodes = childRows.map((child, childIndex) => makeNode(
        child,
        slotsLike(childReferencesForSlot[childIndex]).length
          ? slotsLike(childReferencesForSlot[childIndex]) : slotsLike(child),
        rows,
        seen,
      ));
      const references = explicitReferences(slot);
      const direct = explicitRows(slot, rows);
      const unresolvedRows = references ? references.filter(reference => !resolveReference(reference, rows)) : [];
      const entry = { slot, token: slotToken(slot), rows: direct, children: childNodes,
        unresolvedChildren, unresolvedRows };
      node.slots.push(entry);
      node.children.push(...childNodes);
      node.leaves.push(...direct);
    }
    return node;
  }

  /** Build a nested owner tree from a root row and immediate slot bindings.
   * A child body is only introduced by binding.childBodies; key prefixes are
   * then used to discover its unbound direct leaves. */
  function buildOwnerTree(root, rows, slots) {
    const universe = Array.isArray(rows) ? rows : [];
    const rootRow = resolveReference(rowLike(root), universe) || rowLike(root);
    const rootSlots = Array.isArray(slots) ? slots : slotsLike(root);
    return makeNode(rootRow, rootSlots, universe, new Map());
  }

  function descendants(node) {
    const result = [];
    const visit = current => {
      for (const child of current?.children || []) {
        result.push(child);
        visit(child);
      }
    };
    visit(node);
    return result;
  }

  function claimedSet(value) {
    const set = new Set();
    for (const row of Array.isArray(value) ? value : []) {
      if (typeof row === 'string' || typeof row === 'number') set.add(trim(row));
      else set.add(rowIdentity(row) || rowKey(row));
    }
    return set;
  }

  /**
   * Resolve one slot's direct leaves to rows. Explicit binding rows always
   * win, but they must still be exact rows under this owner. If absent, only
   * rows under the owner key prefix are considered; template rows, nested
   * child descendants, and rows already claimed by another owner are excluded.
   * Numeric key suffixes provide occurrence identity only when unique; source
   * text is a conservative fallback inside that already-owned candidate set.
   */
  function assignLeafRows(owner, slot, rows, options = {}) {
    const universe = Array.isArray(rows) ? rows : [];
    const ownerRow = owner?.row && typeof owner.row === 'object' ? owner.row : owner;
    const expectedExpression = rowField(slot, ['expression', 'sourceExpression', 'source', 'targetExpression', 'target_expression']) || '';
    const expected = directLeaves(expectedExpression);
    const explicitRefs = explicitReferences(slot);
    // Callers that already resolved binding descriptors through the shared row
    // index may provide the canonical row objects here.  This keeps the
    // identity proof on the owner side while avoiding one full-universe scan
    // per leaf.  A detached clone is never accepted as a canonical row.
    const resolvedExplicitRefs = Array.isArray(options.resolvedExplicitRows)
      ? options.resolvedExplicitRows : null;
    const unresolvedResolved = resolvedExplicitRefs
      ? resolvedExplicitRefs.filter(row => !row || typeof row !== 'object' || !universe.includes(row))
      : [];
    const resolvedExplicit = resolvedExplicitRefs
      ? resolvedExplicitRefs.filter(row => row && typeof row === 'object' && universe.includes(row))
      : null;
    const explicit = resolvedExplicit !== null ? resolvedExplicit : explicitRows(slot, universe);
    const rawChildren = Array.isArray(options.childBodies) ? options.childBodies : childReferences(slot);
    const resolvedChildren = rawChildren.map(reference => resolveReference(reference, universe));
    const children = resolvedChildren.filter(Boolean);
    const unresolvedRows = resolvedExplicitRefs !== null
      ? unresolvedResolved
      : (explicitRefs ? explicitRefs.filter(reference => !resolveReference(reference, universe)) : []);
    const unresolvedChildren = rawChildren.filter((_reference, index) => !resolvedChildren[index]);
    const referenceText = reference => typeof reference === 'string' || typeof reference === 'number'
      ? trim(reference) : rowKey(rowLike(reference));
    const fail = (code, message, references = []) => ({
      ok: false, owner: ownerRow, slot, rows: [], mapping: [], candidates: [], expected,
      validatedExplicitRows: [],
      diagnostics: [{ code, message, owner: rowKey(ownerRow), token: slotToken(slot), references }],
    });
    if (owner?.unresolvedOwner || !ownerRow || typeof ownerRow !== 'object') {
      return fail('ambiguous-owner-reference', 'the owner does not resolve to one exact row');
    }
    if (unresolvedRows.length || unresolvedChildren.length) {
      return fail('ambiguous-owner-reference', 'an explicit owner reference does not resolve to one exact row',
        [...unresolvedRows, ...unresolvedChildren].map(referenceText));
    }
    if (resolvedExplicitRefs !== null
        && new Set(explicit.map(row => rowIdentity(row) || rowKey(row))).size !== explicit.length) {
      return fail('ambiguous-owner-reference', 'resolved explicit rows contain a duplicate occurrence',
        explicit.map(row => rowIdentity(row) || rowKey(row)));
    }

    const childOwns = row => children.some(child => {
      const childRow = rowLike(child);
      return sameRow(row, childRow, universe)
        || (prefixOf(childRow) && keyUnder(childRow, row));
    });
    const ownerPrefix = prefixOf(ownerRow);
    const slotPointer = trim(rowField(slot, ['sourcePointer', 'source_pointer', 'pointer']));
    const pointerMatches = row => {
      if (!slotPointer) return true;
      const pointer = rowPointer(row);
      return Boolean(pointer && (pointer === slotPointer || pointer.startsWith(`${slotPointer}/`)));
    };
    const routeMatches = row => sameLogicalFile(ownerRow, row);
    const compactProof = row => compactOwnedBy(row, ownerRow, universe, slot);
    const foreignExplicit = explicit.filter(row => {
      if (!row || isTemplateRow(row) || sameRow(row, ownerRow, universe)) return true;
      // Canonical exports may place the exact leaf under a route-less key
      // while its body owner carries the file prefix. Preserve that explicit
      // binding only when Template owners metadata proves this owner.
      if (ownerPrefix && !keyUnder(ownerRow, row) && !explicitlyOwnedBy(row, ownerRow)
          && !compactProof(row)
          && !legacySlotOwnedBy(row, ownerRow, slot, universe)) return true;
      // An explicit parent binding can legitimately sit under the same key
      // prefix as its child body. The binding's exact row reference preserves
      // that parent occurrence; child-prefix exclusion applies to discovery.
      if (!routeMatches(row) || !pointerMatches(row)) return true;
      return false;
    });
    if (foreignExplicit.length) {
      return fail('foreign-owner-reference', 'an explicit leaf belongs to another owner or child template',
        foreignExplicit.map(row => rowIdentity(row) || rowKey(row)));
    }

    const childIds = new Set(children.map(row => rowIdentity(row) || rowKey(row)));
    const claimed = claimedSet(options.claimedRows || options.claimed || []);
    const explicitMode = explicit.length > 0;
    let candidates = explicitMode ? explicit.slice() : universe.filter(row => {
      const identity = rowIdentity(row) || rowKey(row);
      if (!identity || claimed.has(identity) || childIds.has(identity) || sameRow(row, ownerRow, universe)) return false;
      if (isTemplateRow(row) || !routeMatches(row) || !pointerMatches(row)) return false;
      if (childOwns(row) || (!keyUnder(ownerRow, row) && !compactProof(row))) return false;
      return Boolean(sourceValue(row));
    });

    // Prefix discovery can see direct rows belonging to several sibling slots
    // below the same owner.  Use the token's key family when it is available;
    // otherwise require a single complete numeric family instead of selecting
    // the first `.0` row returned by the API.
    const expectedProbe = directLeaves(expectedExpression);
    const neededIndexes = expectedProbe.map((value, index) => value ? index : null).filter(index => index !== null);
    const leafFamily = row => rowKey(row).replace(/\.\d+$/, '');
    const normalizeName = value => trim(value).replace(/[⟦⟧]/g, '').replace(/:.*$/, '')
      .replace(/[^a-zA-Z0-9]+/g, '').toLocaleLowerCase();
    const tokenName = normalizeName(slotToken(slot));
    const families = new Map();
    if (!explicitMode) {
      for (const row of candidates) {
        const family = leafFamily(row);
        if (!families.has(family)) families.set(family, []);
        families.get(family).push(row);
      }
    }
    const completeFamilies = [...families.entries()].filter(([_family, group]) =>
      neededIndexes.every(index => group.filter(row => terminalIndex(row) === index).length === 1));
    const tokenFamilies = tokenName
      ? completeFamilies.filter(([family]) => normalizeName(family.split('.').at(-1)) === tokenName)
      : [];
    const selectedFamilies = tokenFamilies.length ? tokenFamilies : completeFamilies;
    const ambiguousFamilies = !explicitMode && selectedFamilies.length > 1 ? selectedFamilies : [];
    if (!explicitMode && selectedFamilies.length === 1) candidates = selectedFamilies[0][1];

    // A square-bracket runtime reference has no independent row unless an
    // explicit binding proves one. Keep it in the occurrence shape, but never
    // let a nearby source row satisfy it through prefix or text matching.
    const runtimeOccurrences = new Set(expected.map((value, index) => {
      if (!/^\[[^\[\]\r\n]+\]$/.test(trim(value))) return null;
      const physical = explicit.some(row => normalize(sourceValue(row)) === normalize(value));
      return physical ? null : index;
    }).filter(index => index !== null));

    const candidateIdentity = row => rowIdentity(row) || rowKey(row);
    const candidateKey = row => `${normalizeRoute(rowLogicalFile(row))}\u0000${rowKey(row)}`;
    const keyGroups = new Map();
    if (!explicitMode) {
      for (const row of candidates) {
        const key = candidateKey(row);
        if (!rowKey(row)) continue;
        if (!keyGroups.has(key)) keyGroups.set(key, []);
        keyGroups.get(key).push(row);
      }
    }
    // Repeated keys without an explicit occurrence locator are ambiguous even
    // when their source text differs. Choosing one by API order would cross a
    // branch or owner; exact bindings remain allowed to carry those rows.
    const ambiguousKeys = [...keyGroups.values()].filter(group => group.length > 1);

    const used = new Set();
    let mapping = expected.map(() => null);
    if (!ambiguousKeys.length && !ambiguousFamilies.length) {
      mapping = expected.map((value, index) => {
        if (runtimeOccurrences.has(index) || !value) return null;
        const available = candidates.filter(row => !used.has(candidateIdentity(row)));
        const numeric = available.filter(row => terminalIndex(row) === index);
        if (numeric.length === 1) {
          const identity = candidateIdentity(numeric[0]);
          used.add(identity);
          return numeric[0];
        }
        const wanted = normalize(value);
        const matches = available.filter(row => normalize(sourceValue(row)) === wanted);
        if (matches.length === 1) {
          const identity = candidateIdentity(matches[0]);
          used.add(identity);
          return matches[0];
        }
        return null;
      });
    }

    // An explicit ordered binding is stronger than source text. This also
    // preserves duplicate source leaves whose exact API references are known.
    const nonEmptyIndexes = expected.map((value, index) =>
      value && !runtimeOccurrences.has(index) ? index : null).filter(index => index !== null);
    const explicitIds = new Set(explicit.map(candidateIdentity));
    const exactNumericMapping = nonEmptyIndexes.every(index => mapping[index]
      && terminalIndex(mapping[index]) === index
      && normalize(sourceValue(mapping[index])) === normalize(expected[index]));
    if (explicitMode && !exactNumericMapping && !ambiguousKeys.length && !explicitIds.has('')
        && explicit.length === nonEmptyIndexes.length && explicitIds.size === explicit.length) {
      mapping = expected.map(() => null);
      nonEmptyIndexes.forEach((index, position) => { mapping[index] = explicit[position]; });
    }

    const missing = mapping.map((row, index) => row || !expected[index] || runtimeOccurrences.has(index) ? null : index)
      .filter(index => index !== null);
    const duplicate = candidates.filter((row, index) => candidates
      .slice(0, index).some(other => sameRow(row, other, universe)));
    const ok = missing.length === 0 && !duplicate.length && !ambiguousKeys.length
      && !ambiguousFamilies.length && (!expected.length || mapping.length === expected.length);
    const diagnostics = [];
    if (missing.length) diagnostics.push({
      code: 'unresolved-owner-leaf',
      message: 'one or more direct slot leaves have no uniquely owned row',
      owner: rowKey(ownerRow), token: slotToken(slot), missing,
    });
    if (ambiguousKeys.length) diagnostics.push({
      code: 'ambiguous-owner-leaf',
      message: 'multiple candidate rows share one owner key without an exact occurrence binding',
      owner: rowKey(ownerRow), token: slotToken(slot),
      keys: ambiguousKeys.map(group => group.map(row => rowIdentity(row) || rowKey(row))),
    });
    if (ambiguousFamilies.length) diagnostics.push({
      code: 'ambiguous-owner-leaf',
      message: 'multiple candidate key families can satisfy this owner slot',
      owner: rowKey(ownerRow), token: slotToken(slot),
      families: ambiguousFamilies.map(([_family, group]) => group.map(row => rowIdentity(row) || rowKey(row))),
    });
    return {
      ok,
      owner: ownerRow,
      slot,
      rows: mapping.filter(Boolean),
      mapping,
      candidates,
      expected,
      validatedExplicitRows: explicit.slice(),
      runtimeOccurrences: [...runtimeOccurrences],
      diagnostics,
    };
  }

  function assignImmediateLeafRows(owner, slot, rows, options) {
    return assignLeafRows(owner, slot, rows, options);
  }

  /** Resolve every direct slot in an owner tree. Explicitly bound rows from
   * ancestors and sibling slots are carried as claims into descendant
   * prefix-discovery, preventing a row such as `complex.forward.0` from being
   * mistaken for a leaf of the nested `complex.forward` child body. */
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
    const assignments = [];
    const assignedRows = [];
    const visit = node => {
      for (const entry of node?.slots || []) {
        const unresolved = [...(entry.unresolvedRows || []), ...(entry.unresolvedChildren || [])];
        if (node?.unresolvedOwner || unresolved.length) {
          const references = unresolved.map(reference =>
            typeof reference === 'string' || typeof reference === 'number' ? trim(reference) : rowKey(rowLike(reference)));
          assignments.push({ node, entry, ok: false, owner: node.row, slot: entry.slot,
            rows: [], mapping: [], candidates: [], expected: [], diagnostics: [{
              code: 'ambiguous-owner-reference',
              message: node?.unresolvedOwner
                ? 'the owner does not resolve to one exact row'
                : 'an explicit owner reference does not resolve to one exact row',
              owner: rowKey(node.row), token: slotToken(entry.slot), references,
            }] });
          continue;
        }
        const own = new Set((entry.rows || []).map(row => rowIdentity(row) || rowKey(row)));
        const claimedRows = [...allExplicit, ...assignedRows]
          .filter(row => !own.has(rowIdentity(row) || rowKey(row)));
        // A binding with childBodies owns a nested template, not a direct
        // leaf occurrence. Do not ask the parent slot's composite expression
        // (for example `{and your {copies|clones}|}`) to resolve as a leaf;
        // recurse into the child owner instead.
        if ((entry.children || []).length && !(entry.rows || []).length) {
          assignments.push({
            node,
            entry,
            ok: true,
            owner: node.row,
            slot: entry.slot,
            rows: [],
            mapping: [],
            candidates: [],
            expected: [],
            diagnostics: [],
          });
          for (const child of entry.children || []) visit(child);
          continue;
        }
        const result = assignLeafRows(node.row, entry.slot, universe, {
          ...options,
          claimedRows,
          childBodies: (entry.children || []).map(child => child.row),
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
    rowKey,
    rowId,
    rowIdentity,
    sameRow,
    normalizeRoute,
    sameRoute,
    sameLogicalFile,
    templateBase,
    isTemplateRow,
    potentialUnmarkedRoot,
    rootTemplate,
    resolveRootReference,
    prefixOf,
    keyUnder,
    terminalIndex,
    buildOwnerTree,
    descendants,
    assignLeafRows,
    compactOwnedBy,
    assignImmediateLeafRows,
    assignOwnerTreeLeaves,
  };
});

// sorcery-paratranz-review:module=49-writeback
// Pure reverse mapping from an edited complete/template expression to
// occurrence-identified ParaTranz translation drafts.  This module deliberately
// performs no DOM, network, or userscript-manager operations.
(function installWriteback(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.writeback = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createWriteback(root) {
  'use strict';

  const core = root.SorceryParaTranz?.core || require('./15-core.js');
  const { parseBraceExpr, serializeBraceExpr, matchingBrace, braceGroups, sameLogicalFile,
    sameWritebackRow: sameRow, sourcePointer: rowPointer } = core;
  const ownerApi = root.SorceryParaTranz?.owner || require('./49-owner.js');
  const sentences = root.SorceryParaTranz?.sentences || require('./30-sentences.js');
  const { TOKEN_RE, TOKEN_ONE_RE, tokenList, hasCjkOutsideTokens, safeSourceExpression, TEMPLATE_SUFFIX_RE,
    splitAlternatives, alternativeRanges, choiceBounds, parseRowContext, templateAddress, addressContains } = sentences;

  const text = value => value == null ? '' : String(value);
  const trim = value => text(value).trim();
  // `∅` is a context-only spelling for an empty alternative.  Keep it out of
  // the fixed prose and leaf identity.  Do not strip a localized token label
  // such as `⟦法术:01⟧`: CJK (and any other text) inside an occurrence marker
  // is identity metadata, not translated prose.
  const normalizeEmptyMarkers = value => {
    const source = text(value);
    let output = '';
    let end = 0;
    for (const match of source.matchAll(TOKEN_RE)) {
      output += source.slice(end, match.index).replace(/∅/g, '');
      output += match[0];
      end = match.index + match[0].length;
    }
    return output + source.slice(end).replace(/∅/g, '');
  };
  const rowValue = (row, names) => {
    if (!row || typeof row !== 'object') return '';
    for (const name of names) if (row[name] != null) return row[name];
    return '';
  };
  const rowKey = row => core.rowIdentity(row).key;
  // Template rows own the fixed skeleton. They are never leaf targets: a
  // natural-language edit may update the root skeleton, while dynamic values
  // must be written only to occurrence-level leaf rows.
  const isTemplateRow = ownerApi.isTemplateRow;
  const rowFile = row => trim(rowValue(row, ['fileId', 'file_id', '__fileId', 'relative_path', 'relativePath', 'file', 'path', '__file']));
  const rowIndex = row => core.rowIdentity(row).index;
  const rowId = row => core.rowIdentity(row).id;
  const rowOriginal = row => trim(core.rowIdentity(row).original);
  const rowIdentity = row => core.rowIdentityKey(row, 'writeback');

  function diagnostics(code, message, extra = {}) {
    return { code, message, ...extra };
  }

  // A mapper can recurse through a child owner and then add direct leaves from
  // the same slot. Never repair an overlap by keeping the first update: that
  // silently drops a later occurrence and is exactly how a middle leaf used to
  // disappear while the following leaf was still submitted. Keep the mapper's
  // sentence/owner traversal order; physical row order is only an identity
  // component, not a writeback ordering rule.
  function finalizeUpdates(updates) {
    const output = [];
    const seen = new Set();
    for (const update of Array.isArray(updates) ? updates : []) {
      const identity = trim(update?.identity || rowIdentity(update?.row));
      if (!identity) {
        return { ok: false, updates: [], diagnostics: [diagnostics(
          'ambiguous', 'writeback update has no exact row occurrence identity',
        )] };
      }
      if (seen.has(identity)) {
        return { ok: false, updates: [], diagnostics: [diagnostics(
          'ambiguous', 'one exact row occurrence was mapped more than once', { identity },
        )] };
      }
      seen.add(identity);
      // makeUpdate already computes this value. Reattaching it here also
      // protects callers that provide a row-shaped update from losing identity
      // metadata before it reaches the serial submitter.
      output.push(update.identity === identity ? update : { ...update, identity });
    }
    return { ok: true, updates: output, diagnostics: [] };
  }

  function resultOk(updates, diagnosticsList = []) {
    if (diagnosticsList.length) return { ok: false, updates: [], diagnostics: diagnosticsList };
    const finalized = finalizeUpdates(updates);
    return { ok: finalized.ok, updates: finalized.updates, diagnostics: finalized.diagnostics };
  }

  function resultWithAssignmentChoices(updates, choices, diagnosticsList = []) {
    const result = resultOk(updates, diagnosticsList);
    result.assignmentChoices = Array.isArray(choices) ? choices : [];
    return result;
  }

  function tokenIdentityError(expected, actual) {
    // Occurrence-local refs can legitimately repeat a token spelling, so
    // conservation compares multiplicities rather than set membership.
    const counts = values => values.reduce((map, token) => {
      map.set(token, (map.get(token) || 0) + 1); return map;
    }, new Map());
    const expectedCounts = counts(expected);
    const actualCounts = counts(actual);
    const missing = [];
    const unknown = [];
    expectedCounts.forEach((count, token) => {
      const seen = actualCounts.get(token) || 0;
      for (let index = seen; index < count; index += 1) missing.push(token);
    });
    actualCounts.forEach((count, token) => {
      const wanted = expectedCounts.get(token) || 0;
      for (let index = wanted; index < count; index += 1) unknown.push(token);
    });
    return missing.length || unknown.length
      ? diagnostics('irreversible', 'template slot identities are missing, duplicated, or unknown', { missing, unknown })
      : null;
  }

  function assignmentFailure(groups, slots, assignment, extra, offset = 0, nested = false) {
    const choices = assignment.assignmentChoices || assignment.candidates || [];
    const locations = choices.filter(choice => choice.candidates?.length > 1).map(choice => {
      const group = groups[choice.groupIndex];
      const sources = choice.candidates.map(candidate => slots[candidate.slotIndex]?.expression || candidate.sourceText);
      return { start: offset + group.start, end: offset + group.end,
        message: `对应：${sources.join(' / ')}`,
        source: sources.join(' / ') };
    });
    return diagnostics(assignment.ambiguous ? 'ambiguous' : 'irreversible',
      assignment.ambiguous ? `${nested ? 'nested ' : ''}choice groups have multiple valid slot assignments`
        : `${nested ? 'nested ' : ''}choice groups do not match ${nested ? 'child' : 'slot'} structure`, {
        assignmentCandidates: assignment.candidates, assignmentChoices: choices,
        slotCandidates: assignment.slotCandidates || [], ...extra,
        ...(assignment.ambiguous ? { summary: `请确认 ${locations.length} 个槽位的对应关系`, locations } : {}),
      });
  }

  // A value-only AST shape.  Literal text is deliberately erased so changed
  // Chinese fixed text does not make an otherwise reversible slot ambiguous;
  // nesting, option count, emptiness, and option ordering remain
  // identity-bearing; legacy delimiter spelling is presentation metadata.
  function structuralShape(value) {
    const source = trim(value);
    // Whitespace in an admitted physical member is still literal payload.
    if (!source) return text(value) ? 'text' : 'empty';
    if (source === '∅') return 'empty';
    if (/^\{BuildingBlock:[^{}]+\}$/i.test(source)) return 'text';
    if (source[0] === '{') {
      const end = matchingBrace(source, 0);
      if (end === source.length - 1) {
        // Legacy double delimiters carry preview styling only. Their
        // option count, order, emptiness and nested topology are identical
        // to a normal choice and remain reversible in either spelling.
        return `choice(${splitAlternatives(source).map(structuralShape).join('|')})`;
      }
    }
    // Fixed prose is deliberately not part of the identity shape.  A
    // translated complete sentence may add, remove, or move punctuation and
    // connective words around a choice without changing which slot owns the
    // group.  Keep only nested choice/branch topology; retaining a `text`
    // marker for every prose run made otherwise valid Chinese templates fail
    // assignment as soon as one run was edited.
    const parts = [];
    const scan = braceGroups(source);
    for (const group of scan.groups) {
      if (!/^\{BuildingBlock:[^{}]+\}$/i.test(trim(group.value))) parts.push(structuralShape(group.value));
    }
    // A single choice with source fixed prose has the same topology after
    // that prose is absorbed into an existing Chinese leaf translation.
    return parts.length === 1 ? parts[0] : parts.length ? `sequence(${parts.sort().join(',')})` : 'text';
  }

  // A translated owner branch may retain an extra wrapper choice around a
  // child body, or combine a direct leaf with a nested child alternative.
  // Match the owner's dynamic topology anywhere in that branch while keeping
  // branch order and ownership intact. This is structural evidence only; row
  // identity is still resolved by the child mapper below.
  function structuralShapeContains(value, expectedShape) {
    if (structuralShape(value) === expectedShape) return true;
    // A plain fixed leaf is not evidence for an owner inside a larger
    // dynamic branch: every nested choice contains prose-shaped leaves.
    // Descending through a sibling sequence is also unsafe because an
    // unrelated slot can have the same arity. Only a single wrapper choice
    // may expose a child-owned subtree.
    if (expectedShape === 'text' || expectedShape === 'empty'
      || structuralShape(value).startsWith('sequence(')) return false;
    for (const group of braceGroups(value).groups) {
      if (structuralShape(group.value) === expectedShape) return true;
      for (const branch of alternativeRanges(group.value)) {
        if (structuralShapeContains(branch.value, expectedShape)) return true;
      }
    }
    return false;
  }

  function structuralOwnerValue(value, expectedSource) {
    const expected = structuralShape(expectedSource);
    if (structuralShape(value) === expected) return value;
    for (const group of braceGroups(value).groups) {
      for (const branch of alternativeRanges(group.value)) {
        if (structuralShape(branch.value) === expected) return branch.value;
        const nested = structuralOwnerValue(branch.value, expectedSource);
        if (nested != null) return nested;
      }
    }
    return null;
  }

  // Diagnostics compare only dynamic choices. Prose can change freely, and
  // direct slots can move; alternatives and their owning branch stay intact.
  // Compare every sibling, rather than reporting only the first failed mapper.
  function structureLocations(expectedGroups, input) {
    const locations = [];
    const add = (actual, message, source = '') => locations.push({
      start: actual.start, end: Math.max(actual.start + 1, actual.end), message, source,
    });
    const groupAt = (group, offset) => ({ ...group, start: offset + group.start, end: offset + group.end });
    const compareSequence = (sources, actuals, owner) => {
      const pendingSources = sources.slice();
      const pendingActuals = actuals.slice();
      // Remove all exact shapes first. This admits translated slot reordering
      // without guessing identities from ordinal or from translated prose.
      for (let index = pendingActuals.length - 1; index >= 0; index -= 1) {
        const match = pendingSources.findIndex(source => structuralShape(source.value) === structuralShape(pendingActuals[index].value));
        if (match >= 0) { pendingSources.splice(match, 1); pendingActuals.splice(index, 1); }
      }
      // Choose a closer topology only when both sides have a unique match.
      // This is explanatory pairing, never a writeback identity assignment.
      const inventory = value => {
        const counts = new Map();
        const visit = expression => braceGroups(expression).groups.forEach(group => {
          const branches = alternativeRanges(group.value);
          const key = `arity:${branches.length}`;
          counts.set(key, (counts.get(key) || 0) + 1);
          branches.forEach(branch => visit(branch.value));
        });
        visit(value);
        return counts;
      };
      const distance = (source, actual) => {
        const left = inventory(source.value), right = inventory(actual.value);
        return [...new Set([...left.keys(), ...right.keys()])].reduce((sum, key) =>
          sum + Math.abs((left.get(key) || 0) - (right.get(key) || 0)), 0);
      };
      let progressed = true;
      while (progressed && pendingSources.length && pendingActuals.length) {
        progressed = false;
        for (let index = 0; index < pendingActuals.length; index += 1) {
          const actual = pendingActuals[index];
          const scores = pendingSources.map(source => distance(source, actual));
          const best = Math.min(...scores);
          const matches = scores.flatMap((score, sourceIndex) => score === best ? [sourceIndex] : []);
          if (matches.length !== 1) continue;
          const sourceIndex = matches[0], source = pendingSources[sourceIndex];
          const reverseScores = pendingActuals.map(candidate => distance(source, candidate));
          if (reverseScores.filter(score => score === Math.min(...reverseScores)).length !== 1
              || reverseScores[index] !== Math.min(...reverseScores)) continue;
          compareChoice(source, actual);
          pendingSources.splice(sourceIndex, 1); pendingActuals.splice(index, 1);
          progressed = true; break;
        }
      }
      if (pendingActuals.length && pendingSources.length) {
        const counts = [...new Set(pendingSources.map(source => splitAlternatives(source.value).length))];
        pendingActuals.forEach(actual => add(actual,
          `槽位不匹配：译文 ${splitAlternatives(actual.value).length} 个选项；原文候选 ${counts.join(' / ')}`,
          pendingSources.map(source => source.value).join(' / ')));
        if (pendingActuals.length === pendingSources.length) return;
      } else pendingActuals.forEach(actual => add(actual, '多余槽位'));
      if (pendingSources.length > pendingActuals.length) {
        const count = pendingSources.length - pendingActuals.length;
        add(owner, `缺少槽位 × ${count}`,
          pendingSources.map(source => source.value).join(' / '));
      }
    };
    const compareChoice = (source, actual) => {
      const sources = alternativeRanges(source.value);
      const actuals = alternativeRanges(actual.value);
      if (sources.length !== actuals.length) {
        add(actual, `选项：原文 ${sources.length}，译文 ${actuals.length}`, source.value);
        return;
      }
      for (let index = 0; index < sources.length; index += 1) {
        const expected = sources[index];
        const branch = actuals[index];
        const range = { start: actual.start + branch.start, end: actual.start + branch.end };
        if (!trim(expected.value) !== !trim(branch.value)) {
          add(range, !trim(expected.value) ? `选项 ${index + 1}：应为空`
            : `选项 ${index + 1}：不能留空`, expected.value);
          Object.assign(locations[locations.length - 1], {
            sourceOptionCount: sources.length, targetOptionCount: actuals.length,
            sourceEmptyCount: sources.filter(option => !trim(option.value)).length,
            targetEmptyCount: actuals.filter(option => !trim(option.value)).length,
            choiceRange: { start: actual.start, end: actual.end },
          });
          continue;
        }
        compareSequence(braceGroups(expected.value).groups,
          braceGroups(branch.value).groups.map(group => groupAt(group, range.start)), range);
      }
    };
    compareSequence(expectedGroups, braceGroups(input).groups, { start: 0, end: input.length });
    return locations.sort((a, b) => a.start - b.start || a.end - b.end);
  }

  function locateDiagnostics(result, sentence, input, originalInput) {
    if (result.ok || !result.diagnostics?.length) return result;
    const structural = result.diagnostics.find(item => item.code !== 'ambiguous'
      && /choice groups.*structure|unbalanced braces|retain one balanced choice/i.test(item.message));
    if (structural) {
      const slots = slotsOf(sentence).filter(slot => braceGroups(slot.expression || slot.targetExpression).groups.length);
      const locations = structureLocations(slots.map(slot => ({ value: slot.expression || slot.targetExpression })), input);
      if (locations.length) {
        structural.locations = locations;
        structural.summary = `结构错误 · ${locations.length} 处`;
      }
    }
    // ∅ is removed from the parser input, but UI offsets refer to the user's
    // untouched draft. Preserve UTF-16 offsets, including repeated fragments.
    const offsets = [];
    let normalizedIndex = 0;
    for (let index = 0; index < originalInput.length; index += 1) {
      if (originalInput[index] === input[normalizedIndex]) offsets[normalizedIndex++] = index;
    }
    offsets[input.length] = originalInput.length;
    result.diagnostics.forEach(item => {
      item.inputText = originalInput;
      if (item.locations) item.locations = item.locations.map(location => {
        const start = offsets[location.start] ?? originalInput.length;
        const end = offsets[Math.min(location.end, input.length)] ?? originalInput.length;
        return { ...location, start, end, text: originalInput.slice(start, end) };
      });
    });
    return result;
  }

  function normalizedText(value) {
    return trim(value).replace(/\s+/g, ' ').toLocaleLowerCase();
  }

  // Only source-proven layout outside an exact bound leaf belongs to the
  // renderer. Never trim arbitrary prose or tags from a row's translation.
  function leafLayout(value, row) {
    const source = trim(value);
    const original = trim(rowValue(row, ['original', 'source']));
    if (!original) return null;
    const start = source.indexOf(original);
    if (start < 0 || source.indexOf(original, start + original.length) >= 0) return null;
    const prefix = source.slice(0, start);
    const suffix = source.slice(start + original.length);
    const layout = /^(?:\s|<br\s*\/?>)*$/i;
    return layout.test(prefix) && layout.test(suffix) ? { prefix, suffix } : null;
  }

  function ownedLeafMapping(owner, slot, allRows, assignedRows, lookup = null) {
    if (!ownerApi || typeof ownerApi.assignLeafRows !== 'function') return null;
    const hasBoundRows = Array.isArray(slot?.rows) && slot.rows.length > 0;
    // The owner proof declares the whole source expression, including layout
    // outside a bound leaf. Stripping <br> here changes that declaration and
    // invalidates legacy ownership even for an exact canonical binding.
    const expression = slot.expression;
    const compactResult = result => {
      if (!result?.ok) return null;
      const expected = Array.isArray(result.expected) ? result.expected
        : splitAlternatives(expression).map(value => trim(value));
      const mapping = Array.isArray(result.mapping) ? result.mapping : [];
      const compact = mapping.filter((_row, index) => trim(expected[index]) && expected[index] !== '∅');
      const expectedCount = expected.filter(value => trim(value) && value !== '∅').length;
      const positions = expected.flatMap((value, index) => trim(value) && value !== '∅' ? [index] : []);
      const runtime = new Set(result.runtimeOccurrences || []);
      if (compact.length === expectedCount && compact.every((row, index) => row || runtime.has(positions[index]))) return compact;
      const validated = (result.validatedExplicitRows || []).filter(row => row && !isTemplateRow(row)
        && trim(rowValue(row, ['original', 'source'])) && rowIdentity(row));
      const validatedIds = new Set(validated.map(rowIdentity));
      if (validated.length === expectedCount && validatedIds.size === expectedCount) return validated;
      return expectedCount === 0 ? [] : null;
    };
    const ownerOptions = {
      childBodies: [], claimedRows: [...assignedRows.keys()],
    };
    // Bound rows already carry occurrence identity discovered by sentence
    // reconstruction. Resolve them through the shared identity index, then
    // require the owner helper to validate the canonical rows before returning
    // them.  A failed validation is deliberately represented by [] (truthy),
    // so callers cannot fall through to an unsafe raw full-file expansion.
    if (hasBoundRows && lookup?.resolveAll) {
      const bound = [];
      const identities = new Set();
      for (const reference of slot.rows) {
        const matches = lookup.resolveAll(reference);
        if (matches.length !== 1) return [];
        const row = matches[0];
        const identity = rowIdentity(row);
        if (!identity || identities.has(identity)) return [];
        identities.add(identity);
        bound.push(row);
      }
      const result = ownerApi.assignLeafRows(owner, { ...slot, rows: bound, expression }, allRows, {
        ...ownerOptions, resolvedExplicitRows: bound,
      });
      const mapped = compactResult(result);
      return mapped || [];
    }
    const result = ownerApi.assignLeafRows(owner, { ...slot, expression }, allRows, ownerOptions);
    const mapped = compactResult(result);
    if (mapped) return mapped;
    // Explicit rows must never be reinterpreted by resolveRows after the owner
    // proof failed; that path is only for legacy slots without a bound list.
    return hasBoundRows || slot.__explicitOwnerMetadata ? [] : null;
  }

  function leafDraftValue(slot, row, value) {
    const sources = leafVariants(slot.expression).filter(source => leafLayout(source, row));
    if (sources.length !== 1) return text(value);
    const { prefix, suffix } = leafLayout(sources[0], row);
    const edited = text(value);
    if (!edited.startsWith(prefix) || !edited.endsWith(suffix)
        || edited.length < prefix.length + suffix.length) return null;
    return edited.slice(prefix.length, suffix ? -suffix.length : undefined);
  }

  // Split only at layout owned by the source branch. Multiple possible
  // partitions (including adjacent rows without a delimiter) remain read-only.
  function splitLiteralBranch(branch, actual) {
    const segments = branch.segments;
    const gaps = segments.map((segment, index) => branch.source.slice(index ? segments[index - 1].end : 0, segment.start));
    gaps.push(branch.source.slice(segments.at(-1).end));
    const previous = segments.map(segment => findExistingTranslation(segment.row) || text(rowValue(segment.row, ['original', 'source'])));
    const render = values => values.map((value, index) => gaps[index] + value).join('') + gaps.at(-1);
    if (render(previous) === actual) return previous;
    if (!actual.startsWith(gaps[0]) || !actual.endsWith(gaps.at(-1))) return null;
    const end = actual.length - gaps.at(-1).length;
    const candidates = [];
    const visit = (index, cursor, values) => {
      if (candidates.length > 1) return;
      if (index === segments.length - 1) {
        const value = actual.slice(cursor, end);
        if (trim(value)) candidates.push([...values, value]);
        return;
      }
      const gap = gaps[index + 1];
      if (!gap) return;
      for (let position = actual.indexOf(gap, cursor); position >= 0 && position <= end; position = actual.indexOf(gap, position + 1)) {
        const value = actual.slice(cursor, position);
        if (trim(value)) visit(index + 1, position + gap.length, [...values, value]);
        if (candidates.length > 1) return;
      }
    };
    visit(0, gaps[0].length, []);
    return candidates.length === 1 ? candidates[0] : null;
  }

  function mapLiteralBranchSlot(owner, slot, allRows, actual, assignedRows, editedValues, options = {}, ownerPath = 'root') {
    const fail = () => resultOk([], [diagnostics('irreversible', 'multiliteral branch layout or exact occurrence mapping changed', { token: slot.token })]);
    let source; let target; let previousTarget;
    try {
      source = parseBraceExpr(slot.expression);
      target = parseBraceExpr(actual);
      previousTarget = parseBraceExpr(slot.targetExpression);
    } catch (_) { return fail(); }
    const branches = slot.binding.literalBranches;
    const lookup = options.__rowLookup || buildRowLookup(allRows);
    const owned = [];
    for (const reference of slot.rows || []) {
      const matches = lookup.resolveAll(reference);
      if (matches.length !== 1) return fail();
      const row = matches[0];
      const proof = ownerApi?.assignLeafRows(owner, { ...slot, expression: rowOriginal(row), rows: [row] }, allRows, {
        childBodies: [], claimedRows: [...assignedRows.keys()], resolvedExplicitRows: [row],
      });
      if (!proof?.ok) return fail();
      owned.push(row);
    }
    const updates = [];
    const claimed = new Set();
    let occurrence = 0;
    const editedLeaf = value => {
      const replacement = Array.isArray(editedValues) ? text(editedValues[occurrence]) : '';
      occurrence += 1;
      if (!trim(replacement)) return value;
      const scan = braceGroups(replacement);
      return scan.unbalanced || scan.groups.length || tokenList(replacement).length ? null : replacement;
    };
    const add = (member, value, unchanged = false) => {
      // Resolve only an already admitted occurrence, with no fallback to a
      // same-text or same-key row in the surrounding file universe.
      const matches = lookup.resolveAll(member);
      if (matches.length !== 1 || !slot.rows.some(row => sameRow(row, member)) || isTemplateRow(member)) return false;
      const row = matches[0];
      const pointer = item => item.__ptContext?.sourcePointer || contextOf(item).sourcePointer || '';
      if (rowFile(row) !== rowFile(member) || rowKey(row) !== rowKey(member)
          || text(rowValue(row, ['original', 'source'])) !== text(rowValue(member, ['original', 'source']))
          || pointer(row) !== pointer(member)) return false;
      const identity = rowIdentity(row);
      if (!identity || claimed.has(identity) || assignedRows.has(identity)) return false;
      claimed.add(identity);
      updates.push(makeUpdate(row, unchanged ? text(rowValue(row, ['translation', 'translated', 'target'])) : value));
      return true;
    };
    const samePath = (left, right) => left.length === right.length && left.every((part, index) => part === right[index]);
    let childFailure;
    const visit = (left, right, path = []) => {
      if (!right || left.type !== right.type) return false;
      const previous = path.reduce((node, part) => node?.[part], previousTarget);
      const children = (slot.childBodies || []).filter(child => {
        const childPath = slot.binding.childBodyPaths?.get(child);
        // Only an admitted complete child subtree has a flow path. AST array
        // windows with an empty path cannot be reverse-mapped as whole slots.
        return childPath?.length && samePath(childPath, path);
      });
      if (children.length) {
        if (children.length !== 1 || lookup.resolveAll(children[0]).length !== 1) return false;
        const child = children[0];
        if (serializeBraceExpr(parseBraceExpr(childExpandedSource(child))) !== serializeBraceExpr(left)) return false;
        const mapped = mapChildBody(child, serializeBraceExpr(right), allRows, assignedRows, 0,
          { ...options, __currentText: previous?.type === left.type ? serializeBraceExpr(previous) : undefined },
          ownerPath + '/child:' + slot.childBodies.indexOf(child));
        if (!mapped.ok) {
          childFailure = mapped;
          return false;
        }
        updates.push(...mapped.updates);
        return true;
      }
      const branch = branches.find(item => samePath(item.path, path));
      if (branch) {
        if ((left.type !== 'text' && (left.type !== 'sequence' || left.children.some(node => node.type !== 'text')
            || right.children.some(node => node.type !== 'text'))) || serializeBraceExpr(left) !== branch.source) return false;
        const edited = editedLeaf(serializeBraceExpr(right));
        const values = edited === null ? null : splitLiteralBranch(branch, edited);
        const displayed = previous?.type === left.type ? splitLiteralBranch(branch, serializeBraceExpr(previous)) : null;
        return !!values && branch.segments.every((segment, index) =>
          add(segment.row, values[index], displayed && values[index] === displayed[index]));
      }
      if (left.type === 'sequence' && left.children.every(node => node.type === 'text')
          && !branches.some(branch => branch.path.length > path.length
            && path.every((part, index) => branch.path[index] === part))) {
        if (right.children.some(node => node.type !== 'text')) return false;
        const original = serializeBraceExpr(left);
        const edited = serializeBraceExpr(right);
        if (!trim(original) || trim(original) === '∅') return !trim(edited) || trim(edited) === '∅';
        const matches = owned.filter(row => leafLayout(original, row));
        const row = matches.length === 1 ? matches[0] : null;
        const targetValue = editedLeaf(edited);
        if (!row) return false;
        const value = targetValue === null ? null : leafDraftValue(slot, row, targetValue);
        return value !== null && add(row, value);
      }
      const field = left.type === 'sequence' ? 'children' : 'options';
      if (!Array.isArray(left[field]) || left[field].length !== right[field]?.length) return false;
      return left[field].every((child, index) => visit(child, right[field][index], [...path, field, index]));
    };
    if (!visit(source, target)) return childFailure || fail();
    for (const identity of claimed) assignedRows.set(identity, slot.token);
    return resultOk(updates);
  }

  function leafVariants(value) {
    const source = trim(value);
    if (!source) return [];
    const scan = braceGroups(source);
    if (!scan.groups.length) return [source];
    const variants = [];
    const add = item => {
      const candidate = trim(item);
      if (candidate && !variants.includes(candidate)) variants.push(candidate);
    };
    for (const group of scan.groups) {
      for (const alternative of splitAlternatives(group.value)) {
        const nested = leafVariants(alternative);
        nested.forEach(add);
      }
    }
    // Preserve plain text around nested choices, e.g. `raises the sword ...`.
    if (scan.groups.length === 1) {
      const outside = `${source.slice(0, scan.groups[0].start)}${source.slice(scan.groups[0].end)}`;
      if (trim(outside)) add(outside);
    }
    return variants;
  }

  // The owner helper resolves one-level choices by their direct alternatives.
  // A slot can also contain choices inside its alternatives (for example an
  // outer six-way line whose branches each contain another choice). In that
  // shape the direct owner contract does not describe the flattened leaf
  // occurrences, so using it produces a sparse mapping and rejects a valid
  // complete sentence. Keep nested slots on the occurrence resolver, which
  // preserves their full source order and explicit row identities.
  function hasNestedChoice(value) {
    return braceGroups(value).groups.some(group =>
      braceGroups(group.value.slice(1, -1)).groups.length > 0);
  }

  function choiceLeaves(value) {
    // Structure selects occurrences; draft leaf bytes remain untouched.
    const source = text(value);
    const groups = braceGroups(source).groups.filter(group => !/^\{BuildingBlock:[^{}]+\}$/i.test(trim(group.value)));
    if (!groups.length) return source ? [source] : [];
    const leaves = [];
    for (const group of groups) {
      const nested = { groups: braceGroups(group.value.slice(1, -1)).groups
        .filter(item => !/^\{BuildingBlock:[^{}]+\}$/i.test(trim(item.value))) };
      if (nested.groups.length) nested.groups.forEach(item => leaves.push(...choiceLeaves(item.value)));
      else splitAlternatives(group.value).forEach(item => {
        const leaf = text(item);
        // `∅` is the source-side spelling of an empty alternative.  It is a
        // structural marker, not a translatable occurrence.
        if (leaf && trim(leaf) !== '∅') leaves.push(leaf);
      });
    }
    return leaves;
  }

  function contextOf(sentence) {
    const row = sentence?.row || sentence;
    const currentSource = trim(rowValue(row, ['original', 'source']))
      || trim(sentence?.source || sentence?.fullSentence);
    const raw = rowValue(row, ['context', 'rowContext']);
    const rawOverride = !raw && sentence !== row && typeof sentence?.context === 'string' && sentence.context;
    const structured = (sentence?.context && typeof sentence.context === 'object' && sentence.context)
      || (raw && typeof raw === 'object' && raw)
      || (!raw && !rawOverride && row?.__ptContext);
    const context = structured || parseRowContext(rawOverride ? { ...row, context: rawOverride } : row);
    const normalizeSlot = slot => {
      if (!slot || typeof slot !== 'object') return slot;
      const token = trim(rowValue(slot, ['token', 'slotToken', 'slot_token']));
      const hasExplicitSource = Object.prototype.hasOwnProperty.call(slot, 'sourceExpression')
        || Object.prototype.hasOwnProperty.call(slot, 'source_expression');
      const candidates = ['sourceExpression', 'source_expression', 'expression', 'source']
        .map(name => slot[name])
        .filter(value => value !== null && value !== undefined && trim(value) !== '')
        .map(normalizeEmptyMarkers)
        .filter(value => trim(value) !== '');
      const safe = candidates.find(value => !hasCjkOutsideTokens(value)) || '';
      // A few legacy UI projections expose only the translated fixed value in
      // `expression`, alongside an identical `targetExpression`.  It is not a
      // source expression to reverse-map, so keep it as target-only metadata;
      // an explicit sourceExpression remains fail-closed even in that shape.
      const targetOnly = !hasExplicitSource && Object.prototype.hasOwnProperty.call(slot, 'targetExpression')
        && candidates.length === 1 && trim(slot.expression) === trim(slot.targetExpression)
        && hasCjkOutsideTokens(candidates[0]);
      const unsafe = candidates.length > 0 && !safe && !targetOnly;
      // `targetExpression` is already the translated side and may (and often
      // should) contain Chinese.  Only source-side expression fields are
      // sanitized here.
      return {
        ...slot,
        ...(token ? { token } : {}),
        expression: safe,
        ...(['sourceExpression', 'source_expression', 'expression', 'source'].some(name => trim(slot[name]) === '∅')
          ? { __emptySource: true } : {}),
        ...(Object.prototype.hasOwnProperty.call(slot, 'sourceExpression')
          || Object.prototype.hasOwnProperty.call(slot, 'source_expression')
          ? { sourceExpression: safe } : {}),
        ...(unsafe ? { __unsafeSourceExpression: true } : {}),
      };
    };
    // The shared parser leaves rejected source-side text in targetSlots for
    // display. It must never authorize a complete-sentence writeback.
    const slots = (context.slots || []).map(slot => !structured && slot.expression === ''
      ? { ...slot, __emptySource: true } : normalizeSlot(slot));
    const unsafeSlotTokens = [...(context.unsafeSlotTokens || []),
      ...(structured ? [] : (context.targetSlots || []).map(slot => slot.token)),
      ...slots.filter(slot => slot?.__unsafeSourceExpression).map(slot => slot.token)].filter(Boolean);
    return {
      ...context,
      slots,
      sourceExpression: safeSourceExpression(normalizeEmptyMarkers(context.sourceExpression), currentSource),
      fullSentence: safeSourceExpression(normalizeEmptyMarkers(context.fullSentence), currentSource),
      ...(unsafeSlotTokens.length ? { unsafeSlotTokens: [...new Set(unsafeSlotTokens)] } : {}),
    };
  }

  // A sentence reconstructed from a file-wide index contains cloned row
  // objects. Resolving each clone with universe.find(sameRow) is quadratic in
  // large files when every slot repeats it. Keep duplicate buckets in source
  // order, then retain sameRow as the final authority for route/occurrence
  // identity and ambiguity semantics.
  const rowLookupCache = new WeakMap();

  function buildRowLookup(rows) {
    const universe = Array.isArray(rows) ? rows : [];
    const cached = rowLookupCache.get(universe);
    if (cached && cached.snapshot.length === universe.length) {
      let index = 0;
      while (index < universe.length && cached.snapshot[index] === universe[index]) index += 1;
      if (index === universe.length) return cached.lookup;
    }
    const byId = new Map();
    const byKey = new Map();
    const byKeyIndex = new Map();
    const resolved = new WeakMap();
    const add = (map, key, row) => {
      if (!key) return;
      const bucket = map.get(key);
      if (bucket) bucket.push(row);
      else map.set(key, [row]);
    };
    for (const row of universe) {
      const { id, key, index } = core.rowIdentity(row);
      add(byId, id, row);
      add(byKey, key, row);
      if (key && index !== null) add(byKeyIndex, `${key}\u0000${index}`, row);
    }
    const candidatesFor = row => {
      const id = rowId(row);
      if (id) return byId.get(id) || [];
      const key = rowKey(row);
      const index = rowIndex(row);
      return key && index !== null ? byKeyIndex.get(`${key}\u0000${index}`) || []
        : key ? byKey.get(key) || [] : [];
    };
    const resolveAll = row => {
      if (!row || typeof row !== 'object') return [];
      const cached = resolved.get(row);
      if (cached) return cached;
      const matches = candidatesFor(row).filter(candidate => sameRow(candidate, row));
      resolved.set(row, matches);
      return matches;
    };
    const lookup = {
      universe,
      resolveAll,
      resolveReference(reference) {
        const needle = trim(reference);
        return [...new Set([...(byKey.get(needle) || []), ...(byId.get(needle) || [])])];
      },
      resolveMetadata(reference) {
        const key = rowKey(reference);
        if (!key) return [];
        return (byKey.get(key) || []).filter(row => {
          if (!sameLogicalFile(row, reference) || rowOriginal(row) !== rowOriginal(reference)) return false;
          if (rowId(reference) && rowId(row) !== rowId(reference)) return false;
          if (rowIndex(reference) !== null && rowIndex(row) !== rowIndex(reference)) return false;
          const pointer = rowPointer(reference), actual = rowPointer(row);
          return !pointer || !actual || pointer === actual
            || (isTemplateRow(row) && pointer.startsWith(`${actual}/`));
        });
      },
      resolve(row) {
        const matches = resolveAll(row);
        return matches.length ? matches[0] : null;
      },
    };
    rowLookupCache.set(universe, { snapshot: universe.slice(), lookup });
    return lookup;
  }

  function sentenceRows(sentence, rows, lookup = null) {
    const members = Array.isArray(sentence?.rows) ? sentence.rows : [];
    const universe = Array.isArray(rows) ? rows : [];
    if (!members.length) return universe;
    const resolver = lookup || buildRowLookup(universe);
    return members.map(member => resolver.resolve(member) || member);
  }

  function templateRowFor(sentence, rows, lookup = null) {
    const resolver = lookup || buildRowLookup(rows);
    const universe = sentenceRows(sentence, rows, resolver);
    // A selected leaf can refer to a root, but only the root owns the skeleton.
    const sourceHint = trim(contextOf(sentence).sourceExpression || sentence?.source
      || sentence?.fullSentence || '');
    const canOwnSkeleton = candidate => {
      if (isTemplateRow(candidate)) return true;
      const original = trim(rowValue(candidate, ['original', 'source']));
      if (!original || (sourceHint && original !== sourceHint)) return false;
      const tokens = tokenList(original);
      if (!tokens.length) return false;
      return tokens.length > 1 || original.replace(tokens[0], '').trim() !== '';
    };
    const explicitReferences = [sentence?.row, sentence?.templateRow, sentence?.rootRow,
      sentence?.ownerRow, sentence?.root, sentence?.templateOwner].filter(Boolean);
    // A UI click may carry the selected leaf as `sentence.row`.  Keep that
    // occurrence out of the explicit owner set; a marked/structured root in
    // the same sentence must still be considered below.
    const scopeRows = explicitReferences.filter(reference => typeof reference === 'object').concat(universe);
    const scopes = scopeRows.filter(row => rowFile(row) || core.rowIdentity(row).route);
    const explicit = [];
    for (const reference of explicitReferences) {
      if (typeof reference === 'object') {
        const candidate = resolver.resolve(reference) || reference;
        if (canOwnSkeleton(candidate)) explicit.push(candidate);
        continue;
      }
      // Explicit owner keys refer to the loaded file, not just the leaves
      // visible in the current sentence. Retain route and cardinality checks:
      // equal keys in another file or another occurrence cannot become owners.
      const candidates = resolver.resolveReference(reference).filter(candidate => canOwnSkeleton(candidate)
        && (!scopes.length || scopes.some(scope => sameLogicalFile(candidate, scope))));
      if (candidates.length !== 1) return null;
      explicit.push(candidates[0]);
    }
    const distinctExplicit = explicit.filter((row, index) => explicit.findIndex(item => sameRow(item, row)) === index);
    if (distinctExplicit.length > 1) return null;
    if (distinctExplicit.length === 1) {
      const candidate = distinctExplicit[0];
      return canOwnSkeleton(candidate) ? candidate : null;
    }
    const marked = universe.filter(row => isTemplateRow(row));
    if (marked.length > 1) return null;
    if (marked.length === 1) return marked[0];

    // An unmarked root needs an explicit row reference and the exact source skeleton.
    const selected = sentence?.row;
    if (!selected) return null;
    const selectedRow = (lookup || buildRowLookup(universe)).resolve(selected) || selected;
    const context = contextOf(sentence);
    const source = trim(context.sourceExpression || sentence?.source || sentence?.fullSentence
      || rowValue(selectedRow, ['original', 'source']));
    const original = trim(rowValue(selectedRow, ['original', 'source']));
    if (!source || !original || original !== source || !canOwnSkeleton(selectedRow)) return null;
    return selectedRow;
  }

  function firstValue(item, names) {
    if (!item || typeof item !== 'object') return '';
    for (const name of names) {
      if (item[name] !== undefined && item[name] !== null && trim(item[name])) return trim(item[name]);
    }
    return '';
  }

  function ownerPathOf(item, fallback = 'root') {
    const explicit = firstValue(item, ['ownerPath', 'owner_path', 'ownerScope', 'owner_scope', 'pathHint']);
    return explicit || fallback;
  }

  function humanSlotLabel(token, index = 0) {
    let value = trim(token).replace(/^⟦|⟧$/g, '').replace(/:\d+$/, '');
    value = value.replace(/([a-z\d])([A-Z])/g, '$1 $2')
      .replace(/([A-Z]+)([A-Z][a-z])/g, '$1 $2')
      .replace(/[_.:\/-]+/g, ' ')
      .replace(/\s+/g, ' ')
      .trim();
    return value || `槽位 ${index + 1}`;
  }

  function displayText(value) {
    const leaves = choiceLeaves(value);
    if (!leaves.length) return '空分支';
    return leaves.join(' / ');
  }

  function slotRefOf(slot, index = 0, parentPath = 'root') {
    const explicit = firstValue(slot, ['slotRef', 'slot_ref', 'ref', 'ownerRef', 'owner_ref']);
    if (explicit) return explicit;
    return `slot:${ownerPathOf(slot, parentPath)}:${index}`;
  }

  function uniqueSlotRefs(slots, parentPath = 'root') {
    const seen = new Map();
    return slots.map((slot, index) => {
      const base = slotRefOf(slot, index, parentPath);
      const count = seen.get(base) || 0;
      seen.set(base, count + 1);
      return count ? `${base}:${count}` : base;
    });
  }

  function assignmentChoiceForGroup(group, groupIndex, slots, slotIndices, input, parentPath = 'root') {
    const raw = group?.value || '';
    const refs = uniqueSlotRefs(slots, parentPath);
    const candidates = (Array.isArray(slotIndices) ? slotIndices : []).map(slotIndex => {
      const slot = slots[slotIndex];
      const slotRef = refs[slotIndex] || slotRefOf(slot, slotIndex, parentPath);
      const ownerPath = ownerPathOf(slot, `${parentPath}/slot:${slotIndex}`);
      // Keep identity-bearing data together.  The UI may display only the
      // labels, but writeback and diagnostics must retain the distinction
      // between a slot occurrence, its choice group, and the leaf rows owned
      // by that slot.  In particular, a nested branch is one parent group;
      // its child leaves belong to nestedOwner and must not be flattened into
      // the parent's occurrence list.
      const expression = slot?.expression || slot?.targetExpression || raw;
      const expected = splitAlternatives(expression);
      const leafOccurrences = expected.map((value, occurrence) => ({
        occurrence,
        value: trim(value),
        empty: trim(value) === '' || trim(value) === '∅',
        nested: braceGroups(value).groups.length > 0,
      }));
      return {
        token: slot?.token || '',
        slotIndex,
        slotRef,
        candidateRef: `candidate:${groupIndex}:${slotIndex}`,
        displayText: displayText(slot?.targetExpression || slot?.expression || raw),
        sourceText: displayText(slot?.expression || ''),
        leafCount: leafOccurrences.length,
        parentPath,
        slotLabel: humanSlotLabel(slot?.token, slotIndex),
        ownerPath,
        slotIdentity: {
          slotRef,
          token: slot?.token || '',
          sourceIndex: slot?.sourceIndex ?? slotIndex,
          ownerPath,
        },
        choiceGroupIdentity: `group:${parentPath}:${groupIndex}`,
        leafOccurrences,
        nestedOwner: slot?.childBodies?.length ? {
          ownerPath: `${ownerPath}/nested`,
          childCount: slot.childBodies.length,
          children: slot.childBodies.map((child, childIndex) => ({
            childIndex,
            identity: rowIdentity(child),
            key: rowKey(child),
            sourceText: displayText(child.original || child.source || ''),
            targetText: displayText(child.translation || child.translated || ''),
          })),
        } : null,
      };
    });
    return {
      groupIndex, parentPath,
      raw,
      displayText: displayText(raw),
      ownerPath: `${parentPath}/group:${groupIndex}`,
      choiceGroupIdentity: `group:${parentPath}:${groupIndex}`,
      candidates,
    };
  }

  // Slot-centric projection used by callers that need an independent
  // candidate set for every template slot.  The historical group-centric
  // `assignmentChoices` shape remains for UI compatibility; this projection
  // prevents consumers from inferring slot identity from group count/order.
  function slotCandidateSets(groups, slots, choiceMatrix, parentPath = 'root') {
    return (Array.isArray(slots) ? slots : []).map((slot, slotIndex) => {
      const candidates = [];
      (Array.isArray(choiceMatrix) ? choiceMatrix : []).forEach((choice, groupIndex) => {
        if (!choice?.candidates?.some(candidate => candidate.slotIndex === slotIndex)) return;
        const candidate = choice.candidates.find(item => item.slotIndex === slotIndex);
        candidates.push({
          groupIndex,
          choiceGroupIdentity: choice.choiceGroupIdentity || `group:${parentPath}:${groupIndex}`,
          candidateRef: candidate.candidateRef,
          slotRef: candidate.slotRef,
          token: candidate.token,
          leafOccurrences: candidate.leafOccurrences || [],
          nestedOwner: candidate.nestedOwner || null,
        });
      });
      return {
        slotIndex,
        token: slot?.token || '',
        slotRef: slotRefOf(slot, slotIndex, parentPath),
        ownerPath: ownerPathOf(slot, `${parentPath}/slot:${slotIndex}`),
        candidates,
      };
    });
  }

  function slotsOf(sentence, parentPath = 'root') {
    const context = contextOf(sentence);
    // API sentence models may carry the authoritative slot list on
    // `slotBindings` while the compact context projection omits nested
    // slots (notably the fourth, double-brace slot).  Starting from context
    // alone silently drops that slot and lets its leaves be merged into the
    // preceding slot.  Union both representations by token/sourceIndex.
    const contextSlots = Array.isArray(context.slots) ? context.slots : [];
    const bindings = Array.isArray(sentence?.slotBindings) ? sentence.slotBindings : [];
    const base = contextSlots.slice();
    // A native row selection can point at a leaf, so that leaf has no context
    // text even though the sentence member set still contains its canonical
    // root. For tokenized template edits the root's explicit tokens are enough
    // to validate identity; do not infer any leaf text or ownership here.
    if (!base.length && !bindings.length && Array.isArray(sentence?.rows)) {
      const roots = sentence.rows.filter(row => isTemplateRow(row));
      const root = roots.length === 1 ? roots[0] : null;
      tokenList(rowValue(root, ['original', 'source'])).forEach(token => base.push({ token, expression: '' }));
    }
    for (const binding of bindings) {
      if (!binding || typeof binding !== 'object' || !trim(binding.token)) continue;
      const sourceIndex = Number(binding.sourceIndex);
      const already = base.some((slot, index) => trim(slot?.token) === trim(binding.token)
        && (!Number.isFinite(sourceIndex) || index === sourceIndex));
      if (already) continue;
      const insertAt = Number.isFinite(sourceIndex) && sourceIndex >= 0
        ? Math.min(sourceIndex, base.length) : base.length;
      const rawExpression = normalizeEmptyMarkers(binding.sourceExpression || binding.expression || '');
      const targetOnly = !binding.sourceExpression && !binding.source_expression
        && Object.prototype.hasOwnProperty.call(binding, 'targetExpression')
        && trim(binding.expression) === trim(binding.targetExpression)
        && rawExpression && hasCjkOutsideTokens(rawExpression);
      const expression = rawExpression && !hasCjkOutsideTokens(rawExpression) ? rawExpression : '';
      base.splice(insertAt, 0, {
        token: binding.token,
        expression,
        ...(rawExpression && !expression && !targetOnly ? { __unsafeSourceExpression: true } : {}),
      });
    }
    return base.map((slot, sourceIndex) => {
      const binding = bindings.find(item => item?.token === slot.token && (item.sourceIndex == null || item.sourceIndex === sourceIndex));
      const targetExpression = trim(binding?.targetExpression || slot.targetExpression || '');
      const rows = Array.isArray(binding?.rows) ? binding.rows.slice() : [];
      const childBodies = immediateChildBodies(Array.isArray(binding?.childBodies) ? binding.childBodies : []);
      const ownerPath = ownerPathOf(binding, ownerPathOf(slot, `${parentPath}/slot:${sourceIndex}`));
      const slotRef = slotRefOf(binding, sourceIndex, ownerPath) || slotRefOf(slot, sourceIndex, ownerPath);
      return {
        ...slot, sourceIndex, binding, targetExpression, rows, childBodies,
        ownerPath, slotRef, slotLabel: humanSlotLabel(slot.token, sourceIndex),
      };
    });
  }

  function resolveRows(slot, allRows, sentence, lookup = null) {
    const universe = Array.isArray(allRows) ? allRows : [];
    const resolver = lookup || buildRowLookup(universe);
    const members = sentenceRows(sentence, universe, resolver);
    const bound = slot.rows.length
      ? slot.rows.map(member => resolver.resolve(member) || member)
      : [];
    const sourceAlternatives = leafVariants(slot.expression).map(trim).filter(Boolean);
    const token = trim(slot.token);
    const seeds = bound.length ? bound : members;
    const expanded = [];
    const visit = row => {
      if (!row || expanded.some(item => sameRow(item, row))) return;
      expanded.push(row);
      const original = trim(rowValue(row, ['original', 'source']));
      if (!tokenList(original).length) return;
      const key = rowKey(row);
      const prefix = key.replace(TEMPLATE_SUFFIX_RE, '');
      if (!prefix) return;
      universe.filter(candidate => candidate !== row && rowKey(candidate).startsWith(prefix + '.'))
        .forEach(candidate => visit(candidate));
    };
    seeds.forEach(visit);
    const candidates = expanded.filter(row => {
      const original = trim(rowValue(row, ['original', 'source']));
      if (!original || TOKEN_ONE_RE.test(original) || tokenList(original).length) return false;
      return !sourceAlternatives.length || sourceAlternatives.includes(original) || original === token
        || (bound.some(member => sameRow(member, row)) && sourceAlternatives.some(value => leafLayout(value, row)));
    });
    const unique = [];
    for (const row of candidates) if (!unique.some(item => sameRow(item, row))) unique.push(row);
    return unique.sort((left, right) => {
      const li = rowIndex(left); const ri = rowIndex(right);
      return (li === null ? Number.MAX_SAFE_INTEGER : li) - (ri === null ? Number.MAX_SAFE_INTEGER : ri);
    });
  }

  function makeUpdate(row, translation) {
    const value = text(translation);
    // A reverse-mapping draft is an ordinary translation edit.  Do not copy
    // the row's current review stage into it: the UI's compatibility path
    // uses nullish fallback to the row, so an explicit empty value is needed
    // to distinguish "leave stage unchanged" from "stage was not supplied".
    // The API adapter omits this empty marker from both single and batch
    // translation payloads.  Review transitions use reviewString explicitly
    // and never originate from this mapper.
    const stage = '';
    return {
      row,
      identity: rowIdentity(row),
      id: rowId(row) || undefined,
      key: rowKey(row) || undefined,
      fileId: rowFile(row) || undefined,
      rowIndex: rowIndex(row),
      translation: value,
      value,
      stage,
    };
  }

  function findExistingTranslation(row) {
    return trim(rowValue(row, ['translation', 'translated', 'target']));
  }

  function multisetScore(actual, expected) {
    const wanted = expected.map(normalizedText).filter(Boolean);
    const seen = new Set();
    let score = 0;
    for (const value of actual.map(normalizedText)) {
      const index = wanted.findIndex((candidate, position) => !seen.has(position) && candidate === value);
      if (index >= 0) { seen.add(index); score += 10; }
    }
    return score;
  }

  function anchorScore(input, group, template, token) {
    const at = template.indexOf(token);
    if (at < 0) return 0;
    const before = template.slice(0, at);
    const after = template.slice(at + token.length);
    const actualBefore = input.slice(0, group.start);
    const actualAfter = input.slice(group.end);
    let prefix = 0;
    for (let left = 1; left <= Math.min(before.length, actualBefore.length); left += 1) {
      if (normalizedText(before.slice(-left)) === normalizedText(actualBefore.slice(-left))) prefix = left;
    }
    let suffix = 0;
    for (let right = 1; right <= Math.min(after.length, actualAfter.length); right += 1) {
      if (normalizedText(after.slice(0, right)) === normalizedText(actualAfter.slice(0, right))) suffix = right;
    }
    return prefix + suffix;
  }

  // Solve the group-to-slot order as a weighted matching. Keeping two best
  // witnesses is enough for the confirmation contract and avoids factorial
  // traversal when many slots share the same shape.
  function maxScoredMatching(rows, targetCount, targetOf, scoreOf, blocked = new Set()) {
    const count = Array.isArray(rows) ? rows.length : 0;
    if (count !== targetCount) return null;
    if (!count) return { path: [], score: 0 };
    const weights = Array.from({ length: count }, () => Array(count).fill(null));
    let maximum = -Infinity;
    let minimum = Infinity;
    for (let rowIndex = 0; rowIndex < count; rowIndex += 1) {
      for (const entry of (rows[rowIndex] || [])) {
        const targetIndex = Number(targetOf(entry));
        if (!Number.isInteger(targetIndex) || targetIndex < 0 || targetIndex >= count
            || blocked.has(`${rowIndex}:${targetIndex}`)) continue;
        const score = Number(scoreOf(entry));
        if (!Number.isFinite(score)) continue;
        if (weights[rowIndex][targetIndex] === null
            || score > weights[rowIndex][targetIndex]) weights[rowIndex][targetIndex] = score;
        if (score > maximum) maximum = score;
        if (score < minimum) minimum = score;
      }
    }
    if (!Number.isFinite(maximum) || !Number.isFinite(minimum)) return null;
    const span = Math.max(1, maximum - minimum);
    const invalidWeight = minimum - (count + 1) * span - 1;
    const invalidCost = maximum - invalidWeight;
    const costs = weights.map(row => row.map(score => score === null ? invalidCost : maximum - score));
    const u = Array(count + 1).fill(0);
    const v = Array(count + 1).fill(0);
    const p = Array(count + 1).fill(0);
    const way = Array(count + 1).fill(0);
    for (let row = 1; row <= count; row += 1) {
      p[0] = row;
      let column0 = 0;
      const minv = Array(count + 1).fill(Infinity);
      const used = Array(count + 1).fill(false);
      do {
        used[column0] = true;
        const row0 = p[column0];
        let delta = Infinity;
        let column1 = 0;
        for (let column = 1; column <= count; column += 1) {
          if (used[column]) continue;
          const current = costs[row0 - 1][column - 1] - u[row0] - v[column];
          if (current < minv[column]) {
            minv[column] = current;
            way[column] = column0;
          }
          if (minv[column] < delta) {
            delta = minv[column];
            column1 = column;
          }
        }
        if (delta === Infinity) return null;
        for (let column = 0; column <= count; column += 1) {
          if (used[column]) {
            u[p[column]] += delta;
            v[column] -= delta;
          } else minv[column] -= delta;
        }
        column0 = column1;
      } while (p[column0] !== 0);
      do {
        const previous = way[column0];
        p[column0] = p[previous];
        column0 = previous;
      } while (column0 !== 0);
    }
    const path = Array(count).fill(-1);
    for (let column = 1; column <= count; column += 1) {
      const row = p[column];
      if (row > 0) path[row - 1] = column - 1;
    }
    if (path.some((targetIndex, rowIndex) => targetIndex < 0 || weights[rowIndex][targetIndex] === null)) return null;
    return { path, score: path.reduce((total, targetIndex, rowIndex) => total + weights[rowIndex][targetIndex], 0) };
  }

  function bestScoredAssignments(candidates, limit = 2) {
    const rows = (Array.isArray(candidates) ? candidates : [])
      .map(row => (Array.isArray(row) ? row : []).filter(Boolean));
    const count = rows.length;
    const best = maxScoredMatching(rows, count,
      candidate => candidate.slotIndex, candidate => candidate.score);
    if (!best) return { assignments: [], bestScore: -Infinity, truncated: false };
    const assignments = [best.path];
    for (let groupIndex = 0; groupIndex < best.path.length && assignments.length < limit; groupIndex += 1) {
      const alternate = maxScoredMatching(rows, count,
        candidate => candidate.slotIndex, candidate => candidate.score,
        new Set([`${groupIndex}:${best.path[groupIndex]}`]));
      if (alternate && alternate.score === best.score) assignments.push(alternate.path);
    }
    return { assignments, bestScore: best.score, truncated: assignments.length >= limit };
  }
  // Assign rendered groups to slots without relying on their ordinal.  Shape
  // and arity are hard constraints; current leaf translations and fixed text
  // anchors provide the score.  Ties are surfaced to the caller instead of
  // silently choosing a positional interpretation.
  function assignGroups(input, groups, slots, template, parentPath = 'root') {
    const values = groups.map(group => choiceLeaves(group.value));
    const candidates = groups.map((group, groupIndex) => slots.map((slot, slotIndex) => {
      // Existing translations may be missing or have damaged delimiters.
      // Only the source expression defines reversible topology and arity;
      // target text contributes evidence after this structural check.
      const source = slot.expression || slot.targetExpression;
      const expected = choiceLeaves(slot.targetExpression || source);
      const shapeOk = structuralShape(group.value) === structuralShape(source);
      if (!shapeOk || choiceLeaves(source).length !== values[groupIndex].length) return null;
      const rows = slot.rows.filter(row => trim(rowValue(row, ['original', 'source'])));
      const translations = rows.map(findExistingTranslation).filter(Boolean);
      const score = multisetScore(values[groupIndex], expected)
        + multisetScore(values[groupIndex], translations)
        + anchorScore(input, group, template, slot.token);
      return { slotIndex, score };
    }));
    const choiceMatrix = candidates.map((list, groupIndex) => {
      const choice = assignmentChoiceForGroup(
        groups[groupIndex], groupIndex, slots,
        list.filter(Boolean).map(candidate => candidate.slotIndex), input, parentPath,
      );
      choice.candidates.forEach(candidate => {
        const edge = list.find(item => item?.slotIndex === candidate.slotIndex);
        candidate.score = edge?.score ?? null;
      });
      return choice;
    });
    if (candidates.some(list => !list.some(Boolean))) {
      return { order: null, ambiguous: false, candidates: choiceMatrix, assignmentChoices: choiceMatrix,
        slotCandidates: slotCandidateSets(groups, slots, choiceMatrix, parentPath) };
    }
    const search = bestScoredAssignments(candidates);
    const assignments = search.assignments;
    const bestScore = search.bestScore;
    if (assignments.length !== 1) {
      return {
        order: null,
        ambiguous: assignments.length > 1,
        candidates: choiceMatrix,
          assignmentChoices: choiceMatrix,
          slotCandidates: slotCandidateSets(groups, slots, choiceMatrix, parentPath),
          allAssignments: assignments.map(path => path.map((slotIndex, groupIndex) => ({
           groupIndex,
           token: slots[slotIndex]?.token || '',
           slotRef: choiceMatrix[groupIndex]?.candidates?.find(candidate => candidate.slotIndex === slotIndex)?.slotRef,
           score: candidates[groupIndex]
             .find(candidate => candidate?.slotIndex === slotIndex)?.score || 0,
         }))),
      };
    }
    return {
      order: assignments[0].map(index => slots[index]), ambiguous: false,
      candidates: choiceMatrix, assignmentChoices: choiceMatrix,
      slotCandidates: slotCandidateSets(groups, slots, choiceMatrix, parentPath),
    };
  }

  function assignmentsForOwner(values, ownerPath) {
    if (!Array.isArray(values)) return values;
    const ordinary = values.filter(value => !value?.nestedBranches
      && !/^nested:/.test(value?.candidateRef || ''));
    if (!ordinary.some(value => value?.parentPath)) return ownerPath === 'root' ? ordinary : [];
    return ordinary.filter(value => value?.parentPath === ownerPath).sort((a, b) => a.groupIndex - b.groupIndex);
  }

  function explicitGroupAssignment(values, groups, slots, parentPath = 'root') {
    if (!Array.isArray(values) || !values.length) return null;
    if (values.length !== groups.length) return { order: null, ambiguous: false, candidates: [], slotCandidates: [] };
    const order = [];
    const used = new Set();
    const refs = uniqueSlotRefs(slots, parentPath);
    const choices = groups.map((group, groupIndex) => assignmentChoiceForGroup(
      group, groupIndex, slots, slots.map((_slot, slotIndex) => slotIndex), '', parentPath,
    ));
    for (let groupIndex = 0; groupIndex < values.length; groupIndex += 1) {
      const raw = values[groupIndex];
      const token = raw && typeof raw === 'object'
        ? (raw.token || raw.slotToken || raw.slot_token || raw.value || '') : raw;
      const candidateRef = raw && typeof raw === 'object'
        ? firstValue(raw, ['candidateRef', 'candidate_ref']) : '';
      const ref = raw && typeof raw === 'object'
        ? firstValue(raw, ['slotRef', 'slot_ref', 'rootSlotRef', 'root_slot_ref', 'ref', 'ownerRef', 'owner_ref']) : '';
      const ownerPath = raw && typeof raw === 'object'
        ? firstValue(raw, ['ownerPath', 'owner_path', 'ownerScope', 'owner_scope']) : '';
      let slotIndex = ref ? refs.findIndex(candidate => candidate === ref)
        : ownerPath ? slots.findIndex((slot, index) => ownerPathOf(slot, `${parentPath}/slot:${index}`) === ownerPath
          && trim(slot?.token) === text(token).trim()) : -1;
      if (!ref && !ownerPath) {
        const matching = slots.map((slot, index) => ({ slot, index }))
          .filter(item => trim(item.slot?.token) === text(token).trim());
        const shapeMatching = candidateRef
          ? slots.map((slot, index) => ({ slot, index })).filter(item => {
            const groupValue = groups[groupIndex]?.value || groups[groupIndex] || '';
            const slotValue = item.slot?.expression || item.slot?.targetExpression || '';
            return structuralShape(groupValue) === structuralShape(slotValue)
              && choiceLeaves(groupValue).length === choiceLeaves(slotValue).length;
          }) : [];
        if (candidateRef && shapeMatching.length === 1) slotIndex = shapeMatching[0].index;
        else if (matching.length === 1) slotIndex = matching[0].index;
        else if (matching.length > 1) {
          return { order: null, ambiguous: true, candidates: choices, assignmentChoices: choices,
            slotCandidates: slotCandidateSets(groups, slots, choices, parentPath) };
        }
      }
      if (slotIndex < 0 || used.has(slotIndex)) return {
        order: null, ambiguous: false, candidates: choices, assignmentChoices: choices,
        slotCandidates: slotCandidateSets(groups, slots, choices, parentPath),
      };
      const groupValue = groups[groupIndex]?.value || groups[groupIndex] || '';
      const slotValue = slots[slotIndex]?.expression || slots[slotIndex]?.targetExpression || '';
      if (structuralShape(groupValue) !== structuralShape(slotValue)
        || choiceLeaves(groupValue).length !== choiceLeaves(slotValue).length) {
        return { order: null, ambiguous: false, candidates: choices, assignmentChoices: choices,
          slotCandidates: slotCandidateSets(groups, slots, choices, parentPath) };
      }
      used.add(slotIndex); order.push(slots[slotIndex]);
    }
    return {
      order, ambiguous: false, candidates: order.map((slot, groupIndex) => ({
        groupIndex, raw: groups[groupIndex]?.value || '', displayText: displayText(groups[groupIndex]?.value || ''),
        ownerPath: `${parentPath}/group:${groupIndex}`,
        candidates: [{
          token: slot.token, slotIndex: slots.indexOf(slot), slotRef: refs[slots.indexOf(slot)],
          candidateRef: `candidate:${groupIndex}:${slots.indexOf(slot)}`,
          displayText: displayText(groups[groupIndex]?.value || ''),
          slotLabel: humanSlotLabel(slot.token, slots.indexOf(slot)),
          ownerPath: ownerPathOf(slot, `${parentPath}/slot:${slots.indexOf(slot)}`), score: null,
        }],
      })),
      assignmentChoices: order.map((slot, groupIndex) => ({
        groupIndex, raw: groups[groupIndex]?.value || '', displayText: displayText(groups[groupIndex]?.value || ''),
        ownerPath: `${parentPath}/group:${groupIndex}`,
        candidates: [{
          token: slot.token, slotIndex: slots.indexOf(slot), slotRef: refs[slots.indexOf(slot)],
          candidateRef: `candidate:${groupIndex}:${slots.indexOf(slot)}`,
          displayText: displayText(groups[groupIndex]?.value || ''),
          slotLabel: humanSlotLabel(slot.token, slots.indexOf(slot)),
          ownerPath: ownerPathOf(slot, `${parentPath}/slot:${slots.indexOf(slot)}`), score: null,
        }],
      })),
      slotCandidates: slotCandidateSets(groups, slots, choices, parentPath),
      explicit: true,
    };
  }

  function childRowsFor(child, childSlot, allRows, lookup = null) {
    const explicit = childSlot.rows.filter(Boolean);
    if (explicit.length) return explicit;
    const context = contextOf({ row: child });
    if (Array.isArray(context.templateMembers)) {
      const pointer = context.templateSlotSources?.find(item => item.token === childSlot.token)?.source_pointer;
      return context.templateMembers.flatMap(reference => {
        if (pointer && reference.source_pointer && reference.source_pointer !== pointer
            && !reference.source_pointer.startsWith(`${pointer}/`)) return [];
        const matches = lookup?.resolveMetadata ? lookup.resolveMetadata(reference).filter(row =>
          sameLogicalFile(child, row))
          : (Array.isArray(allRows) ? allRows : []).filter(row =>
            sameLogicalFile(child, row) && rowKey(row) === reference.key
            && text(rowValue(row, ['original', 'source'])) === text(reference.original));
        if (matches.length !== 1 || isTemplateRow(matches[0])) return [];
        const row = matches[0];
        const owners = contextOf({ row }).templateOwners;
        if (!Array.isArray(owners) || !owners.some(owner => owner.key === rowKey(child)
            && text(owner.original) === text(rowValue(child, ['original', 'source']))
            && (!owner.source_pointer || !context.sourcePointer
              || owner.source_pointer === context.sourcePointer
              || owner.source_pointer.startsWith(`${context.sourcePointer}/`)))) return [];
        return leafVariants(childSlot.expression).some(source => leafLayout(source, row)) ? [row] : [];
      });
    }
    const qualified = (Array.isArray(allRows) ? allRows : []).filter(row =>
      !isTemplateRow(row) && leafVariants(childSlot.expression).some(source => leafLayout(source, row))
      && ownerApi.compactOwnedBy(row, child, allRows, childSlot));
    if (qualified.length) return qualified;
    // Legacy exports label leaves with their owning slot token even though
    // child template and leaf keys use different naming systems. Admit these
    // exact member occurrences only when this child is the unique template
    // declaring that slot expression in the supplied sentence member set.
    const declaredOwners = (Array.isArray(allRows) ? allRows : []).filter(row =>
      isTemplateRow(row) && sameLogicalFile(child, row)
      && tokenList(rowValue(row, ['original', 'source'])).includes(childSlot.token)
      && contextOf({ row }).slots.some(slot => slot.token === childSlot.token
        && trim(slot.expression) === trim(childSlot.expression)));
    if (declaredOwners.length !== 1 && (Array.isArray(allRows) ? allRows : []).some(row =>
      !isTemplateRow(row) && sameLogicalFile(child, row)
      && contextOf({ row }).ownerTokens?.includes(childSlot.token)
      && leafVariants(childSlot.expression).some(source => leafLayout(source, row)))) {
      childSlot.__unresolvedOwnerProof = true;
      return [];
    }
    if (declaredOwners.length === 1 && sameRow(declaredOwners[0], child)) {
      const ownerSource = trim(rowValue(child, ['original', 'source']));
      const expandedSource = trim(childExpandedSource(child));
      const labeled = (Array.isArray(allRows) ? allRows : []).filter(row => {
        if (isTemplateRow(row) || !sameLogicalFile(child, row)) return false;
        const leafContext = contextOf({ row });
        const tokens = leafContext.ownerTokens || [];
        // Slot tokens are local to a body. Two siblings may both declare
        // Spell:01 while their expressions overlap on spell/magic. Retain
        // the legacy slot proof, but also honor the leaf's exact parent
        // skeleton (or complete source) before passing canonical rows to
        // the owner validator.
        const raw = typeof row.context === 'string' ? row.context : '';
        const parent = raw.match(/(?:^|\n)\s*所属模板\s*[:：]\s*([^\n]*)/);
        if (parent && trim(parent[1]) !== ownerSource) return false;
        if (!parent && leafContext.fullSentence && expandedSource
            && trim(leafContext.fullSentence) !== expandedSource) return false;
        return tokens.length === 1 && tokens[0] === childSlot.token
          && leafVariants(childSlot.expression).some(source => leafLayout(source, row));
      });
      if (labeled.length) return labeled;
    }
    const key = rowKey(child);
    const prefix = key.replace(TEMPLATE_SUFFIX_RE, '');
    const sourceValues = leafVariants(childSlot.expression).map(normalizedText).filter(Boolean);
    if (!prefix) return [];
    const found = (Array.isArray(allRows) ? allRows : []).filter(row => {
      if (row === child || !sameLogicalFile(child, row) || !rowKey(row).startsWith(`${prefix}.`)) return false;
      const original = normalizedText(rowValue(row, ['original', 'source']));
      return original && !tokenList(original).length && sourceValues.includes(original);
    }).sort((left, right) => {
      const li = rowIndex(left); const ri = rowIndex(right);
      return (li === null ? Number.MAX_SAFE_INTEGER : li) - (ri === null ? Number.MAX_SAFE_INTEGER : ri);
    });
    return found;
  }

  // A rebuilt binding may contain its whole descendant subtree. Only the
  // immediate template occurrences belong to this slot; deeper bodies are
  // discovered by their own owner during recursive mapping.
  function immediateChildBodies(bodies) {
    const unique = bodies.filter((body, index) => body && bodies.findIndex(other => sameRow(other, body)) === index);
    const addresses = new Map(unique.map(body => [body, templateAddress(body)]));
    return unique.filter(body => !unique.some(ancestor => ancestor !== body
      && sameLogicalFile(ancestor, body)
      && (addressContains(addresses.get(ancestor), addresses.get(body)) || ownerApi.keyUnder(ancestor, body))));
  }

  // Nested template keys encode their owning choice by the odd-numbered
  // source path segment: local slot 0 -> .1, slot 1 -> .3, and so on.
  // This retains fixed-only child ownership when translated prose around its
  // literal prevents a full-string source match.
  function childTemplateSlotIndex(owner, child) {
    const ownerBase = rowKey(owner).replace(TEMPLATE_SUFFIX_RE, '');
    const childKey = rowKey(child);
    if (!ownerBase || !sameLogicalFile(owner, child) || !childKey.startsWith(ownerBase + '.')) return null;
    const relative = childKey.slice(ownerBase.length + 1);
    const match = /^(\d+)\./.exec(relative);
    if (!match) return null;
    const pathOrdinal = Number(match[1]);
    return pathOrdinal >= 1 && pathOrdinal % 2 === 1 ? (pathOrdinal - 1) / 2 : null;
  }

  function childSentence(child, allRows, parentPath = 'root', lookup = null) {
    const context = contextOf({ row: child });
    const rawBindings = Array.isArray(child?.slotBindings) ? child.slotBindings : [];
    const original = trim(rowValue(child, ['original', 'source']));
    const ownTokens = new Set(tokenList(original));
    // Child rows commonly inherit the parent's full context string.  Restrict
    // inherited slots to tokens physically present in this child template;
    // this prevents parent/descendant choices from being flattened together.
    const slots = (Array.isArray(context.slots) ? context.slots : [])
      .filter(slot => !ownTokens.size || ownTokens.has(slot?.token));
    // A real API child row can expose an inherited/partial context whose
    // nested slot is present only in slotBindings.  Keep that binding visible
    // instead of flattening its leaves into the previous slot.
    for (const binding of rawBindings) {
      if (!binding || typeof binding !== 'object' || !trim(binding.token)) continue;
      if (ownTokens.size && !ownTokens.has(binding.token)) continue;
      if (slots.some(slot => trim(slot?.token) === trim(binding.token))) continue;
      slots.push({
        token: binding.token,
        expression: binding.sourceExpression || binding.expression || '',
      });
    }
    const bindings = slots.map((slot, sourceIndex) => {
      const bound = rawBindings.find(item => item?.token === slot.token
        && (item.sourceIndex == null || item.sourceIndex === sourceIndex));
      return {
        token: slot.token,
        sourceIndex,
        targetExpression: trim(bound?.targetExpression || ''),
        rows: Array.isArray(bound?.rows) ? bound.rows.slice() : [],
        childBodies: Array.isArray(bound?.childBodies) ? bound.childBodies.slice() : [],
      };
    });
    const ownerPath = ownerPathOf(child, parentPath);
    const sentence = {
      kind: 'template', row: child, rows: allRows,
      context: { ...context, slots, sourceExpression: original || context.sourceExpression },
      templateTranslation: trim(rowValue(child, ['translation', 'translated'])),
      slotBindings: bindings,
      ownerPath,
    };
    const childPrefix = rowKey(child).replace(TEMPLATE_SUFFIX_RE, '');
    const memberRows = Array.isArray(context.templateMembers) && lookup?.resolveMetadata
      ? context.templateMembers.flatMap(reference => {
        const matches = lookup.resolveMetadata(reference);
        return matches.length === 1 ? matches : [];
      }) : [];
    const prefixChildren = (Array.isArray(allRows) ? allRows : []).filter(row => {
      if (!row) return false;
      const key = rowKey(row);
      return childPrefix && key.startsWith(`${childPrefix}.`) && isTemplateRow(row)
        && !sameRow(row, child) && tokenList(rowValue(row, ['original', 'source'])).length > 0;
    });
    const discoveredChildren = prefixChildren.concat(memberRows.filter(isTemplateRow));
    const slotsWithRows = slotsOf(sentence, ownerPath).map(slot => ({
      ...slot,
      rows: childRowsFor(child, slot, allRows, lookup),
      __explicitOwnerMetadata: Array.isArray(context.templateMembers) || slot.__unresolvedOwnerProof,
      childBodies: slot.childBodies.length ? slot.childBodies : immediateChildBodies(discoveredChildren).filter(body => {
        const expanded = normalizedText(childExpandedSource(body));
        const exactAlternative = splitAlternatives(slot.expression || '').some(option => normalizedText(option) === expanded);
        const slotPointer = context.templateSlotSources?.find(item => item.token === slot.token)?.source_pointer || '';
        const bodyOwners = contextOf({ row: body }).templateOwners;
        const owner = Array.isArray(bodyOwners) ? bodyOwners.find(item =>
          item?.key === rowKey(child)
          && text(item.original) === text(rowValue(child, ['original', 'source']))) : null;
        const ownerPointer = text(owner?.source_pointer) || text(contextOf({ row: body }).sourcePointer);
        const pointerMatches = Boolean(slotPointer && ownerPointer) && (ownerPointer === slotPointer
          || ownerPointer.startsWith(`${slotPointer}/`));
        // A nested body may wrap fixed prose around its slot expression, so an
        // exact expanded-string comparison is insufficient. Its Template
        // owners metadata is an exact parent occurrence relation; use it to
        // admit that immediate body while retaining the slot pointer guard.
        const ownedByChild = Boolean(owner && pointerMatches);
        return exactAlternative || childTemplateSlotIndex(child, body) === slot.sourceIndex
          || ownedByChild;
      }),
      targetExpression: slot.targetExpression || slot.expression,
    }));
    return { sentence, slots: slotsWithRows, template: sentence.templateTranslation };
  }

  function expandedTemplate(template, slots) {
    let output = text(template);
    for (const slot of slots) {
      if (!slot?.token) continue;
      output = output.split(slot.token).join(slot.targetExpression || slot.expression || '');
    }
    return output;
  }

  function replaceFixedSlotLiterals(skeleton, slots) {
    let output = text(skeleton);
    for (const slot of slots) {
      if (braceGroups(slot.expression || slot.targetExpression).groups.length || !slot.token) continue;
      if (output.includes(slot.token)) continue;
      const literals = [...new Set([slot.targetExpression, slot.expression].map(trim))]
        .filter(value => value && value !== '∅' && value !== slot.token);
      const matches = literals.flatMap(literal => {
        const first = output.indexOf(literal);
        if (first < 0 || output.indexOf(literal, first + literal.length) >= 0) return [];
        return [{ start: first, end: first + literal.length }];
      });
      const distinct = matches.filter((match, index) => matches.findIndex(other => other.start === match.start && other.end === match.end) === index);
      // Several possible literals cannot identify the occurrence safely.
      if (distinct.length !== 1) continue;
      const { start, end } = distinct[0];
      output = output.slice(0, start) + slot.token + output.slice(end);
    }
    return output;
  }

  function restoreMissingFixedSlotTokens(skeleton, slots, template) {
    let output = text(skeleton);
    const reference = text(template);
    if (!reference) return output;
    const fixed = (Array.isArray(slots) ? slots : []).filter(slot => {
      const expression = trim(slot?.targetExpression || slot?.expression);
      return slot?.token && expression && expression !== '∅'
        && !braceGroups(expression).groups.length
        && !slot.rows?.length && !slot.childBodies?.length
        && expression !== trim(slot.token);
    });
    for (const slot of fixed) {
      if (output.includes(slot.token)) continue;
      const marker = reference.indexOf(slot.token);
      if (marker < 0) continue;
      const missing = new Set(fixed.filter(item => !output.includes(item.token)).map(item => item.token));
      const stripMissing = value => [...missing].reduce((result, token) => result.split(token).join(''), value);
      const prefix = stripMissing(reference.slice(0, marker));
      const suffix = stripMissing(reference.slice(marker + slot.token.length));
      const prefixPositions = [];
      if (!prefix) prefixPositions.push(0);
      else {
        let cursor = 0;
        while (true) {
          const position = output.indexOf(prefix, cursor);
          if (position < 0) break;
          prefixPositions.push(position);
          cursor = position + Math.max(1, prefix.length);
        }
      }
      const candidates = [];
      for (const position of prefixPositions) {
        const insertion = position + prefix.length;
        if (!suffix) {
          candidates.push(insertion);
          continue;
        }
        let cursor = insertion;
        while (true) {
          const end = output.indexOf(suffix, cursor);
          if (end < 0) break;
          candidates.push(insertion);
          cursor = end + Math.max(1, suffix.length);
        }
      }
      // The translator may have rewritten the fixed prefix.  A unique
      // unchanged suffix still gives an exact insertion boundary, so retain
      // the token identity instead of dropping this fixed slot from root.
      if (!candidates.length && suffix) {
        let cursor = 0;
        while (true) {
          const end = output.indexOf(suffix, cursor);
          if (end < 0) break;
          candidates.push(end);
          cursor = end + Math.max(1, suffix.length);
        }
      }
      const unique = [...new Set(candidates)];
      if (unique.length !== 1) continue;
      const insertion = unique[0];
      output = output.slice(0, insertion) + slot.token + output.slice(insertion);
    }
    return output;
  }

  function childExpandedSource(child) {
    const context = contextOf({ row: child });
    const original = text(rowValue(child, ['original', 'source']));
    // Rebuilt child rows inherit the parent's parsed `__ptContext`; their own
    // original row is the authoritative child template source and must win
    // over that inherited full-sentence context.
    let source = tokenList(original).length
      ? original : text(context.sourceExpression || context.fullSentence || original);
    for (const slot of Array.isArray(context.slots) ? context.slots : []) {
      if (slot?.token && slot.expression && !/^\{BuildingBlock:[^{}]+\}$/i.test(trim(slot.expression)))
        source = source.split(slot.token).join(slot.expression);
    }
    return source;
  }

  function nestedAssignmentChoices(slot, nestedMatches, group, groupIndex, ownerPath, slotIndex) {
    const parentSlotRef = slotRefOf(slot, slotIndex, ownerPath);
    const slotLabel = slot.slotLabel || humanSlotLabel(slot.token, slotIndex);
    const candidates = nestedMatches.map((item, candidateIndex) => ({
      token: slot.token || '',
      slotRef: `${parentSlotRef}/child:${candidateIndex}`,
      rootSlotRef: parentSlotRef,
      candidateRef: `nested:${ownerPath}:${groupIndex}:${candidateIndex}`,
      displayText: displayText(item.option),
      sourceText: displayText(item.body?.original || item.body?.source || item.option),
      leafCount: choiceLeaves(item.option).length,
      slotLabel,
      ownerPath: `${ownerPath}/child:${candidateIndex}`,
      childIndex: candidateIndex,
    }));
    return {
      groupIndex,
      parentPath: ownerPath,
      raw: group?.value || '',
      displayText: displayText(group?.value || ''),
      ownerPath: `${ownerPath}/group:${groupIndex}`,
      candidates,
    };
  }

  function explicitNestedAssignment(assignments, groupIndex, choices) {
    if (!Array.isArray(assignments) || !choices) return null;
    const raw = assignments[groupIndex];
    if (!raw || typeof raw !== 'object') return null;
    const ref = firstValue(raw, ['candidateRef', 'candidate_ref', 'childRef', 'child_ref', 'slotRef', 'slot_ref', 'ref']);
    if (!ref) return null;
    return choices.candidates.find(candidate => candidate.candidateRef === ref || candidate.slotRef === ref
      || candidate.ownerPath === ref) || null;
  }

  // A multi-owner choice is a permutation of branch occurrences, never a
  // selection of one owner.  Keep each branch intact while recursively mapping
  // its child skeleton and leaves; no flattened leaf list participates here.
  function mapNestedOwners(slot, group, groupIndex, ownerPath, allRows, assignedRows, depth, options, ownerTemplate = null) {
    const alternatives = splitAlternatives(group.value);
    let ranges = alternativeRanges(group.value);
    const descendants = new Set();
    slot.childBodies.forEach((body, childIndex) => {
      const bound = slot.binding?.childBindings?.get(body);
      for (const row of bound?.rows || []) descendants.add(rowIdentity(row));
      const child = childSentence(body, allRows, `${ownerPath}/slot:${slot.sourceIndex}/child:${childIndex}`, options.__rowLookup);
      child.slots.forEach(childSlot => childSlot.rows.forEach(row => descendants.add(rowIdentity(row))));
    });
    const directSources = leafVariants(slot.expression).filter(value =>
      !braceGroups(value).groups.length && trim(value) && trim(value) !== '∅');
    const owners = slot.childBodies.map((body, childIndex) => ({
      body, childIndex, source: childExpandedSource(body),
    })).concat((slot.rows || []).flatMap((row, rowIndex) => {
      if (isTemplateRow(row) || descendants.has(rowIdentity(row))
          || slot.childBodies.some(body => sameLogicalFile(body, row)
            && rowKey(row).startsWith(rowKey(body).replace(TEMPLATE_SUFFIX_RE, '') + '.'))) return [];
      // Admission is restricted to this already-bound occurrence and an exact
      // immediate source branch layout. Descendant text is never promoted to
      // a top-level owner simply because it occurs somewhere in slot.rows.
      if (!directSources.some(source => leafLayout(source, row))) return [];
      return [{ row, rowIndex, source: text(rowValue(row, ['original', 'source'])) }];
    }));
    // An implicit conditional wrapper can contain several immediate physical
    // owners. Descend only a complete choice wrapper until an exact owner
    // topology is reached; fixed prose remains inside its owner occurrence.
    const physicalRanges = expression => {
      const output = [];
      const collect = (value, start) => {
        const shape = structuralShape(value);
        const reachesOwner = owners.some(owner => normalizedText(owner.source) === normalizedText(value)
          || structuralShape(owner.source) === shape);
        const trimmed = trim(value);
        if (!reachesOwner && choiceBounds(trimmed)) {
          const leading = text(value).indexOf(trimmed);
          for (const range of alternativeRanges(trimmed)) collect(range.value, start + leading + range.start);
        } else output.push({ value, start, end: start + value.length });
      };
      alternativeRanges(expression).forEach(range => collect(range.value, range.start));
      return output;
    };
    ranges = physicalRanges(group.value);
    alternatives.splice(0, alternatives.length, ...ranges.map(range => range.value));
    const branches = alternatives.flatMap((value, branchIndex) =>
      trim(value) && trim(value) !== '∅' ? [{ branchIndex, displayText: displayText(value) }] : []);
    const parentSlotRef = slotRefOf(slot, slot.sourceIndex, ownerPath);
    const candidates = owners.map((owner, index) => ({
      token: slot.token || '', rootSlotRef: parentSlotRef,
      slotRef: `${parentSlotRef}/owner:${index}`,
      candidateRef: `nested:${ownerPath}:${groupIndex}:${index}`,
      ownerPath: `${ownerPath}/slot:${slot.sourceIndex}/${owner.body ? `child:${owner.childIndex}` : `leaf:${owner.rowIndex}`}`,
      sourceText: displayText(owner.source),
      displayText: displayText(rowValue(owner.body || owner.row, ['translation', 'translated']) || owner.source),
      leafCount: choiceLeaves(owner.source).length,
      slotLabel: slot.slotLabel || humanSlotLabel(slot.token, slot.sourceIndex),
    }));
    branches.forEach(branch => {
      branch.compatibleCandidateRefs = candidates.filter((_candidate, index) =>
        structuralShapeContains(alternatives[branch.branchIndex], structuralShape(owners[index].source)))
        .map(candidate => candidate.candidateRef);
    });
    const templateIdentity = rowIdentity(ownerTemplate);
    const templateKey = rowKey(ownerTemplate);
    const templateRowIndex = rowIndex(ownerTemplate);
    const choice = { groupIndex, parentPath: ownerPath, ownerPath: `${ownerPath}/group:${groupIndex}`,
      raw: group.value, displayText: displayText(group.value), fullNestedAssignments: true, branches, candidates,
      templateIdentity, templateKey, templateRowIndex };
    const fail = message => resultWithAssignmentChoices([], [choice], [diagnostics('ambiguous', message, {
      assignmentCandidates: candidates, assignmentChoices: [choice], ownerPath,
      templateIdentity, templateKey, templateRowIndex,
    })]);
    if (branches.length !== owners.length) return fail('nested branches do not cover every owner occurrence exactly once');
    const compatible = (branchIndex, ownerIndex) => {
      const actual = normalizedText(alternatives[branchIndex]);
      const exactOwners = owners.map(owner => normalizedText(owner.source) === actual);
      if (exactOwners.some(Boolean)) return exactOwners[ownerIndex];
      return structuralShapeContains(alternatives[branchIndex], structuralShape(owners[ownerIndex].source));
    };
    const supplied = (Array.isArray(options.assignments) ? options.assignments : [])
      .filter(value => value?.parentPath === ownerPath && value?.groupIndex === groupIndex && value?.nestedBranches);
    let pairs = null;
    if (supplied.length) {
      if (supplied.length !== 1 || !Array.isArray(supplied[0].nestedBranches)
          || supplied[0].nestedBranches.length !== branches.length) return fail('nested branch assignment is incomplete');
      const seenBranches = new Set();
      const seenOwners = new Set();
      pairs = [];
      for (const entry of supplied[0].nestedBranches) {
        const ownerIndex = candidates.findIndex(candidate => candidate.candidateRef === entry?.candidateRef);
        if (!branches.some(branch => branch.branchIndex === entry?.branchIndex)
            || ownerIndex < 0 || seenBranches.has(entry.branchIndex) || seenOwners.has(ownerIndex)
            || !compatible(entry.branchIndex, ownerIndex)) return fail('nested branch assignment has a missing, duplicate, or incompatible occurrence');
        seenBranches.add(entry.branchIndex); seenOwners.add(ownerIndex);
        pairs.push({ branchIndex: entry.branchIndex, ownerIndex });
      }
    } else {
      const candidateRows = branches.map(branch => owners.flatMap((_owner, ownerIndex) =>
        compatible(branch.branchIndex, ownerIndex) ? [{ slotIndex: ownerIndex, score: 0 }] : []));
      const matching = bestScoredAssignments(candidateRows);
      if (matching.assignments.length !== 1) return fail('nested child branches require a complete owner permutation');
      pairs = matching.assignments[0].map((ownerIndex, index) => ({
        branchIndex: branches[index].branchIndex, ownerIndex,
      }));
    }
    // A renderer may show a source fallback for a physical author row omitted
    // from its reconstructed member list. Carry the exact editor snapshot
    // through the same unique owner topology; it is preservation evidence,
    // never an extra ownership or structural admission rule.
    const snapshot = slot.__currentExpression ?? (slot.binding?.targetExpression ? slot.targetExpression : '');
    const currentRanges = snapshot ? physicalRanges(snapshot) : [];
    const currentCandidates = currentRanges.flatMap((range, branchIndex) => trim(range.value)
      ? [{ branchIndex, candidates: owners.flatMap((owner, ownerIndex) =>
        structuralShapeContains(range.value, structuralShape(owner.source)) ? [{ slotIndex: ownerIndex, score: 0 }] : []) }] : []);
    const currentMatching = currentCandidates.length === owners.length
      ? bestScoredAssignments(currentCandidates.map(branch => branch.candidates)) : null;
    const currentOwners = new Map();
    if (currentMatching?.assignments.length === 1) currentMatching.assignments[0].forEach((ownerIndex, index) => {
      const value = currentRanges[currentCandidates[index].branchIndex].value;
      currentOwners.set(ownerIndex, structuralOwnerValue(value, owners[ownerIndex].source) || value);
    });
    const updates = [];
    for (const pair of pairs) {
      const owner = owners[pair.ownerIndex];
      const value = alternatives[pair.branchIndex];
      if (owner.body) {
        const branchValue = structuralOwnerValue(value, owner.source) || value;
        const nested = mapChildBody(owner.body, branchValue, allRows, assignedRows, depth + 1, { ...options, __currentText: currentOwners.get(pair.ownerIndex), __inputOffset: (options.__inputOffset || 0) + group.start
            + ranges[pair.branchIndex].start },
          candidates[pair.ownerIndex].ownerPath);
        if (!nested.ok) return nested;
        updates.push(...nested.updates);
      } else {
        const canonical = options.__rowLookup?.resolveAll(owner.row) || [];
        if (canonical.length !== 1) return fail('nested direct leaf does not resolve to one canonical occurrence');
        const proof = ownerApi?.assignLeafRows(ownerTemplate,
          { ...slot, rows: canonical }, allRows,
          { childBodies: [], claimedRows: [...assignedRows.keys()], resolvedExplicitRows: canonical });
        const scopeProved = proof?.validatedExplicitRows?.length === 1
          && proof.validatedExplicitRows[0] === canonical[0]
          && proof.diagnostics?.length > 0
          && proof.diagnostics.every(item => item.code === 'unresolved-owner-leaf');
        // This is one direct branch of a multi-owner slot. The owner helper
        // may report its other branches missing while still proving this exact
        // canonical leaf's scope; no other failed validation is admissible.
        if (!proof?.ok && !scopeProved) return fail('nested direct leaf does not belong to its exact template owner');
        owner.row = canonical[0];
        const identity = rowIdentity(owner.row);
        if (!identity || assignedRows.has(identity)) return fail('one exact leaf occurrence belongs to multiple branches');
        assignedRows.set(identity, candidates[pair.ownerIndex].ownerPath);
        const translation = leafDraftValue(slot, owner.row, value);
        if (translation === null) return fail('source-owned nested leaf layout changed');
        updates.push(makeUpdate(owner.row, translation));
      }
    }
    if (new Set(updates.map(update => update.identity)).size !== updates.length)
      return fail('nested owners resolve to overlapping row occurrences');
    return resultOk(updates);
  }

  // If an untranslated fixed placeholder is pasted without an adjacent source
  // fragment from its unique child template, retain that fragment. This is
  // limited to exact source literals and exact surrounding anchors; localized
  // prose is left entirely under the editor's control.
  function restoreOmittedFixedAnchor(skeleton, actual, slots, template) {
    if (hasCjkOutsideTokens(actual)) return text(skeleton);
    let output = text(skeleton);
    for (const slot of slots) {
      const literal = trim(slot.expression || slot.targetExpression);
      if (!slot.token || !literal || literal === '∅' || braceGroups(literal).groups.length) continue;
      if (text(actual).indexOf(literal) < 0 || text(actual).indexOf(literal) !== text(actual).lastIndexOf(literal)) continue;
      if (text(template).indexOf(slot.token) < 0 || text(template).indexOf(slot.token) !== text(template).lastIndexOf(slot.token)) continue;
      const tokenAt = output.indexOf(slot.token);
      const markerAt = text(template).indexOf(slot.token);
      if (tokenAt < 0 || output.indexOf(slot.token, tokenAt + slot.token.length) >= 0) continue;
      const sourcePrefix = text(template).slice(0, markerAt);
      const sourceSuffix = text(template).slice(markerAt + slot.token.length);
      const actualPrefix = output.slice(0, tokenAt);
      const actualSuffix = output.slice(tokenAt + slot.token.length);
      if (!actualPrefix && sourcePrefix && actualSuffix === sourceSuffix) output = sourcePrefix + output;
      else if (!actualSuffix && sourceSuffix && actualPrefix === sourcePrefix) output += sourceSuffix;
    }
    return output;
  }

  function choiceSkeleton(input, groups, order) {
    const parts = [];
    let cursor = 0;
    for (const [index, group] of groups.entries()) {
      parts.push(input.slice(cursor, group.start), order[index].token);
      cursor = group.end;
    }
    parts.push(input.slice(cursor));
    return parts.join('');
  }

  function mapChildBody(child, actualText, allRows, assignedRows, depth = 0, options = {}, ownerPath = 'root') {
    const rowLookup = options.__rowLookup || buildRowLookup(allRows);
    if (!child) return { ok: false, updates: [], diagnostics: [diagnostics('ambiguous', 'nested child owner is missing')] };
    const canonicalChildren = rowLookup.resolveAll(child);
    if (canonicalChildren.length !== 1 || !isTemplateRow(canonicalChildren[0])) {
      return resultOk([], [diagnostics('ambiguous', 'nested child owner does not resolve to one canonical template row')]);
    }
    child = canonicalChildren[0];
    const childIdentity = rowIdentity(child);
    if (!childIdentity) {
      return resultOk([], [diagnostics('ambiguous', 'nested child owner has no exact occurrence identity')]);
    }
    const activeOwners = options.__ownerStack instanceof Set ? options.__ownerStack : new Set();
    if (activeOwners.has(childIdentity)) {
      return resultOk([], [diagnostics('ambiguous', 'nested owner identity cycle detected', {
        ownerPath, ownerIdentity: childIdentity,
      })]);
    }
    if (assignedRows.has(childIdentity)) {
      return resultOk([], [diagnostics('ambiguous', 'one exact child owner occurrence is assigned more than once')]);
    }
    const nextOwnerStack = new Set(activeOwners);
    nextOwnerStack.add(childIdentity);
    assignedRows.set(childIdentity, ownerPath);
    const model = childSentence(child, allRows, ownerPath, rowLookup);
    if (model.sentence.context?.unsafeSlotTokens?.length) {
      return resultOk([], [diagnostics('unsafe-context', 'nested source slot expression contains translated text', {
        tokens: model.sentence.context.unsafeSlotTokens,
      })]);
    }
    const slots = model.slots;
    const choiceSlots = slots.filter(slot => !isOpaqueRuntimeSlot(slot)
      && braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
    let currentSkeleton;
    if (typeof options.__currentText === 'string') {
      const current = braceGroups(options.__currentText);
      const currentAssignment = !current.unbalanced && assignGroups(options.__currentText, current.groups,
        choiceSlots, model.template, model.sentence.ownerPath || ownerPath);
      if (currentAssignment?.order) {
        currentAssignment.order.forEach((slot, index) => {
          slot.__currentExpression = current.groups[index].value;
        });
        currentSkeleton = choiceSkeleton(options.__currentText, current.groups, currentAssignment.order).trim();
      }
    }
    const opaqueError = opaqueRuntimeTokenError(slots, actualText);
    if (opaqueError) return resultOk([], [opaqueError]);
    const scanned = braceGroups(actualText);
    if (scanned.unbalanced) return { ok: false, updates: [], diagnostics: [diagnostics('irreversible', 'nested child input has unbalanced braces')] };
    if (!choiceSlots.length) {
      const skeleton = restoreOmittedFixedAnchor(restoreMissingFixedSlotTokens(
        replaceFixedSlotLiterals(trim(actualText), slots), slots, model.template,
      ), actualText, slots, model.template);
      return resultOk([makeUpdate(child, skeleton)]);
    }
    const scopedAssignments = assignmentsForOwner(options.assignments, model.sentence.ownerPath || ownerPath);
    const assignment = explicitGroupAssignment(scopedAssignments, scanned.groups, choiceSlots, model.sentence.ownerPath || ownerPath)
      || assignGroups(actualText, scanned.groups, choiceSlots, model.template, model.sentence.ownerPath || ownerPath);
    if (!assignment.order) {
      return resultWithAssignmentChoices([], assignment.assignmentChoices || assignment.candidates, [assignmentFailure(
        scanned.groups, choiceSlots, assignment,
        { ownerPath: model.sentence.ownerPath || ownerPath, templateIdentity: rowIdentity(child),
          templateKey: rowKey(child), templateRowIndex: rowIndex(child) }, options.__inputOffset || 0, true)]);
    }
    const updates = [];
    const groups = scanned.groups;
    for (let groupIndex = 0; groupIndex < groups.length; groupIndex += 1) {
      const group = groups[groupIndex];
      const slot = assignment.order[groupIndex];
      const nestedChildren = slot.childBodies || [];
      if (nestedChildren.length > 1) {
        const nested = mapNestedOwners(slot, group, groupIndex, model.sentence.ownerPath || ownerPath,
          allRows, assignedRows, depth, { ...options, __rowLookup: rowLookup, __ownerStack: nextOwnerStack }, child);
        if (!nested.ok) return nested;
        updates.push(...nested.updates);
        continue;
      }
      const alternatives = splitAlternatives(group.value);
      const nestedMatches = [];
      for (let childIndex = 0; childIndex < nestedChildren.length; childIndex += 1) {
        const body = nestedChildren[childIndex];
        const expectedShape = structuralShape(childExpandedSource(body));
        const expandedSource = normalizedText(childExpandedSource(body));
        const sourceAlternatives = splitAlternatives(slot.expression || '');
        const sourceIndex = sourceAlternatives.findIndex(value => normalizedText(value) === expandedSource);
        const optionIndex = sourceIndex >= 0 && sourceAlternatives.length === alternatives.length
          ? sourceIndex
          : alternatives.findIndex(option => structuralShape(option) === expectedShape);
        if (optionIndex >= 0) nestedMatches.push({ body, option: alternatives[optionIndex], optionIndex, childIndex });
      }
      const nestedChoices = nestedMatches.length > 1
        ? nestedAssignmentChoices(slot, nestedMatches, group, groupIndex, model.sentence.ownerPath || ownerPath, slot.sourceIndex)
        : null;
      const selectedNested = explicitNestedAssignment(scopedAssignments, groupIndex, nestedChoices);
      if (nestedMatches.length > 1) {
        if (selectedNested) {
          const selectedIndex = nestedChoices.candidates.indexOf(selectedNested);
          if (selectedIndex >= 0) nestedMatches.splice(0, nestedMatches.length, nestedMatches[selectedIndex]);
        } else {
          return resultWithAssignmentChoices([], [nestedChoices], [diagnostics('ambiguous', 'nested child template matches multiple alternatives', {
            assignmentCandidates: nestedChoices.candidates,
            assignmentChoices: [nestedChoices],
          })]);
        }
      }
      if (nestedMatches.length === 1) {
        const nestedResult = mapChildBody(nestedMatches[0].body, nestedMatches[0].option, allRows, assignedRows,
          depth + 1, { ...options, __ownerStack: nextOwnerStack,
            __currentText: slot.__currentExpression
              ? splitAlternatives(slot.__currentExpression)[nestedMatches[0].optionIndex] : undefined,
            __inputOffset: (options.__inputOffset || 0) + group.start
              + alternativeRanges(group.value)[nestedMatches[0].optionIndex].start }, `${model.sentence.ownerPath || ownerPath}/slot:${slot.sourceIndex}/child:${nestedMatches[0].childIndex}`);
        if (!nestedResult.ok) return nestedResult;
        updates.push(...nestedResult.updates);
        const direct = mapDirectAlternatives(slot, group.value, assignedRows,
          new Set([nestedMatches[0].optionIndex]));
        if (direct.error) return resultOk([], [direct.error]);
        updates.push(...direct.updates);
        continue;
      }
      const values = choiceLeaves(group.value);
      // Assignment UI edits are occurrence-local.  When provided, those
      // translated leaf values take precedence over the corresponding
      // alternatives from the complete sentence draft.
      const assignmentEdit = Array.isArray(scopedAssignments)
        ? scopedAssignments[groupIndex] : null;
      const editedValues = assignmentEdit?.texts || assignmentEdit?.leafTexts;
      if (Array.isArray(editedValues)) editedValues.forEach((value, index) => {
        if (index < values.length && trim(value)) values[index] = text(value);
      });
      const expectedValues = choiceLeaves(slot.expression || slot.targetExpression);
      if (values.length !== expectedValues.length) {
        const nestedChoice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], actualText, model.sentence.ownerPath || ownerPath);
        return resultWithAssignmentChoices([], [nestedChoice], [diagnostics('irreversible', 'nested child alternative count changed', {
          assignmentCandidates: nestedChoice.candidates,
          assignmentChoices: [nestedChoice],
        })]);
      }
      const runtimeOccurrences = runtimeLiteralOccurrences(slot, expectedValues);
      const runtimeError = runtimeLiteralError(slot, expectedValues, values, runtimeOccurrences);
      if (runtimeError) return resultOk([], [runtimeError]);
      const ownerMapping = ownerApi && typeof ownerApi.assignLeafRows === 'function'
        && !slot.childBodies.length && (!hasNestedChoice(slot.expression) || slot.__explicitOwnerMetadata)
        ? ownedLeafMapping(child, slot, allRows, assignedRows, rowLookup)
        : null;
      // An exact owner mapping already contains the complete occurrence list.
      // Avoid resolving the same child against the full file a second time;
      // that fallback expands every template descendant and can become
      // quadratic on the live Sorcery2 row pool.
      const candidates = ownerMapping ? [] : resolveRows(slot, allRows, model.sentence, rowLookup);
      const rows = (ownerMapping || candidates).filter(row => row && trim(rowValue(row, ['original', 'source'])));
      for (let index = 0; index < values.length; index += 1) {
        if (!trim(expectedValues[index]) || runtimeOccurrences.has(index)) continue;
        const row = ownerMapping ? ownerMapping[index] : occurrenceRow(rows, expectedValues, index, runtimeOccurrences);
        if (!row) {
          const nestedChoice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], actualText, model.sentence.ownerPath || ownerPath);
          return resultWithAssignmentChoices([], [nestedChoice], [diagnostics('ambiguous', 'non-empty nested alternative has no uniquely owned row', {
            occurrence: index,
            assignmentCandidates: nestedChoice.candidates,
            assignmentChoices: [nestedChoice],
          })]);
        }
        const identity = rowIdentity(row);
        const previousToken = assignedRows.get(identity);
        if (identity && previousToken && previousToken !== slot.token) {
          const nestedChoice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], actualText, model.sentence.ownerPath || ownerPath);
          return resultWithAssignmentChoices([], [nestedChoice], [diagnostics('ambiguous', 'one exact nested row occurrence matches multiple slots', {
            assignmentCandidates: nestedChoice.candidates,
            assignmentChoices: [nestedChoice],
          })]);
        }
        if (identity) assignedRows.set(identity, slot.token);
        const currentValues = slot.__currentExpression ? choiceLeaves(slot.__currentExpression) : [];
        const unchanged = currentValues.length === values.length && values[index] === currentValues[index];
        const value = unchanged ? text(rowValue(row, ['translation', 'translated', 'target']))
          : leafDraftValue(slot, row, values[index]);
        if (value === null) return resultOk([], [diagnostics('irreversible', 'source-owned leaf layout changed')]);
        updates.push(makeUpdate(row, value));
      }
    }
    const draftSkeleton = choiceSkeleton(actualText, groups, assignment.order).trim();
    if (draftSkeleton !== currentSkeleton) {
      const skeleton = restoreMissingFixedSlotTokens(
        replaceFixedSlotLiterals(draftSkeleton, slots), slots, model.template,
      );
      if (skeleton !== model.template) updates.unshift(makeUpdate(child, skeleton));
    }
    return resultOk(updates);
  }

  function isOpaqueRuntimeSlot(slot) {
    if (!slot?.token || slot.rows?.length || slot.childBodies?.length) return false;
    const expression = trim(slot.expression);
    return expression === slot.token || /^\{BuildingBlock:[^{}]+\}$/i.test(expression)
      || (!expression && !slot.__emptySource && (!trim(slot.targetExpression)
        || trim(slot.targetExpression) === slot.token
        || /^\{BuildingBlock:[^{}]+\}$/i.test(trim(slot.targetExpression))));
  }

  // Invert only a consumer-captured direct call occurrence, never an arbitrary
  // BuildingBlock-looking string. The UI edits the expanded display, while the
  // stored row must retain its exact token and opaque argument identity.
  function sourceQualifiedOpaqueInput(sentence, templateRow, slots, input) {
    const context = contextOf(sentence);
    const captured = Array.isArray(context.sourceSlots) ? context.sourceSlots : [];
    const sources = Array.isArray(context.templateSlotSources) ? context.templateSlotSources : [];
    const window = context.sourceWindow;
    let value = text(input), changed = false;
    const displays = new Set();
    for (const slot of slots.filter(isOpaqueRuntimeSlot)) {
      if (tokenList(value).includes(slot.token)) continue; // exact skeleton editor
      const proof = slot.binding?.sourceSlot;
      const node = proof?.source_node;
      if (!proof || !node || typeof node !== 'object' || Array.isArray(node)
          || typeof node.buildingBlock !== 'string' || !node.buildingBlock
          || Object.keys(node).some(key => !['buildingBlock', 'params'].includes(key))
          || proof.token !== slot.token || !proof.source_owner
          || !Array.isArray(window) || window.length !== 2
          || !window.every(Number.isInteger) || window[0] < 0 || window[1] <= window[0]
          || !context.sourcePointer || typeof proof.source_pointer !== 'string'
          || !proof.source_pointer.startsWith(context.sourcePointer + '/')
          || rowIdentity(slot.binding.ownerBody) !== rowIdentity(templateRow)
          || sources.filter(source => source.token === slot.token
            && source.source_pointer === proof.source_pointer).length !== 1
          || captured.filter(source => JSON.stringify(source) === JSON.stringify(proof)).length !== 1) {
        return { error: diagnostics('irreversible', 'expanded opaque call lacks exact current source occurrence evidence') };
      }
      const index = proof.source_pointer.slice(context.sourcePointer.length + 1);
      if (!/^(0|[1-9][0-9]*)$/.test(index) || Number(index) < window[0] || Number(index) >= window[1]) {
        return { error: diagnostics('irreversible', 'opaque call is outside its exact source window') };
      }
      const argument = item => JSON.stringify(item).replace(/[{}]/g,
        character => character === '{' ? '\\u007b' : '\\u007d');
      const params = node.params;
      const args = params && typeof params === 'object' && !Array.isArray(params)
        ? Object.entries(params).map(([key, item]) => key + '=' + argument(item)).join(', ')
        : params === undefined ? '' : argument(params);
      const display = '{BuildingBlock:' + node.buildingBlock + (args ? '(' + args + ')' : '') + '}';
      const start = value.indexOf(display);
      if (slot.targetExpression !== display || displays.has(display) || start < 0
          || value.indexOf(display, start + display.length) >= 0) {
        return { error: diagnostics('irreversible', 'opaque call display or argument occurrence changed') };
      }
      displays.add(display);
      value = value.slice(0, start) + slot.token + value.slice(start + display.length);
      changed = true;
    }
    if (!changed) return { value, changed: false };
    // Folding only changes the captured call display. Raw boundary characters
    // belong to the editor input and must survive inverse mapping unchanged.
    return { value, changed: true };
  }

  function opaqueRuntimeTokenError(slots, input) {
    const opaqueTokens = slots.filter(isOpaqueRuntimeSlot).map(slot => slot.token);
    if (!opaqueTokens.length) return null;
    const otherTokens = new Set(slots.filter(slot => !isOpaqueRuntimeSlot(slot)).map(slot => slot.token));
    let cursor = 0;
    const directTokens = [];
    for (const group of braceGroups(input).groups) {
      directTokens.push(...tokenList(text(input).slice(cursor, group.start)));
      cursor = group.end;
    }
    directTokens.push(...tokenList(text(input).slice(cursor)));
    return tokenIdentityError(opaqueTokens, directTokens.filter(token => !otherTokens.has(token)));
  }

  // An unchanged owned choice is already an exact inverse. Re-inverting its
  // display would reject intentional blank arms and unmaterialized calls.
  function foldUnchangedTargetSlots(sentence, templateRow, slots, input, rowLookup) {
    let value = text(input);
    const tokens = new Set();
    const directSlots = anchorModel(sentence)?.directSlots;
    const targets = new Map();
    const counts = new Map();
    for (const slot of slots) {
      const key = core.compositeKey(slot.sourceIndex, slot.token);
      let target = directSlots?.get(key);
      if (target === undefined && slot.binding?.childBindings instanceof Map) {
        const flow = root.SorceryParaTranz?.flow || require('./40-flow.js');
        target = flow?.templateCompleteText({ row: templateRow, rows: sentence.rows, opaqueDisplay: sentence.opaqueDisplay,
          sourceTemplate: slot.token, targetTemplate: slot.token,
          slotBindings: [{ ...slot.binding, sourceIndex: 0 }],
        })?.chinese;
      }
      target = normalizeSmartPaste(target ?? slot.targetExpression);
      targets.set(slot, target);
      counts.set(target, (counts.get(target) || 0) + 1);
    }
    for (const slot of slots) {
      if (slot.binding?.literalBranches?.length
        || (slot.rows?.length && !slot.childBodies?.length && !hasNestedChoice(slot.expression))) continue;
      const target = targets.get(slot);
      if (!target || target === slot.token || !braceGroups(target).groups.length) continue;
      if (counts.get(target) !== 1) continue;
      const start = value.indexOf(target);
      if (start < 0 || value.indexOf(target, start + target.length) >= 0) continue;
      if (rowIdentity(slot.binding?.ownerBody) !== rowIdentity(templateRow)) continue;
      if ([...(slot.rows || []), ...slot.childBodies].some(member => {
        const matches = rowLookup.resolveAll(member);
        return matches.length !== 1 || rowIdentity(matches[0]) !== rowIdentity(member);
      })) return { error: diagnostics('ambiguous', 'unchanged choice members lack exact current occurrence identities') };
      value = value.slice(0, start) + slot.token + value.slice(start + target.length);
      tokens.add(slot.token);
    }
    return { value, tokens };
  }

  // Runtime references have no independent translation row. Keep their
  // source occurrence in the choice, but never borrow a neighbouring leaf.
  function runtimeLiteralOccurrences(slot, expected) {
    return new Set(expected.flatMap((value, index) => {
      const source = trim(value);
      const runtimeReference = /^\[[^\[\]\r\n]+\]$/.test(source)
        || /^(?:\s|<br\s*\/?>)*\{BuildingBlock:[^{}\r\n]+\}(?:\s|<br\s*\/?>)*$/i.test(source);
      return runtimeReference
        && !(slot.rows || []).some(row => leafLayout(source, row)) ? [index] : [];
    }));
  }

  function runtimeLiteralError(slot, expected, actual, occurrences) {
    for (const index of occurrences) {
      if (trim(actual[index]) !== trim(expected[index])) {
        return diagnostics('irreversible', 'runtime reference alternative changed', { token: slot.token, occurrence: index });
      }
    }
    return null;
  }

  function mapDirectAlternatives(slot, groupValue, assignedRows, excluded = new Set()) {
    const alternatives = splitAlternatives(groupValue);
    const directValues = alternatives
      .filter((_value, index) => !excluded.has(index))
      .filter(value => !braceGroups(value).groups.length && trim(value) && trim(value) !== '∅')
      .map(trim);
    const sourceDirect = splitAlternatives(slot.expression || '')
      .filter(value => !braceGroups(value).groups.length && trim(value) && trim(value) !== '∅')
      .map(normalizedText);
    const rows = (slot.rows || []).filter(row => {
      if (isTemplateRow(row)) return false;
      const original = normalizedText(rowValue(row, ['original', 'source']));
      return original && (!sourceDirect.length || sourceDirect.includes(original));
    });
    const updates = [];
    for (let index = 0; index < Math.min(directValues.length, rows.length); index += 1) {
      const row = rows[index];
      const identity = rowIdentity(row);
      const previousToken = assignedRows.get(identity);
      if (identity && previousToken && previousToken !== slot.token) return { error: diagnostics('ambiguous', 'one exact row occurrence matches multiple slots', { identity }) };
      if (identity) assignedRows.set(identity, slot.token);
      if (findExistingTranslation(row) !== directValues[index]) updates.push(makeUpdate(row, directValues[index]));
    }
    return { updates };
  }

  function occurrenceRow(rows, expectedValues, index, runtimeOccurrences = new Set()) {
    let rank = 0;
    for (let cursor = 0; cursor < index; cursor += 1) {
      if (trim(expectedValues[cursor]) && !runtimeOccurrences.has(cursor)) rank += 1;
    }
    return rows[rank] || null;
  }

  // Plain rows have no template root.  Keep this path deliberately narrow:
  // only an exact one-row sentence with no token or choice structure may write
  // directly to its own occurrence.
  function plainCompleteRowFor(sentence, rows, lookup = null) {
    if (sentence?.kind !== 'plain') return null;
    const members = Array.isArray(sentence.rows) ? sentence.rows : [];
    if (members.length !== 1) return null;
    const member = members[0];
    const hasExplicitUniverse = Array.isArray(rows);
    const universe = hasExplicitUniverse ? rows : [];
    const resolver = lookup || buildRowLookup(universe);
    const row = resolver.resolve(member) || member;
    if (!row || isTemplateRow(row) || !rowIdentity(row)) return null;
    const original = trim(rowValue(row, ['original', 'source']));
    const complete = trim(sentence.englishComplete || sentence.source || sentence.fullSentence
      || contextOf(sentence).fullSentence);
    if (!original || !complete || original !== complete) return null;
    if (tokenList(original).length || braceGroups(original).groups.length) return null;
    // If the row was cloned into the sentence, require exactly one matching
    // occurrence in the supplied universe before producing an update.
    const matches = universe.filter(candidate => sameRow(candidate, row));
    // A caller-provided API universe is the writeback authority.  An explicit
    // empty universe must not authorize a detached sentence member; only the
    // internal no-universe helper path may use the member itself.
    if (hasExplicitUniverse) return matches.length === 1 ? matches[0] : null;
    return row;
  }

  // A plain choice can own each of its non-empty physical branches. Only a single flat
  // choice with no fixed prose, nested choices, occurrence tokens, or runtime
  // references is eligible.  The row universe remains authoritative; cloned
  // sentence members must resolve to one and only one current API row.
  function leafChoiceSyntax(value) {
    const source = trim(value);
    if (!source || source === '∅') return false;
    if (tokenList(source).length) return true;
    // Runtime placeholders in source rows use square brackets.  A rootless
    // leaf mapper cannot preserve or validate their ownership, so keep them
    // read-only along with occurrence tokens.
    if (/\[[^\]\r\n]*\]/.test(source)) return true;
    const scan = braceGroups(source);
    return scan.unbalanced || scan.groups.length > 0;
  }

  function leafOnlyOptionDiagnostic(options) {
    const assignments = options?.assignments;
    const order = options?.rootTokenOrder;
    const hasAssignments = Array.isArray(assignments) ? assignments.length > 0 : assignments != null;
    const hasOrder = Array.isArray(order) ? order.length > 0 : order != null;
    if (!hasAssignments && !hasOrder) return null;
    return diagnostics('irreversible', 'rootless leaf group has no applicable ownership/order mapping', {
      unsupportedAssignments: hasAssignments,
      unsupportedRootTokenOrder: hasOrder,
    });
  }

  // UI eligibility usually needs only a few members from a large API file.
  // Collect their identity buckets in one current scan instead of indexing
  // every unrelated row. Do not cache the array: callers can replace/remove
  // rows or append duplicate occurrences without changing its identity.
  function leafChoiceRowLookup(universe, members) {
    const byId = new Map();
    const byKeyIndex = new Map();
    for (const member of members) {
      const id = rowId(member);
      if (id) byId.set(id, []);
      else {
        const key = rowKey(member);
        const index = rowIndex(member);
        if (key && index !== null) byKeyIndex.set(`${key}\u0000${index}`, []);
      }
    }
    for (const row of universe) {
      // The API's ordinary numeric/string id is the common path. Keep alias
      // and whitespace normalization compatible with buildRowLookup.
      const id = row?.id != null ? trim(row.id) || rowId(row) : rowId(row);
      const idBucket = byId.get(id);
      if (idBucket) idBucket.push(row);
      if (byKeyIndex.size) {
        const key = rowKey(row);
        const index = rowIndex(row);
        const bucket = key && index !== null ? byKeyIndex.get(`${key}\u0000${index}`) : null;
        if (bucket) bucket.push(row);
      }
    }
    return {
      resolveAll(member) {
        const id = rowId(member);
        const key = id ? '' : rowKey(member);
        const index = id ? null : rowIndex(member);
        const candidates = id ? byId.get(id)
          : key && index !== null ? byKeyIndex.get(`${key}\u0000${index}`) : null;
        return (candidates || []).filter(candidate => sameRow(candidate, member));
      },
    };
  }

  function plainChoiceRowsFor(sentence, rows, lookup = null) {
    if (sentence?.kind !== 'plain') return null;
    const members = Array.isArray(sentence.rows) ? sentence.rows : [];
    if (!members.length) return null;
    const rawSource = text(sentence.englishComplete || sentence.source || sentence.fullSentence
      || contextOf(sentence).fullSentence);
    const source = trim(rawSource);
    // Leading/trailing source text is fixed prose, even when it is whitespace.
    if (!source || rawSource !== source) return null;
    const scan = braceGroups(source);
    if (scan.unbalanced || scan.groups.length !== 1) return null;
    const group = scan.groups[0];
    if (group.start !== 0 || group.end !== source.length) return null;
    const expected = splitAlternatives(group.value);
    if (expected.length < 2 || expected.some(leafChoiceSyntax)) return null;
    const expectedRows = expected.map((value, index) => ({
      value: trim(value), index, empty: !trim(value) || trim(value) === '∅',
    })).filter(item => !item.empty);
    if (!expectedRows.length || members.length !== expectedRows.length) {
      return { error: diagnostics('ambiguous', 'plain choice branch rows are incomplete') };
    }
    const universe = Array.isArray(rows) ? rows : [];
    const resolver = lookup || leafChoiceRowLookup(universe, members);
    const usedMembers = new Set();
    const usedBranches = new Set();
    const branchRows = [];
    for (const member of members) {
      const memberIdentity = rowIdentity(member);
      if (!memberIdentity || usedMembers.has(memberIdentity)) {
        return { error: diagnostics('ambiguous', 'plain choice branch row identity is missing or duplicated') };
      }
      usedMembers.add(memberIdentity);
      const matches = resolver.resolveAll(member);
      if (matches.length !== 1) {
        return { error: diagnostics('ambiguous', 'plain choice branch does not resolve to one exact API row', {
          identity: memberIdentity, matches: matches.length,
        }) };
      }
      const row = matches[0];
      if (isTemplateRow(row) || !rowIdentity(row)) {
        return { error: diagnostics('ambiguous', 'plain choice branch resolved to an invalid API row', {
          identity: memberIdentity,
        }) };
      }
      const original = trim(rowValue(row, ['original', 'source']));
      const candidates = expectedRows.filter(item => !usedBranches.has(item.index)
        && item.value === original);
      if (candidates.length !== 1) {
        return { error: diagnostics('ambiguous', 'plain choice branch has no case-sensitive exact source row', {
          identity: memberIdentity, source: original,
        }) };
      }
      const expectedBranch = candidates[0];
      usedBranches.add(expectedBranch.index);
      branchRows.push({ row, index: expectedBranch.index });
    }
    if (usedBranches.size !== expectedRows.length) {
      return { error: diagnostics('ambiguous', 'plain choice branch rows are incomplete') };
    }
    const ordered = branchRows.sort((left, right) => left.index - right.index);
    return { rows: ordered, group, expected, source };
  }

  function exactLeafGroupAvailable(sentence, rows, lookup = null) {
    const mapping = plainChoiceRowsFor(sentence, rows, lookup);
    return Boolean(mapping && !mapping.error && mapping.rows?.length);
  }

  function mapPlainComplete(sentence, rows, input, lookup, options = {}) {
    const draft = (row, value) => {
      const baseline = rowValue(row, ['translation', 'translated', 'target']);
      const fallback = !text(baseline) && value === trim(rowValue(row, ['original', 'source']));
      return makeUpdate(row, fallback ? '' : value);
    };
    const plainRow = plainCompleteRowFor(sentence, rows, lookup);
    if (plainRow) return resultOk([draft(plainRow, text(input))]);
    const mapping = plainChoiceRowsFor(sentence, rows, lookup);
    if (!mapping) return null;
    if (mapping.error) return resultOk([], [mapping.error]);
    const unsupported = leafOnlyOptionDiagnostic(options);
    if (unsupported) return resultOk([], [unsupported]);
    const rawInput = text(input);
    const actualInput = trim(rawInput);
    if (!actualInput || rawInput !== actualInput) {
      return resultOk([], [diagnostics('irreversible', 'plain choice input cannot contain fixed text outside its only group')]);
    }
    const actualGroups = braceGroups(actualInput).groups;
    if (actualGroups.length !== 1 || actualGroups[0].start !== 0 || actualGroups[0].end !== actualInput.length) {
      return resultOk([], [diagnostics('irreversible', 'plain choice input must retain one balanced choice group')]);
    }
    const actual = splitAlternatives(actualGroups[0].value);
    const expected = mapping.expected;
    if (actual.length !== expected.length || actual.some(leafChoiceSyntax)) {
      return resultOk([], [diagnostics('irreversible', 'plain choice alternatives changed shape')]);
    }
    for (let index = 0; index < expected.length; index += 1) {
      const expectedEmpty = !trim(expected[index]) || trim(expected[index]) === '∅';
      const actualEmpty = !trim(actual[index]) || trim(actual[index]) === '∅';
      if (expectedEmpty !== actualEmpty) {
        return resultOk([], [diagnostics('irreversible', 'plain choice empty branches must remain empty', {
          branch: index,
        })]);
      }
    }
    return resultOk(mapping.rows.map(entry => draft(entry.row, trim(actual[entry.index]))));
  }

  function mapTemplate(sentence, rows, input, options = {}) {
    const rowLookup = options.__rowLookup || buildRowLookup(Array.isArray(rows) ? rows : sentenceRows(sentence, rows));
    const templateRow = templateRowFor(sentence, rows, rowLookup);
    if (!templateRow) return resultOk([], [diagnostics('missing-template', 'template row is unavailable')]);
    const slots = slotsOf(sentence);
    const opaque = sourceQualifiedOpaqueInput(sentence, templateRow, slots, input);
    if (opaque.error) return resultOk([], [opaque.error]);
    if (opaque.changed) input = opaque.value;
    const actual = tokenList(input);
    const expected = slots.map(slot => slot.token);
    // A tokenized template remains a cheap, exact root-only edit.  A complete
    // optional expression is deliberately routed through the structural
    // mapper below; this is what permits users to paste a Chinese `{...}`
    // sentence while editing the template column.
    // A token-only template edit is root-only by contract.  Once the input
    // also contains complete choice groups, however, it is a hybrid complete
    // sentence and must go through structural mapping so its leaves are
    // resolved as well.  Previously any remaining ⟦token⟧ short-circuited
    // this path and wrote the whole sentence into the template row.
    const tokenized = actual.length > 0;
    const hasCompleteChoices = braceGroups(input).groups.length > 0;
    if (tokenized && !hasCompleteChoices) {
      const error = tokenIdentityError(expected, actual);
      if (error) return resultOk([], [error]);
      return resultOk([makeUpdate(templateRow, input)]);
    }
    return mapComplete(sentence, rows, input, { ...options, templateMode: true, __rowLookup: rowLookup });
  }

  function mapComplete(sentence, rows, input, options = {}) {
    const rowLookup = options.__rowLookup || buildRowLookup(Array.isArray(rows) ? rows : sentenceRows(sentence, rows));
    const plainResult = mapPlainComplete(sentence, rows, input, rowLookup);
    if (plainResult) return plainResult;
    const templateRow = templateRowFor(sentence, rows, rowLookup);
    if (!templateRow) return resultOk([], [diagnostics('missing-template', 'template row is unavailable')]);
    const context = contextOf(sentence);
    // A source-side CJK slot expression is usually a copied translation.  It
    // has no lossless leaf identity, so never silently turn it into a fixed
    // zero-choice slot.  The root-only tokenized template editor remains
    // usable; complete-sentence mapping must stop here.
    if (context?.unsafeSlotTokens?.length) {
      return resultOk([], [diagnostics('unsafe-context', 'one or more source slot expressions contain translated text', {
        tokens: context.unsafeSlotTokens,
      })]);
    }
    const slots = slotsOf(sentence);
    const unsafeSlots = slots.filter(slot => slot?.__unsafeSourceExpression).map(slot => slot.token).filter(Boolean);
    if (unsafeSlots.length) {
      return resultOk([], [diagnostics('unsafe-context', 'one or more bound source slot expressions contain translated text', {
        tokens: unsafeSlots,
      })]);
    }
    // Complete and template editors show the same captured opaque call. Fold
    // only its exact SOURCE-qualified display before inverse mapping, so a
    // legal prefix edit is not rejected merely because it uses that display.
    const opaque = sourceQualifiedOpaqueInput(sentence, templateRow, slots, input);
    if (opaque.error) return resultOk([], [opaque.error]);
    input = opaque.value;
    const folded = foldUnchangedTargetSlots(sentence, templateRow, slots, input, rowLookup);
    if (folded.error) return resultOk([], [folded.error]);
    input = folded.value;
    if (!slots.length) {
      const owner = templateRow;
      return resultOk([makeUpdate(owner, trim(input))]);
    }
    // Self-bound opaque calls are dynamic even though they have no choices
    // or leaf rows.  Preserve their direct occurrences before any root or
    // leaf draft is produced, including when deleting the last template
    // token routes input here.  Tokens inside a choice belong to that child
    // structure and cannot replace an unconditional call on this root.
    const opaqueError = opaqueRuntimeTokenError(slots, input);
    if (opaqueError) return resultOk([], [opaqueError]);
    const choiceSlots = slots.filter(slot => !folded.tokens.has(slot.token) && !isOpaqueRuntimeSlot(slot)
      && braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
    // With no choice-bearing slots, all dynamic values are fixed or empty.
    // The complete sentence is therefore itself the reversible root payload:
    // no leaf occurrence needs to be guessed.  Keep grammar delimiters out of
    // this path so a user cannot accidentally introduce an unowned choice.
    if (!choiceSlots.length) {
      const scanned = braceGroups(input);
      if (scanned.unbalanced || scanned.groups.length) {
        return resultOk([], [diagnostics('irreversible', 'fixed/empty root input cannot introduce choice braces')]);
      }
      const skeleton = restoreMissingFixedSlotTokens(
        replaceFixedSlotLiterals(input, slots), slots, sentence?.templateTranslation || rowValue(templateRow, ['translation', 'translated']),
      );
      if (folded.tokens.size) {
        const error = tokenIdentityError(slots.map(slot => slot.token), tokenList(skeleton));
        if (error) return resultOk([], [error]);
      }
      return resultOk([makeUpdate(templateRow, skeleton)]);
    }
    // A complete sentence without any choice groups has lost the structural
    // delimiters needed to distinguish fixed text from leaves.  Never treat a
    // natural-language single-choice rendering as a safe writeback.
    if (!braceGroups(input).groups.length) {
      return resultOk([], [diagnostics('irreversible', 'single-choice complete text cannot be mapped back to slot occurrences')]);
    }
    const allRows = Array.isArray(rows) ? rows : sentenceRows(sentence, rows, rowLookup);
    const scanned = braceGroups(input);
    const currentTemplate = text(sentence?.templateTranslation || sentence?.slotTemplate
      || rowValue(templateRow, ['translation', 'translated']));
    const rootOwnerPath = ownerPathOf(sentence, 'root');
    const scopedAssignments = assignmentsForOwner(options.assignments, rootOwnerPath);
    // Only choice-bearing slots participate in group assignment.  Fixed-text
    // slots are represented by the surrounding skeleton and have no leaves;
    // including them here made their zero-arity shapes compete with real
    // groups, producing empty/incorrect assignment cards and rejecting valid
    // one-to-one mappings.  Keep the original slot objects (and their stable
    // occurrence refs) while filtering the candidate universe.
    const assignment = explicitGroupAssignment(scopedAssignments, scanned.groups, choiceSlots, rootOwnerPath)
      || assignGroups(input, scanned.groups, choiceSlots, currentTemplate, rootOwnerPath);
    if (!assignment.order) {
      return resultWithAssignmentChoices([], assignment.assignmentChoices || assignment.candidates, [assignmentFailure(
        scanned.groups, choiceSlots, assignment,
        { ownerPath: rootOwnerPath, templateIdentity: rowIdentity(templateRow),
          templateKey: rowKey(templateRow), templateRowIndex: rowIndex(templateRow) })]);
    }
    const orderedSlots = assignment.order;
    // Slots whose expression is fixed text (rather than a `{a|b}` choice) are
    // represented by the template row and intentionally have no leaf update.
    const assignedChoiceSlots = orderedSlots.filter(slot => braceGroups(slot.expression || slot.targetExpression).groups.length > 0);
    if (scanned.unbalanced || scanned.groups.length !== assignedChoiceSlots.length) {
      return resultOk([], [diagnostics('irreversible', 'complete input must retain one balanced choice group per template slot', {
        expectedGroups: assignedChoiceSlots.length, actualGroups: scanned.groups.length,
      })]);
    }
    const ordered = assignedChoiceSlots;
    const updates = [];
    const assignedRows = new Map();
    for (let groupIndex = 0; groupIndex < scanned.groups.length; groupIndex += 1) {
      const group = scanned.groups[groupIndex];
      const slot = ordered[groupIndex];
      if (slot.binding?.literalBranches?.length) {
        const edit = Array.isArray(scopedAssignments) ? scopedAssignments[groupIndex] : null;
        const mapped = mapLiteralBranchSlot(templateRow, slot, allRows, group.value, assignedRows, edit?.texts || edit?.leafTexts,
          { ...options, __ownerStack: new Set([rowIdentity(templateRow)]), __inputOffset: group.start },
          `${rootOwnerPath}/slot:${slot.sourceIndex}`);
        if (!mapped.ok) return mapped;
        updates.push(...mapped.updates);
        continue;
      }
      if (slot.childBodies.length > 1) {
        const nested = mapNestedOwners(slot, group, groupIndex, rootOwnerPath, allRows, assignedRows, -1,
          { ...options, __ownerStack: new Set([rowIdentity(templateRow)]) }, templateRow);
        if (!nested.ok) return nested;
        updates.push(...nested.updates);
        continue;
      }
      if (slot.childBodies.length) {
        const alternatives = splitAlternatives(group.value);
        const nestedMatches = slot.childBodies.map((body, childIndex) => {
          const expectedShape = structuralShape(childExpandedSource(body));
          const expandedSource = normalizedText(childExpandedSource(body));
          const sourceAlternatives = splitAlternatives(slot.expression || '');
          const sourceIndex = sourceAlternatives.findIndex(value => normalizedText(value) === expandedSource);
          const optionIndex = sourceIndex >= 0 && sourceAlternatives.length === alternatives.length
            ? sourceIndex
            : alternatives.findIndex(value => structuralShape(value) === expectedShape);
          const option = optionIndex < 0 ? undefined : alternatives[optionIndex];
          return option === undefined ? null : { body, option, optionIndex, childIndex };
        }).filter(Boolean);
        const nestedChoices = nestedMatches.length > 1
          ? nestedAssignmentChoices(slot, nestedMatches, group, groupIndex, rootOwnerPath, slot.sourceIndex)
          : null;
        const selectedNested = explicitNestedAssignment(scopedAssignments, groupIndex, nestedChoices);
        if (nestedMatches.length > 1) {
          if (selectedNested) {
            const selectedIndex = nestedChoices.candidates.indexOf(selectedNested);
            if (selectedIndex >= 0) nestedMatches.splice(0, nestedMatches.length, nestedMatches[selectedIndex]);
          } else {
          return resultWithAssignmentChoices([], [nestedChoices], [diagnostics('ambiguous', 'nested child template matches multiple alternatives', {
            token: slot.token,
            assignmentCandidates: nestedChoices.candidates,
            assignmentChoices: [nestedChoices],
          })]);
          }
        }
        if (nestedMatches.length === 1) {
          const nestedResult = mapChildBody(nestedMatches[0].body, nestedMatches[0].option,
            allRows, assignedRows, 0, { ...options, __ownerStack: new Set([rowIdentity(templateRow)]),
              __currentText: slot.binding?.targetExpression
                ? splitAlternatives(slot.targetExpression)[nestedMatches[0].optionIndex] : undefined,
              __inputOffset: group.start
                + alternativeRanges(group.value)[nestedMatches[0].optionIndex].start },
            `${rootOwnerPath}/slot:${slot.sourceIndex}/child:${nestedMatches[0].childIndex}`);
          if (!nestedResult.ok) return nestedResult;
          updates.push(...nestedResult.updates);
          const direct = mapDirectAlternatives(slot, group.value, assignedRows,
            new Set([nestedMatches[0].optionIndex]));
          if (direct.error) return resultOk([], [direct.error]);
          updates.push(...direct.updates);
          continue;
        }
      }
      if (!slot.rows.length && !slot.childBodies.length && /\{[^{}]*\|[^{}]*\}/.test(slot.expression || '')
          && /\{[^{}]*\{/.test(slot.expression || '')) {
        const choice = assignmentChoiceForGroup(group, groupIndex, [slot], [0], input, rootOwnerPath);
        return resultOk([], [diagnostics('ambiguous', 'nested child template has no unique direct leaf binding', {
          assignmentCandidates: choice.candidates,
          assignmentChoices: [{
            ...choice,
            candidates: choice.candidates.map(candidate => ({
              ...candidate,
              slotRef: `${candidate.slotRef}/nested-direct`,
              candidateRef: `nested-direct:${rootOwnerPath}:${groupIndex}`,
            })),
          }],
        })]);
      }
      const values = choiceLeaves(group.value);
      const assignmentEdit = Array.isArray(scopedAssignments)
        ? scopedAssignments[groupIndex] : null;
      const editedValues = assignmentEdit?.texts || assignmentEdit?.leafTexts;
      if (Array.isArray(editedValues)) editedValues.forEach((value, index) => {
        if (index < values.length && trim(value)) values[index] = text(value);
      });
      const expectedValues = choiceLeaves(slot.expression || slot.targetExpression);
      if (expectedValues.length !== values.length) {
        return resultOk([], [diagnostics('irreversible', 'choice alternative count changed; occurrence mapping is unsafe', {
          token: slot.token, expected: expectedValues.length, actual: values.length,
        })]);
      }
      const runtimeOccurrences = runtimeLiteralOccurrences(slot, expectedValues);
      const runtimeError = runtimeLiteralError(slot, expectedValues, values, runtimeOccurrences);
      if (runtimeError) return resultOk([], [runtimeError]);
      const ownerMapping = ownerApi && typeof ownerApi.assignLeafRows === 'function'
        && slot.rows.length && !slot.childBodies.length && !hasNestedChoice(slot.expression)
        ? ownedLeafMapping(templateRow, slot, allRows, assignedRows, rowLookup) : null;
      // The explicit binding is authoritative. Only discover rows when no
      // exact owner mapping exists, avoiding a duplicate full-file expansion.
      const candidates = ownerMapping ? [] : resolveRows(slot, allRows, sentence, rowLookup).filter(row => !isTemplateRow(row));
      const nonEmptyRows = candidates.filter(row => trim(rowValue(row, ['original', 'source'])));
      if (!ownerMapping && !nonEmptyRows.length && values.some((value, index) => trim(value) && !runtimeOccurrences.has(index))) {
        return resultOk([], [diagnostics('ambiguous', 'slot does not resolve to enough exact leaf occurrences', {
          token: slot.token, expected: values.length, candidates: nonEmptyRows.length,
        })]);
      }
      if (ownerMapping && expectedValues.some((value, index) => trim(value) && !runtimeOccurrences.has(index) && !ownerMapping[index])) {
        return resultOk([], [diagnostics('ambiguous', 'non-empty alternative has no uniquely owned row', {
          token: slot.token,
        })]);
      }
      for (let index = 0; index < values.length; index += 1) {
        if (!trim(expectedValues[index]) || runtimeOccurrences.has(index)) continue;
        const row = ownerMapping ? ownerMapping[index] : occurrenceRow(nonEmptyRows, expectedValues, index, runtimeOccurrences);
        if (!row) return resultOk([], [diagnostics('ambiguous', 'leaf occurrence cannot be resolved', { token: slot.token, occurrence: index })]);
        if (!ownerMapping && hasNestedChoice(slot.expression) && !leafLayout(expectedValues[index], row)) {
          return resultOk([], [diagnostics('ambiguous', 'nested source occurrence does not match its exact leaf layout', { token: slot.token, occurrence: index })]);
        }
        const identity = rowIdentity(row);
        const previousToken = assignedRows.get(identity);
        if (identity && previousToken && previousToken !== slot.token) {
          return resultOk([], [diagnostics('ambiguous', 'one exact row occurrence matches multiple slots', {
            token: slot.token, previousToken, identity,
          })]);
        }
        if (identity) assignedRows.set(identity, slot.token);
        const value = leafDraftValue(slot, row, values[index]);
        if (value === null) return resultOk([], [diagnostics('irreversible', 'source-owned leaf layout changed', { token: slot.token })]);
        // Keep every resolved occurrence in the draft result, including a
        // value equal to the current translation.  Callers can decide whether
        // unchanged rows should be persisted, while retaining this complete
        // occurrence mapping is important for duplicate source leaves.
        updates.push(makeUpdate(row, value));
      }
    }
    const skeleton = restoreMissingFixedSlotTokens(
      replaceFixedSlotLiterals(choiceSkeleton(input, scanned.groups, ordered), slots), slots, currentTemplate,
    );
    const hasFixedSlotLiteral = slots.some(slot => {
      if (braceGroups(slot.expression || slot.targetExpression).groups.length) return false;
      const literal = trim(slot.targetExpression || slot.expression);
      return literal && literal !== '∅' && text(input).includes(literal);
    });
    // Keep a logical root draft when a direct fixed slot was supplied in the
    // complete sentence, even if canonical tokenization produces the same
    // persisted skeleton.  Callers may filter unchanged PUTs separately.
    if (skeleton !== currentTemplate || hasFixedSlotLiteral) updates.unshift(makeUpdate(templateRow, skeleton));
    const output = resultOk(updates);
    output.assignment = assignment;
    output.assignmentEvidence = assignment.candidates;
    output.assignmentChoices = assignment.assignmentChoices || assignment.candidates;
    output.slotCandidates = assignment.slotCandidates || slotCandidateSets(scanned.groups, choiceSlots,
      assignment.assignmentChoices || assignment.candidates, rootOwnerPath);
    return output;
  }

  function occurrenceAdmissionWithLookup(sentence, rows, lookup) {
    const denied = reason => ({ allowed: false, reason });
    if (!sentence || !Array.isArray(rows)) return denied('missing-canonical-rows');
    const references = [sentence.row, ...(sentence.rows || []), ...(sentence.consumedRows || []),
      ...(sentence.slotBindings || []).flatMap(slot => [...(slot.rows || []), ...(slot.childBodies || [])])]
      .filter(row => row && typeof row === 'object' && rowIdentity(row));
    const members = new Set();
    for (const reference of references) {
      const canonical = lookup.resolveAll(reference);
      if (canonical.length !== 1) return denied('ambiguous-current-occurrence');
      members.add(canonical[0]);
    }
    const owner = templateRowFor(sentence, rows, lookup);
    if (owner) {
      const canonical = lookup.resolveAll(owner);
      if (canonical.length !== 1) return denied('ambiguous-current-owner');
      members.add(canonical[0]);
    }
    const explicitOwner = [sentence.templateRow, sentence.rootRow, sentence.ownerRow,
      sentence.root, sentence.templateOwner].some(value => value != null);
    const plain = !owner && !explicitOwner && members.size === 1
      && !sentence.slotBindings?.length && plainCompleteRowFor(sentence, rows, lookup);
    if (plain) return { allowed: true };
    if (!owner && (explicitOwner || sentence.kind !== 'plain'))
      return denied('missing-exact-template-owner');
    if (!members.size) return denied('missing-current-owner');
    return { allowed: true };
  }

  function occurrenceAdmissionDiagnostic(admission) {
    const code = admission.reason === 'missing-exact-template-owner' ? 'missing-template' : 'ambiguous';
    return diagnostics(code,
      'current exact occurrence or template owner is unavailable', { reason: admission.reason });
  }

  const anchorIntent = /\{\s*#/;
  const anchorHeader = /^#([1-9]\d*) /;
  const anchorModels = new WeakMap();
  const fullWidthSyntax = { '｛': '{', '｜': '|', '｝': '}' };
  const paragraphTags = /(?:<br\s*\/?>){2,}/gi;
  const paragraphSize = tags => tags.match(/<br/gi).length;
  const leafSyntax = /\{BuildingBlock:[^{}]+\}|⟦[^⟦⟧]+⟧|[{}|]/g;
  const dynamicSyntax = /[{}⟦⟧]/;
  const currentTranslation = row => text(rowValue(row, ['translation', 'translated', 'target']));
  const comparablePaste = value => normalizeSmartPaste(value).replace(paragraphTags, tags => '<br>'.repeat(paragraphSize(tags)));
  const equalPaste = (previous, next) => previous === next || comparablePaste(previous) === comparablePaste(next);

  function normalizeSmartPaste(value) {
    return text(value).replace(/\r\n?/g, '\n').replace(/[｛｜｝]/g, symbol => fullWidthSyntax[symbol])
      .replace(/\n{2,}/g, lines => '<br>'.repeat(lines.length));
  }

  function leafStructure(value) {
    let depth = 0;
    const structure = [];
    for (const [token] of value.matchAll(leafSyntax)) {
      if (token === '{') depth += 1;
      else if (token === '}') depth -= 1;
      if (token !== '|' || depth > 0) structure.push(token);
    }
    return structure.join('\u0000');
  }

  function anchorModel(sentence) {
    const ast = sentence?.sentenceAST;
    if (!ast || typeof ast !== 'object') return null;
    const cached = anchorModels.get(ast);
    if (cached && cached.version === sentence.version) return cached.model;
    const target = ast.chinese;
    if (!target?.ownerRow || target.type !== 'sequence') return null;
    const ids = new Map();

    function build(tree) {
      const occurrences = new Map();
      function visit(node, scope, rootNode = false) {
        const { row, ownerRow, slotToken, slotIndex } = node;
        let key;
        if (!rootNode && node.type === 'sequence' && ownerRow) {
          key = slotToken ? core.compositeKey('slot', slotIndex, slotToken)
            : core.compositeKey('owner', rowIdentity(ownerRow));
        } else if (row && rowIdentity(row) !== rowIdentity(tree.ownerRow)) {
          key = core.compositeKey('row', rowIdentity(row), node.occurrence ?? 0);
        }
        let id;
        if (key) {
          const reference = core.compositeKey(scope, key);
          const occurrence = occurrences.get(reference) || 0;
          occurrences.set(reference, occurrence + 1);
          const occurrenceKey = core.compositeKey(scope, key, occurrence);
          if (!ids.has(occurrenceKey)) ids.set(occurrenceKey, String(ids.size + 1));
          id = ids.get(occurrenceKey);
          scope = id;
        }
        const children = node.children?.flatMap(child => {
          const part = visit(child, scope);
          return part.type === 'sequence' ? part.children : [part];
        });
        const options = node.options?.map(child => visit(child, scope));
        const content = { ...node, ...(children && { children }), ...(options && { options }) };
        return id ? { type: 'anchor', id, content } : content;
      }
      return visit(tree, '', true);
    }

    if (ast.english) build(ast.english);
    const model = build(target);
    model.anchors = model.children.filter(node => node.type === 'anchor');
    model.byId = new Map();
    function collect(node) {
      if (node.type === 'anchor') {
        node.bindings = collect(node.content);
        model.byId.set(node.id, node);
        return node.bindings;
      }
      const bindings = (node.children || node.options || []).flatMap(collect);
      if (node.type === 'sequence' && node.ownerRow && !node.slotToken) bindings.push(node.ownerRow);
      if (node.row) bindings.push(node.row);
      return bindings;
    }
    model.bindings = collect(model);
    model.clipboard = renderAnchors(model);
    model.normalizedClipboard = normalizeSmartPaste(model.clipboard);
    model.directSlots = new Map();
    model.unchangedSlots = null;
    const grouped = new Map();
    for (const { content } of model.anchors) {
      if (!content.slotToken) continue;
      const value = normalizeSmartPaste(renderAnchors(content, false));
      model.directSlots.set(core.compositeKey(content.slotIndex, content.slotToken), value);
      const tokens = grouped.get(value) || [];
      tokens.push(content.slotToken);
      grouped.set(value, tokens);
    }
    model.rowsByLookup = new WeakMap();
    if (model.anchors.length && model.children.every(node => node.type === 'text'
        || (node.type === 'anchor' && node.content.slotToken))
        && [...grouped.keys()].every(value => value[0] === '{' || value[0] === '⟦')) {
      model.unchangedSlots = grouped;
      model.skeleton = model.children.map(node => node.type === 'anchor' ? node.content.slotToken : node.value).join('');
    }
    anchorModels.set(ast, { version: sentence.version, model });
    return model;
  }

  function renderAnchors(node, numbered = true) {
    if (node.type === 'anchor') {
      if (numbered && node.numbered !== undefined) return node.numbered;
      const value = renderAnchors(node.content, numbered);
      if (!numbered) return value;
      node.numbered = '{#' + node.id + ' ' + value + '}';
      node.normalized = normalizeSmartPaste(node.numbered);
      return node.numbered;
    }
    if (node.type === 'sequence') return node.children.map(child => renderAnchors(child, numbered)).join('');
    if (node.options) {
      const body = node.options.map(option => renderAnchors(option, numbered)).join('|');
      return node.type === 'branch' ? '{{' + body + '}}' : '{' + body + '}';
    }
    return serializeBraceExpr(node);
  }

  function copyAnchoredSentence(sentence) {
    const model = anchorModel(sentence);
    const value = model ? model.clipboard : sentences.completeSentenceView(sentence).chinese;
    return value.replace(paragraphTags, tags => '\n'.repeat(paragraphSize(tags)));
  }

  function boundAnchorRows(model, lookup) {
    if (model.rowsByLookup.has(lookup)) return model.rowsByLookup.get(lookup);
    const bound = new Map();
    const repeated = new Set();
    const seen = new Set();
    for (const reference of model.bindings) {
      const matches = lookup.resolveAll(reference);
      if (matches.length !== 1) return null;
      const row = matches[0];
      if (seen.has(row)) repeated.add(row);
      seen.add(row);
      bound.set(reference, row);
    }
    const binding = { bound, repeated };
    model.rowsByLookup.set(lookup, binding);
    return binding;
  }

  function parseAnchors(input, model) {
    const markers = /\{#([1-9]\d*) /g;
    const replacement = [];
    let masked = '';
    let end = 0;
    if (input.includes('\u0000')) throw new SyntaxError('invalid character in anchored input');
    for (let match; (match = markers.exec(input));) {
      const { index } = match;
      const id = match[1];
      const anchor = model.byId.get(id);
      if (!anchor) throw new SyntaxError('anchor is unknown');
      // Hide validated subtrees and physical leaf bodies from the brace parser.
      const unchanged = input.startsWith(anchor.normalized, index);
      if (!unchanged && anchor.content.type === 'sequence') continue;
      const close = unchanged ? index + anchor.normalized.length - 1 : matchingBrace(input, index);
      if (close < 0) throw new SyntaxError('unbalanced leaf anchor');
      const leaf = unchanged ? undefined : input.slice(markers.lastIndex, close);
      if (leaf !== undefined && anchorIntent.test(leaf)) throw new SyntaxError('leaf anchor contains another anchor');
      masked += input.slice(end, index) + '⟦\u0000' + replacement.length + '⟧';
      replacement.push({ type: 'anchor', id, unchanged, leaf });
      end = close + 1;
      markers.lastIndex = end;
    }
    masked += input.slice(end);

    function visit(node) {
      if (node.type === 'token' && node.value[0] === '\u0000') return replacement[Number(node.value.slice(1))];
      if (node.type === 'sequence') return { ...node, children: node.children.map(visit) };
      if (!node.options) return node;
      const first = node.options[0]?.children[0];
      if (node.type === 'choice' && first?.type === 'text' && /^\s*#/.test(first.value)) {
        const header = first.value.match(anchorHeader);
        if (!header) throw new SyntaxError('malformed writeback anchor');
        const children = [...node.options[0].children];
        const tail = first.value.slice(header[0].length);
        if (tail) children[0] = { ...first, value: tail };
        else children.shift();
        for (const option of node.options.slice(1)) children.push({ type: 'text', value: '|' }, ...option.children);
        return { type: 'anchor', id: header[1], content: visit({ type: 'sequence', children }) };
      }
      return { ...node, options: node.options.map(visit) };
    }
    return visit(parseBraceExpr(masked));
  }

  function anchoredWriteback(sentence, input, lookup) {
    const fail = message => resultOk([], [diagnostics('invalid-anchor', message)]);
    const model = anchorModel(sentence);
    if (!model) return fail('sentence has no occurrence-bound AST');
    const drafts = new Map();
    const binding = boundAnchorRows(model, lookup);
    if (!binding) return fail('anchor does not identify one current row');
    const { bound: boundRows, repeated } = binding;

    function stage(row, target) {
      if (drafts.has(row) && drafts.get(row) !== target) {
        throw new SyntaxError('repeated occurrences of the same row have different edits');
      }
      drafts.set(row, target);
    }

    function anchorIds(node) {
      if (node.type === 'anchor') return [node.id];
      return (node.children || node.options || []).flatMap(anchorIds);
    }

    function mapChoice(expected, actual) {
      if (expected.type !== actual.type || expected.options.length !== actual.options.length) {
        throw new SyntaxError('anchored choice topology changed');
      }
      const keys = expected.options.map(option => anchorIds(option).sort().join(','));
      const used = new Set();
      actual.options.forEach((option, index) => {
        const key = anchorIds(option).sort().join(',');
        const source = key ? keys.indexOf(key) : index;
        if (source < 0 || keys[source] !== key || used.has(source)) {
          throw new SyntaxError('anchored alternatives are missing, duplicated, or moved across choices');
        }
        used.add(source);
        mapSequence(expected.options[source], option);
      });
    }

    function leafTranslation(node, row, next) {
      const previous = serializeBraceExpr(node);
      if (equalPaste(previous, next)) return currentTranslation(row);
      if (leafStructure(previous) !== leafStructure(next) || (previous.trim() && !next.trim())) {
        throw new SyntaxError('anchored leaf text changed its syntax');
      }
      return next;
    }

    // A single leaf edit leaves the surrounding serialized tree byte-for-byte intact.
    function editedLeaf() {
      const source = model.normalizedClipboard;
      let diff = 0;
      while (diff < source.length && source.charCodeAt(diff) === input.charCodeAt(diff)) diff++;
      const start = source.lastIndexOf('{#', diff);
      if (start < 0) return null;
      const body = source.indexOf(' ', start) + 1;
      if (!body || body > diff) return null;
      const anchor = model.byId.get(source.slice(start + 2, body - 1));
      if (!anchor?.content.row || anchor.content.type === 'sequence' || !source.startsWith(anchor.normalized, start)) return null;
      const row = boundRows.get(anchor.content.row);
      if (repeated.has(row)) return null;
      const end = start + anchor.normalized.length - 1;
      const close = end + input.length - source.length;
      if (diff > end || close < body || !input.endsWith(source.slice(end))) return null;
      const next = input.slice(body, close);
      if (/[{}\u0000]/.test(next)) return null;
      const value = leafTranslation(anchor.content, row, next);
      return resultOk(value === currentTranslation(row) ? [] : [makeUpdate(row, value)]);
    }

    function mapAnchor(expected, actual) {
      const node = expected.content;
      if (actual.unchanged) {
        for (const reference of expected.bindings) {
          const row = boundRows.get(reference);
          if (repeated.has(row)) stage(row, currentTranslation(row));
        }
      } else if (node.type === 'sequence') {
        if (!actual.content) throw new SyntaxError('invalid anchor boundary');
        if (node.slotToken) mapSequence(node, actual.content);
        else mapOwner(node, actual.content);
      } else {
        if (actual.leaf === undefined) throw new SyntaxError('invalid leaf anchor');
        const row = boundRows.get(node.row);
        stage(row, leafTranslation(node, row, actual.leaf));
      }
      return node.slotToken || (node.row ? text(rowValue(node.row, ['original', 'source'])) : '');
    }

    function mapSequence(expected, actual, owner = false) {
      const anchors = new Map(expected.children.filter(node => node.type === 'anchor').map(node => [node.id, node]));
      const structure = expected.children.filter(node => node.type !== 'anchor' && (!owner || node.type !== 'text'));
      const inputStructure = actual.children.filter(node => node.type !== 'anchor' && (!owner || node.type !== 'text'));
      const expectedAnchors = expected.children.filter(node => node.type === 'anchor').length;
      if (structure.length !== inputStructure.length || anchors.size !== expectedAnchors) {
        throw new SyntaxError('anchored expression topology changed');
      }
      let index = 0;
      const skeleton = [];
      for (const node of actual.children) {
        if (node.type === 'anchor') {
          const match = anchors.get(node.id);
          if (!match) throw new SyntaxError('anchor is unknown, duplicated, or moved across owners');
          anchors.delete(node.id);
          const token = mapAnchor(match, node);
          if (owner) skeleton.push(token);
        } else if (owner && node.type === 'text') {
          skeleton.push(node.value);
        } else {
          const original = structure[index++];
          if (original.options && node.options) mapChoice(original, node);
          else if (original.type !== node.type || !equalPaste(original.value, node.value)) {
            throw new SyntaxError('fixed runtime expression changed');
          }
          if (owner) skeleton.push(serializeBraceExpr(original));
        }
      }
      if (anchors.size) throw new SyntaxError('one or more required anchors are missing');
      return skeleton.join('');
    }

    function mapOwner(expected, actual) {
      const previous = expected.skeleton ??= expected.children.map(part => part.type === 'anchor'
        ? part.content.slotToken || text(rowValue(part.content.row, ['original', 'source']))
        : serializeBraceExpr(part)).join('');
      const next = mapSequence(expected, actual, true);
      const row = boundRows.get(expected.ownerRow);
      stage(row, equalPaste(previous, next) ? currentTranslation(row) : next);
    }

    try {
      if (input === model.normalizedClipboard) return resultOk([]);
      const direct = editedLeaf();
      if (direct) return direct;
      mapOwner(model, parseAnchors(input, model));
      const updates = [];
      for (const [row, target] of drafts) if (target !== currentTranslation(row)) updates.push(makeUpdate(row, target));
      return resultOk(updates);
    } catch (error) {
      if (!(error instanceof SyntaxError)) throw error;
      return fail(error.message);
    }
  }

  function restoreUneditedAnchors(sentence, input, lookup) {
    const model = anchorModel(sentence);
    if (!model?.unchangedSlots) return null;
    const parts = [];
    for (const [value, tokens] of model.unchangedSlots) {
      let end = 0;
      for (const token of tokens) {
        const start = input.indexOf(value, end);
        if (start < 0) return null;
        end = start + value.length;
        parts.push({ start, end, token });
      }
      if (input.indexOf(value, end) >= 0) return null;
    }
    parts.sort((left, right) => left.start - right.start);
    let result = '';
    let end = 0;
    for (const part of parts) {
      const gap = input.slice(end, part.start);
      if (part.start < end || dynamicSyntax.test(gap)) return null;
      result += gap + part.token;
      end = part.end;
    }
    const tail = input.slice(end);
    if (dynamicSyntax.test(tail)) return null;
    const binding = boundAnchorRows(model, lookup);
    if (!binding) {
      return resultOk([], [diagnostics('ambiguous', 'unchanged choice members lack exact current occurrence identities')]);
    }
    const owner = binding.bound.get(model.ownerRow);
    const skeleton = result + tail;
    return resultOk(equalPaste(model.skeleton, skeleton) || currentTranslation(owner) === skeleton
      ? [] : [makeUpdate(owner, skeleton)]);
  }

  function reverseMapInput(sentence, rows, inputText, inputMode = 'complete', options = {}) {
    const mode = trim(inputMode || 'complete').toLowerCase();
    const assignmentMode = ['full', 'compatible', 'simple'].includes(trim(options?.assignmentMode).toLowerCase())
      ? trim(options.assignmentMode).toLowerCase() : 'compatible';
    // Empty-alternative markers are interpreted by the owning choice mapper,
    // not erased from fixed prose, including whitespace and literal ∅.
    const input = normalizeSmartPaste(inputText);
    if (!sentence || !Array.isArray(rows) || !input.trim()) {
      const result = resultOk([], [diagnostics('invalid-input', 'sentence, rows, and input text are required')]);
      result.assignmentMode = assignmentMode;
      return result;
    }
    let result;
    const rowLookup = buildRowLookup(rows);
    if (mode === 'complete' || mode === 'template') {
      if (anchorIntent.test(input)) return { ...anchoredWriteback(sentence, input, rowLookup), assignmentMode };
      if (options.requireAnchors && anchorModel(sentence)?.anchors.length) {
        return { ...resultOk([], [diagnostics('invalid-anchor', 'required anchors are missing')]), assignmentMode };
      }
      if (mode === 'complete' && !options.assignments?.length) {
        const restored = restoreUneditedAnchors(sentence, input, rowLookup);
        if (restored) return { ...restored, assignmentMode };
      }
    }
    const mapperOptions = { ...options, __rowLookup: rowLookup };
    const currentTemplate = mode === 'template' || mode === 'complete'
      ? templateRowFor(sentence, rows, rowLookup) : null;
    const admission = occurrenceAdmissionWithLookup(sentence, rows, rowLookup);
    if (!admission.allowed) {
      const denied = resultOk([], [occurrenceAdmissionDiagnostic(admission)]);
      denied.assignmentMode = assignmentMode;
      return locateDiagnostics(denied, sentence, input, text(inputText));
    }
    const currentCompleteView = text(sentence.chineseComplete ?? sentence.translation ?? sentence.translated);
    // The exact editor snapshot is a pure no-op even when nested ownership is
    // intentionally unresolved. Do not demand a speculative reverse mapping
    // merely to preserve the already stored rows and review stages.
    const currentMembers = Array.isArray(sentence?.rows) ? sentence.rows : [];
    const exactMembersResolve = currentMembers.length > 0
      && currentMembers.every(member => rowLookup.resolveAll(member).length === 1);
    const exactNoopView = Boolean(currentTemplate && rowLookup.resolveAll(currentTemplate).length === 1
      && exactMembersResolve && (input === normalizeSmartPaste(currentCompleteView)
        || (mode === 'template' && input === normalizeSmartPaste(rowValue(currentTemplate, ['translation', 'translated', 'target'])))));
    const scanned = braceGroups(input);
    const needsLeafMapping = options.assignments?.length || sentence.slotBindings?.some(slot =>
      slot.literalBranches?.some(branch => branch.segments.length > 1 || branch.segments.some(({row}) =>
        rowValue(row, ['translation', 'translated', 'target']) && sentence.fallback?.leaves?.includes(rowOriginal(row)))));
    if (exactNoopView && !needsLeafMapping) result = resultOk([]);
    else if (scanned.unbalanced) {
      const row = templateRowFor(sentence, rows);
      result = resultOk([], [diagnostics('irreversible', 'input has unbalanced braces', {
        summary: `括号错误 · ${scanned.errors.length} 处`, locations: scanned.errors,
        templateIdentity: rowIdentity(row), templateKey: rowKey(row),
      })]);
    }
    else if ((mode === 'template' || mode === 'complete')
        && exactLeafGroupAvailable(sentence, rows, rowLookup)) {
      // A plain choice writes only to its exact leaf occurrences.
      result = mapPlainComplete(sentence, rows, input, rowLookup, mapperOptions);
    }
    else if (mode === 'template') result = mapTemplate(sentence, rows, input, { ...mapperOptions, assignmentMode });
    else if (mode === 'complete') result = mapComplete(sentence, rows, input, { ...mapperOptions, assignmentMode });
    else result = resultOk([], [diagnostics('invalid-mode', `unsupported input mode: ${inputMode}`)]);
    // Keep the UI mode in the pure payload so callers can verify that the
    // selected editor contract (full/compatible/simple) reached writeback.
    if (result.ok) {
      const currentAdmission = occurrenceAdmissionWithLookup(sentence, rows, rowLookup);
      if (!currentAdmission.allowed) result = resultOk([], [occurrenceAdmissionDiagnostic(currentAdmission)]);
    }
    if (result.ok) {
      // An unchanged complete view can contain a source fallback for a
      // rejected author target. It is not an edit of that exact author row.
      const unchangedCompleteInput = mode === 'complete' && !options.assignments?.length
        && text(inputText) === text(sentence.chineseComplete ?? sentence.translation ?? sentence.translated);
      const canonicalUpdates = [];
      for (const update of result.updates || []) {
        const matches = rowLookup.resolveAll(update.row);
        if (matches.length !== 1) {
          result = resultOk([], [diagnostics('ambiguous', 'draft update does not resolve to one current API row', {
            identity: update.identity,
          })]);
          break;
        }
        const row = matches[0];
        const baseline = text(rowValue(row, ['translation', 'translated', 'target']));
        const next = text(update.translation ?? update.value);
        const original = text(rowValue(row, ['original', 'source']));
        // Complete views show source text for untranslated occurrences. Keep
        // that exact fallback empty until the user actually edits it.
        const unchangedFallback = baseline === '' && (next === original || next === original.trim());
        const canonicalUpdate = { ...update, row,
          ...(unchangedCompleteInput ? { translation: baseline, value: baseline }
            : unchangedFallback ? { translation: '', value: '' } : {}) };
        canonicalUpdates.push(canonicalUpdate);
      }
      if (result.ok) result.updates = canonicalUpdates;
    }
    result.assignmentMode = assignmentMode;
    return locateDiagnostics(result, sentence, input, text(inputText));
  }

  // Stable UI projection; hides row ids while making diffs and stale-row
  // conflicts explicit for the confirmation surface.
  function previewPlan(plan) {
    const updates = Array.isArray(plan?.updates) ? plan.updates : [];
    return updates.map((update, index) => {
      const row = update?.row || {};
      const current = text(row.translation ?? row.translated ?? '');
      const next = text(update.translation ?? update.value ?? '');
      const baseline = update?.baseline == null ? current : text(update.baseline);
      return {
        index: index + 1,
        source: text(row.original ?? row.source ?? ''), current, next,
        changed: current !== next,
        conflict: baseline !== current,
        status: baseline !== current ? 'conflict' : (current === next ? 'unchanged' : 'ready'),
      };
    });
  }

  function templateDiagnostic(item, index = 0) {
    const code = String(item?.code || item?.kind || '');
    const message = String(item?.message || item?.detail || '');
    const number = Number.isInteger(item?.templateIndex) ? item.templateIndex + 1 : index + 1;
    if (item?.summary) return `模板 ${number}：${item.summary}`;
    if (code === 'invalid-anchor') return '请保留原句的全部编号及子模板结构';
    if (code === 'ambiguous' && /permutation|assignment|multiple.*(?:owner|template)/i.test(message)) {
      return `模板 ${number}：请确认槽位或子模板的对应关系`;
    }
    if (/nested|structure|brace|branch|choice|empty|topology/i.test(code + ' ' + message)) {
      return `模板 ${number}：嵌套或可选结构发生变化`;
    }
    return `模板 ${number}：原词条数据不完整`;
  }

  return {
    reverseMapInput,
    copyAnchoredSentence,
    normalizeSmartPaste,
    contextOf,
    normalizeEmptyMarkers,
    rowIdentity,
    sameRow,
    braceGroups,
    // Exposed for fixture-level verification; callers should treat these as
    // opaque identity records rather than reconstructing slot/group links
    // from array positions.
    assignmentChoiceForGroup,
    slotCandidateSets,
    previewPlan,
    templateDiagnostic,
    exactLeafGroupAvailable,
  };
});

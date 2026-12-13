// sorcery-paratranz-review:module=30-sentences
// Pure sentence/template reconstruction.  This module deliberately has no
// network, DOM, or userscript-manager dependencies.

(function (root, factory) {
  const api = factory(root);
  if (typeof module === 'object' && module.exports) module.exports = api;
  if (root) {
    root.SorceryParaTranzSentences = api;
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.sentences = api;
  }
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function (host) {
  'use strict';

  const { normalizeRoute, physicalRoute, decodeHtmlEntities, matchingBrace, isBranchOpening, compositeKey,
    parseBraceExpr, serializeBraceExpr, rowIdentity: identityOf, rowIdentityKey, sameRow: compareRows } =
    host.SorceryParaTranz?.core || require('./15-core.js');
  const canonicalLogicalRoute = value => normalizeRoute(value).toLowerCase();
  const TOKEN_PATTERN = /⟦[^⟦⟧]+⟧/;
  const TOKEN_RE = new RegExp(TOKEN_PATTERN.source, 'g');
  const TOKEN_EXACT_RE = new RegExp(`^${TOKEN_PATTERN.source}$`);
  const TOKEN_ONE_RE = new RegExp(`^\\s*(${TOKEN_PATTERN.source})\\s*$`);
  const SLOT_PREFIX = `(${TOKEN_PATTERN.source})\\s*(?:=>|=|:)`;
  const SLOT_PREFIX_RE = new RegExp(`^${SLOT_PREFIX}`);
  const SLOT_LINE_RE = new RegExp(`^${SLOT_PREFIX}\\s*(.*?)\\s*$`);
  const COMPLETE_PREFIXES = ['完整句子：', '完整句子:'];
  const SOURCE_PREFIXES = ['Source expression:', 'Source expression：'];
  const EXAMPLE_PREFIXES = ['例句：', '例句:'];
  const EMPTY_EXAMPLE_PREFIXES = ['空值例句：', '空值例句:'];
  // One contract vocabulary serves metadata recognition and prose boundaries.
  // The Python producer exports the same read-only heading vocabulary; extra
  // provenance headings are boundaries, not added review-index schema fields.
  const CONTEXT_MACHINE_HEADERS = ['Source owner', 'Source pointer', 'Source window', 'Source execution path',
    'Source expression', 'Source ordinal', 'Source slots', 'Source literal', 'Source statement effects', 'Source frame', 'Template members',
    'Template owners', 'Template slot sources', 'Source fingerprint', 'Source guards', 'Source pointers', 'sourceWindow'];
  const CONTEXT_MACHINE_HEADER_RE = new RegExp('^(?:' + CONTEXT_MACHINE_HEADERS.join('|') + ')\\s*[:：]', 'i');
  const CONTEXT_DISPLAY_HEADERS = new Set(['legacy seed', 'parent template', 'slots', '槽位', '例句', '空值例句',
    '包含', '包含叶子', '包含槽位', '上文', '下文', '所属槽位', '所属块']);

  function isContextMachineHeader(line) {
    const initial = line.charCodeAt(0) | 32;
    return (initial === 115 || initial === 116) && CONTEXT_MACHINE_HEADER_RE.test(line);
  }

  function contextSourceField(lines, index, prefix) {
    let value = lines[index].trimStart().slice(prefix.length).replace(/^ +/, '');
    let hasContent = !!value;
    let separator = lines[index + 1] || '';
    for (let offset = index + 2; offset < lines.length; offset += 2) {
      const line = lines[offset];
      if (!line && offset === lines.length - 1) break;
      const candidate = line.trim();
      const colon = candidate.search(/[:：]/u);
      if ((colon >= 0 && CONTEXT_DISPLAY_HEADERS.has(candidate.slice(0, colon).trimEnd().toLowerCase()))
        || isContextMachineHeader(candidate)
        || (candidate[0] === '完' && COMPLETE_PREFIXES.some(marker => candidate.startsWith(marker)))
        || (candidate[0] === '⟦' && SLOT_PREFIX_RE.test(candidate))) break;
      if (hasCjkOutsideTokens(line)) return '';
      if (hasContent) value += separator;
      value += line;
      hasContent = hasContent || !!line;
      separator = lines[offset + 1] || '';
    }
    return value;
  }
  // Source expressions are English source metadata.  Ignore CJK inside an
  // occurrence marker (labels may be localized), but reject any CJK text in
  // the prose around markers.  A contaminated source expression cannot be
  // repaired by guessing the missing fixed text; callers must use the row's
  // current source instead.
  const CJK_OUTSIDE_TOKEN_RE = /[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]/u;

  function text(value) {
    return typeof value === 'string' ? value : value == null ? '' : String(value);
  }

  // Context records contain two kinds of strings: identity-bearing values
  // copied from the API and display/source values copied from the exporter.
  // Decode the latter once, but keep the former byte-for-byte stable so an
  // entity in a key/token/pointer cannot silently change row ownership.
  const METADATA_IDENTITY_FIELDS = new Set(['key', 'token', 'source_pointer']);

  function decodeMetadataRecord(value, fieldName = '') {
    if (Array.isArray(value)) return value.map(item => decodeMetadataRecord(item, fieldName));
    if (!value || typeof value !== 'object') {
      if (typeof value !== 'string' || METADATA_IDENTITY_FIELDS.has(fieldName)) return value;
      return decodeHtmlEntities(value);
    }
    return Object.fromEntries(Object.entries(value).map(([key, item]) => [key, decodeMetadataRecord(item, key)]));
  }

  function parseMetadataRecords(value) {
    const raw = text(value).trim();
    // Exported context lines may HTML-escape the JSON punctuation itself.
    // Normalize only quote entities before JSON.parse; record payload strings
    // remain encoded until decodeMetadataRecord applies their field policy.
    const candidates = [raw, raw.replace(/&(?:quot|#34);/gi, decodeHtmlEntities)];
    for (const candidate of [...new Set(candidates)]) {
      try {
        const parsed = JSON.parse(candidate);
        return Array.isArray(parsed) ? decodeMetadataRecord(parsed) : [];
      } catch (_) { /* try the next representation */ }
    }
    return [];
  }

  function field(row, names, fallback = '') {
    if (!row || typeof row !== 'object') return fallback;
    for (const name of names) {
      if (row[name] !== undefined && row[name] !== null) return row[name];
    }
    return fallback;
  }

  function tokenList(value) {
    const source = text(value);
    return source.includes('⟦') ? source.match(TOKEN_RE) || [] : [];
  }

  function withoutEmptyBranchMarkers(value) {
    // `∅` is an explicit physical empty branch in published source.  The
    // current-row UI omits only the standalone marker; literal `∅` elsewhere
    // remains untouched so it cannot be mistaken for an empty branch.
    const source = text(value);
    return source.includes('∅') ? source.replace(/([{|])∅(?=[|}])/g, '$1') : source;
  }

  function sourceShapeForRaw(value) {
    return withoutEmptyBranchMarkers(value).replace(/\|}/g, '}').replace(/\s+/g, ' ').trim();
  }

  function contextRawFullSentence(context, fallback = '') {
    const ui = text(fallback || context?.fullSentence).trim();
    const raw = text(context?.rawFullSentence).trim();
    if (!raw || hasCjkOutsideTokens(raw)) return ui;
    if (raw === ui || !ui || sourceShapeForRaw(raw) === sourceShapeForRaw(ui)) return raw;
    return ui;
  }

  function hasCjkOutsideTokens(value) {
    const source = text(value);
    if (!source.includes('⟦')) return CJK_OUTSIDE_TOKEN_RE.test(source);
    let end = 0;
    for (const match of source.matchAll(TOKEN_RE)) {
      if (CJK_OUTSIDE_TOKEN_RE.test(source.slice(end, match.index))) return true;
      end = match.index + match[0].length;
    }
    return CJK_OUTSIDE_TOKEN_RE.test(source.slice(end));
  }

  function safeSourceExpression(value, fallback = '') {
    const candidate = text(value).trim();
    if (candidate && !hasCjkOutsideTokens(candidate)) return candidate;
    const safeFallback = text(fallback).trim();
    return safeFallback && !hasCjkOutsideTokens(safeFallback) ? safeFallback : '';
  }

  function contextSourceExpression(context, fallback = '') {
    const candidate = text(context && context.sourceExpression).trim();
    return candidate ? safeSourceExpression(candidate, fallback) : '';
  }

  function contextFullSentence(context, fallback = '') {
    return safeSourceExpression(context && context.fullSentence, fallback);
  }

  function parseSlotLine(line, allowCjk = false) {
    const match = text(line).trim().match(SLOT_LINE_RE);
    if (!match) return null;
    if (match[2] === '〔动态片段〕') return { token: match[1], expression: match[1], dynamicPlaceholder: true };
    const expression = match[2].trim() === '' ? match[1] : sourceMetadataText(match[2]).replace(/∅/g, '').trim();
    // A copied Chinese rendering in slot metadata is not a source expression.
    // Keep CJK labels inside ⟦…⟧ legal, but reject prose outside the marker so
    // no later positional reconstruction can turn it into an English leaf.
    if (!allowCjk && hasCjkOutsideTokens(expression)) return null;
    return { token: match[1], expression };
  }

  function choiceBounds(source, unwrapBranch = true) {
    if (source[0] !== '{' || matchingBrace(source) !== source.length - 1) return null;
    const branch = isBranchOpening(source, 0);
    const start = branch && unwrapBranch ? 2 : 1;
    return { start, end: source.length - start, branch };
  }

  function alternativeRanges(value, unwrapBranch = true, literalRanges = []) {
    const source = text(value);
    const bounds = choiceBounds(source, unwrapBranch);
    if (!bounds) return [{ start: 0, end: source.length, value: source }];
    const result = [];
    let depth = 0, start = bounds.start;
    for (let index = start; index < bounds.end; index++) {
      const literal = literalRanges.find(range => range.start === index);
      if (literal) { index = literal.end - 1; continue; }
      if (source[index] === '{') depth++;
      else if (source[index] === '}') depth--;
      else if (source[index] === '|' && depth === 0) {
        result.push({ start, end: index, value: source.slice(start, index) });
        start = index + 1;
      }
    }
    result.push({ start, end: bounds.end, value: source.slice(start, bounds.end) });
    return result;
  }

  function splitAlternatives(value, unwrapBranch = true) {
    return alternativeRanges(text(value).trim(), unwrapBranch).map(range => range.value);
  }

  function outerBraceExpressions(value) {
    const result = [];
    const opening = text(value).indexOf('{');
    if (opening < 0) return result;
    let depth = 0;
    let start = -1;
    let quoted = false;
    let escaped = false;
    let json = false;
    for (let index = opening; index < value.length; index += 1) {
      const character = value[index];
      if (json && quoted) {
        if (escaped) escaped = false;
        else if (character === '\\') escaped = true;
        else if (character === '"') quoted = false;
        continue;
      }
      if (json && character === '"') { quoted = true; continue; }
      if (character === '{') {
        if (depth === 0) { start = index; json = /^\{\s*"/.test(value.slice(index)); }
        depth += 1;
      } else if (character === '}' && depth > 0) {
        depth -= 1;
        if (depth === 0 && start >= 0) {
          result.push(value.slice(start, index + 1));
          start = -1;
          json = false;
        }
      }
    }
    return result;
  }

  // Some contexts serialize a condition as JSON. Interpret only its render
  // branches, never its predicate or executable functions. Unknown nodes are
  // left untouched so they cannot silently turn into an empty branch.
  function opaqueSourceCall(node) {
    const params = node.params;
    const argument = value => JSON.stringify(value).replace(/[{}]/g,
      character => character === '{' ? '\\u007b' : '\\u007d');
    const args = params && typeof params === 'object' && !Array.isArray(params)
      ? Object.entries(params).map(([key, value]) => key + '=' + argument(value)).join(', ')
      : params === undefined ? '' : argument(params);
    return '{BuildingBlock:' + node.buildingBlock + (args ? '(' + args + ')' : '') + '}';
  }

  function symbolicSourceNode(node) {
    if (typeof node === 'string') return node;
    if (Array.isArray(node)) return node.map(symbolicSourceNode).join('');
    if (!node || typeof node !== 'object') return '';
    if (owns(node, 'condition')) return '{' + symbolicSourceNode(node.then || []) + '|'
      + symbolicSourceNode(node.otherwise || []) + '}';
    const kind = ['sequence', 'cycle', 'random', 'tag'].find(name => Array.isArray(node[name]));
    if (kind) return (kind === 'tag' ? '[' : '{') + node[kind].map(symbolicSourceNode).join('|')
      + (kind === 'tag' ? ']' : '}');
    if (typeof node.buildingBlock === 'string') return opaqueSourceCall(node);
    if (Object.keys(node).some(key => ['divert', 'set', 'action', 'doFuncs', 'comment', 'illustration', 'option', 'debugOnlyOption', 'userInfo'].includes(key))) return '';
    throw new Error('unsupported source metadata');
  }

  function sourceMetadataText(value, opaque = false) {
    let source = text(value);
    if (!opaque && source.includes('&')) source = decodeHtmlEntities(source);
    if (!source.includes('{') || !/\{\s*"/.test(source)) return source;
    const render = opaque ? symbolicSourceNode : node => {
      if (typeof node === 'string') return node;
      if (Array.isArray(node)) return node.map(render).join('');
      if (node && typeof node === 'object' && owns(node, 'condition')
        && Object.keys(node).every(key => ['condition', 'then', 'otherwise'].includes(key))
        && (!owns(node, 'then') || Array.isArray(node.then))
        && (!owns(node, 'otherwise') || Array.isArray(node.otherwise)))
        return '{' + render(node.then || []) + '|' + render(node.otherwise || []) + '}';
      throw new Error('unsupported source metadata');
    };
    // Decode exactly one HTML layer before parsing optional JSON branch
    // metadata. A second pass would turn an original `&amp;lt;` into `<`.
    if (opaque) {
      let result = '', cursor = 0;
      for (let offset = 0; offset < source.length; offset++) {
        if (!/^\{\s*"/.test(source.slice(offset))) continue;
        const expression = outerBraceExpressions(source.slice(offset))[0];
        if (!expression) continue;
        try {
          const replacement = render(JSON.parse(expression));
          result += source.slice(cursor, offset) + replacement;
          offset += expression.length - 1;
          cursor = offset + 1;
        } catch (_) { /* unknown payload remains evidence */ }
      }
      return result + source.slice(cursor);
    }
    for (const expression of outerBraceExpressions(source)) {
      if (!/^\{\s*"/.test(expression)) continue;
      try { source = source.replace(expression, render(JSON.parse(expression))); } catch (_) { /* retain evidence */ }
    }
    return source;
  }

  const owns = (value, key) => Object.prototype.hasOwnProperty.call(value, key);
  const hasSourceLocation = proof => proof && typeof proof.source_pointer === 'string' && proof.source_pointer
    && typeof proof.source_owner === 'string' && proof.source_owner;

  /**
   * Parse the machine-readable context attached to one ParaTranz row.
   *
   * `slots` is an ordered array so a preview can display source order, while
   * `slotMap` is convenient for identity-preserving token replacement.
   */
  const rowContexts = new WeakMap();

  function readContextProof(line, metadata) {
    if (line.startsWith('Template ')) {
      const header = line.match(/^Template (members|owners|slot sources):\s*(.*)$/);
      if (!header) return false;
      const name = { members: 'templateMembers', owners: 'templateOwners', 'slot sources': 'templateSlotSources' }[header[1]];
      metadata[name] = parseMetadataRecords(header[2]);
      return true;
    }
    if (line.startsWith('Source pointer:')) {
      metadata.sourcePointer = line.slice('Source pointer:'.length).trim();
      return true;
    }
    if (line.startsWith('Source window:')) {
      try {
        const window = JSON.parse(line.slice('Source window:'.length));
        if (Array.isArray(window) && window.length === 2 && window.every(Number.isInteger)
          && window[0] >= 0 && window[1] > window[0]) metadata.sourceWindow = window;
      } catch (_) { /* invalid metadata cannot authorize an edge */ }
      return true;
    }
    const proof = line.match(/^Source (slots|literal):\s*(.*)$/);
    if (!proof) return false;
    try {
      const value = JSON.parse(proof[2]);
      if (proof[1] === 'literal') {
        if (hasSourceLocation(value)) metadata.sourceLiteral = value;
      } else if (Array.isArray(value)
        && value.every(slot => hasSourceLocation(slot) && typeof slot.token === 'string' && owns(slot, 'source_node'))
        && new Set(value.map(slot => slot.token)).size === value.length) metadata.sourceSlots = value;
    } catch (_) { /* malformed evidence cannot authorize an occurrence */ }
    return true;
  }

  function repairSourceSlots(slots, source, original) {
    const tokens = tokenList(original);
    const expressions = outerBraceExpressions(source);
    if (!tokens.length || tokens.length !== expressions.length) return;
    let skeleton = source.trim();
    expressions.forEach((expression, offset) => { skeleton = skeleton.replace(expression, tokens[offset]); });
    if (skeleton === original && !expressions.some(hasCjkOutsideTokens)) {
      slots.splice(0, slots.length, ...expressions.map((expression, index) => ({
        token: tokens[index], expression: expression.replace(/∅/g, '').trim(),
      })));
    }
  }

  function parseRowContext(rowOrContext) {
    const row = rowOrContext && typeof rowOrContext === 'object' && !Array.isArray(rowOrContext)
      ? rowOrContext : { context: rowOrContext };
    const contextValue = row.context ?? row.rowContext;
    // Reconstruction also passes sentence-shaped rows whose context is the
    // parsed object. Its raw text remains the source of context metadata.
    const raw = contextValue && typeof contextValue === 'object' && typeof contextValue.raw === 'string'
      ? contextValue.raw : text(contextValue);
    const original = rowOriginal(row);
    const key = rowKey(row);
    const cached = rowContexts.get(row);
    if (cached?.raw === raw && cached.original === original && cached.key === key) return cached.parsed;
    const physicalLines = raw.split(/(\r\n|\r|\n)/);
    let fullSentence = '';
    let fullSentenceDecoded = false;
    let sourceExpression = '';
    let example = '';
    let emptyExample = '';
    let inSlots = false;
    let sourceExpressionRejected = false;
    let slotExpressionRejected = false;
    const slots = [];
    // Older body-template exports put the *translated* leaf alternatives in
    // Slots while leaving the body source in `original`.  These values must
    // never become source expressions, but retaining their token identity lets
    // the legacy target-only compatibility path pair them with the following
    // complete sentence without falling back to a mixed legacy leaf view.
    const targetSlots = [];
    const ownerTokens = [];
    const metadata = { templateMembers: null, templateOwners: null, templateSlotSources: [], sourcePointer: '', sourceWindow: null };
    for (let index = 0; index < physicalLines.length; index += 2) {
      const line = physicalLines[index];
      const trimmed = line.trim();
      if (!trimmed) continue;
      const sourceHeader = trimmed.startsWith('Source ');
      if (inSlots && isContextMachineHeader(trimmed)) inSlots = false;
      if ((sourceHeader || trimmed.startsWith('Template ')) && readContextProof(trimmed, metadata)) continue;
      if (trimmed[0] === '例' || trimmed[0] === '空') {
        const isEmpty = trimmed[0] === '空';
        const prefix = (isEmpty ? EMPTY_EXAMPLE_PREFIXES : EXAMPLE_PREFIXES).find(value => trimmed.startsWith(value));
        if (prefix) {
          const value = trimmed.slice(prefix.length).trim();
          const display = value.includes('&') ? decodeHtmlEntities(value) : value;
          if (isEmpty) emptyExample = display;
          else example = display;
          continue;
        }
      }
      const completePrefix = trimmed[0] === '完' && COMPLETE_PREFIXES.find(prefix => trimmed.startsWith(prefix));
      if (completePrefix) {
        const complete = contextSourceField(physicalLines, index, completePrefix);
        if (complete) {
          fullSentence = complete;
          fullSentenceDecoded = false;
        }
        continue;
      }
      const sourcePrefix = sourceHeader && SOURCE_PREFIXES.find(prefix => trimmed.startsWith(prefix));
      if (sourcePrefix) {
        const candidate = sourceMetadataText(contextSourceField(physicalLines, index, sourcePrefix));
        if (hasCjkOutsideTokens(candidate)) {
          // Keep the marker's slot labels available, but never let a copied
          // Chinese rendering become the sentence source.
          sourceExpression = '';
          sourceExpressionRejected = true;
          continue;
        }
        sourceExpression = candidate;
        sourceExpressionRejected = false;
        if (!fullSentence) {
          fullSentence = sourceExpression;
          fullSentenceDecoded = true;
        }
        continue;
      }
      // Compact uploads retain the visible slot expressions under 包含槽位;
      // older exports use Slots or 包含叶子 for the same source-only field.
      if (/^(?:Slots|包含叶子|包含槽位)\s*[:：]/i.test(trimmed)) {
        inSlots = true;
        continue;
      }
      if (inSlots) {
        const parsed = parseSlotLine(line);
        if (parsed) {
          if (!slots.some(slot => slot.token === parsed.token)) slots.push(parsed);
        } else if (SLOT_PREFIX_RE.test(trimmed)) {
          slotExpressionRejected = true;
          const target = parseSlotLine(line, true);
          if (target && !targetSlots.some(slot => slot.token === target.token)) targetSlots.push(target);
        }
      }
      if (trimmed.includes('所属槽位')) {
        for (const match of trimmed.matchAll(/所属槽位\s*[:：]\s*(⟦[^⟦⟧]+⟧)/g)) {
          if (!ownerTokens.includes(match[1])) ownerTokens.push(match[1]);
        }
      }
    }
    fullSentence = safeSourceExpression(fullSentence || field(row, ['fullSentence', 'full_sentence', 'completeSentence', 'sentence'], ''));
    if (!fullSentence && sourceExpression) {
      fullSentence = safeSourceExpression(sourceExpression);
      fullSentenceDecoded = true;
    }
    if (fullSentence && !fullSentenceDecoded) fullSentence = sourceMetadataText(fullSentence);
    // Multiline physical literals own every line; the legacy context parser
    // cannot replace them with the first line of a human-readable section.
    const sourceValue = field(row, ['original', 'source'], '');
    const physicalSource = text(sourceValue);
    const originalTokens = tokenList(original);
    const template = key.endsWith('__') && TEMPLATE_SUFFIX_RE.test(key);
    if (!template && !originalTokens.length
      && !metadata.sourceWindow && !Array.isArray(metadata.templateMembers)
      && !Array.isArray(metadata.templateOwners)
      && (/[\r\n]/u.test(physicalSource)
        || metadata.sourceLiteral?.source_node === physicalSource
        || (metadata.sourcePointer && sourceKey(sourceExpression) === sourceKey(physicalSource)))) {
      fullSentence = physicalSource;
      fullSentenceDecoded = true;
    }
    const parsedFullSentence = fullSentence;
    // Some exports retain the complete physical expression (including `∅`)
    // only in `Source expression:` while the human-readable complete sentence
    // has already flattened those branches.  Keep that raw expression only
    // when it has the same fixed skeleton; a token skeleton must never replace
    // a wider complete context.
    const rawCandidate = safeSourceExpression(sourceExpression);
    const rawFullSentence = rawCandidate && parsedFullSentence
      && sourceShapeForRaw(rawCandidate) === sourceShapeForRaw(parsedFullSentence)
      && rawCandidate.length >= parsedFullSentence.length
      ? rawCandidate : parsedFullSentence;
    fullSentence = !originalTokens.length && parsedFullSentence === original
      ? parsedFullSentence : withoutEmptyBranchMarkers(parsedFullSentence);
    if (!fullSentence) {
      fullSentence = safeSourceExpression(physicalSource);
      fullSentenceDecoded = false;
    }
    if (sourceExpressionRejected) {
      // The row's current source is the only lossless fallback.  Prefer it
      // over the rejected context line even when the context had no complete
      // sentence section of its own.
      const currentSource = physicalSource.trim();
      if (currentSource && !hasCjkOutsideTokens(currentSource)) {
        sourceExpression = currentSource;
        if (!fullSentence || hasCjkOutsideTokens(fullSentence)) fullSentence = currentSource;
      }
    }
    // Older exports had a complete sentence with inline {a|b} choices but no
    // explicit Slots section.  Pair those choices with the direct ⟦Name:NN⟧
    // markers positionally so the newer template row remains reconstructable.
    if (!slots.length && !slotExpressionRejected && fullSentence) {
      const directTokens = sourceValue ? originalTokens : tokenList(fullSentence);
      const expressions = directTokens.length ? outerBraceExpressions(fullSentence) : [];
      for (let index = 0; index < Math.min(directTokens.length, expressions.length); index += 1) {
        if (!hasCjkOutsideTokens(expressions[index])) {
          slots.push({ token: directTokens[index], expression: expressions[index] });
        }
      }
    }
    // Keep supplied source-slot evidence before the legacy display repair.
    // An exact child binding must not erase known contradictory call params.
    const suppliedSourceSlots = slots.map(slot => ({ ...slot }));
    // The complete source expression can repair lossy slot metadata only if
    // substituting its outer expressions recreates this exact fixed skeleton.
    // Count alone or matching prose is insufficient to bind a slot.
    if (sourceExpression) repairSourceSlots(slots, sourceExpression, original);
    const slotMap = Object.create(null);
    for (const slot of slots) slotMap[slot.token] = slot.expression;
    const parsed = {
      ...metadata,
      templateMetadataVersion: 1,
      raw,
      example,
      emptyExample,
      fullSentence,
      rawFullSentence: rawFullSentence || fullSentence,
      sourceExpression,
      source: fullSentence,
      sentence: fullSentence,
      slots,
      ownerTokens,
      slotMap,
      suppliedSourceSlots,
      tokens: slots.map(slot => slot.token),
      targetSlots,
      isBodyTemplate: Boolean(sourceExpression || slots.length
        || (template && (targetSlots.length || metadata.sourcePointer || Array.isArray(metadata.templateOwners)))),
    };
    if (row === rowOrContext) rowContexts.set(row, { raw, original, key, parsed });
    return parsed;
  }

  function currentRowContext(rowOrContext) {
    return parseRowContext(rowOrContext);
  }

  function hasChinese(value) {
    return /[\u3400-\u9fff]/u.test(value);
  }

  function usefulTranslation(value, original) {
    const translation = text(value).trim();
    // Punctuation is a real translation for punctuation-only source rows.
    // Removing tokens first still rejects empty/token-only skeletons, while
    // allowing values such as `，` to participate in the exact row binding.
    if (!translation || !translation.replace(TOKEN_RE, '').trim()) return false;
    const source = text(original).trim();
    // Empty/token-only rows and copied source skeletons are not translations.
    if (TOKEN_ONE_RE.test(translation) || translation === source) return false;
    return true;
  }

  function replaceFirst(value, fragment, replacement) {
    if (!fragment) return value;
    const index = value.indexOf(fragment);
    return index < 0 ? value : value.slice(0, index) + replacement + value.slice(index + fragment.length);
  }

  function replaceTokenIdentity(value, tokenValues) {
    return value.replace(TOKEN_RE, token => tokenValues[token] === undefined ? token : tokenValues[token]);
  }

  function sourceKey(value) {
    return text(value).replace(/\r\n?/g, '\n').trim();
  }

  // Same whitespace set as packager/core.py and template_compiler.py.
  const DELETE_WHITESPACE = '[\\t-\\r \\u0085\\u00a0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000]';
  const onlyDeleteWhitespace = new RegExp(`^${DELETE_WHITESPACE}*$`);
  const draftEdges = new RegExp(`^${DELETE_WHITESPACE}+|${DELETE_WHITESPACE}+$`, 'g');
  const suppliedTranslation = row => field(row, ['translation', 'translated'], null);

  function effectiveStage(row) {
    const stage = Number(row?.stage ?? 0);
    return stage === 0 && suppliedTranslation(row) === ' ' ? 1 : stage;
  }

  function normalizeTargetText(row) {
    const value = text(suppliedTranslation(row));
    return effectiveStage(row) > 0 && onlyDeleteWhitespace.test(value) ? '' : value;
  }

  function rowUsesTranslation(row) {
    const stage = effectiveStage(row);
    const supplied = suppliedTranslation(row);
    if (typeof supplied !== 'string' || !(stage >= 0)) return false;
    if (stage > 0) return true;
    const draft = supplied.replace(draftEdges, '');
    return draft !== '' && draft !== text(field(row, ['original', 'source'], '')).replace(draftEdges, '');
  }

  function rowTranslation(row) {
    return effectiveStage(row) >= 0 ? normalizeTargetText(row).trim() : '';
  }

  function rowOriginal(row) {
    return text(row?.original ?? row?.source).trim();
  }

  function rowIsActive(row) {
    return rowUsesTranslation(row) && !approvedEmpty(row);
  }

  function approvedEmpty(row) {
    return effectiveStage(row) > 0 && typeof suppliedTranslation(row) === 'string' && normalizeTargetText(row) === '';
  }

  const TEMPLATE_SUFFIX_RE = /(?:^|\.)__(template|postpositive_template|body(?:_template)?)__$/i;

  function isCanonicalTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1].toLowerCase() === 'template';
  }

  function isPostpositiveTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1].toLowerCase() === 'postpositive_template';
  }

  function isTemplateRow(row) {
    return TEMPLATE_SUFFIX_RE.test(rowKey(row));
  }

  function translatedTemplate(row, allowFixed = false) {
    if (!rowUsesTranslation(row)) return '';
    const value = rowTranslation(row);
    if (!value) return '';
    const context = row && (row.__ptContext || currentRowContext(row));
    const actual = tokenList(value);
    if (!validTargetTokens(row, context, tokenList(rowOriginal(row)), actual)) return '';
    return actual.length || allowFixed || isTemplateRow(row) ? value : '';
  }

  function validTargetTokens(row, context, expected, actual) {
    if (new Set(actual).size !== actual.length || actual.some(token => !expected.includes(token))) return false;
    if (actual.length === expected.length) return true;
    if (!(effectiveStage(row) > 0) || !isTemplateRow(row)) return false;
    if (!context.sourcePointer && !Array.isArray(context.templateMembers)
      && (templateAddress(row) || /(?:^|\n)\s*包含槽位[：:]/.test(context.raw))) return true;
    return authoredParentOmission(row, context, expected, actual);
  }

  function authoredParentOmission(row, context, expected, actual) {
    // Approval binds the author's complete current window, not one leaf or
    // arbitrary stale context. Never infer shared selectors from English.
    if (!(Number(row?.stage) > 0) || !isTemplateRow(row) || !context?.sourcePointer
      || !Array.isArray(context.sourceWindow) || !Array.isArray(context.templateMembers)
      || !usefulTranslation(rowTranslation(row), rowOriginal(row))
      || actual.some(token => !expected.includes(token))
      || new Set(actual).size !== actual.length) return false;
    const missing = expected.filter(token => !actual.includes(token));
    if (!missing.length) return false;
    const sources = context.templateSlotSources || [];
    if (sources.length !== expected.length || expected.some(token =>
      sources.filter(slot => slot.token === token).length !== 1)) return false;
    const nodes = new Map((context.sourceSlots || []).map(slot => [slot.token, slot]));
    const selector = token => {
      const proof = nodes.get(token), pointer = sources.find(slot => slot.token === token)?.source_pointer;
      if (!proof || proof.source_pointer !== pointer
        || !pointer.startsWith(context.sourcePointer.replace(/\/$/u,'') + '/')) return null;
      const ordinal = Number(pointer.slice(context.sourcePointer.length + 1).split('/')[0]);
      if (!Number.isInteger(ordinal) || ordinal < context.sourceWindow[0]
        || ordinal >= context.sourceWindow[1]) return null;
      const node=proof.source_node;
      if (!node || Array.isArray(node) || typeof node !== 'object' || !node.condition
        || Object.keys(node).some(key => !['condition','then','otherwise'].includes(key))) return null;
      const literal=branch => typeof branch === 'string' ? branch
        : Array.isArray(branch) && branch.every(part=>typeof part==='string') ? branch.join('') : null;
      const yes=literal(node.then), no=literal(node.otherwise);
      return yes !== null && no !== null ? {proof,condition:JSON.stringify(node.condition),yes,no} : null;
    };
    for (const token of missing) {
      const omitted=selector(token);
      if (!omitted) return false;
      if (!actual.length && [omitted.yes.trim().toLowerCase(),omitted.no.trim().toLowerCase()]
        .join('|') === 'anyone|any man') continue;
      const pronouns=/^(?:she|he|her|him|his|hers)$/iu;
      if (!pronouns.test(omitted.yes.trim()) || !pronouns.test(omitted.no.trim())) return false;
      if (!actual.some(keptToken => {
        const kept=selector(keptToken);
        return kept && kept.condition===omitted.condition
          && kept.proof.source_owner===omitted.proof.source_owner
          && kept.yes.toLowerCase()===omitted.yes.toLowerCase()
          && kept.no.toLowerCase()===omitted.no.toLowerCase();
      })) return false;
    }
    return true;
  }

  function authorTargetIssue(row) {
    const context=row.__ptContext || currentRowContext(row), target=rowTranslation(row);
    if (approvedEmpty(row)) return null;
    const expected=tokenList(rowOriginal(row)), actual=tokenList(target);
    if (!(effectiveStage(row)>0) || !rowUsesTranslation(row) || !isTemplateRow(row) || !expected.length
      || validTargetTokens(row,context,expected,actual)) return null;
    return {key:rowKey(row),translation:text(field(row,['translation','translated'],'')),
      missingTokens:expected.filter(token=>!actual.includes(token)),
      reason:context.sourceSlots?.length ? 'unproven-dynamic-omission' : 'source-proof-required'};
  }

  function hasUntranslatedWords(source, value) {
    if (!/[A-Za-z]/.test(value)) return false;
    // Symbolic calls retain source names/argument identity, not untranslated
    // prose. Compare only displayed literal text on both sides.
    const prose = input => sourceMetadataText(text(input), true)
      .replace(/\{BuildingBlock:[^{}]+\}/g, '').replace(/<[^>]*>/g, '');
    const words = prose(source).match(/[A-Za-z][A-Za-z']*/g) || [];
    const translated = prose(value);
    return words.some(word => word.length > 2 && word.toLowerCase() !== 'br' && translated.includes(word));
  }

  function sourceVariants(value) {
    const source = sourceKey(value);
    const variants = [source];
    // Include nested choice leaves as well as the outer alternatives.  A slot
    // may contain a choice such as `{{hit|force} you {staggering|backward}|…}`;
    // indexing only the first level leaves `hit`/`staggering` rows unowned.
    const visit = expression => {
      for (const brace of outerBraceExpressions(expression)) {
        variants.push(brace);
        for (const alternative of splitAlternatives(brace)) {
          const normalized = sourceKey(alternative);
          if (normalized) variants.push(normalized);
          visit(alternative);
        }
      }
    };
    visit(source);
    return [...new Set(variants.filter(Boolean))];
  }

  function translatedLeaf(source, scope) {
    const exact = sourceKey(source);
    const rows = scope?.rowsByOriginal instanceof Map
      ? (scope.rowsByOriginal.get(exact) || [])
      : (scope?.rows || []).filter(row => sourceKey(rowOriginal(row)) === exact);
    if (!rows.length) return { found: false, value: '' };
    if (scope?.exactContract && rows.length !== 1) return { found: false, value: '' };
    const occurrence = scope.cursors.get(exact) || 0;
    if (occurrence >= rows.length) return { found: false, value: '' };
    const row = rows[occurrence];
    scope.cursors.set(exact, occurrence + 1);
    return { found: true, value: rowIsActive(row) ? rowTranslation(row) : '', row };
  }

  function noteFallback(fallback, source) {
    if (!fallback) return;
    fallback.used = true;
    const value = sourceKey(source);
    if (value && !fallback.leaves.includes(value)) fallback.leaves.push(value);
  }

  function renderOnlyEdges(value) {
    const source = sourceKey(value);
    if (!source.includes('<')) return { prefix: '', content: source, suffix: '' };
    const prefix = source.match(/^(?:<br\s*\/?>\s*)+/i)?.[0] || '';
    const rest = source.slice(prefix.length);
    const suffix = rest.match(/(?:\s*<br\s*\/?>)+$/i)?.[0] || '';
    return { prefix, content: rest.slice(0, rest.length - suffix.length), suffix };
  }

  function resolveExpression(expression, index, stack, fallback, scope, preserveOptionSpacing = false) {
    const source = text(expression).trim();
    if (source === '∅') return '';
    if (!source) return '';
    const seen = stack || new Set();
    if (seen.has(source)) {
      if (fallback?.bodyDisplays) fallback.bodyDisplays = null;
      return '';
    }
    seen.add(source);

    const child = scope?.childByExpanded instanceof Map
      ? (scope.childByExpanded.get(sourceKey(source)) || [])[0]
      : (scope?.childBodies || []).find(row => sourceKey(expandedBodySource(row)) === sourceKey(source));
    if (child && scope?.preferChildBodies) {
      // The child's own slot may have this exact expanded expression. It is
      // a new body scope, not expression recursion; resolveBody keeps the
      // occurrence-identity guard that still rejects actual body cycles.
      seen.delete(source);
      if (approvedEmpty(child)) return '';
      const nested = resolveBody(child, index, new Set(seen), fallback, true);
      return nested || (fallback ? source : '');
    }


    let direct = translatedLeaf(source, scope);
    const edges = !direct.found && source.includes('<') ? renderOnlyEdges(source) : null;
    const wrapped = edges && (edges.prefix || edges.suffix);
    if (wrapped) direct = translatedLeaf(edges.content, scope);
    if (direct.found && approvedEmpty(direct.row)) {
      seen.delete(source);
      return wrapped ? edges.prefix + edges.suffix : '';
    }
    if (direct.found && direct.value && !tokenList(direct.value).length) {
      seen.delete(source);
      return wrapped ? edges.prefix + direct.value + edges.suffix : direct.value;
    }
    if (direct.found && !direct.value) {
      seen.delete(source);
      noteFallback(fallback, source);
      return fallback ? source : '';
    }

    if (child) {
      seen.delete(source);
      if (approvedEmpty(child)) return '';
      const nested = resolveBody(child, index, new Set(seen), fallback, true);
      return nested || (fallback ? source : '');
    }

    if (choiceBounds(source)) {
      let complete = true;
      // Match an exact owned scalar before treating its literal pipe as syntax.
      const literalRanges = (scope?.rows || []).flatMap(row => {
        const original = rowOriginal(row);
        if (!original.includes('|') || /[{}]/.test(original)) return [];
        const start = source.indexOf(original);
        if (start < 1 || source.indexOf(original, start + 1) >= 0
          || !/[{|]$/.test(source.slice(0, start).trimEnd())
          || !/^[}|]/.test(source.slice(start + original.length).trimStart())) return [];
        return [{ start, end: start + original.length }];
      });
      const rendered = alternativeRanges(source, true, literalRanges).map(({ value: alternative }) => {
        if (!alternative.trim()) return '';
        const nested = resolveExpression(alternative, index, new Set(seen), fallback, scope);
        if (!nested) {
          const key = sourceKey(alternative);
          const leaves = scope?.rowsByOriginal?.get(key) || [];
          const occurrence = Math.max(0, (scope?.cursors?.get(key) || 1) - 1);
          if (approvedEmpty(leaves[occurrence])) return '';
          complete = false;
          noteFallback(fallback, alternative);
          return alternative;
        }
        // An untranslated branch retains its source boundary whitespace;
        // trimming it here can join a missing leaf directly to fixed prose.
        return nested === alternative.trim() || preserveOptionSpacing
          ? alternative.replace(alternative.trim(), () => nested) : nested;
      });
      // Preserve every choice, including an intentionally empty final branch.
      if (complete || fallback) {
        seen.delete(source);
        return '{' + rendered.join('|') + '}';
      }
    }
    const rendered = resolveMixedExpression(source, index, seen, fallback, scope);
    seen.delete(source);
    return rendered;
  }

  function resolveMixedExpression(source, index, seen, fallback, scope) {
    let rendered = '';
    let changed = false;
    let cursor = 0;
    for (const nested of outerBraceExpressions(source)) {
      const start = source.indexOf(nested, cursor);
      const end = start + nested.length;
      const adjacent = source[start - 1] === '}' || source[end] === '{';
      const replacement = resolveExpression(nested, index, new Set(seen), fallback, scope, adjacent);
      rendered += source.slice(cursor, start) + (replacement || nested);
      cursor = end;
      if (replacement) changed = true;
    }
    rendered += source.slice(cursor);
    if (scope?.exactContract) {
      if (changed) return rendered;
      noteFallback(fallback, source);
      return fallback ? source : '';
    }
    const leafRows = scope?.activeLeafRows || (scope?.rows || [])
      .filter(row => rowIsActive(row) && !tokenList(rowTranslation(row)).length)
      .sort((left, right) => rowOriginal(right).length - rowOriginal(left).length);
    for (const row of leafRows) {
      const original = rowOriginal(row);
      if (!original || rendered.indexOf(original) < 0) continue;
      rendered = rendered.split(original).join(rowTranslation(row));
      changed = true;
    }
    if (changed && (!hasUntranslatedWords(source, rendered) || fallback)) return rendered;
    if (fallback) {
      noteFallback(fallback, source);
      return source;
    }
    return '';
  }

  // A resolver is local to one rebuild. Its source index is complete before
  // body rendering starts, so a cached lexical lookup cannot outlive that
  // snapshot or borrow the candidates of another file/rebuild.
  const completeBranchSourcesByIndex = new WeakMap();
  function completeBranchCandidateRows(index, expression, members) {
    if (members) return members;
    const choices = outerBraceExpressions(expression).filter(choice => splitAlternatives(choice).length > 1);
    if (!choices.length) return index.byOriginal.get(expression) || [];
    const prefix = expression.slice(0, expression.indexOf(choices[0]));
    // A leading choice supplies no fixed prefix. Retain the exact full scan
    // in that case; the branch proof below still decides admission.
    if (!prefix) return index.rows;
    let sources = completeBranchSourcesByIndex.get(index);
    if (!sources) {
      sources = [...index.byOriginal.keys()].sort();
      completeBranchSourcesByIndex.set(index, sources);
    }
    let lower = 0, upper = sources.length;
    while (lower < upper) {
      const middle = (lower + upper) >>> 1;
      if (sources[middle] < prefix) lower = middle + 1;
      else upper = middle;
    }
    const candidates = [];
    for (let position = lower; position < sources.length && sources[position].startsWith(prefix); position++)
      candidates.push(...index.byOriginal.get(sources[position]));
    return candidates;
  }

  function completeBranchFallbackRow(index, body, source) {
    const members = index.membersByBody.get(body);
    const approved = row => {
      return row !== body && rowIsActive(row) && !index.bodySet.has(row)
        && sameIndexedFile(index, body, row)
        && (index.exactOccurrences.get(exactOccurrenceKey(row)) || []).length === 1
        && (!members || members.includes(row))
        && /[\u3400-\u9fff]/u.test(rowTranslation(row));
    };
    const normalizedSource = sourceKey(source);
    const choicesByExpression = new Map();
    const matchesBranch = candidate => {
      const target = sourceKey(rowOriginal(candidate));
      const memo = new Map();
      // Follow only positions in the candidate, preserving fixed text and
      // admitting nested choices through their declared options.
      const match = (expression, offset) => {
        const key = compositeKey(expression, offset);
        if (memo.has(key)) return memo.get(key);
        const ends = new Set();
        memo.set(key, ends);
        if (target.startsWith(expression, offset)) ends.add(offset + expression.length);
        let choices = choicesByExpression.get(expression);
        if (!choices) {
          choices = outerBraceExpressions(expression).filter(choice => splitAlternatives(choice).length > 1);
          choicesByExpression.set(expression, choices);
        }
        if (!choices.length) return ends;
        let positions = new Set([offset]);
        let cursor = 0;
        for (const choice of choices) {
          const start = expression.indexOf(choice, cursor);
          const literal = expression.slice(cursor, start);
          const next = new Set();
          for (const position of positions) {
            if (!target.startsWith(literal, position)) continue;
            const at = position + literal.length;
            if (target.startsWith(choice, at)) next.add(at + choice.length);
            for (const option of splitAlternatives(choice))
              for (const end of match(option === '∅' ? '' : option, at)) next.add(end);
          }
          positions = next;
          if (!positions.size) break;
          cursor = start + choice.length;
        }
        const tail = expression.slice(cursor);
        for (const position of positions)
          if (target.startsWith(tail, position)) ends.add(position + tail.length);
        return ends;
      };
      return match(normalizedSource, 0).has(target.length);
    };
    const candidates = completeBranchCandidateRows(index, normalizedSource, members).filter(approved).filter(matchesBranch);
    return candidates.length === 1 ? candidates[0] : null;
  }

  function fallbackBodyTemplate(body, index, context, values, bindings, fallback) {
    const original = rowOriginal(body);
    if (isCanonicalTemplateRow(body) || Array.isArray(context.templateMembers)
      || (isTemplateRow(body) && bindings.length && (!rowUsesTranslation(body) || rowTranslation(body) === original))) {
      if (fallback) {
        fallback.used = true;
        fallback.targetTemplate = true;
      }
      if (original) return original;
    }
    const fullSentence = contextFullSentence(context, original);
    const source = contextSourceExpression(context, original) || fullSentence || original;
    let template = source;
    for (const token of tokenList(template)) {
      if (values[token] !== undefined) template = template.split(token).join(values[token]);
    }
    if (template && !tokenList(template).length && !hasUntranslatedWords(source, template)) return template;
    if (!rowIsActive(body)) return '';
    // An authored but invalid root may have a unique translated complete branch.
    const slots = context.slots.length ? context.slots : context.targetSlots;
    const expanded = slots.reduce((value, slot) => value.split(slot.token).join(slot.expression), source);
    return rowTranslation(completeBranchFallbackRow(index, body, fullSentence && fullSentence !== source ? fullSentence : expanded));
  }

  function displayTemplate(body, index, template) {
    const members = fastRows(index.compactMembers, body).filter(row =>
      !row.__ptContext.ownerTokens.length && rowUsesTranslation(row) && !index.bodySet.has(row)
      && !tokenList(rowTranslation(row)).length);
    if (!members.length) return template;
    const source = rowOriginal(body);
    const tokens = tokenList(source);
    const targetTokens = tokenList(template);
    const parts = template.split(TOKEN_RE);
    const fixed = source.split(TOKEN_RE);
    for (const row of members) {
      const position = fixed.findIndex(part => part.trim() === rowOriginal(row));
      if (position < 0 || !rowOriginal(row)) continue;
      // A fixed leaf may replace only its unchanged gap between the same two slots.
      const gap = position ? targetTokens.indexOf(tokens[position - 1]) + 1 : 0;
      if ((position && !gap) || tokens[position] !== targetTokens[gap]
        || parts[gap].trim() !== rowOriginal(row)) continue;
      parts[gap] = normalizeTargetText(row);
    }
    return parts.map((part, i) => part + (targetTokens[i] || '')).join('');
  }

  function resolveBody(body, index, stack, fallback, preserveEdges = false, target) {
    if (!body || approvedEmpty(body)) return '';
    const context = body.__ptContext || currentRowContext(body);
    const seen = stack || new Set();
    if (seen.has(body)) {
      if (fallback?.bodyDisplays) fallback.bodyDisplays = null;
      return '';
    }
    seen.add(body);
    const values = Object.create(null);
    const bindings = bindingsForBody(index, body);
    const authoredTargetTemplate = target ?? translatedTemplate(body, true);
    const authoredHasFixedTranslation = authoredTargetTemplate && hasCjkOutsideTokens(authoredTargetTemplate);
    const authoredTargetTokens = new Set(tokenList(authoredTargetTemplate));
    for (const binding of bindings) {
      // Legacy target-only body rows keep translated alternatives in
      // `targetSlots`, while the source expressions are supplied by the
      // adjacent complete-sentence row.  Bind through the resolved binding,
      // not the source context array, so the two layouts share one path.
      const slot = context.slots[binding.sourceIndex]
        || context.targetSlots?.[binding.sourceIndex] || binding;
      const token = slot?.token || binding.token;
      if (!binding.sourceKey || binding.sourceKey === '∅') {
        values[token] = '';
        continue;
      }
      const directRows = binding.rowsByOriginal.get(sourceKey(token)) || [];
      let replacement = '';
      let resolvedEmpty = false;
      for (const row of directRows) {
        if (approvedEmpty(row)) { resolvedEmpty = true; break; }
        const value = rowIsActive(row) ? rowTranslation(row) : '';
        if (value && !tokenList(value).length) { replacement = value; break; }
      }
      const scope = {
        rows: binding.rows,
        rowsByOriginal: binding.rowsByOriginal,
        childBodies: binding.childBodies,
        childByExpanded: binding.childByExpanded,
        activeLeafRows: binding.activeLeafRows,
        preferChildBodies: binding.preferChildBodies,
        strictOccurrence: (context.templateSlotSources || []).some(item => item.token === binding.token),
        exactContract: Array.isArray(context.templateMembers),
        cursors: new Map(),
      };
      const fixedReference = !binding.rows.length && !binding.childBodies.length
        && /^\s*\[[^\[\]]+\]\s*$/u.test(binding.sourceExpression)
        && binding.sourceKey !== binding.tokenKey && !outerBraceExpressions(binding.sourceExpression).length;
      if (!replacement && !resolvedEmpty && !(fixedReference && authoredTargetTemplate && authoredHasFixedTranslation)) {
        replacement = binding.sourceSlot || binding.childBodyPaths.size || binding.childWindows?.size || binding.literalBranches?.length
          || scope.strictOccurrence || /^\s*\{\s*"/.test(binding.sourceExpression)
          ? resolveLiteralBranches(binding, index, seen, fallback, scope)
          : resolveExpression(binding.sourceExpression, index, new Set(seen), fallback, scope);
      }
      resolvedEmpty ||= replacement === '' && (Boolean(binding.sourceSlot) || binding.rows.some(row =>
        index.originalKey.get(row) === binding.sourceKey && approvedEmpty(row))
        || binding.childBodies.some(child => !binding.childBodyPaths.get(child)?.length && approvedEmpty(child)));
      if (!replacement && !resolvedEmpty && binding.targetFallbackExpression
          && !(fixedReference && authoredTargetTemplate && authoredHasFixedTranslation)) replacement = binding.targetFallbackExpression;
      const authoredKeepsToken = authoredTargetTokens.has(token);
      if (fixedReference && authoredTargetTemplate && authoredHasFixedTranslation
          && !replacement && !isCanonicalTemplateRow(body)) {
        // A translated root may intentionally omit a runtime reference after
        // replacing it with surrounding Chinese.  If the authored target
        // still retains the token, however, preserve its source bracket so
        // the complete sentence cannot silently lose the runtime reference.
        binding.targetExpression = '';
        values[token] = '';
      } else {
        const fixedTarget = fixedReference && authoredKeepsToken
          ? text(binding.sourceExpression) : '';
        binding.targetExpression = replacement || fixedTarget;
        if (replacement || fixedTarget || resolvedEmpty) values[token] = resolvedEmpty ? '' : replacement || fixedTarget;
      }
    }
    const targetTemplate = authoredTargetTemplate;
    const template = targetTemplate || fallbackBodyTemplate(body, index, context, values, bindings, fallback);
    if (!template) {
      seen.delete(body);
      return '';
    }
    let rendered = replaceTokenIdentity(displayTemplate(body, index, template), values);
    for (const token of tokenList(rendered)) {
      if (values[token] !== undefined) rendered = rendered.split(token).join(values[token]);
    }
    // A canonical row may have been overwritten with one translated leaf.
    // Its source-template fallback then leaves English fixed text around the
    // correctly translated leaf. Reuse a translated complete branch whenever
    // one is present, preserving the fixed Chinese skeleton and all leaves.
    // English inside a missing slot is already the legitimate partial
    // fallback. Do not replace a valid translated skeleton with one branch.
    if (!targetTemplate && rowIsActive(body)) {
      const fullSentence = contextFullSentence(context, rowOriginal(body));
      if (fullSentence && hasUntranslatedWords(fullSentence, rendered)) {
        const candidate = completeBranchFallbackRow(index, body, fullSentence);
        if (candidate) rendered = rowTranslation(candidate);
      }
    }
    seen.delete(body);
    if (preserveEdges && isTemplateRow(body)) {
      // Lookup/template validation is trimmed; the admitted child row's
      // actual skeleton still owns its fixed boundary whitespace.
      const rawTemplate = targetTemplate
        ? text(field(body, ['translation', 'translated'], ''))
        : text(field(body, ['original', 'source'], ''));
      if (rawTemplate.trim() !== rawTemplate) {
        rendered = (rawTemplate.match(/^\s*/)?.[0] || '') + rendered + (rawTemplate.match(/\s*$/)?.[0] || '');
      }
    }
    if (preserveEdges) fallback?.bodyDisplays?.set(body, rendered);
    return rendered;
  }

  function expandedBodySource(body, displayCalls = false) {
    const context = body.context && typeof body.context === 'object'
      ? body.context : (body.__ptContext || currentRowContext(body));
    const sourceExpression = contextSourceExpression(context, rowOriginal(body));
    let source = sourceExpression || (isTemplateRow(body) ? rowOriginal(body) : contextFullSentence(context, rowOriginal(body))) || rowOriginal(body);
    for (const slot of context.slots) {
      // Compact body slots label opaque calls as name(…) in the child
      // and {BuildingBlock:name} in the surrounding branch.
      const call = displayCalls && slot.expression.match(/^([\w-]+)\((?:…)?\)$/u);
      if (source.includes(slot.token)) source = source.split(slot.token).join(call ? `{BuildingBlock:${call[1]}}` : slot.expression);
    }
    return source.replace(/∅/g, '');
  }

  function isLegacyTargetOnlyBody(body, context) {
    const key = text(field(body, ['key'], '')).toLowerCase();
    const targetSlots = Array.isArray(context?.targetSlots) ? context.targetSlots : [];
    const slots = context?.slots?.length ? context.slots : targetSlots;
    return key.match(TEMPLATE_SUFFIX_RE)?.[1] === 'body_template'
      && !sourceKey(contextSourceExpression(context))
      && slots.length > 0
      && slots.some(slot => hasChinese(slot.expression));
  }

  function legacyBodyCompatibility(index, body) {
    const context = body.__ptContext || currentRowContext(body);
    if (!context.targetSlots.length && !context.slots.length) return null;
    if (index.compatibilityByBody.has(body)) return index.compatibilityByBody.get(body);
    if (!isLegacyTargetOnlyBody(body, context)) {
      index.compatibilityByBody.set(body, null);
      return null;
    }
    const sourceRow = index.nextContentRow.get(body);
    const completeSource = sourceKey(sourceRow?.__ptContext?.fullSentence);
    const template = rowOriginal(body);
    const targetSlots = context.slots?.length ? context.slots : (context.targetSlots || []);
    const tokens = targetSlots.map(slot => slot.token).filter(Boolean);
    const expressions = outerBraceExpressions(completeSource);
    if (!completeSource || tokens.length !== targetSlots.length || expressions.length !== tokens.length) {
      index.compatibilityByBody.set(body, null);
      return null;
    }
    let expanded = template;
    const slots = targetSlots.map((slot, slotIndex) => {
      let expression = expressions[slotIndex];
      const targetOptions = splitAlternatives(slot.expression, false);
      if (splitAlternatives(expression, false).length === 1 && choiceBounds(expression)
        && targetOptions.length === 2 && targetOptions[1] === '') expression = expression.slice(0, -1) + '|}';
      expanded = expanded.replace(tokens[slotIndex], expression);
      return {
        token: slot.token,
        sourceExpression: expression,
        targetExpression: '',
      };
    });
    // Legacy contexts may retain a leading source call that is outside this
    // body's render window. Remove only explicit leading references, never
    // prose or another branch. A one-option legacy conditional omitted its
    // empty arm; the declared slot supplies that arm without supplying English.
    const sourceWindow = completeSource.replace(/^(?:\[[^\[\]]+\]\s*)+/, '');
    const compatibility = legacySourceShape(expanded) === legacySourceShape(sourceWindow)
      ? { completeSource: expanded.replace(/∅/g, ''), sourceRow, slots }
      : null;
    index.compatibilityByBody.set(body, compatibility);
    return compatibility;
  }

  function buildResolverIndex(rows, compactOwners, compactChildren) {
    const index = {
      rows,
      byOriginal: new Map(),
      byOwnerToken: new Map(),
      bodies: [],
      bodySet: new Set(),
      bodyOrdinal: new Map(),
      bodyBoundary: new Map(),
      position: new Map(),
      fileIdentity: new Map(),
      originalKey: new Map(),
      expandedBodyKey: new Map(),
      bodyAddresses: new Map(),
      bindingsByBody: new Map(),
      compactOwners, compactChildren, compactMembers: new Map(),
      nextContentRow: new Map(),
      compatibilityByBody: new Map(),
      exactOccurrences: new Map(), membersByBody: new Map(), ownersByMember: new Map(),
    };
    const add = (map, key, row) => {
      const value = sourceKey(key);
      if (!value) return;
      if (!map.has(value)) map.set(value, []);
      map.get(value).push(row);
    };
    let pendingBodies = [];
    for (let position = 0; position < rows.length; position += 1) {
      const row = rows[position];
      const context = row.__ptContext;
      index.position.set(row, position);
      const original = sourceKey(rowOriginal(row));
      index.originalKey.set(row, original);
      index.fileIdentity.set(row, rowFileIdentity(row));
      addExactOccurrence(index, row);
      for (const owner of compactOwners.get(row) || []) addFastRow(index.compactMembers, owner, row);
      add(index.byOriginal, original, row);
      for (const ownerToken of context.ownerTokens || []) add(index.byOwnerToken, ownerToken, row);
      if (context.isBodyTemplate && isTemplateRow(row)) {
        index.bodyAddresses.set(row, templateAddress(row));
        index.bodyOrdinal.set(row, index.bodies.length);
        index.bodies.push(row);
        index.bodySet.add(row);
        let expanded = contextSourceExpression(context, original) || rowOriginal(row);
        for (const slot of context.slots) expanded = expanded.split(slot.token).join(slot.expression);
        index.expandedBodyKey.set(row, sourceKey(expanded.replace(/∅/g, '')));
        pendingBodies.push(row);
      } else if (pendingBodies.length && context.fullSentence) {
        for (const body of pendingBodies) index.nextContentRow.set(body, row);
        pendingBodies = [];
      }
    }
    index.uniqueOccurrences = new Set();
    for (const matches of index.exactOccurrences.values()) {
      if (matches.length === 1) index.uniqueOccurrences.add(matches[0]);
    }
    for (const body of index.bodies) {
      const compatibility = legacyBodyCompatibility(index, body);
      if (!compatibility) continue;
      index.expandedBodyKey.set(body, sourceKey(compatibility.completeSource));
    }
    if (index.bodies.some(body => body.__ptContext.sourcePointer || Array.isArray(body.__ptContext.templateMembers))) {
      indexTemplateMembers(index);
    }
    return index;
  }

  // Export identity spans the known transport parts of one source file. API
  // IDs and physical file IDs stay on each row for selection and writeback.
  // Duplicates across parts remain ambiguous; joining is not deduplication.
  function physicalRowFile(row) {
    const path = physicalRoute(field(row, ['__file', 'relative_path', 'path', 'relativePath'], ''));
    if (path) return path;
    const file = field(row, ['file'], '');
    if (file && typeof file === 'object') return selectedFile(file) || text(file.id);
    return text(file || field(row, ['fileId', 'file_id'], ''));
  }

  function exactOccurrenceKey(row, reference = row) {
    const { key, original } = reference || {};
    return compositeKey(rowFileIdentity(row), typeof key, key, typeof original, original);
  }

  function addExactOccurrence(index, row) {
    const key = exactOccurrenceKey(row);
    if (!index.exactOccurrences.has(key)) index.exactOccurrences.set(key, []);
    index.exactOccurrences.get(key).push(row);
  }

  function pointerMatchesMember(index, row, pointer) {
    const context = row.__ptContext || currentRowContext(row);
    if (!pointer || !context.sourcePointer) return false;
    if (context.sourcePointer === pointer) return true;
    const windowStart = context.sourceWindow?.[0];
    return index.bodySet.has(row) && windowStart !== undefined
      && pointer === `${context.sourcePointer}/${windowStart}`;
  }

  function isNavigationMember(ownerPointer, memberPointer) {
    const parts = text(memberPointer).split('/');
    const property = parts.lastIndexOf('option');
    if (property < 0) return false;
    const optionPointer = parts.slice(0, property + 1).join('/');
    // The UI label's own children are inline; its enclosing story is not.
    return ownerPointer !== optionPointer && !text(ownerPointer).startsWith(optionPointer + '/');
  }

  function memberForReference(index, body, reference) {
    const matches = index.exactOccurrences.get(exactOccurrenceKey(body, reference)) || [];
    const pointerMatches = matches.filter(row => pointerMatchesMember(index, row, reference?.source_pointer || ''));
    if (pointerMatches.length === 1) return pointerMatches[0];
    return matches.length === 1 ? matches[0] : null;
  }

  function referenceForMember(context, row, index) {
    const references = (context.templateMembers || []).filter(item =>
      item?.key === row.key && item?.original === row.original);
    const pointerMatches = references.filter(reference =>
      pointerMatchesMember(index, row, reference?.source_pointer || ''));
    if (pointerMatches.length === 1) return pointerMatches[0];
    return references.length === 1 ? references[0] : null;
  }

  function indexTemplateMembers(index) {
    for (const body of index.bodies) {
      const context = body.__ptContext || currentRowContext(body);
      if (!Array.isArray(context.templateMembers)) continue;
      index.membersByBody.set(body, []);
      const own = index.exactOccurrences.get(exactOccurrenceKey(body)) || [];
      if (own.length !== 1) continue;
      const members = [];
      for (const reference of context.templateMembers) {
        if (typeof reference?.key !== 'string' || typeof reference?.original !== 'string') continue;
        // Key and source text alone do not identify repeated occurrences. A
        // source pointer may disambiguate them; otherwise keep the member
        // unresolved instead of letting API row order select one.
        const member = memberForReference(index, body, reference);
        if (!member || member === body) continue;
        const memberContext = member.__ptContext || currentRowContext(member);
        if (isNavigationMember(context.sourcePointer, reference.source_pointer || memberContext.sourcePointer)) continue;
        if (reference.source_pointer && memberContext.sourcePointer
          && reference.source_pointer !== memberContext.sourcePointer) {
          const windowStart = memberContext.sourceWindow?.[0];
          if (!index.bodySet.has(member) || windowStart === undefined
            || reference.source_pointer !== `${memberContext.sourcePointer}/${windowStart}`) continue;
        }
        const owners = memberContext.templateOwners;
        if (!Array.isArray(owners)) continue;
        const reciprocal = owners.filter(owner => owner?.key === body.key && owner?.original === body.original);
        if (reciprocal.length !== 1) continue;
        const ownerPointer = reciprocal[0].source_pointer;
        const ownerPointers = [context.sourcePointer];
        if (context.sourcePointer && context.sourceWindow?.[0] !== undefined) {
          ownerPointers.push(`${context.sourcePointer}/${context.sourceWindow[0]}`);
        }
        if (ownerPointer && context.sourcePointer && !ownerPointers.includes(ownerPointer)) continue;
        members.push(member);
        if (!index.ownersByMember.has(member)) index.ownersByMember.set(member, []);
        index.ownersByMember.get(member).push(body);
      }
      index.membersByBody.set(body, members);
    }
    inheritSourceWindowContracts(index);
  }

  // A nested window may deliberately omit a second copy of its ancestor's
  // AST proof.  Rebind that proof by lexical pointer, never by English, key
  // prefix, source-call name, or physical adjacency.  The derived contract is
  // resolver-local; author rows and the public/index metadata stay unchanged.
  function inheritSourceWindowContracts(index) {
    const anchors = new Map();
    const pointedLeaves = new Map();
    const anchorKey = (row, pointer) => compositeKey(index.fileIdentity.get(row), pointer);
    for (const body of index.bodies) {
      for (const slot of body.__ptContext.sourceSlots || []) {
        if (!sourceWindowContainsPointer(body.__ptContext, slot.source_pointer)) continue;
        const key = anchorKey(body, slot.source_pointer);
        if (!anchors.has(key)) anchors.set(key, []);
        anchors.get(key).push({ body, slot });
      }
    }
    for (const row of index.rows) {
      if (index.bodySet.has(row)) continue;
      const pointer = row.__ptContext.sourcePointer;
      for (let prefix = pointer; prefix;) {
        const key = anchorKey(row, prefix);
        if (!pointedLeaves.has(key)) pointedLeaves.set(key, []);
        pointedLeaves.get(key).push(row);
        prefix = prefix.slice(0, prefix.lastIndexOf('/'));
      }
    }
    const candidates = (body, pointer) => {
      const result = [];
      for (let prefix = pointer; prefix;) {
        result.push(...(anchors.get(anchorKey(body, prefix)) || []));
        prefix = prefix.slice(0, prefix.lastIndexOf('/'));
      }
      return result;
    };
    const sameProof = (left, right) => left.source_owner === right.source_owner
      && JSON.stringify(left.source_node) === JSON.stringify(right.source_node);
    for (const body of index.bodies) {
      const context = body.__ptContext;
      if (!context.sourcePointer || !Array.isArray(context.sourceWindow)) continue;
      const slots = [...(context.sourceSlots || [])];
      let conflict = false;
      for (const declared of context.templateSlotSources || []) {
        const matches = candidates(body, declared.source_pointer).map(({slot}) => {
          const proof = sourceSlotValue(slot, declared.source_pointer);
          return proof.found && proof.value !== undefined ? {
            ...slot, token: declared.token, source_pointer: declared.source_pointer,
            source_node: proof.value,
          } : null;
        }).filter(Boolean);
        if (!matches.length) continue;
        if (matches.some(proof => !sameProof(matches[0], proof))) { conflict = true; break; }
        const displayed = (context.suppliedSourceSlots || context.slots || [])
          .find(slot => slot.token === declared.token)?.expression;
        if (displayed && !sourceProofDisplayMatches(matches[0].source_node, displayed)) {
          conflict = true; break;
        }
        const own = slots.find(slot => slot.token === declared.token);
        if (own && (own.source_pointer !== declared.source_pointer || !sameProof(own, matches[0]))) {
          conflict = true; break;
        }
        if (!own) slots.push(matches[0]);
      }
      if (!conflict && slots.length !== (context.sourceSlots || []).length)
        body.__ptContext = { ...context, sourceSlots: slots, sourceContractDerived:true };
    }
    // Old canonical Fight windows omit members/owners, but still declare
    // exact slot pointers. Bind an independent pointed scalar only when its
    // literal equals that exact AST/display branch. Ambiguous repeated rows
    // at one pointer are not an invitation to choose an occurrence.
    for (const body of index.bodies) {
      const context = body.__ptContext;
      if (!context.sourcePointer || !context.sourceWindow) continue;
      const members = [...(index.membersByBody.get(body) || [])];
      const existingReferences = context.templateMembers || [];
      for (const declared of context.templateSlotSources || []) {
        const expression = context.slots.find(slot => slot.token === declared.token)?.expression;
        const proof = (context.sourceSlots || []).find(slot => slot.token === declared.token);
        for (const row of pointedLeaves.get(anchorKey(body, declared.source_pointer)) || []) {
          const pointer = row.__ptContext.sourcePointer;
          // A contradictory supplied occurrence is not a missing redundant
          // edge. Keep it rejected instead of repairing a wrong member proof.
          if (existingReferences.some(ref => ref.key === row.key && ref.original === row.original)) continue;
          const owners = row.__ptContext.templateOwners;
          if (Array.isArray(owners) && owners.length && !owners.some(owner =>
            owner.key === body.key && owner.original === body.original)) continue;
          if ((pointedLeaves.get(anchorKey(body, pointer)) || []).filter(value =>
            value.__ptContext.sourcePointer === pointer).length !== 1) continue;
          const actual = sourceRenderSlotValue(proof, pointer);
          const literal = actual.found ? actual.value : sourceDisplayLiteralAt(expression,
            pointer.slice(declared.source_pointer.length));
          if (typeof literal !== 'string' || literal !== text(field(row, ['original','source'], ''))) continue;
          if (!members.includes(row)) members.push(row);
        }
      }
      const added = members.filter(row => !(index.membersByBody.get(body) || []).includes(row));
      if (!added.length) continue;
      body.__ptContext = { ...context, sourceContractDerived:true, templateMembers:[...existingReferences, ...added.map(row => ({
        key:row.key, original:row.original, source_pointer:row.__ptContext.sourcePointer,
      }))] };
      index.membersByBody.set(body, members);
      for (const member of members) {
        if (!index.ownersByMember.has(member)) index.ownersByMember.set(member, []);
        index.ownersByMember.get(member).push(body);
      }
    }
    // An ancestor can declare the same exact child via its first source item,
    // or omit a redundant child edge while still capturing its whole AST.
    // Only a complete, proved lexical slice may supply that edge.
    for (const child of index.bodies) {
      const context = child.__ptContext;
      if (!context.sourcePointer || !Array.isArray(context.sourceWindow)) continue;
      for (const {body, slot} of candidates(child, context.sourcePointer)) {
        if (body === child || !sourceWindowMemberMatches({sourceSlot:slot,ownerBody:body}, child)) continue;
        const parent = body.__ptContext;
        const members = index.membersByBody.get(body);
        if (!Array.isArray(members)) continue;
        if (!members.includes(child)) {
          const reference = { key:child.key, original:child.original,
            source_pointer:context.sourcePointer + '/' + context.sourceWindow[0] };
          body.__ptContext = { ...parent, sourceContractDerived:true, templateMembers:[...(parent.templateMembers || []), reference] };
          members.push(child);
        }
        if (!index.ownersByMember.has(child)) index.ownersByMember.set(child, []);
        const owners = index.ownersByMember.get(child);
        if (!owners.includes(body)) owners.push(body);
      }
    }
    // Compact fight projections have exact reciprocal occurrence contracts
    // but no native SourceSlotProof.  Their already-declared descendant rows
    // can pass through a child scope only when that child's entire pointed
    // branch is an exact subtree of the parent's declared source expression.
    for (const child of index.bodies) {
      let context = child.__ptContext;
      if (!context.sourcePointer || !context.sourceWindow) continue;
      const inherited = [...(index.membersByBody.get(child) || [])];
      const existingReferences = context.templateMembers || [];
      for (const owner of index.ownersByMember.get(child) || []) {
        const parent = owner.__ptContext;
        const expanded = rowOriginal(child).replace(TOKEN_RE, token =>
          (context.slots || []).find(slot => slot.token === token)?.expression ?? token);
        const nativeQualified = (parent.sourceSlots || []).some(slot =>
          sourceWindowMemberMatches({sourceSlot:slot,ownerBody:owner}, child));
        const qualified = nativeQualified || (parent.templateSlotSources || []).some(declared => {
          const source = parent.slots.find(slot => slot.token === declared.token);
          return source && exactChildBranchPath(source.expression, sourceKey(expanded),
            context.sourcePointer, declared.source_pointer, false, parent.templateMembers, expanded) !== null;
        });
        if (!qualified) continue;
        for (const member of index.membersByBody.get(owner) || []) {
          if (member === child) continue;
          const pointed = member.__ptContext.sourcePointer;
          if (!pointed?.startsWith(context.sourcePointer + '/')) continue;
          const first = pointed.slice(context.sourcePointer.length + 1).split('/')[0];
          if (!/^(0|[1-9]\d*)$/.test(first) || Number(first) < context.sourceWindow?.[0]
            || Number(first) >= context.sourceWindow?.[1]) continue;
          // Missing redundant child edges may inherit an ancestor's exact
          // render occurrence; contradictory supplied pointers still reject.
          if (existingReferences.some(ref => ref.key === member.key && ref.original === member.original
            && ref.source_pointer && ref.source_pointer !== pointed)) continue;
          if (!inherited.includes(member)) inherited.push(member);
        }
      }
      if (inherited.length === (index.membersByBody.get(child) || []).length) continue;
      const references = [...existingReferences];
      for (const row of inherited) if (!references.some(ref => ref.key === row.key && ref.original === row.original))
        references.push({ key:row.key, original:row.original, source_pointer:row.__ptContext.sourcePointer });
      context = { ...context, sourceContractDerived:true, templateMembers:references };
      child.__ptContext = context;
      index.membersByBody.set(child, inherited);
    }
  }

  // Legacy exports predate Template members/owners metadata.  Their rows are
  // still structurally identifiable: a child body expands to one of the
  // parent's declared source slots, while its leaves expand to the child's
  // own slots.  Build that relation over the whole physical row set so API
  // response order cannot decide whether a row belongs to a parent.
  function sameIndexedFile(index, left, right) {
    const leftFile = index.fileIdentity.get(left) || '';
    const rightFile = index.fileIdentity.get(right) || '';
    return !leftFile || !rightFile || leftFile === rightFile;
  }

  function prepareBindingScope(index, binding) {
    // An exact key/original occurrence shared by multiple rows cannot be
    // safely attributed to this slot.  Keep the assignment fail-closed even
    // when one duplicate happens to carry a translated value.
    binding.rows = binding.rows.filter(row => index.uniqueOccurrences.has(row));
    binding.rowsByOriginal = new Map();
    for (const row of binding.rows) {
      if (binding.literalBranchRows?.has(row)) continue;
      const original = index.originalKey.get(row) || sourceKey(rowOriginal(row));
      if (!binding.rowsByOriginal.has(original)) binding.rowsByOriginal.set(original, []);
      binding.rowsByOriginal.get(original).push(row);
    }
    // A compact export can name the outer owner even when the scalar is
    // inside a child selector. Share only the proved occurrence for display.
    const body = binding.ownerBody;
    let inherited = index.inheritedCompactLeaves?.get(body);
    if (!inherited) {
      index.inheritedCompactLeaves ??= new WeakMap();
      index.inheritedCompactLeaves.set(body, inherited = []);
      const address = index.bodyAddresses.get(body);
      if (address && !body.__ptContext.sourcePointer && !body.__ptContext.templateMembers) {
        const ancestors = new Set();
        for (const owner of index.compactMembers.keys()) {
          const parent = index.bodyAddresses.has(owner) ? index.bodyAddresses.get(owner) : templateAddress(owner);
          if (addressContains(parent, address)) ancestors.add(owner);
        }
        if (ancestors.size) {
          for (const [row, owners] of index.compactOwners) {
            if (owners.has(body) || index.bodySet.has(row)) continue;
            let inheritedOwner = false;
            for (const owner of owners) if (ancestors.has(owner)) { inheritedOwner = true; break; }
            if (!inheritedOwner || !compactOwnerContains(body, row)) continue;
            const [ordinal, ...path] = compactMemberPath(body, row);
            if (!/^\d+$/.test(ordinal) || !path.length) continue;
            inherited.push({ row, path: path.join('/') });
          }
        }
      }
    }
    const slots = index.bindingsByBody.get(body);
    for (const { row, path } of inherited) {
      const key = index.originalKey.get(row);
      if (binding.rowsByOriginal.has(key) || sourceDisplayLiteralAt(binding.sourceExpression, path, index) !== row.original
        || slots.some(slot => slot !== binding && sourceDisplayLiteralAt(slot.sourceExpression, path, index) === row.original)) continue;
      if (legacyOccurrenceCandidates(binding.sourceExpression, rowOriginal(row)).length === 1) binding.rowsByOriginal.set(key, [row]);
    }
    binding.childByExpanded = new Map();
    for (const row of binding.childBodies) {
      const expanded = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
      if (!binding.childByExpanded.has(expanded)) binding.childByExpanded.set(expanded, []);
      binding.childByExpanded.get(expanded).push(row);
    }
    binding.activeLeafRows = binding.rows
      .filter(row => !binding.literalBranchRows?.has(row) && rowIsActive(row)
        && !tokenList(rowTranslation(row)).length)
      .sort((left, right) => rowOriginal(right).length - rowOriginal(left).length);
  }

  function sourceAstExpression(expression) {
    const source = text(expression).trim();
    if (!/^\{\s*"/.test(source)) return null;
    try {
      const node = JSON.parse(source);
      return node && !Array.isArray(node) && typeof node === 'object'
        && ['condition', 'sequence', 'cycle', 'random', 'tag'].some(name => owns(node, name)) ? node : null;
    } catch (_) { return null; }
  }

  function sourceSlotValue(slot, pointer) {
    if (!slot || !(pointer === slot.source_pointer || pointer.startsWith(slot.source_pointer + '/'))) return { found: false };
    let value = slot.source_node;
    for (const encoded of pointer.slice(slot.source_pointer.length).split('/').slice(1)) {
      const part = encoded.replace(/~1/g, '/').replace(/~0/g, '~');
      if (value == null || typeof value !== 'object' || !owns(value, part)) return { found: true, value: undefined };
      value = value[part];
    }
    return { found: true, value };
  }

  function sourceWindowContainsPointer(context, pointer) {
    if (!context.sourcePointer || !Array.isArray(context.sourceWindow)
      || !pointer?.startsWith(context.sourcePointer + '/')) return false;
    const first = pointer.slice(context.sourcePointer.length + 1).split('/')[0];
    return /^(0|[1-9]\d*)$/.test(first) && Number(first) >= context.sourceWindow[0]
      && Number(first) < context.sourceWindow[1];
  }

  function sourceRenderSlotValue(slot, pointer) {
    if (!slot || !(pointer === slot.source_pointer || pointer.startsWith(slot.source_pointer + '/'))) return {found:false};
    let value = slot.source_node;
    for (const encoded of pointer.slice(slot.source_pointer.length).split('/').slice(1)) {
      const part = encoded.replace(/~1/g,'/').replace(/~0/g,'~');
      if (!Array.isArray(value)) {
        const selector = value && ['sequence','cycle','random','tag'].find(name => Array.isArray(value[name]));
        const fields = value && owns(value,'condition') ? ['then','otherwise'] : selector ? [selector] : [];
        if (!fields.includes(part)) return {found:false};
      }
      if (value == null || !owns(value,part)) return {found:true,value:undefined};
      value = value[part];
    }
    return {found:true,value};
  }

  function sourceDisplayLiteralAt(expression, relative, index) {
    if (!expression) return undefined;
    const trees = index && (index.sourceDisplayTrees ??= new Map());
    let tree = trees?.get(expression);
    if (!tree) {
      try { tree = { root: parseBraceExpr(expression), literals: new Map() }; }
      catch (_) { return undefined; }
      trees?.set(expression, tree);
    }
    if (!tree.literals.has(relative)) tree.literals.set(relative, displayLiteralAtPath(tree.root, relative));
    return tree.literals.get(relative);
  }

  function displayLiteralAtPath(node, relative) {
    const parts = relative.split('/').filter(Boolean);
    for (let offset = 0; offset < parts.length;) {
      const field = parts[offset++];
      if (field === 'then' || field === 'otherwise' || ['sequence','cycle','random','tag'].includes(field)) {
        const option = field === 'then' ? 0 : field === 'otherwise' ? 1 : Number(parts[offset++]);
        const choices = node?.type === 'sequence' ? node.children.filter(child =>
          child.type === 'choice' || child.type === 'branch') : [node];
        if (choices.length !== 1 || !Number.isInteger(option) || option < 0
          || !choices[0]?.options?.[option]) return undefined;
        node = choices[0].options[option];
      } else if (/^(0|[1-9]\d*)$/.test(field) && node?.type === 'sequence') {
        node = node.children?.[Number(field)];
      } else return undefined;
    }
    if (node?.type === 'sequence' && node.children?.length === 1) node = node.children[0];
    return node?.type === 'text' && !node.opaqueReference ? node.value : undefined;
  }

  function opaqueSourceEvidenceMatches(node, expression) {
    if (!node || typeof node.buildingBlock !== 'string') return true;
    const displayed = text(expression).trim();
    if (displayed === opaqueSourceCall(node) || displayed === '{BuildingBlock:' + node.buildingBlock + '}'
      || displayed === '[' + node.buildingBlock + ']') return true;
    try { return JSON.stringify(JSON.parse(displayed)) === JSON.stringify(node); }
    catch (_) { return false; }
  }

  function sourceProofDisplayMatches(node, expression) {
    if (node && typeof node.buildingBlock === 'string') return opaqueSourceEvidenceMatches(node,expression);
    const shape = value => {
      let result=withoutEmptyBranchMarkers(value).replace(/\s+/g,' ').trim(),previous;
      do { previous=result;result=result.replace(/\{(?:\s*\|)+\s*\}/g,''); } while(result!==previous);
      return result;
    };
    try {
      // Legacy public expressions abbreviate captured calls, including calls
      // nested inside a selector. Qualify each display position against its
      // already pointer-bound AST; never strip arbitrary parameters or use a
      // callee name to merge separate occurrences. The complete renderer still
      // uses the captured node (and therefore publishes all original args).
      const calls=[];
      const escapeRegExp=value=>value.replace(/[.*+?^${}()|[\]\\]/g,'\\$&');
      const render = value => {
        if (typeof value==='string') return value;
        if (Array.isArray(value)) return value.map(render).join('');
        if (!value || typeof value!=='object') return '';
        if (owns(value,'condition')) return '{' + render(value.then || []) + '|' + render(value.otherwise || []) + '}';
        const kind=['sequence','cycle','random','tag'].find(name=>Array.isArray(value[name]));
        if (kind) return (kind==='tag'?'[':'{') + value[kind].map(render).join('|') + (kind==='tag'?']':'}');
        if (typeof value.buildingBlock==='string') {
          const marker='\u0000source-call-' + calls.length + '\u0000';
          calls.push({marker,node:value});return marker;
        }
        return symbolicSourceNode(value);
      };
      let pattern=escapeRegExp(shape(render(node)));
      for (const call of calls) pattern=pattern.replace(call.marker,'(?:' + [opaqueSourceCall(call.node),
        '{BuildingBlock:' + call.node.buildingBlock + '}', '[' + call.node.buildingBlock + ']']
        .map(value=>escapeRegExp(shape(value))).join('|') + ')');
      return new RegExp('^' + pattern + '$','u').test(shape(sourceMetadataText(expression,true)));
    }
    catch (_) { return false; }
  }

  function compatibleSourceExecution(parent,child) {
    const beforeContext=parent.__ptContext || currentRowContext(parent);
    const afterContext=child.__ptContext || currentRowContext(child);
    const execution = row => {
      const raw=(row.__ptContext || currentRowContext(row)).raw;
      return text(raw).match(/(?:^|[\r\n])Source execution path:\s*([^\r\n]*)/)?.[1]?.trim() || '';
    };
    const before=execution(parent),after=execution(child);
    if (!before || !after || !afterContext.sourcePointer?.startsWith(beforeContext.sourcePointer + '/')) return true;
    // A nested array can use its own execution root. The source pointer and
    // reciprocal member still identify the enclosing branch.
    if (after === 'root'
      && /^\/(?:buildingBlocks|stitches)\/[^/]+(?:\/|$)/.test(beforeContext.sourcePointer)
      && Array.isArray(beforeContext.sourceWindow) && Array.isArray(afterContext.sourceWindow)) return true;
    const parts=afterContext.sourcePointer.slice(beforeContext.sourcePointer.length + 1).split('/');
    const selectors=['cycle','sequence','random','tag'];
    const branch=parts.filter((part,index)=>['then','otherwise',...selectors].includes(part)
      || index>0 && selectors.includes(parts[index-1]));
    return after === before + (branch.length ? '/' + branch.join('/') : '');
  }

  function sourceWindowMemberMatches(binding, child) {
    const context = child.__ptContext || currentRowContext(child);
    if (!binding.sourceSlot || !context.sourcePointer || !Array.isArray(context.sourceWindow)
      || binding.ownerBody && !compatibleSourceExecution(binding.ownerBody,child)) return false;
    const proof = sourceSlotValue(binding.sourceSlot, context.sourcePointer);
    if (!proof.found || !Array.isArray(proof.value)) return false;
    const [start, end] = context.sourceWindow;
    if (!Number.isInteger(start) || !Number.isInteger(end) || start < 0 || end <= start || end > proof.value.length) return false;
    if ((context.sourceSlots || []).some(slot => {
      const actual = sourceSlotValue(binding.sourceSlot, slot.source_pointer);
      return slot.source_owner !== binding.sourceSlot.source_owner
        || !actual.found
        || JSON.stringify(actual.value) !== JSON.stringify(slot.source_node)
        || !sourceProofDisplayMatches(slot.source_node, (context.suppliedSourceSlots || context.slots || [])
          .find(item=>item.token===slot.token)?.expression || '');
    })) return false;
    const shape = value => {
      let result = withoutEmptyBranchMarkers(value).replace(/\s+/g, ' ').trim(), previous;
      do { previous = result; result = result.replace(/\{(?:\s*\|)+\s*\}/g, ''); } while (result !== previous);
      return result;
    };
    try {
      const slots = new Map((context.sourceSlots || []).map(slot => [slot.token, slot]));
      const expressions = new Map((context.slots || []).map(slot => [slot.token, slot.expression]));
      const expanded = rowOriginal(child).replace(TOKEN_RE, token => slots.has(token)
        ? symbolicSourceNode(slots.get(token).source_node) : expressions.get(token) ?? token);
      return shape(symbolicSourceNode(proof.value.slice(start, end)))
        === shape(sourceMetadataText(expanded, true));
    } catch (_) { return false; }
  }

  function scalarTargetChangesCapturedChoice(slot, pointer, source, target) {
    if (!target.includes('|') || source.includes('|')) return false;
    if (!pointer.startsWith(slot.source_pointer + '/')) return false;
    let node = slot.source_node;
    let choice = false;
    for (const encoded of pointer.slice(slot.source_pointer.length + 1).split('/')) {
      if (node && !Array.isArray(node) && typeof node === 'object'
        && (owns(node, 'condition') || ['sequence', 'cycle', 'random', 'tag'].some(name => Array.isArray(node[name])))) choice = true;
      if (node == null) return false;
      node = node[encoded.replace(/~1/g, '/').replace(/~0/g, '~')];
    }
    return choice && node === source;
  }

  function resolveSourceNode(binding, node, index, seen, fallback, scope, sourceOnly = false) {
    const body = binding.ownerBody;
    const context = body?.__ptContext || (body ? currentRowContext(body) : {});
    const pointer = binding.sourceSlot?.source_pointer
      || (context.templateSlotSources || []).find(slot => slot.token === binding.token)?.source_pointer || '';
    if (!pointer) return null;
    const sourceSlot = binding.sourceSlot || { source_pointer: pointer, source_node: node };
    const displayedReference = reference => {
      let value = sourceSlot.source_node;
      const parts = reference.source_pointer.slice(pointer.length).split('/').slice(1)
        .map(encoded => encoded.replace(/~1/g, '/').replace(/~0/g, '~'));
      for (let offset = 0; offset < parts.length; offset++) {
        const part = parts[offset];
        // Invalid display-path evidence must still participate and fail closed;
        // only an existing captured non-display field is independent navigation.
        if (!value || typeof value !== 'object' || !owns(value, part)) return true;
        if (!Array.isArray(value)) {
          const selector = value && ['sequence', 'cycle', 'random', 'tag'].find(name => Array.isArray(value[name]));
          const displayFields = value && owns(value, 'condition') ? ['then', 'otherwise'] : selector ? [selector] : [];
          // Option labels, predicates and action parameters are independent
          // source occurrences, not prose in this complete display window.
          if (!displayFields.includes(part)) {
            // Only captured navigation labels are independent display rows.
            // Unknown effects, call arguments and invalid prose paths remain
            // supplied evidence and therefore still reject this prose slot.
            if (offset === parts.length - 1 && ['option', 'debugOnlyOption'].includes(part)
                && typeof value[part] === 'string' && value[part] === reference.original) return false;
            // Map's userInfo/options labels are the same independent navigation
            // role, not all userInfo/action fields or unknown control effects.
            const mapPath = parts.slice(offset).join('/').match(/^userInfo\/options\/(0|[1-9][0-9]*)\/option$/);
            if (part === 'userInfo' && value.action === 'Map' && mapPath
                && Array.isArray(value.userInfo?.options)) {
              const label = value.userInfo.options[Number(mapPath[1])]?.option;
              if (typeof label === 'string' && label === reference.original) return false;
            }
            return true;
          }
        }
        value = value[part];
      }
      // sourceRenderSlotValue intentionally excludes options/predicates. That
      // exclusion is not invalid source evidence for the surrounding prose slot.
      const proof = sourceRenderSlotValue(sourceSlot, reference.source_pointer);
      if (!proof.found) return true;
      return true;
    };
    const references = (context.templateMembers || []).filter(reference =>
      (reference.source_pointer === pointer || reference.source_pointer?.startsWith(pointer + '/'))
      && displayedReference(reference));
    const memberValid = reference => {
      const row = memberForReference(index, body, reference);
      if (!row || !index.membersByBody.get(body)?.includes(row)) return false;
      if (index.bodySet.has(row)) return sourceWindowMemberMatches(binding, row);
      const proof = sourceSlotValue(sourceSlot, reference.source_pointer);
      return proof.found && proof.value === reference.original && text(field(row, ['original', 'source'], '')) === reference.original
        && literalMemberPointerMatches(body, row.__ptContext || currentRowContext(row), reference, context);
    };
    const render = (value, current, sourceFallback) => {
      const localRefs = references.filter(reference => reference.source_pointer === current
        || reference.source_pointer?.startsWith(current + '/'));
      const reject = sourceFallback || localRefs.some(reference => !memberValid(reference));
      const exact = localRefs.filter(reference => reference.source_pointer === current);
      if (!reject && exact.length === 1) {
        const row = memberForReference(index, body, exact[0]);
        if (!sourceOnly && index.bodySet.has(row) && row !== body && (row.__ptContext || currentRowContext(row)).sourcePointer === current)
          return resolveBody(row, index, new Set(seen), fallback, true);
        if (!sourceOnly && typeof value === 'string' && value === exact[0].original) {
          const target = rowUsesTranslation(row) ? normalizeTargetText(row) : '';
          // A scalar author's literal pipe cannot invent a selector arm.
          // Keep the original row/stage editable, but fail closed only here.
          if (scalarTargetChangesCapturedChoice(sourceSlot, current, value, target)) {
            noteFallback(fallback, value);
            return value;
          }
          if (target || approvedEmpty(row)) {
            if (!binding.rows.includes(row)) binding.rows.push(row);
            return target;
          }
        }
      }
      if (typeof value === 'string') return value;
      if (Array.isArray(value)) {
        const children = localRefs.map(reference => memberForReference(index, body, reference))
          .filter(row => index.bodySet.has(row) && row !== body);
        let result = '';
        for (let offset = 0; offset < value.length;) {
          const child = !sourceOnly && !reject && children.find(row => {
            const childContext = row.__ptContext || currentRowContext(row);
            return childContext.sourcePointer === current && childContext.sourceWindow?.[0] === offset
              && childContext.sourceWindow[1] > offset && childContext.sourceWindow[1] <= value.length;
          });
          if (child) {
            result += resolveBody(child, index, new Set(seen), fallback, true);
            offset = (child.__ptContext || currentRowContext(child)).sourceWindow[1];
          } else { result += render(value[offset], current + '/' + offset, reject); offset++; }
        }
        return result;
      }
      if (!value || typeof value !== 'object') return '';
      if (owns(value, 'condition')) return '{' + ['then', 'otherwise'].map(name =>
        render(value[name] ?? [], current + '/' + name, reject)).join('|') + '}';
      const kind = ['sequence', 'cycle', 'random', 'tag'].find(name => Array.isArray(value[name]));
      if (kind) return (kind === 'tag' ? '[' : '{') + value[kind].map((item, offset) =>
        render(item, current + '/' + kind + '/' + offset, reject)).join('|') + (kind === 'tag' ? ']' : '}');
      if (typeof value.buildingBlock === 'string') return opaqueSourceCall(value);
      // Predicates/actions/diverts are control evidence, not display prose.
      return '';
    };
    return render(node, pointer, sourceOnly);
  }

  const samePath = (left, right) => left.length === right.length && left.every((part, index) => part === right[index]);

  function resolveLiteralBranches(binding, index, seen, fallback, scope) {
    const sourceNode = binding.sourceSlot?.source_node ?? sourceAstExpression(binding.sourceExpression);
    if (sourceNode) return resolveSourceNode(binding, sourceNode, index, seen, fallback, scope);
    const branches = binding.literalBranches || EMPTY_ROWS;
    const unresolved = source => {
      if (!scope?.strictOccurrence) return resolveExpression(source, index, new Set(seen), fallback, scope);
      noteFallback(fallback, source);
      return fallback ? source : '';
    };
    if (!branches.length && !binding.childBodyPaths?.size && !binding.childWindows?.size) return unresolved(binding.sourceExpression);
    const root = binding.literalPathTree ??= (() => {
      const root = {};
      const at = path => {
        let current = root;
        for (const part of path) {
          current.next ??= new Map();
          if (!current.next.has(part)) current.next.set(part, {});
          current = current.next.get(part);
        }
        return current;
      };
      const addChild = (child, path) => {
        const node = at(path);
        (node.bodies ??= []).push(child);
      };
      for (const [child, path] of binding.childBodyPaths || []) addChild(child, path);
      for (const [child, { path }] of binding.childWindows || []) addChild(child, path);
      for (const branch of branches) at(branch.path).branch ??= branch;
      return root;
    })();
    const visit = (node, proof, insideOption = false) => {
      if (!proof) return unresolved(serializeBraceExpr(node));
      if (proof.bodies?.length === 1) {
        const child = proof.bodies[0];
        const window = binding.childWindows?.get(child);
        const prefix = window ? unresolved(window.prefix) : '';
        if (approvedEmpty(child)) return prefix;
        const nested = resolveBody(child, index, new Set(seen), fallback, true);
        return nested ? prefix + nested : fallback ? serializeBraceExpr(node) : '';
      }
      if (proof.bodies?.length > 1) {
        noteFallback(fallback, serializeBraceExpr(node));
        return fallback ? serializeBraceExpr(node) : '';
      }
      const { branch } = proof;
      if (branch) {
        let cursor = 0;
        let result = '';
        for (const segment of branch.segments) {
          result += branch.source.slice(cursor, segment.start);
          const value = rowIsActive(segment.row) ? normalizeTargetText(segment.row) : '';
          // This segment already has an exact occurrence and source pointer.
          // Authored translations may retain names or spell codes (FOG/DOP);
          // shared English words do not make that exact leaf untranslated.
          if ((value || approvedEmpty(segment.row)) && !tokenList(value).length
            && !(insideOption && value.includes('|') && !rowOriginal(segment.row).includes('|'))) result += value;
          else { noteFallback(fallback, rowOriginal(segment.row)); result += branch.source.slice(segment.start, segment.end); }
          cursor = segment.end;
        }
        return result + branch.source.slice(cursor);
      }
      if (node.type === 'sequence') {
        const children = proof.next?.get('children')?.next;
        return node.children.map((child, offset) => visit(child, children?.get(offset), insideOption)).join('');
      }
      const children = proof.next?.get('options')?.next;
      const options = node.options.map((child, offset) => visit(child, children?.get(offset), true));
      return node.type === 'branch' ? '{{' + options.join('|') + '}}' : '{' + options.join('|') + '}';
    };
    return visit(binding.literalSourceTree ??= parseBraceExpr(binding.sourceExpression), root);
  }

  function literalMemberPointerMatches(body, rowContext, reference, context) {
    if (rowContext.sourcePointer) return rowContext.sourcePointer === reference.source_pointer;
    // Exact memberForReference + reciprocal owner pointer admit old compact
    // leaf rows without inventing metadata or matching leaves by English.
    const owners = (rowContext.templateOwners || []).filter(owner =>
      owner.key === body.key && owner.original === body.original);
    if (owners.length !== 1) return false;
    if (context.sourcePointer) return owners[0].source_pointer === context.sourcePointer
      || context.sourceWindow?.[0] !== undefined
        && owners[0].source_pointer === `${context.sourcePointer}/${context.sourceWindow[0]}`;
    // Canonical compact templates identify the owning array with their slot
    // pointers and its first item (/0) with reciprocal owners. They have no
    // Source pointer field; absence of that redundant field is not absence of
    // occurrence proof. Contradictory owner/slot pointers must still fail shut.
    const pointers = (context.templateSlotSources || []).map(slot => slot.source_pointer || '');
    const arrayPointer = pointers[0]?.replace(/\/(0|[1-9]\d*)$/, '');
    return isCanonicalTemplateRow(body) && pointers.length > 0
      && pointers.every(pointer => pointer !== arrayPointer
        && pointer.replace(/\/(0|[1-9]\d*)$/, '') === arrayPointer)
      && owners[0].source_pointer === `${arrayPointer}/0`
      && reference.source_pointer?.startsWith(`${arrayPointer}/`);
  }

  function compactTemplateOwner(index, body, row) {
    return Boolean(index.compactOwners.get(row)?.has(body));
  }

  function bindBracketBlock(index, body, binding, root) {
    const compatibility = legacyBodyCompatibility(index, body);
    const block = compatibility && rowKey(body).match(/^[^.]+\.(buildingBlocks\.[^.]+)\.(\d+)-(\d+)\.root\.__body_template__$/);
    if (!block || !rowKey(compatibility.sourceRow).startsWith(block[1] + '[') || binding.childBodies.length) return false;
    const skeleton = parseBraceExpr(rowOriginal(body)).children;
    const ordinal = skeleton?.findIndex(part => part.type === 'token' && part.raw === binding.token);
    if (!(ordinal >= 0) || skeleton.length !== Number(block[3]) - Number(block[2])) return false;
    const slotKey = `${block[1]}[${Number(block[2]) + ordinal}]`;
    const fullSource = contextFullSentence(compatibility.sourceRow.__ptContext);
    const visit = (node, key, path) => {
      if (node.type === 'sequence') {
        node.children.forEach((child, offset) => visit(child, `${key}[${offset}]`, [...path, 'children', offset]));
      } else if (node.type === 'choice' && node.options.length <= 2) {
        node.options.forEach((option, offset) => visit(option, key + (offset ? '.otherwise' : '.then'), [...path, 'options', offset]));
      } else if (node.type === 'text' && !node.opaqueReference) {
        const candidates = index.exactOccurrences.get(exactOccurrenceKey(body, { key, original: node.value })) || [];
        if (candidates.length !== 1) return;
        const [row] = candidates;
        if (physicalRowFile(row) !== physicalRowFile(body) || contextFullSentence(row.__ptContext) !== fullSource
          || row.__ptContext?.templateOwners || row.__ptContext?.sourcePointer) return;
        binding.rows.push(row);
        binding.literalBranchRows.add(row);
        binding.literalBranches.push({ path, source: node.value, segments: [{ row, start: 0, end: node.value.length }] });
      }
    };
    if (root.children?.length !== 1 || root.children[0].type !== 'choice') return false;
    binding.rows = [];
    visit(root.children[0], slotKey, ['children', 0]);
    return true;
  }

  function bindLiteralBranches(index, body, binding, context) {
    binding.sourceSlot = (context.sourceSlots || []).find(slot => slot.token === binding.token);
    binding.ownerBody = body;
    binding.rejectedLiteralPointers = new Set();
    binding.literalBranches = [];
    binding.literalBranchRows = new Set();
    const sources = (context.templateSlotSources || []).filter(item => item?.token === binding.token);
    let slotPointer = sources.length === 1 ? sources[0].source_pointer : '';
    if (!sources.length && !context.templateSlotSources?.length && context.slots.length === 1
      && context.sourcePointer && Array.isArray(context.sourceWindow) && context.templateMembers?.length
      && rowOriginal(body).startsWith(binding.token)
      && /^(?:\s|<br\s*\/?>)*$/i.test(rowOriginal(body).slice(binding.token.length))) {
      const first = `${context.sourcePointer}/${context.sourceWindow[0]}`;
      if (context.templateMembers.every(member => member.source_pointer?.startsWith(first + '/sequence/'))) slotPointer = first;
    }
    let root;
    try { root = binding.literalSourceTree = parseBraceExpr(binding.sourceExpression); } catch (_) { return; }
    if (!slotPointer?.startsWith('/') || !Array.isArray(context.templateMembers)) {
      if (!slotPointer && !context.templateMembers && bindBracketBlock(index, body, binding, root)) return;
      const rows = binding.rows.filter(row => compactTemplateOwner(index, body, row))
        .map(row => ({ row, original: rowOriginal(row) })).filter(item => item.original);
      if (rows.length < 2) return;
      const uniqueOccurrences = new Map();
      const path = [];
      const visit = node => {
        if (node.type === 'text' && !node.opaqueReference) {
          const segments = [];
          for (const { row, original } of rows) {
            const start = node.value.indexOf(original);
            if (start < 0) continue;
            if (!uniqueOccurrences.has(original))
              uniqueOccurrences.set(original, legacyOccurrenceCandidates(binding.sourceExpression, original).length === 1);
            if (uniqueOccurrences.get(original)) segments.push({ row, start, end: start + original.length });
          }
          if (segments.length < 2) return;
          segments.sort((left, right) => left.start - right.start);
          let cursor = 0;
          for (const segment of segments) {
            if (segment.start < cursor || !/^(?:\s|<br\s*\/?>)*$/i.test(node.value.slice(cursor, segment.start))) return;
            cursor = segment.end;
          }
          if (/^(?:\s|<br\s*\/?>)*$/i.test(node.value.slice(cursor))) {
            binding.literalBranches.push({ path: path.slice(), source: node.value, segments });
            segments.forEach(segment => binding.literalBranchRows.add(segment.row));
          }
        }
        const field = node.type === 'sequence' ? 'children' : 'options';
        node[field]?.forEach((child, offset) => {
          path.push(field, offset);
          visit(child);
          path.length -= 2;
        });
      };
      visit(root);
      return;
    }
    const groups = new Map();
    const references = context.templateMembers.map(reference => {
      const member = memberForReference(index, body, reference);
      return reference.source_pointer || !member ? reference : {
        ...reference, source_pointer:member.__ptContext.sourcePointer,
      };
    });
    for (const reference of references) {
      const pointer = reference.source_pointer || '';
      if (pointer !== slotPointer && !pointer.startsWith(slotPointer + '/')) continue;
      const match = pointer.match(/^(.*)\/(0|[1-9]\d*)$/);
      // A scalar conditional branch is the literal occurrence itself. It
      // does not have the list-only /0 component used by older descriptors.
      const scalar = pointer === slotPointer || /\/(?:then|otherwise|(?:sequence|cycle|random)\/\d+)$/.test(pointer);
      if (!match && !scalar) continue;
      const branchPointer = scalar ? pointer : match[1];
      if (!groups.has(branchPointer)) groups.set(branchPointer, []);
      groups.get(branchPointer).push({ reference, position: scalar ? null : Number(match[2]) });
    }
    for (const [pointer, members] of groups) {
      if (!members.length) continue;
      if (members.some(member => member.position === null) && (members.length !== 1 || members[0].position !== null)) continue;
      let node = root;
      const path = [];
      const parts = pointer.slice(slotPointer.length).split('/').slice(1);
      let valid = true;
      for (let offset = 0; offset < parts.length;) {
        const field = parts[offset++];
        let option;
        if (field === 'then' || field === 'otherwise') option = field === 'then' ? 0 : 1;
        else if (['sequence', 'cycle', 'random'].includes(field) && /^(0|[1-9]\d*)$/.test(parts[offset] || '')) option = Number(parts[offset++]);
        else { valid = false; break; }
        const children = node.type === 'sequence' ? node.children.map((child, index) => ({ child, index }))
          .filter(({ child }) => child.type !== 'text' || child.value.trim()) : [];
        if (children.length !== 1 || !['choice', 'branch'].includes(children[0].child.type)
          || ((field === 'then' || field === 'otherwise') && children[0].child.options.length !== 2)
          || !children[0].child.options[option]) { valid = false; break; }
        path.push('children', children[0].index, 'options', option);
        node = children[0].child.options[option];
        if (offset < parts.length) {
          const listIndex = parts[offset++];
          const choices = node.type === 'sequence' ? node.children.map((child, index) => ({child,index}))
            .filter(({child}) => child.type !== 'text' || child.value.trim()) : [];
          if (!/^(0|[1-9]\d*)$/.test(listIndex) || offset === parts.length
            || choices.length !== 1 || !['choice','branch'].includes(choices[0].child.type)) { valid = false; break; }
        }
      }
      if (!valid || node.type !== 'sequence') continue;
      // Source list indexes are not display-child indexes: controls vanish,
      // adjacent strings coalesce, and nested choices split text children.
      // Bind only the exact pointed literals in this sequence, never inside
      // another choice, and retain one segment for each physical occurrence.
      const literals = [];
      for (const member of members.sort((left, right) => left.position - right.position)) {
        const row = memberForReference(index, body, member.reference);
        if (row && index.bodySet.has(row)) continue;
        if (!row || !index.membersByBody.get(body)?.includes(row)) { valid = false; break; }
        const rowContext = row.__ptContext || currentRowContext(row);
        if (!literalMemberPointerMatches(body, rowContext, member.reference, context)) { valid = false; break; }
        const original = rowOriginal(row);
        if (!original || tokenList(original).length || /[{}]/.test(original)) { valid = false; break; }
        const sourceProof = sourceSlotValue(binding.sourceSlot, member.reference.source_pointer);
        if (sourceProof.found && sourceProof.value !== member.reference.original) { valid = false; break; }
        const compactProjection = sourceProof.found || !!context.raw?.includes('Template members:')
          && !!rowContext.raw?.includes('Template owners:')
          && !/(?:^|\n)Source pointer:/.test(rowContext.raw || '');
        literals.push({ row, original, position: member.position, strictIndex: !!rowContext.sourcePointer && !compactProjection });
      }
      if (!valid || !literals.length) { binding.rejectedLiteralPointers.add(pointer); continue; }
      const locations = new Map();
      for (const { original } of literals) {
        if (locations.has(original)) continue;
        const matches = [];
        node.children.forEach((child, childIndex) => {
          if (child.type !== 'text' || child.opaqueReference) return;
          for (let start = child.value.indexOf(original); start >= 0; start = child.value.indexOf(original, start + original.length)) {
            matches.push({ childIndex, start });
          }
        });
        if (matches.length !== literals.filter(item => item.original === original).length) { valid = false; break; }
        locations.set(original, matches);
      }
      if (!valid) { binding.rejectedLiteralPointers.add(pointer); continue; }
      const byChild = new Map();
      let previous = [-1, -1];
      let previousPosition = -1;
      for (const { row, original, position, strictIndex } of literals) {
        const location = locations.get(original).shift();
        if (location.childIndex < previous[0] || location.childIndex === previous[0] && location.start < previous[1]) { valid = false; break; }
        const glue = node.children[location.childIndex].value.slice(location.childIndex === previous[0] ? previous[1] : 0, location.start);
        const choices = node.children.slice(previous[0] + 1, location.childIndex)
          .filter(child => child.type === 'choice' || child.type === 'branch').length;
        if (position !== null && (position <= previousPosition || strictIndex
          && position !== previousPosition + choices + (/<br\s*\/?>/i.test(glue) ? 2 : 1))) { valid = false; break; }
        previousPosition = position ?? 0;
        previous = [location.childIndex, location.start + original.length];
        if (!byChild.has(location.childIndex)) byChild.set(location.childIndex, []);
        byChild.get(location.childIndex).push({ row, start: location.start, end: location.start + original.length });
      }
      if (!valid) { binding.rejectedLiteralPointers.add(pointer); continue; }
      for (const [childIndex, segments] of byChild) {
        binding.literalBranches.push({ path: [...path, 'children', childIndex], source: node.children[childIndex].value, segments });
        for (const { row } of segments) {
          binding.literalBranchRows.add(row);
          if (!binding.rows.includes(row)) binding.rows.push(row);
        }
      }
    }

    // Newer exports retain the complete execution path for every literal,
    // including literals next to a nested choice/cycle.  The old grouping
    // above intentionally handled only an all-text sequence.  Bind each
    // pointed text node separately as well; this keeps the nested choice
    // available to resolveLiteralBranches while replacing only the exact
    // occurrence proven by its pointer.
    const locate = (expression, relative) => {
      let node;
      try { node = parseBraceExpr(expression); } catch (_) { return null; }
      const parts = relative.split('/').filter(Boolean);
      let path = [];
      for (let offset = 0; offset < parts.length;) {
        const field = parts[offset++];
        if (field === 'then' || field === 'otherwise' || ['sequence', 'cycle', 'random'].includes(field)) {
          const option = field === 'then' ? 0 : field === 'otherwise' ? 1 : Number(parts[offset++]);
          if (!Number.isInteger(option) || option < 0) return null;
          let choice = node;
          let choicePath = path;
          if (choice?.type === 'sequence') {
            // A render array may contain fixed text beside its nested choice;
            // the pointer identifies that unique choice by structure, never
            // by a display-text ordinal.
            const choices = (choice.children || []).map((child, index) => ({ child, index }))
              .filter(item => item.child.type === 'choice' || item.child.type === 'branch');
            if (choices.length !== 1) return null;
            choice = choices[0].child;
            choicePath = [...path, 'children', choices[0].index];
          }
          if (choice?.type !== 'choice' && choice?.type !== 'branch') return null;
          if (option >= choice.options.length) return null;
          path.splice(0, path.length, ...choicePath, 'options', option);
          node = choice.options[option];
          continue;
        }
        if (!/^(0|[1-9]\d*)$/.test(field) || node?.type !== 'sequence') return null;
        const childIndex = Number(field);
        if (!node.children?.[childIndex]) return null;
        path.push('children', childIndex);
        node = node.children[childIndex];
      }
      return { node, path };
    };
    for (const reference of references) {
      const pointer = reference?.source_pointer || '';
      if (!pointer.startsWith(slotPointer + '/')) continue;
      if ([...binding.rejectedLiteralPointers].some(rejected => pointer === rejected || pointer.startsWith(rejected + '/'))) continue;
      const match = pointer.match(/^(.*)\/(0|[1-9]\d*)$/);
      const row = memberForReference(index, body, reference);
      if (!row || index.bodySet.has(row) || !index.membersByBody.get(body)?.includes(row)) continue;
      const rowContext = row.__ptContext || currentRowContext(row);
      if (!literalMemberPointerMatches(body, rowContext, reference, context) || !rowOriginal(row)) continue;
      const relative = pointer.slice(slotPointer.length);
      if (!match) {
        const located = locate(binding.sourceExpression, relative);
        const textNode = located?.node?.type === 'sequence' && located.node.children?.length === 1
          ? located.node.children[0] : located?.node;
        const path = located?.node?.type === 'sequence' ? [...located.path, 'children', 0] : located?.path;
        if (!textNode || textNode.type !== 'text' || textNode.value !== text(field(row, ['original','source'], ''))) continue;
        if (binding.literalBranches.some(item => samePath(item.path, path))) continue;
        binding.literalBranches.push({path, source:textNode.value,
          segments:[{row,start:0,end:textNode.value.length}]});
        binding.literalBranchRows.add(row);
        if (!binding.rows.includes(row)) binding.rows.push(row);
        continue;
      }
      const located = locate(binding.sourceExpression, relative.slice(0, relative.lastIndexOf('/')));
      if (!located || located.node?.type !== 'sequence') continue;
      const childIndex = Number(match[2]);
      const child = located.node.children?.[childIndex];
      if (!child || child.type !== 'text' || sourceKey(child.value) !== sourceKey(rowOriginal(row))) continue;
      const path = [...located.path, 'children', childIndex];
      if (binding.literalBranches.some(item => samePath(item.path, path))) continue;
      binding.literalBranches.push({
        path,
        source: child.value,
        segments: [{ row, start: 0, end: child.value.length }],
      });
      binding.literalBranchRows.add(row);
      if (!binding.rows.includes(row)) binding.rows.push(row);
    }
  }

  function exactChildBranchPath(expression, childSource, pointer, slotPointer, allowUnpointed = false, members = [], childSlotSource = '', trees) {
    const unpointed = allowUnpointed && !pointer && !slotPointer;
    if (!unpointed && (!pointer || !slotPointer || !slotPointer.startsWith('/'))) return null;
    if (!unpointed && pointer !== slotPointer && !pointer.startsWith(slotPointer + '/')) return null;
    const display = value => {
      if (!/\{(?:\s*"|BuildingBlock:)/.test(value)) return { value, calls: EMPTY_ROWS };
      let result = ''; const calls = [];
      for (let offset = 0; offset < value.length;) {
        if (/^\{\s*"/.test(value.slice(offset))) {
          const block = outerBraceExpressions(value.slice(offset))[0];
          let node;
          try { node = block ? JSON.parse(block) : null; } catch (_) { node = null; }
          if (node && typeof node === 'object' && !Array.isArray(node)
            && Object.keys(node).every(key => ['buildingBlock', 'params'].includes(key))
            && typeof node.buildingBlock === 'string' && node.buildingBlock
            && !/[{}]/.test(node.buildingBlock)) {
            result += '{BuildingBlock:' + node.buildingBlock + '}';
            calls.push(node);
            offset += block.length;
            continue;
          }
        }
        const macro = value.slice(offset).match(/^\{BuildingBlock:[^{}]+\}/);
        if (macro) {
          result += macro[0]; calls.push(null); offset += macro[0].length;
          continue;
        }
        result += value[offset++];
      }
      return { value: result, calls };
    };
    const relative = unpointed ? '' : pointer.slice(slotPointer.length);
    const steps = [];
    const parts = relative.split('/').slice(1);
    let sourcePrefix = slotPointer;
    let branchPrefix = '';
    let sourceItem = null;
    for (let index = 0; index < parts.length;) {
      const field = parts[index++];
      if (field === 'then' || field === 'otherwise') {
        steps.push({ option: field === 'then' ? 0 : 1, conditional: true, branchPrefix, sourceItem });
        sourcePrefix += '/' + field;
      } else if (['sequence', 'cycle', 'random'].includes(field) && /^(0|[1-9]\d*)$/.test(parts[index] || '')) {
        const option = Number(parts[index++]);
        steps.push({ option, conditional: false, branchPrefix, sourceItem });
        sourcePrefix += '/' + field + '/' + option;
      } else return null;
      if (index < parts.length) {
        const item = parts[index++];
        if (!/^(0|[1-9]\d*)$/.test(item) || index === parts.length) return null;
        branchPrefix = sourcePrefix;
        sourceItem = Number(item);
        sourcePrefix += '/' + item;
      }
    }
    // Only complete sequence subtrees count as
    // occurrences. A sibling's longer phrase may share a prefix, but it is
    // not another occurrence of this child's complete branch.
    // Only the already exact pointer-bound case may compare these two source
    // display forms. Raw invocation/parameter metadata is never rewritten.
    const childView = display(childSource);
    const stable = value => JSON.stringify(value, (_key, node) => node && typeof node === 'object'
      && !Array.isArray(node) ? Object.fromEntries(Object.keys(node).sort().map(key => [key, node[key]])) : node);
    const proofView = display(childSlotSource);
    if (!unpointed && proofView.calls.some(call => call != null) && childView.calls.some(call => call != null)
      && (sourceKey(proofView.value).replace(/∅/g, '') !== sourceKey(childView.value).replace(/∅/g, '') || proofView.calls.length !== childView.calls.length
        || proofView.calls.some((call, index) => call != null && childView.calls[index] != null
          && stable(call) !== stable(childView.calls[index])))) return null;
    const source = sourceKey(unpointed ? childSource : childView.value).replace(/∅/g, '');
    const treeKey = unpointed ? `raw:${expression}` : expression;
    let tree = trees?.get(treeKey);
    if (!tree) {
      const parentView = display(expression);
      let root;
      try { root = parseBraceExpr(unpointed ? expression : parentView.value); } catch (_) { return null; }
      const paths = new Map();
      // Retain canonical calls, including their parameters, at each occurrence.
      let callIndex = 0;
      const visit = (node, path) => {
        if (!unpointed && node.opaqueReference) node.sourceInvocation = parentView.calls[callIndex++];
        if (node.type === 'sequence') addFastRow(paths, sourceKey(serializeBraceExpr(node)), { path });
        const field = node.type === 'sequence' ? 'children' : 'options';
        node[field]?.forEach((child, index) => visit(child, [...path, field, index]));
      };
      visit(root, []);
      tree = { root, paths };
      trees?.set(treeKey, tree);
    }
    const { root } = tree;
    const matches = fastRows(tree.paths, source).map(match => match.path);
    if (unpointed) return matches.length === 1 ? matches[0] : null;
    // Identical child source trees may occur under different explicit owner
    // pointers. In that case the pointer steps below disambiguate the AST path.
    if (!matches.length) return null;
    if (matches.length > 1) {
      const occurrences = members.filter(ref => sourceKey(ref?.original) === source && ref?.source_pointer)
        .map(ref => ref.source_pointer);
      if (new Set(occurrences).size !== matches.length) return null;
    }
    let node = root;
    const path = [];
    for (const step of steps) {
      if (node.type !== 'sequence') return null;
      const children = (node.children || []).map((child, index) => ({ child, index }))
        .filter(({ child }) => ['choice', 'branch'].includes(child.type));
      let choice = children.length === 1 && (step.sourceItem == null || step.sourceItem === 0
        || (!members.length && matches.length === 1 && node.children.length === 1)) ? children[0] : null;
      if (!choice && step.branchPrefix) {
        // Fixed strings may coalesce in the display grammar. The complete
        // member pointers still give the ordered dynamic AST item positions.
        const positions = [...new Set(members.flatMap(ref => {
          const prefix = step.branchPrefix + '/';
          if (!ref.source_pointer?.startsWith(prefix)) return [];
          const suffix = ref.source_pointer.slice(prefix.length);
          const match = suffix.match(/^(0|[1-9]\d*)\/(?:then|otherwise|cycle|sequence|random)\//);
          return match ? [Number(match[1])] : [];
        }))].sort((a, b) => a - b);
        if (positions.length === children.length) choice = children[positions.indexOf(step.sourceItem)];
      }
      if (!choice) return null;
      if (step.conditional && choice.child.options.length !== 2) return null;
      const option = step.option;
      if (option >= choice.child.options.length) return null;
      path.push('children', choice.index, 'options', option);
      node = choice.child.options[option];
    }
    if (!matches.some(match => samePath(path, match))) return null;
    const calls = [];
    const collect = subtree => {
      if (subtree.opaqueReference) calls.push(subtree.sourceInvocation);
      for (const child of subtree.children || subtree.options || []) collect(child);
    };
    collect(node);
    if (calls.length !== childView.calls.length || calls.some((call, index) =>
      call != null && childView.calls[index] != null && stable(call) !== stable(childView.calls[index]))) return null;
    return path;
  }

  function bindExactChildPath(index, body, row, binding, context, rowContext) {
    if (!compatibleSourceExecution(body, row)) return false;
    if (sourceWindowMemberMatches(binding, row)) {
      binding.childBodyPaths.set(row, []);
      return true;
    }
    if (binding.sourceSlot) return false;
    let pointer = rowContext.sourcePointer;
    const sources = context.templateSlotSources.filter(item => item?.token === binding.token);
    const expanded = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
    const reference = referenceForMember(context, row, index);
    // A reciprocal edge may identify an older child's array through its first
    // item and slot pointers. Supplied pointers stay authoritative.
    if (!pointer && reference?.source_pointer) {
      const arrayPointer = reference.source_pointer.replace(/\/0$/, '');
      const childSources = rowContext.templateSlotSources;
      if (arrayPointer !== reference.source_pointer && childSources.length
        && childSources.every(item => item.source_pointer?.startsWith(arrayPointer + '/'))) pointer = arrayPointer;
    }
    const unpointed = isCanonicalTemplateRow(body) && isCanonicalTemplateRow(row)
      && !pointer && !context.sourcePointer && !reference?.source_pointer && !context.templateSlotSources.length;
    const path = expanded && (sources.length === 1 || unpointed)
      ? exactChildBranchPath(binding.sourceExpression, expanded, pointer, sources[0]?.source_pointer, unpointed,
        context.templateMembers, rowOriginal(row).replace(TOKEN_RE, token =>
          (rowContext.suppliedSourceSlots || rowContext.slots).find(slot => slot.token === token)?.expression ?? token)) : null;
    if (path === null) return false;
    binding.childBodyPaths.set(row, path);
    return true;
  }

  function bindRowsByDeclaredTokens(index, body, context, bindings) {
    if (index.bodies.length !== 1 || index.compactOwners.size || context.sourcePointer
      || context.templateMembers || context.templateOwners || context.templateSlotSources.length) return false;
    const source = contextFullSentence(context);
    if (!source) return false;
    const byToken = new Map(bindings.map(binding => [binding.token, binding]));
    if (byToken.size !== bindings.length) return false;
    const matches = [];
    for (const row of index.rows) {
      if (row === body) continue;
      const leaf = row.__ptContext;
      const binding = byToken.get(leaf.ownerTokens[0]);
      if (!binding || leaf.ownerTokens.length !== 1 || leaf.sourcePointer || leaf.templateOwners
        || leaf.raw.includes('所属模板') || opaqueCall.test(binding.sourceExpression.trim())
        || leaf.fullSentence !== source || rowOriginal(row) === source
        || !sameIndexedFile(index, body, row)) return false;
      matches.push([binding, row]);
    }
    for (const [binding, row] of matches) binding.rows.push(row);
    return true;
  }

  function compactMemberPath(body, row) {
    const key = rowKey(body);
    const window = BODY_WINDOW.exec(key);
    const stem = compactOwnerKey(window ? key.slice(0, window.index) : key.replace(TEMPLATE_SUFFIX_RE, ''));
    const member = compactOwnerKey(rowKey(row));
    return member.startsWith(stem + '.') ? member.slice(stem.length + 1).split('.') : [];
  }

  function bindCompactChild(index, body, child, bindings) {
    const parent = index.bodyAddresses.get(body);
    const address = index.bodyAddresses.has(child) ? index.bodyAddresses.get(child) : templateAddress(child);
    if (!addressContains(parent, address)) return;
    const relative = address.path.slice(parent.path.length);
    const ordinal = relative[0];
    const pointer = '/' + address.path.join('/');
    const slotPointer = '/' + address.path.slice(0, parent.path.length + 1).join('/');
    const expanded = index.expandedBodyKey.get(child) || sourceKey(expandedBodySource(child));
    if (!expanded) return;
    const childContext = child.__ptContext;
    const opaqueExpanded = !childContext.sourcePointer && !childContext.templateSlotSources.length
      ? sourceKey(expandedBodySource(child, true)) : '';
    const ownedOrdinal = binding => binding.rows.some(row => compactTemplateOwner(index, body, row)
      && compactMemberPath(body, row)[0] === ordinal);
    const candidates = bindings.flatMap(binding => {
      if (binding.dynamicPlaceholder && binding.sourceExpression === binding.token) return [];
      const trees = index.compactChildTrees ??= new Map();
      const path = exactChildBranchPath(binding.sourceExpression, expanded, pointer, slotPointer, false, undefined, '', trees)
        ?? (opaqueExpanded && opaqueExpanded !== expanded
          ? exactChildBranchPath(binding.sourceExpression, opaqueExpanded, pointer, slotPointer, false, undefined, '', trees) : null);
      if (path !== null) return [{ binding, path }];
      return [];
    });
    const pointed = candidates.filter(({ binding }) => ownedOrdinal(binding));
    const match = pointed.length === 1 ? pointed[0] : candidates.length === 1 ? candidates[0] : null;
    if (match) {
      match.binding.childBodyPaths.set(child, match.path);
      match.binding.childBodies.push(child);
      return;
    }
    if (candidates.length || !/^\d+$/.test(ordinal)) return;

    // A window may occupy only the tail of a branch. Keep the preceding
    // siblings in their own scope and reserve childBodyPaths for whole arms.
    if (address.window?.[0] > 0 && relative.length === 2 && ['then', 'otherwise'].includes(relative[1])) {
      const arm = relative[1] === 'then' ? 0 : 1;
      const windows = bindings.flatMap(binding => {
        if (!binding.sourceExpression.includes(expanded)) return [];
        const root = parseBraceExpr(binding.sourceExpression);
        const choice = root.children.length === 1 && root.children[0];
        if (choice?.options?.length !== 2) return [];
        const branch = serializeBraceExpr(choice.options[arm]);
        if (!branch.endsWith(expanded) || branch.indexOf(expanded) !== branch.length - expanded.length) return [];
        const prefix = branch.slice(0, -expanded.length);
        if (!prefix || !ownedOrdinal(binding) && /[^{}|]/.test(prefix)) return [];
        return [{ binding, prefix }];
      });
      if (windows.length === 1) {
        const { binding, prefix } = windows[0];
        (binding.childWindows ||= new Map()).set(child, { path: ['children', 0, 'options', arm], prefix });
        binding.childBodies.push(child);
        return;
      }
    }

    // Placeholder slots have no displayed branch. Reconstruct the immediate
    // options from child addresses and same-slot scalar rows where available.
    const dynamic = bindings.filter(binding => binding.dynamicPlaceholder && binding.sourceExpression === binding.token);
    const byOrdinal = dynamic.filter(binding => ownedOrdinal(binding) || binding.dynamicOrdinal === ordinal);
    const label = expanded.replace(/<[^>]*>/g, '').replace(/[^\p{L}\p{N}]/gu, '').toLowerCase();
    const byLabel = dynamic.filter(binding => !binding.rows.length && binding.dynamicOrdinal === undefined
      && label.startsWith(binding.token.slice(1).split(':')[0].toLowerCase()));
    const binding = byOrdinal.length === 1 ? byOrdinal[0] : byLabel.length === 1 ? byLabel[0] : null;
    if (!binding || relative.length % 2 || !relative.every((part, i) =>
      i % 2 ? ['then', 'otherwise'].includes(part) : /^\d+$/.test(part))) return;
    binding.dynamicOrdinal = ordinal;
    (binding.dynamicChildren ||= []).push({ child, relative, expanded });
    binding.childBodies.push(child);
  }

  function resolveDynamicSource(body, binding) {
    if (!binding.dynamicPlaceholder || binding.sourceExpression !== binding.token) return;
    const items = [...(binding.dynamicChildren || [])];
    for (const row of binding.rows) {
      const relative = compactMemberPath(body, row);
      if (relative.length < 2 || !relative.every((part, i) =>
        i % 2 ? ['then', 'otherwise'].includes(part) : /^\d+$/.test(part))) continue;
      if (relative.length % 2) relative.pop();
      items.push({ relative, expanded: rowOriginal(row) });
    }
    if (new Set(items.map(item => item.relative[0])).size !== 1) return;
    // Compact contexts omit the expression. Recover its conditional arms from
    // the original array addresses, including nested otherwise/then chains.
    const render = (members, depth, path) => {
      const options = ['then', 'otherwise'].map((arm, offset) => {
        const branch = members.filter(item => item.relative[depth + 1] === arm);
        const branchPath = [...path, 'children', 0, 'options', offset];
        const direct = branch.filter(item => item.relative.length === depth + 2);
        if (direct.length) {
          if (direct.length === 1 && direct[0].child) binding.childBodyPaths.set(direct[0].child, branchPath);
          return direct.map(item => item.expanded).join('');
        }
        return branch.length ? render(branch, depth + 2, branchPath) : '';
      });
      return '{' + options.join('|') + '}';
    };
    binding.sourceExpression = render(items, 0, []);
    binding.sourceKey = sourceKey(binding.sourceExpression);
  }

  function bindingsForBody(index, body) {
    if (index.bindingsByBody.has(body)) return index.bindingsByBody.get(body);
    const context = body.__ptContext || currentRowContext(body);
    const compatibility = legacyBodyCompatibility(index, body);
    const effectiveSlots = compatibility?.slots || context.slots.map(slot => ({
      token: slot.token,
      sourceExpression: slot.expression,
      targetExpression: '',
      dynamicPlaceholder: slot.dynamicPlaceholder,
    }));
    const bindings = effectiveSlots.map((slot, sourceIndex) => ({
      token: slot.token,
      tokenKey: sourceKey(slot.token),
      sourceIndex,
      sourceSlot: (context.sourceSlots || []).find(item => item.token === slot.token),
      ownerBody: body,
      sourceExpression: slot.sourceExpression,
      sourceKey: sourceKey(slot.sourceExpression),
      sourceVariants: new Set(sourceVariants(slot.sourceExpression).flatMap(variant =>
        (compatibility || Array.isArray(context.templateMembers))
          ? [sourceKey(variant), sourceKey(renderOnlyEdges(variant).content)] : [sourceKey(variant)])),
      targetExpression: slot.targetExpression || '',
      targetFallbackExpression: slot.targetExpression || '',
      preferChildBodies: Boolean(compatibility || Array.isArray(context.templateMembers) || index.bodyAddresses.get(body)),
      dynamicPlaceholder: slot.dynamicPlaceholder,
      rows: [],
      childBodies: [],
      childBodyPaths: new Map(),
    }));
    index.bindingsByBody.set(body, bindings);
    if (!compatibility && bindRowsByDeclaredTokens(index, body, context, bindings)) {
      for (const binding of bindings) prepareBindingScope(index, binding);
    } else {
      bindBodyCandidates(index, body, context, bindings, compatibility);
    }
    return bindings;
  }

  function bindBodyCandidates(index, body, context, bindings, compatibility) {
    const exactMembers = index.membersByBody.get(body);
    const start = index.position.get(body) ?? -1;
    let end = index.bodyBoundary.get(body);
    if (end === undefined) {
      end = index.rows.length;
      const ordinal = index.bodyOrdinal.get(body) ?? -1;
      for (let candidateOrdinal = ordinal + 1; candidateOrdinal < index.bodies.length; candidateOrdinal += 1) {
        const candidate = index.bodies[candidateOrdinal];
        const position = index.position.get(candidate) ?? -1;
        if (position <= start || !sameIndexedFile(index, body, candidate)) continue;
        const child = index.expandedBodyKey.get(candidate) || sourceKey(expandedBodySource(candidate));
        if (bindings.some(binding => binding.sourceKey && child && (binding.sourceKey === child || binding.sourceKey.includes(child)))) continue;
        end = position;
        break;
      }
      index.bodyBoundary.set(body, end);
    }
    const ambiguous = new Map();
    const candidates = new Set();
    if (exactMembers) exactMembers.forEach(row => candidates.add(row));
    fastRows(index.compactMembers, body).forEach(row => candidates.add(row));
    const addressChildren = index.compactChildren.get(body) || [];
    for (const binding of bindings) {
      for (const row of index.byOriginal.get(binding.tokenKey) || []) candidates.add(row);
      for (const variant of binding.sourceVariants) {
        for (const row of index.byOriginal.get(variant) || []) candidates.add(row);
      }
      for (const row of index.byOwnerToken.get(binding.tokenKey) || []) candidates.add(row);
    }
    const ordinal = index.bodyOrdinal.get(body) ?? -1;
    for (let candidateOrdinal = ordinal + 1; candidateOrdinal < index.bodies.length; candidateOrdinal += 1) {
      const candidate = index.bodies[candidateOrdinal];
      if ((index.position.get(candidate) ?? end) >= end) break;
      candidates.add(candidate);
    }
    const bodyFullSource = contextFullSentence(context);
    const stem = rowKey(body).replace(TEMPLATE_SUFFIX_RE, '');
    const windowRows = [...candidates]
      .filter(row => {
        if (row === body) return false;
        const position = index.position.get(row) ?? -1;
        if (exactMembers) return exactMembers.includes(row);
        if (context.sourcePointer) return false;
        if (compactTemplateOwner(index, body, row)) return true;
        if (index.compactOwners.has(row)) return false;
        if (index.bodyAddresses.get(body) && index.bodyAddresses.get(row)) return false;
        const rowContext = row.__ptContext;
        if (rowContext.sourcePointer || Array.isArray(rowContext.templateOwners)) return false;
        const memberKey = rowKey(row);
        if (stem && memberKey.startsWith(stem + '.')) {
          const nearer = index.bodies.some(child => child !== body && child !== row
            && rowKey(child).replace(TEMPLATE_SUFFIX_RE, '').startsWith(stem + '.')
            && memberKey.startsWith(rowKey(child).replace(TEMPLATE_SUFFIX_RE, '') + '.'));
          if (!nearer) return true;
          if (rowContext.ownerTokens.length || index.bodySet.has(row)) return false;
        }
        const leafFullSource = contextFullSentence(rowContext);
        if ((leafFullSource === bodyFullSource || sourceKey(bodyFullSource) === sourceKey(leafFullSource))
          && leafFullSource !== rowOriginal(row)) return true;
        if (windowContainsKey(body, row)) return true;
        return position > start && position < end && (!rowContext.raw || index.bodySet.has(row));
      })
      .sort((left, right) => index.position.get(left) - index.position.get(right));
    for (const row of windowRows) {
      if (!sameIndexedFile(index, body, row)) continue;
      const rowContext = row.__ptContext || currentRowContext(row);
      const owners = Array.isArray(rowContext.ownerTokens) ? rowContext.ownerTokens : [];
      const original = index.originalKey.get(row) || sourceKey(rowOriginal(row));
      const isBody = index.bodySet.has(row);
      const eligible = bindings.map((binding, bindingIndex) => {
        if (/^\{BuildingBlock:[^{}]+\}$/.test(binding.sourceExpression.trim())) return -1;
        if (isBody && exactMembers) return bindExactChildPath(index, body, row, binding, context, rowContext) ? bindingIndex : -1;
        if (owners.length) return owners.includes(binding.token) ? bindingIndex : -1;
        if (original === binding.tokenKey) return bindingIndex;
        if (isBody) {
          const child = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
          return binding.sourceKey && child && (binding.sourceKey === child || binding.sourceKey.includes(child)) ? bindingIndex : -1;
        }
        return binding.sourceVariants.has(original) ? bindingIndex : -1;
      }).filter(bindingIndex => bindingIndex >= 0).filter(bindingIndex => {
        // A legacy token label identifies a slot, not a repeated occurrence
        // inside it. A different flattened complete expression cannot prove
        // which nested branch owns that leaf; keep it independently visible.
        const leafFullSource = contextFullSentence(rowContext);
        if (exactMembers || isBody || !leafFullSource || leafFullSource === bodyFullSource || compactTemplateOwner(index, body, row)
          || sourceKey(leafFullSource) === sourceKey(rowOriginal(row))
          || sourceShapeForRaw(leafFullSource) === sourceShapeForRaw(bodyFullSource)) return true;
        return legacyOccurrenceCandidates(bindings[bindingIndex].sourceExpression, rowOriginal(row)).length <= 1;
      });
      if (!eligible.length) continue;
      if (isBody) {
        if (exactMembers && eligible.length !== 1) {
          eligible.forEach(bindingIndex => bindings[bindingIndex].childBodyPaths.delete(row));
          continue;
        }
        eligible.forEach(bindingIndex => bindings[bindingIndex].childBodies.push(row));
        continue;
      }
      if (eligible.length === 1 || owners.length) {
        eligible.forEach(bindingIndex => bindings[bindingIndex].rows.push(row));
        continue;
      }
      const signature = `${original}\u0000${eligible.join(',')}`;
      if (!ambiguous.has(signature)) ambiguous.set(signature, { eligible, rows: [] });
      ambiguous.get(signature).rows.push(row);
    }
    ambiguous.forEach(group => {
      // Multiple slots may share identical source wording. Physical row order
      // does not prove slot ownership, even when the row and slot counts match.
      // Leave these rows unbound so writeback cannot draft into a guessed slot.
      group.eligible.forEach(bindingIndex => {
        bindings[bindingIndex].ambiguousRows = [
          ...(bindings[bindingIndex].ambiguousRows || []), ...group.rows,
        ];
      });
    });
    for (const child of addressChildren) bindCompactChild(index, body, child, bindings);
    bindings.forEach(binding => {
      resolveDynamicSource(body, binding);
      const compact = binding.rows.some(row => compactTemplateOwner(index, body, row));
      if (compact) {
        const family = legacyTemplateFamily(body);
        const paths = new Map(binding.rows.map(row => {
          const suffix = family && rowKey(row).startsWith(family.root + '.')
            ? rowKey(row).slice(family.root.length + 1).replace(/^\d+\./, '') : '';
          const path = '/' + suffix.split('.').map(part => ({ cyc: 'cycle', seq: 'sequence', rnd: 'random' })[part] || part).join('/');
          return [row, suffix && compactTemplateOwner(index, body, row)
            && sourceDisplayLiteralAt(binding.sourceExpression, path, index) === rowOriginal(row) ? path : null];
        }));
        if (paths.size > 1 && [...paths.values()].every(Boolean)) {
          const order = index.compactPathOrder ??= new Intl.Collator('en', { numeric: true });
          binding.rows.sort((left, right) => order.compare(paths.get(left), paths.get(right)));
        }
      }
      if (compact || compatibility || context.templateSlotSources.length || (context.sourcePointer && exactMembers)) {
        bindLiteralBranches(index, body, binding, context);
      }
      prepareBindingScope(index, binding);
    });
  }

  const opaqueCall = /^\{BuildingBlock:[^{}]+\}$/;

  function hasOpaqueSlot(bindings) {
    return bindings.some(binding => opaqueCall.test(binding.sourceExpression.trim())
      || binding.childViews?.some(child => hasOpaqueSlot(child.slotBindings)));
  }

  function renderOpaqueTemplate(sentence, target, rendered = new Map()) {
    if (rendered.has(sentence)) return rendered.get(sentence);
    if (target && approvedEmpty(sentence.row)) return { type: 'sequence', children: [] };
    const bindings = new Map(sentence.slotBindings.map(binding => [binding.token, binding]));
    const valid = (candidate, omissions = false) => {
      const tokens = tokenList(candidate);
      return candidate && (omissions || tokens.length === bindings.size) && new Set(tokens).size === tokens.length
        && tokens.every(token => bindings.has(token));
    };
    const source = [sentence.context?.sourceExpression, sentence.sourceTemplate, sentence.row?.original]
      .map(safeSourceExpression).find(candidate => valid(candidate));
    if (!source) return null;
    const translation = target && [sentence.displayTemplate, sentence.targetTemplate, sentence.templateTranslation]
      .find(candidate => valid(candidate, effectiveStage(sentence.row) > 0));
    const template = translation || source;
    const expand = (node, active) => {
      if (node.type === 'token' && !node.opaqueReference) {
        const binding = bindings.get(node.raw);
        if (!binding) return node;
        const source = binding.sourceExpression.trim();
        if (source === binding.token || opaqueCall.test(source)) return { ...node, opaqueReference: true };
        const expression = target ? binding.targetExpression : binding.sourceExpression;
        if (!expression || expression.trim() === '∅' || active.has(binding)) return { type: 'sequence', children: [] };
        let root = parseBraceExpr(expression);
        const paths = target && binding.childTargetBodyPaths instanceof Map ? binding.childTargetBodyPaths : binding.childBodyPaths;
        const children = (binding.childViews || []).map(child => ({ child, path: paths?.get(child.row) }))
          .filter(item => Array.isArray(item.path)).sort((a, b) => a.path.length - b.path.length);
        const replaced = [];
        for (const { child, path } of children) {
          if (replaced.some(parent => parent.every((part, index) => part === path[index]))) continue;
          let parent = root;
          for (const part of path.slice(0, -1)) parent = parent?.[part];
          if (path.length && !parent?.[path.at(-1)]) continue;
          const nested = renderOpaqueTemplate(child, target, rendered);
          if (!nested) continue;
          replaced.push(path);
          if (path.length) parent[path.at(-1)] = nested;
          else root = nested;
        }
        return expand(root, new Set([...active, binding]));
      }
      if (node.type === 'sequence') return { ...node, children: node.children.map(child => expand(child, active)) };
      if (node.options) return { ...node, options: node.options.map(child => expand(child, active)) };
      return node;
    };
    const display = expand(parseBraceExpr(template), new Set());
    rendered.set(sentence, display);
    return display;
  }

  function provedBodySource(body, context) {
    if (!context.sourcePointer || !context.sourceWindow) return '';
    const original = text(field(body, ['original', 'source'], ''));
    const tokens = tokenList(original);
    const slots = new Map(context.sourceSlots.map(slot => [slot.token, slot]));
    if (!tokens.length || !tokens.every(token => slots.has(token))) return '';
    try {
      return original.replace(TOKEN_RE, token => symbolicSourceNode(slots.get(token).source_node));
    } catch (_) { return ''; }
  }

  function expandBodyDisplaySource(body, index, source, typed) {
    let result = typed ? text(field(body, ['original', 'source'], '')) : source;
    for (const binding of bindingsForBody(index, body)) {
      const node = binding.sourceSlot?.source_node ?? sourceAstExpression(binding.sourceExpression);
      const display = node ? resolveSourceNode(binding, node, index, new Set(), null, null, true) : binding.sourceExpression;
      result = result.split(binding.token).join(display ?? binding.sourceExpression);
      if (node && binding.sourceExpression) result = result.split(binding.sourceExpression).join(display ?? binding.sourceExpression);
    }
    return result;
  }

  function preserveBodyCalls(sentence, index, source, reviewOnly, opaqueTargets) {
    const { row: body, context, slotBindings } = sentence;
    const fields = ['englishComplete', 'chineseComplete', 'rawCompleteSource'];
    const typed = context.sourceSlots?.length;
    if (!reviewOnly) {
      const calls = new Map();
      const visited = new Set();
      const collect = current => {
        if (visited.has(current)) return;
        visited.add(current);
        for (const slot of current.__ptContext.slots) {
          const expression = sourceMetadataText(slot.expression, true);
          if (opaqueCall.test(expression.trim())) calls.set(slot.token, expression);
        }
        for (const child of index.membersByBody.get(current) || []) if (index.bodySet.has(child)) collect(child);
      };
      collect(body);
      for (const [token, expression] of calls) {
        for (const key of typed ? fields : ['rawCompleteSource'])
          sentence[key] = sentence[key].split(token).join(expression);
      }
    }
    for (const key of fields) sentence[key] = sourceMetadataText(sentence[key], true);
    if (!typed && hasOpaqueSlot(slotBindings)
      && (source.includes('{BuildingBlock:') || sentence.translation.includes('{BuildingBlock:'))) {
      const english = renderOpaqueTemplate(sentence, false);
      const chinese = renderOpaqueTemplate(sentence, true, opaqueTargets);
      if (english && chinese) {
        sentence.opaqueDisplay = true;
        sentence.englishComplete = serializeBraceExpr(english);
        sentence.chineseComplete = serializeBraceExpr(chinese);
      }
    }
  }

  function displayChildPaths(index, binding, childViews, context) {
    let paths = binding.childBodyPaths;
    if (binding.sourceSlot) for (const view of childViews) {
      const supplied = paths.get(view.row);
      if (!Array.isArray(supplied) || supplied.length || !view.context.sourcePointer
        || !Array.isArray(view.context.sourceWindow)) continue;
      // A captured window may cover only part of the display subtree.
      const expanded = index.expandedBodyKey.get(view.row) || sourceKey(expandedBodySource(view.row));
      const source = view.sourceTemplate.replace(TOKEN_RE, token =>
        (view.context.suppliedSourceSlots || view.context.slots).find(slot => slot.token === token)?.expression ?? token);
      const path = expanded ? exactChildBranchPath(binding.sourceExpression, expanded,
        view.context.sourcePointer, binding.sourceSlot.source_pointer, false, context.templateMembers, source) : null;
      if (paths === binding.childBodyPaths) paths = new Map(paths);
      if (path === null) paths.delete(view.row);
      else paths.set(view.row, path);
    }
    if (!context.sourcePointer && !Array.isArray(context.templateMembers) && !context.templateSlotSources.length) {
      for (const view of childViews) {
        if (paths.has(view.row) || binding.childWindows?.has(view.row) || view.context.sourcePointer || view.context.templateSlotSources.length) continue;
        // An unpointed child needs one complete and unique subtree match.
        const expanded = index.expandedBodyKey.get(view.row) || sourceKey(expandedBodySource(view.row));
        const path = expanded ? exactChildBranchPath(binding.sourceExpression, expanded, '', '', true) : null;
        if (path === null) continue;
        if (paths === binding.childBodyPaths) paths = new Map(paths);
        paths.set(view.row, path);
      }
    }
    return paths;
  }

  function reconstructBodyGroup(body, index) {
    const context = body.__ptContext || currentRowContext(body);
    const fullSentence = contextFullSentence(context, rowOriginal(body));
    // Reuse child displays produced while resolving the parent. Any recursion
    // guard discards these because standalone child resolution has a new stack.
    const fallback = { used: false, targetTemplate: false, leaves: [], bodyDisplays: new Map() };
    const deleted = approvedEmpty(body);
    const targetTemplate = translatedTemplate(body, true);
    let rendered = resolveBody(body, index, new Set(), fallback, true, targetTemplate);
    const bodyDisplays = fallback.bodyDisplays;
    delete fallback.bodyDisplays;
    // Postpositive/body-review-only roots are source-only rows: unlike normal
    // runtime bodies they intentionally have no leaf rows in ParaTranz. Keep
    // the root visible and editable by exposing its token skeleton instead of
    // dropping the sentence when no runtime translation can be resolved.
    const reviewOnlyRoot = isPostpositiveTemplateRow(body);
    if (!deleted && reviewOnlyRoot && (!rendered || tokenList(rendered).length)) {
      rendered = targetTemplate
        || (rowUsesTranslation(body) && rowTranslation(body))
        || rowOriginal(body)
        || contextSourceExpression(context, rowOriginal(body))
        || contextFullSentence(context, rowOriginal(body));
      if (rendered) {
        fallback.used = true;
        fallback.targetTemplate = true;
      }
    }
    // A direct self-binding is an exported opaque call, not a missing leaf.
    // Keep only that explicitly declared token; unknown references and
    // cross-token cycles must still prevent an ordinary body from resolving.
    const remainingTokens = tokenList(rendered);
    const unresolvedTokens = remainingTokens.length && !reviewOnlyRoot && remainingTokens.some(token =>
      !context.slots.some(slot => slot.token === token && slot.expression.trim() === token)
      || tokenList(rowOriginal(body)).filter(value => value === token).length !== 1
      || remainingTokens.filter(value => value === token).length !== 1);
    if (!deleted && (
      !rendered
      || unresolvedTokens
      || (!fallback.used && !targetTemplate && hasUntranslatedWords(fullSentence, rendered))
      || (!fallback.used && !targetTemplate && !usefulTranslation(rendered, fullSentence))
    )) return null;
    const compatibility = legacyBodyCompatibility(index, body);
    // The complete-sentence view must retain the expanded topology.  The
    // source-expression token skeleton is only the writeback/template form;
    // preferring it here collapses the view to a single leaf when the target
    // template was malformed or copied from a leaf row.
    const typed = Boolean(context.sourceSlots?.length);
    const proofSource = typed ? provedBodySource(body, context) : '';
    const source = proofSource || compatibility?.completeSource || fullSentence
      || contextSourceExpression(context, rowOriginal(body)) || rowOriginal(body);
    // The exact current template owns its fixed literals; the human full
    // sentence may flatten calls and omit their parameters or empty controls.
    const completeSource = typed || source.includes('⟦') || /\{\s*"/.test(source)
      ? expandBodyDisplaySource(body, index, source, typed) : source;
    const rawContextSource = contextRawFullSentence(context, source);
    let rawCompleteSource = rawContextSource
      && (rawContextSource === completeSource
        || sourceShapeForRaw(sourceMetadataText(rawContextSource, true)) === sourceShapeForRaw(sourceMetadataText(completeSource, true)))
      ? rawContextSource : completeSource;
    if (typed) {
      // Metadata may retain an explicit empty-arm marker, but the current
      // SOURCE expansion owns its literal boundary bytes, not display trim.
      rawCompleteSource = (completeSource.match(/^\s*/)?.[0] || '') + rawCompleteSource.trim()
        + (completeSource.match(/\s*$/)?.[0] || '');
    }
    const publicSource = tokenList(source).length ? source : rawCompleteSource;
    const claimedRows = [];
    const visitedBodies = new Set();
    const collectOwnedRows = currentBody => {
      if (visitedBodies.has(currentBody)) return;
      visitedBodies.add(currentBody);
      for (const binding of bindingsForBody(index, currentBody)) {
        binding.rows.forEach(row => claimedRows.push(row));
        binding.childBodies.forEach(child => {
          claimedRows.push(child);
          collectOwnedRows(child);
        });
      }
      for (const member of index.membersByBody.get(currentBody) || []) {
        if (index.bodySet.has(member) && !bindingsForBody(index, currentBody).some(binding => binding.childBodies.includes(member))) continue;
        claimedRows.push(member);
        if (index.bodySet.has(member)) collectOwnedRows(member);
      }
      for (const member of fastRows(index.compactMembers, currentBody)) {
        if (!index.bodySet.has(member) && !member.__ptContext.ownerTokens.length) claimedRows.push(member);
      }
    };
    collectOwnedRows(body);
    if (!context.sourcePointer && !Array.isArray(context.templateMembers)) {
      const expanded = compatibility ? sourceKey(expandedBodySource(body)) : index.expandedBodyKey.get(body);
      for (const row of index.byOriginal.get(expanded) || []) {
        if (row !== body && sameIndexedFile(index, body, row)) claimedRows.push(row);
      }
    }
    const seenClaimedRows = new Set();
    const uniqueClaimedRows = claimedRows
      .filter(row => !seenClaimedRows.has(row) && (seenClaimedRows.add(row), true))
      .sort((left, right) => (index.position.get(left) ?? 0) - (index.position.get(right) ?? 0));
    const templateTranslation = deleted ? '' : targetTemplate || rowOriginal(body);
    const childViewsByBody = new Map();
    const opaqueTargets = new Map();
    const activeViews = new Set([body]);
    const publicBindings = (currentBody, template) => {
      const targetOrder = new Map(tokenList(template).map((token, index) => [token, index]));
      return bindingsForBody(index, currentBody).map(binding => {
        // A nested leaf belongs to its local body and slot, not to all equal
        // text in the parent expression. Keep direct rows unchanged and expose
        // the resolver's admitted child identity graph for flow annotation.
        const childViews = binding.childBodies.length ? binding.childBodies.map(childView).filter(Boolean) : [];
        const childBodyPaths = childViews.length
          ? displayChildPaths(index, binding, childViews, currentBody.__ptContext) : binding.childBodyPaths;
        return {
          ...binding,
          targetIndex: targetOrder.has(binding.token) ? targetOrder.get(binding.token) : binding.sourceIndex,
          childViews,
          childBindings: new Map(childViews.map(view => [view.row, view])),
          childBodyPaths,
        };
      }).sort((left, right) => left.targetIndex - right.targetIndex);
    };
    const childView = child => {
      if (activeViews.has(child)) return null;
      if (childViewsByBody.has(child)) return childViewsByBody.get(child);
      activeViews.add(child);
      const sourceTemplate = rowOriginal(child);
      const targetTemplate = translatedTemplate(child, true);
      const templateTranslation = approvedEmpty(child) ? '' : targetTemplate || sourceTemplate;
      const chineseComplete = bodyDisplays?.get(child)
        ?? resolveBody(child, index, new Set(), { used: false, targetTemplate: false, leaves: [] }, true, targetTemplate);
      const slotBindings = publicBindings(child, templateTranslation);
      const owned = new Set([child]);
      for (const binding of slotBindings) {
        binding.rows.forEach(row => owned.add(row));
        binding.childViews.forEach(view => view.rows.forEach(row => owned.add(row)));
      }
      for (const member of index.membersByBody.get(child) || []) {
        if (index.bodySet.has(member) && !slotBindings.some(binding => binding.childBodies.includes(member))) continue;
        owned.add(member);
      }
      for (const member of fastRows(index.compactMembers, child)) {
        if (!index.bodySet.has(member) && !member.__ptContext.ownerTokens.length) owned.add(member);
      }
      const view = {
        row: child,
        displayTemplate: displayTemplate(child, index, templateTranslation),
        sourceTemplate,
        targetTemplate,
        templateTranslation,
        englishComplete: expandBodyDisplaySource(child, index, sourceTemplate, Boolean(child.__ptContext.sourceSlots?.length)),
        chineseComplete,
        context: child.__ptContext || currentRowContext(child),
        slotBindings,
        rows: [child, ...[...owned].filter(row => row !== child)
          .sort((left, right) => (index.position.get(left) ?? 0) - (index.position.get(right) ?? 0))],
      };
      if (!view.context.sourceSlots?.length && hasOpaqueSlot(slotBindings) && chineseComplete.includes('{BuildingBlock:')) {
        const display = renderOpaqueTemplate(view, true, opaqueTargets);
        if (display) {
          view.expandedTarget = chineseComplete;
          view.chineseComplete = serializeBraceExpr(display);
        }
      }
      activeViews.delete(child);
      childViewsByBody.set(child, view);
      return view;
    };
    const slotBindings = publicBindings(body, templateTranslation);
    const authorTargetIssues=[body,...uniqueClaimedRows].map(authorTargetIssue).filter(Boolean);
    const fallbackStatus = authorTargetIssues.length ? 'unresolved-author-target'
      : fallback.targetTemplate ? 'source-template' : fallback.leaves.length ? 'partial-leaves' : 'none';
    const sentence = {
      kind: 'template',
      displayTemplate: displayTemplate(body, index, templateTranslation),
      sourceTemplate: rowOriginal(body),
      targetTemplate,
      // Keep englishComplete as the normalized UI/writeback string.  The
      // physical publication source, including standalone `∅`, lives in
      // rawCompleteSource so leaf consumers retain the established AST shape.
      englishComplete: fallback.targetTemplate && !targetTemplate ? rawCompleteSource : completeSource,
      chineseComplete: rendered,
      fallbackStatus,
      authorTargetIssues,
      fallback,
      source: publicSource,
      full: publicSource,
      fullSentence: publicSource,
      rawCompleteSource,
      translation: rendered,
      translated: rendered,
      templateTranslation,
      slotTemplate: templateTranslation,
      row: body,
      rows: [body, ...uniqueClaimedRows.filter(row => row !== body)],
      keys: [text(field(body, ['key'], ''))].filter(Boolean),
      rowIndexes: [body.__rowIndex],
      context,
      slotBindings,
      __body: true,
      __claimedRows: uniqueClaimedRows,
    };
    const callSyntax = /\{(?:BuildingBlock:|\s*")/;
    if (typed || index.membersByBody.has(body) || callSyntax.test(completeSource) || callSyntax.test(rendered)
      || callSyntax.test(rawCompleteSource) || context.slots.some(slot => callSyntax.test(slot.expression))) {
    preserveBodyCalls(sentence, index, source, reviewOnlyRoot, opaqueTargets);
    }
    sentence.translation = sentence.chineseComplete;
    sentence.translated = sentence.chineseComplete;
    return sentence;
  }

  function normaliseRows(input, file = '') {
    if (Array.isArray(input)) return input.map(value => {
      const row = value && typeof value === 'object' ? value : { original: text(value) };
      return file && !rowFile(row) ? { ...row, __file: file } : row;
    });
    if (!input || typeof input !== 'object') return [];
    for (const key of ['rows', 'strings', 'data', 'results', 'items']) {
      if (Array.isArray(input[key])) return normaliseRows(input[key], file || selectedFile(input));
    }
    const flattened = [];
    for (const [path, values] of Object.entries(input)) {
      if (!Array.isArray(values)) continue;
      for (const row of values) flattened.push({ ...(row || {}), __file: field(row, ['relative_path', 'file', 'path'], path) || path });
    }
    return flattened;
  }

  function rowFile(row) {
    const route = field(row, ['__file', 'relative_path', 'relativePath', 'path'], '');
    if (route) return physicalRoute(route);
    const file = field(row, ['file'], '');
    if (file && typeof file === 'object') return selectedFile(file);
    return typeof file === 'string' && !/^\d+$/.test(file) ? physicalRoute(file) : '';
  }

  function selectedFile(file) {
    if (typeof file === 'string') return physicalRoute(file);
    if (!file || typeof file !== 'object') return '';
    return physicalRoute(field(file, ['relative_path', 'relativePath', 'file', 'path', 'name', 'filename'], ''));
  }

  function preserveExactStandaloneEdges(sentence) {
    if (!sentence || sentence.rows?.length !== 1) return sentence;
    const row = sentence.rows[0];
    const original = text(field(row, ['original', 'source'], ''));
    const translation = text(field(row, ['translation', 'translated'], ''));
    if (!original.trim() || tokenList(original).length || /[{}]/.test(original)
      || text(sentence.source).trim() !== original.trim()
      || sentence.chineseComplete !== translation.trim()
      || !usefulTranslation(translation, original)) return sentence;
    for (const name of ['englishComplete', 'source', 'full', 'fullSentence']) sentence[name] = original;
    for (const name of ['chineseComplete', 'translation', 'translated']) sentence[name] = translation;
    return sentence;
  }

  function reconstructGroup(members) {
    const first = members[0];
    const context = currentRowContext(first);
    const source = contextFullSentence(context, text(field(first, ['original', 'source'], '')).trim())
      || text(field(first, ['original', 'source'], '')).trim();
    if (!source) return null;
    const tokenValues = Object.create(null);
    const plainValues = [];
    const candidates = [];
    const candidateRows = [];
    const keys = [];
    const untranslated = [];
    const represented = [];
    for (const row of members) {
      const original = text(field(row, ['original', 'source'], '')).trim();
      const translation = rowTranslation(row);
      represented.push(row);
      if (field(row, ['key'], '')) keys.push(text(field(row, ['key'])));
      if (!rowUsesTranslation(row)) {
        if (original && !untranslated.includes(original)) untranslated.push(original);
        continue;
      }
      const originals = tokenList(original);
      const translatedTokens = tokenList(translation);
      if (originals.length === 1 && TOKEN_ONE_RE.test(original)) {
        tokenValues[originals[0]] = translation;
      } else if (translatedTokens.length || originals.length > 1 || original === source) {
        candidates.push(translation);
        candidateRows.push(row);
      } else if (original) {
        plainValues.push({ original, translation });
      }
    }

    if (!represented.length) return null;
    let rendered = '';
    // Prefer an already translated template.  Its fixed text is authoritative;
    // only ⟦Name:NN⟧ identities are filled from leaf translations.
    const template = candidates.find(value => tokenList(value).length > 0);
    const templateTranslation = template || '';
    if (template) rendered = replaceTokenIdentity(template, tokenValues);
    else if (candidates.length) rendered = candidates[0];
    else {
      rendered = source;
      for (const token of tokenList(rendered)) {
        if (tokenValues[token] !== undefined) rendered = rendered.replace(token, tokenValues[token]);
        else if (context.slotMap[token]) {
          rendered = rendered.replace(token, context.slotMap[token]);
        }
      }
      for (const pair of plainValues) rendered = replaceFirst(rendered, pair.original, pair.translation);
    }
    const translatedCount = plainValues.length + candidates.length + Object.keys(tokenValues).length;
    if (!rendered && !translatedCount) return null;
    const fallbackLeaves = translatedCount ? untranslated.filter(value => value !== source) : [source];
    const fallback = {
      used: translatedCount === 0 || fallbackLeaves.length > 0,
      targetTemplate: false,
      leaves: [...new Set(fallbackLeaves)],
    };
    const fallbackStatus = translatedCount === 0 ? 'untranslated'
      : fallback.used ? 'partial-leaves' : 'none';
    const primary = candidateRows[0] || represented.find(rowUsesTranslation) || first;
    return preserveExactStandaloneEdges({
      kind: 'plain',
      englishComplete: source,
      chineseComplete: rendered.trim(),
      fallbackStatus,
      fallback,
      source,
      full: source,
      fullSentence: source,
      translation: rendered.trim(),
      translated: rendered.trim(),
      templateTranslation,
      slotTemplate: templateTranslation,
      row: primary,
      rows: represented,
      keys: [...new Set(keys)],
      rowIndexes: represented.map((row, index) => row.__rowIndex === undefined ? index : row.__rowIndex),
      context,
    });
  }

  function reconstructFallbackRow(row) {
    const source = rowOriginal(row);
    if (!source) return null;
    const context = row.__ptContext || currentRowContext(row);
    const translated = rowIsActive(row) ? normalizeTargetText(row) : '';
    const empty = approvedEmpty(row);
    const rendered = empty ? '' : translated || source;
    const fallback = {
      used: !translated && !empty,
      targetTemplate: false,
      leaves: translated || empty ? [] : [source],
    };
    return preserveExactStandaloneEdges({
      kind: 'plain',
      englishComplete: source,
      chineseComplete: rendered,
      fallbackStatus: translated || empty ? 'none' : 'untranslated',
      authorTargetIssues: [authorTargetIssue(row)].filter(Boolean),
      fallback,
      source,
      full: source,
      fullSentence: source,
      translation: rendered,
      translated: rendered,
      templateTranslation: '',
      slotTemplate: '',
      row,
      rows: [row],
      keys: [rowKey(row)].filter(Boolean),
      rowIndexes: [row.__rowIndex],
      context,
    });
  }

  function reconstructUnresolvedBodyRow(row) {
    const context = row.__ptContext || currentRowContext(row);
    const authorIssue = authorTargetIssue(row);
    // Legacy target-only Slots are not a source or ownership contract. If
    // their body could not render, or an unproved authored omission rejects
    // a native body, retain its physical pair for the read-only appendix.
    if (!context.isBodyTemplate || (!context.targetSlots?.length && !authorIssue)
      || context.sourcePointer || Array.isArray(context.templateMembers)
      || Array.isArray(context.templateOwners)) return null;
    const source = rowOriginal(row);
    if (!source) return null;
    const authored = rowIsActive(row);
    const target = approvedEmpty(row) ? '' : authored ? rowTranslation(row) : source;
    return {
      kind: 'plain', englishComplete: source, chineseComplete: target,
      source, full: source, fullSentence: source, translation: target, translated: target,
      templateTranslation: '', slotTemplate: '', row, rows: [row],
      keys: [rowKey(row)].filter(Boolean), rowIndexes: [row.__rowIndex], context,
      authorTargetIssues: authorIssue ? [authorIssue] : [],
      fallbackStatus: authorIssue ? 'unresolved-author-target' : 'unresolved-template',
      fallback: { used: true, targetTemplate: !authored, leaves: tokenList(source), unresolved: true },
    };
  }

  function unclaimedFallback(row, index, authorDiagnostics) {
    if (!index.bodySet.has(row)) return reconstructFallbackRow(row);
    const fallback = reconstructUnresolvedBodyRow(row);
    if (fallback?.fallbackStatus === 'unresolved-author-target'
      && bindingsForBody(index, row).some(binding => binding.rows.length)) {
      authorDiagnostics.push(fallback);
      return null;
    }
    return fallback;
  }

  function legacySourceShape(value) {
    return withoutEmptyBranchMarkers(value).replace(/\|}/g, '}').replace(/\s+/g, ' ').trim();
  }

  function legacyWordCharacter(value) {
    return /[\p{L}\p{N}_]/u.test(text(value));
  }

  function legacyOccurrenceBoundary(source, start, end, fragment) {
    const value = text(fragment);
    if (!value || !/[\p{L}\p{N}]/u.test(value)) return true;
    const before = value[0];
    const after = value[value.length - 1];
    return !(legacyWordCharacter(before) && legacyWordCharacter(text(source)[start - 1]))
      && !(legacyWordCharacter(after) && legacyWordCharacter(text(source)[end]));
  }

  function legacyOccurrenceCandidates(source, original) {
    const haystack = text(source);
    const raw = text(original);
    const trimmed = raw.trim();
    // Preserve exact whitespace when it exists. Only use the trimmed spelling
    // when the exporter included context padding that is absent from the
    // complete sentence (a common fixed-literal export shape).
    const variants = raw ? [{ fragment: raw, padded: false }] : [];
    if (trimmed && trimmed !== raw) variants.push({ fragment: trimmed, padded: true });
    for (const variant of variants) {
      const fragment = variant.fragment;
      const result = [];
      let from = 0;
      while (from <= haystack.length) {
        const matchStart = haystack.indexOf(fragment, from);
        if (matchStart < 0) break;
        let start = matchStart;
        let end = matchStart + fragment.length;
        if (variant.padded) {
          const leftPadding = raw.length - raw.trimStart().length;
          const rightPadding = raw.length - raw.trimEnd().length;
          let remaining = leftPadding;
          while (start > 0 && remaining > 0 && /\s/u.test(haystack[start - 1])) {
            start -= 1;
            remaining -= 1;
          }
          remaining = rightPadding;
          while (end < haystack.length && remaining > 0 && /\s/u.test(haystack[end])) {
            end += 1;
            remaining -= 1;
          }
        }
        if (legacyOccurrenceBoundary(haystack, start, end, haystack.slice(start, end)))
          result.push({ start, end, fragment: haystack.slice(start, end) });
        from = Math.max(matchStart + fragment.length, matchStart + 1);
      }
      if (result.length) return result;
    }
    return [];
  }

  function legacyMemberSourcePath(key) {
    const block = text(key).match(/^BB\.([^.]+)\.(.*)$/);
    if (!block) return '';
    const aliases = { else: 'otherwise', seq: 'sequence', cyc: 'cycle', rnd: 'random' };
    return '/buildingBlocks/' + block[1] + '/' + block[2].split('.')
      .map(part => aliases[part] || part).join('/');
  }

  function legacyTemplateFamily(row) {
    const key = rowKey(row);
    const block = key.match(/^(?:[^.]+\.)+buildingBlocks\.([^.]+)\.(.*)$/);
    const stitch = key.match(/^[^.]+\.stitches\.(.*?)\.content\.(.*)$/);
    if (!block && !stitch) return null;
    const root = block ? 'BB.' + block[1] : stitch[1].replace(/\.stitches\./g, '.');
    const path = block ? '/buildingBlocks/' + block[1] + '/' + block[2].split('.').join('/')
      : '/' + key.slice(key.indexOf('stitches.')).split('.').join('/');
    const context = currentRowContext(row);
    const owner = context.raw.match(/^Source owner:\s*(.+)$/m)?.[1]?.trim();
    const marker = block ? '.buildingBlocks.' : '.stitches.';
    if (owner && owner !== key.slice(0, key.indexOf(marker))) return null;
    const pointer = context.sourcePointer;
    if (pointer && !path.startsWith(pointer + '/')) return null;
    if (pointer && Array.isArray(context.sourceWindow)) {
      const suffix = path.slice(pointer.length + 1).split('/')[0];
      if (suffix !== context.sourceWindow.join('-')) return null;
      if (block && [...(context.templateMembers || []), ...context.templateSlotSources].some(reference => {
        const source = text(reference.source_pointer);
        if (!source.startsWith(pointer + '/')) return true;
        const ordinal = Number(source.slice(pointer.length + 1).split('/')[0]);
        return !Number.isInteger(ordinal) || ordinal < context.sourceWindow[0] || ordinal >= context.sourceWindow[1];
      })) return null;
    }
    const node = pointer || path.replace(/\/__template__$/, '');
    // Old native body rows predate explicit members. Their encoded source
    // family only bounds a unique display window; it grants no writeback.
    if (block && !pointer && isTemplateRow(row)
      && !Array.isArray(context.templateMembers) && !Array.isArray(context.templateOwners)
      && context.slots.length && /\.\d+-\d+\.root[^.]*\.__body_template__$/.test(key))
      return { root, node, explicitLegacy: false };
    if (!node.startsWith('/') || (block && node.endsWith('/__body_template__'))) return null;
    // Old local templates have no source-window header. Their exact members
    // and slot pointers must prove the same subtree as their source key.
    if (block && !pointer) {
      if (!Array.isArray(context.templateMembers) || !context.templateSlotSources.length) return null;
      if ([...context.templateMembers, ...context.templateSlotSources]
        .some(reference => !text(reference.source_pointer).startsWith(node + '/'))) return null;
      if (context.templateMembers.some(reference => legacyMemberSourcePath(reference.key) !== reference.source_pointer)) return null;
    }
    return { root, node, explicitLegacy: Boolean(block && !pointer) };
  }

  const fastIndexes = new WeakMap();
  const EMPTY_ROWS = [];
  const BLOCK_KEY = /(?:^|\.)buildingBlocks\.([^.[\]]+)/;
  const BODY_WINDOW = /\.(\d+)-(\d+)\.root[^.]*\.__body_template__$/;
  const FIGHT_BOUNDARY = /\.\d+(?:\.|$)/;
  const PATH_ALIASES = { else: 'otherwise', cyc: 'cycle', seq: 'sequence', rnd: 'random' };
  const addressSegment = part => Object.hasOwn(PATH_ALIASES, part) ? PATH_ALIASES[part] : part;

  function templateAddress(row) {
    const key = rowKey(row);
    const file = rowFileIdentity(row);
    const context = row.__ptContext || currentRowContext(row);
    if (context.sourcePointer && isTemplateRow(row)) {
      return { file, owner: key.match(/^s([12])\./i)?.[1] || key.match(/^Sorcery([12])\./i)?.[1] || '',
        path: context.sourcePointer.slice(1).split('/').map(part => addressSegment(part.replace(/~1/g, '/').replace(/~0/g, '~'))),
        window: context.sourceWindow };
    }
    return compactAddress(key, file);
  }

  function compactAddress(key, file) {
    const body = key.match(/^s([12])\.((?:stitches|buildingBlocks)\..+)\.(\d+)-(\d+)\.root[^.]*\.__body_template__$/);
    if (body && Number(body[4]) > Number(body[3])) {
      return { file, owner: body[1], path: body[2].split('.').map(addressSegment), window: [Number(body[3]), Number(body[4])] };
    }
    if (!key.endsWith('.__template__')) return null;
    const stem = key.replace(TEMPLATE_SUFFIX_RE, '');
    const canonical = stem.match(/^Sorcery([12])\..*?\b(buildingBlocks|stitches)\.(.+)$/);
    if (canonical) return { file, owner: canonical[1], path: [canonical[2], ...canonical[3].split('.').map(addressSegment)], window: null };
    const fight = stem.match(/^(?:Sorcery([12])\.(.+?)\.)?situationContent\.(.+)$/);
    return fight ? { file, owner: fight[1] || '', path: [fight[2] || '', 'situationContent', ...fight[3].split('.').map(addressSegment)], window: null } : null;
  }

  function addressContains(parent, child) {
    if (!parent || !child || (parent.file && child.file && parent.file !== child.file)
      || (parent.owner && child.owner && parent.owner !== child.owner)
      || parent.path.length >= child.path.length || !parent.path.every((part, i) => part === child.path[i])) return false;
    if (!parent.window) return true;
    const ordinal = child.path[parent.path.length];
    return /^\d+$/.test(ordinal) && Number(ordinal) >= parent.window[0] && Number(ordinal) < parent.window[1];
  }

  function sourceAddress(key) {
    if (key.startsWith('BB.')) return key;
    if (key.startsWith('buildingBlocks.') || key.includes('.buildingBlocks.')) {
      const block = BLOCK_KEY.exec(key);
      if (block) return `BB.${block[1]}` + key.slice(block.index + block[0].length);
    }
    if (key[0] !== 's' || !/^s\d+\.stitches\./.test(key)) return key;
    return key.replace(/^s\d+\.stitches\./, '').replace(/\.stitches\./g, '.').replace(/\.content(?=\.|$)/g, '');
  }

  function ownerScope(key, root) {
    let end = key.indexOf('.');
    if (end < 0) return key;
    if (key.startsWith('BB.')) {
      end = key.indexOf('.', 3);
    } else if (key.startsWith('Sorcery') && key.includes('.situationContent.')) {
      end = key.search(FIGHT_BOUNDARY);
    } else if (root && key[0] === 's' && key.startsWith('.stitches.', end)) {
      const start = end + '.stitches.'.length;
      const stop = key.indexOf('.', start);
      return stop < 0 ? key.slice(start) : key.slice(start, stop);
    } else if (key.startsWith('buildingBlocks.') || (root && key.includes('.buildingBlocks.'))) {
      const address = sourceAddress(key);
      return address.match(/^BB\.[^.\[]+/)?.[0] || address;
    }
    return end < 0 ? key : key.slice(0, end);
  }

  function windowContainsKey(body, member) {
    const address = sourceAddress(rowKey(body));
    const window = BODY_WINDOW.exec(address);
    if (!window) return false;
    const normalize = path => path.replace(/\.(else|seq|cyc|rnd)(?=\.|$)/g,
      (_, part) => ({ else: '.otherwise', seq: '.sequence', cyc: '.cycle', rnd: '.random' })[part]);
    const path = normalize(address.slice(0, window.index));
    const key = normalize(sourceAddress(rowKey(member)));
    if (!key.startsWith(path + '.')) return false;
    const ordinal = Number(/^\d+/.exec(key.slice(path.length + 1))?.[0]);
    return ordinal >= Number(window[1]) && ordinal < Number(window[2]);
  }

  function addFastRow(map, key, row) {
    const existing = map.get(key);
    if (!existing) map.set(key, row);
    else if (Array.isArray(existing)) existing.push(row);
    else map.set(key, [existing, row]);
  }

  function fastRows(map, key) {
    const found = map.get(key);
    return Array.isArray(found) ? found : found ? [found] : EMPTY_ROWS;
  }

  function contextLine(raw) {
    let start = raw.indexOf('完整句子：');
    if (start < 0) start = raw.indexOf('完整句子:');
    if (start < 0) return '';
    start += 5;
    const end = raw.indexOf('\n', start);
    return raw.slice(start, end < 0 ? raw.length : end).trim();
  }

  function hasOwnershipContext(raw) {
    return raw.includes('Source slots:') || raw.includes('Template slot sources:');
  }

  function compactOwnerKey(key) {
    key = key.replace(/\[(\d+)\]/g, '.$1');
    const namespace = /^(?:s[12]\.|Sorcery[12]\.(?:.+?\.)?)?(buildingBlocks|stitches)\./.exec(key);
    if (namespace) {
      key = key.slice(namespace[0].length);
      key = namespace[1] === 'buildingBlocks' ? `BB.${key}`
        : key.replace(/\.stitches\./g, '.').replace(/\.content(?=\.|$)/g, '');
    }
    return key.split('.').map(addressSegment).join('.');
  }

  const compactOwnerStems = new WeakMap();
  const compactMemberKeys = new WeakMap();

  function compactOwnerContains(owner, member) {
    if (!owner || !member || typeof owner !== 'object' || typeof member !== 'object') return false;
    const key = rowKey(owner);
    let range = compactOwnerStems.get(owner);
    if (range?.key !== key) {
      const window = BODY_WINDOW.exec(key);
      const stem = compactOwnerKey(window ? key.slice(0, window.index) : key.replace(TEMPLATE_SUFFIX_RE, ''));
      compactOwnerStems.set(owner, range = { key, prefix: `${stem}.`, window });
    }
    const memberKey = rowKey(member);
    let leaf = compactMemberKeys.get(member);
    if (leaf?.key !== memberKey) compactMemberKeys.set(member, leaf = { key: memberKey, path: compactOwnerKey(memberKey) });
    if (!leaf.path.startsWith(range.prefix)) return false;
    if (!range.window) return true;
    const ordinal = Number(/^\d+(?=\.|$)/.exec(leaf.path.slice(range.prefix.length))?.[0]);
    return ordinal >= Number(range.window[1]) && ordinal < Number(range.window[2]);
  }

  function compactOwnerReference(label) {
    if (!label.includes('::')) return null;
    const [route, key, ...original] = label.split('::');
    const wording = original.join('::');
    return key === undefined ? null : {
      route: canonicalLogicalRoute(route),
      key: key.trim(),
      original: original.length ? sourceKey(wording.includes('&') ? decodeHtmlEntities(wording) : wording) : null,
    };
  }

  function indexCompactGroups(index, claims, roots, fixedCandidates, legacyFightLeaves) {
    const routeOf = row => index.routes[index.rowPos.get(row)] || '';
    const rootsByKey = new Map();
    const rootsByOriginal = new Map();
    const byPath = new Map();
    const addresses = new Map();
    const membersByRoot = new Map();
    const ownersByMember = new Map();
    const connect = (owner, row) => {
      addFastRow(membersByRoot, owner, row);
      addFastRow(ownersByMember, row, owner);
    };
    for (const root of roots) {
      const route = routeOf(root);
      const key = rowKey(root);
      if (claims.size || legacyFightLeaves.length) addFastRow(rootsByKey, compositeKey(route, key), root);
      const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
      if (!/(?:^|[\r\n])[ \t]*(?:Source pointer|Template members)\s*:/i.test(raw)) {
        const address = compactAddress(key, route);
        if (address) {
          const segments = address.path.map(segment => compositeKey(segment));
          const indexedPath = `${compositeKey(route)}\u0000${segments.join('\u0000')}`;
          addresses.set(root, { ...address, indexedPath, segments });
          addFastRow(byPath, indexedPath, root);
        }
      }
    }
    for (const [child, address] of addresses) {
      let end = address.indexedPath.length;
      for (let length = address.path.length - 1; length > 0; length--) {
        end -= address.segments[length].length + 1;
        const candidates = byPath.get(address.indexedPath.slice(0, end));
        if (!candidates) continue;
        const parents = Array.isArray(candidates) ? candidates.filter(parent => addressContains(addresses.get(parent), address))
          : addressContains(addresses.get(candidates), address) ? [candidates] : EMPTY_ROWS;
        if (parents.length === 1) {
          connect(parents[0], child);
          addFastRow(index.compactChildren, parents[0], child);
        }
        if (parents.length) break;
      }
    }
    let indexedOriginals = false;
    const decodedSourceKey = value => sourceKey(value.includes('&') ? decodeHtmlEntities(value) : value);
    const qualifiedReferences = new Map();
    const ownerByLabel = new Map();
    for (const [row, labels] of claims) {
      const route = routeOf(row);
      let owners;
      for (const label of labels) {
        let reference = qualifiedReferences.get(label);
        if (reference === undefined) qualifiedReferences.set(label, reference = compactOwnerReference(label));
        let matches;
        if (reference) {
          let indexed = ownerByLabel.get(route);
          if (!indexed) ownerByLabel.set(route, indexed = new Map());
          matches = indexed.get(label);
          if (!matches) {
            const ownerRoute = reference.route;
            if (!ownerRoute || (route && route !== ownerRoute && !route.endsWith('/' + ownerRoute)
              && !/^\d+$/.test(route))) {
              matches = EMPTY_ROWS;
            } else {
              matches = fastRows(rootsByKey, compositeKey(route, reference.key));
              if (reference.original !== null)
                matches = matches.filter(root => decodedSourceKey(rowOriginal(root)) === reference.original);
            }
            indexed.set(label, matches);
          }
        } else {
          matches = fastRows(rootsByKey, compositeKey(route, label));
          if (!matches.length) {
            const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw ?? row.rowContext);
            const tokens = raw.includes('所属槽位')
              ? Array.from(raw.matchAll(/所属槽位[^\S\r\n]*[:：][^\S\r\n]*(⟦[^⟦⟧\r\n]+⟧)/g), match => match[1]) : EMPTY_ROWS;
            const skeleton = decodedSourceKey(label);
            const skeletonTokens = tokenList(skeleton);
            if (tokens.some(token => skeletonTokens.includes(token))) {
              if (!indexedOriginals) {
                for (const root of roots) addFastRow(rootsByOriginal, compositeKey(routeOf(root), sourceKey(rowOriginal(root))), root);
                indexedOriginals = true;
              }
              matches = fastRows(rootsByOriginal, compositeKey(route, skeleton))
                .filter(root => compactOwnerContains(root, row));
            }
          }
        }
        if (matches?.length !== 1 || matches[0] === row || owners?.has(matches[0])) continue;
        owners ??= new Set();
        owners.add(matches[0]);
        connect(matches[0], row);
      }
      if (owners) index.exactCompactOwners.set(row, owners);
    }
    // Older FightScenes exports name the slot but omit the template owner.
    // Include these leaves in the same sentence scope; the resolver still checks each occurrence.
    for (const row of legacyFightLeaves) {
      const context = currentRowContext(row);
      if (context.sourcePointer || context.templateOwners || context.ownerTokens.length !== 1) continue;
      const route = routeOf(row);
      let stem = rowKey(row);
      while (stem.includes('.')) {
        stem = stem.slice(0, stem.lastIndexOf('.'));
        const matches = fastRows(rootsByKey, compositeKey(route, `${stem}.__template__`));
        if (!matches.length) continue;
        const owner = matches[0];
        if (matches.length === 1 && addresses.has(owner)
          && currentRowContext(owner).slots.some(slot => slot.token === context.ownerTokens[0])) connect(owner, row);
        break;
      }
    }
    for (const row of fixedCandidates) {
      const parts = rowKey(row).split('.');
      if (!/^\d+$/.test(parts.pop())) continue;
      const stem = parts.join('.');
      const roots = fastRows(rootsByKey, compositeKey(routeOf(row), `${stem}.__template__`));
      if (roots.length !== 1 || !addresses.has(roots[0])) continue;
      const root = roots[0];
      const original = text(field(row, ['original', 'source'], ''));
      const fixed = rowOriginal(root).split(TOKEN_RE);
      if (!original.trim() || fixed.flatMap(part => legacyOccurrenceCandidates(part, original)).length !== 1) continue;
      index.exactCompactOwners.set(row, new Set([root]));
      connect(root, row);
    }
    // A nested template can be both a member and an owner. Every row in its
    // connected group points to the same local slice in input order.
    for (const start of ownersByMember.keys()) {
      if (index.compactGroups.has(start)) continue;
      const group = new Set([start]);
      const slice = [];
      for (const row of group) {
        index.compactGroups.set(row, slice);
        for (const owner of fastRows(ownersByMember, row)) group.add(owner);
        for (const member of fastRows(membersByRoot, row)) group.add(member);
      }
    }
    for (const row of index.byPosition) index.compactGroups.get(row)?.push(row);
  }

  function indexRows(rows, file = '') {
    const index = {
      rows, byId: new Map(), byKey: new Map(), byOwner: new Map(), rowPos: new Map(),
      keylessByOccurrence: new Map(),
      rootsByOwner: new Map(), bySource: new Map(), anchors: new Map(), compactRows: new Map(),
      compactRoots: new Map(), compactTokens: new WeakMap(),
      exactCompactOwners: new Map(), compactChildren: new Map(), compactGroups: new WeakMap(),
      byPosition: new Array(rows.length), scopes: new Array(rows.length), routes: [], runs: new WeakMap(),
      tokenGroups: new WeakMap(), rendered: new WeakMap(), versions: new WeakMap(), valid: true, count: 0, version: 0,
      invalidate() { index.valid = false; },
    };
    const previousByRoute = new Map();
    const routeCache = new Map();
    const scopesByRoute = new Map();
    const fileRoute = file ? canonicalLogicalRoute(file) : '';
    const roots = [];
    const compactClaims = new Map();
    const fixedCandidates = [];
    const legacyFightLeaves = [];
    const { byId, byKey, rowPos, byOwner, rootsByOwner, byPosition, scopes, routes } = index;
    for (let position = 0; position < rows.length; position += 1) {
      const row = rows[position] && typeof rows[position] === 'object' ? rows[position] : { original: text(rows[position]) };
      const physical = row.__file || row.relative_path || row.relativePath || row.path || (row.file ? rowFile(row) : '');
      if (file && physical && fileRoute !== canonicalLogicalRoute(physical)) continue;
      const routeValue = row.logicalRoute || physical || file || row.fileId || row.file_id || row.__fileId;
      let route = '';
      if (routeValue) {
        route = routeCache.get(routeValue);
        if (route === undefined) routeCache.set(routeValue, route = canonicalLogicalRoute(routeValue));
        routes[position] = route;
      }
      const key = typeof row.key === 'string' ? row.key.trim() : rowKey(row);
      const id = row.id ?? row.stringId ?? row.string_id ?? row.rowId;
      if (id != null) addFastRow(byId, String(id).trim(), row);
      if (key) {
        addFastRow(byKey, key, row);
      } else {
        const occurrence = rowIndex(row);
        if (occurrence !== null) addFastRow(index.keylessByOccurrence, occurrence, row);
      }
      rowPos.set(row, position);
      byPosition[position] = row;
      const root = key.endsWith('__') && TEMPLATE_SUFFIX_RE.test(key);
      const scope = ownerScope(key, root);
      let scopedKey = scope;
      if (route) {
        let keys = scopesByRoute.get(route);
        if (!keys) scopesByRoute.set(route, keys = new Map());
        scopedKey = keys.get(scope);
        if (scopedKey === undefined) keys.set(scope, scopedKey = compositeKey(route, scope));
      }
      scopes[position] = scopedKey;
      addFastRow(byOwner, scopedKey, row);
      if (root) addFastRow(rootsByOwner, scopedKey, row);
      const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw || row.rowContext);
      let ownerLabels = EMPTY_ROWS;
      const firstOwner = raw.indexOf('所属模板');
      if (firstOwner >= 0) {
        const start = Math.max(raw.lastIndexOf('\n', firstOwner), raw.lastIndexOf('\r', firstOwner)) + 1;
        ownerLabels = Array.from(raw.slice(start).matchAll(/(?:^|[\r\n])[ \t]*所属模板[ \t]*[:：][ \t]*([^\r\n]*)/g),
          match => match[1].trim());
      }
      const fightLeaf = !root && (key.includes('.situationContent.') || key.startsWith('situationContent.'));
      if (ownerLabels.length) {
        compactClaims.set(row, ownerLabels);
      } else if (fightLeaf && !raw) {
        fixedCandidates.push(row);
      } else if (fightLeaf && raw.includes('所属槽位')) {
        legacyFightLeaves.push(row);
      }
      if (!ownerLabels.length && route && raw.includes('所属槽位')) {
        const token = raw.match(/(?:^|[\r\n])[ \t]*所属槽位[ \t]*[:：][ \t]*(⟦[^⟦⟧\r\n]+⟧)/)?.[1];
        if (token) {
          const reference = compositeKey(route, token);
          addFastRow(index.compactRows, reference, row);
          index.compactTokens.set(row, reference);
        }
      }
      if (!root && (row.original || '').includes('⟦')) {
        const sourceLine = contextLine(raw);
        if (sourceLine) {
          const source = route ? compositeKey(route, sourceLine) : sourceLine;
          index.tokenGroups.set(row, source);
          addFastRow(index.bySource, source, row);
        }
      }
      if (root) {
        roots.push(row);
        const previous = previousByRoute.get(route);
        const simple = key.indexOf('.') === key.lastIndexOf('.');
        if (simple && previous?.position === position - 1 && previous.simple) {
          const run = index.runs.get(previous.row) || [previous.row];
          index.runs.set(previous.row, run);
          index.runs.set(row, run);
          run.push(row);
        }
        previousByRoute.set(route, { row, position, simple });
      } else if (!raw) {
        const previous = previousByRoute.get(route);
        if (previous) {
          const run = index.runs.get(previous.row) || [previous.row];
          index.runs.set(previous.row, run);
          index.runs.set(row, run);
          run.push(row);
        }
      }
      index.count += 1;
    }
    for (const root of roots) {
      const route = routes[rowPos.get(root)] || '';
      const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
      if (hasOwnershipContext(raw)) {
        const context = parseRowContext(root);
        for (const slot of [...(context.sourceSlots || []), ...context.templateSlotSources]) {
          if (slot.source_pointer) addFastRow(index.anchors, compositeKey(route, slot.source_pointer), root);
        }
      }
      if (route && index.compactRows.size) for (const token of tokenList(rowOriginal(root))) {
        const reference = compositeKey(route, token);
        if (index.compactRows.has(reference)) addFastRow(index.compactRoots, reference, root);
      }
    }
    indexCompactGroups(index, compactClaims, roots, fixedCandidates, legacyFightLeaves);
    return index;
  }

  function drain(job) {
    let step = job.next();
    while (!step.done) step = job.next();
    return step.value;
  }

  function buildFastIndex(rows) {
    const index = indexRows(Array.isArray(rows) ? rows : normaliseRows(rows));
    fastIndexes.set(index.rows, index);
    return index;
  }

  function activeRow(index, current) {
    if (!current || typeof current !== 'object') return null;
    if (index.rowPos.has(current)) return current;
    const id = rowIdentifier(current);
    const key = rowKey(current);
    const candidates = key ? fastRows(index.byKey, key)
      : id ? fastRows(index.byId, id) : fastRows(index.keylessByOccurrence, rowIndex(current));
    const matches = candidates.filter(row => sameRow(row, current, candidates));
    return matches.length === 1 ? matches[0] : null;
  }

  function addProvedRows(index, route, row, metadata, rows) {
    const exactRows = reference => fastRows(index.byKey, reference?.key).filter(candidate =>
      (index.routes[index.rowPos.get(candidate)] || '') === route && candidate.original === reference.original);
    if (Array.isArray(metadata.templateMembers)) for (const match of exactRows(row)) rows.add(match);
    for (const reference of [...(metadata.templateMembers || []), ...(metadata.templateOwners || [])]) {
      const matches = exactRows(reference);
      const pointed = matches.filter(candidate => {
        const proof = parseRowContext(candidate);
        return reference.source_pointer && (reference.source_pointer === proof.sourcePointer
          || (proof.sourceWindow && reference.source_pointer === `${proof.sourcePointer}/${proof.sourceWindow[0]}`));
      });
      if (pointed.length === 1) rows.add(pointed[0]);
      else for (const match of matches) rows.add(match);
    }
    if (metadata.sourceWindow && isTemplateRow(row)) {
      const slots = [...(metadata.sourceSlots || []), ...metadata.templateSlotSources];
      if (slots.length) for (const candidate of fastRows(index.byOwner, index.scopes[index.rowPos.get(row)])) {
        const pointer = parseRowContext(candidate).sourcePointer;
        if (pointer && slots.some(slot => pointer === slot.source_pointer
          || pointer.startsWith(slot.source_pointer + '/'))) rows.add(candidate);
      }
    }
    for (let pointer = metadata.sourcePointer; pointer; pointer = pointer.slice(0, pointer.lastIndexOf('/'))) {
      for (const owner of fastRows(index.anchors, compositeKey(route, pointer))) rows.add(owner);
    }
  }

  function sentenceScope(index, selected) {
    const compact = index.compactGroups.get(selected);
    const position = index.rowPos.get(selected);
    const scope = index.scopes[position];
    const route = index.routes[position] || '';
    const own = parseRowContext(selected);
    const rows = new Set(compact || [selected]);
    const add = candidates => candidates?.forEach(row => {
      if (!index.compactGroups.has(row)) rows.add(row);
    });
    const exact = own.sourcePointer || Array.isArray(own.templateMembers) || Array.isArray(own.templateOwners);
    if (!compact && !exact) {
      const roots = fastRows(index.rootsByOwner, scope);
      if (roots.length) {
        const local = fastRows(index.byOwner, scope);
        const windows = roots.filter(root => BODY_WINDOW.test(rowKey(root)) || rowKey(root).includes('.situationContent.'));
        if (windows.length !== roots.length) add(local);
        else {
          const relevant = windows.filter(root => keyContainsOccurrence(root, selected));
          if (relevant.length) add(local.filter(row => relevant.some(root => keyContainsOccurrence(root, row))));
        }
      }
      add(fastRows(index.bySource, index.tokenGroups.get(selected)));
      add(index.runs.get(selected));
      const root = index.compactRows.size ? compactOwner(index, selected) : null;
      if (root) rows.add(root);
    }
    for (const row of rows) {
      for (const member of index.compactGroups.get(row) || []) rows.add(member);
      if (!compact && !exact && isTemplateRow(row)) {
        add(index.runs.get(row));
        if (index.compactRows.size) for (const token of tokenList(rowOriginal(row))) {
          const reference = compositeKey(route, token);
          const candidates = fastRows(index.compactRows, reference);
          for (const candidate of candidates) if (compactOwner(index, candidate) === row) rows.add(candidate);
        }
      }
      const metadata = parseRowContext(row);
      if (metadata.sourcePointer || metadata.templateMembers || metadata.templateOwners || metadata.sourceWindow) {
        addProvedRows(index, route, row, metadata, rows);
      }
    }
    return [...rows].sort((a, b) => index.rowPos.get(a) - index.rowPos.get(b));
  }

  function keyContainsOccurrence(root, member) {
    if (root === member) return true;
    const key = rowKey(root);
    if (BODY_WINDOW.test(key)) return windowContainsKey(root, member);
    return rowKey(member).startsWith(key.replace(TEMPLATE_SUFFIX_RE, '') + '.');
  }

  function compactOwner(index, row) {
    const owners = index.exactCompactOwners.get(row);
    if (owners) return owners.size === 1 ? owners.values().next().value : null;
    const reference = index.compactTokens.get(row);
    if (!reference) return null;
    const root = index.compactRoots.get(reference);
    return root && !Array.isArray(root) ? root : null;
  }

  function selectBody(index, active) {
    const candidates = index.bodies.filter(body => body === active
      || bindingsForBody(index, body).some(binding => binding.rows.includes(active) || binding.childBodies.includes(active))
      || (compactTemplateOwner(index, body, active) && !active.__ptContext.ownerTokens.length)
      || index.membersByBody.get(body)?.includes(active));
    if (!candidates.length) return null;
    const body = candidates.find(candidate => !index.bodies.some(parent => parent !== candidate
      && bindingsForBody(index, parent).some(binding => binding.childBodies.includes(candidate)))) || candidates[0];
    const seen = new Set();
    let root = body;
    while (!seen.has(root)) {
      seen.add(root);
      const parents = index.bodies.filter(parent => parent !== root
        && bindingsForBody(index, parent).some(binding => binding.childBodies.includes(root)));
      if (parents.length !== 1) break;
      root = parents[0];
    }
    return root;
  }

  function sentenceForRow(index, row) {
    const cached = index.rendered.get(row);
    if (cached && cached.version === (index.versions.get(cached.owner) || 0)) return cached.sentence;
    const members = sentenceScope(index, row);
    const originals = new Map();
    const compactOwners = new Map();
    const compactChildren = new Map();
    const views = new Map();
    const local = members.map(member => {
      const view = { ...member, __ptContext: parseRowContext(member),
        __rowIndex: rowIndex(member) ?? index.rowPos.get(member) };
      originals.set(view, member);
      views.set(member, view);
      return view;
    });
    for (const view of local) {
      const member = originals.get(view);
      const exact = index.exactCompactOwners.get(member);
      const root = exact ? null : compactOwner(index, member);
      if (exact || root) compactOwners.set(view, new Set([...(exact || [root])].map(owner => views.get(owner)).filter(Boolean)));
      const children = fastRows(index.compactChildren, member);
      if (children.length) compactChildren.set(view, children.map(child => views.get(child)).filter(Boolean));
    }
    const active = local[members.indexOf(row)];
    const resolver = local.some(isTemplateRow) ? buildResolverIndex(local, compactOwners, compactChildren) : null;
    let body = null;
    if (resolver) body = resolver.bodies.length === 1 && resolver.bodies[0] === active ? active : selectBody(resolver, active);
    let sentence;
    if (body) {
      sentence = reconstructBodyGroup(body, resolver);
      if ((!sentence || !sentence.rows.includes(active)) && body !== active) {
        body = resolver.bodySet.has(active) ? active : null;
        sentence = body ? reconstructBodyGroup(body, resolver) : null;
      }
    }
    if (!sentence && local.length > 1 && tokenList(rowOriginal(active)).length && !isTemplateRow(active)) {
      const tokens = local.filter(member => !isTemplateRow(member) && tokenList(rowOriginal(member)).length);
      sentence = reconstructGroup(tokens);
    }
    if (!sentence) sentence = body ? unclaimedFallback(body, resolver, index.authorDiagnostics || [])
      : reconstructFallbackRow(active);
    const owner = originals.get(sentence?.row) || row;
    const entry = { sentence, owner, version: index.versions.get(owner) || 0 };
    if (sentence) {
      for (const view of sentence.rows) {
        entry.version = Math.max(entry.version, index.versions.get(originals.get(view)) || 0);
      }
      if (entry.version) index.versions.set(owner, entry.version);
      sentence.version = entry.version;
      for (const view of sentence.rows) index.rendered.set(originals.get(view), entry);
    }
    index.rendered.set(row, entry);
    return sentence;
  }

  function rebuildCurrent(fileOrRows, current, options = {}) {
    const rows = Array.isArray(fileOrRows) ? fileOrRows : normaliseRows(fileOrRows);
    const index = [options.fastIndex, options.lookup, fastIndexes.get(rows)]
      .find(candidate => candidate?.valid && candidate.rows === rows) || buildFastIndex(rows);
    const active = activeRow(index, current);
    return active ? sentenceForRow(index, active) : null;
  }

  function patchRowTranslation(index, row, newTranslation) {
    const active = index?.valid && activeRow(index, row);
    if (!active) return false;
    if (field(active, ['translation', 'translated'], '') === newTranslation) return true;
    active.translation = newTranslation;
    const owner = index.rendered.get(active)?.owner || active;
    index.version += 1;
    index.versions.set(active, index.version);
    if (owner !== active) index.versions.set(owner, index.version);
    return true;
  }

  function* createRebuildJob(fileOrRows, file) {
    const rows = Array.isArray(fileOrRows) ? fileOrRows : normaliseRows(fileOrRows);
    const index = indexRows(rows, file);
    index.authorDiagnostics = [];
    const seen = new Set();
    const result = [];
    for (const row of index.byPosition) {
      if (!row) continue;
      const sentence = sentenceForRow(index, row);
      if (sentence && !seen.has(sentence)) {
        seen.add(sentence);
        result.push(sentence);
      }
      yield;
    }
    result.sort((left, right) => sentenceStart(left) - sentenceStart(right));
    Object.defineProperties(result, {
      authorDiagnostics: { value: index.authorDiagnostics },
      file: { value: file, configurable: true },
      rowCount: { value: index.count, configurable: true },
      currentLookup: { value: index },
    });
    return result;
  }

  function rebuildFile(fileOrRows, file) {
    return drain(createRebuildJob(fileOrRows, selectedFile(file ?? (Array.isArray(fileOrRows) ? '' : fileOrRows))));
  }

  function rebuildFileAsync(fileOrRows, options = {}) {
    const file = selectedFile(options.file ?? (Array.isArray(fileOrRows) ? '' : fileOrRows));
    const job = createRebuildJob(fileOrRows, file);
    const schedule = options.schedule || (callback => setTimeout(callback, 0));
    const now = options.now || (() => globalThis.performance?.now() ?? Date.now());
    const batchSize = Math.max(1, Number(options.batchSize) || 4096);
    const budget = Math.max(1, Math.min(12, Number(options.timeBudgetMs) || 10));
    return new Promise((resolve, reject) => {
      const run = () => {
        try {
          if (options.isCancelled?.()) return resolve(null);
          const deadline = now() + budget;
          for (let step = 0; step < batchSize; step += 1) {
            const next = job.next();
            if (next.done) return resolve(next.value);
            if (now() >= deadline) break;
          }
          schedule(run);
        } catch (error) { reject(error); }
      };
      schedule(run);
    });
  }

  function rowIdentifier(row) {
    if (!row || typeof row !== 'object') return '';
    const value = text(field(row, ['id', 'stringId', 'string_id', 'rowId'], '')).trim();
    return /^\d+$/.test(value) ? value : '';
  }

  function rowIndex(row) {
    const value = row && field(row, [
      'rowIndex', '__rowIndex', 'occurrence', 'occurrenceIndex',
      'occurrence_index', 'rootRowIndex', 'root_row_index',
    ], null);
    return value === undefined || value === null || !Number.isFinite(Number(value)) ? null : Number(value);
  }

  function rowKey(row) {
    return row && typeof row === 'object' ? text(row.key).trim() : '';
  }

  function rowDisambiguator(row) {
    const id = rowIdentifier(row);
    if (id) return `id:${id}`;
    const occurrence = rowIndex(row);
    return occurrence === null ? '' : `occurrence:${occurrence}`;
  }

  function keyMultiplicity(rows, row, multiplicities = null) {
    if (!Array.isArray(rows)) return 0;
    const key = rowKey(row);
    if (!key) return 0;
    const route = rowFileIdentity(row);
    if (multiplicities) {
      const counts = multiplicities.get(key);
      return !counts ? 0 : (!route ? counts.total : (counts.routes.get(route) || 0) + (counts.routes.get('') || 0));
    }
    return rows.filter(candidate => {
      if (!candidate || rowKey(candidate) !== key) return false;
      const candidateRoute = rowFileIdentity(candidate);
      return !route || !candidateRoute || candidateRoute === route;
    }).length;
  }

  function rowFileIdentity(row) {
    return canonicalLogicalRoute(identityOf(row).route);
  }

  function sentenceRows(sentence) {
    if (!sentence || typeof sentence !== 'object') return [];
    return Array.isArray(sentence.rows) ? sentence.rows : (sentence.row ? [sentence.row] : []);
  }

  function sameRow(left, right, universe = null, multiplicities = null) {
    if (left === right) return Boolean(left);
    return compareRows(left, right, { universe,
      count: row => keyMultiplicity(universe, row, multiplicities),
      exactSource: (a, b) => [a, b].some(row => {
        const context = parseRowContext(row);
        return Array.isArray(context.templateMembers) || Array.isArray(context.templateOwners);
      }),
    });
  }

  function rowMatchesQuery(row, query, universe = null) {
    if (!row || query === undefined || query === null) return false;
    if (typeof query === 'object') {
      return sameRow(row, query, universe);
    }
    const wanted = text(query).trim();
    if (!wanted) return false;
    return rowKey(row) === wanted || (/^\d+$/.test(wanted) && rowIdentifier(row) === wanted);
  }

  function sentenceMatchesQuery(sentence, query) {
    if (!sentence || query === undefined || query === null) return false;
    if (sentence === query) return true;
    const rows = sentenceRows(sentence);
    return rows.some(row => rowMatchesQuery(row, query, rows));
  }

  function sentenceStart(sentence) {
    const indexes = sentenceRows(sentence).map(rowIndex).filter(value => value !== null);
    if (indexes.length) return Math.min(...indexes);
    const own = Array.isArray(sentence && sentence.rowIndexes) ? sentence.rowIndexes.map(Number).filter(Number.isFinite) : [];
    return own.length ? Math.min(...own) : Number.MAX_SAFE_INTEGER;
  }

  const sentenceLookupStates = new WeakMap();

  /**
   * Index one published sentence snapshot. The caller owns its lifecycle:
   * invalidate/recreate after changing sentence membership or row identity,
   * including replacing a canonical row within the same arrays. Translation
   * edits do not change membership; refreshed sentence objects need a new index.
   * No array is cached implicitly, so ordinary callers retain live-array reads.
   */
  function createSentenceLookup(sentences) {
    const values = Array.isArray(sentences) ? sentences.filter(Boolean) : [];
    const byKey = new Map();
    const byId = new Map();
    const byOccurrence = new Map();
    const bySentence = new Map();
    const duplicateSentences = new Map();
    const add = (index, key, entry) => {
      if (key === '' || key === null) return;
      const entries = index.get(key);
      if (entries) entries.push(entry);
      else index.set(key, [entry]);
    };
    const metadata = values.map((sentence, ordinal) => {
      const meta = { sentence, ordinal, start: sentenceStart(sentence), rows: sentenceRows(sentence), multiplicities: null };
      if (!bySentence.has(sentence)) bySentence.set(sentence, meta);
      else {
        const copies = duplicateSentences.get(sentence) || [bySentence.get(sentence)];
        copies.push(meta);
        duplicateSentences.set(sentence, copies);
      }
      for (const row of meta.rows) {
        const key = rowKey(row);
        const entry = { meta, row };
        add(byKey, key, entry);
        add(byId, rowIdentifier(row), entry);
        if (!key) add(byOccurrence, rowIndex(row), entry);
      }
      return meta;
    });
    const state = { valid: true, sentences, values, metadata, bySentence };
    const multiplicitiesFor = meta => {
      if (meta.multiplicities) return meta.multiplicities;
      const counts = new Map();
      for (const row of meta.rows) {
        const key = rowKey(row);
        if (!key) continue;
        let count = counts.get(key);
        if (!count) { count = { total: 0, routes: new Map() }; counts.set(key, count); }
        const route = rowFileIdentity(row);
        count.total += 1;
        count.routes.set(route, (count.routes.get(route) || 0) + 1);
      }
      meta.multiplicities = counts;
      return counts;
    };
    const lookup = {
      sentences,
      get valid() { return state.valid; },
      invalidate() { state.valid = false; },
      indexOf(sentence) {
        if (!state.valid) return (Array.isArray(sentences) ? sentences.filter(Boolean) : []).indexOf(sentence);
        return bySentence.get(sentence)?.ordinal ?? -1;
      },
      find(current) {
        if (!state.valid) return findSentenceCandidates(sentences, current);
        if (current === undefined || current === null) {
          return metadata.slice().sort((left, right) => left.start - right.start || left.ordinal - right.ordinal)
            .map(meta => meta.sentence);
        }
        let entries = [];
        if (typeof current === 'object') {
          const key = rowKey(current);
          const id = rowIdentifier(current);
          entries = key ? (byKey.get(key) || []) : (id ? (byId.get(id) || []) : (byOccurrence.get(rowIndex(current)) || []));
        } else {
          const wanted = text(current).trim();
          if (wanted) entries = [...(byKey.get(wanted) || []), ...(/^\d+$/.test(wanted) ? (byId.get(wanted) || []) : [])];
        }
        const related = new Set();
        const own = bySentence.get(current);
        if (own) {
          // The same sentence object may occur more than once in the input.
          for (const meta of duplicateSentences.get(current) || [own]) related.add(meta);
        }
        for (const { meta, row } of entries) {
          if (related.has(meta)) continue;
          const match = typeof current === 'object'
            ? sameRow(row, current, meta.rows, multiplicitiesFor(meta))
            : rowMatchesQuery(row, current, meta.rows);
          if (match) related.add(meta);
        }
        return [...related].sort((left, right) => left.start - right.start || left.ordinal - right.ordinal)
          .map(meta => meta.sentence);
      },
    };
    sentenceLookupStates.set(lookup, state);
    return lookup;
  }

  /** Return complete-sentence candidates in story/row proximity order. */
  function findSentenceCandidates(sentences, current, options = {}) {
    const lookup = options?.lookup;
    const indexed = lookup && sentenceLookupStates.get(lookup);
    if (indexed?.valid && indexed.sentences === sentences) return lookup.find(current);
    const values = Array.isArray(sentences) ? sentences.filter(Boolean) : [];
    const queryIndex = typeof current === 'object' ? rowIndex(current) : null;
    // Matching and sentenceStart both walk every row in a sentence.  The old
    // comparator recomputed them for every sort comparison (O(n log n) full
    // sentence scans), which became noticeable on large files.  Materialise
    // the two stable facts once per candidate; this keeps ordering identical
    // while making the sort O(n log n) over constant-time metadata.
    const metadata = values.map(sentence => ({
      sentence,
      match: sentenceMatchesQuery(sentence, current),
      start: sentenceStart(sentence),
    }));
    const related = metadata.filter(item => item.match);
    const pool = current === undefined || current === null ? metadata : related;
    return pool.slice().sort((left, right) => {
      const leftMatch = left.match ? 0 : 1;
      const rightMatch = right.match ? 0 : 1;
      if (leftMatch !== rightMatch) return leftMatch - rightMatch;
      if (related.length && left.start !== right.start) return left.start - right.start;
      if (queryIndex !== null) {
        const distance = Math.abs(left.start - queryIndex) - Math.abs(right.start - queryIndex);
        if (distance) return distance;
      }
      return left.start - right.start;
    }).map(item => item.sentence);
  }

  /** Return a candidate plus the preceding/following sentences. */
  function getSentenceContext(sentences, candidate, radius = 2, options = {}) {
    const indexed = options?.lookup && sentenceLookupStates.get(options.lookup);
    const useIndex = indexed?.valid && indexed.sentences === sentences;
    const values = useIndex ? indexed.values : (Array.isArray(sentences) ? sentences.filter(Boolean) : []);
    let index = useIndex ? (indexed.bySentence.get(candidate)?.ordinal ?? -1) : values.indexOf(candidate);
    if (index < 0) {
      index = values.findIndex(sentence => sentenceMatchesQuery(sentence, candidate));
    }
    if (index < 0) return { index: -1, total: values.length, before: [], current: null, after: [] };
    const count = Math.max(0, Number(radius) || 0);
    return {
      index,
      total: values.length,
      before: values.slice(Math.max(0, index - count), index),
      current: values[index],
      after: values.slice(index + 1, index + 1 + count),
    };
  }

  function slotHint(slot) {
    return sourceKey(slot?.token).replace(/^⟦|⟧$/g, '').split(':', 1)[0].toLowerCase().replace(/[^a-z0-9]+/g, '');
  }

  function keyHasHint(row, slot) {
    const hint = slotHint(slot);
    if (!hint) return false;
    const parts = rowKey(row).toLowerCase().split(/[^a-z0-9]+/).filter(Boolean);
    return parts.includes(hint);
  }

  /**
   * Infer ownership only inside the sentence's already-established member set.
   * Text describes the template topology here; it is never used to pull a
   * different ParaTranz row from allRows. Once ownership is known, key is the
   * stable join identity used to obtain API-enriched copies of those members.
   */
  function ownedRowsBySlot(sentence) {
    const context = sentence && sentence.context ? sentence.context : currentRowContext(sentence && sentence.row);
    const slots = Array.isArray(context.slots) ? context.slots : [];
    const criteria = slots.map(slot => ({
      token: sourceKey(slot.token), expression: sourceKey(slot.expression),
      variants: new Set(sourceVariants(slot.expression).map(sourceKey)),
    }));
    const members = sentenceRows(sentence);
    const owned = slots.map(() => []);
    const ambiguous = new Map();
    members.forEach(row => {
      if (row === sentence?.row && (context.isBodyTemplate || isTemplateRow(row))) return;
      const original = sourceKey(rowOriginal(row));
      let rowSlots;
      const eligible = [];
      criteria.forEach(({ token, expression, variants }, index) => {
        if (original === token || (row !== sentence?.row && variants.has(original))) {
          eligible.push(index);
        } else if (row !== sentence?.row) {
          rowSlots ??= (row.__ptContext || currentRowContext(row)).slots;
          if (rowSlots.some(item => item.token === slots[index].token || sourceKey(item.expression) === expression)) eligible.push(index);
        }
      });
      if (!eligible.length) return;
      if (eligible.length === 1) {
        owned[eligible[0]].push(row);
        return;
      }
      const hinted = eligible.filter(index => keyHasHint(row, slots[index]));
      if (hinted.length === 1) {
        owned[hinted[0]].push(row);
        return;
      }
      const signature = `${original}\u0000${eligible.join(',')}`;
      if (!ambiguous.has(signature)) ambiguous.set(signature, { eligible, rows: [] });
      ambiguous.get(signature).rows.push(row);
    });
    // Equal wording and row order are not an occurrence identity. Keep the
    // group visible as ambiguous to callers, but do not attach it to slots.
    return { slots, owned, criteria, ambiguous: [...ambiguous.values()] };
  }

  /**
   * Index external enrichment once for this mapping call. Keys only narrow the
   * candidate set: sameRow still checks routes, occurrence/id, source contracts
   * and duplicate-key ambiguity. Nothing survives a mutable allRows update.
   */
  function createSlotRowEnricher(allRows) {
    const external = Array.isArray(allRows) ? allRows : [];
    const byKey = new Map();
    const byId = new Map();
    const byOccurrence = new Map();
    const multiplicities = new Map();
    const add = (index, key, row) => {
      if (key === '' || key === null) return;
      const rows = index.get(key);
      if (rows) rows.push(row);
      else index.set(key, [row]);
    };
    for (const row of external) {
      const key = rowKey(row);
      if (key) add(byKey, key, row);
      else {
        const id = rowIdentifier(row);
        if (id) add(byId, id, row);
        else add(byOccurrence, rowIndex(row), row);
      }
    }
    return member => {
      const key = rowKey(member);
      const id = key ? '' : rowIdentifier(member);
      const candidates = key ? (byKey.get(key) || [])
        : id ? (byId.get(id) || []) : (byOccurrence.get(rowIndex(member)) || []);
      if (key && !multiplicities.has(key)) {
        const counts = { total: candidates.length, routes: new Map() };
        for (const row of candidates) {
          const route = rowFileIdentity(row);
          counts.routes.set(route, (counts.routes.get(route) || 0) + 1);
        }
        multiplicities.set(key, counts);
      }
      const enriched = candidates.filter(row => sameRow(row, member, external, multiplicities));
      return enriched.length ? enriched : [member];
    };
  }

  function slotRows(sentence, slot, allRows, ownership = ownedRowsBySlot(sentence), enrich = createSlotRowEnricher(allRows)) {
    const slotIndex = ownership.slots.indexOf(slot);
    const ownedMembers = slotIndex >= 0 ? ownership.owned[slotIndex] : [];
    const rows = [];
    const seen = new Set();
    ownedMembers.forEach(member => {
      const values = enrich(member);
      values.forEach(row => {
        const identity = rowIdentityKey(row);
        if (seen.has(identity)) return;
        seen.add(identity);
        rows.push(row);
      });
    });
    const sentenceIndex = sentenceStart(sentence);
    const { variants, token } = ownership.criteria[slotIndex];
    return rows.sort((left, right) => {
      const leftOriginal = sourceKey(rowOriginal(left));
      const rightOriginal = sourceKey(rowOriginal(right));
      const leftRank = leftOriginal === token ? 0 : variants.has(leftOriginal) ? 1 : 2;
      const rightRank = rightOriginal === token ? 0 : variants.has(rightOriginal) ? 1 : 2;
      if (leftRank !== rightRank) return leftRank - rightRank;
      const leftIndex = rowIndex(left) ?? Number.MAX_SAFE_INTEGER;
      const rightIndex = rowIndex(right) ?? Number.MAX_SAFE_INTEGER;
      const leftDistance = sentenceIndex === Number.MAX_SAFE_INTEGER || leftIndex === Number.MAX_SAFE_INTEGER
        ? Number.MAX_SAFE_INTEGER : Math.abs(leftIndex - sentenceIndex);
      const rightDistance = sentenceIndex === Number.MAX_SAFE_INTEGER || rightIndex === Number.MAX_SAFE_INTEGER
        ? Number.MAX_SAFE_INTEGER : Math.abs(rightIndex - sentenceIndex);
      if (leftDistance !== rightDistance) return leftDistance - rightDistance;
      return leftIndex - rightIndex;
    });
  }

  function uniqueSlotRows(rows) {
    const seen = new Set();
    return rows.filter(row => {
      const identity = rowIdentityKey(row);
      if (seen.has(identity)) return false;
      seen.add(identity);
      return true;
    });
  }

  /** Map every body slot to the concrete ParaTranz rows that can fill it. */
  function mapSentenceSlots(sentence, allRows = []) {
    const context = sentence && sentence.context ? sentence.context : currentRowContext(sentence && sentence.row);
    const slots = Array.isArray(context.slots) ? context.slots : [];
    // Ownership inference walks all sentence members and performs ambiguity
    // resolution. Compute it once for the sentence instead of once per slot.
    let ownership;
    const explicitBindings = Array.isArray(sentence?.slotBindings) ? sentence.slotBindings : [];
    const bindingsByIndex = new Map();
    for (const binding of explicitBindings) {
      const key = compositeKey(binding.sourceIndex, binding.token);
      if (!bindingsByIndex.has(key)) bindingsByIndex.set(key, binding);
    }
    let enricher = null;
    const enrich = member => {
      if (!enricher) enricher = createSlotRowEnricher(allRows);
      return enricher(member);
    };
    const mapped = slots.map((slot, sourceIndex) => {
      const binding = bindingsByIndex.get(compositeKey(sourceIndex, slot.token));
      const candidates = binding ? uniqueSlotRows(binding.rows.flatMap(enrich))
        : slotRows(sentence, slot, allRows, ownership ??= ownedRowsBySlot(sentence), enrich);
      return {
        token: slot.token,
        expression: slot.expression,
        sourceExpression: binding?.sourceExpression || slot.expression,
        targetExpression: binding?.targetExpression || '',
        sourceIndex,
        row: candidates[0] || null,
        candidates,
      };
    });
    const byToken = Object.create(null);
    const leaves = [];
    mapped.forEach(item => {
      byToken[item.token] = item;
      item.candidates.forEach(row => leaves.push({ token: item.token, expression: item.expression, row }));
    });
    return { slots: mapped, byToken, leaves };
  }

  function flowEntryValue(entry) {
    if (!entry || typeof entry !== 'object') return '';
    const leaf = entry.english || entry.chinese || entry.node || entry;
    return text(leaf.value ?? entry.value ?? entry.raw ?? '').trim();
  }

  function flowEntryType(entry) {
    if (!entry || typeof entry !== 'object') return '';
    return text((entry.english || entry.chinese || entry.node || entry).type || entry.type).trim().toLowerCase();
  }

  function flowEntryToken(entry) {
    const leaf = entry && typeof entry === 'object' ? (entry.english || entry.chinese || entry.node || entry) : null;
    const templateToken = text(leaf?.templateToken ?? entry?.templateToken).trim();
    if (templateToken) return templateToken.startsWith('⟦') ? templateToken : `⟦${templateToken}⟧`;
    const type = flowEntryType(entry);
    const value = flowEntryValue(entry);
    if (type !== 'token' && !TOKEN_EXACT_RE.test(value)) return '';
    return value.startsWith('⟦') ? value : `⟦${value}⟧`;
  }

  /**
   * Resolve a flow node back to the actual ParaTranz rows behind a sentence.
   * Token nodes prefer their slot rows; fixed nodes fall back to the sentence
   * template row instead of becoming unclickable fragments.
   */
  function rowsForFlowEntry(sentence, entry, allRows = []) {
    if (!sentence || !entry) return [];
    const unique = [];
    const seen = new Set();
    const add = row => {
      if (!row) return;
      const identity = rowIdentityKey(row);
      if (seen.has(identity)) return;
      seen.add(identity);
      unique.push(row);
    };
    const token = flowEntryToken(entry);
    if (token) {
      const mapped = mapSentenceSlots(sentence, allRows).byToken[token];
      const sourceValue = sourceKey(entry.english?.value ?? '');
      const translatedValue = sourceKey(entry.chinese?.value ?? '');
      const candidates = mapped?.candidates || [];
      candidates.filter(row => (
        (sourceValue && sourceKey(rowOriginal(row)) === sourceValue)
        || (translatedValue && sourceKey(rowTranslation(row)) === translatedValue)
      )).forEach(add);
      candidates.forEach(add);
      if (mapped?.row) add(mapped.row);
    } else {
      // A fixed flow fragment belongs to the complete sentence currently
      // shown. Never search another row by equal original/source text.
      add(sentence.row);
    }
    if (!unique.length) add(sentence.row || sentenceRows(sentence)[0]);
    return unique;
  }

  function rowCandidatesForSentence(sentence, allRows = []) {
    const rows = sentenceRows(sentence);
    if (rows.length) return rows;
    return Array.isArray(allRows) ? allRows.filter(row => sentenceMatchesQuery(sentence, row)) : [];
  }

  const flowSlotCache = new WeakMap();
  const noFlowRows = [];

  function flowSlotState(sentence, allRows) {
    let byRows = flowSlotCache.get(sentence);
    if (!byRows) flowSlotCache.set(sentence, byRows = new WeakMap());
    const members = sentenceRows(sentence);
    let state = byRows.get(allRows);
    if (state && state.version === sentence.version && state.memberRows === members && state.memberCount === members.length
      && state.rowCount === allRows.length) return state;
    const multiplicities = new Map();
    for (const member of members) {
      const key = rowKey(member);
      if (!key) continue;
      const route = rowFileIdentity(member);
      let counts = multiplicities.get(key);
      if (!counts) multiplicities.set(key, counts = { total: 0, routes: new Map() });
      counts.total++;
      counts.routes.set(route, (counts.routes.get(route) || 0) + 1);
    }
    state = { version: sentence.version, memberRows: members, memberCount: members.length, rowCount: allRows.length,
      members: new Set(members), multiplicities, slotMap: null };
    byRows.set(allRows, state);
    return state;
  }

  function flowSide(entry, language) {
    if (!entry) return null;
    const preferred = language === 'chinese' || language === 'zh' ? entry.chinese : entry.english;
    return preferred || entry.english || entry.chinese || null;
  }

  /**
   * Map the current ParaTranz row to stable flow paths. Row identity is
   * resolved before source text is inspected, so equal English fragments in
   * another row can never become active by accident.
   */
  function flowTargetForRow(sentence, current, model, allRows = noFlowRows, language = 'english') {
    if (!sentence || !current || !model) return null;
    const members = sentenceRows(sentence);
    const flowRows = Array.isArray(allRows) ? allRows : noFlowRows;
    const state = flowSlotState(sentence, flowRows);
    const matches = (left, right) => sameRow(left, right, members, state.multiplicities);
    const row = state.members.has(current) ? current : members.find(member => matches(member, current));
    if (!row) return null;
    const selectedLanguage = language === 'chinese' || language === 'zh' ? 'chinese' : 'english';
    const languages = model.mode === 'bilingual'
      ? ['english', 'chinese']
      : [model.mode === 'chinese' ? 'chinese' : (model.mode === 'english' ? 'english' : selectedLanguage)];
    const leavesFor = targetLanguage => Array.isArray(model.languageLeaves?.[targetLanguage])
      ? model.languageLeaves[targetLanguage] : [];
    const allVisiblePaths = () => languages.flatMap(targetLanguage => [
      `${targetLanguage}:root`,
      ...leavesFor(targetLanguage).map(leaf => `${targetLanguage}:${leaf.path}`),
    ]);
    const ownerVisiblePaths = owner => languages.flatMap(targetLanguage => leavesFor(targetLanguage)
      .filter(leaf => Array.isArray(leaf?.node?.templateOwners)
        && leaf.node.templateOwners.some(item => matches(item?.row || item, owner)))
      .map(leaf => `${targetLanguage}:${leaf.path}`));
    const languagePaths = (predicate) => languages.flatMap(targetLanguage => leavesFor(targetLanguage)
      .filter(side => predicate(side, targetLanguage))
      .map(side => `${targetLanguage}:${side.path}`));
    // The row delivered by the live editor may be a fresh API/DOM object,
    // while `sentence` and `model` still contain the previous cached copy.
    // Keep identity resolution on the canonical member row but read the
    // selected translation from the exact overlay object itself.
    const currentTranslation = rowTranslation(current);
    // `current` is frequently a fresh DOM/API overlay.  Its original/source
    // field can be stale (or absent) while the canonical member row has the
    // identity-bearing original that established the flow node.  Use the
    // canonical row for source matching; only the translation is intentionally
    // read from the live overlay so the highlight reflects an in-editor edit.
    const currentOriginal = sourceKey(rowOriginal(row || current));
    const leafOwnedByRow = (leaf, candidate) => Array.isArray(leaf?.node?.templateRows)
      && leaf.node.templateRows.some(item => matches(item, candidate));
    const ownedLeaves = (targetLanguage, tokenName, value) => leavesFor(targetLanguage).filter(item => (
      item.type === 'text'
      && (!tokenName || sourceKey(item.templateToken).replace(/^⟦|⟧$/g, '') === tokenName)
      && (value === undefined || sourceKey(item.value) === value)
    ));
    if (matches(sentence.row || members[0], row)) {
      // Selecting the owning complete sentence represents the whole visible
      // graph: fixed text, every slot/leaf occurrence, and both language
      // labels. Structural choice nodes are not rendered as selectable DOM
      // nodes, so only roots plus concrete leaves are returned.
      return { kind: 'template', paths: allVisiblePaths(), row };
    }

    // A nested body row is rendered inside its parent's expanded slot. The
    // flow model carries an identity-only owner marker on exactly that
    // expanded subtree; use it to glow the child members without lighting the
    // parent's prefix/suffix or an equal-text sibling elsewhere.
    const childBody = isTemplateRow(row) && members.find(candidate => matches(candidate, row)
      && candidate !== sentence.row
      && isTemplateRow(candidate));
    if (childBody) {
      const paths = ownerVisiblePaths(childBody);
      // If structural matching is ambiguous or unavailable, fail closed: a
      // child row must never fall back to the parent root and light unrelated
      // content. The UI simply shows no child glow until an identity-safe
      // mapping is available.
      return { kind: 'template', paths, row };
    }

    const slotMap = state.slotMap ??= mapSentenceSlots(sentence, flowRows);
    const ownedSlots = slotMap.slots.filter(slot => slot.candidates.some(candidate => matches(candidate, row)));
    const original = currentOriginal;
    const tokenSlot = ownedSlots.find(slot => sourceKey(slot.token) === original);
    if (tokenSlot) {
      const tokenName = sourceKey(tokenSlot.token).replace(/^⟦|⟧$/g, '');
      const paths = languagePaths(side => sourceKey(side.templateToken).replace(/^⟦|⟧$/g, '') === tokenName);
      return { kind: 'slot', token: tokenSlot.token, paths, row };
    }

    const ownedCandidates = uniqueSlotRows(ownedSlots.flatMap(slot => slot.candidates))
      .filter(candidate => sourceKey(rowOriginal(candidate)) === currentOriginal);
    const occurrence = Math.max(0, ownedCandidates.findIndex(candidate => matches(candidate, row)));
    const ownedSlot = ownedSlots[Math.min(occurrence, Math.max(0, ownedSlots.length - 1))] || ownedSlots[0];
    const tokenName = sourceKey(ownedSlot?.token).replace(/^⟦|⟧$/g, '');
    const englishOwned = ownedLeaves('english', tokenName, currentOriginal);
    const sourceLeaf = englishOwned[occurrence] || englishOwned[0];
    const paths = languages.flatMap(targetLanguage => {
      const expectedValue = targetLanguage === 'chinese'
        ? (currentTranslation === '' ? currentOriginal : currentTranslation)
        : currentOriginal;
      // Prefer the identity annotation produced while applying the exact
      // overlay.  This handles punctuation and duplicate English leaves
      // without searching the complete model by source text.
      const selectedOwned = ownedLeaves(targetLanguage, tokenName)
        .filter(item => leafOwnedByRow(item, current) || leafOwnedByRow(item, row));
      const expectedLeaves = selectedOwned.length ? EMPTY_ROWS : ownedLeaves(targetLanguage, tokenName, expectedValue);
      const sourceLeaves = expectedLeaves.length || selectedOwned.length || expectedValue === currentOriginal
        ? EMPTY_ROWS : ownedLeaves(targetLanguage, tokenName, currentOriginal);
      const selectedMatch = selectedOwned[0]
        || expectedLeaves[occurrence] || expectedLeaves[0]
        // The live editor may contain a newer translation than the cached
        // Chinese template.  Keep the exact slot/occurrence visible by its
        // source value instead of dropping the Chinese highlight merely
        // because the refreshed value is not present in the stale model.
        || sourceLeaves[occurrence] || sourceLeaves[0]
        || (targetLanguage === 'english' ? sourceLeaf : null);
      const leafPath = selectedMatch?.path;
      return leafPath ? [`${targetLanguage}:${leafPath}`] : [];
    });
    if (paths.length) {
      return { kind: ownedSlots.length ? 'leaf' : 'fixed', token: ownedSlot?.token || '', paths, row };
    }

    // A fixed row without its own leaf belongs to the template/root. This is
    // deliberately not fuzzy-matched against another equal source fragment.
    return { kind: 'fixed', paths: languages.map(targetLanguage => `${targetLanguage}:root`), row };
  }

  /** Text for the two complete-sentence fields above the flow preview. */
  function completeSentenceView(sentence) {
    const template = sentence && sentence.kind === 'template';
    if (template && !sentence.__body && sentence.slotBindings?.some(binding => opaqueCall.test(binding.sourceExpression || ''))) {
      const source = renderOpaqueTemplate(sentence, false);
      const target = renderOpaqueTemplate(sentence, true);
      if (source && target) return { english: serializeBraceExpr(source), chinese: serializeBraceExpr(target) };
    }
    const english = text(field(sentence, template ? ['englishComplete'] : ['englishComplete', 'source', 'fullSentence', 'full'], ''));
    return {
      english: sentence?.__body && sentence.fallbackStatus === 'source-template'
        ? withoutEmptyBranchMarkers(english) : english,
      // Keep the token-bearing template for flow topology. The readable
      // Chinese sentence is the later template-plus-leaves merge result.
      chinese: text(field(sentence, template ? ['chineseComplete'] : ['chineseComplete', 'translation', 'translated'], '')),
    };
  }

  return {
    currentRowContext,
    parseRowContext,
    TOKEN_PATTERN, TOKEN_RE, TOKEN_ONE_RE, SLOT_PREFIX_RE, SLOT_LINE_RE,
    choiceBounds, alternativeRanges, splitAlternatives,
    hasCjkOutsideTokens,
    safeSourceExpression,
    effectiveStage, normalizeTargetText, rowUsesTranslation, approvedEmpty,
    templateAddress, addressContains, compactOwnerContains, compactOwnerReference,
    TEMPLATE_SUFFIX_RE, isTemplateRow,
    buildFastIndex,
    patchRowTranslation,
    rebuildFile,
    rebuildFileAsync,
    rebuildCurrent,
    tokenList,
    createSentenceLookup,
    findSentenceCandidates,
    getSentenceContext,
    mapSentenceSlots,
    rowsForFlowEntry,
    rowCandidatesForSentence,
    flowTargetForRow,
    completeSentenceView,
    rowIdentityKey,
    sameRow,
  };
});







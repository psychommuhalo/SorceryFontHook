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
  const topology = host.SorceryParaTranz?.topology
    || (typeof require === 'function' ? (() => { try { return require('./28-topology.js'); } catch (_) { return null; } })() : null);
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

  const EMPTY_TOKENS = Object.freeze([]);
  const tokenListCache = new Map();

  function tokenList(value) {
    const source = typeof value === 'string' ? value : text(value);
    if (source.indexOf('⟦') < 0) return EMPTY_TOKENS;
    let hit = tokenListCache.get(source);
    if (hit !== undefined) return hit;
    const list = [];
    for (let i = source.indexOf('⟦'); i >= 0; i = source.indexOf('⟦', i)) {
      const end = source.indexOf('⟧', i + 1);
      if (end < 0) break;
      const next = source.indexOf('⟦', i + 1);
      if (next >= 0 && next < end) { i = next; continue; }
      if (end > i + 1) list.push(source.slice(i, end + 1));
      i = end + 1;
    }
    if (tokenListCache.size >= 4096) tokenListCache.clear();
    tokenListCache.set(source, list);
    return list;
  }

  function withoutEmptyBranchMarkers(value) {
    // `∅` is an explicit physical empty branch in published source.  The
    // current-row UI omits only the standalone marker; literal `∅` elsewhere
    // remains untouched so it cannot be mistaken for an empty branch.
    const source = typeof value === 'string' ? value : text(value);
    return source.indexOf('∅') >= 0 ? source.replace(/([{|])∅(?=[|}])/g, '$1') : source;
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

  function hasCjkRange(str, from, to) {
    for (let i = from; i < to; i++) {
      const c = str.charCodeAt(i);
      if (c >= 0x3400 && (c <= 0x4dbf || (c >= 0x4e00 && c <= 0x9fff) || (c >= 0xf900 && c <= 0xfaff))) return true;
    }
    return false;
  }

  function hasCjkOutsideTokens(value) {
    const source = typeof value === 'string' ? value : text(value);
    if (source.indexOf('⟦') < 0) return hasCjkRange(source, 0, source.length);
    let end = 0;
    for (let i = source.indexOf('⟦'); i >= 0; i = source.indexOf('⟦', i)) {
      const close = source.indexOf('⟧', i + 1);
      if (close < 0) break;
      const next = source.indexOf('⟦', i + 1);
      if (next >= 0 && next < close) { i = next; continue; }
      if (close > i + 1) {
        if (hasCjkRange(source, end, i)) return true;
        end = close + 1;
      }
      i = close + 1;
    }
    return hasCjkRange(source, end, source.length);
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
  function countTokens(str) {
    let count = 0;
    for (let i = str.indexOf('⟦'); i >= 0; i = str.indexOf('⟦', i)) {
      const end = str.indexOf('⟧', i + 1);
      if (end < 0) break;
      const next = str.indexOf('⟦', i + 1);
      if (next >= 0 && next < end) { i = next; continue; }
      if (end > i + 1) count += 1;
      i = end + 1;
    }
    return count;
  }

  function sourceMetadataText(value, opaque = false) {
    const source = text(value);
    return !opaque && source.includes('&') ? decodeHtmlEntities(source) : source;
  }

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
    return false;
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
      tokens: slots.map(slot => slot.token),
      targetSlots,
      hasDynamicPlaceholder: raw.indexOf('〔动态片段〕') >= 0,
      isBodyTemplate: Boolean(sourceExpression || slots.length
        || (template && (targetSlots.length || metadata.sourcePointer || Array.isArray(metadata.templateOwners)))),
    };
    if (row === rowOrContext) rowContexts.set(row, { raw, original, key, parsed });
    return parsed;
  }

  function currentRowContext(rowOrContext) {
    return parseRowContext(rowOrContext);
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

  const templatePartsCache = new Map();

  function getTemplateParts(template) {
    let hit = templatePartsCache.get(template);
    if (hit !== undefined) return hit;
    const parts = [];
    const tokens = [];
    let end = 0;
    for (let i = template.indexOf('⟦'); i >= 0; i = template.indexOf('⟦', i)) {
      const close = template.indexOf('⟧', i + 1);
      if (close < 0) break;
      const next = template.indexOf('⟦', i + 1);
      if (next >= 0 && next < close) { i = next; continue; }
      if (close > i + 1) {
        parts.push(template.slice(end, i));
        tokens.push(template.slice(i, close + 1));
        end = close + 1;
      }
      i = close + 1;
    }
    parts.push(template.slice(end));
    hit = { parts, tokens };
    if (templatePartsCache.size >= 4096) templatePartsCache.clear();
    templatePartsCache.set(template, hit);
    return hit;
  }

  function replaceTokenIdentity(value, tokenValues) {
    if (value.indexOf('⟦') < 0) return value;
    const { parts, tokens } = getTemplateParts(value);
    const len = tokens.length;
    if (!len) return value;
    let out = parts[0];
    for (let i = 0; i < len; i++) {
      const tok = tokens[i];
      const v = tokenValues[tok];
      out += (v === undefined ? tok : v) + parts[i + 1];
    }
    return out;
  }

  function trimAsciiFast(str) {
    const len = str.length;
    if (!len) return '';
    const a = str.charCodeAt(0), b = str.charCodeAt(len - 1);
    return (a > 32 && a < 127 && b > 32 && b < 127) ? str : str.trim();
  }

  function trimTextFast(str) {
    const len = str.length;
    if (!len) return '';
    const a = str.charCodeAt(0), b = str.charCodeAt(len - 1);
    if (((a > 32 && a < 127) || (a >= 0x4e00 && a <= 0x9fff))
      && ((b > 32 && b < 127) || (b >= 0x4e00 && b <= 0x9fff))) return str;
    return str.trim();
  }

  function sourceKey(value) {
    const str = typeof value === 'string' ? value : text(value);
    return str.indexOf('\r') < 0 ? trimTextFast(str) : str.replace(/\r\n?/g, '\n').trim();
  }

  // Same whitespace set as packager/core.py and template_compiler.py.
  const DELETE_WHITESPACE = '[\\t-\\r \\u0085\\u00a0\\u1680\\u2000-\\u200a\\u2028\\u2029\\u202f\\u205f\\u3000]';
  const onlyDeleteWhitespace = new RegExp(`^${DELETE_WHITESPACE}*$`);
  const draftEdges = new RegExp(`^${DELETE_WHITESPACE}+|${DELETE_WHITESPACE}+$`, 'g');

  function isOnlyDeleteWhitespace(str) {
    if (!str) return true;
    const c = str.charCodeAt(0);
    if ((c > 32 && c < 127) || (c >= 0x4e00 && c <= 0x9fff)) return false;
    return onlyDeleteWhitespace.test(str);
  }

  function trimDraftEdges(str) {
    const len = str.length;
    if (!len) return '';
    const a = str.charCodeAt(0), b = str.charCodeAt(len - 1);
    if (((a > 32 && a < 127) || (a >= 0x4e00 && a <= 0x9fff))
      && ((b > 32 && b < 127) || (b >= 0x4e00 && b <= 0x9fff))) return str;
    return str.replace(draftEdges, '');
  }

  function suppliedTranslation(row) {
    if (!row || typeof row !== 'object') return null;
    if (row.translation !== undefined && row.translation !== null) return row.translation;
    if (row.translated !== undefined && row.translated !== null) return row.translated;
    return null;
  }

  function effectiveStage(row) {
    const stage = Number(row?.stage ?? 0);
    return stage === 0 && suppliedTranslation(row) === ' ' ? 1 : stage;
  }

  function normalizeTargetText(row) {
    const value = text(suppliedTranslation(row));
    return effectiveStage(row) > 0 && isOnlyDeleteWhitespace(value) ? '' : value;
  }

  function rowUsesTranslation(row) {
    const stage = effectiveStage(row);
    const supplied = suppliedTranslation(row);
    if (typeof supplied !== 'string' || !(stage >= 0)) return false;
    if (stage > 0) return true;
    const draft = trimDraftEdges(supplied);
    const rawOrig = typeof row.original === 'string' ? row.original : text(row.original ?? row.source);
    return draft !== '' && draft !== trimDraftEdges(rawOrig);
  }

  function rowTranslation(row) {
    return effectiveStage(row) >= 0 ? trimTextFast(normalizeTargetText(row)) : '';
  }

  function rowOriginal(row) {
    if (!row || typeof row !== 'object') return '';
    const v = row.original;
    return typeof v === 'string' ? trimTextFast(v) : trimTextFast(text(v ?? row.source));
  }

  function rowIsActive(row) {
    return rowUsesTranslation(row) && !approvedEmpty(row);
  }

  function approvedEmpty(row) {
    return effectiveStage(row) > 0 && typeof suppliedTranslation(row) === 'string' && normalizeTargetText(row) === '';
  }

  const TEMPLATE_SUFFIX_RE = /(?:^|\.)__(template|postpositive_template|body(?:_template)?)__$/i;

  function isTemplateKeyFast(key) {
    const len = key.length;
    return len >= 8 && key.charCodeAt(len - 1) === 95 && key.charCodeAt(len - 2) === 95 && TEMPLATE_SUFFIX_RE.test(key);
  }

  function isCanonicalTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1].toLowerCase() === 'template';
  }

  function isPostpositiveTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1].toLowerCase() === 'postpositive_template';
  }

  function isTemplateRow(row) {
    return isTemplateKeyFast(rowKey(row));
  }

  function translatedTemplate(row, allowFixed = false) {
    if (!rowUsesTranslation(row)) return '';
    const value = rowTranslation(row);
    if (!value) return '';
    const expected = tokenList(rowOriginal(row));
    const actual = tokenList(value);
    if (!validTargetTokens(row, null, expected, actual)) return '';
    return actual.length || allowFixed || isTemplateRow(row) ? value : '';
  }

  function validTargetTokens(row, context, expected, actual) {
    const alen = actual.length;
    if (alen === 1) {
      if (expected.indexOf(actual[0]) < 0) return false;
    } else if (alen === 2) {
      if (actual[0] === actual[1] || expected.indexOf(actual[0]) < 0 || expected.indexOf(actual[1]) < 0) return false;
    } else if (alen > 2) {
      for (let i = 0; i < alen; i++) {
        const tok = actual[i];
        if (expected.indexOf(tok) < 0) return false;
        for (let j = 0; j < i; j++) if (actual[j] === tok) return false;
      }
    }
    if (alen === expected.length) return true;
    if (!(effectiveStage(row) > 0) || !isTemplateRow(row)) return false;
    const ctx = context || (row && (row.__ptContext || currentRowContext(row)));
    return Boolean(!ctx.sourcePointer && !Array.isArray(ctx.templateMembers)
      && (templateAddress(row) || /(?:^|\n)\s*包含槽位[：:]/.test(ctx.raw)));
  }

  function authorTargetIssue(row) {
    if (!isTemplateRow(row) || !(effectiveStage(row) > 0) || approvedEmpty(row) || !rowUsesTranslation(row)) return null;
    const expected = tokenList(rowOriginal(row));
    if (!expected.length) return null;
    const target = rowTranslation(row);
    const actual = tokenList(target);
    if (validTargetTokens(row, null, expected, actual)) return null;
    return {
      key: rowKey(row),
      translation: text(field(row, ['translation', 'translated'], '')),
      missingTokens: expected.filter(token => !actual.includes(token)),
      reason: 'source-proof-required',
    };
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
      !row.__ptContext.ownerTokens.length && !index.bodySet.has(row));
    return applyFixedGaps(body, template, members);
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
        replacement = binding.childBodyPaths.size || binding.literalBranches?.length || scope.strictOccurrence
          ? resolveLiteralBranches(binding, index, seen, fallback, scope)
          : resolveExpression(binding.sourceExpression, index, new Set(seen), fallback, scope);
      }
      resolvedEmpty ||= replacement === '' && (binding.rows.some(row =>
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

  function buildResolverIndex(rows, compactOwners) {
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
      compactOwners, compactMembers: new Map(),
      exactOccurrences: new Map(), membersByBody: new Map(), ownersByMember: new Map(),
    };
    const add = (map, key, row) => {
      const value = sourceKey(key);
      if (!value) return;
      if (!map.has(value)) map.set(value, []);
      map.get(value).push(row);
    };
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
      }
    }
    index.uniqueOccurrences = new Set();
    for (const matches of index.exactOccurrences.values()) {
      if (matches.length === 1) index.uniqueOccurrences.add(matches[0]);
    }
    if (index.bodies.some(body => body.__ptContext.sourcePointer || Array.isArray(body.__ptContext.templateMembers))) {
      indexTemplateMembers(index);
    }
    return index;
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
  }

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

  function compatibleSourceExecution(parent, child) {
    const beforeContext = parent.__ptContext || currentRowContext(parent);
    const afterContext = child.__ptContext || currentRowContext(child);
    const execution = row => {
      const raw = (row.__ptContext || currentRowContext(row)).raw;
      return text(raw).match(/(?:^|[\r\n])Source execution path:\s*([^\r\n]*)/)?.[1]?.trim() || '';
    };
    const before = execution(parent), after = execution(child);
    if (!before || !after || !afterContext.sourcePointer?.startsWith(beforeContext.sourcePointer + '/')) return true;
    // A nested array can use its own execution root. The source pointer and
    // reciprocal member still identify the enclosing branch.
    if (after === 'root'
      && /^\/(?:buildingBlocks|stitches)\/[^/]+(?:\/|$)/.test(beforeContext.sourcePointer)
      && Array.isArray(beforeContext.sourceWindow) && Array.isArray(afterContext.sourceWindow)) return true;
    const parts = afterContext.sourcePointer.slice(beforeContext.sourcePointer.length + 1).split('/');
    const selectors = ['cycle', 'sequence', 'random', 'tag'];
    const branch = parts.filter((part, index) => ['then', 'otherwise', ...selectors].includes(part)
      || index > 0 && selectors.includes(parts[index - 1]));
    return after === before + (branch.length ? '/' + branch.join('/') : '');
  }

  const samePath = (left, right) => left.length === right.length && left.every((part, index) => part === right[index]);

  function resolveLiteralBranches(binding, index, seen, fallback, scope) {
    const branches = binding.literalBranches || EMPTY_ROWS;
    const unresolved = source => {
      if (!scope?.strictOccurrence) return resolveExpression(source, index, new Set(seen), fallback, scope);
      noteFallback(fallback, source);
      return fallback ? source : '';
    };
    if (!branches.length && !binding.childBodyPaths?.size) return unresolved(binding.sourceExpression);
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
      for (const [child, path] of binding.childBodyPaths || []) {
        const node = at(path);
        (node.bodies ??= []).push(child);
      }
      for (const branch of branches) at(branch.path).branch ??= branch;
      return root;
    })();
    const visit = (node, proof, insideOption = false) => {
      if (!proof) return unresolved(serializeBraceExpr(node));
      if (proof.bodies?.length === 1) {
        const child = proof.bodies[0];
        if (approvedEmpty(child)) return '';
        const nested = resolveBody(child, index, new Set(seen), fallback, true);
        return nested || (fallback ? serializeBraceExpr(node) : '');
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

  function bindLiteralBranches(index, body, binding, context) {
    binding.ownerBody = body;
    binding.rejectedLiteralPointers = new Set();
    binding.literalBranches = [];
    binding.literalBranchRows = new Set();
    const sources = (context.templateSlotSources || []).filter(item => item?.token === binding.token);
    const slotPointer = sources.length === 1 ? sources[0].source_pointer : '';
    if (!slotPointer?.startsWith('/') || !Array.isArray(context.templateMembers)) return;
    let root;
    try { root = binding.literalSourceTree = parseBraceExpr(binding.sourceExpression); } catch (_) { return; }
    const groups = new Map();
    const references = context.templateMembers.map(reference => {
      const member = memberForReference(index, body, reference);
      return reference.source_pointer || !member ? reference : {
        ...reference, source_pointer: member.__ptContext.sourcePointer,
      };
    });
    for (const reference of references) {
      const pointer = reference.source_pointer || '';
      if (pointer !== slotPointer && !pointer.startsWith(slotPointer + '/')) continue;
      const match = pointer.match(/^(.*)\/(0|[1-9]\d*)$/);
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
          const choices = node.type === 'sequence' ? node.children.map((child, index) => ({ child, index }))
            .filter(({ child }) => child.type !== 'text' || child.value.trim()) : [];
          if (!/^(0|[1-9]\d*)$/.test(listIndex) || offset === parts.length
            || choices.length !== 1 || !['choice', 'branch'].includes(choices[0].child.type)) { valid = false; break; }
        }
      }
      if (!valid || node.type !== 'sequence') continue;
      const literals = [];
      for (const member of members.sort((left, right) => left.position - right.position)) {
        const row = memberForReference(index, body, member.reference);
        if (row && index.bodySet.has(row)) continue;
        if (!row || !index.membersByBody.get(body)?.includes(row)) { valid = false; break; }
        const rowContext = row.__ptContext || currentRowContext(row);
        if (!literalMemberPointerMatches(body, rowContext, member.reference, context)) { valid = false; break; }
        const original = rowOriginal(row);
        if (!original || tokenList(original).length || /[{}]/.test(original)) { valid = false; break; }
        const compactProjection = !!context.raw?.includes('Template members:')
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
  }

  function exactChildBranchPath(expression, childSource, pointer, slotPointer, allowUnpointed = false, members = [], trees) {
    const unpointed = allowUnpointed && !pointer && !slotPointer;
    if (!unpointed && (!pointer || !slotPointer || !slotPointer.startsWith('/'))) return null;
    if (!unpointed && pointer !== slotPointer && !pointer.startsWith(slotPointer + '/')) return null;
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
    const source = sourceKey(childSource).replace(/∅/g, '');
    const treeKey = unpointed ? `raw:${expression}` : expression;
    let tree = trees?.get(treeKey);
    if (!tree) {
      let root;
      try { root = parseBraceExpr(expression); } catch (_) { return null; }
      const paths = new Map();
      const visit = (node, path) => {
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
    return matches.some(match => samePath(path, match)) ? path : null;
  }

  function bindExactChildPath(index, body, row, binding, context, rowContext) {
    if (!compatibleSourceExecution(body, row)) return false;
    let pointer = rowContext.sourcePointer;
    const sources = context.templateSlotSources.filter(item => item?.token === binding.token);
    const expanded = index.expandedBodyKey.get(row) || sourceKey(expandedBodySource(row));
    const reference = referenceForMember(context, row, index);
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
        context.templateMembers) : null;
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

  function bindingsForBody(index, body) {
    if (index.bindingsByBody.has(body)) return index.bindingsByBody.get(body);
    const context = body.__ptContext || currentRowContext(body);
    const bindings = context.slots.map((slot, sourceIndex) => ({
      token: slot.token,
      tokenKey: sourceKey(slot.token),
      sourceIndex,
      ownerBody: body,
      sourceExpression: slot.expression,
      sourceKey: sourceKey(slot.expression),
      sourceVariants: new Set(sourceVariants(slot.expression).flatMap(variant =>
        Array.isArray(context.templateMembers)
          ? [sourceKey(variant), sourceKey(renderOnlyEdges(variant).content)] : [sourceKey(variant)])),
      targetExpression: '',
      targetFallbackExpression: '',
      preferChildBodies: Boolean(Array.isArray(context.templateMembers) || index.bodyAddresses.get(body)),
      dynamicPlaceholder: slot.dynamicPlaceholder,
      rows: [],
      childBodies: [],
      childBodyPaths: new Map(),
    }));
    index.bindingsByBody.set(body, bindings);
    if (bindRowsByDeclaredTokens(index, body, context, bindings)) {
      for (const binding of bindings) prepareBindingScope(index, binding);
    } else {
      bindBodyCandidates(index, body, context, bindings);
    }
    return bindings;
  }

  function bindBodyCandidates(index, body, context, bindings) {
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
      group.eligible.forEach(bindingIndex => {
        bindings[bindingIndex].ambiguousRows = [
          ...(bindings[bindingIndex].ambiguousRows || []), ...group.rows,
        ];
      });
    });
    bindings.forEach(binding => {
      if (context.templateSlotSources.length || (context.sourcePointer && exactMembers)) {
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

  function expandBodyDisplaySource(body, index, source) {
    let result = source;
    for (const binding of bindingsForBody(index, body)) {
      result = result.split(binding.token).join(binding.sourceExpression);
    }
    return result;
  }

  function preserveBodyCalls(sentence, index, source, reviewOnly, opaqueTargets) {
    const { row: body, slotBindings } = sentence;
    if (!reviewOnly) {
      const calls = new Map();
      const visited = new Set();
      const collect = current => {
        if (visited.has(current)) return;
        visited.add(current);
        for (const slot of current.__ptContext.slots) {
          if (opaqueCall.test(slot.expression.trim())) calls.set(slot.token, slot.expression);
        }
        for (const child of index.membersByBody.get(current) || []) if (index.bodySet.has(child)) collect(child);
      };
      collect(body);
      for (const [token, expression] of calls) {
        sentence.rawCompleteSource = sentence.rawCompleteSource.split(token).join(expression);
      }
    }
    if (hasOpaqueSlot(slotBindings)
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
    if (!context.sourcePointer && !Array.isArray(context.templateMembers) && !context.templateSlotSources.length) {
      for (const view of childViews) {
        if (paths.has(view.row) || view.context.sourcePointer || view.context.templateSlotSources.length) continue;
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
    const source = fullSentence || contextSourceExpression(context, rowOriginal(body)) || rowOriginal(body);
    const completeSource = source.includes('⟦') ? expandBodyDisplaySource(body, index, source) : source;
    const rawContextSource = contextRawFullSentence(context, source);
    const rawCompleteSource = rawContextSource
      && (rawContextSource === completeSource
        || sourceShapeForRaw(rawContextSource) === sourceShapeForRaw(completeSource))
      ? rawContextSource : completeSource;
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
      const expanded = index.expandedBodyKey.get(body);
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
        englishComplete: expandBodyDisplaySource(child, index, sourceTemplate),
        chineseComplete,
        context: child.__ptContext || currentRowContext(child),
        slotBindings,
        rows: [child, ...[...owned].filter(row => row !== child)
          .sort((left, right) => (index.position.get(left) ?? 0) - (index.position.get(right) ?? 0))],
      };
      if (hasOpaqueSlot(slotBindings) && chineseComplete.includes('{BuildingBlock:')) {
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
    if (index.membersByBody.has(body) || completeSource.includes('{BuildingBlock:') || rendered.includes('{BuildingBlock:')
      || rawCompleteSource.includes('{BuildingBlock:') || context.slots.some(slot => slot.expression.includes('{BuildingBlock:'))) {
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
      fallback: { used: true, targetTemplate: !authored, leaves: tokenList(source).slice(), unresolved: true },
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
    return raw.includes('Template slot sources:');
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

  function addRouteRow(singleRoute, singleMap, multiMap, route, key, row) {
    if (singleRoute) {
      addFastRow(singleMap, key, row);
      return;
    }
    let map = multiMap.get(route);
    if (!map) multiMap.set(route, map = new Map());
    addFastRow(map, key, row);
  }

  function lookupRouteEntry(singleRoute, onlyRoute, singleMap, multiMap, route, key) {
    if (singleRoute) return route === onlyRoute ? singleMap.get(key) : undefined;
    const map = multiMap.get(route);
    return map ? map.get(key) : undefined;
  }

  function lookupByRouteKey(index, route, key) {
    if (!index._keysBuilt) ensureKeyIndex(index);
    return lookupRouteEntry(index.singleRoute, index.onlyRoute, index._byKey, index._byRouteAndKey, route, key);
  }

  function isTopoPrefix(key) {
    const c = key.charCodeAt(0);
    if (c === 115) {
      const c1 = key.charCodeAt(1);
      return (c1 === 49 || c1 === 50) && key.charCodeAt(2) === 46;
    }
    return c === 83 && (key.startsWith('Sorcery1.') || key.startsWith('Sorcery2.'));
  }

  function topoBlockOf(key) {
    let pos = 0;
    const len = key.length;
    const c0 = key.charCodeAt(0);
    if (c0 === 115 && (key.charCodeAt(1) === 49 || key.charCodeAt(1) === 50) && key.charCodeAt(2) === 46) {
      pos = 3;
    } else if (c0 === 83 && (key.startsWith('Sorcery2.') || key.startsWith('Sorcery1.'))) {
      pos = 9;
      const bb = key.indexOf('buildingBlocks.', pos);
      const st = key.indexOf('stitches.', pos);
      const sc = key.indexOf('situationContent.', pos);
      let best = -1;
      if (bb >= 0) best = bb;
      if (st >= 0 && (best < 0 || st < best)) best = st;
      if (sc >= 0 && (best < 0 || sc < best)) best = sc;
      if (best >= 0) pos = best;
    }
    let start = pos, prefix = '';
    const cp = key.charCodeAt(pos);
    if (cp === 98 && key.startsWith('buildingBlocks.', pos)) { start = pos + 15; prefix = 'BB.'; }
    else if (cp === 115 && key.startsWith('stitches.', pos)) { start = pos + 9; }
    else if (cp === 66 && key.charCodeAt(pos + 1) === 66 && key.charCodeAt(pos + 2) === 46) { start = pos + 3; prefix = 'BB.'; }
    let end = len;
    for (let i = start; i < len; i++) {
      const ch = key.charCodeAt(i);
      if (ch === 46 || ch === 91) { end = i; break; }
    }
    if (prefix) return start === 3 && pos === 0 ? key.slice(0, end) : prefix + key.slice(start, end);
    return start === 0 && end === len ? key : key.slice(start, end);
  }

  function ensureKeyIndex(index) {
    return index._byKey;
  }

  function ensureAnchors(index) {
    if (index._anchorsBuilt) return index.anchors;
    index._anchorsBuilt = true;
    const { _anchorCandidates, roots, singleRoute, onlyRoute, routes } = index;
    const list = _anchorCandidates || roots;
    for (let i = 0; i < list.length; i++) {
      const root = list[i];
      const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
      if (!raw || raw.indexOf('Template slot sources:') < 0) continue;
      const route = singleRoute ? onlyRoute : (routes[index.rowPos.get(root)] || '');
      const context = parseRowContext(root);
      for (const slot of context.templateSlotSources) {
        if (slot.source_pointer) addFastRow(index.anchors, compositeKey(route, slot.source_pointer), root);
      }
    }
    return index.anchors;
  }

  function extractOwnerLabels(raw) {
    const labels = [];
    for (let pos = raw.indexOf('所属模板'); pos >= 0; pos = raw.indexOf('所属模板', pos + 4)) {
      const lineStart = Math.max(raw.lastIndexOf('\n', pos), raw.lastIndexOf('\r', pos)) + 1;
      let validPrefix = true;
      for (let i = lineStart; i < pos; i++) {
        const ch = raw.charCodeAt(i);
        if (ch !== 32 && ch !== 9) { validPrefix = false; break; }
      }
      if (!validPrefix) continue;
      let cursor = pos + 4;
      while (cursor < raw.length && (raw.charCodeAt(cursor) === 32 || raw.charCodeAt(cursor) === 9)) cursor++;
      const sep = raw.charCodeAt(cursor);
      if (sep !== 58 && sep !== 65306) continue;
      cursor++;
      let end = raw.indexOf('\n', cursor);
      if (end < 0) end = raw.length;
      if (end > cursor && raw.charCodeAt(end - 1) === 13) end--;
      labels.push(raw.slice(cursor, end).trim());
    }
    return labels;
  }

  function ensureCompactClaims(index) {
    if (index._claimsBuilt) return index._exactCompactOwners;
    ensureAllTopologyLinked(index);
    index._claimsBuilt = true;
    const { singleRoute, onlyRoute, roots, byPosition } = index;
    const routeOf = row => singleRoute ? onlyRoute : (index.routes[index.rowPos.get(row)] || '');
    const exactCompactOwners = index._exactCompactOwners = new Map();
    const membersByRoot = index._membersByRoot = new Map();
    const ownersByMember = index._ownersByMember = new Map();
    const connect = (owner, row) => {
      addFastRow(membersByRoot, owner, row);
      addFastRow(ownersByMember, row, owner);
    };
    // Seed exactCompactOwners and graph edges from already-linked topology owners.
    for (const [member, rawOwners] of index.topologyOwners) {
      const set = new Set();
      if (Array.isArray(rawOwners)) {
        for (let i = 0; i < rawOwners.length; i++) {
          set.add(rawOwners[i]);
          connect(rawOwners[i], member);
        }
      } else {
        set.add(rawOwners);
        connect(rawOwners, member);
      }
      exactCompactOwners.set(member, set);
    }
    // Link non-topology compact addresses (e.g. synthetic fixtures).
    if (index._addresses?.size) {
      for (const [child, address] of index._addresses) {
        if (index.topologyOwners.has(child)) continue;
        let end = address.indexedPath.length;
        for (let length = address.path.length - 1; length > 0; length--) {
          end -= address.segments[length].length + 1;
          const candidates = index._byPath.get(address.indexedPath.slice(0, end));
          if (!candidates) continue;
          const parents = Array.isArray(candidates) ? candidates.filter(parent => addressContains(index._addresses.get(parent), address))
            : addressContains(index._addresses.get(candidates), address) ? [candidates] : EMPTY_ROWS;
          if (parents.length === 1) connect(parents[0], child);
          if (parents.length) break;
        }
      }
    }
    // Scan rows for 所属模板 claims (and 所属槽位 compact tokens when 所属模板 is absent).
    let rootsSingle = index._rootsSingle;
    let rootsMulti = index._rootsMulti;
    const ensureRootsIndex = () => {
      if (rootsSingle || rootsMulti) return;
      rootsSingle = singleRoute ? new Map() : null;
      rootsMulti = singleRoute ? null : new Map();
      for (let i = 0; i < roots.length; i++) {
        const root = roots[i];
        const key = typeof root.key === 'string' ? root.key.trim() : rowKey(root);
        addRouteRow(singleRoute, rootsSingle, rootsMulti, routeOf(root), key, root);
      }
    };
    const lookupRoot = (route, key) => lookupRouteEntry(singleRoute, onlyRoute, rootsSingle, rootsMulti, route, key);
    let indexedOriginals = false;
    let rootsByOrigSingle = null;
    let rootsByOrigMulti = null;
    const decodedSourceKey = value => sourceKey(value.includes('&') ? decodeHtmlEntities(value) : value);
    const qualifiedReferences = new Map();
    const ownerByLabel = new Map();
    for (let posIdx = 0; posIdx < byPosition.length; posIdx++) {
      const row = byPosition[posIdx];
      if (!row) continue;
      const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw || row.rowContext);
      if (!raw) continue;
      const pos = raw.indexOf('所属模板');
      if (pos < 0) {
        const route = routeOf(row);
        if (route && raw.indexOf('所属槽位') >= 0) {
          const token = raw.match(/(?:^|[\r\n])[ \t]*所属槽位[ \t]*[:：][ \t]*(⟦[^⟦⟧\r\n]+⟧)/)?.[1];
          if (token) {
            const reference = compositeKey(route, token);
            addFastRow(index.compactRows, reference, row);
            index.compactTokens.set(row, reference);
          }
        }
        continue;
      }
      if (index.topologyOwners.has(row)) {
        const existing = exactCompactOwners.get(row);
        if (existing?.size === 1) {
          const only = existing.values().next().value;
          const onlyKey = typeof only.key === 'string' ? only.key.trim() : rowKey(only);
          if (raw.indexOf('所属模板', pos + 4) < 0) {
            let end = raw.indexOf('\n', pos + 4);
            if (end < 0) end = raw.length;
            if (end > pos && raw.charCodeAt(end - 1) === 13) end--;
            const sep = raw.indexOf('::', pos + 4);
            if (sep >= 0 && sep < end) {
              const keyStart = sep + 2;
              const sep2 = raw.indexOf('::', keyStart);
              const keyEnd = sep2 >= 0 && sep2 < end ? sep2 : end;
              if ((keyEnd - keyStart === onlyKey.length && raw.startsWith(onlyKey, keyStart))
                || raw.slice(keyStart, keyEnd).trim() === onlyKey) continue;
            } else {
              let colon = pos + 4;
              while (colon < end && (raw.charCodeAt(colon) === 32 || raw.charCodeAt(colon) === 9)) colon++;
              const ch = raw.charCodeAt(colon);
              if (ch === 58 || ch === 65306) {
                const labelStart = colon + 1;
                const onlyOrig = rowOriginal(only);
                if ((end - labelStart === onlyKey.length && raw.startsWith(onlyKey, labelStart))
                  || (end - labelStart === onlyOrig.length && raw.startsWith(onlyOrig, labelStart))) continue;
                const trimmed = raw.slice(labelStart, end).trim();
                if (trimmed === onlyKey || trimmed === onlyOrig) continue;
              }
            }
          }
        }
      }
      const labels = extractOwnerLabels(raw);
      if (!labels.length) continue;
      ensureRootsIndex();
      const route = routeOf(row);
      let owners;
      for (let li = 0; li < labels.length; li++) {
        const label = labels[li];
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
              const found = lookupRoot(route, reference.key);
              matches = Array.isArray(found) ? found : found ? [found] : EMPTY_ROWS;
              if (reference.original !== null)
                matches = matches.filter(root => decodedSourceKey(rowOriginal(root)) === reference.original);
            }
            indexed.set(label, matches);
          }
        } else {
          const found = lookupRoot(route, label);
          matches = Array.isArray(found) ? found : found ? [found] : EMPTY_ROWS;
          if (!matches.length) {
            const tokens = raw.includes('所属槽位')
              ? Array.from(raw.matchAll(/所属槽位[^\S\r\n]*[:：][^\S\r\n]*(⟦[^⟦⟧\r\n]+⟧)/g), match => match[1]) : EMPTY_ROWS;
            const skeleton = decodedSourceKey(label);
            const skeletonTokens = tokenList(skeleton);
            if (tokens.some(token => skeletonTokens.includes(token))) {
              if (!indexedOriginals) {
                rootsByOrigSingle = singleRoute ? new Map() : null;
                rootsByOrigMulti = singleRoute ? null : new Map();
                for (let ri = 0; ri < roots.length; ri++) {
                  const root = roots[ri];
                  addRouteRow(singleRoute, rootsByOrigSingle, rootsByOrigMulti,
                    routeOf(root), sourceKey(rowOriginal(root)), root);
                }
                indexedOriginals = true;
              }
              const byOrig = lookupRouteEntry(singleRoute, onlyRoute, rootsByOrigSingle, rootsByOrigMulti, route, skeleton);
              const list = Array.isArray(byOrig) ? byOrig : byOrig ? [byOrig] : EMPTY_ROWS;
              matches = list.filter(root => compactOwnerContains(root, row));
            }
          }
        }
        if (matches?.length !== 1 || matches[0] === row || owners?.has(matches[0])) continue;
        owners ??= new Set();
        owners.add(matches[0]);
        connect(matches[0], row);
      }
      if (owners) {
        const existing = exactCompactOwners.get(row);
        if (existing) {
          for (const o of owners) existing.add(o);
        } else {
          exactCompactOwners.set(row, owners);
        }
      }
    }
    if (index.compactRows.size) {
      for (let i = 0; i < roots.length; i++) {
        const root = roots[i];
        const route = routeOf(root);
        if (!route) continue;
        for (const token of tokenList(rowOriginal(root))) {
          const reference = compositeKey(route, token);
          if (index.compactRows.has(reference)) addFastRow(index.compactRoots, reference, root);
        }
      }
    }
    Object.defineProperty(index, 'exactCompactOwners', {
      value: exactCompactOwners, writable: true, enumerable: true, configurable: true,
    });
    return exactCompactOwners;
  }

  function ensureCompactGroups(index) {
    if (index._groupsBuilt) return index._compactGroups;
    index._groupsBuilt = true;
    ensureCompactClaims(index);
    const compactGroups = index._compactGroups = new Map();
    const { _ownersByMember: ownersByMember, _membersByRoot: membersByRoot, byPosition } = index;
    const visitNeighbors = (entry, slice, queue) => {
      if (!entry) return;
      if (Array.isArray(entry)) {
        for (let j = 0; j < entry.length; j++) {
          if (!compactGroups.has(entry[j])) { compactGroups.set(entry[j], slice); queue.push(entry[j]); }
        }
      } else if (!compactGroups.has(entry)) {
        compactGroups.set(entry, slice);
        queue.push(entry);
      }
    };
    if (ownersByMember?.size) {
      for (const start of ownersByMember.keys()) {
        if (compactGroups.has(start)) continue;
        const slice = [];
        const queue = [start];
        compactGroups.set(start, slice);
        for (let q = 0; q < queue.length; q++) {
          visitNeighbors(ownersByMember.get(queue[q]), slice, queue);
          visitNeighbors(membersByRoot.get(queue[q]), slice, queue);
        }
      }
      for (let i = 0; i < byPosition.length; i++) {
        const row = byPosition[i];
        if (row) compactGroups.get(row)?.push(row);
      }
    }
    index._ownersByMember = index._membersByRoot = null;
    Object.defineProperty(index, 'compactGroups', {
      value: compactGroups, writable: true, enumerable: true, configurable: true,
    });
    return compactGroups;
  }

  function recordNonTopoRoot(index, root, route, key, raw) {
    index.nonTopoRoots.push(root);
    const hasExplicit = raw && (raw.indexOf('Source pointer') >= 0 || raw.indexOf('Template members') >= 0)
      && /(?:^|[\r\n])[ \t]*(?:Source pointer|Template members)\s*:/i.test(raw);
    if (!hasExplicit) {
      const address = compactAddress(key, route);
      if (address) {
        if (!index._addresses) { index._addresses = new Map(); index._byPath = new Map(); }
        const segments = address.path.map(segment => compositeKey(segment));
        const indexedPath = `${compositeKey(route)}\u0000${segments.join('\u0000')}`;
        index._addresses.set(root, { ...address, indexedPath, segments });
        addFastRow(index._byPath, indexedPath, root);
      }
    } else if (hasOwnershipContext(raw)) {
      const context = parseRowContext(root);
      for (const slot of context.templateSlotSources) {
        if (slot.source_pointer) addFastRow(index.anchors, compositeKey(route, slot.source_pointer), root);
      }
    }
  }

  function ensureTopoBuckets(index) {
    if (index._topoBuckets) return index._topoBuckets;
    const buckets = index._topoBuckets = new Map();
    const { roots } = index;
    for (let i = 0; i < roots.length; i++) {
      const root = roots[i];
      const key = rowKey(root);
      if (!isTopoPrefix(key)) continue;
      const block = topoBlockOf(key);
      let list = buckets.get(block);
      if (!list) buckets.set(block, list = []);
      list.push(root);
    }
    return buckets;
  }

  function lookupTopoChildRoot(index, route, childKey) {
    const found = lookupByRouteKey(index, route, childKey);
    if (!found) return null;
    if (!Array.isArray(found)) return isTemplateRow(found) ? found : null;
    let hit = null, count = 0;
    for (let i = 0; i < found.length; i++) {
      if (isTemplateRow(found[i])) { hit = found[i]; if (++count > 1) return found; }
    }
    return hit;
  }

  function linkOneTopoTree(index, root, route, topoKeys, seen) {
    const topoOwners = index.topologyOwners;
    const children = topoKeys.children;
    for (let i = 0; i < children.length; i++) {
      const childKey = children[i];
      const found = lookupTopoChildRoot(index, route, childKey);
      if (found) {
        if (!Array.isArray(found) && found !== root) addFastRow(topoOwners, found, root);
      } else {
        if (!seen) seen = new Set([rowKey(root)]);
        if (!seen.has(childKey)) {
          seen.add(childKey);
          const missing = topology?.keysOf ? topology.keysOf(childKey) : topology?.get(childKey);
          if (missing) linkOneTopoTree(index, root, route, missing, seen);
        }
      }
    }
    const leaves = topoKeys.leaves;
    for (let i = 0; i < leaves.length; i++) {
      const found = lookupByRouteKey(index, route, leaves[i]);
      if (found && !Array.isArray(found) && found !== root) addFastRow(topoOwners, found, root);
    }
    const fixed = topoKeys.fixed;
    for (let i = 0; i < fixed.length; i++) {
      const found = lookupByRouteKey(index, route, fixed[i]);
      if (found && !Array.isArray(found) && found !== root) addFastRow(topoOwners, found, root);
    }
  }

  function ensureTopoBlock(index, block) {
    if (index._topoLinkedAll || index._linkedBlocks.has(block)) return;
    index._linkedBlocks.add(block);
    if (!topology || !index._hasTopoCandidate) return;
    const bucket = ensureTopoBuckets(index).get(block);
    if (!bucket || !bucket.length) return;
    ensureKeyIndex(index);
    const { singleRoute, onlyRoute, routes } = index;
    for (let i = 0; i < bucket.length; i++) {
      const root = bucket[i];
      const route = singleRoute ? onlyRoute : (routes[index.rowPos.get(root)] || '');
      const key = rowKey(root);
      const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
      const hasExplicit = raw && (raw.indexOf('Source pointer') >= 0 || raw.indexOf('Template members') >= 0)
        && /(?:^|[\r\n])[ \t]*(?:Source pointer|Template members)\s*:/i.test(raw);
      if (!hasExplicit) {
        const topoKeys = topology.keysOf ? topology.keysOf(key) : topology.get(key);
        const slotCount = topoKeys ? (topoKeys.slotCount ?? topoKeys.slots?.length) : -1;
        if (topoKeys && countTokens(rowOriginal(root)) === slotCount) {
          index.topologyRoots.add(root);
          linkOneTopoTree(index, root, route, topoKeys, null);
          continue;
        }
      }
      recordNonTopoRoot(index, root, route, key, raw);
    }
  }

  function ensureAllTopologyLinked(index) {
    if (index._topoLinkedAll) return;
    const { singleRoute, onlyRoute, routes, roots } = index;
    if (topology && index._hasTopoCandidate) {
      const buckets = ensureTopoBuckets(index);
      for (const block of buckets.keys()) ensureTopoBlock(index, block);
    }
    index._topoLinkedAll = true;
    index._anchorsBuilt = true;
    if (!topology || index._hasNonTopoPrefixRoot) {
      for (let i = 0; i < roots.length; i++) {
        const root = roots[i];
        const key = rowKey(root);
        if (topology && isTopoPrefix(key)) continue;
        const route = singleRoute ? onlyRoute : (routes[index.rowPos.get(root)] || '');
        const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
        recordNonTopoRoot(index, root, route, key, raw);
      }
    }
  }

  function ensureOwnerScopes(index, includeAllRoots = false) {
    ensureAllTopologyLinked(index);
    if (index.scopesBuilt && (!includeAllRoots || index.allRootsScoped)) return;
    if (!includeAllRoots && !index.nonTopoRoots.length) return;
    const { byPosition, routes, byOwner, rootsByOwner, singleRoute, onlyRoute } = index;
    const scopes = index.scopes || (index.scopes = new Array(byPosition.length));
    if (index.scopesBuilt) {
      index.allRootsScoped = true;
      for (let i = 0; i < index.roots.length; i++) {
        const root = index.roots[i];
        if (!index.topologyRoots.has(root)) continue;
        const pos = index.rowPos.get(root);
        addFastRow(rootsByOwner, scopes[pos], root);
      }
      return;
    }
    index.scopesBuilt = true;
    index.allRootsScoped = includeAllRoots;
    const scopesByRoute = singleRoute ? null : new Map();
    const previousByRoute = new Map();
    for (let position = 0; position < byPosition.length; position += 1) {
      const row = byPosition[position];
      if (!row) continue;
      const route = singleRoute ? onlyRoute : (routes[position] || '');
      const key = rowKey(row);
      const root = isTemplateKeyFast(key);
      const scope = ownerScope(key, root);
      let scopedKey = scope;
      if (!singleRoute && route) {
        let keys = scopesByRoute.get(route);
        if (!keys) scopesByRoute.set(route, keys = new Map());
        scopedKey = keys.get(scope);
        if (scopedKey === undefined) keys.set(scope, scopedKey = compositeKey(route, scope));
      }
      scopes[position] = scopedKey;
      addFastRow(byOwner, scopedKey, row);
      if (root && (includeAllRoots || !index.topologyRoots.has(row))) addFastRow(rootsByOwner, scopedKey, row);
      const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw || row.rowContext);
      if (!root && typeof row.original === 'string' && row.original.indexOf('⟦') >= 0) {
        const sourceLine = contextLine(raw);
        if (sourceLine) {
          const source = route ? compositeKey(route, sourceLine) : sourceLine;
          index.tokenGroups.set(row, source);
          addFastRow(index.bySource, source, row);
        }
      }
      if (root) {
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
    }
  }

  function indexRows(rows, file = '') {
    const len = rows.length;
    let byPosition = file ? new Array(len) : rows;
    let copiedPos = Boolean(file);
    let rowPosMap = null;
    let posSmall = null;
    let posMisses = 0;
    const byKey = new Map();
    const keylessByOccurrence = new Map();
    const buildRowPosMap = () => {
      if (rowPosMap) return rowPosMap;
      rowPosMap = new Map();
      for (let i = 0; i < byPosition.length; i++) {
        const r = byPosition[i];
        if (r) rowPosMap.set(r, i);
      }
      return rowPosMap;
    };
    const index = {
      rows, byKey, _byKey: byKey, _byRouteAndKey: null,
      keylessByOccurrence, _keylessByOccurrence: keylessByOccurrence, _keysBuilt: true,
      singleRoute: true, onlyRoute: '',
      byOwner: new Map(),
      rowPos: {
        has(row) {
          if (!row || typeof row !== 'object') return false;
          const ri = row.__rowIndex;
          if (typeof ri === 'number' && byPosition[ri] === row) return true;
          if (rowPosMap) return rowPosMap.has(row);
          const k = rowKey(row);
          if (k) {
            const hit = byKey.get(k);
            return hit === row || (Array.isArray(hit) && hit.indexOf(row) >= 0);
          }
          if (posSmall && posSmall.has(row)) return true;
          if (posMisses >= 16) return buildRowPosMap().has(row);
          posMisses += 1;
          const p = byPosition.indexOf(row);
          if (p >= 0) {
            (posSmall || (posSmall = new Map())).set(row, p);
            return true;
          }
          return false;
        },
        get(row) {
          if (!row || typeof row !== 'object') return undefined;
          const ri = row.__rowIndex;
          if (typeof ri === 'number' && byPosition[ri] === row) return ri;
          if (rowPosMap) return rowPosMap.get(row);
          if (posSmall && posSmall.has(row)) return posSmall.get(row);
          const k = rowKey(row);
          if (k) {
            const hit = byKey.get(k);
            if (hit !== row && (!Array.isArray(hit) || hit.indexOf(row) < 0)) return undefined;
          }
          if (posMisses >= 16) return buildRowPosMap().get(row);
          posMisses += 1;
          const p = byPosition.indexOf(row);
          if (p >= 0) {
            (posSmall || (posSmall = new Map())).set(row, p);
            return p;
          }
          return undefined;
        },
      },
      rootsByOwner: new Map(), bySource: new Map(), anchors: new Map(), compactRows: new Map(),
      compactRoots: new Map(), compactTokens: new WeakMap(),
      topologyRoots: new Set(), topologyOwners: new Map(),
      roots: [], nonTopoRoots: [], scopesBuilt: false, allRootsScoped: false,
      _topoLinkedAll: false, _linkedBlocks: new Set(), _topoBuckets: null,
      _hasTopoCandidate: false, _hasNonTopoPrefixRoot: false, _hasS1LocRoots: false,
      _anchorsBuilt: false, _anchorCandidates: [],
      _claimsBuilt: false, _groupsBuilt: false, _exactCompactOwners: null, _compactGroups: null,
      _addresses: null, _byPath: null, _rootsSingle: null, _rootsMulti: null,
      _membersByRoot: null, _ownersByMember: null,
      byPosition, scopes: null, routes: null, runs: new WeakMap(),
      tokenGroups: new WeakMap(), rendered: new WeakMap(), versions: new WeakMap(), valid: true, count: 0, version: 0,
      invalidate() { index.valid = false; },
      get byId() {
        const map = new Map();
        for (let i = 0; i < byPosition.length; i++) {
          const row = byPosition[i];
          if (!row) continue;
          const id = row.id ?? row.stringId ?? row.string_id ?? row.rowId;
          if (id != null) addFastRow(map, typeof id === 'number' ? String(id) : String(id).trim(), row);
        }
        Object.defineProperty(index, 'byId', { value: map, writable: true, enumerable: true, configurable: true });
        return map;
      },
      get exactCompactOwners() { return ensureCompactClaims(index); },
      get compactGroups() { return ensureCompactGroups(index); },
    };
    let routeCache = null;
    const fileRoute = file ? canonicalLogicalRoute(file) : '';
    const roots = index.roots;
    const anchorCandidates = index._anchorCandidates;
    let byRouteAndKey = null;
    let routeState = 0; // 0 = none, 1 = single, 2 = multi
    let onlyRoute = '';
    let lastRouteVal = undefined;
    let lastRoute = '';
    let count = 0;
    let hasTopoCandidate = false;
    let hasNonTopoPrefixRoot = false;
    let hasS1LocRoots = false;
    for (let position = 0; position < len; position += 1) {
      const rawRow = rows[position];
      let row;
      if (rawRow && typeof rawRow === 'object') {
        row = rawRow;
      } else {
        if (!copiedPos) { byPosition = rows.slice(); copiedPos = true; index.byPosition = byPosition; }
        row = { original: text(rawRow) };
        byPosition[position] = row;
      }
      let route = '';
      if (!file && row.logicalRoute && row.logicalRoute === lastRouteVal) {
        route = lastRoute;
      } else {
        let routeValue;
        if (file) {
          const physical = row.__file || row.relative_path || row.relativePath || row.path || (row.file ? rowFile(row) : '');
          if (physical && fileRoute !== canonicalLogicalRoute(physical)) continue;
          routeValue = row.logicalRoute || physical || file || row.fileId || row.file_id || row.__fileId;
          byPosition[position] = row;
        } else {
          routeValue = row.logicalRoute || row.__file || row.relative_path || row.relativePath || row.path
            || (row.file ? rowFile(row) : '') || row.fileId || row.file_id || row.__fileId;
        }
        if (routeValue) {
          if (routeValue === lastRouteVal) {
            route = lastRoute;
          } else {
            if (!routeCache) routeCache = new Map();
            route = routeCache.get(routeValue);
            if (route === undefined) routeCache.set(routeValue, route = canonicalLogicalRoute(routeValue));
            lastRouteVal = routeValue;
            lastRoute = route;
          }
        }
      }
      if (routeState === 0) {
        onlyRoute = route;
        routeState = 1;
      } else if (routeState === 1 && route !== onlyRoute) {
        routeState = 2;
        index.singleRoute = false;
        const routesArr = index.routes = new Array(len);
        byRouteAndKey = index._byRouteAndKey = new Map();
        const firstMap = new Map();
        byRouteAndKey.set(onlyRoute, firstMap);
        for (let prev = 0; prev < position; prev++) {
          const prevRow = byPosition[prev];
          if (!prevRow) continue;
          routesArr[prev] = onlyRoute;
          const prevKey = rowKey(prevRow);
          if (prevKey) addFastRow(firstMap, prevKey, prevRow);
        }
        routesArr[position] = route;
      } else if (routeState === 2) {
        index.routes[position] = route;
      }
      const rawKey = row.key;
      const key = typeof rawKey === 'string' ? trimAsciiFast(rawKey) : (rawKey == null ? '' : text(rawKey).trim());
      if (key) {
        const existing = byKey.get(key);
        if (existing === undefined) byKey.set(key, row);
        else if (Array.isArray(existing)) existing.push(row);
        else byKey.set(key, [existing, row]);
        if (routeState === 2) addRouteRow(false, null, byRouteAndKey, route, key, row);
        const klen = key.length;
        if (klen >= 8 && key.charCodeAt(klen - 1) === 95 && key.charCodeAt(klen - 2) === 95
          && (key.endsWith('.__body_template__') || key.endsWith('.__template__') || TEMPLATE_SUFFIX_RE.test(key))) {
          roots.push(row);
          if (isTopoPrefix(key)) {
            hasTopoCandidate = true;
            if (!hasS1LocRoots && (key.startsWith('s1.stitches.') || key.startsWith('Sorcery1.Sorcery1_Localization.'))) {
              hasS1LocRoots = true;
            }
          } else {
            hasNonTopoPrefixRoot = true;
          }
          const ctx = row.context;
          if (typeof ctx === 'string') {
            if (ctx.indexOf('Template slot sources:') >= 0) anchorCandidates.push(row);
          } else if (ctx != null || row.rowContext != null) {
            anchorCandidates.push(row);
          }
        }
      } else {
        const occurrence = rowIndex(row);
        if (occurrence !== null) addFastRow(keylessByOccurrence, occurrence, row);
      }
      count += 1;
    }
    index.byPosition = byPosition;
    index.onlyRoute = onlyRoute;
    index.count = count;
    index._hasTopoCandidate = hasTopoCandidate;
    index._hasNonTopoPrefixRoot = hasNonTopoPrefixRoot;
    index._hasS1LocRoots = hasS1LocRoots;
    if (!anchorCandidates.length) index._anchorsBuilt = true;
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
      (index.singleRoute ? index.onlyRoute : (index.routes[index.rowPos.get(candidate)] || '')) === route
      && candidate.original === reference.original);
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
      const slots = metadata.templateSlotSources;
      if (slots.length) {
        ensureOwnerScopes(index, true);
        for (const candidate of fastRows(index.byOwner, index.scopes[index.rowPos.get(row)])) {
          const pointer = parseRowContext(candidate).sourcePointer;
          if (pointer && slots.some(slot => pointer === slot.source_pointer
            || pointer.startsWith(slot.source_pointer + '/'))) rows.add(candidate);
        }
      }
    }
    if (metadata.sourcePointer) {
      ensureAnchors(index);
      if (index.anchors.size) {
        for (let pointer = metadata.sourcePointer; pointer; pointer = pointer.slice(0, pointer.lastIndexOf('/'))) {
          for (const owner of fastRows(index.anchors, compositeKey(route, pointer))) rows.add(owner);
        }
      }
    }
  }

  function sentenceScope(index, selected) {
    const own = parseRowContext(selected);
    const exact = own.sourcePointer || Array.isArray(own.templateMembers) || Array.isArray(own.templateOwners);
    const selRaw = own.raw || '';
    const selKey = rowKey(selected);
    if (!exact && !index._groupsBuilt && !index._claimsBuilt && !isTemplateKeyFast(selKey)
      && selRaw && selRaw.indexOf('所属模板') < 0 && selRaw.indexOf('所属槽位') < 0
      && !(typeof selected.original === 'string' && selected.original.indexOf('⟦') >= 0)) {
      if (!index.roots.length) return [selected];
      if (!index._hasNonTopoPrefixRoot && !selKey.startsWith('Sorcery')
        && !(index._hasS1LocRoots && selKey.charCodeAt(0) === 76 && selKey.charCodeAt(1) >= 48 && selKey.charCodeAt(1) <= 57)) {
        const block = topoBlockOf(selKey);
        const bucket = ensureTopoBuckets(index).get(block);
        if (!bucket || !bucket.length) return [selected];
      }
    }
    const route = index.singleRoute ? index.onlyRoute : (index.routes[index.rowPos.get(selected)] || '');
    if (!exact && !index._topoLinkedAll) ensureAllTopologyLinked(index);
    const needCompact = index._groupsBuilt || index._claimsBuilt || index.topologyRoots.has(selected)
      || index.topologyOwners.has(selected) || selRaw.indexOf('所属模板') >= 0 || selRaw.indexOf('所属槽位') >= 0
      || (!exact && index._addresses?.size > 0);
    const compact = needCompact ? index.compactGroups.get(selected) : null;
    const rows = new Set(compact || [selected]);
    const add = candidates => candidates?.forEach(row => {
      if (!needCompact || !index.compactGroups.has(row)) rows.add(row);
    });
    if (!compact && !exact) {
      if (index.nonTopoRoots.length) {
        ensureOwnerScopes(index, false);
        const scope = index.scopes[index.rowPos.get(selected)];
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
      }
      add(fastRows(index.bySource, index.tokenGroups.get(selected)));
      add(index.runs.get(selected));
      const root = index.compactRows.size ? compactOwner(index, selected) : null;
      if (root) rows.add(root);
    }
    for (const row of rows) {
      if (needCompact || index._groupsBuilt || index.topologyRoots.has(row) || index.topologyOwners.has(row)) {
        for (const member of index.compactGroups.get(row) || []) rows.add(member);
      }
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
    const owners = index._claimsBuilt ? index.exactCompactOwners.get(row) : null;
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

  function applyFixedGaps(body, template, fixedRows) {
    if (!fixedRows.length) return template;
    const members = fixedRows.filter(row => rowUsesTranslation(row) && !countTokens(rowTranslation(row)));
    if (!members.length) return template;
    const source = rowOriginal(body);
    const tokens = tokenList(source);
    const targetTokens = tokenList(template);
    const parts = template.split(TOKEN_RE);
    const fixed = source.split(TOKEN_RE);
    for (const row of members) {
      const orig = rowOriginal(row);
      if (!orig) continue;
      const position = fixed.findIndex(part => part.trim() === orig);
      if (position < 0) continue;
      const gap = position ? targetTokens.indexOf(tokens[position - 1]) + 1 : 0;
      if ((position && !gap) || tokens[position] !== targetTokens[gap]
        || parts[gap].trim() !== orig) continue;
      parts[gap] = normalizeTargetText(row);
    }
    return parts.map((part, i) => part + (targetTokens[i] || '')).join('');
  }

  function uniqueTopoOwner(topoRoots, raw) {
    if (!raw) return null;
    if (!Array.isArray(raw)) return topoRoots.has(raw) ? raw : null;
    let hit = null, count = 0;
    for (let i = 0; i < raw.length; i++) {
      if (topoRoots.has(raw[i])) { hit = raw[i]; if (++count > 1) return null; }
    }
    return hit;
  }

  const sentenceMeta = new WeakMap();

  function findTopologyRoot(index, row) {
    if (!topology || !index._hasTopoCandidate) return null;
    const topoRoots = index.topologyRoots;
    let candidate = topoRoots.has(row) ? row : uniqueTopoOwner(topoRoots, index.topologyOwners.get(row));
    if (!candidate) {
      const key = rowKey(row);
      if (!index._topoLinkedAll) {
        const block = topoBlockOf(key);
        ensureTopoBlock(index, block);
        candidate = topoRoots.has(row) ? row : uniqueTopoOwner(topoRoots, index.topologyOwners.get(row));
      }
      if (!candidate) {
        const raw = typeof row.context === 'string' ? row.context : text(row.context?.raw || row.rowContext);
        const hasLabel = raw.indexOf('所属模板') >= 0;
        if (hasLabel && !index._topoLinkedAll) {
          const labels = extractOwnerLabels(raw);
          for (let i = 0; i < labels.length; i++) {
            const ref = compactOwnerReference(labels[i]);
            const refKey = ref ? ref.key : labels[i];
            if (refKey && isTopoPrefix(refKey)) ensureTopoBlock(index, topoBlockOf(refKey));
          }
          candidate = uniqueTopoOwner(topoRoots, index.topologyOwners.get(row));
        }
        if (!candidate && !index._topoLinkedAll && index._hasS1LocRoots
          && key.charCodeAt(0) === 76 && key.charCodeAt(1) >= 48 && key.charCodeAt(1) <= 57) {
          ensureAllTopologyLinked(index);
          candidate = uniqueTopoOwner(topoRoots, index.topologyOwners.get(row));
        }
        if (!candidate && (index._claimsBuilt || hasLabel)) {
          const claimed = index.exactCompactOwners.get(row);
          if (claimed) {
            let hit = null, count = 0;
            for (const o of claimed) if (topoRoots.has(o)) { hit = o; if (++count > 1) { hit = null; break; } }
            candidate = hit;
          }
        }
      }
    }
    if (!candidate) return null;
    if (!index._topoLinkedAll) ensureTopoBlock(index, topoBlockOf(rowKey(candidate)));
    let seen = null;
    for (;;) {
      const parent = uniqueTopoOwner(topoRoots, index.topologyOwners.get(candidate));
      if (!parent || parent === candidate) break;
      if (!seen) seen = new Set([candidate]);
      if (seen.has(parent)) break;
      seen.add(parent);
      candidate = parent;
    }
    return candidate;
  }

  function rowHasMultiOwnerClaimFor(index, route, origR, ownerOrig, ownerKey) {
    if (index._claimsBuilt) {
      const claimed = index.exactCompactOwners.get(origR);
      return Boolean(claimed && claimed.size > 1 && claimed.has(ownerOrig));
    }
    const raw = typeof origR.context === 'string' ? origR.context : '';
    const labels = extractOwnerLabels(raw);
    if (!labels.length) return false;
    const foundOwners = new Set();
    const topoOwned = index.topologyOwners.get(origR);
    if (topoOwned) {
      if (Array.isArray(topoOwned)) {
        for (let i = 0; i < topoOwned.length; i++) foundOwners.add(topoOwned[i]);
      } else foundOwners.add(topoOwned);
    }
    let matchedOwner = foundOwners.has(ownerOrig);
    for (let i = 0; i < labels.length; i++) {
      const label = labels[i];
      const ref = compactOwnerReference(label);
      if (ref) {
        if (!ref.route || (route && route !== ref.route && !route.endsWith('/' + ref.route) && !/^\d+$/.test(route))) continue;
        const found = lookupByRouteKey(index, route, ref.key);
        const list = Array.isArray(found) ? found : found ? [found] : EMPTY_ROWS;
        let hit = null, count = 0;
        for (let j = 0; j < list.length; j++) {
          const r = list[j];
          if (!isTemplateRow(r) || r === origR) continue;
          if (ref.original !== null) {
            const origStr = rowOriginal(r);
            const dec = sourceKey(origStr.indexOf('&') >= 0 ? decodeHtmlEntities(origStr) : origStr);
            if (dec !== ref.original) continue;
          }
          hit = r; count++;
        }
        if (count === 1) {
          foundOwners.add(hit);
          if (hit === ownerOrig) matchedOwner = true;
        }
      } else if (label === ownerKey) {
        const found = lookupByRouteKey(index, route, label);
        if (found && !Array.isArray(found) && isTemplateRow(found) && found !== origR) {
          foundOwners.add(found);
          if (found === ownerOrig) matchedOwner = true;
        }
      } else {
        const claimed = index.exactCompactOwners.get(origR);
        return Boolean(claimed && claimed.size > 1 && claimed.has(ownerOrig));
      }
    }
    return matchedOwner && foundOwners.size > 1;
  }

  const rowOwnerHintCache = new WeakMap();

  function getRowOwnerHint(origR) {
    const raw = typeof origR?.context === 'string' ? origR.context : '';
    if (!raw) return '';
    const cached = rowOwnerHintCache.get(origR);
    if (cached && cached.raw === raw) return cached.hint;
    let hint = '';
    const pos = raw.indexOf('所属模板');
    if (pos >= 0 && raw.indexOf('__') >= 0) {
      if (raw.indexOf('所属模板', pos + 4) >= 0) {
        hint = '\u0000MULTI';
      } else {
        let end = raw.indexOf('\n', pos + 4);
        if (end < 0) end = raw.length;
        if (end > pos && raw.charCodeAt(end - 1) === 13) end--;
        const sep = raw.indexOf('::', pos + 4);
        if (sep >= 0 && sep < end) {
          const keyStart = sep + 2;
          const sep2 = raw.indexOf('::', keyStart);
          const keyEnd = sep2 >= 0 && sep2 < end ? sep2 : end;
          hint = trimAsciiFast(raw.slice(keyStart, keyEnd));
        } else {
          let colon = pos + 4;
          while (colon < end && (raw.charCodeAt(colon) === 32 || raw.charCodeAt(colon) === 9)) colon++;
          const ch = raw.charCodeAt(colon);
          if (ch === 58 || ch === 65306) {
            const label = trimTextFast(raw.slice(colon + 1, end));
            hint = label.indexOf('__') >= 0 ? label : '';
          } else {
            hint = '\u0000MULTI';
          }
        }
      }
    }
    rowOwnerHintCache.set(origR, { raw, hint });
    return hint;
  }

  function reconstructFromTopology(index, row) {
    if (!topology || !index._hasTopoCandidate) return null;
    const rootRow = findTopologyRoot(index, row);
    if (!rootRow) return null;
    if (!index._keysBuilt) ensureKeyIndex(index);
    const route = index.singleRoute ? index.onlyRoute : (index.routes[index.rowPos.get(rootRow)] || '');
    const routeKeyMap = index.singleRoute ? index._byKey : index._byRouteAndKey.get(route);
    if (!routeKeyMap) return null;
    const byPosition = index.byPosition;
    const originals = new Map();
    const views = new Map();
    const leafEvalSrc = new Map();
    const leafEvalTgt = new Map();
    let allPosMatchIdx = true;
    const getView = (member, withContext = false) => {
      let view = views.get(member);
      if (!view) {
        const ri = member.__rowIndex;
        let resolvedIdx;
        if (typeof ri === 'number' && byPosition[ri] === member) {
          resolvedIdx = ri;
        } else {
          resolvedIdx = ri !== undefined ? ri : (rowIndex(member) ?? index.rowPos.get(member));
          allPosMatchIdx = false;
        }
        view = { ...member, __rowIndex: resolvedIdx };
        if (withContext) view.__ptContext = parseRowContext(member);
        views.set(member, view);
        originals.set(view, member);
      } else if (withContext && !view.__ptContext) {
        view.__ptContext = parseRowContext(member);
      }
      return view;
    };
    const lookupRow = (key, ownerRow, withContext = false) => {
      const found = routeKeyMap.get(key);
      if (!found) return null;
      if (!Array.isArray(found)) return getView(found, withContext);
      if (ownerRow) {
        let hit = null, count = 0;
        for (let i = 0; i < found.length; i++) {
          if (index.exactCompactOwners.get(found[i])?.has(ownerRow)) { hit = found[i]; count++; }
        }
        if (count === 1) return getView(hit, withContext);
      }
      return null;
    };
    const fallback = { used: false, targetTemplate: false, leaves: [] };
    const opaqueViews = new Set();
    const builtViews = new Map();
    const topoByView = new Map();
    const ancestorClaimsByView = new Map();
    const activeViews = new Set();
    const issueCandidates = [];

    // Scalar return registers for zero-allocation evalAst recursion.
    let evSrc = '', evTgt = '', evFixed = false;

    const evalAst = (node, ownerOrig, ownerKey, wholeBranch, bracePath, acc, missingSeen) => {
      if (node == null) { evSrc = ''; evTgt = ''; evFixed = false; return; }
      if (typeof node === 'string') {
        const leaf = lookupRow(node, ownerOrig, false);
        if (!leaf) { evSrc = ''; evTgt = ''; evFixed = false; return; }
        if (!acc.rowSet.has(leaf)) {
          acc.rowSet.add(leaf);
          acc.rows.push(leaf);
          const origLeaf = originals.get(leaf);
          const hint = getRowOwnerHint(origLeaf);
          if (hint && hint !== ownerKey) {
            if (!acc.ancestorClaims) acc.ancestorClaims = [];
            acc.ancestorClaims.push(leaf);
          }
        }
        let tgt = leafEvalTgt.get(leaf);
        if (tgt !== undefined) {
          evSrc = leafEvalSrc.get(leaf);
          evTgt = tgt;
          evFixed = false;
          return;
        }
        const rawOrig = typeof leaf.original === 'string' ? leaf.original : text(leaf.original ?? leaf.source);
        const supplied = typeof leaf.translation === 'string' ? leaf.translation
          : (typeof leaf.translated === 'string' ? leaf.translated : null);
        const rawStage = Number(leaf.stage ?? 0);
        const stage = rawStage === 0 && supplied === ' ' ? 1 : rawStage;
        if (typeof supplied === 'string' && stage > 0) {
          tgt = isOnlyDeleteWhitespace(supplied) ? '' : supplied;
        } else if (typeof supplied === 'string' && stage === 0) {
          const draft = trimDraftEdges(supplied);
          if (draft !== '' && draft !== trimDraftEdges(rawOrig)) {
            tgt = supplied;
          } else {
            const trimmedOrig = trimTextFast(rawOrig);
            if (trimmedOrig) { fallback.leaves.push(trimmedOrig); fallback.used = true; }
            tgt = rawOrig;
          }
        } else {
          if (stage >= 0) {
            const trimmedOrig = trimTextFast(rawOrig);
            if (trimmedOrig) { fallback.leaves.push(trimmedOrig); fallback.used = true; }
          }
          tgt = rawOrig;
        }
        leafEvalSrc.set(leaf, rawOrig);
        leafEvalTgt.set(leaf, tgt);
        evSrc = rawOrig;
        evTgt = tgt;
        evFixed = false;
        return;
      }
      const tag = node[0];
      if (tag === '$') { evSrc = node[1]; evTgt = node[1]; evFixed = false; return; }
      if (tag === 'G') {
        const label = '[' + node[1] + ']';
        evSrc = label; evTgt = label; evFixed = true; return;
      }
      if (tag === 'B') {
        acc.hasOpaque = true;
        const call = '{BuildingBlock:' + node[1] + '}';
        evSrc = call; evTgt = call; evFixed = false; return;
      }
      if (tag === 'F') {
        const call = node[1] + (node[2] ? '(…)' : '()');
        evSrc = call; evTgt = call; evFixed = false; return;
      }
      if (tag === 'T') {
        const child = lookupRow(node[1], ownerOrig, true);
        if (!child) {
          const missingTopo = topology.get(node[1]);
          if (missingTopo && missingTopo.slots.length === 1 && (!missingSeen || !missingSeen.has(node[1]))) {
            const nextMissing = missingSeen ? new Set(missingSeen) : new Set();
            nextMissing.add(node[1]);
            evalAst(missingTopo.slots[0].ast, ownerOrig, ownerKey, wholeBranch, bracePath, acc, nextMissing);
            return;
          }
          evSrc = ''; evTgt = ''; evFixed = false; return;
        }
        if (activeViews.has(child)) { evSrc = ''; evTgt = ''; evFixed = false; return; }
        if (!acc.childSet.has(child)) { acc.childSet.add(child); acc.childBodies.push(child); }
        if (wholeBranch && bracePath) {
          const pathCopy = bracePath.slice();
          acc.childBodyPaths.set(child, pathCopy);
          acc.childTargetBodyPaths.set(child, pathCopy);
        }
        const childView = buildTemplateView(child, false);
        if (childView) {
          if (opaqueViews.has(childView)) acc.hasOpaque = true;
          if (!acc.childViewSet.has(childView)) {
            acc.childViewSet.add(childView);
            acc.childViews.push(childView);
            acc.childBindings.set(childView.row, childView);
          }
          const cClaims = ancestorClaimsByView.get(childView);
          if (cClaims) {
            for (let k = 0; k < cClaims.length; k++) {
              const r = cClaims[k];
              if (!acc.ancestorClaims) acc.ancestorClaims = [];
              acc.ancestorClaims.push(r);
              if (acc.rowSet.has(r) || isTemplateRow(r)) continue;
              const origR = originals.get(r);
              const hint = getRowOwnerHint(origR);
              if ((hint === ownerKey || (hint === '\u0000MULTI' && origR.context.indexOf(ownerKey) >= 0))
                && rowHasMultiOwnerClaimFor(index, route, origR, ownerOrig, ownerKey)) {
                acc.rowSet.add(r);
                acc.rows.push(r);
              }
            }
          }
          evSrc = childView.englishComplete;
          evTgt = childView.chineseComplete;
          evFixed = false;
          return;
        }
        evSrc = ''; evTgt = ''; evFixed = false; return;
      }
      if (tag === 'S') {
        let src = '', tgt = '';
        let childIdx = 0, inText = false;
        for (let i = 1; i < node.length; i++) {
          const item = node[i];
          const isChoice = Array.isArray(item) && (item[0] === '?' || ((item[0] === 'C' || item[0] === 'R' || item[0] === 'Q') && item.length >= 3));
          if (isChoice) {
            if (inText) { childIdx += 1; inText = false; }
            if (bracePath) bracePath.push('children', childIdx);
            evalAst(item, ownerOrig, ownerKey, false, bracePath, acc, missingSeen);
            if (bracePath) bracePath.length -= 2;
            src += evSrc; tgt += evTgt;
            childIdx += 1;
          } else {
            evalAst(item, ownerOrig, ownerKey, false, bracePath, acc, missingSeen);
            src += evSrc; tgt += evTgt;
            if (evSrc || evTgt) inText = true;
          }
        }
        evSrc = src; evTgt = tgt; evFixed = false; return;
      }
      if (tag === '?') {
        const pushedChoice = Boolean(bracePath && wholeBranch);
        if (pushedChoice) bracePath.push('children', 0);
        if (bracePath) bracePath.push('options', 0);
        evalAst(node[1], ownerOrig, ownerKey, true, bracePath, acc, missingSeen);
        const s0 = evSrc, t0 = evTgt;
        if (bracePath) bracePath[bracePath.length - 1] = 1;
        if (node.length === 3) {
          evalAst(node[2], ownerOrig, ownerKey, true, bracePath, acc, missingSeen);
        } else {
          evSrc = ''; evTgt = '';
        }
        if (bracePath) bracePath.length -= (pushedChoice ? 4 : 2);
        evSrc = '{' + s0 + '|' + evSrc + '}';
        evTgt = '{' + t0 + '|' + evTgt + '}';
        evFixed = false;
        return;
      }
      if (tag === 'C' || tag === 'R' || tag === 'Q') {
        const armCount = node.length - 1;
        if (armCount === 1) {
          evalAst(node[1], ownerOrig, ownerKey, false, bracePath, acc, missingSeen);
          evSrc = '{' + evSrc + '}';
          evTgt = '{' + evTgt + '}';
          evFixed = false;
          return;
        }
        const pushedChoice = Boolean(bracePath && wholeBranch);
        if (pushedChoice) bracePath.push('children', 0);
        let src = '{', tgt = '{';
        for (let j = 0; j < armCount; j++) {
          if (bracePath) bracePath.push('options', j);
          evalAst(node[j + 1], ownerOrig, ownerKey, true, bracePath, acc, missingSeen);
          if (bracePath) bracePath.length -= 2;
          if (j > 0) { src += '|'; tgt += '|'; }
          src += evSrc; tgt += evTgt;
        }
        if (pushedChoice) bracePath.length -= 2;
        evSrc = src + '}';
        evTgt = tgt + '}';
        evFixed = false;
        return;
      }
      evSrc = ''; evTgt = ''; evFixed = false;
    };

    const opaqueSrcCache = new Map();
    const opaqueTgtCache = new Map();

    const evalOpaqueAst = (node, ownerOrig, wholeBranch, target, missingSeen) => {
      if (node == null) return '';
      if (typeof node === 'string') {
        const leaf = lookupRow(node, ownerOrig, false);
        if (!leaf) return '';
        return target ? (leafEvalTgt.get(leaf) ?? '') : (leafEvalSrc.get(leaf) ?? '');
      }
      const tag = node[0];
      if (tag === '$') return node[1];
      if (tag === 'G') return '[' + node[1] + ']';
      if (tag === 'B') return '{BuildingBlock:' + node[1] + '}';
      if (tag === 'F') return node[1] + (node[2] ? '(…)' : '()');
      if (tag === 'T') {
        const child = lookupRow(node[1], ownerOrig, true);
        if (!child) {
          const missingTopo = topology.get(node[1]);
          if (missingTopo && missingTopo.slots.length === 1 && (!missingSeen || !missingSeen.has(node[1]))) {
            const nextMissing = missingSeen ? new Set(missingSeen) : new Set();
            nextMissing.add(node[1]);
            return evalOpaqueAst(missingTopo.slots[0].ast, ownerOrig, wholeBranch, target, nextMissing);
          }
          return '';
        }
        const childView = builtViews.get(child);
        if (!childView) return '';
        if (wholeBranch) {
          const nested = renderTopoOpaque(childView, target);
          if (nested !== null) return nested;
        }
        return target ? childView.chineseComplete : childView.englishComplete;
      }
      if (tag === 'S') {
        let out = '';
        for (let i = 1; i < node.length; i++) out += evalOpaqueAst(node[i], ownerOrig, false, target, missingSeen);
        return out;
      }
      if (tag === '?') {
        const a0 = evalOpaqueAst(node[1], ownerOrig, true, target, missingSeen);
        const a1 = node.length === 3 ? evalOpaqueAst(node[2], ownerOrig, true, target, missingSeen) : '';
        return '{' + a0 + '|' + a1 + '}';
      }
      if (tag === 'C' || tag === 'R' || tag === 'Q') {
        if (node.length === 2) return '{' + evalOpaqueAst(node[1], ownerOrig, false, target, missingSeen) + '}';
        let out = '{';
        for (let j = 1; j < node.length; j++) {
          if (j > 1) out += '|';
          out += evalOpaqueAst(node[j], ownerOrig, true, target, missingSeen);
        }
        return out + '}';
      }
      return '';
    };

    const renderTopoOpaque = (viewObj, target) => {
      const cache = target ? opaqueTgtCache : opaqueSrcCache;
      if (cache.has(viewObj)) return cache.get(viewObj);
      if (target && approvedEmpty(viewObj.row)) { cache.set(viewObj, ''); return ''; }
      const bindingsList = viewObj.slotBindings;
      const bindings = new Map();
      for (let i = 0; i < bindingsList.length; i++) bindings.set(bindingsList[i].token, bindingsList[i]);
      const valid = (candidate, omissions = false) => {
        if (!candidate) return false;
        const toks = tokenList(candidate);
        const tlen = toks.length;
        if (!omissions && tlen !== bindings.size) return false;
        for (let i = 0; i < tlen; i++) {
          const tok = toks[i];
          if (!bindings.has(tok)) return false;
          for (let j = 0; j < i; j++) if (toks[j] === tok) return false;
        }
        return true;
      };
      let source = safeSourceExpression(viewObj.context?.sourceExpression);
      if (!valid(source)) {
        source = safeSourceExpression(viewObj.sourceTemplate);
        if (!valid(source)) {
          source = safeSourceExpression(viewObj.row?.original);
          if (!valid(source)) { cache.set(viewObj, null); return null; }
        }
      }
      let template = source;
      if (target) {
        const omit = effectiveStage(viewObj.row) > 0;
        if (valid(viewObj.displayTemplate, omit)) template = viewObj.displayTemplate;
        else if (valid(viewObj.targetTemplate, omit)) template = viewObj.targetTemplate;
        else if (valid(viewObj.templateTranslation, omit)) template = viewObj.templateTranslation;
      }
      const topoEntry = topoByView.get(viewObj);
      const ownerOrig = originals.get(viewObj.row);
      const rendered = replaceTokenIdentity(template, (() => {
        const values = Object.create(null);
        for (let i = 0; i < bindingsList.length; i++) {
          const b = bindingsList[i];
          const srcTrim = trimTextFast(b.sourceExpression);
          if (srcTrim === b.token || opaqueCall.test(srcTrim)) {
            values[b.token] = b.token;
            continue;
          }
          const expr = target ? b.targetExpression : b.sourceExpression;
          if (!expr || trimTextFast(expr) === '∅') {
            values[b.token] = '';
            continue;
          }
          if (expr.indexOf('⟦') >= 0) {
            const fallbackAst = renderOpaqueTemplate(viewObj, target);
            const fallbackStr = fallbackAst ? serializeBraceExpr(fallbackAst) : null;
            cache.set(viewObj, fallbackStr);
            return null;
          }
          if (b.childBodyPaths && b.childBodyPaths.size > 0 && topoEntry) {
            values[b.token] = evalOpaqueAst(topoEntry.slots[b.sourceIndex].ast, ownerOrig, true, target, null);
          } else {
            values[b.token] = expr;
          }
        }
        return values;
      })() || {});
      if (cache.has(viewObj)) return cache.get(viewObj);
      cache.set(viewObj, rendered);
      return rendered;
    };

    const buildTemplateView = (bodyView, isRoot) => {
      if (builtViews.has(bodyView)) return builtViews.get(bodyView);
      if (activeViews.has(bodyView)) return null;
      const bodyKey = rowKey(bodyView);
      const topoEntry = topology.get(bodyKey);
      if (!topoEntry) return null;
      activeViews.add(bodyView);
      const ownerOrig = originals.get(bodyView);
      const context = bodyView.__ptContext || parseRowContext(ownerOrig);
      const rawOrig = typeof bodyView.original === 'string' ? bodyView.original : text(bodyView.original ?? bodyView.source);
      const sourceTemplate = trimTextFast(rawOrig);
      const tokens = tokenList(sourceTemplate);
      const deleted = approvedEmpty(bodyView);
      const targetTemplate = translatedTemplate(bodyView, true);
      if (!deleted && !targetTemplate && effectiveStage(bodyView) > 0 && rowUsesTranslation(bodyView)) {
        issueCandidates.push(bodyView);
      }
      if (isRoot && !deleted && !targetTemplate) {
        fallback.used = true;
        fallback.targetTemplate = true;
      }
      let authoredHasFixedCjk = -1;
      let authoredTokens = null;
      const hasDynamicCtx = Boolean(context.hasDynamicPlaceholder);
      const fixedKeys = topoEntry.fixed;
      const fixedRows = [];
      let bodyAncestorClaims = null;
      for (let i = 0; i < fixedKeys.length; i++) {
        const f = lookupRow(fixedKeys[i], ownerOrig, false);
        if (f) {
          fixedRows.push(f);
          const hint = getRowOwnerHint(originals.get(f));
          if (hint && hint !== bodyKey) {
            if (!bodyAncestorClaims) bodyAncestorClaims = [];
            bodyAncestorClaims.push(f);
          }
        }
      }
      const slotCount = topoEntry.slots.length;
      const slotBindings = new Array(slotCount);
      const srcValues = Object.create(null);
      const tgtValues = Object.create(null);
      let anyOpaque = false;
      let hasOpaque = false;
      for (let i = 0; i < slotCount; i++) {
        const token = tokens[i];
        const slotSpec = topoEntry.slots[i];
        const bracePath = slotSpec.children.length > 0 ? [] : null;
        const acc = {
          rows: [], rowSet: new Set(),
          childBodies: [], childSet: new Set(),
          childBodyPaths: new Map(), childTargetBodyPaths: new Map(),
          childViews: [], childViewSet: new Set(),
          childBindings: new Map(),
          ancestorClaims: null,
          hasOpaque: false,
        };
        evalAst(slotSpec.ast, ownerOrig, bodyKey, true, bracePath, acc, null);
        if (acc.ancestorClaims) {
          if (!bodyAncestorClaims) bodyAncestorClaims = acc.ancestorClaims;
          else for (let ai = 0; ai < acc.ancestorClaims.length; ai++) bodyAncestorClaims.push(acc.ancestorClaims[ai]);
        }
        const sourceExpression = evSrc;
        let targetExpression = evTgt;
        if (acc.hasOpaque) {
          anyOpaque = true;
          if (!hasOpaque && (opaqueCall.test(trimTextFast(sourceExpression)) || acc.childViews.some(cv => opaqueViews.has(cv)))) {
            hasOpaque = true;
          }
        }
        if (evFixed && targetTemplate) {
          if (authoredHasFixedCjk < 0) {
            authoredHasFixedCjk = hasCjkOutsideTokens(targetTemplate) ? 1 : 0;
            if (authoredHasFixedCjk) authoredTokens = new Set(tokenList(targetTemplate));
          }
          if (authoredHasFixedCjk && !isCanonicalTemplateRow(bodyView) && !authoredTokens.has(token)) {
            targetExpression = '';
          }
        }
        const ctxSlot = hasDynamicCtx ? context.slots?.find(s => s.token === token) : null;
        srcValues[token] = sourceExpression;
        tgtValues[token] = targetExpression;
        slotBindings[i] = {
          token,
          tokenKey: token,
          sourceIndex: i,
          targetIndex: i,
          ownerBody: bodyView,
          sourceExpression,
          sourceKey: sourceKey(sourceExpression),
          targetExpression,
          dynamicPlaceholder: Boolean(ctxSlot?.dynamicPlaceholder),
          rows: acc.rows,
          childBodies: acc.childBodies,
          childBodyPaths: acc.childBodyPaths,
          childTargetBodyPaths: acc.childTargetBodyPaths,
          childViews: acc.childViews,
          childBindings: acc.childBindings,
        };
      }
      const templateTranslation = deleted ? '' : (targetTemplate || sourceTemplate);
      const dispTpl = deleted ? '' : applyFixedGaps(bodyView, templateTranslation, fixedRows);
      if (targetTemplate && slotCount > 1) {
        const targetTokens = tokenList(templateTranslation);
        const targetOrder = new Map();
        for (let i = 0; i < targetTokens.length; i++) targetOrder.set(targetTokens[i], i);
        let reordered = false;
        for (let i = 0; i < slotCount; i++) {
          const b = slotBindings[i];
          const ti = targetOrder.has(b.token) ? targetOrder.get(b.token) : b.sourceIndex;
          if (ti !== i) reordered = true;
          b.targetIndex = ti;
        }
        if (reordered) slotBindings.sort((a, b) => a.targetIndex - b.targetIndex);
      }
      let englishComplete = replaceTokenIdentity(sourceTemplate, srcValues);
      if (rawOrig !== sourceTemplate) {
        englishComplete = (rawOrig.match(/^\s*/)?.[0] || '') + englishComplete + (rawOrig.match(/\s*$/)?.[0] || '');
      }
      let chineseComplete = '';
      if (!deleted) {
        chineseComplete = replaceTokenIdentity(dispTpl, tgtValues);
        const rawTgt = targetTemplate ? text(suppliedTranslation(bodyView) ?? '') : rawOrig;
        if (trimTextFast(rawTgt) !== rawTgt) {
          chineseComplete = (rawTgt.match(/^\s*/)?.[0] || '') + chineseComplete + (rawTgt.match(/\s*$/)?.[0] || '');
        }
      }
      const ownedSet = new Set();
      for (let i = 0; i < slotBindings.length; i++) {
        const b = slotBindings[i];
        const bRows = b.rows;
        for (let j = 0; j < bRows.length; j++) ownedSet.add(bRows[j]);
        const bViews = b.childViews;
        for (let j = 0; j < bViews.length; j++) {
          const cvRows = bViews[j].rows;
          for (let k = 0; k < cvRows.length; k++) ownedSet.add(cvRows[k]);
        }
      }
      for (let i = 0; i < fixedRows.length; i++) ownedSet.add(fixedRows[i]);
      ownedSet.delete(bodyView);
      const claimed = [...ownedSet];
      if (claimed.length > 1) {
        if (allPosMatchIdx) {
          claimed.sort((a, b) => a.__rowIndex - b.__rowIndex);
        } else {
          claimed.sort((a, b) => {
            const oa = originals.get(a), ob = originals.get(b);
            const pa = (oa && typeof oa.__rowIndex === 'number' && byPosition[oa.__rowIndex] === oa) ? oa.__rowIndex : (index.rowPos.get(oa) ?? 0);
            const pb = (ob && typeof ob.__rowIndex === 'number' && byPosition[ob.__rowIndex] === ob) ? ob.__rowIndex : (index.rowPos.get(ob) ?? 0);
            return pa - pb;
          });
        }
      }
      const allRows = new Array(claimed.length + 1);
      allRows[0] = bodyView;
      for (let i = 0; i < claimed.length; i++) allRows[i + 1] = claimed[i];
      const viewObj = isRoot ? {
        kind: 'template',
        displayTemplate: dispTpl,
        sourceTemplate,
        targetTemplate,
        englishComplete,
        chineseComplete,
        fallbackStatus: 'none',
        authorTargetIssues: [],
        fallback,
        source: englishComplete,
        full: englishComplete,
        fullSentence: englishComplete,
        rawCompleteSource: englishComplete,
        translation: chineseComplete,
        translated: chineseComplete,
        templateTranslation,
        slotTemplate: templateTranslation,
        row: bodyView,
        rows: allRows,
        keys: bodyKey ? [bodyKey] : [],
        rowIndexes: [bodyView.__rowIndex],
        context,
        slotBindings,
        __body: true,
        __claimedRows: claimed,
      } : {
        row: bodyView,
        displayTemplate: dispTpl,
        sourceTemplate,
        targetTemplate,
        templateTranslation,
        englishComplete,
        chineseComplete,
        context,
        slotBindings,
        rows: allRows,
      };
      topoByView.set(viewObj, topoEntry);
      if (bodyAncestorClaims) ancestorClaimsByView.set(viewObj, bodyAncestorClaims);
      if (hasOpaque) {
        opaqueViews.add(viewObj);
        if (isRoot || chineseComplete.indexOf('{BuildingBlock:') >= 0) {
          const eng = renderTopoOpaque(viewObj, false);
          const chn = renderTopoOpaque(viewObj, true);
          if (eng !== null && chn !== null) {
            if (isRoot) {
              viewObj.opaqueDisplay = true;
              viewObj.englishComplete = eng;
              viewObj.chineseComplete = chn;
              viewObj.translation = chn;
              viewObj.translated = chn;
            } else {
              viewObj.expandedTarget = chineseComplete;
              viewObj.chineseComplete = chn;
            }
          }
        }
      }
      if (isRoot) {
        const issues = [];
        for (let i = 0; i < issueCandidates.length; i++) {
          const issue = authorTargetIssue(issueCandidates[i]);
          if (issue) issues.push(issue);
        }
        viewObj.authorTargetIssues = issues;
        viewObj.fallbackStatus = issues.length ? 'unresolved-author-target'
          : fallback.targetTemplate ? 'source-template' : fallback.leaves.length ? 'partial-leaves' : 'none';
      }
      activeViews.delete(bodyView);
      builtViews.set(bodyView, viewObj);
      return viewObj;
    };

    const rootView = getView(rootRow, true);
    const sentence = buildTemplateView(rootView, true);
    if (!sentence || !views.has(row)) return null;
    const rowView = views.get(row);
    if (sentence.rows.indexOf(rowView) < 0) return null;
    const slotsByRow = new Map();
    for (let i = 0; i < sentence.slotBindings.length; i++) {
      const b = sentence.slotBindings[i];
      const bRows = b.rows;
      if (!bRows || !bRows.length) continue;
      const entry = { token: b.token, candidates: bRows };
      for (let j = 0; j < bRows.length; j++) {
        const r = bRows[j];
        const prev = slotsByRow.get(r);
        if (!prev) slotsByRow.set(r, [entry]);
        else if (prev[prev.length - 1] !== entry) prev.push(entry);
      }
    }
    sentenceMeta.set(sentence, { views, originals, slotsByRow });
    const owner = originals.get(sentence.row) || row;
    let version = index.versions.get(owner) || 0;
    for (let i = 0; i < sentence.rows.length; i++) {
      const v = index.versions.get(originals.get(sentence.rows[i])) || 0;
      if (v > version) version = v;
    }
    const entry = { sentence, owner, version };
    if (version) index.versions.set(owner, version);
    sentence.version = version;
    for (let i = 0; i < sentence.rows.length; i++) index.rendered.set(originals.get(sentence.rows[i]), entry);
    index.rendered.set(row, entry);
    return sentence;
  }

  function sentenceForRow(index, row) {
    const cached = index.rendered.get(row);
    if (cached && cached.version === (index.versions.get(cached.owner) || 0)) return cached.sentence;
    const fast = topology && index._hasTopoCandidate ? reconstructFromTopology(index, row) : null;
    if (fast) return fast;
    const members = sentenceScope(index, row);
    const originals = new Map();
    const compactOwners = new Map();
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
      const exact = index._claimsBuilt ? index.exactCompactOwners.get(member) : null;
      const root = exact ? null : compactOwner(index, member);
      if (exact || root) compactOwners.set(view, new Set([...(exact || [root])].map(owner => views.get(owner)).filter(Boolean)));
    }
    const active = local[members.indexOf(row)];
    const resolver = local.some(isTemplateRow) ? buildResolverIndex(local, compactOwners) : null;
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
    const prev = typeof active.translation === 'string' ? active.translation : field(active, ['translation', 'translated'], '');
    if (prev === newTranslation) return true;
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
    if (!row || typeof row !== 'object') return '';
    const k = row.key;
    return typeof k === 'string' ? trimAsciiFast(k) : text(k).trim();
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
      if (candidates.length === 1 && candidates[0] === member) return candidates;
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
  const flowModelCache = new WeakMap();
  const noFlowRows = [];

  function stripTokenBrackets(value) {
    if (!value) return '';
    const len = value.length;
    if (len >= 2 && value.charCodeAt(0) === 0x27e6 && value.charCodeAt(len - 1) === 0x27e7) {
      return value.slice(1, -1);
    }
    if (value.charCodeAt(0) === 0x27e6) return value.slice(1);
    if (value.charCodeAt(len - 1) === 0x27e7) return value.slice(0, -1);
    return value;
  }

  function flowSlotState(sentence, allRows) {
    let byRows = flowSlotCache.get(sentence);
    if (!byRows) flowSlotCache.set(sentence, byRows = new WeakMap());
    const members = sentenceRows(sentence);
    let state = byRows.get(allRows);
    if (state && state.version === sentence.version && state.memberRows === members && state.memberCount === members.length
      && state.rowCount === allRows.length) return state;
    state = { version: sentence.version, memberRows: members, memberCount: members.length, rowCount: allRows.length,
      members: null, byKey: null, multiplicities: null, slotMap: null };
    byRows.set(allRows, state);
    return state;
  }

  function ensureFlowStateMembers(state) {
    if (state.members) return state;
    const members = state.memberRows;
    const memberSet = new Set();
    const byKey = new Map();
    for (let i = 0; i < members.length; i++) {
      const m = members[i];
      memberSet.add(m);
      const key = rowKey(m);
      if (key) addFastRow(byKey, key, m);
    }
    state.members = memberSet;
    state.byKey = byKey;
    return state;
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
    const selectedLanguage = language === 'chinese' || language === 'zh' ? 'chinese' : 'english';
    const langKey = model.mode === 'bilingual'
      ? 'bi'
      : (model.mode === 'chinese' ? 'zh' : (model.mode === 'english' ? 'en' : (selectedLanguage === 'chinese' ? 'zh' : 'en')));
    const currentTranslation = rowTranslation(current);
    let bySent = flowModelCache.get(model);
    if (!bySent) flowModelCache.set(model, bySent = new WeakMap());
    let cache = bySent.get(sentence);
    if (!cache || cache.version !== sentence.version || cache.flowRows !== flowRows
      || cache.flowRowsLen !== flowRows.length || cache.memberCount !== members.length) {
      cache = {
        version: sentence.version, flowRows, flowRowsLen: flowRows.length, memberCount: members.length,
        results: new Map(),
      };
      bySent.set(sentence, cache);
    }
    let langCache = cache.results.get(langKey);
    if (!langCache) cache.results.set(langKey, langCache = new Map());
    const cachedHit = langCache.get(current);
    if (cachedHit && cachedHit.translation === currentTranslation) return cachedHit.result;

    let state = null;
    const getState = () => state || (state = flowSlotState(sentence, flowRows));
    const getMultiplicities = () => {
      const st = getState();
      if (!st.multiplicities) {
        const multiplicities = new Map();
        for (let i = 0; i < members.length; i++) {
          const member = members[i];
          const key = rowKey(member);
          if (!key) continue;
          const route = rowFileIdentity(member);
          let counts = multiplicities.get(key);
          if (!counts) multiplicities.set(key, counts = { total: 0, routes: new Map() });
          counts.total++;
          counts.routes.set(route, (counts.routes.get(route) || 0) + 1);
        }
        st.multiplicities = multiplicities;
      }
      return st.multiplicities;
    };
    const matches = (left, right) => left === right ? Boolean(left) : sameRow(left, right, members, getMultiplicities());

    const meta = sentenceMeta.get(sentence);
    let row = null;
    if (meta) {
      row = meta.views.get(current) || (meta.originals.has(current) ? current : null);
    }
    if (!row) {
      const st = ensureFlowStateMembers(getState());
      row = st.members.has(current) ? current : null;
      if (!row) {
        const currentKey = rowKey(current);
        if (currentKey) {
          const hit = st.byKey.get(currentKey);
          if (hit) {
            if (!Array.isArray(hit)) row = matches(hit, current) ? hit : null;
            else row = hit.find(member => matches(member, current)) || null;
          }
        } else {
          row = members.find(member => matches(member, current)) || null;
        }
      }
    }
    if (!row) {
      langCache.set(current, { translation: currentTranslation, result: null });
      return null;
    }

    const remember = result => {
      langCache.set(current, { translation: currentTranslation, result });
      return result;
    };

    const languages = langKey === 'bi' ? ['english', 'chinese'] : [langKey === 'zh' ? 'chinese' : 'english'];
    const leavesFor = targetLanguage => Array.isArray(model.languageLeaves?.[targetLanguage])
      ? model.languageLeaves[targetLanguage] : EMPTY_ROWS;
    const allVisiblePaths = () => languages.flatMap(targetLanguage => [
      `${targetLanguage}:root`,
      ...leavesFor(targetLanguage).map(leaf => `${targetLanguage}:${leaf.path}`),
    ]);
    const rootMember = sentence.row || members[0];
    if (row === rootMember || matches(rootMember, row)) {
      return remember({ kind: 'template', paths: allVisiblePaths(), row });
    }

    const rowKeyVal = rowKey(row);
    const childBody = isTemplateKeyFast(rowKeyVal) && (row !== sentence.row ? row : members.find(candidate => matches(candidate, row)
      && candidate !== sentence.row
      && isTemplateRow(candidate)));
    if (childBody) {
      const paths = [];
      for (let li = 0; li < languages.length; li++) {
        const targetLanguage = languages[li];
        const leaves = leavesFor(targetLanguage);
        for (let i = 0; i < leaves.length; i++) {
          const owners = leaves[i]?.node?.templateOwners;
          if (!Array.isArray(owners)) continue;
          let hit = false;
          for (let j = 0; j < owners.length; j++) {
            const item = owners[j]?.row || owners[j];
            if (item === childBody || (rowKey(item) === rowKeyVal && matches(item, childBody))) { hit = true; break; }
          }
          if (hit) paths.push(`${targetLanguage}:${leaves[i].path}`);
        }
      }
      return remember({ kind: 'template', paths, row });
    }

    let ownedSlots;
    if (flowRows === members && meta) {
      ownedSlots = meta.slotsByRow.get(row) || EMPTY_ROWS;
    } else if (flowRows === members && Array.isArray(sentence.slotBindings) && sentence.slotBindings.length) {
      ownedSlots = [];
      for (let i = 0; i < sentence.slotBindings.length; i++) {
        const b = sentence.slotBindings[i];
        if (b.rows && (b.rows.includes(row) || b.rows.some(candidate => matches(candidate, row)))) {
          ownedSlots.push({ token: b.token, candidates: b.rows });
        }
      }
    } else {
      const st = getState();
      const slotMap = st.slotMap ??= mapSentenceSlots(sentence, flowRows);
      ownedSlots = slotMap.slots.filter(slot => slot.candidates.some(candidate => matches(candidate, row)));
    }
    const currentOriginal = sourceKey(rowOriginal(row || current));
    if (currentOriginal.charCodeAt(0) === 0x27e6) {
      const tokenSlot = ownedSlots.find(slot => sourceKey(slot.token) === currentOriginal);
      if (tokenSlot) {
        const tokenName = stripTokenBrackets(sourceKey(tokenSlot.token));
        const paths = [];
        for (let li = 0; li < languages.length; li++) {
          const targetLanguage = languages[li];
          const leaves = leavesFor(targetLanguage);
          for (let i = 0; i < leaves.length; i++) {
            if (stripTokenBrackets(sourceKey(leaves[i].templateToken)) === tokenName) {
              paths.push(`${targetLanguage}:${leaves[i].path}`);
            }
          }
        }
        return remember({ kind: 'slot', token: tokenSlot.token, paths, row });
      }
    }

    let occurrence = -1;
    const getOccurrence = () => {
      if (occurrence < 0) {
        const ownedCandidates = uniqueSlotRows(ownedSlots.flatMap(slot => slot.candidates))
          .filter(candidate => sourceKey(rowOriginal(candidate)) === currentOriginal);
        occurrence = Math.max(0, ownedCandidates.findIndex(candidate => matches(candidate, row)));
      }
      return occurrence;
    };
    const ownedSlot = ownedSlots.length > 1
      ? (ownedSlots[Math.min(getOccurrence(), ownedSlots.length - 1)] || ownedSlots[0])
      : ownedSlots[0];
    const tokenName = stripTokenBrackets(sourceKey(ownedSlot?.token));
    const currentKeyVal = current === row ? rowKeyVal : rowKey(current);
    const leafOwnedByRow = (leaf) => {
      const rows = leaf?.node?.templateRows;
      if (!Array.isArray(rows) || !rows.length) return false;
      for (let i = 0; i < rows.length; i++) {
        const item = rows[i];
        if (item === row || (current !== row && item === current)) return true;
      }
      for (let i = 0; i < rows.length; i++) {
        const item = rows[i];
        const k = rowKey(item);
        if ((k === rowKeyVal && matches(item, row)) || (current !== row && k === currentKeyVal && matches(item, current))) return true;
      }
      return false;
    };
    const ownedLeaves = (targetLanguage, value) => {
      const leaves = leavesFor(targetLanguage);
      const out = [];
      for (let i = 0; i < leaves.length; i++) {
        const item = leaves[i];
        if (item.type !== 'text') continue;
        if (tokenName && stripTokenBrackets(sourceKey(item.templateToken)) !== tokenName) continue;
        if (value !== undefined && sourceKey(item.value) !== value) continue;
        out.push(item);
      }
      return out;
    };

    const paths = [];
    for (let li = 0; li < languages.length; li++) {
      const targetLanguage = languages[li];
      const leaves = leavesFor(targetLanguage);
      let selectedMatch = null;
      for (let i = 0; i < leaves.length; i++) {
        const item = leaves[i];
        if (item.type !== 'text') continue;
        if (tokenName && stripTokenBrackets(sourceKey(item.templateToken)) !== tokenName) continue;
        if (leafOwnedByRow(item)) { selectedMatch = item; break; }
      }
      if (!selectedMatch) {
        const occ = getOccurrence();
        const expectedValue = targetLanguage === 'chinese'
          ? (currentTranslation === '' ? currentOriginal : currentTranslation)
          : currentOriginal;
        const expectedLeaves = ownedLeaves(targetLanguage, expectedValue);
        selectedMatch = expectedLeaves[occ] || expectedLeaves[0] || null;
        if (!selectedMatch && expectedValue !== currentOriginal) {
          const sourceLeaves = ownedLeaves(targetLanguage, currentOriginal);
          selectedMatch = sourceLeaves[occ] || sourceLeaves[0] || null;
        }
        if (!selectedMatch && targetLanguage === 'english') {
          const englishOwned = ownedLeaves('english', currentOriginal);
          selectedMatch = englishOwned[occ] || englishOwned[0] || null;
        }
      }
      if (selectedMatch?.path) paths.push(`${targetLanguage}:${selectedMatch.path}`);
    }
    if (paths.length) {
      return remember({ kind: ownedSlots.length ? 'leaf' : 'fixed', token: ownedSlot?.token || '', paths, row });
    }

    // A fixed row without its own leaf belongs to the template/root. This is
    // deliberately not fuzzy-matched against another equal source fragment.
    return remember({ kind: 'fixed', paths: languages.map(targetLanguage => `${targetLanguage}:root`), row });
  }

  /** Text for the two complete-sentence fields above the flow preview. */
  function completeSentenceView(sentence) {
    if (sentence && sentence.__body) {
      const english = typeof sentence.englishComplete === 'string' ? sentence.englishComplete : text(sentence.englishComplete);
      return {
        english: sentence.fallbackStatus === 'source-template' ? withoutEmptyBranchMarkers(english) : english,
        chinese: typeof sentence.chineseComplete === 'string' ? sentence.chineseComplete : text(sentence.chineseComplete),
      };
    }
    const template = sentence && sentence.kind === 'template';
    if (template && sentence.slotBindings?.some(binding => opaqueCall.test(binding.sourceExpression || ''))) {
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







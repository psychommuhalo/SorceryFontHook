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
    || (typeof require === 'function' ? require('./28-topology-runtime.js') : null);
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

  function parseSlotLine(line, allowCjk = false) {
    const match = text(line).trim().match(SLOT_LINE_RE);
    if (!match) return null;
    if (match[2] === '〔动态片段〕') return { token: match[1], expression: match[1], dynamicPlaceholder: true };
    const value = sourceMetadataText(match[2]).trim();
    const expression = value === '' ? match[1] : value === '∅' ? '' : withoutEmptyBranchMarkers(value);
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
    const slots = [];
    const declaredSlots = new Map();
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
          declaredSlots.set(parsed.token, declaredSlots.has(parsed.token) ? null : parsed);
          if (!slots.some(slot => slot.token === parsed.token)) slots.push(parsed);
        } else if (SLOT_PREFIX_RE.test(trimmed)) {
          const target = parseSlotLine(line, true);
          if (target && !targetSlots.some(slot => slot.token === target.token)) targetSlots.push(target);
        }
      }
      const ownerToken = /^所属槽位\s*[:：]\s*(⟦[^⟦⟧]+⟧)/.exec(trimmed)?.[1];
      if (ownerToken && !ownerTokens.includes(ownerToken)) ownerTokens.push(ownerToken);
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
    const template = isTemplateKeyFast(key);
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
      declaredSlots,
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

  const TEMPLATE_SUFFIX_RE = /(?:^|\.)__(template|postpositive_template|body(?:_template)?)__$|(?<=^\/s[34](?:_stub)?\/.+)@\d+:\d+$/i;

  function clippedBodyKey(key) {
    if (key.length !== 255) return '';
    const match = /^(s[12]\.(?:stitches|buildingBlocks)\..+?\.\d+-\d+)(?:\..*)?$/.exec(key);
    if (!match) return '';
    const stem = match[1];
    const branches = stem.split('.').filter(part => part === 'then' || part === 'otherwise');
    const full = stem + '.' + ['root', ...branches].join('-') + '.__body_template__';
    return full.length > 255 && full.startsWith(key) ? full : '';
  }

  function isTemplateKeyFast(key) {
    const len = key.length;
    if (key[0] === '/' && topology?.volumeOf?.(key)) return topology.has(key);
    return (len >= 8 && key.charCodeAt(len - 1) === 95 && key.charCodeAt(len - 2) === 95 && TEMPLATE_SUFFIX_RE.test(key))
      || Boolean(clippedBodyKey(key));
  }

  function isCanonicalTemplateRow(row) {
    return rowKey(row).match(TEMPLATE_SUFFIX_RE)?.[1]?.toLowerCase() === 'template';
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
    if (!(effectiveStage(row) > 0) || approvedEmpty(row) || !rowUsesTranslation(row)) return null;
    const key = rowKey(row);
    const translation = text(suppliedTranslation(row));
    const prose = isFightRow(row) ? visibleProse(translation) : '';
    const mixedFightEnglish = CJK_OUTSIDE_TOKEN_RE.test(prose) && /[A-Za-z]/.test(prose);
    const englishIssue = mixedFightEnglish ? { key, translation, reason: 'mixed_fight_english' } : null;
    if (!isTemplateRow(row)) return englishIssue;
    const expected = tokenList(rowOriginal(row));
    if (!expected.length) return englishIssue;
    const target = rowTranslation(row);
    const actual = tokenList(target);
    if (validTargetTokens(row, null, expected, actual)) return englishIssue;
    return {
      key,
      translation,
      missingTokens: expected.filter(token => !actual.includes(token)),
      reason: 'source-proof-required',
    };
  }

  function isFightRow(row) {
    return rowKey(row).includes('.situationContent.') || rowKey(row).startsWith('situationContent.')
      || /(?:^|\/)fightscenes\//i.test(rowFileIdentity(row));
  }

  function untranslatedEnglishWarning(row, rendered) {
    if (rowIsActive(row) && isFightRow(row) && /[A-Za-z]/.test(visibleProse(rendered))) {
      return { key: rowKey(row), reason: 'untranslated_fight_english', message: '战斗译文含未译英文' };
    }
    return null;
  }

  function visibleProse(value) {
    return value.replace(TOKEN_RE, '').replace(/\{BuildingBlock:[^{}]+\}|\b[A-Za-z_]\w*\((?:…|\.\.\.)?\)|\[(?:the monster(?:'s)?|monster text|player text)\]|<[^>]*>/gi, '');
  }

  function isChineseFragment(value) {
    const prose = visibleProse(value);
    return /[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff\u3000-\u303f\uff01-\uff20\uff3b-\uff40\uff5b-\uff65]/u.test(prose)
      && !/[A-Za-z0-9]/.test(prose);
  }

  function glueParts(parts) {
    for (let i = parts.length - 2; i > 0; i--) {
      if (/^[ \t]+$/.test(parts[i]) && isChineseFragment(parts[i - 1]) && isChineseFragment(parts[i + 1])) parts[i] = '';
    }
    return parts.join('');
  }

  function glueTemplate(template, values) {
    const { parts, tokens } = getTemplateParts(template);
    if (tokens.length < 2) return template;
    let literals;
    for (let i = 1; i < parts.length - 1; i++) {
      if (/^[ \t]+$/.test(parts[i]) && isChineseFragment(values[tokens[i - 1]] || '')
        && isChineseFragment(values[tokens[i]] || '')) {
        literals ??= parts.slice();
        literals[i] = '';
      }
    }
    return literals ? literals.map((part, i) => part + (tokens[i] || '')).join('') : template;
  }

  function noteFallback(fallback, source) {
    if (!fallback) return;
    fallback.used = true;
    const value = sourceKey(source);
    if (value && !fallback.leaves.includes(value)) fallback.leaves.push(value);
  }

  const samePath = (left, right) => left.length === right.length && left.every((part, index) => part === right[index]);

  function declaredBranchPath(root, pointer, slotPointer, members) {
    if (!slotPointer?.startsWith('/') || (pointer !== slotPointer && !pointer.startsWith(slotPointer + '/'))) return null;
    const relative = pointer.slice(slotPointer.length);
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
    let node = root;
    const path = [];
    for (const step of steps) {
      if (node.type !== 'sequence') return null;
      const children = (node.children || []).map((child, index) => ({ child, index }))
        .filter(({ child }) => ['choice', 'branch'].includes(child.type));
      let choice = children.length === 1 && (step.sourceItem == null || step.sourceItem === 0) ? children[0] : null;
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
    return path;
  }

  const opaqueCall = /^\{BuildingBlock:[^{}]+\}$/;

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
    const source = text(field(row, ['original', 'source'], ''));
    if (!source.trim()) return null;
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
      untranslatedEnglishWarning: untranslatedEnglishWarning(row, rendered),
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
    const body = (clippedBodyKey(key) || key).match(/^s([12])\.((?:stitches|buildingBlocks)\..+)\.(\d+)-(\d+)\.root[^.]*\.__body_template__$/);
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
      const full = clippedBodyKey(key) || key;
      const window = BODY_WINDOW.exec(full);
      const stem = compactOwnerKey(window ? full.slice(0, window.index) : full.replace(TEMPLATE_SUFFIX_RE, ''));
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
    if (c === 47) return Boolean(topology?.volumeOf?.(key));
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
    if (c0 === 47 && topology?.volumeOf?.(key)) {
      const end = key.indexOf('.json');
      return end >= 0 ? key.slice(0, end + 5) : key.slice(0, key.lastIndexOf('@'));
    }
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
      if (pos < 0) continue;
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
    for (const root of bucket) {
      const route = index.singleRoute ? index.onlyRoute : (index.routes[index.rowPos.get(root)] || '');
      linkTopoRoot(index, root, route, rowKey(root));
    }
  }

  function linkTopoRoot(index, root, route, key) {
    if (index.topologyRoots.has(root)) return;
    const raw = typeof root.context === 'string' ? root.context : text(root.context?.raw || root.rowContext);
    if (raw && (raw.indexOf('Source pointer') >= 0 || raw.indexOf('Template members') >= 0)
      && /(?:^|[\r\n])[ \t]*(?:Source pointer|Template members)\s*:/i.test(raw)) return;
    const topoKeys = topology.keysOf ? topology.keysOf(key) : topology.get(key);
    if (topoKeys && countTokens(rowOriginal(root)) === (topoKeys.slotCount ?? topoKeys.slots?.length)) {
      index.topologyRoots.add(root);
      linkOneTopoTree(index, root, route, topoKeys, null);
    }
  }

  function linkNativeOwners(index, row, key) {
    const route = index.singleRoute ? index.onlyRoute : (index.routes[index.rowPos.get(row)] || '');
    const seen = new Set([key]);
    const stack = [key];
    while (stack.length) {
      const current = stack.pop();
      const match = lookupTopoChildRoot(index, route, current);
      if (match && !Array.isArray(match)) linkTopoRoot(index, match, route, current);
      for (const owner of topology.ownersOf(current) || EMPTY_ROWS) {
        if (seen.has(owner)) continue;
        seen.add(owner);
        stack.push(owner);
      }
    }
  }

  function ensureAllTopologyLinked(index) {
    if (index._topoLinkedAll) return;
    if (topology && index._hasTopoCandidate) {
      const buckets = ensureTopoBuckets(index);
      for (const block of buckets.keys()) ensureTopoBlock(index, block);
    }
    index._topoLinkedAll = true;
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
      topologyRoots: new Set(), topologyOwners: new Map(),
      roots: [],
      _topoLinkedAll: false, _linkedBlocks: new Set(), _topoBuckets: null,
      _hasTopoCandidate: false, _hasS1LocRoots: false,
      _claimsBuilt: false, _groupsBuilt: false, _exactCompactOwners: null, _compactGroups: null,
      _rootsSingle: null, _rootsMulti: null,
      _membersByRoot: null, _ownersByMember: null,
      byPosition, routes: null,
      rendered: new WeakMap(), versions: new WeakMap(), valid: true, count: 0, version: 0,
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
    let byRouteAndKey = null;
    let routeState = 0; // 0 = none, 1 = single, 2 = multi
    let onlyRoute = '';
    let lastRouteVal = undefined;
    let lastRoute = '';
    let count = 0;
    let hasTopoCandidate = false;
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
        if (isTemplateKeyFast(key)) {
          roots.push(row);
          if (isTopoPrefix(key)) {
            hasTopoCandidate = true;
            if (!hasS1LocRoots && (key.startsWith('s1.stitches.') || key.startsWith('Sorcery1.Sorcery1_Localization.'))) {
              hasS1LocRoots = true;
            }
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
    index._hasS1LocRoots = hasS1LocRoots;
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

  const sequenceNode = (children, metadata) => ({ type: 'sequence', children, ...metadata });
  const textNode = (value, metadata) => ({ type: 'text', value, ...metadata });

  function standaloneAST(sentence) {
    const { row, englishComplete, chineseComplete } = sentence;
    return {
      english: sequenceNode([textNode(englishComplete, { row, ownerRow: row, occurrence: 0 })], { ownerRow: row }),
      chinese: sequenceNode([textNode(chineseComplete, { row, ownerRow: row, occurrence: 0 })], { ownerRow: row }),
    };
  }

  function templateAST(template, sourceTemplate, fixedRows, slots, ownerRow, authored) {
    const source = getTemplateParts(sourceTemplate);
    const rendered = getTemplateParts(template);
    const fixed = new Map();
    let cursor = 0;
    for (const row of fixedRows) {
      const position = source.parts.findIndex((part, i) => i >= cursor && part.trim() === rowOriginal(row));
      if (position < 0) continue;
      cursor = position + 1;
      const gap = position ? rendered.tokens.indexOf(source.tokens[position - 1]) + 1 : 0;
      if ((position && !gap) || source.tokens[position] !== rendered.tokens[gap]) continue;
      const value = rendered.parts[gap].trim();
      if (value === rowOriginal(row) || (!authored && value === normalizeTargetText(row).trim())) fixed.set(gap, row);
    }
    const children = [];
    for (let i = 0; i < rendered.parts.length; i++) {
      const value = rendered.parts[i];
      const row = fixed.get(i);
      if (row || value) children.push(textNode(value, { ownerRow, ...(row && { row, occurrence: 0 }) }));
      const token = rendered.tokens[i];
      if (token) children.push(slots.get(token) ?? { type: 'token', value: token.slice(1, -1) });
    }
    return sequenceNode(children, { ownerRow });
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
    const key = rowKey(row);
    const native = key[0] === '/' && topology.volumeOf?.(key);
    if (native && !index._topoLinkedAll) linkNativeOwners(index, row, key);
    let candidate = topoRoots.has(row) ? row : uniqueTopoOwner(topoRoots, index.topologyOwners.get(row));
    if (!candidate && !native) {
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
    if (!native && !index._topoLinkedAll) ensureTopoBlock(index, topoBlockOf(rowKey(candidate)));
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

  function rawContext(row) {
    const value = row.context ?? row.rowContext;
    return typeof value === 'string' ? value : text(value?.raw);
  }

  function literalTarget(source, original, target) {
    if (source === original || target === original || !target) return target === original ? source : target;
    const prefix = /^\s*/.exec(original)[0];
    const suffix = /\s*$/.exec(original)[0];
    const sourcePrefix = /^\s*/.exec(source)[0];
    const sourceSuffix = /\s*$/.exec(source)[0];
    return (prefix === sourcePrefix ? '' : sourcePrefix) + target + (suffix === sourceSuffix ? '' : sourceSuffix);
  }

  function declaredOwnership(index, row, localOnly) {
    const routeOf = member => index.singleRoute ? index.onlyRoute : (index.routes[index.rowPos.get(member)] || '');
    const route = routeOf(row);
    const routes = index.declaredRoutes ??= new Map();
    if (!localOnly && routes.has(route)) return routes.get(route);
    const owners = new Map();
    const members = new Map();
    const entries = new Map();
    const routeRows = localOnly ? new Set([row]) : index.byPosition.filter(member => member && routeOf(member) === route);
    const find = (reference, predicate) => {
      const found = lookupByRouteKey(index, route, reference?.key);
      const candidates = (Array.isArray(found) ? found : found ? [found] : []).filter(candidate =>
        predicate(candidate) && (reference.original == null || sourceKey(rowOriginal(candidate)) === sourceKey(reference.original)));
      const pointer = reference?.source_pointer;
      if (!pointer) return candidates.length === 1 ? candidates[0] : null;
      const pointed = candidates.filter(candidate => {
        const context = parseRowContext(candidate);
        return pointer === context.sourcePointer || (context.sourceWindow
          && pointer === context.sourcePointer + '/' + context.sourceWindow[0]);
      });
      if (pointed.length) return pointed.length === 1 ? pointed[0] : null;
      return candidates.length === 1 && !parseRowContext(candidates[0]).sourcePointer ? candidates[0] : null;
    };
    const link = (owner, member) => {
      if (!owner || !member || owner === member) return;
      if (localOnly) {
        routeRows.add(owner);
        routeRows.add(member);
      }
      if (!members.has(owner)) members.set(owner, new Set());
      members.get(owner).add(member);
      if (!owners.has(member)) owners.set(member, new Set());
      owners.get(member).add(owner);
    };
    for (const member of routeRows) {
      const raw = rawContext(member);
      if (!/(?:Template (?:members|owners):|所属模板)/.test(raw)) continue;
      const context = parseRowContext(member);
      for (const ref of context.templateMembers || []) {
        if (isTemplateRow(member)) link(member, find(ref, () => true));
      }
      for (const ref of context.templateOwners || []) link(find(ref, isTemplateRow), member);
      for (const label of extractOwnerLabels(raw)) {
        const ref = compactOwnerReference(label) ?? { key: label };
        if (ref.route && route && ref.route !== route && !route.endsWith('/' + ref.route) && !/^\d+$/.test(route)) continue;
        link(find(ref, isTemplateRow), member);
      }
    }
    const declared = { members, owners, entries };
    if (!localOnly) routes.set(route, declared);
    return declared;
  }

  function declaredTemplateEntry(body, declared, active = new Set()) {
    if (declared.entries.has(body)) return declared.entries.get(body);
    if (active.has(body)) return null;
    const context = parseRowContext(body);
    const tokens = tokenList(rowOriginal(body));
    if (!tokens.some(token => context.declaredSlots.get(token))) return null;
    active.add(body);
    const slots = tokens.map(token => {
      const expression = context.declaredSlots.get(token)?.expression ?? token;
      let tree;
      try { tree = parseBraceExpr(expression); }
      catch (_) { tree = sequenceNode([textNode(expression)]); }
      return { token, expression, tree, placements: new Map() };
    });
    const positions = [];
    const visit = (node, path, slot) => {
      if (node.type === 'sequence' || node.type === 'text') positions.push({ node, path, slot });
      const field = node.type === 'sequence' ? 'children' : 'options';
      node[field]?.forEach((child, offset) => visit(child, [...path, field, offset], slot));
    };
    for (const slot of slots) {
      if (context.declaredSlots.get(slot.token) && slot.expression !== slot.token) visit(slot.tree, [], slot);
    }
    const candidates = declared.members.get(body) || [];
    const references = context.templateMembers || [];
    const fixed = [];
    for (const member of candidates) {
      const memberContext = parseRowContext(member);
      const child = isTemplateRow(member) ? declaredTemplateEntry(member, declared, active) : null;
      if (isTemplateRow(member) && !child) continue;
      const source = child ? child.source : rowOriginal(member);
      const wholeSlot = !child && memberContext.ownerTokens.length === 1 && memberContext.ownerTokens[0] === source
        ? slots.find(slot => slot.token === source && context.declaredSlots.get(source)) : null;
      if (wholeSlot) {
        const { placements, tree, expression } = wholeSlot;
        placements.set(tree, placements.has(tree) ? null : ['L', member, expression]);
        continue;
      }
      const matches = [];
      for (const { node, path, slot } of positions) {
        if (memberContext.ownerTokens.length && !memberContext.ownerTokens.includes(slot.token)) continue;
        if ((child && node.type !== 'sequence') || (!child && node.type === 'sequence' && node.children.length === 1
          && node.children[0].type === 'text')) continue;
        const pointer = memberContext.sourcePointer;
        const slotSource = context.templateSlotSources.filter(ref => ref.token === slot.token);
        if (slotSource.length > 1 || (pointer && slotSource.length === 1
          && pointer !== slotSource[0].source_pointer && !pointer.startsWith(slotSource[0].source_pointer + '/'))) continue;
        if (sourceKey(serializeBraceExpr(node)) !== sourceKey(source)) continue;
        if (pointer && slotSource.length && node.type === 'sequence') {
          const exact = declaredBranchPath(slot.tree, pointer, slotSource[0].source_pointer, references);
          if (!exact || !samePath(exact, path)) continue;
        }
        matches.push({ node, slot });
      }
      if (matches.length === 1) {
        const { node, slot } = matches[0];
        const placement = child ? ['T', member] : ['L', member, serializeBraceExpr(node)];
        slot.placements.set(node, slot.placements.has(node) ? null : placement);
      } else if (!matches.length && !child && !memberContext.ownerTokens.length) {
        const gaps = getTemplateParts(rowOriginal(body)).parts;
        if (gaps.filter(gap => gap.trim() === source).length === 1) fixed.push(member);
      }
    }
    const encode = (node, slot) => {
      const placement = slot.placements.get(node);
      if (placement) return placement;
      if (node.type === 'sequence') return node.children.length === 1 ? encode(node.children[0], slot)
        : ['S', ...node.children.map(child => encode(child, slot))];
      if (node.type === 'token') return ['V', node.raw];
      if (node.type === 'text') {
        if (opaqueCall.test(node.value)) return ['B', node.value.slice('{BuildingBlock:'.length, -1)];
        if (/^\[[^\[\]]+\]$/.test(node.value)) return ['G', node.value.slice(1, -1)];
        return ['$', node.value];
      }
      return [node.type === 'branch' ? 'D' : 'C', ...node.options.map(option => encode(option, slot))];
    };
    const entry = {
      source: replaceTokenIdentity(rowOriginal(body), Object.fromEntries(slots.map(slot => [slot.token, slot.expression]))),
      fixed,
      slots: slots.map(slot => ({ ast: encode(slot.tree, slot), children: [...slot.placements.values()].filter(node => node?.[0] === 'T') })),
      hasPlacedMember: slots.some(slot => [...slot.placements.values()].some(Boolean)),
    };
    active.delete(body);
    declared.entries.set(body, entry);
    return entry;
  }

  function fromDeclaredContext(index, row, localOnly = false) {
    const declared = declaredOwnership(index, row, localOnly);
    let root = row;
    const seen = new Set([row]);
    while (declared.owners.get(root)?.size === 1) {
      const parent = declared.owners.get(root).values().next().value;
      if (seen.has(parent)) return null;
      seen.add(parent);
      root = parent;
    }
    if (localOnly && !Array.isArray(parseRowContext(root).templateMembers)) return null;
    for (const owner of root === row ? [row] : [root, row]) {
      if (!isTemplateRow(owner)) continue;
      const definition = declaredTemplateEntry(owner, declared);
      if (!definition) continue;
      if (definition.hasPlacedMember && !isCanonicalTemplateRow(owner) && rowIsActive(owner)
        && !translatedTemplate(owner, true)) {
        if (owner === row) return fallbackSentence(index, row, true);
        continue;
      }
      const sentence = reconstructFromTopology(index, row, owner, declared);
      if (sentence) return sentence;
    }
    return null;
  }

  function reconstructFromTopology(index, row, rootRow, declared) {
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
      if (typeof key === 'object') return getView(key, withContext);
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
    const ancestorClaimsByView = new Map();
    const activeViews = new Set();
    const issueCandidates = [];

    // Scalar return registers for zero-allocation evalAst recursion.
    let evSrc = '', evTgt = '', evFixed = false;

    const evalAst = (node, ownerOrig, ownerKey, wholeBranch, bracePath, acc, missingSeen) => {
      if (node == null) { evSrc = ''; evTgt = ''; evFixed = false; return; }
      const literal = Array.isArray(node) && node[0] === 'L';
      if (typeof node === 'string' || literal) {
        const leaf = lookupRow(literal ? node[1] : node, ownerOrig, false);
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
          evSrc = literal ? node[2] : leafEvalSrc.get(leaf);
          evTgt = literal ? literalTarget(evSrc, leafEvalSrc.get(leaf), tgt) : tgt;
          evFixed = false;
          return;
        }
        const rawOrig = typeof leaf.original === 'string' ? leaf.original : text(leaf.original ?? leaf.source);
        if (rowUsesTranslation(leaf)) {
          tgt = normalizeTargetText(leaf);
        } else {
          if (effectiveStage(leaf) >= 0) noteFallback(fallback, rawOrig);
          tgt = rawOrig;
        }
        leafEvalSrc.set(leaf, rawOrig);
        leafEvalTgt.set(leaf, tgt);
        evSrc = literal ? node[2] : rawOrig;
        evTgt = literal ? literalTarget(evSrc, rawOrig, tgt) : tgt;
        evFixed = false;
        return;
      }
      const tag = node[0];
      if (tag === '$') { evSrc = node[1]; evTgt = node[1]; evFixed = false; return; }
      if (tag === 'V') { evSrc = node[1]; evTgt = node[1]; evFixed = false; return; }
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
        let src = '';
        const parts = [];
        let childIdx = 0, inText = false;
        for (let i = 1; i < node.length; i++) {
          const item = node[i];
          const isChoice = Array.isArray(item) && (item[0] === '?' || (['C', 'R', 'Q', 'D'].includes(item[0]) && item.length >= 3));
          if (isChoice) {
            if (inText) { childIdx += 1; inText = false; }
            if (bracePath) bracePath.push('children', childIdx);
            evalAst(item, ownerOrig, ownerKey, false, bracePath, acc, missingSeen);
            if (bracePath) bracePath.length -= 2;
            src += evSrc; parts.push(evTgt);
            childIdx += 1;
          } else {
            evalAst(item, ownerOrig, ownerKey, false, bracePath, acc, missingSeen);
            src += evSrc; parts.push(evTgt);
            if (evSrc || evTgt) inText = true;
          }
        }
        evSrc = src; evTgt = glueParts(parts); evFixed = false; return;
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
      if (tag === 'C' || tag === 'R' || tag === 'Q' || tag === 'D') {
        const open = tag === 'D' ? '{{' : '{';
        const close = tag === 'D' ? '}}' : '}';
        const armCount = node.length - 1;
        if (armCount === 1) {
          evalAst(node[1], ownerOrig, ownerKey, false, bracePath, acc, missingSeen);
          evSrc = open + evSrc + close;
          evTgt = open + evTgt + close;
          evFixed = false;
          return;
        }
        const pushedChoice = Boolean(bracePath && wholeBranch);
        if (pushedChoice) bracePath.push('children', 0);
        let src = open, tgt = open;
        for (let j = 0; j < armCount; j++) {
          if (bracePath) bracePath.push('options', j);
          evalAst(node[j + 1], ownerOrig, ownerKey, true, bracePath, acc, missingSeen);
          if (bracePath) bracePath.length -= 2;
          if (j > 0) { src += '|'; tgt += '|'; }
          src += evSrc; tgt += evTgt;
        }
        if (pushedChoice) bracePath.length -= 2;
        evSrc = src + close;
        evTgt = tgt + close;
        evFixed = false;
        return;
      }
      evSrc = ''; evTgt = ''; evFixed = false;
    };

    const opaqueSrcCache = new Map();
    const opaqueTgtCache = new Map();
    const opaqueTemplates = new WeakMap();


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
      const templates = opaqueTemplates.get(viewObj) || {};
      templates[target ? 'chinese' : 'english'] = template;
      opaqueTemplates.set(viewObj, templates);
      const rendered = serializeBraceExpr(astVariants.get(viewObj)(target));
      cache.set(viewObj, rendered);
      return rendered;
    };

    const astVariants = new WeakMap();
    const slotScope = (ownerRow, slotToken, slotIndex) => ({ ownerRow, slotToken, slotIndex, occurrences: new Map() });
    const buildSlotAST = (node, ownerOrig, scope, target, seen, opaque, wholeBranch = true) => {
      if (node == null) return sequenceNode([]);
      const literal = Array.isArray(node) && node[0] === 'L';
      if (typeof node === 'string' || literal) {
        const row = lookupRow(literal ? node[1] : node, ownerOrig, false);
        if (!row) return sequenceNode([]);
        const occurrence = scope.occurrences.get(row) ?? 0;
        scope.occurrences.set(row, occurrence + 1);
        const { ownerRow, slotToken, slotIndex } = scope;
        const source = leafEvalSrc.get(row) ?? '';
        const value = literal ? (target ? literalTarget(node[2], source, leafEvalTgt.get(row) ?? '') : node[2])
          : (target ? leafEvalTgt : leafEvalSrc).get(row) ?? '';
        return textNode(value, { row, ownerRow, slotToken, slotIndex, occurrence });
      }
      const [tag, value, ...rest] = node;
      if (tag === '$') return textNode(value);
      if (tag === 'V') return { type: 'token', value: value.slice(1, -1) };
      if (tag === 'G') return textNode('[' + value + ']');
      if (tag === 'B') return textNode('{BuildingBlock:' + value + '}');
      if (tag === 'F') return textNode(value + (rest[0] ? '(…)' : '()'), { silent: true });
      if (tag === 'T') {
        const child = lookupRow(value, ownerOrig, true);
        const view = child && builtViews.get(child);
        if (view && !seen.has(child)) {
          const language = target ? 'chinese' : 'english';
          if (opaque && wholeBranch) {
            renderTopoOpaque(view, target);
            if (opaqueTemplates.get(view)?.[language] !== undefined) return astVariants.get(view)(target, true);
          }
          return view.sentenceAST[language];
        }
        const slots = child ? [] : topology.get(value)?.slots;
        return slots?.length === 1 && !seen.has(value)
          ? buildSlotAST(slots[0].ast, ownerOrig, scope, target, new Set([...seen, value]), opaque, wholeBranch)
          : sequenceNode([]);
      }
      const build = (item, branch) => buildSlotAST(item, ownerOrig, scope, target, seen, opaque, branch);
      if (tag === 'S') {
        const children = [value, ...rest].map(item => build(item, false));
        if (target) {
          for (let i = 1; i < children.length - 1; i++) {
            const [left, gap, right] = children.slice(i - 1, i + 2);
            if (!gap.row && /^[ 	]+$/.test(gap.value ?? '')
              && isChineseFragment(serializeBraceExpr(left)) && isChineseFragment(serializeBraceExpr(right))) {
              children[i] = textNode('');
            }
          }
        }
        return sequenceNode(children);
      }
      const choices = tag === '?' && rest.length === 0 ? [value, null] : [value, ...rest];
      return { type: tag === 'D' ? 'branch' : 'choice', options: choices.map(item => sequenceNode([build(item, choices.length > 1)])) };
    };

    const buildTemplateView = (bodyView, isRoot) => {
      if (builtViews.has(bodyView)) return builtViews.get(bodyView);
      if (activeViews.has(bodyView)) return null;
      const bodyKey = rowKey(bodyView);
      const ownerOrig = originals.get(bodyView);
      const topoEntry = declared ? declared.entries.get(ownerOrig) : topology.get(bodyKey);
      if (!topoEntry) return null;
      activeViews.add(bodyView);
      const context = bodyView.__ptContext || parseRowContext(ownerOrig);
      const rawOrig = declared ? rowOriginal(bodyView) : text(bodyView.original ?? bodyView.source);
      const sourceTemplate = trimTextFast(rawOrig);
      const tokens = tokenList(sourceTemplate);
      const deleted = approvedEmpty(bodyView);
      const targetTemplate = translatedTemplate(bodyView, true);
      if (!deleted && effectiveStage(bodyView) > 0 && rowUsesTranslation(bodyView)) {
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
          if (!hasOpaque && (opaqueCall.test(trimTextFast(sourceExpression)) || acc.childViews.some(cv => opaqueViews.has(cv)))) {
            hasOpaque = true;
          }
        }
        if (evFixed && targetTemplate) {
          if (authoredHasFixedCjk < 0) {
            authoredHasFixedCjk = hasCjkOutsideTokens(targetTemplate) ? 1 : 0;
            if (authoredHasFixedCjk) authoredTokens = new Set(tokenList(targetTemplate));
          }
          if (authoredHasFixedCjk && !isCanonicalTemplateRow(bodyView) && (declared || !authoredTokens.has(token))) {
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
      const fixedTemplate = targetTemplate && isFightRow(bodyView) ? templateTranslation
        : applyFixedGaps(bodyView, templateTranslation, fixedRows);
      const dispTpl = glueTemplate(fixedTemplate, tgtValues);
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
        source: declared && context.fullSentence ? context.fullSentence : englishComplete,
        full: declared && context.fullSentence ? context.fullSentence : englishComplete,
        fullSentence: declared && context.fullSentence ? context.fullSentence : englishComplete,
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
      viewObj.fixedRows = fixedRows;
      const buildLanguageAST = (target, opaque) => {
        const seen = new Set([bodyView]);
        const slots = new Map();
        const values = Object.create(null);
        if (!target || !deleted) {
          for (const binding of slotBindings) {
            const { token: slotToken, sourceIndex: slotIndex } = binding;
            const scope = slotScope(bodyView, slotToken, slotIndex);
            const opaqueSlot = opaque && (binding.sourceExpression.trim() === slotToken
              || opaqueCall.test(binding.sourceExpression.trim()));
            let child;
            if (opaqueSlot) {
              child = { type: 'token', value: slotToken.slice(1, -1), silent: topoEntry.slots[slotIndex].ast?.[0] === 'F' };
            } else if (target && binding.targetExpression === '' && binding.sourceExpression !== '') {
              child = sequenceNode([]);
            } else child = buildSlotAST(topoEntry.slots[slotIndex].ast, ownerOrig, scope, target, seen,
              opaque && binding.childBodyPaths.size > 0);
            slots.set(slotToken, sequenceNode([child], { ownerRow: bodyView, slotToken, slotIndex }));
            if (opaque && target) values[slotToken] = serializeBraceExpr(child);
          }
        }
        let template = opaque ? opaqueTemplates.get(viewObj)?.[target ? 'chinese' : 'english'] : undefined;
        if (target && deleted) template = '';
        else if (template !== undefined) {
          if (target) template = glueTemplate(template, values);
        } else if (target) {
          const rawTarget = targetTemplate ? text(suppliedTranslation(bodyView) ?? '') : rawOrig;
          template = (rawTarget.match(/^\s*/)?.[0] || '') + dispTpl + (rawTarget.match(/\s*$/)?.[0] || '');
        } else template = rawOrig;
        return templateAST(template, rawOrig, fixedRows, slots, bodyView, target && Boolean(targetTemplate));
      };
      let englishAST, chineseAST;
      let opaqueEnglishAST, opaqueChineseAST;
      const getOpaqueAST = target => target
        ? (opaqueChineseAST ??= buildLanguageAST(true, true))
        : (opaqueEnglishAST ??= buildLanguageAST(false, true));
      astVariants.set(viewObj, getOpaqueAST);
      viewObj.sentenceAST = {
        get english() { return englishAST ??= (viewObj.opaqueDisplay ? getOpaqueAST(false) : buildLanguageAST(false, false)); },
        get chinese() { return chineseAST ??= (viewObj.opaqueDisplay || viewObj.expandedTarget !== undefined
          ? getOpaqueAST(true) : buildLanguageAST(true, false)); },
      };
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
        const issues = [...new Set([...issueCandidates, ...claimed.filter(isFightRow)])].map(authorTargetIssue).filter(Boolean);
        viewObj.authorTargetIssues = issues;
        viewObj.untranslatedEnglishWarning = untranslatedEnglishWarning(bodyView, viewObj.chineseComplete);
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
    const root = topology && index._hasTopoCandidate ? findTopologyRoot(index, row) : null;
    if (/(?:Template (?:members|owners):)/.test(rawContext(row))
      || (root && /Template members:/.test(rawContext(root)))) {
      const explicit = fromDeclaredContext(index, row, true);
      if (explicit) return explicit;
    }
    const fast = root ? reconstructFromTopology(index, row, root) : null;
    if (fast) return fast;
    const explicit = index.roots.length ? fromDeclaredContext(index, row) : null;
    if (explicit) return explicit;
    return fallbackSentence(index, row);
  }

  function fallbackSentence(index, row, diagnosticOnly = false) {
    const active = { ...row, __ptContext: parseRowContext(row), __rowIndex: rowIndex(row) ?? index.rowPos.get(row) };
    const sentence = (isTemplateRow(row) && reconstructUnresolvedBodyRow(active)) || reconstructFallbackRow(active);
    const version = index.versions.get(row) || 0;
    if (sentence) {
      sentence.sentenceAST = standaloneAST(sentence);
      sentence.version = version;
      if (diagnosticOnly) sentence.__authorDiagnosticOnly = true;
    }
    index.rendered.set(row, { sentence, owner: row, version });
    return sentence;
  }

  function rebuildCurrent(fileOrRows, current, options = {}) {
    const rows = Array.isArray(fileOrRows) ? fileOrRows : normaliseRows(fileOrRows);
    const index = [options.fastIndex, options.lookup, fastIndexes.get(rows)]
      .find(candidate => candidate?.valid && candidate.rows === rows) || buildFastIndex(rows);
    const active = activeRow(index, current);
    return active ? sentenceForRow(index, active) : null;
  }

  const battlePosition = /^(.*situationContent\.[^.]+)\.(?:formatStrings\.(\d+)|(plays\.(playerLines|monsterLines)\.[^.]+))\.(\d+)\.(\d+)(?:\.|$)/;
  const battleRoundIndexes = new WeakMap();

  function battleRounds(index) {
    if (battleRoundIndexes.has(index)) return battleRoundIndexes.get(index);
    const scenes = new Map(), positions = new Map();
    for (const row of index.byPosition) {
      if (!row) continue;
      const match = rowKey(row).match(battlePosition);
      if (!match) continue;
      const [, name, group, play, side, variant, line] = match;
      const key = compositeKey(rowFileIdentity(row), name);
      if (!scenes.has(key)) scenes.set(key, { formats: [], playerLines: [], monsterLines: [] });
      const scene = scenes.get(key);
      const rounds = scene[side || 'formats'];
      const id = [play || group, variant, line].join('.');
      let round = rounds.find(item => item.id === id);
      if (!round) {
        round = { id, side, rows: [] };
        rounds.push(round);
      }
      round.rows.push(row);
      positions.set(row, { scene, round, rounds });
    }
    for (const scene of scenes.values()) {
      scene.formats.sort((a, b) => a.id.localeCompare(b.id, 'en', { numeric: true }));
    }
    battleRoundIndexes.set(index, positions);
    return positions;
  }

  function battleExample(node, selected) {
    if (node.silent) return '';
    if (node.children) return glueParts(node.children.map(part => battleExample(part, selected)));
    if (!node.options) return serializeBraceExpr(node);
    const contains = part => part.row?.key === selected || part.ownerRow?.key === selected
      || (part.children || part.options || []).some(contains);
    return battleExample(node.options.find(contains) || node.options[0], selected);
  }

  function battleContext(index, current) {
    const row = index?.valid && activeRow(index, current);
    if (!row || !isFightRow(row)) return null;
    const position = battleRounds(index).get(row);
    if (!position) return null;
    const { scene, round, rounds } = position;
    const describe = item => {
      if (!item) return null;
      const sentences = [...new Set(item.rows.map(part => sentenceForRow(index, part)).filter(Boolean))]
        .sort((left, right) => rowKey(left.row).localeCompare(rowKey(right.row), 'en', { numeric: true }));
      const complete = sentences.map(completeSentenceView);
      const ast = sentences.map(sentence => sentence.sentenceAST || standaloneAST(sentence));
      return {
        id: item.id, rows: item.rows, sentences,
        english: complete.map(view => view.english).join(''),
        chinese: complete.map(view => view.chinese).join(''),
        sentenceAST: {
          english: sequenceNode(ast.map(tree => tree.english)),
          chinese: sequenceNode(ast.map(tree => tree.chinese)),
        },
      };
    };
    const selected = rowKey(row);
    const at = rounds.indexOf(round);
    const result = { previous: describe(rounds[at - 1]), current: describe(round), next: describe(rounds[at + 1]) };
    const sample = view => battleExample(view.sentenceAST.chinese, selected);
    result.play = Boolean(round.side);
    if (round.side) {
      const marker = round.side === 'playerLines' ? '[PLAYER TEXT]' : '[MONSTER TEXT]';
      for (const format of scene.formats) {
        const view = describe(format);
        if (!view.chinese.includes(marker)) continue;
        result.format = view;
        break;
      }
    }
    const skeleton = result.format || result.current;
    const example = sample(skeleton).replace(/\[(PLAYER|MONSTER) TEXT\]/g, (tag, actor) => {
      const side = actor.toLowerCase() + 'Lines';
      const line = round.side === side ? result.current : describe(scene[side][0]);
      return line ? sample(line) : tag;
    });
    if (example && example !== result.current.chinese) result.example = example;
    return result;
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
        if (!sentence.__authorDiagnosticOnly) result.push(sentence);
        else if (sentence.authorTargetIssues.length) index.authorDiagnostics.push(sentence);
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
    const explicitBindings = Array.isArray(sentence?.slotBindings) ? sentence.slotBindings : [];
    const slots = explicitBindings.length ? [...explicitBindings].sort((a, b) => a.sourceIndex - b.sourceIndex)
      : (context.slots || []);
    let enricher = null;
    const enrich = member => {
      if (!enricher) enricher = createSlotRowEnricher(allRows);
      return enricher(member);
    };
    const mapped = slots.map((slot, offset) => {
      const candidates = slot.rows ? uniqueSlotRows(slot.rows.flatMap(enrich)) : [];
      const expression = slot.expression ?? slot.sourceExpression;
      return {
        token: slot.token,
        expression,
        sourceExpression: slot.sourceExpression ?? expression,
        targetExpression: slot.targetExpression ?? '',
        sourceIndex: slot.sourceIndex ?? offset,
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
    const direct = (entry[entry.language || 'english'] || entry.english || entry.chinese)?.node;
    if (direct?.sentenceNode) return [direct.row || direct.ownerRow || sentence.row].filter(Boolean);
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
    const warning = sentence?.untranslatedEnglishWarning;
    if (sentence && sentence.__body) {
      const english = typeof sentence.englishComplete === 'string' ? sentence.englishComplete : text(sentence.englishComplete);
      return {
        english: sentence.fallbackStatus === 'source-template' ? withoutEmptyBranchMarkers(english) : english,
        chinese: typeof sentence.chineseComplete === 'string' ? sentence.chineseComplete : text(sentence.chineseComplete),
        ...(warning && { warning }),
      };
    }
    const template = sentence && sentence.kind === 'template';
    const english = text(field(sentence, template ? ['englishComplete'] : ['englishComplete', 'source', 'fullSentence', 'full'], ''));
    return {
      english: sentence?.__body && sentence.fallbackStatus === 'source-template'
        ? withoutEmptyBranchMarkers(english) : english,
      // Keep the token-bearing template for flow topology. The readable
      // Chinese sentence is the later template-plus-leaves merge result.
      chinese: text(field(sentence, template ? ['chineseComplete'] : ['chineseComplete', 'translation', 'translated'], '')),
      ...(warning && { warning }),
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
    battleContext,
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







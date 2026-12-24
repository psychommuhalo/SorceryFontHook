// sorcery-paratranz-review:module=40-flow

(function installFlow(host) {
  'use strict';
  const { TOKEN_RE, SLOT_LINE_RE, safeSourceExpression, effectiveStage, approvedEmpty,
    rowUsesTranslation, normalizeTargetText } =
    host.SorceryParaTranz?.sentences || require('./30-sentences.js');
  const { rowIdentity, sameRow, compositeKey } =
    host.SorceryParaTranz?.core || require('./15-core.js');

  function fastMatchingBrace(source, start) {
    if (source.charCodeAt(start) !== 123) return -1;
    let depth = 0;
    const len = source.length;
    for (let i = start; i < len; i++) {
      const c = source.charCodeAt(i);
      if (c === 123) depth++;
      else if (c === 125 && --depth === 0) return i;
    }
    return -1;
  }

  function fastIsBranchOpening(source, index) {
    if (source.charCodeAt(index) !== 123 || source.charCodeAt(index + 1) !== 123) return false;
    const close = fastMatchingBrace(source, index + 1);
    return close >= 0 && source.charCodeAt(close + 1) === 125;
  }

  function parse(source) {
    if (typeof source !== 'string') throw new TypeError('sentence source must be a string');
    const len = source.length;
    if (len === 0) {
      return {
        type: 'sequence', children: [],
        templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
      };
    }
    if (source.indexOf('{') < 0 && source.indexOf('}') < 0 && source.indexOf('⟦') < 0) {
      return {
        type: 'sequence',
        children: [{
          type: 'text', value: source, fixed: true, opaqueReference: false,
          templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
        }],
        templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
      };
    }
    let position = 0;

    function parseSequence(stop, opening) {
      const children = [];
      let litStart = position;
      const flush = () => {
        if (position > litStart) {
          children.push({
            type: 'text', value: source.slice(litStart, position), fixed: true, opaqueReference: false,
            templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
          });
        }
      };
      while (position < len) {
        const code = source.charCodeAt(position);
        if (stop) {
          if (code === 124) break;
          if (stop === 'choice' ? code === 125 : (code === 125 && source.charCodeAt(position + 1) === 125)) break;
        }
        if (code === 0x27e6) {
          flush();
          const end = source.indexOf('⟧', position + 1);
          if (end < 0) throw new SyntaxError(`Unbalanced token at position ${position}`);
          children.push({
            type: 'token', value: source.slice(position + 1, end), raw: source.slice(position, end + 1), opaqueReference: false,
            templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
          });
          position = end + 1;
          litStart = position;
        } else if (code === 123) {
          flush();
          let matchedOpaque = false;
          if (source.charCodeAt(position + 1) === 66 && source.startsWith('{BuildingBlock:', position)) {
            let k = position + 15;
            while (k < len) {
              const kc = source.charCodeAt(k);
              if (kc === 123 || kc === 125) break;
              k++;
            }
            if (k > position + 15 && k < len && source.charCodeAt(k) === 125) {
              children.push({
                type: 'text', value: source.slice(position, k + 1), fixed: true, opaqueReference: true,
                templateToken: '', templateIndex: null, templateColor: '', templateRows: [], templateOwners: null,
              });
              position = k + 1;
              litStart = position;
              matchedOpaque = true;
            }
          }
          if (!matchedOpaque) {
            children.push(parseDelimited(fastIsBranchOpening(source, position) ? 'branch' : 'choice', position));
            litStart = position;
          }
        } else {
          if (code === 125 && !stop) throw new SyntaxError(`Unbalanced "}" at position ${position}`);
          position++;
        }
      }
      if (stop && position >= len) throw new SyntaxError(`Unbalanced "{" at position ${opening}`);
      flush();
      return {
        type: 'sequence', children,
        templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
      };
    }

    function parseDelimited(kind, opening) {
      const options = [];
      const width = kind === 'branch' ? 2 : 1;
      position += width;
      do {
        options.push(parseSequence(kind, opening));
      } while (source.charCodeAt(position) === 124 && ++position);
      position += width;
      return {
        type: kind, options,
        templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
      };
    }

    return parseSequence(null, -1);
  }

  function serialize(ast) {
    if (!ast || typeof ast !== 'object') throw new TypeError('AST node is required');
    const type = ast.type;
    if (type === 'text') return String(ast.value ?? '');
    if (type === 'token') return `⟦${String(ast.value ?? '')}⟧`;
    if (type === 'sequence') {
      const children = ast.children;
      if (!children || !children.length) return '';
      if (children.length === 1) return serialize(children[0]);
      let out = '';
      for (let i = 0; i < children.length; i++) out += serialize(children[i]);
      return out;
    }
    if (type === 'choice' || type === 'branch') {
      const options = ast.options;
      let out = type === 'branch' ? '{{' : '{';
      if (options) {
        for (let i = 0; i < options.length; i++) {
          if (i) out += '|';
          out += serialize(options[i]);
        }
      }
      return out + (type === 'branch' ? '}}' : '}');
    }
    throw new TypeError(`Unknown AST node type: ${type}`);
  }

  function fastHasCjkOutsideTokens(value) {
    if (value == null) return false;
    const source = typeof value === 'string' ? value : String(value);
    const len = source.length;
    for (let i = 0; i < len; i++) {
      const code = source.charCodeAt(i);
      if (code < 0x27e6) continue;
      if (code === 0x27e6) {
        let j = i + 1;
        while (j < len) {
          const jc = source.charCodeAt(j);
          if (jc === 0x27e7) {
            if (j > i + 1) i = j;
            break;
          }
          if (jc === 0x27e6) {
            i = j - 1;
            break;
          }
          j++;
        }
        continue;
      }
      if ((code >= 0x4e00 && code <= 0x9fff)
        || (code >= 0x3400 && code <= 0x4dbf)
        || (code >= 0xf900 && code <= 0xfaff)) return true;
    }
    return false;
  }

  function fastSafeSourceExpression(value) {
    if (value == null) return '';
    const candidate = (typeof value === 'string' ? value : String(value)).trim();
    if (!candidate) return '';
    return fastHasCjkOutsideTokens(candidate) ? '' : candidate;
  }

  function fastExtractTokens(text) {
    if (!text) return [];
    const source = typeof text === 'string' ? text : String(text);
    const first = source.indexOf('⟦');
    if (first < 0) return [];
    const tokens = [];
    const len = source.length;
    let i = first;
    while (i < len) {
      const open = source.indexOf('⟦', i);
      if (open < 0) break;
      let j = open + 1;
      while (j < len) {
        const jc = source.charCodeAt(j);
        if (jc === 0x27e7) {
          if (j > open + 1) tokens.push(source.slice(open, j + 1));
          i = j + 1;
          break;
        }
        if (jc === 0x27e6) {
          i = j;
          break;
        }
        j++;
      }
      if (j >= len) break;
    }
    return tokens;
  }

  function stripTokenBraces(token) {
    const len = token.length;
    if (len >= 2 && token.charCodeAt(0) === 0x27e6 && token.charCodeAt(len - 1) === 0x27e7) {
      return token.slice(1, len - 1);
    }
    return token.replace(/^⟦|⟧$/g, '');
  }

  function cloneAst(node) {
    if (!node || typeof node !== 'object') return node;
    const copy = { ...node };
    if (Array.isArray(node.templateRows)) copy.templateRows = node.templateRows.slice();
    if (Array.isArray(node.templateOwners)) copy.templateOwners = node.templateOwners.slice();
    if (node.type === 'sequence' && node.children) {
      const len = node.children.length;
      const children = new Array(len);
      for (let i = 0; i < len; i++) children[i] = cloneAst(node.children[i]);
      copy.children = children;
    } else if ((node.type === 'choice' || node.type === 'branch') && node.options) {
      const len = node.options.length;
      const options = new Array(len);
      for (let i = 0; i < len; i++) options[i] = cloneAst(node.options[i]);
      copy.options = options;
    }
    return copy;
  }

  const childTokenCache = new WeakMap();
  const measureContextByDoc = new WeakMap();
  const fontWidthCache = new Map();
  let markerSerial = 0;
  const LANGUAGE_MODE_KEY = 'sorcery-paratranz-flow-bilingual';
  const privateGet = typeof GM_getValue !== 'undefined' ? GM_getValue : null;
  const privateSet = typeof GM_setValue !== 'undefined' ? GM_setValue : null;
  function loadLanguageMode() {
    try { return privateGet?.(LANGUAGE_MODE_KEY, false) === true ? 'bilingual' : 'chinese'; }
    catch (_) { return 'chinese'; }
  }
  function saveLanguageMode(mode) {
    try { privateSet?.(LANGUAGE_MODE_KEY, mode === 'bilingual'); } catch (_) { /* private storage is optional */ }
  }
  const viewStateByContainer = new WeakMap();
  const externalScrollCleanupByContainer = new WeakMap();
  const TEMPLATE_COLORS = [
    '#d97757', '#6a9bcc', '#788c5d', '#b08ac4', '#c49a5a',
    '#5f9f91', '#c77784', '#8b8fc7', '#a37c65', '#6f9f70',
  ];

  /**
   * Parse the small sentence language used by the Sorcery translation files.
   *
   *   {one|two}       a choice
   *   {{one|two}}     a sentence/branch choice (kept separate for UI styling)
   *   ⟦name⟧          a runtime token
   *
   * Ordinary text is deliberately retained verbatim and marked `fixed`; this
   * means a preview can show punctuation and whitespace instead of making a
   * skeleton out of untranslated records.
   */
  function asAst(value) {
    return typeof value === 'string' ? parse(value) : value;
  }

  // The selected ParaTranz row can be newer than the sentence snapshot that
  // was used to build the panel.  Keep that row as a small, exact overlay;
  // never use its English text as a project-wide lookup key.  Split upload
  // parts are transport names, so they compare by their logical route here.
  function overlayText(value) {
    return String(value ?? '').replace(/\r\n?/g, '\n').trim();
  }

  function overlayOriginal(row) {
    return overlayText(rowIdentity(row).original);
  }

  function rowTargetValue(row) {
    return rowUsesTranslation(row) ? overlayText(normalizeTargetText(row)) : overlayOriginal(row);
  }

  function exactOverlayRow(left, right, universe = null) {
    return sameRow(left, right, { universe, requireSource: true });
  }

  function currentRowOverlay(options = {}) {
    const value = options.currentRowOverlay || options.currentRow || options.activeRow || options.rowOverlay;
    return value && typeof value === 'object' ? value : null;
  }

  function textNodeRecords(ast) {
    const result = [];
    const visit = (node, path) => {
      if (!node || typeof node !== 'object') return;
      if (node.type === 'text' && !node.opaqueReference) {
        result.push({ node, path, value: overlayText(node.value) });
        return;
      }
      const children = node.type === 'sequence' ? node.children : (node.type === 'choice' || node.type === 'branch' ? node.options : []);
      (children || []).forEach((child, index) => visit(child, `${path}/${node.type === 'sequence' ? child.type : 'option'}:${index}`));
    };
    visit(ast, 'root');
    return result;
  }

  function nodeAtPath(ast, wantedPath) {
    let found = null;
    const visit = (node, path) => {
      if (!node || found) return;
      if (path === wantedPath) { found = node; return; }
      const children = node.type === 'sequence' ? node.children : (node.type === 'choice' || node.type === 'branch' ? node.options : []);
      (children || []).forEach((child, index) => visit(child, `${path}/${node.type === 'sequence' ? child.type : 'option'}:${index}`));
    };
    visit(ast, 'root');
    return found;
  }

  // Update one target-expression leaf by the source AST path owned by the
  // exact row.  This preserves all fixed text and choice topology while
  // allowing a freshly selected punctuation/leaf translation to appear in a
  // graph built from an older cached sentence.
  function overlayBindingTarget(binding, overlay, universe = null) {
    const identityRows = Array.isArray(binding?.__overlayRows) ? binding.__overlayRows : binding?.rows;
    if (!overlay || !Array.isArray(identityRows) || !identityRows.some(row => exactOverlayRow(row, overlay, universe || identityRows))) {
      return binding?.targetExpression ?? '';
    }
    const sourceExpression = String(binding.sourceExpression ?? binding.expression ?? '');
    const targetExpression = String(binding.targetExpression ?? '');
    if (!sourceExpression || !targetExpression) return targetExpression;
    let sourceAst;
    let targetAst;
    try {
      sourceAst = parse(sourceExpression);
      targetAst = parse(targetExpression);
    } catch (_) {
      return targetExpression;
    }
    const sourceRecords = textNodeRecords(sourceAst);
    const targetRecords = textNodeRecords(targetAst);
    const selectedRow = identityRows.find(row => exactOverlayRow(row, overlay, universe || identityRows));
    if (!selectedRow) return targetExpression;
    const original = overlayOriginal(selectedRow);
    if (!original) return targetExpression;

    // A translated template is allowed to reorder alternatives.  Its AST path
    // therefore is not the identity of a leaf: `{same|other}` may become
    // `{另一个|相同}`.  Establish the selected occurrence on the source side
    // only to verify that the row is represented, then bind the target leaf by
    // the exact row's old target value.  If equal target values make that
    // correspondence ambiguous, leave the cached expression untouched rather
    // than painting a sibling leaf.
    const sourceMatches = sourceRecords.filter(record => record.value === original);
    const sourceRows = identityRows.filter(row => overlayOriginal(row) === original);
    const sourceOccurrence = sourceRows.indexOf(selectedRow);
    if (!sourceMatches.length || sourceOccurrence < 0 || sourceOccurrence >= sourceMatches.length) return targetExpression;
    const oldTarget = rowTargetValue(selectedRow);
    const targetMatches = targetRecords.filter(record => record.value === oldTarget);
    let targetRecord = null;
    if (targetMatches.length === 1) {
      targetRecord = targetMatches[0];
    } else if (targetMatches.length > 1) {
      const targetRows = sourceRows.filter(row => rowTargetValue(row) === oldTarget);
      const targetOccurrence = targetRows.indexOf(selectedRow);
      if (targetRows.length === targetMatches.length && targetOccurrence >= 0) {
        targetRecord = targetMatches[targetOccurrence];
      }
    }
    if (!targetRecord || targetRecord.node.type !== 'text') return targetExpression;
    targetRecord.node.value = rowTargetValue({ ...selectedRow, ...overlay });
    return serialize(targetAst);
  }

  function nodePath(parent, node, index) {
    return `${parent}/${node.type}:${index}`;
  }

  function collectLeaves(ast) {
    const leaves = [];
    function visit(node, path) {
      if (!node) return;
      const type = node.type;
      if (type === 'text' || type === 'token') {
        leaves.push({
          path,
          type,
          value: String(node.value ?? ''),
          templateToken: String(node.templateToken ?? ''),
          templateIndex: Number.isInteger(node.templateIndex) ? node.templateIndex : null,
          templateColor: String(node.templateColor ?? ''),
          templateRows: Array.isArray(node.templateRows) ? node.templateRows : [],
          node,
        });
        return;
      }
      if (type === 'sequence') {
        const children = node.children;
        if (children) {
          for (let i = 0; i < children.length; i++) {
            const child = children[i];
            visit(child, `${path}/${child.type}:${i}`);
          }
        }
        return;
      }
      if (type === 'choice' || type === 'branch') {
        const options = node.options;
        if (options) {
          for (let i = 0; i < options.length; i++) {
            visit(options[i], `${path}/option:${i}`);
          }
        }
      }
    }
    visit(ast, 'root');
    return leaves;
  }

  function escape(value) {
    return String(value ?? '').replace(/[&<>"']/g, (character) => ({
      '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
    }[character]));
  }

  function labelsFor(english, chinese, mode) {
    const display = (leaf) => {
      const value = leaf ? String(leaf.value ?? '') : '';
      return leaf?.type === 'token' && value ? `⟦${value}⟧` : value;
    };
    const e = display(english);
    const c = display(chinese);
    if (mode === 'english' || mode === 'source') return e || '[空]';
    if (mode === 'chinese' || mode === 'translation') return c || '[缺失]';
    if (e && c) return `${e}\n${c}`;
    return e || c || '[空]';
  }

  function synchronizedLeaves(source, target) {
    // Paths are language-local layout coordinates.  Once a translator moves a
    // slot or an alternative, equal paths point at different leaves.  The
    // template expansion marks both trees with the same exact row object (or
    // its stable API identity); use that binding identity and never a
    // cross-language path/index fallback.
    const objectIds = new WeakMap();
    const rowKeys = new WeakMap();
    let nextObjectId = 1;
    const computeRowKey = row => {
      if (!row || typeof row !== 'object') return '';
      const { route: file, id: identifier, index: occurrence, key, original } = rowIdentity(row);
      // A key/source pair without an occurrence locator is not enough for an
      // exact binding: repeated ParaTranz rows can legitimately share both.
      // The source/target trees share the same row object, so object identity
      // is the lossless fallback; stable API id/occurrence locators work across
      // independently cloned row objects.
      if (identifier) return compositeKey('id', file, identifier);
      if (occurrence !== null) {
        return compositeKey('occurrence', file, key, overlayText(original), occurrence);
      }
      if (!objectIds.has(row)) objectIds.set(row, nextObjectId++);
      return `object:${objectIds.get(row)}`;
    };
    const rowKey = row => {
      if (!row || typeof row !== 'object') return '';
      if (!rowKeys.has(row)) rowKeys.set(row, computeRowKey(row));
      return rowKeys.get(row);
    };
    const leafKey = leaf => {
      const rows = Array.isArray(leaf?.node?.templateRows) ? leaf.node.templateRows : [];
      if (rows.length) return `rows:${rows.map(rowKey).join('\u0001')}`;
      if (leaf?.type === 'token') return `token:${String(leaf.value ?? '')}`;
      return '';
    };
    const targetByKey = new Map();
    for (const leaf of target) {
      const key = leafKey(leaf);
      if (!key) continue;
      if (!targetByKey.has(key)) targetByKey.set(key, []);
      targetByKey.get(key).push(leaf);
    }
    const claimed = new Set();
    return source.map((leaf, index) => ({
      english: leaf,
      chinese: (() => {
        const key = leafKey(leaf);
        if (!key) return null;
        const candidates = targetByKey.get(key) || [];
        const match = candidates.find(item => !claimed.has(item));
        if (match) claimed.add(match);
        return match || null;
      })(),
    })).concat(source.length ? [] : target.map((leaf) => ({ english: null, chinese: leaf })));
  }

  function canonicalToken(value) {
    const token = String(value || '').trim();
    if (!token) return '';
    return token.charCodeAt(0) === 0x27e6 ? token : `⟦${stripTokenBraces(token)}⟧`;
  }

  function literalValue(value) {
    const s = typeof value === 'string' ? value : String(value ?? '');
    if (s.indexOf('<') < 0) return s.trim();
    return s.replace(/^(?:\s*<br\s*\/?>)+|(?:<br\s*\/?>\s*)+$/gi, '').trim();
  }

  function rowText(row, keys) {
    for (let i = 0; i < keys.length; i++) if (row?.[keys[i]] != null) return String(row[keys[i]]);
    return '';
  }

  function childToken(row) {
    if (row && typeof row === 'object') {
      const cached = childTokenCache.get(row);
      if (cached !== undefined) return cached;
    }
    const ctx = row?.__ptContext || (row?.context && typeof row.context === 'object' ? row.context : null);
    let token = ctx?.tokens?.[0] || ctx?.slots?.[0]?.token || '';
    if (!token && typeof row?.context === 'string') {
      const lines = row.context.split('\n');
      for (let i = 0; i < lines.length; i++) {
        const match = lines[i].trim().match(SLOT_LINE_RE);
        if (match) { token = match[1]; break; }
      }
    }
    const stripped = stripTokenBraces(String(token));
    if (row && typeof row === 'object') childTokenCache.set(row, stripped);
    return stripped;
  }

  function markOwnerSubtree(node, owner) {
    if (!node || !owner) return node;
    if (node.templateOwners) node.templateOwners.push(owner);
    else node.templateOwners = [owner];
    const type = node.type;
    if (type === 'sequence') {
      const list = node.children;
      if (list) for (let i = 0; i < list.length; i++) markOwnerSubtree(list[i], owner);
    } else if (type === 'choice' || type === 'branch') {
      const list = node.options;
      if (list) for (let i = 0; i < list.length; i++) markOwnerSubtree(list[i], owner);
    }
    return node;
  }

  function markTemplateRowsOnly(node, metadata, expressionField, rowCursors) {
    if (!node || typeof node !== 'object') return node;
    const type = node.type;
    if (type === 'text') {
      if (!node.templateRows?.length) {
        const value = literalValue(node.value);
        let rowsByValue = metadata.literalRows.get(expressionField);
        if (!rowsByValue) {
          metadata.literalRows.set(expressionField, rowsByValue = new Map());
          const rows = metadata.rows;
          const isTarget = expressionField === 'targetExpression';
          for (let i = 0; i < rows.length; i++) {
            const row = rows[i];
            const wording = isTarget ? rowTargetValue(row) : rowText(row, ['original', 'source']);
            const key = literalValue(wording);
            let list = rowsByValue.get(key);
            if (!list) rowsByValue.set(key, list = []);
            list.push(row);
          }
        }
        const candidates = rowsByValue.get(value);
        const cursor = rowCursors.get(value) || 0;
        if (candidates?.[cursor]) node.templateRows = [candidates[cursor]];
        rowCursors.set(value, cursor + 1);
      }
      return node;
    }
    if (type === 'sequence') {
      const list = node.children;
      if (list) for (let i = 0; i < list.length; i++) markTemplateRowsOnly(list[i], metadata, expressionField, rowCursors);
    } else if (type === 'choice' || type === 'branch') {
      const list = node.options;
      if (list) for (let i = 0; i < list.length; i++) markTemplateRowsOnly(list[i], metadata, expressionField, rowCursors);
    }
    return node;
  }

  function markTemplateFull(node, metadata, expressionField, rowCursors) {
    if (!node || typeof node !== 'object') return node;
    const type = node.type;
    if (type === 'text' && !node.templateRows?.length && metadata.rows.length) {
      const value = literalValue(node.value);
      let rowsByValue = metadata.literalRows.get(expressionField);
      if (!rowsByValue) {
        metadata.literalRows.set(expressionField, rowsByValue = new Map());
        const rows = metadata.rows;
        const isTarget = expressionField === 'targetExpression';
        for (let i = 0; i < rows.length; i++) {
          const row = rows[i];
          const wording = isTarget ? rowTargetValue(row) : rowText(row, ['original', 'source']);
          const key = literalValue(wording);
          let list = rowsByValue.get(key);
          if (!list) rowsByValue.set(key, list = []);
          list.push(row);
        }
      }
      const candidates = rowsByValue.get(value);
      const cursor = rowCursors.get(value) || 0;
      if (candidates?.[cursor]) node.templateRows = [candidates[cursor]];
      rowCursors.set(value, cursor + 1);
    }
    node.templateToken = metadata.name;
    node.templateIndex = metadata.sourceIndex;
    node.templateColor = metadata.color;
    if (!node.templateRows) node.templateRows = [];
    if (type === 'sequence') {
      const list = node.children;
      if (list) for (let i = 0; i < list.length; i++) markTemplateFull(list[i], metadata, expressionField, rowCursors);
    } else if (type === 'choice' || type === 'branch') {
      const list = node.options;
      if (list) for (let i = 0; i < list.length; i++) markTemplateFull(list[i], metadata, expressionField, rowCursors);
    }
    return node;
  }

  function expandedBodySource(row) {
    const ctx = row?.__ptContext || (row?.context && typeof row.context === 'object' ? row.context : null) || (() => {
      const raw = String(row?.context || '');
      const sourceExpression = safeSourceExpression(
        raw.match(/(?:^|\n)\s*Source expression\s*[:：]\s*(.*)/i)?.[1]
          || raw.match(/(?:^|\n)\s*完整句子\s*[:：]\s*(.*)/)?.[1] || '',
        row?.original,
      );
      const slots = raw.split('\n').map(line => line.trim().match(SLOT_LINE_RE)).filter(Boolean)
        .map(match => ({ token: match[1], expression: match[2] }))
        .filter(slot => slot.expression && !fastHasCjkOutsideTokens(slot.expression));
      return { sourceExpression, fullSentence: sourceExpression || String(row?.original || ''), slots };
    })();
    let source = safeSourceExpression(
      ctx?.sourceExpression,
      safeSourceExpression(ctx?.fullSentence, row?.original),
    );
    const slots = Array.isArray(ctx?.slots) ? ctx.slots : [];
    for (let i = 0; i < slots.length; i++) {
      const slot = slots[i];
      if (!slot?.token || !slot?.expression) continue;
      const expression = fastSafeSourceExpression(slot.expression);
      if (!expression) continue;
      source = source.split(String(slot.token)).join(expression);
    }
    return source;
  }

  function annotateChildren(root, children) {
    if (!Array.isArray(children) || !children.length) return root;
    const shapes = new WeakMap();
    const shapeIds = new Map([['text', 1], ['token', 2]]);
    const knownChildren = new Map();
    const nodeShape = node => {
      if (!node || typeof node !== 'object') return 0;
      const cached = shapes.get(node);
      if (cached !== undefined) return cached;
      const list = node.type === 'sequence' ? node.children : node.options;
      let key;
      if (list) {
        let parts = '';
        for (let i = 0; i < list.length; i++) parts += (i ? ',' : '') + nodeShape(list[i]);
        key = `${node.type}:${parts}`;
      } else key = node.type;
      let shape = shapeIds.get(key);
      if (shape === undefined) shapeIds.set(key, shape = shapeIds.size + 1);
      shapes.set(node, shape);
      return shape;
    };
    for (let c = 0; c < children.length; c++) {
      const child = children[c];
      if (!knownChildren.has(child)) {
        const source = expandedBodySource(child);
        let shape = 0;
        try { if (source) shape = nodeShape(parse(source)); } catch (_) { /* malformed child source */ }
        knownChildren.set(child, { source, shape });
      }
      const { source, shape } = knownChildren.get(child);
      if (!shape) continue;
      let match;
      let ambiguous = false;
      const path = [];
      const visit = node => {
        if (!node || typeof node !== 'object') return;
        if (nodeShape(node) === shape && serialize(node) === source) {
          if (match) ambiguous = true;
          else match = path.slice();
        }
        const field = node.type === 'sequence' ? 'children' : 'options';
        const list = node[field];
        if (list) {
          for (let i = 0; i < list.length; i++) {
            if (ambiguous) return;
            path.push(field, i);
            visit(list[i]);
            path.length -= 2;
          }
        }
      };
      visit(root);
      if (!match || ambiguous) continue;
      let targetNode = root;
      for (let depth = 0; depth < match.length; depth += 2) {
        targetNode = targetNode[match[depth]][match[depth + 1]];
      }
      markOwnerSubtree(targetNode, { row: child || null, token: childToken(child) });
    }
    return root;
  }

  function exactSubtreePath(root, value, normalized) {
    const wanted = overlayText(value);
    if (!wanted) return null;
    const matches = [];
    const path = [];
    const visit = node => {
      const field = node.type === 'sequence' ? 'children' : 'options';
      const count = matches.length;
      const list = node[field];
      if (list) {
        for (let i = 0; i < list.length; i++) {
          path.push(field, i);
          visit(list[i]);
          path.length -= 2;
        }
      }
      if (count !== matches.length) return;
      let current = normalized?.get(node);
      if (current === undefined) {
        current = overlayText(serialize(node));
        normalized?.set(node, current);
      }
      if (current === wanted) matches.push(path.slice());
    };
    visit(root);
    return matches.length === 1 ? matches[0] : null;
  }

  function edgeTextLeaf(node, fromEnd) {
    let cur = node;
    while (cur) {
      if (cur.type === 'text') return cur.value ? cur : null;
      if (cur.type !== 'sequence' || !cur.children?.length) return null;
      const list = cur.children;
      let next = null;
      if (fromEnd) {
        for (let i = list.length - 1; i >= 0; i--) {
          const c = list[i];
          if (c.type !== 'sequence' || c.children?.length) { next = c; break; }
        }
      } else {
        for (let i = 0; i < list.length; i++) {
          const c = list[i];
          if (c.type !== 'sequence' || c.children?.length) { next = c; break; }
        }
      }
      cur = next;
    }
    return null;
  }

  function hasBoundarySpace(node) {
    const first = edgeTextLeaf(node, false);
    if (first) {
      const v = String(first.value ?? '');
      if (v.length && v.charCodeAt(0) <= 32 && /^\s/.test(v)) return true;
    }
    const last = edgeTextLeaf(node, true);
    if (last) {
      const v = String(last.value ?? '');
      if (v.length && v.charCodeAt(v.length - 1) <= 32 && /\s$/.test(v)) return true;
    }
    return false;
  }

  function retainBoundaryWhitespace(replacement, subtree) {
    if (!hasBoundarySpace(subtree) && !hasBoundarySpace(replacement)) return replacement;
    const shown = serialize(subtree);
    const rebuilt = serialize(replacement);
    if (shown === rebuilt || shown.trim() !== rebuilt.trim() || !shown.trim()) return replacement;
    const children = replacement.type === 'sequence' ? replacement.children.slice() : [replacement];
    const prefix = shown.slice(0, shown.length - shown.trimStart().length);
    const suffix = shown.slice(shown.trimEnd().length);
    const first = children[0];
    if (first.type === 'text') children[0] = { ...first, value: prefix + first.value.trimStart() };
    else if (prefix) {
      children.unshift({
        type: 'text', value: prefix, fixed: true, opaqueReference: false,
        templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
      });
    }
    const last = children[children.length - 1];
    if (last.type === 'text') children[children.length - 1] = { ...last, value: last.value.trimEnd() + suffix };
    else if (suffix) {
      children.push({
        type: 'text', value: suffix, fixed: true, opaqueReference: false,
        templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
      });
    }
    return {
      type: 'sequence', children,
      templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
    };
  }

  function isOpaqueBinding(binding) {
    const source = String(binding.sourceExpression || '').trim();
    if (source === binding.token) return true;
    if (source.charCodeAt(0) !== 123 || !source.startsWith('{BuildingBlock:')) return false;
    return /^\{BuildingBlock:[^{}]+\}$/.test(source);
  }

  function templateTopology(options, ancestors = new Set(), topologyCache = new Map()) {
    if (options?.row && ancestors.has(options.row)) return null;
    const isNested = ancestors.size > 0;
    const nestedAncestors = new Set(ancestors);
    if (options?.row) nestedAncestors.add(options.row);
    const context = options?.context;
    const overlay = currentRowOverlay(options);
    const suppliedBindings = Array.isArray(options?.slotBindings) ? options.slotBindings : [];
    const legacySlots = suppliedBindings.length ? [] : (Array.isArray(context?.slots) ? context.slots : []);
    const rawBindings = suppliedBindings.length ? suppliedBindings : legacySlots.map((slot, sourceIndex) => ({
      token: slot.token,
      sourceIndex,
      sourceExpression: slot.expression,
      targetExpression: slot.expression,
      rows: [],
    }));
    if (!rawBindings.length) return null;
    // A source binding is metadata, not a translation field.  Reject a
    // copied Chinese expression before it can be parsed into the English
    // topology; targetExpression remains untouched because Chinese there is
    // the intended translated value.
    const bindings = [];
    for (let i = 0; i < rawBindings.length; i++) {
      const binding = rawBindings[i];
      const source = binding?.sourceExpression ?? binding?.expression ?? '';
      if (fastHasCjkOutsideTokens(source)) continue;
      if (!overlay) {
        bindings.push(binding);
      } else {
        const originalRows = Array.isArray(binding.rows) ? binding.rows : [];
        bindings.push({
          ...binding,
          __overlayRows: originalRows,
          rows: originalRows.map(row => (
            exactOverlayRow(row, overlay, options.rows) ? { ...row, ...overlay } : row
          )),
        });
      }
    }
    if (!bindings.length) return null;
    const tokenSet = new Set();
    let duplicateBindings = null;
    const bindingTokens = new Array(bindings.length);
    for (let i = 0; i < bindings.length; i++) {
      const tok = canonicalToken(bindings[i].token);
      bindingTokens[i] = tok;
      if (!tok) continue;
      if (tokenSet.has(tok)) {
        if (!duplicateBindings) duplicateBindings = new Set();
        duplicateBindings.add(tok);
      } else tokenSet.add(tok);
    }
    if (duplicateBindings) {
      return {
        invalid: {
          code: 'duplicate-slot-binding',
          message: 'duplicate full slot token bindings are not occurrence-safe',
          tokens: [...duplicateBindings],
        },
      };
    }
    const tokenCount = tokenSet.size;
    let duplicateTemplateTokens = null;
    const inspectTemplate = value => {
      if (value == null) return null;
      const found = fastExtractTokens(value);
      const seen = new Set();
      let allKnown = true;
      for (let i = 0; i < found.length; i++) {
        const tok = found[i];
        if (seen.has(tok)) {
          if (!duplicateTemplateTokens) duplicateTemplateTokens = new Set();
          duplicateTemplateTokens.add(tok);
        } else seen.add(tok);
        if (!tokenSet.has(tok)) allKnown = false;
      }
      return { foundLen: found.length, uniqueCount: seen.size, allKnown };
    };
    const seenSource = new Set();
    const rawSourceList = [
      context?.sourceExpression,
      options.sourceTemplate,
      options.row?.original,
      options.originalTemplate,
      options.original,
    ];
    let sourceTemplate;
    for (let i = 0; i < rawSourceList.length; i++) {
      const safe = fastSafeSourceExpression(rawSourceList[i]);
      if (!safe || seenSource.has(safe)) continue;
      seenSource.add(safe);
      const info = inspectTemplate(safe);
      if (sourceTemplate === undefined && info.foundLen === tokenCount && info.uniqueCount === tokenCount && info.allKnown) {
        sourceTemplate = safe;
      }
    }
    const rootOverlay = overlay && exactOverlayRow(options.row, overlay, options.rows) ? overlay : null;
    const targetRow = rootOverlay ? { ...options.row, ...rootOverlay } : options.row;
    const approved = effectiveStage(targetRow) > 0;
    const seenTarget = new Set();
    let targetTemplate;
    if (approvedEmpty(targetRow)) {
      seenTarget.add('');
      const info = inspectTemplate('');
      if ((approved || info.foundLen === tokenCount) && info.uniqueCount === info.foundLen && info.allKnown) {
        targetTemplate = '';
      }
    }
    const rawTargetList = [
      rootOverlay && (rowUsesTranslation(targetRow) ? normalizeTargetText(targetRow) : sourceTemplate),
      options.displayTemplate,
      options.targetTemplate,
      options.templateTranslation,
      options.slotTemplate,
    ];
    for (let i = 0; i < rawTargetList.length; i++) {
      const cand = rawTargetList[i];
      if (!cand || seenTarget.has(cand)) continue;
      seenTarget.add(cand);
      const info = inspectTemplate(cand);
      if (targetTemplate === undefined && (approved || info.foundLen === tokenCount)
        && info.uniqueCount === info.foundLen && info.allKnown) {
        targetTemplate = cand;
      }
    }
    if (duplicateTemplateTokens) {
      return {
        invalid: {
          code: 'duplicate-template-token',
          message: 'duplicate full template token occurrences are not occurrence-safe',
          tokens: [...duplicateTemplateTokens],
        },
      };
    }
    const translatedTemplate = String(targetTemplate ?? sourceTemplate ?? '');
    if (!sourceTemplate) return null;
    const slotMap = new Map();
    for (let bindingIndex = 0; bindingIndex < bindings.length; bindingIndex++) {
      const binding = bindings[bindingIndex];
      const token = bindingTokens[bindingIndex];
      if (!token || slotMap.has(token)) continue;
      const sourceIndex = Number.isInteger(binding.sourceIndex) ? binding.sourceIndex : bindingIndex;
      const sourceExpression = String(binding.sourceExpression ?? binding.expression ?? '');
      const targetExpression = Object.prototype.hasOwnProperty.call(binding, 'targetExpression')
        ? String(binding.targetExpression ?? '') : sourceExpression;
      slotMap.set(token, {
        token,
        sourceExpression,
        targetExpression: overlay
          ? overlayBindingTarget({ ...binding, sourceExpression, targetExpression }, overlay, options.rows) : targetExpression,
        sourceIndex,
        name: stripTokenBraces(token),
        color: templateColor(sourceIndex),
        rows: Array.isArray(binding.rows) ? binding.rows : [],
        literalRows: new Map(),
        childBodies: Array.isArray(binding.childBodies) ? binding.childBodies : [],
        childBodyPaths: binding.childBodyPaths,
        childTargetBodyPaths: binding.childTargetBodyPaths,
        childBindings: binding.childBindings,
      });
    }

    const markTemplate = (node, metadata, expressionField) => {
      if (isNested) {
        return metadata.rows.length ? markTemplateRowsOnly(node, metadata, expressionField, new Map()) : node;
      }
      return markTemplateFull(node, metadata, expressionField, metadata.rows.length ? new Map() : null);
    };

    const childPath = (node, metadata, row, target, value, normalized) => {
      const paths = target ? metadata.childTargetBodyPaths : metadata.childBodyPaths;
      if (target && options.opaqueDisplay && !paths?.has(row)) {
        const path = metadata.childBodyPaths?.get(row);
        if (path) {
          let subtree = node;
          for (let i = 0; i < path.length; i++) subtree = subtree?.[path[i]];
          if (subtree) return path;
        }
      }
      return paths?.get(row) ?? exactSubtreePath(node, value, normalized);
    };

    function restoreChildReferences(root, metadata, expressionField, skipSet, markedSet, hasOpaque) {
      const childBodies = metadata.childBodies;
      if (!childBodies.length) return root;
      const target = expressionField === 'targetExpression';
      for (let idx = 0; idx < childBodies.length; idx++) {
        const child = childBodies[idx];
        if (skipSet?.has(child)) continue;
        const view = metadata.childBindings?.get(child);
        const paths = target ? metadata.childTargetBodyPaths : metadata.childBodyPaths;
        const path = paths?.get(child) ?? childPath(root, metadata, child, target,
          target ? view?.expandedTarget ?? view?.chineseComplete : expandedBodySource(child).replace(/∅/g, ''));
        if (!path) continue;
        let subtree = root;
        for (let i = 0; i < path.length; i++) subtree = subtree?.[path[i]];
        if (!subtree || subtree.type !== 'sequence') continue;
        if (hasOpaque) {
          const ctx = child.__ptContext || (typeof child.context === 'object' ? child.context : null);
          const slots = ctx?.slots || String(child.context || '').split('\n').map(line => line.trim().match(SLOT_LINE_RE)).filter(Boolean)
            .map(match => ({ token: match[1], expression: match[2] }));
          const template = target ? child.translation || child.original : child.original;
          const references = new Map();
          const foundTokens = fastExtractTokens(template);
          for (let t = 0; t < foundTokens.length; t++) {
            const token = foundTokens[t];
            const slot = slots.find(item => item.token === token && /^\{BuildingBlock:[^{}]+\}$/.test(item.expression.trim()));
            if (!slot) continue;
            const expression = slot.expression.trim();
            let list = references.get(expression);
            if (!list) references.set(expression, list = []);
            list.push(token);
          }
          if (references.size) {
            const counts = new Map();
            const count = node => {
              if (node.opaqueReference) counts.set(node.value, (counts.get(node.value) || 0) + 1);
              if (node.children) for (let i = 0; i < node.children.length; i++) count(node.children[i]);
              if (node.options) for (let i = 0; i < node.options.length; i++) count(node.options[i]);
            };
            count(subtree);
            const cursors = new Map();
            const restore = node => {
              const tokens = references.get(node.value);
              if (node.opaqueReference && tokens && counts.get(node.value) === tokens.length) {
                const cursor = cursors.get(node.value) || 0;
                cursors.set(node.value, cursor + 1);
                return {
                  type: 'token', value: stripTokenBraces(tokens[cursor]), raw: tokens[cursor], opaqueReference: true,
                  templateToken: '', templateIndex: null, templateColor: '', templateRows: [], templateOwners: null,
                };
              }
              if (node.children) for (let i = 0; i < node.children.length; i++) node.children[i] = restore(node.children[i]);
              if (node.options) for (let i = 0; i < node.options.length; i++) node.options[i] = restore(node.options[i]);
              return node;
            };
            subtree = restore(subtree);
          }
        }
        const restored = markOwnerSubtree(subtree, { row: child || null, token: childToken(child) });
        markedSet.add(child);
        if (!path.length) root = restored;
        else {
          let parent = root;
          for (let i = 0; i < path.length - 1; i++) parent = parent[path[i]];
          parent[path[path.length - 1]] = restored;
        }
      }
      return root;
    }

    const markedEn = new Set();
    const markedZh = new Set();

    function expandChildBindings(root, metadata, expressionField, markedSet, hasOpaque) {
      if (!(metadata.childBindings instanceof Map) || !metadata.childBindings.size) return { root, expanded: null };
      const target = expressionField === 'targetExpression';
      const covered = [];
      const children = [];
      const deferred = [];
      const expanded = new Set();
      const originalRoot = root;
      const normalized = metadata.childBindings.size > 1 ? new WeakMap() : undefined;
      const topologyEntryFor = sentence => {
        if (nestedAncestors.has(sentence.row)) return null;
        let entry = topologyCache.get(sentence);
        if (!entry) {
          const topology = templateTopology(
            { ...sentence, opaqueDisplay: options.opaqueDisplay, currentRowOverlay: overlay, __eagerLanguage: target ? 'chinese' : 'english' },
            nestedAncestors, topologyCache);
          entry = { topology, usedEn: false, usedZh: false };
          topologyCache.set(sentence, entry);
        }
        return entry.topology && !entry.topology.invalid ? entry : null;
      };
      const peekAst = entry => (target ? entry.topology.chinese : entry.topology.english);
      const takeAst = entry => {
        const subMarked = target ? entry.topology.markedZh : entry.topology.markedEn;
        if (subMarked) for (const r of subMarked) markedSet.add(r);
        if (target) {
          if (entry.usedZh) return cloneAst(entry.topology.chinese);
          entry.usedZh = true;
          return entry.topology.chinese;
        }
        if (entry.usedEn) return cloneAst(entry.topology.english);
        entry.usedEn = true;
        return entry.topology.english;
      };
      for (const [row, sentence] of metadata.childBindings) {
        const value = target ? sentence.chineseComplete : sentence.englishComplete;
        const path = childPath(root, metadata, row, target, value, normalized);
        const child = { row, sentence, path, order: children.length + deferred.length };
        (path ? children : deferred).push(child);
      }
      // Visit shallow paths first. An unresolved text fallback could still
      // match an ancestor of a known path, so preserve its original ordering.
      for (let i = 0; i < deferred.length; i++) {
        const child = deferred[i];
        const entry = topologyEntryFor(child.sentence);
        const subtree = entry && peekAst(entry);
        const path = subtree && exactSubtreePath(originalRoot, serialize(subtree), normalized);
        if (path) children.push({ ...child, path });
      }
      if (children.length > 1) {
        children.sort((left, right) => left.path.length - right.path.length || left.order - right.order);
      }
      for (let i = 0; i < children.length; i++) {
        const child = children[i];
        // Rebuilding an ancestor includes its own nested bindings. Do not
        // overwrite those identities with a second parent-level traversal.
        if (covered.some(path => path.every((part, index) => child.path[index] === part))) {
          expanded.add(child.row);
          continue;
        }
        let subtree = root;
        for (let p = 0; p < child.path.length; p++) subtree = subtree?.[child.path[p]];
        if (!subtree) continue;
        const entry = topologyEntryFor(child.sentence);
        if (!entry) continue;
        if (!target && !options.opaqueDisplay && hasOpaque) {
          const shown = serialize(subtree);
          if (shown.includes('{BuildingBlock:') && shown.trim() !== serialize(peekAst(entry)).trim()) continue;
        }
        const replacementBody = takeAst(entry);
        if (!replacementBody) continue;
        const replacement = markOwnerSubtree(
          options.opaqueDisplay ? replacementBody : retainBoundaryWhitespace(replacementBody, subtree),
          { row: child.row, token: childToken(child.row) },
        );
        markedSet.add(child.row);
        expanded.add(child.row);
        if (!child.path.length) root = replacement;
        else {
          let parent = root;
          for (let p = 0; p < child.path.length - 1; p++) parent = parent[child.path[p]];
          parent[child.path[child.path.length - 1]] = replacement;
        }
        covered.push(child.path);
      }
      return { root, expanded };
    }

    function collapseSlotPlaceholders(node, expressionField, resolving) {
      if (!node || typeof node !== 'object') return node;
      const type = node.type;
      if (type === 'token') {
        if (node.opaqueReference) return node;
        const token = `⟦${node.value}⟧`;
        const nested = slotMap.get(token);
        if (!nested) return node;
        const expression = nested[expressionField];
        if (isOpaqueBinding(nested)) {
          node.opaqueReference = true;
          node.templateRows = [];
          return node;
        }
        if (resolving.has(token) || !expression || expression.trim() === '∅') {
          return {
            type: 'sequence', children: [],
            templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
          };
        }
        const next = new Set(resolving);
        next.add(token);
        return collapseSlotPlaceholders(parse(expression), expressionField, next);
      }
      if (type === 'sequence') {
        const children = node.children;
        if (children) {
          for (let i = 0; i < children.length; i++) {
            children[i] = collapseSlotPlaceholders(children[i], expressionField, resolving);
          }
        }
        return node;
      }
      if (type === 'choice' || type === 'branch') {
        const opts = node.options;
        if (opts) {
          for (let i = 0; i < opts.length; i++) {
            opts[i] = collapseSlotPlaceholders(opts[i], expressionField, resolving);
          }
        }
        return node;
      }
      return node;
    }

    function expand(node, expressionField, markedSet) {
      const type = node.type;
      if (type === 'token') {
        const token = `⟦${node.value}⟧`;
        const metadata = slotMap.get(token);
        if (metadata) {
          const expression = metadata[expressionField];
          if (isOpaqueBinding(metadata)) {
            node.opaqueReference = true;
            return markTemplate(node, metadata, expressionField);
          }
          if (!expression || expression.trim() === '∅') {
            return markTemplate({
              type: 'sequence', children: [],
              templateToken: '', templateIndex: null, templateColor: '', templateRows: null, templateOwners: null,
            }, metadata, expressionField);
          }
          const hasOpaque = expression.indexOf('{BuildingBlock:') >= 0;
          const hasTokens = expression.indexOf('⟦') >= 0;
          const target = expressionField === 'targetExpression';
          let ast = null;
          let expanded = null;
          // Fast path: when a slot expression is wholly represented by one
          // child binding at root path [] without boundary spaces or opaque
          // refs, expand that child directly instead of parsing then discarding
          // the entire parent expression string.
          if (!hasOpaque && metadata.childBindings instanceof Map && metadata.childBindings.size === 1) {
            const firstEntry = metadata.childBindings.entries().next().value;
            const paths = target ? metadata.childTargetBodyPaths : metadata.childBodyPaths;
            const rootPath = paths?.get(firstEntry[0]);
            const trimmedNoSpace = expression.length > 0 && expression.charCodeAt(0) > 32
              && expression.charCodeAt(expression.length - 1) > 32;
            if (Array.isArray(rootPath) && rootPath.length === 0 && (options.opaqueDisplay || trimmedNoSpace)
              && !nestedAncestors.has(firstEntry[1].row)) {
              let cacheEntry = topologyCache.get(firstEntry[1]);
              if (!cacheEntry) {
                const topology = templateTopology(
                  { ...firstEntry[1], opaqueDisplay: options.opaqueDisplay, currentRowOverlay: overlay, __eagerLanguage: target ? 'chinese' : 'english' },
                  nestedAncestors, topologyCache);
                cacheEntry = { topology, usedEn: false, usedZh: false };
                topologyCache.set(firstEntry[1], cacheEntry);
              }
              if (cacheEntry.topology && !cacheEntry.topology.invalid) {
                const subMarked = target ? cacheEntry.topology.markedZh : cacheEntry.topology.markedEn;
                if (subMarked) for (const r of subMarked) markedSet.add(r);
                let body;
                if (target) {
                  body = cacheEntry.usedZh ? cloneAst(cacheEntry.topology.chinese) : (cacheEntry.usedZh = true, cacheEntry.topology.chinese);
                } else {
                  body = cacheEntry.usedEn ? cloneAst(cacheEntry.topology.english) : (cacheEntry.usedEn = true, cacheEntry.topology.english);
                }
                if (body) {
                  ast = markOwnerSubtree(body, { row: firstEntry[0], token: childToken(firstEntry[0]) });
                  markedSet.add(firstEntry[0]);
                  expanded = new Set([firstEntry[0]]);
                }
              }
            }
          }
          if (!ast) {
            ast = parse(expression);
            if (hasOpaque) {
              ast = restoreChildReferences(ast, metadata, expressionField, null, markedSet, true);
              ast = expandChildBindings(ast, metadata, expressionField, markedSet, true).root;
            } else {
              const res = expandChildBindings(ast, metadata, expressionField, markedSet, false);
              ast = res.root;
              expanded = res.expanded;
            }
          }
          if (!hasOpaque && metadata.childBodies.length) {
            let needRestore = false;
            if (!expanded) needRestore = true;
            else {
              for (let i = 0; i < metadata.childBodies.length; i++) {
                if (!expanded.has(metadata.childBodies[i])) { needRestore = true; break; }
              }
            }
            if (needRestore) ast = restoreChildReferences(ast, metadata, expressionField, expanded, markedSet, false);
          }
          const expandedExpression = (hasTokens || metadata.childBindings?.size)
            ? collapseSlotPlaceholders(ast, expressionField, new Set([token]))
            : ast;
          return markTemplate(expandedExpression, metadata, expressionField);
        }
        return node;
      }
      if (type === 'sequence') {
        const children = node.children;
        if (children) {
          for (let i = 0; i < children.length; i++) children[i] = expand(children[i], expressionField, markedSet);
        }
        return node;
      }
      if (type === 'choice' || type === 'branch') {
        const opts = node.options;
        if (opts) {
          for (let i = 0; i < opts.length; i++) opts[i] = expand(opts[i], expressionField, markedSet);
        }
        return node;
      }
      return node;
    }
    let englishAst;
    let chineseAst;
    let builtEn = false;
    let builtZh = false;
    const buildEnglish = () => {
      if (builtEn) return englishAst;
      builtEn = true;
      let ast = expand(parse(String(sourceTemplate)), 'sourceExpression', markedEn);
      let unmarkedEn = null;
      for (let i = 0; i < bindings.length; i++) {
        const list = bindings[i].childBodies;
        if (!Array.isArray(list) || !list.length) continue;
        for (let j = 0; j < list.length; j++) {
          const child = list[j];
          if (!markedEn.has(child)) (unmarkedEn || (unmarkedEn = [])).push(child);
        }
      }
      if (unmarkedEn) ast = annotateChildren(ast, unmarkedEn);
      englishAst = ast;
      return englishAst;
    };
    const buildChinese = () => {
      if (builtZh) return chineseAst;
      builtZh = true;
      let ast = expand(parse(translatedTemplate), 'targetExpression', markedZh);
      let unmarkedZh = null;
      for (let i = 0; i < bindings.length; i++) {
        const list = bindings[i].childBodies;
        if (!Array.isArray(list) || !list.length) continue;
        for (let j = 0; j < list.length; j++) {
          const child = list[j];
          if (!markedZh.has(child)) (unmarkedZh || (unmarkedZh = [])).push(child);
        }
      }
      if (unmarkedZh) ast = annotateChildren(ast, unmarkedZh);
      chineseAst = ast;
      return chineseAst;
    };
    const eagerLang = options.__eagerLanguage;
    if (eagerLang === 'chinese') buildChinese();
    else if (eagerLang === 'english') buildEnglish();
    else { buildEnglish(); buildChinese(); }
    return {
      get english() { return buildEnglish(); },
      get chinese() { return buildChinese(); },
      template: translatedTemplate,
      sourceTemplate,
      markedEn,
      markedZh,
    };
  }

  // Complete-text consumers share the same occurrence-aware topology without
  // constructing layout, synchronized leaves, or interactive selection state.
  function templateCompleteText(options = {}) {
    const topology = templateTopology(options);
    if (!topology || topology.invalid) return null;
    return { english: serialize(topology.english), chinese: serialize(topology.chinese) };
  }

  const modelCache = new Map();

 function buildModel(options = {}) {
   const overlay = currentRowOverlay(options);
   const sentence = options.sentence ?? options;
   const version = options.version ?? sentence.version;
   const cacheable = version != null && !overlay;
   const cached = cacheable && modelCache.get(sentence);
   const mode = normalizeLanguageMode(options.mode);
   if (cached && cached.version === version) {
     modelCache.delete(sentence);
     modelCache.set(sentence, cached);
     const descriptors = Object.getOwnPropertyDescriptors(cached.model);
     descriptors.mode.value = mode;
     descriptors.selection.value = createSelectionState(options.selection);
     return Object.defineProperties({}, descriptors);
   }
   const topology = templateTopology(mode === 'bilingual' ? options : { ...options, __eagerLanguage: mode });
   const hasValidTopology = Boolean(topology && !topology.invalid);
   let englishCache;
   let chineseCache;
   let englishSourceCache;
   const getEnglishSource = () => englishSourceCache ??= fastSafeSourceExpression(
     options.english ?? options.source ?? options.en ?? options.sourceTemplate ?? options.row?.original ?? '',
   );
   const getEnglish = () => englishCache ??= (hasValidTopology ? topology.english : asAst(getEnglishSource()));
   const getChinese = () => {
     if (chineseCache !== undefined) return chineseCache;
     if (hasValidTopology) return chineseCache = topology.chinese;
     let chineseValue = options.chinese ?? options.translation ?? options.zh ?? options.targetTemplate ?? options.row?.translation ?? '';
     const targetRow = overlay && exactOverlayRow(options.row, overlay, options.rows) ? { ...options.row, ...overlay } : options.row;
     if (targetRow !== options.row) chineseValue = rowTargetValue(targetRow);
     return chineseCache = asAst(chineseValue === '' && !approvedEmpty(targetRow) ? getEnglishSource() : chineseValue);
   };
   // Eagerly realize only the requested display language(s); the alternate
   // language builds transparently on first access (e.g. bilingual toggle).
   if (mode === 'chinese') getChinese();
   else if (mode === 'english') getEnglish();
   else { getEnglish(); getChinese(); }
   let englishLeaves;
   let chineseLeaves;
   const languageLeaves = {
     get english() { return englishLeaves ??= collectLeaves(getEnglish()); },
     get chinese() { return chineseLeaves ??= collectLeaves(getChinese()); },
   };
   let leaves;
   let byPath;
   const pairedLeaves = () => leaves ??= synchronizedLeaves(languageLeaves.english, languageLeaves.chinese);
   let englishFlow;
   let chineseFlow;
   const flows = {
     get english() { return englishFlow ??= buildFlowModel(getEnglish()); },
     get chinese() { return chineseFlow ??= buildFlowModel(getChinese()); },
   };
    const diagnostics = topology?.invalid ? [topology.invalid] : [];
    const model = {
      get english() { return getEnglish(); },
      get chinese() { return getChinese(); },
      mode, flows, languageLeaves,
      get leaves() { return pairedLeaves(); },
      get byPath() { return byPath ??= new Map(pairedLeaves().filter(entry => entry.english).map(entry => [entry.english.path, entry])); },
      get flow() { return flows.english; },
      selection: createSelectionState(options.selection),
      ok: diagnostics.length === 0,
      valid: diagnostics.length === 0,
      diagnostics,
    };
    if (cacheable) {
      modelCache.delete(sentence);
      modelCache.set(sentence, { version, model });
      if (modelCache.size > 32) modelCache.delete(modelCache.keys().next().value);
    }
    return model;
  }

  function normalizeLanguageMode(mode) {
    if (mode === 'english' || mode === 'source') return 'english';
    if (mode === 'chinese' || mode === 'translation') return 'chinese';
    // Chinese is the reader-facing default. Comparison remains opt-in via the
    // explicit `bilingual` mode, keeping first paint stable during hydration.
    return mode === 'bilingual' ? 'bilingual' : 'chinese';
  }

  function snapZoom(value) {
    const numeric = Number(value);
    const bounded = Number.isFinite(numeric) ? Math.max(50, Math.min(150, numeric)) : 100;
    return Math.abs(bounded - 100) <= 3 ? 100 : Math.round(bounded);
  }

  function zoomScrollPosition(scroll, viewportSize, oldZoom, newZoom) {
    const before = Number(oldZoom) || 100;
    const after = Number(newZoom) || 100;
    const center = ((Number(scroll) || 0) + (Number(viewportSize) || 0) / 2) / before;
    return Math.max(0, center * after - (Number(viewportSize) || 0) / 2);
  }

  const flowFontSize = options => Math.max(11, Math.min(22, Number(options.nodeFontSize) || 13));
  function flowLayoutSettings(options = {}) {
    const bounded = (value, fallback, minimum, maximum) => {
      const numeric = Number(value);
      return Number.isFinite(numeric) ? Math.max(minimum, Math.min(maximum, numeric)) : fallback;
    };
    return {
      nodeMaxWidth: bounded(options.nodeMaxWidth, 300, 180, 520),
      branchLeafMaxWidth: bounded(options.branchLeafMaxWidth, 240, 140, 420),
      branchHorizontalGap: bounded(options.branchHorizontalGap, 18, 4, 64),
      branchVerticalGap: bounded(options.branchVerticalGap, 38, 16, 80),
    };
  }

  function flowSceneGeometryValid(scene, width, height, padding = 0) {
    if (!scene || !Number.isFinite(width) || !Number.isFinite(height)) return false;
    const margin = Math.max(0, Number(padding) || 0);
    const maxW = width - margin;
    const maxH = height - margin;
    const inside = (x, y) => Number.isFinite(x) && Number.isFinite(y)
      && x >= margin && x <= maxW && y >= margin && y <= maxH;
    const nodes = scene.nodes || [];
    const nodeCount = nodes.length;
    // Layout validation uses coarse spatial hashing with integer keys and a
    // stamp array to avoid O(nodes²) comparisons and per-node Set allocations.
    const bucketSize = 256;
    const buckets = new Map();
    const seenStamp = nodeCount > 1 ? new Uint32Array(nodeCount) : null;
    for (let index = 0; index < nodeCount; index += 1) {
      const node = nodes[index];
      const hw = node.width * 0.5;
      const hh = node.height * 0.5;
      const left = node.x - hw;
      const right = node.x + hw;
      const top = node.y - hh;
      const bottom = node.y + hh;
      if (!(left >= margin && right <= maxW && top >= margin && bottom <= maxH)) return false;
      const minX = Math.floor(left / bucketSize);
      const maxX = Math.floor(right / bucketSize);
      const minY = Math.floor(top / bucketSize);
      const maxY = Math.floor(bottom / bucketSize);
      const stamp = index + 1;
      for (let bucketX = minX; bucketX <= maxX; bucketX += 1) {
        const bxKey = (bucketX + 32768) * 65536;
        for (let bucketY = minY; bucketY <= maxY; bucketY += 1) {
          const key = bxKey + (bucketY + 32768);
          const bucket = buckets.get(key);
          if (bucket) {
            for (let k = 0; k < bucket.length; k += 1) {
              const otherIndex = bucket[k];
              if (seenStamp[otherIndex] === stamp) continue;
              seenStamp[otherIndex] = stamp;
              const candidate = nodes[otherIndex];
              if (Math.abs(node.x - candidate.x) < (node.width + candidate.width) * 0.5
                && Math.abs(node.y - candidate.y) < (node.height + candidate.height) * 0.5) return false;
            }
            bucket.push(index);
          } else {
            buckets.set(key, [index]);
          }
        }
      }
    }
    const junctions = scene.junctions || [];
    for (let i = 0; i < junctions.length; i += 1) if (!inside(junctions[i].x, junctions[i].y)) return false;
    const edges = scene.edges || [];
    for (let i = 0; i < edges.length; i += 1) {
      const edge = edges[i];
      if (!inside(edge.from?.x, edge.from?.y) || !inside(edge.to?.x, edge.to?.y)) return false;
      if (edge.viaX !== undefined && (!Number.isFinite(edge.viaX) || edge.viaX < margin || edge.viaX > maxW)) return false;
    }
    return true;
  }

  function tokenHue(token) {
    let value = 0;
    const str = String(token ?? '');
    for (let i = 0; i < str.length; i++) value = (value + str.charCodeAt(i) * 17) % 360;
    return value;
  }

  function tokenColor(token) {
    const hue = tokenHue(token);
    return { hue, css: 'hsl(' + hue + ' 68% 48%)' };
  }

  function templateColor(index) {
    const normalized = Number.isInteger(index) ? Math.max(0, index) : 0;
    return TEMPLATE_COLORS[normalized % TEMPLATE_COLORS.length];
  }

  // Annotate the tree once, carrying each child serialization upward. Calling
  // serialize(node) for every node walks each descendant repeatedly and turns
  // a deeply nested or very wide buildingblock into quadratic work. Raw text
  // is part of the flow node contract, so compute it without dropping it.
  function annotateFlow(node, path = 'root') {
    if (!node || typeof node !== 'object') return null;
    const copy = { ...node, path };
    const type = node.type;
    if (type === 'sequence') {
      const srcChildren = node.children;
      const len = srcChildren ? srcChildren.length : 0;
      const children = new Array(len);
      let raw = '';
      for (let i = 0; i < len; i++) {
        const child = srcChildren[i];
        const annotated = annotateFlow(child, `${path}/${child.type}:${i}`);
        children[i] = annotated;
        raw += annotated.raw;
      }
      copy.children = children;
      copy.raw = raw;
    } else if (type === 'choice' || type === 'branch') {
      const srcOptions = node.options;
      const len = srcOptions ? srcOptions.length : 0;
      const options = new Array(len);
      let raw = type === 'branch' ? '{{' : '{';
      for (let i = 0; i < len; i++) {
        if (i) raw += '|';
        const annotated = annotateFlow(srcOptions[i], `${path}/option:${i}`);
        options[i] = annotated;
        raw += annotated.raw;
      }
      copy.options = options;
      copy.raw = raw + (type === 'branch' ? '}}' : '}');
    } else if (type === 'token') {
      copy.raw = `⟦${String(node.value ?? '')}⟧`;
    } else if (type === 'text') {
      copy.raw = String(node.value ?? '');
    } else {
      copy.raw = serialize(node);
    }
    return copy;
  }

  function mermaidDefinition(root) {
    const definition = ['flowchart TB',
      'classDef textNode fill:#FFFFFF,stroke:#8A9690,color:#17211D,stroke-width:1.25px;',
      'classDef junction fill:#17211D,stroke:#17211D,color:#17211D,stroke-width:1px;'];
    let mermaidNode = 0;
    let junction = 0;
    const mermaidLabel = (record) => escape(record?.node?.type === 'token' ? `⟦${record.node.value}⟧` : record?.node?.value || '[空]').replace(/\r?\n/g, '<br/>');
    function emit(node) {
      if (!node) return null;
      if (node.type === 'text' || node.type === 'token') {
        const id = `text_${mermaidNode++}`;
        definition.push(`${id}["${mermaidLabel(node)}"]:::textNode`);
        return id;
      }
      if (node.type === 'sequence') {
        let previous = null;
        (node.children || []).forEach((child) => {
          const id = emit(child); if (previous && id) definition.push(`${previous} --> ${id}`); previous = id || previous;
        });
        return previous;
      }
      if (node.type === 'choice' || node.type === 'branch') {
        const fork = `junction_${junction++}`, merge = `junction_${junction++}`;
        definition.push(`${fork}((" ")):::junction`, `${merge}((" ")):::junction`);
        (node.options || []).forEach((option) => { const child = emit(option); if (child) definition.push(`${fork} --> ${child}`, `${child} --> ${merge}`); else definition.push(`${fork} --> ${merge}`); });
        return merge;
      }
      return null;
    }
    emit(root);
    return definition.join('\n');
  }

  function buildFlowModel(value) {
    const root = annotateFlow(asAst(value));
    const nodes = [];
    const edges = [];
    const byPath = new Map();
    function visit(node, depth, lane) {
      if (!node) return;
      const type = node.type;
      const record = {
        node,
        path: node.path,
        type,
        raw: node.raw,
        depth,
        lane,
        templateToken: String(node.templateToken ?? ''),
        templateIndex: Number.isInteger(node.templateIndex) ? node.templateIndex : null,
        templateColor: String(node.templateColor ?? ''),
        templateRows: Array.isArray(node.templateRows) ? node.templateRows : [],
        templateOwners: Array.isArray(node.templateOwners) ? node.templateOwners : [],
      };
      if (type === 'token') record.color = tokenColor(node.value);
      nodes.push(record);
      byPath.set(record.path, record);
      const isFork = type === 'choice' || type === 'branch';
      const children = type === 'sequence' ? node.children : (isFork ? node.options : null);
      if (children) {
        const direction = isFork ? 'fork' : 'down';
        const nextLane = isFork ? lane + 1 : lane;
        for (let i = 0; i < children.length; i++) {
          const child = children[i];
          edges.push({ from: node.path, to: child.path, direction });
          visit(child, depth + 1, nextLane);
        }
      }
    }
    visit(root, 0, 0);
    let definition;
    return { root, nodes, edges, byPath, orientation: 'vertical', forkDirection: 'horizontal',
      get definition() { return definition ??= mermaidDefinition(root); } };
  }

  function createSelectionState(initial = {}) {
    const input = initial && typeof initial === 'object' ? (initial.selections || initial.choices || initial) : {};
    const selections = {};
    Object.keys(input || {}).forEach((path) => {
      const index = Number(input[path]);
      if (Number.isInteger(index) && index >= 0) selections[path] = index;
    });
    return { selections };
  }

  function selectOption(state, path, index) {
    if (!state || typeof state !== 'object') throw new TypeError('selection state is required');
    const number = Number(index);
    if (!Number.isInteger(number) || number < 0) throw new TypeError('selection index must be non-negative');
    if (!state.selections || typeof state.selections !== 'object') state.selections = {};
    state.selections[String(path)] = number;
    return state;
  }

  function serializeSelection(state) {
    return JSON.stringify({ selections: { ...((state && state.selections) || {}) } });
  }

  function deserializeSelection(value) {
    if (typeof value !== 'string') return createSelectionState(value);
    try { return createSelectionState(JSON.parse(value)); } catch (_) { return createSelectionState(); }
  }

  function resolveSelection(astOrSource, state = {}) {
    const ast = asAst(astOrSource);
    const selections = state.selections || state.choices || state;
    function visit(node, path) {
      if (!node) return '';
      if (node.type === 'text') return String(node.value ?? '');
      if (node.type === 'token') return serialize(node);
      if (node.type === 'sequence') return (node.children || []).map((child, index) => visit(child, nodePath(path, child, index))).join('');
      if (node.type === 'choice' || node.type === 'branch') {
        const rawIndex = Number(selections && selections[path]);
        const index = Number.isInteger(rawIndex) && rawIndex >= 0 && rawIndex < node.options.length ? rawIndex : 0;
        return visit(node.options[index], path + '/option:' + index);
      }
      return '';
    }
    return visit(ast, 'root');
  }

  function sentenceOptions(sentence, extra = {}) {
    if (typeof sentence === 'string') {
      return { ...extra, source: sentence };
    }
    if (!sentence || typeof sentence !== 'object') return { ...extra };
    const source = sentence.source ?? sentence.full ?? sentence.fullSentence
      ?? sentence.original ?? sentence.english ?? sentence.text ?? '';
    const translation = sentence.translation ?? sentence.translated
      ?? sentence.chinese ?? sentence.target ?? '';
    return { ...sentence, ...extra, source, translation };
  }

  function createGraph(container, sentenceOrOptions = {}, extraOptions = {}) {
    if (!container || typeof container.replaceChildren !== 'function') {
      throw new TypeError('flow container must be a DOM element');
    }
    externalScrollCleanupByContainer.get(container)?.();
    const requestedOptions = arguments.length > 2
      ? sentenceOptions(sentenceOrOptions, extraOptions)
      : sentenceOptions(sentenceOrOptions);
    const rememberedViewState = viewStateByContainer.get(container) || {};
    const initialOptions = { mode: loadLanguageMode(), ...rememberedViewState, ...requestedOptions };
    // The container's owner document is the visible page realm. In a
    // userscript, host.document may point at a sandbox/alternate realm.
    const documentLike = container.ownerDocument || host.document;
    // A review pop-out is rendered into an about:blank document while this
    // module itself was loaded in the parent userscript realm. Allow callers
    // to provide the owning Window so sizing/timers/ResizeObserver use the
    // child viewport rather than the parent page viewport.
    const viewportHost = initialOptions.window || documentLike?.defaultView || host;
    let model = null;
    let selectedPath = null;
    let selectedPaths = [];
    let currentEntryPaths = [];
    // Rendered nodes are indexed by their language-local flow path. Current
    // row changes then update only the previous and next leaf classes instead
    // of scanning the entire SVG tree for every highlight.
    let pathNodeIndex = new Map();
    let currentEntryNodes = new Set();
    let currentEntryRootNodes = new Set();
    let destroyed = false;
    let panCleanup = () => {};
    let panSuppressedTarget = null;
    let activeRoot = null;
    let activeSvg = null;
    let activeOverlay = null;
    let activeLanguageControlsHost = null;
    let activeNavigationControlsHost = null;
    let activeLanguageControls = [];
    let activeNavigationControls = [];
    let activeGraph = null;
    let activeTemplateHint = null;
    let templateHintTimer = null;
    let templateHoverTimer = null;
    let hoveredTemplateNode = null;
    const hoveredNodes = new Set();
    let activeZoomSlider = null;
    let zoomControlsCleanup = () => {};
    let cameraFrame = null;
    let cameraAnimation = null;
    let pendingCameraPaint = null;
    let activeZoomOutput = null;
    let currentOptions = { ...initialOptions };
    let autoFollowCurrent = initialOptions.autoFollowCurrent !== false;
    let currentZoom = initialOptions.initialized === true && Number.isFinite(Number(initialOptions.zoom))
      ? Math.max(50, Math.min(150, Number(initialOptions.zoom))) : snapZoom(initialOptions.zoom ?? 100);
    let viewInitialized = initialOptions.initialized === true;
    let userMoved = initialOptions.userMoved === true;
    let sceneIdentity = rememberedViewState.sceneIdentity ?? null;
    let lastRenderedSentence = null;
    let lastRenderedVersion = null;
    let lastRenderedKey = null;
    // A resize fit is keyed to the actual viewport width.  Keeping the last
    // width here prevents ResizeObserver feedback (fit changes SVG dimensions,
    // which must not schedule another fit at the same width).
    let lastMeasuredWidth = Number.isFinite(Number(initialOptions.lastMeasuredWidth))
      ? Number(initialOptions.lastMeasuredWidth) : 0;
    let resizeObserver = null;
    let storedScrollLeft = Number.isFinite(Number(initialOptions.scrollLeft)) ? Number(initialOptions.scrollLeft) : 0;
    let storedScrollTop = Number.isFinite(Number(initialOptions.scrollTop)) ? Number(initialOptions.scrollTop) : 0;
    let verticalSceneOffset = Number.isFinite(Number(initialOptions.sceneOffsetY)) ? Number(initialOptions.sceneOffsetY) : null;
    let storedExternalScrollTop = Number.isFinite(Number(initialOptions.externalScrollTop)) ? Number(initialOptions.externalScrollTop) : 0;
    let expectedScrollLeft = null;
    let expectedScrollTop = null;
    let expectedExternalScrollTop = null;
    let lastLanguage = initialOptions.targetLanguage === 'chinese'
      ? 'chinese'
      : (normalizeLanguageMode(initialOptions.mode) === 'chinese' ? 'chinese' : 'english');
    const onSelect = typeof initialOptions.onSelect === 'function'
      ? initialOptions.onSelect
      : (typeof initialOptions.onSelectNode === 'function' ? initialOptions.onSelectNode : () => {});

    const cameraNow = () => viewportHost.performance?.now?.() ?? Date.now();
    const reducedCameraMotion = () => documentLike.hidden === true
      || currentOptions.motionDuration === 0
      || viewportHost.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches === true;
    // Critically-damped quartic ease-out: quick initial response with a long,
    // calm deceleration and zero jarring bounce or overshoot.
    const easeCamera = t => 1 - Math.pow(1 - t, 4);
    const adaptiveCameraDuration = (distancePx, minMs = 180, maxMs = 340) => {
      if (reducedCameraMotion() || typeof viewportHost.requestAnimationFrame !== 'function') return 0;
      const d = Math.max(0, Number(distancePx) || 0);
      if (d < 2) return 0;
      return Math.round(Math.max(minMs, Math.min(maxMs, minMs + Math.sqrt(d) * 5.5)));
    };
    const writeViewportScroll = (root, left, top) => {
      if (!root) return;
      if (Number.isFinite(left)) {
        root.scrollLeft = left;
        expectedScrollLeft = Number(root.scrollLeft);
      }
      if (Number.isFinite(top)) {
        root.scrollTop = top;
        expectedScrollTop = Number(root.scrollTop);
      }
    };
    const writeExternalScroll = (el, top) => {
      if (!el || !Number.isFinite(top)) return;
      el.scrollTop = top;
      expectedExternalScrollTop = Number(el.scrollTop);
    };
    const clearScrollExpectations = () => {
      expectedScrollLeft = null;
      expectedScrollTop = null;
      expectedExternalScrollTop = null;
    };

    function cancelCamera() {
      if (cameraFrame !== null) viewportHost.cancelAnimationFrame?.(cameraFrame);
      cameraFrame = null;
      pendingCameraPaint = null;
      const interrupted = cameraAnimation;
      cameraAnimation = null;
      clearScrollExpectations();
      interrupted?.finish?.(false);
    }

    function paintCameraFrame(timestamp) {
      cameraFrame = null;
      if (destroyed || documentLike.hidden === true) { cancelCamera(); return; }
      const pending = pendingCameraPaint;
      pendingCameraPaint = null;
      if (pending) pending();
      const animation = cameraAnimation;
      if (!animation) return;
      const elapsed = Math.max(0, (Number.isFinite(timestamp) ? timestamp : cameraNow()) - animation.started);
      const progress = animation.duration > 0 ? Math.min(1, elapsed / animation.duration) : 1;
      animation.paint(progress);
      if (cameraAnimation !== animation) return;
      if (progress >= 1) {
        cameraAnimation = null;
        clearScrollExpectations();
        animation.finish?.(true);
      } else cameraFrame = viewportHost.requestAnimationFrame(paintCameraFrame);
    }

    function queueCameraPaint(paint) {
      pendingCameraPaint = paint;
      if (cameraFrame !== null) return;
      if (typeof viewportHost.requestAnimationFrame === 'function' && documentLike.hidden !== true) {
        cameraFrame = viewportHost.requestAnimationFrame(paintCameraFrame);
      } else { pendingCameraPaint = null; paint(); }
    }

    function flushCameraPaint() {
      if (cameraFrame !== null) viewportHost.cancelAnimationFrame?.(cameraFrame);
      cameraFrame = null;
      const pending = pendingCameraPaint;
      pendingCameraPaint = null;
      pending?.();
    }

    function animateCamera(duration, paint, finish) {
      cancelCamera();
      const resolvedDuration = Number.isFinite(currentOptions.motionDuration) && currentOptions.motionDuration === 0
        ? 0 : duration;
      if (!(resolvedDuration > 0) || reducedCameraMotion() || typeof viewportHost.requestAnimationFrame !== 'function') {
        paint(1);
        clearScrollExpectations();
        finish?.(true);
        return;
      }
      cameraAnimation = { duration: resolvedDuration, paint, finish, started: cameraNow() };
      cameraFrame = viewportHost.requestAnimationFrame(paintCameraFrame);
    }

    const onCameraVisibility = () => { if (documentLike.hidden === true) cancelCamera(); };
    documentLike.addEventListener?.('visibilitychange', onCameraVisibility);

    const removeOwnedNode = (parent, node) => {
      if (!parent || node?.parentNode !== parent) return;
      if (typeof node.remove === 'function') node.remove();
      else if (Array.isArray(parent.children)) parent.replaceChildren(...parent.children.filter(child => child !== node));
    };

    if (documentLike && !documentLike.getElementById?.('sorcery-paratranz-flow-style')) {
      const style = documentLike.createElement('style');
      style.id = 'sorcery-paratranz-flow-style';
      style.textContent = `
        .pt-flow-graph{--pt-flow-bg:#f7f9f8;--pt-flow-fg:#1a2220;--pt-flow-muted:#5b6965;--pt-flow-border:#96a39e;--pt-flow-card:#fff;--pt-flow-accent:#147a57;--pt-flow-junction:#1a2220;--pt-flow-ease:cubic-bezier(.22,1,.36,1);box-sizing:border-box;overflow:hidden;position:relative;width:100%;height:100%;min-height:180px;background:var(--pt-flow-bg);color:var(--pt-flow-fg);font:13px/1.35 "IBM Plex Mono","Noto Sans SC","Consolas",monospace;color-scheme:light}
        .pt-flow-graph[data-theme="dark"]{--pt-flow-bg:#14191f;--pt-flow-fg:#ebf0f3;--pt-flow-muted:#96a4b0;--pt-flow-border:#485666;--pt-flow-card:#212830;--pt-flow-accent:#52c997;--pt-flow-junction:#ebf0f3;color-scheme:dark}
        .pt-flow-graph[data-theme="auto"]{color-scheme:light}@media(prefers-color-scheme:dark){.pt-flow-graph[data-theme="auto"]{--pt-flow-bg:#14191f;--pt-flow-fg:#ebf0f3;--pt-flow-muted:#96a4b0;--pt-flow-border:#485666;--pt-flow-card:#212830;--pt-flow-accent:#52c997;--pt-flow-junction:#ebf0f3;color-scheme:dark}}
        .pt-flow-graph{transition:background-color var(--pt-motion-fast,160ms) var(--pt-flow-ease),box-shadow var(--pt-motion-fast,160ms) var(--pt-flow-ease)}.pt-flow-graph.is-panning{background-color:color-mix(in srgb,var(--pt-flow-bg) 97%,var(--pt-flow-accent));box-shadow:inset 0 0 0 1px color-mix(in srgb,var(--pt-flow-accent) 18%,transparent)}@media(prefers-reduced-motion:reduce){.pt-flow-graph{transition:none}}
        .pt-flow-node{cursor:default}
        .pt-flow-graph{--pt-flow-node-base:84%;--pt-flow-node-hover:77%;--pt-flow-node-current:64%;--pt-flow-shadow-alpha:44%;--pt-flow-shadow-current:58%}
        .pt-flow-graph[data-theme="dark"]{--pt-flow-node-base:76%;--pt-flow-node-hover:68%;--pt-flow-node-current:54%;--pt-flow-shadow-alpha:60%;--pt-flow-shadow-current:72%}
        @media(prefers-color-scheme:dark){.pt-flow-graph[data-theme="auto"]{--pt-flow-node-base:76%;--pt-flow-node-hover:68%;--pt-flow-node-current:54%;--pt-flow-shadow-alpha:60%;--pt-flow-shadow-current:72%}}
        .flow-language-tree.is-current-template>.flow-language-label{fill:var(--pt-flow-accent);font-weight:700;text-decoration:underline}
        .flow-language-tree.is-current-entry-root>.flow-language-label{fill:var(--pt-flow-accent);font-weight:700}
        .pt-flow-empty{color:var(--pt-flow-muted);padding:20px}
        .pt-flow-viewport{position:absolute;inset:0;box-sizing:border-box;overflow:auto;min-height:180px;padding:12px;cursor:grab;user-select:none;-webkit-user-select:none}
        .pt-flow-overlay{position:absolute;z-index:4;inset:0;pointer-events:none}.pt-flow-overlay>*{pointer-events:auto}
        .pt-flow-graph[data-external-vertical-scroll="true"]{min-height:var(--pt-flow-scene-height,0px);overflow:visible}.pt-flow-graph[data-external-vertical-scroll="true"] .pt-flow-viewport{position:relative;inset:auto;height:100%;min-height:0;overflow-x:auto;overflow-y:visible;padding-top:0;padding-bottom:0}
        .pt-flow-controls{position:absolute;top:4px;right:4px;display:flex;width:max-content;gap:2px;padding:2px;border:1px solid var(--pt-flow-border);border-radius:6px;background:color-mix(in srgb,var(--pt-flow-bg) 92%,transparent);box-shadow:0 2px 8px #17211d14}
        .pt-flow-control{box-sizing:border-box;min-width:27px;height:24px;padding:1px 6px;border:0;border-radius:4px;background:transparent;color:var(--pt-flow-fg);font:inherit;line-height:20px;cursor:pointer;transform-origin:center}.pt-flow-control:hover{background:color-mix(in srgb,var(--pt-flow-accent) 12%,transparent)}.pt-flow-control:active{transform:scale(.96);transition-duration:80ms}.pt-flow-control:focus-visible{outline:2px solid color-mix(in srgb,var(--pt-flow-accent) 62%,transparent);outline-offset:1px}.pt-flow-control[aria-pressed="true"]{background:var(--pt-flow-accent);color:#fff}.pt-flow-recenter{width:24px;padding:0;font:16px/20px sans-serif}
        .pt-flow-zoom{position:absolute;left:50%;bottom:4px;display:flex;align-items:center;width:max-content;max-width:calc(100% - 8px);gap:2px;padding:3px 5px;border:1px solid color-mix(in srgb,var(--pt-flow-border) 35%,transparent);border-radius:999px;background:color-mix(in srgb,var(--pt-flow-card) 92%,transparent);box-shadow:0 6px 20px #17211d1a;backdrop-filter:blur(14px);-webkit-backdrop-filter:blur(14px);transform:translateX(-50%);transition:box-shadow var(--pt-motion-fast,180ms) var(--pt-flow-ease),border-color var(--pt-motion-fast,180ms) var(--pt-flow-ease),background-color var(--pt-motion-fast,180ms) var(--pt-flow-ease)}.pt-flow-zoom>.pt-flow-control{border-radius:999px;min-width:24px;padding:1px 4px}.pt-flow-zoom [data-flow-zoom-value]{min-width:38px;font-variant-numeric:tabular-nums}.pt-flow-zoom-selector{position:relative;display:flex;align-items:center;padding:6px;margin:-6px}.pt-flow-zoom-drawer{position:absolute;bottom:calc(100% - 6px);left:-20px;box-sizing:border-box;width:144px;padding:0 2px 8px;opacity:0;visibility:hidden;pointer-events:none;transform:translateY(6px) scale(.97);transform-origin:bottom center;transition:opacity var(--pt-motion-fast,180ms) var(--pt-flow-ease),transform var(--pt-motion-fast,180ms) var(--pt-flow-ease),visibility 0s var(--pt-motion-fast,180ms)}.pt-flow-zoom-selector.is-open .pt-flow-zoom-drawer{opacity:1;visibility:visible;pointer-events:auto;transform:translateY(0) scale(1);transition-delay:0s}.pt-flow-zoom-selector.is-immediate-close .pt-flow-zoom-drawer{transition:none}.pt-flow-zoom [data-flow-zoom]{box-sizing:border-box;display:block;width:140px;margin:0;padding:7px;border:1px solid var(--pt-flow-border);border-radius:8px;background:var(--pt-flow-card);box-shadow:0 6px 18px #17211d18;accent-color:var(--pt-flow-accent)}.pt-flow-control,.pt-flow-recenter{transition:background-color var(--pt-motion-fast,160ms) var(--pt-flow-ease),color var(--pt-motion-fast,160ms) var(--pt-flow-ease),border-color var(--pt-motion-fast,160ms) var(--pt-flow-ease),opacity var(--pt-motion-fast,160ms) var(--pt-flow-ease),transform var(--pt-motion-fast,160ms) var(--pt-flow-ease)}@media(prefers-reduced-motion:reduce){.pt-flow-zoom,.pt-flow-zoom-drawer,.pt-flow-control,.pt-flow-recenter{transition:none}.pt-flow-control:active{transform:none}}
        .pt-flow-controls.is-docked,.pt-flow-zoom.is-docked{
          --pt-flow-border:var(--pt-line,#8a9690);--pt-flow-card:var(--pt-panel,#fff);--pt-flow-fg:var(--pt-ink,#17211d);--pt-flow-accent:var(--pt-accent,#167d75);
          position:static;inset:auto;transform:none;box-sizing:border-box;max-width:100%;flex-shrink:0;
          border-color:var(--pt-flow-border);background:var(--pt-flow-card);color:var(--pt-flow-fg);
          box-shadow:none;backdrop-filter:none;-webkit-backdrop-filter:none
        }
        .pt-flow-controls.is-docked .pt-flow-control[aria-pressed="true"]{color:var(--pt-flow-card)}
        .pt-flow-zoom.is-docked .pt-flow-zoom-drawer{top:calc(100% - 4px);bottom:auto;left:50%;z-index:20;padding:8px 2px 0;transform:translate(-50%,-4px)}
        .pt-flow-zoom.is-docked .pt-flow-zoom-selector.is-open .pt-flow-zoom-drawer{transform:translate(-50%,0)}
        .pt-flow-template-hint{position:fixed;z-index:2147483000;box-sizing:border-box;max-width:min(440px,calc(100vw - 24px));padding:6px 12px;border:1px solid var(--pt-flow-template-color,var(--pt-flow-accent,#167d75));border-radius:999px;background:color-mix(in srgb,var(--pt-flow-card,#fff) 94%,var(--pt-flow-template-color,var(--pt-flow-accent,#167d75)));box-shadow:0 6px 18px #17211d1f;backdrop-filter:blur(10px);-webkit-backdrop-filter:blur(10px);color:var(--pt-flow-fg,#17211d);font:600 11px/1.25 "IBM Plex Mono","Noto Sans SC",monospace;white-space:pre-wrap;overflow-wrap:anywhere;text-align:center;pointer-events:none;opacity:0;transform:translate(-50%,-100%) scale(.94)}.pt-flow-template-hint.is-visible{animation:pt-flow-template-hint 1.45s cubic-bezier(.22,1,.36,1) forwards}@keyframes pt-flow-template-hint{0%{opacity:0;transform:translate(-50%,-86%) scale(.94)}14%,78%{opacity:1;transform:translate(-50%,-100%) scale(1)}100%{opacity:0;transform:translate(-50%,-108%) scale(.98)}}
        .flow-graph-svg{display:block;width:var(--pt-flow-scene-width,100%);height:auto;margin:0 auto;overflow:visible}
        .flow-language-label{fill:var(--pt-flow-muted);font:600 12px "Noto Sans SC",sans-serif;letter-spacing:.08em;transition:fill var(--pt-motion-fast,180ms) var(--pt-flow-ease)}
        .flow-graph-svg .edgePath{fill:none;stroke:var(--pt-flow-border);stroke-width:1.1;opacity:.55;stroke-linecap:round;stroke-linejoin:round;shape-rendering:geometricPrecision;transition:opacity var(--pt-motion-fast,180ms) var(--pt-flow-ease)}
        .flow-graph-svg .node rect{fill:var(--pt-flow-card);stroke:none;stroke-width:0;rx:7}
        .flow-graph-svg .node{--pt-flow-node-shadow-color:var(--pt-flow-template-color,var(--pt-flow-accent))}
        .flow-graph-svg .node[data-flow-child-template]{--pt-flow-node-shadow-color:var(--pt-flow-child-color)}
        .flow-graph-svg .node>rect:first-child{filter:drop-shadow(0 2px 3px #17211d0d);transition:fill var(--pt-motion-fast,180ms) var(--pt-flow-ease),filter var(--pt-motion-fast,180ms) var(--pt-flow-ease)}
        .flow-graph-svg .node[data-flow-template]>rect:first-child{fill:color-mix(in srgb,var(--pt-flow-card) var(--pt-flow-node-base),var(--pt-flow-template-color));filter:drop-shadow(0 3px 6px color-mix(in srgb,var(--pt-flow-node-shadow-color) var(--pt-flow-shadow-alpha),transparent))}
        .flow-graph-svg .node.is-hovered:not(.is-current-entry)>rect:first-child{fill:color-mix(in srgb,var(--pt-flow-card) var(--pt-flow-node-hover),var(--pt-flow-template-color,var(--pt-flow-accent)));filter:drop-shadow(0 3px 7px color-mix(in srgb,var(--pt-flow-node-shadow-color) var(--pt-flow-shadow-current),transparent))}
        .flow-graph-svg .node.is-current-entry>rect:first-child{fill:color-mix(in srgb,var(--pt-flow-card) var(--pt-flow-node-current),var(--pt-flow-template-color,var(--pt-flow-accent)));filter:var(--pt-current-glow,drop-shadow(0 0 8px color-mix(in srgb,var(--pt-flow-node-shadow-color) var(--pt-current-strength,58%),transparent)))}
        .flow-graph-svg .node.is-current-entry .nodeLabel{font-weight:var(--pt-current-weight,700)}
        .flow-empty-branch{fill:var(--pt-flow-muted);font:12px sans-serif;pointer-events:none}
        .flow-slot-number{fill:var(--pt-flow-muted);font:10px sans-serif;pointer-events:none}
        .flow-graph-svg .nodeLabel{fill:var(--pt-flow-fg);font:var(--pt-flow-font,13px) "IBM Plex Mono","Noto Sans SC","Consolas",monospace;pointer-events:none}
        .flow-graph-svg .edgePaths{pointer-events:none}
        .flow-graph-svg .junction{fill:var(--pt-flow-border);stroke:none;opacity:.3;pointer-events:none;transition:opacity var(--pt-motion-fast,180ms) var(--pt-flow-ease),fill var(--pt-motion-fast,180ms) var(--pt-flow-ease);vector-effect:non-scaling-stroke}
        .flow-graph-svg .junction.is-emphasized{opacity:.85}
        @media(prefers-reduced-motion:reduce){.flow-graph-svg .node>rect:first-child,.flow-graph-svg .edgePath,.flow-graph-svg .junction,.flow-language-label{transition:none}.pt-flow-template-hint.is-visible{animation:none;opacity:1;transform:translate(-50%,-100%) scale(1)}}
      `;
      documentLike.head?.append(style);
    }

    function findPathNode(path) {
      const value = String(path);
      const colon = value.indexOf(':');
      let language = '';
      let rawPath = value;
      if (colon === 7 && value.startsWith('english:')) {
        language = 'english';
        rawPath = value.slice(8);
      } else if (colon === 7 && value.startsWith('chinese:')) {
        language = 'chinese';
        rawPath = value.slice(8);
      }
      const indexed = pathNodeIndex.get(language ? value : rawPath);
      if (indexed) return indexed;
      if (rawPath === 'root') {
        if (!language) return activeGraph || container.querySelector('.pt-flow-graph');
        return pathNodeIndex.get(`${language}:root`) || activeGraph || container.querySelector('.pt-flow-graph');
      }
      // Keep a DOM fallback for callers that provide legacy paths or for a
      // partially rendered test/document implementation.
      return Array.from(container.querySelectorAll('.pt-flow-node')).find(node => (
        (!language || node.dataset?.flowLanguage === language)
        && (node.dataset?.flowPath === rawPath || node.dataset?.chinesePath === rawPath)
      )) || null;
    }

    function applyHighlights(paths, options = {}) {
      // Observation has no persistent selection layer. The ParaTranz entry is
      // the only strong highlight; explicit callers may still request focus.
      const input = (Array.isArray(paths) ? paths : [paths]).filter(Boolean);
      const targets = input.map(findPathNode).filter(Boolean);
      if (options.focus === true && targets.length === 1) {
        // In interactive browsers with real layout geometry, glide smoothly
        // instead of snapping via native scrollIntoView; preserve synchronous
        // scrollIntoView fallback for synthetic test DOMs without rects.
        const svg = activeSvg || activeRoot?.querySelector?.('.flow-graph-svg');
        const hasLayout = Boolean(activeRoot && svg?.getBoundingClientRect && targets[0].getBoundingClientRect
          && cameraViewportRect(activeRoot));
        if (hasLayout) followCurrent([input[0]], { force: true });
        else targets[0].scrollIntoView?.({ block: 'center', inline: 'center' });
      }
      return targets;
    }

    function applyCurrentEntry(paths) {
      const rawList = Array.isArray(paths) ? paths : [paths];
      const nextPaths = [];
      for (let i = 0; i < rawList.length; i++) {
        const p = rawList[i];
        if (p && nextPaths.indexOf(p) < 0) nextPaths.push(p);
      }
      if (nextPaths.length === currentEntryPaths.length) {
        let same = true;
        for (let i = 0; i < nextPaths.length; i++) {
          if (nextPaths[i] !== currentEntryPaths[i]) { same = false; break; }
        }
        if (same && (currentEntryNodes.size || currentEntryRootNodes.size || !nextPaths.length)) {
          const existing = [];
          for (const node of currentEntryRootNodes) existing.push(node);
          for (const node of currentEntryNodes) existing.push(node);
          return existing;
        }
      }
      for (const node of currentEntryNodes) node.classList.remove('is-current-entry');
      for (const node of currentEntryRootNodes) node.classList.remove('is-current-entry-root');
      currentEntryNodes.clear();
      currentEntryRootNodes.clear();
      currentEntryPaths = nextPaths;
      const result = [];
      for (let i = 0; i < nextPaths.length; i++) {
        const path = nextPaths[i];
        const target = findPathNode(path);
        if (!target) continue;
        result.push(target);
        const s = String(path);
        if (s === 'root' || s === 'english:root' || s === 'chinese:root') {
          target.classList.add('is-current-entry-root');
          currentEntryRootNodes.add(target);
        } else {
          target.classList.add('is-current-entry');
          currentEntryNodes.add(target);
        }
      }
      return result;
    }

    function select(path, target, options = {}) {
      if (!path) return;
      const language = options.language;
      if (language === 'english' || language === 'chinese') lastLanguage = language;
      applyHighlights([path], { focus: options.focus === true });
      
      const english = language === 'chinese' ? null : model?.languageLeaves?.english.find((item) => item.path === path);
      const chinese = language === 'english' ? null : model?.languageLeaves?.chinese.find((item) => item.path === path);
      const entry = english || chinese ? { english: english || null, chinese: chinese || null, language: language || lastLanguage } : null;
      rememberViewState();
      if (options.notify !== false) onSelect(path, entry || null);
    }

    function consumePanSuppressedClick(target) {
      if (!panSuppressedTarget) return false;
      const suppressed = panSuppressedTarget === target;
      panSuppressedTarget = null;
      return suppressed;
    }

    function closestFlowNode(target) {
      if (!target) return null;
      const closest = target.closest?.('.pt-flow-node');
      if (closest) return closest;
      let current = target;
      while (current) {
        if (current.classList?.contains?.('pt-flow-node')) return current;
        current = current.parentNode || null;
      }
      return null;
    }

    function flowBounds(language) {
      if (!activeRoot) return null;
      const prefix = language === 'chinese' ? 'chinese' : 'english';
      const bounds = {
        left: Number(activeRoot.dataset[`${prefix}Left`]),
        right: Number(activeRoot.dataset[`${prefix}Right`]),
        top: Number(activeRoot.dataset[`${prefix}Top`]),
        bottom: Number(activeRoot.dataset[`${prefix}Bottom`]),
      };
      return Object.values(bounds).every(Number.isFinite) ? bounds : null;
    }

    function centerLanguage(language = lastLanguage, userInitiated = false, allowFit = false) {
      if (!activeRoot) return null;
      const mode = model?.mode || normalizeLanguageMode(currentOptions.mode);
      const target = mode === 'bilingual' ? 'bilingual' : mode;
      const bounds = target === 'bilingual'
        ? (() => {
          const english = flowBounds('english');
          const chinese = flowBounds('chinese');
          return english && chinese ? {
            left: Math.min(english.left, chinese.left),
            right: Math.max(english.right, chinese.right),
            top: Math.min(english.top, chinese.top),
            bottom: Math.max(english.bottom, chinese.bottom),
          } : null;
        })()
        : flowBounds(target);
      if (!bounds) return null;
      cancelCamera();
      if (userInitiated) {
        const anchor = captureCameraAnchor();
        if (anchor) {
          const startZoom = currentZoom;
          const targetX = (bounds.left + bounds.right) / 2;
          const targetY = (bounds.top + bounds.bottom) / 2;
          const distance = Math.hypot(targetX - anchor.worldX, targetY - anchor.worldY)
            * (Number(activeRoot.dataset.flowScale) || startZoom / 100) * Math.max(1, 100 / startZoom);
          const duration = adaptiveCameraDuration(Math.max(distance, Math.abs(100 - startZoom) * 4), 200, 320);
          if (target !== 'bilingual') lastLanguage = target;
          activeRoot.dataset.centerTarget = target;
          viewInitialized = true;
          userMoved = true;
          animateCamera(duration, progress => {
            const eased = easeCamera(progress);
            applyZoom(startZoom + (100 - startZoom) * eased, activeRoot, true, true, false, {
              continuous: true,
              anchor: {
                x: anchor.x,
                y: anchor.y,
                worldX: anchor.worldX + (targetX - anchor.worldX) * eased,
                worldY: anchor.worldY + (targetY - anchor.worldY) * eased,
              },
            });
          }, () => rememberViewState(activeRoot));
          return { language: target, zoom: 100, x: activeRoot.scrollLeft, y: activeRoot.scrollTop };
        }
        applyZoom(100, activeRoot, true, true);
      }
      if (allowFit) fitToViewport({ onlyIfUnmoved: false, bounds, target });
      const scale = Number(activeRoot.dataset.flowScale) || currentZoom / 100;
      const x = (bounds.left + bounds.right) / 2 * scale;
      const y = (bounds.top + bounds.bottom) / 2 * scale;
      if (!Number.isFinite(x) || !Number.isFinite(y)) return null;
      if (target !== 'bilingual') lastLanguage = target;
      activeRoot.dataset.centerTarget = target;
      writeViewportScroll(
        activeRoot,
        Math.max(0, x - (Number(activeRoot.clientWidth) || 0) / 2),
        currentOptions.externalVerticalScroll === true ? 0 : Math.max(0, y - (Number(activeRoot.clientHeight) || 0) / 2),
      );
      clearScrollExpectations();
      viewInitialized = true;
      // An explicit recenter is still a user-owned viewport decision. Keep
      // that interaction marker so later resize/rerender work cannot treat the
      // view as untouched and silently apply another auto-fit.
      userMoved = userInitiated === true;
      rememberViewState(activeRoot);
      return { language: target, x: activeRoot.scrollLeft, y: activeRoot.scrollTop };
    }

    /**
     * Fit width while preserving the horizontal world center and scroll Y.
     *
     * `flowSceneWidth` includes the intentionally large panning margins around
     * the tree.  The fit target is therefore the actual node bounds, converted
     * through the SVG/base scene scale, rather than the SVG document width.
     * Automatic zoom is clamped to 75..100%.
     * With external vertical scrolling the body remains the sole vertical
     * scroll owner; only horizontal centering is applied here.
     */
    function fitToViewport(options = {}) {
      if (!activeRoot || destroyed) return null;
      if (options.onlyIfUnmoved === true && userMoved) return null;
      cancelCamera();
      const mode = model?.mode || normalizeLanguageMode(currentOptions.mode);
      const target = options.target || (mode === 'bilingual' ? 'bilingual' : mode);
      const bounds = options.bounds || (target === 'bilingual'
        ? (() => {
          const english = flowBounds('english');
          const chinese = flowBounds('chinese');
          return english && chinese ? {
            left: Math.min(english.left, chinese.left),
            right: Math.max(english.right, chinese.right),
            top: Math.min(english.top, chinese.top),
            bottom: Math.max(english.bottom, chinese.bottom),
          } : null;
        })()
        : flowBounds(target));
      const viewportWidth = Number(activeRoot.clientWidth) || 0;
      const boundsWidth = Number(bounds?.right) - Number(bounds?.left);
      const svg = activeSvg || activeRoot.querySelector?.('.flow-graph-svg');
      const sceneWidth = Number(svg?.dataset?.flowSceneWidth);
      if (!bounds || !(viewportWidth > 0) || !(boundsWidth > 0) || !(sceneWidth > 0) || !svg) return null;

      // Recompute the base width for this viewport.  A compact scene may have
      // been first rendered while hidden (clientWidth=0); retaining that old
      // base would make the later visible fit use the wrong coordinate scale.
      const baseWidth = Math.max(sceneWidth, viewportWidth);
      const worldScaleAt100 = baseWidth / sceneWidth;
      const rawZoom = viewportWidth / (boundsWidth * worldScaleAt100) * 100;
      const minimumZoom = options.minimumZoom === 50 ? 50 : 75;
      const fittedZoom = Math.max(minimumZoom, Math.min(100, Math.floor(rawZoom)));
      viewInitialized = true;
      // Auto-fit is not a user interaction.  Preserve a caller's interaction
      // marker when fitToViewport is explicitly asked to be conservative.
      if (options.preserveUserMoved !== true) userMoved = options.userInitiated === true;
      lastMeasuredWidth = viewportWidth;
      if (options.userInitiated === true) {
        const startZoom = currentZoom;
        const startBaseWidth = Number(svg.dataset.flowBaseWidth) || sceneWidth;
        const anchor = captureCameraAnchor();
        // Fit keeps the vertical scene baseline in place, while its horizontal
        // anchor remains the current visible world center. It is not recenter.
        if (anchor) { anchor.worldY = 0; anchor.y = svg.getBoundingClientRect().top; }
        const paintFit = progress => {
          const eased = easeCamera(progress);
          svg.dataset.flowBaseWidth = String(startBaseWidth + (baseWidth - startBaseWidth) * eased);
          applyZoom(startZoom + (fittedZoom - startZoom) * eased, activeRoot, false, true, true, { anchor, continuous: true });
        };
        if (startZoom !== fittedZoom || startBaseWidth !== baseWidth) {
          const duration = adaptiveCameraDuration(Math.abs(fittedZoom - startZoom) * 6 + Math.abs(baseWidth - startBaseWidth) * 0.4, 200, 280);
          animateCamera(duration, paintFit, () => rememberViewState(activeRoot));
        } else {
          paintFit(1);
          rememberViewState(activeRoot);
        }
      } else {
        svg.dataset.flowBaseWidth = String(baseWidth);
        applyZoom(fittedZoom, activeRoot, false, true, true);
      }
      return { language: target, zoom: fittedZoom, x: activeRoot.scrollLeft, y: activeRoot.scrollTop };
    }

    function followCurrent(paths, options = {}) {
      if (!activeRoot || destroyed) return false;
      const forced = options.force === true;
      const allowed = options.autoFollowCurrent !== undefined
        ? options.autoFollowCurrent !== false
        : autoFollowCurrent;
      if (!forced && !allowed) return false;
      const targets = [...new Set((Array.isArray(paths) ? paths : [paths]).map(findPathNode).filter(Boolean))];
      if (!targets.length) return false;
      const scroll = currentOptions.externalScrollElement;
      const svg = activeSvg || activeRoot.querySelector?.('.flow-graph-svg');
      const svgRect = svg?.getBoundingClientRect?.();
      const boxes = targets.map(node => node.getBoundingClientRect?.()).filter(Boolean);
      const scale = Number(activeRoot.dataset.flowScale) || currentZoom / 100;
      if (!svg || !svgRect || boxes.length !== targets.length || !(scale > 0)) return false;

      // Determine the visible camera frame; if the graph is currently scrolled
      // outside the external scroll owner, compute a smooth scrollDelta rather
      // than snapping scrollTop abruptly before animating.
      let scrollDelta = 0;
      let frame = cameraViewportRect(activeRoot);
      if (scroll) {
        const graphRect = activeRoot.getBoundingClientRect?.();
        const scrollRect = scroll.getBoundingClientRect?.();
        const browserViewport = viewportHost.visualViewport;
        const bLeft = Number.isFinite(Number(browserViewport?.offsetLeft)) ? Number(browserViewport.offsetLeft) : 0;
        const bTop = Number.isFinite(Number(browserViewport?.offsetTop)) ? Number(browserViewport.offsetTop) : 0;
        const bWidth = Number(browserViewport?.width) || Number(viewportHost.innerWidth) || Infinity;
        const bHeight = Number(browserViewport?.height) || Number(viewportHost.innerHeight) || Infinity;
        if (graphRect && scrollRect) {
          const sLeft = Math.max(Number(scrollRect.left), bLeft);
          const sRight = Math.min(Number(scrollRect.right), bLeft + bWidth);
          const sTop = Math.max(Number(scrollRect.top), bTop);
          const sBottom = Math.min(Number(scrollRect.bottom), bTop + bHeight);
          if (sRight > sLeft && sBottom > sTop) {
            if (graphRect.bottom <= sTop) scrollDelta = graphRect.bottom - sBottom;
            else if (graphRect.top >= sBottom) scrollDelta = graphRect.top - sTop;
            if (scrollDelta !== 0) {
              const shiftedTop = Math.max(Number(graphRect.top) - scrollDelta, sTop);
              const shiftedBottom = Math.min(Number(graphRect.bottom) - scrollDelta, sBottom);
              const shiftedLeft = Math.max(Number(graphRect.left), sLeft);
              const shiftedRight = Math.min(Number(graphRect.right), sRight);
              if (shiftedRight > shiftedLeft && shiftedBottom > shiftedTop) {
                frame = { left: shiftedLeft, right: shiftedRight, top: shiftedTop, bottom: shiftedBottom };
              }
            }
          }
        }
      }
      if (!frame || !(frame.bottom > frame.top) || !(frame.right > frame.left)) return false;

      let minLeft = Infinity, maxRight = -Infinity, minTop = Infinity, maxBottom = -Infinity;
      for (let i = 0; i < boxes.length; i++) {
        const b = boxes[i];
        if (b.left < minLeft) minLeft = b.left;
        if (b.right > maxRight) maxRight = b.right;
        if (b.top < minTop) minTop = b.top;
        if (b.bottom > maxBottom) maxBottom = b.bottom;
      }
      const targetMinTop = minTop - scrollDelta;
      const targetMaxBottom = maxBottom - scrollDelta;
      const targetCenterX = (minLeft + maxRight) * 0.5;
      const targetCenterY = (targetMinTop + targetMaxBottom) * 0.5;
      const frameW = frame.right - frame.left;
      const frameH = frame.bottom - frame.top;

      // Smart comfort dead-zone (~55% central viewport band, unclipped):
      // when automatic follow sees the target is already comfortably in view,
      // skip jarring micro-jumps.
      if (!forced && scrollDelta === 0) {
        const pad = 8;
        const marginX = frameW * 0.225;
        const marginY = frameH * 0.225;
        const unclipped = minLeft >= frame.left + pad && maxRight <= frame.right - pad
          && targetMinTop >= frame.top + pad && targetMaxBottom <= frame.bottom - pad;
        const inComfortZone = targetCenterX >= frame.left + marginX && targetCenterX <= frame.right - marginX
          && targetCenterY >= frame.top + marginY && targetCenterY <= frame.bottom - marginY;
        if (unclipped && inComfortZone) return false;
      }

      cancelCamera();
      if (options.adjustZoom === true) {
        fitToViewport({ minimumZoom: 50 });
        const afterSvgRect = svg.getBoundingClientRect?.();
        const afterBoxes = targets.map(node => node.getBoundingClientRect?.()).filter(Boolean);
        const afterScale = Number(activeRoot.dataset.flowScale) || currentZoom / 100;
        if (afterSvgRect && afterBoxes.length === targets.length && afterScale > 0) {
          minLeft = Infinity; maxRight = -Infinity; minTop = Infinity; maxBottom = -Infinity;
          for (let i = 0; i < afterBoxes.length; i++) {
            const b = afterBoxes[i];
            if (b.left < minLeft) minLeft = b.left;
            if (b.right > maxRight) maxRight = b.right;
            if (b.top < minTop) minTop = b.top;
            if (b.bottom > maxBottom) maxBottom = b.bottom;
          }
        }
      }

      const activeScale = Number(activeRoot.dataset.flowScale) || currentZoom / 100;
      const finalCx = (minLeft + maxRight) * 0.5;
      const finalCy = (minTop - scrollDelta + maxBottom - scrollDelta) * 0.5;
      const dx = finalCx - (frame.left + frame.right) * 0.5;
      const dy = finalCy - (frame.top + frame.bottom) * 0.5;
      const distance = Math.hypot(dx, dy) + Math.abs(scrollDelta);
      if (!forced && distance < 2) return false;

      const startScrollLeft = Number(activeRoot.scrollLeft) || 0;
      const maxScrollLeft = Number.isFinite(Number(activeRoot.scrollWidth)) && activeRoot.scrollWidth > activeRoot.clientWidth
        ? activeRoot.scrollWidth - activeRoot.clientWidth : Infinity;
      const targetScrollLeft = Math.max(0, Math.min(maxScrollLeft, startScrollLeft + dx));
      const startExternalTop = scroll ? (Number(scroll.scrollTop) || 0) : 0;
      const targetExternalTop = scroll ? Math.max(0, startExternalTop + scrollDelta) : 0;
      const isExternalVertical = currentOptions.externalVerticalScroll === true;
      const sceneHeight = Number(svg.dataset.flowSceneHeight) || 0;
      if (isExternalVertical && verticalSceneOffset === null) {
        verticalSceneOffset = -Number(svg.dataset.flowMarginY || 0);
      }
      const startOffsetY = verticalSceneOffset || 0;
      const targetOffsetY = isExternalVertical ? startOffsetY - dy / activeScale : startOffsetY;
      const startScrollTop = Number(activeRoot.scrollTop) || 0;
      const targetScrollTop = isExternalVertical ? startScrollTop : Math.max(0, startScrollTop + dy);

      if (isExternalVertical && activeGraph && targetOffsetY > startOffsetY) {
        const expandedHeight = Math.max(0, (sceneHeight + targetOffsetY) * activeScale);
        activeGraph.style?.setProperty?.('--pt-flow-scene-height', `${expandedHeight}px`);
      }

      const duration = Number.isFinite(options.duration)
        ? Math.max(0, options.duration)
        : adaptiveCameraDuration(distance, 180, 340);

      const paint = progress => {
        const eased = easeCamera(progress);
        const curLeft = startScrollLeft + (targetScrollLeft - startScrollLeft) * eased;
        if (scroll && scrollDelta !== 0) {
          writeExternalScroll(scroll, startExternalTop + (targetExternalTop - startExternalTop) * eased);
        }
        if (isExternalVertical) {
          writeViewportScroll(activeRoot, curLeft, undefined);
          verticalSceneOffset = startOffsetY + (targetOffsetY - startOffsetY) * eased;
          svg.style.transform = `translateY(${verticalSceneOffset * activeScale}px)`;
        } else {
          writeViewportScroll(activeRoot, curLeft, startScrollTop + (targetScrollTop - startScrollTop) * eased);
        }
      };

      const finish = () => {
        if (isExternalVertical && activeGraph) {
          const finalHeight = Math.max(0, (sceneHeight + verticalSceneOffset) * activeScale);
          activeGraph.style?.setProperty?.('--pt-flow-scene-height', `${finalHeight}px`);
          if (typeof currentOptions.onSceneHeight === 'function') currentOptions.onSceneHeight(finalHeight);
        }
        rememberViewState(activeRoot);
      };

      animateCamera(duration, paint, finish);
      userMoved = true;
      return true;
    }

    function setAutoFollow(enabled) {
      autoFollowCurrent = enabled !== false;
      currentOptions.autoFollowCurrent = autoFollowCurrent;
      if (!autoFollowCurrent) cancelCamera();
      return autoFollowCurrent;
    }

    function updatePreferences(prefs = {}) {
      if (!prefs || typeof prefs !== 'object') return controller;
      if (prefs.autoFollowCurrent !== undefined) setAutoFollow(prefs.autoFollowCurrent);
      for (const key of ['motionDuration', 'autoFitOnResize', 'showTemplateHints', 'tooltipDelay', 'zoomStep', 'wheelZoomSensitivity']) {
        if (prefs[key] !== undefined) currentOptions[key] = prefs[key];
      }
      if (Number.isFinite(prefs.motionDuration) && activeGraph) {
        activeGraph.style?.setProperty?.('--pt-motion-fast', `${prefs.motionDuration}ms`);
      }
      if (prefs.highlightBold !== undefined) {
        currentOptions.highlightBold = prefs.highlightBold;
        activeGraph?.style?.setProperty?.('--pt-current-weight', prefs.highlightBold === false ? '400' : '700');
      }
      if (prefs.highlightStrength !== undefined) {
        currentOptions.highlightStrength = prefs.highlightStrength;
        const strength = Math.max(0, Math.min(100, prefs.highlightStrength ?? 58));
        activeGraph?.style?.setProperty?.('--pt-current-strength', `${strength}%`);
        if (strength === 0) activeGraph?.style?.setProperty?.('--pt-current-glow', 'none');
        else activeGraph?.style?.removeProperty?.('--pt-current-glow');
      }
      return controller;
    }

    function centerOn(target, options = {}) {
      if (!target || target === 'english' || target === 'chinese' || target === 'bilingual') {
        return centerLanguage(target || lastLanguage, true);
      }
      return followCurrent(Array.isArray(target) ? target : [target], { ...options, force: options.force !== false });
    }

    function getState() {
      const state = {
        mode: model?.mode || normalizeLanguageMode(currentOptions.mode),
        zoom: currentZoom,
        targetLanguage: lastLanguage,
        initialized: viewInitialized,
        userMoved,
      };
      if (currentOptions.externalVerticalScroll === true || currentOptions.externalScrollElement) {
        const left = Number(activeRoot?.scrollLeft);
        const externalTop = Number(currentOptions.externalScrollElement?.scrollTop);
        state.scrollLeft = Number.isFinite(left) ? left : storedScrollLeft;
        state.externalScrollTop = Number.isFinite(externalTop) ? externalTop : storedExternalScrollTop;
        if (verticalSceneOffset !== null) state.sceneOffsetY = verticalSceneOffset;
      }
      return state;
    }

    function rememberViewState(root = activeRoot) {
      if (root) {
        const left = Number(root.scrollLeft);
        const top = Number(root.scrollTop);
        if (Number.isFinite(left)) storedScrollLeft = left;
        if (Number.isFinite(top)) storedScrollTop = top;
      }
      const externalTop = Number(currentOptions.externalScrollElement?.scrollTop);
      if (Number.isFinite(externalTop)) storedExternalScrollTop = externalTop;
      viewStateByContainer.set(container, {
        ...getState(), scrollLeft: storedScrollLeft, scrollTop: storedScrollTop,
        externalScrollTop: storedExternalScrollTop, sceneIdentity,
        lastMeasuredWidth,
      });
    }

    function setState(state = {}) {
      cancelCamera();
      if (Number.isFinite(Number(state.sceneOffsetY))) verticalSceneOffset = Number(state.sceneOffsetY);
      if (state.mode !== undefined) currentOptions.mode = normalizeLanguageMode(state.mode);
      if (state.targetLanguage === 'english' || state.targetLanguage === 'chinese') lastLanguage = state.targetLanguage;
      if (state.zoom !== undefined) currentZoom = Number.isFinite(Number(state.zoom))
        ? Math.max(50, Math.min(150, Number(state.zoom))) : 100;
      if (state.initialized !== undefined) viewInitialized = state.initialized === true;
      if (state.userMoved !== undefined) userMoved = state.userMoved === true;
      if (Number.isFinite(Number(state.scrollLeft))) {
        storedScrollLeft = Number(state.scrollLeft);
        if (activeRoot) activeRoot.scrollLeft = storedScrollLeft;
      }
      if (Number.isFinite(Number(state.scrollTop))) {
        storedScrollTop = Number(state.scrollTop);
        if (activeRoot && currentOptions.externalVerticalScroll !== true) activeRoot.scrollTop = storedScrollTop;
      }
      if (Number.isFinite(Number(state.externalScrollTop))) {
        storedExternalScrollTop = Number(state.externalScrollTop);
        if (currentOptions.externalScrollElement) currentOptions.externalScrollElement.scrollTop = storedExternalScrollTop;
      }
      render(currentOptions);
      return getState();
    }

    function setMode(mode) {
      cancelCamera();
      const normalized = normalizeLanguageMode(mode);
      const changed = normalized !== currentOptions.mode;
      if (normalized !== 'bilingual') lastLanguage = normalized;
      currentOptions = { ...currentOptions, mode: normalized };
      saveLanguageMode(normalized);
      render(currentOptions);
      currentOptions.onModeChange?.(normalized, controller);
      if (changed && !viewportHost.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches) {
        (activeSvg || activeRoot?.querySelector?.('.flow-graph-svg'))?.animate?.(
          [{ opacity: .72 }, { opacity: 1 }],
          { duration: 160, easing: 'cubic-bezier(.22,1,.36,1)' },
        );
      }
      return normalized;
    }

  function rootIdentity(options = {}) {
    const explicit = options.rootIdentity ?? options.sentenceRootIdentity;
    if (explicit != null && explicit !== '') return String(explicit);
    const root = options.row || options.root || options.sentenceRoot;
    const { physical, key, index, id } = rowIdentity(root && typeof root === 'object' ? root : options);
    return physical || key || index !== null || id ? compositeKey(physical, key, index, id) : '';
  }

  // Identity deliberately excludes the translated Chinese text. Translation
  // hydration must update highlights/content in place, not reset the user's
  // viewport. The English/source serialization is canonical for the scene;
  // the exact root row identity separates duplicate English sentences.
  function modelSceneIdentity(value, options = {}) {
    const explicit = options.sentenceIdentity;
    const english = typeof options.englishComplete === 'string' && options.englishComplete
      ? options.englishComplete
      : (typeof options.sourceTemplate === 'string' && options.sourceTemplate
        ? options.sourceTemplate
        : (value?.english ? serialize(value.english) : ''));
    const root = explicit == null || explicit === '' ? rootIdentity(options) : String(explicit);
    // Keep a useful discriminator even for synthetic callers that omit row
    // metadata; the canonical English text remains the primary identity.
    return compositeKey(root || String(options.kind || ''), english);
  }

  // A rebuilt sentence owns the viewport.  Row identity belongs to the
  // highlight layer and must not make an otherwise unchanged sentence look
  // like a new scene.  Callers that have a stronger sentence key (for
  // example a registry/layout identity) may provide it explicitly.
  function sentenceSceneIdentity(model, options = {}) {
    // `sceneIdentity` is an internal persisted snapshot used to compare the
    // previous render; treating it as an input override would make every
    // subsequent sentence inherit the old identity.  Only an explicit caller
    // sentence key may override the reconstructed model identity.
    const explicit = options.sentenceIdentity;
    return explicit == null || explicit === ''
      ? modelSceneIdentity(model, options)
      : String(explicit);
  }

    function resetView() {
      viewInitialized = false;
      userMoved = false;
      render({ ...currentOptions, resetView: false });
      return getState();
    }

    function makeControls() {
      const controls = documentLike.createElement('div');
      controls.className = 'pt-flow-controls'; controls.setAttribute('role', 'group'); controls.setAttribute('aria-label', '流程图语言');
      const button = documentLike.createElement('button');
      button.type = 'button'; button.className = 'pt-flow-control'; button.dataset.action = 'toggle-bilingual';
      button.dataset.languageMode = model.mode === 'bilingual' ? 'chinese' : 'bilingual';
      button.textContent = '⇄'; button.setAttribute('aria-label', '双语对照'); button.title = '双语对照';
      button.setAttribute('aria-pressed', String(model.mode === 'bilingual'));
      button.addEventListener('click', (event) => { event.stopPropagation?.(); setMode(button.dataset.languageMode); });
      controls.append(button);
      return controls;
    }

    function makeRecenterButton() {
      const button = documentLike.createElement('button');
      button.type = 'button'; button.className = 'pt-flow-control pt-flow-recenter'; button.dataset.action = 'recenter'; button.title = '回到当前语言树中心';
      button.setAttribute('aria-label', '回到当前语言树中心'); button.textContent = '⌾';
      button.addEventListener('click', (event) => { event.stopPropagation?.(); centerLanguage(lastLanguage, true); });
      return button;
    }

    // Return the part of the graph that is actually visible on screen.  The
    // external scroll owner is often document.body; its border box describes
    // the whole document and can be much taller than the browser viewport.
    // Treating that box as the camera frame makes auto-follow aim at the
    // document's content center instead of the visible graph center.
    function cameraViewportRect(root = activeRoot) {
      const viewportRect = root?.getBoundingClientRect?.();
      if (!viewportRect) return null;
      const externalRect = currentOptions.externalScrollElement?.getBoundingClientRect?.() || viewportRect;
      const browserViewport = viewportHost.visualViewport;
      const browserLeft = Number.isFinite(Number(browserViewport?.offsetLeft))
        ? Number(browserViewport.offsetLeft) : 0;
      const browserTop = Number.isFinite(Number(browserViewport?.offsetTop))
        ? Number(browserViewport.offsetTop) : 0;
      const browserWidth = Number(browserViewport?.width) || Number(viewportHost.innerWidth) || Infinity;
      const browserHeight = Number(browserViewport?.height) || Number(viewportHost.innerHeight) || Infinity;
      const left = Math.max(Number(viewportRect.left), Number(externalRect.left), browserLeft);
      const right = Math.min(Number(viewportRect.right), Number(externalRect.right), browserLeft + browserWidth);
      const top = Math.max(Number(viewportRect.top), Number(externalRect.top), browserTop);
      const bottom = Math.min(Number(viewportRect.bottom), Number(externalRect.bottom), browserTop + browserHeight);
      return right > left && bottom > top ? { left, right, top, bottom } : null;
    }

    function captureCameraAnchor(point, root = activeRoot) {
      const svg = (root === activeRoot ? activeSvg : null) || root?.querySelector?.('.flow-graph-svg');
      const clippingRect = cameraViewportRect(root);
      const svgRect = svg?.getBoundingClientRect?.();
      const scale = Number(root?.dataset.flowScale) || currentZoom / 100;
      if (!clippingRect || !svgRect || !(scale > 0)) return null;
      const { left, right, top, bottom } = clippingRect;
      const x = Number.isFinite(point?.x) ? Math.max(left, Math.min(right, point.x)) : (left + right) / 2;
      const y = Number.isFinite(point?.y) ? Math.max(top, Math.min(bottom, point.y)) : (top + bottom) / 2;
      return { x, y, worldX: (x - svgRect.left) / scale, worldY: (y - svgRect.top) / scale };
    }

    function changeZoom(value, options = {}) {
      cancelCamera();
      const target = snapZoom(value);
      const anchor = captureCameraAnchor(options.point);
      const start = currentZoom;
      if (options.animate === true && target !== start) {
        const duration = Number.isFinite(options.duration) ? options.duration : 200;
        animateCamera(
          duration,
          progress => applyZoom(start + (target - start) * easeCamera(progress), activeRoot, true, true, false, { anchor, continuous: true }),
          () => rememberViewState(activeRoot),
        );
        if (cameraAnimation) cameraAnimation.zoomTarget = target;
      } else applyZoom(target, activeRoot, true, true, false, { anchor });
      return target;
    }

    function applyZoom(value, root = activeRoot, markUserMoved = false, exact = false, preserveVertical = false, cameraOptions = {}) {
      const numericZoom = Number(value);
      const nextZoom = exact && Number.isFinite(numericZoom)
        ? Math.max(50, Math.min(150, cameraOptions.continuous ? numericZoom : Math.round(numericZoom)))
        : snapZoom(value);
      if (markUserMoved) {
        viewInitialized = true;
        userMoved = true;
      }
      if (!root) { currentZoom = nextZoom; return nextZoom; }
      const svg = (root === activeRoot ? activeSvg : null) || root.querySelector?.('.flow-graph-svg');
      const oldZoom = currentZoom;
      const visibleAnchor = cameraOptions.anchor || (markUserMoved && !preserveVertical && nextZoom !== oldZoom ? captureCameraAnchor(null, root) : null);
      const nextLeft = nextZoom === oldZoom
        ? (Number(root.scrollLeft) || 0)
        : zoomScrollPosition(root.scrollLeft, root.clientWidth, oldZoom, nextZoom);
      const nextTop = preserveVertical || nextZoom === oldZoom ? (Number(root.scrollTop) || 0)
        : zoomScrollPosition(root.scrollTop, root.clientHeight, oldZoom, nextZoom);
      currentZoom = nextZoom;
      root.dataset.zoom = String(nextZoom);
      const sceneWidth = Number(svg?.dataset?.flowSceneWidth);
      if (svg && Number.isFinite(sceneWidth)) {
        let baseWidth = Number(svg.dataset.flowBaseWidth);
        if (!Number.isFinite(baseWidth)) {
          baseWidth = Math.max(sceneWidth, Number(root.clientWidth) || 0);
          svg.dataset.flowBaseWidth = String(baseWidth);
        }
        svg.style?.setProperty('--pt-flow-scene-width', `${baseWidth * nextZoom / 100}px`);
        root.dataset.flowScale = String((baseWidth / sceneWidth) * nextZoom / 100);
      }
      const graph = root.parentNode;
      const sceneHeight = Number(svg?.dataset?.flowSceneHeight);
      const flowScale = Number(root.dataset.flowScale);
      let scaledSceneHeight = Number.isFinite(sceneHeight) && Number.isFinite(flowScale)
        ? sceneHeight * flowScale : 0;
      if (currentOptions.externalVerticalScroll === true && svg) {
        // Start the tree immediately below the complete sentence. The upper
        // canvas margin remains available through drag offset, not visible whitespace.
        if (verticalSceneOffset === null) verticalSceneOffset = -Number(svg.dataset.flowMarginY || 0);
        const offset = verticalSceneOffset * flowScale;
        svg.style.transform = `translateY(${offset}px)`;
        scaledSceneHeight = Math.max(0, scaledSceneHeight + offset);
      }
      if (currentOptions.externalVerticalScroll === true && graph) {
        graph.style?.setProperty?.('--pt-flow-scene-height', `${scaledSceneHeight}px`);
      }
      if (typeof currentOptions.onSceneHeight === 'function') currentOptions.onSceneHeight(scaledSceneHeight);
      writeViewportScroll(root, nextLeft, nextTop);
      if (visibleAnchor && flowScale > 0) {
        // Measure after layout and scene-height callbacks: the body can clamp
        // its scrollTop as the scaled scene shrinks. Correct in screen space.
        for (let pass = 0; pass < 2; pass += 1) {
          const rect = svg.getBoundingClientRect?.();
          if (!rect) break;
          const dx = rect.left + visibleAnchor.worldX * flowScale - visibleAnchor.x;
          const dy = rect.top + visibleAnchor.worldY * flowScale - visibleAnchor.y;
          writeViewportScroll(root, root.scrollLeft + dx, undefined);
          if (Math.abs(dy) < .01) break;
          if (currentOptions.externalVerticalScroll === true) {
            verticalSceneOffset -= dy / flowScale;
            svg.style.transform = `translateY(${verticalSceneOffset * flowScale}px)`;
            scaledSceneHeight = Math.max(0, (sceneHeight + verticalSceneOffset) * flowScale);
            graph?.style?.setProperty?.('--pt-flow-scene-height', `${scaledSceneHeight}px`);
            if (typeof currentOptions.onSceneHeight === 'function') currentOptions.onSceneHeight(scaledSceneHeight);
          } else writeViewportScroll(root, undefined, root.scrollTop + dy);
        }
      }
      // Use the cached slider/output references directly instead of running
      // full-SVG querySelector scans on `root` (controls live outside viewport).
      if (activeZoomSlider) activeZoomSlider.value = String(nextZoom);
      if (activeZoomOutput) activeZoomOutput.textContent = `${Math.round(nextZoom)}%`;
      if (!cameraOptions.continuous) {
        clearScrollExpectations();
        rememberViewState();
      }
      return nextZoom;
    }

    function makeZoomControls(root) {
      zoomControlsCleanup();
      const controls = documentLike.createElement('div');
      controls.className = 'pt-flow-zoom';
      controls.setAttribute('role', 'group'); controls.setAttribute('aria-label', '流程图视图');
      const button = (action, label, title, handler) => {
        const element = documentLike.createElement('button');
        element.type = 'button'; element.className = 'pt-flow-control'; element.dataset.action = action;
        element.textContent = label; element.title = title; element.setAttribute('aria-label', title);
        element.addEventListener('click', event => { event.stopPropagation?.(); handler(); });
        return element;
      };
      const output = button('reset-zoom', `${currentZoom}%`, '恢复 100%（Alt＋滚轮缩放）', () => changeZoom(100, { animate: true }));
      output.dataset.flowZoomValue = 'true';
      const slider = documentLike.createElement('input');
      slider.type = 'range'; slider.min = '50'; slider.max = '150'; slider.step = '1'; slider.value = String(currentZoom);
      slider.dataset.flowZoom = 'true'; slider.title = '拖动调整缩放（50–150%）'; slider.setAttribute('aria-label', slider.title);
      slider.addEventListener('input', event => { event.stopPropagation?.(); changeZoom(Number(event.target.value)); });
      const selector = documentLike.createElement('div');
      selector.className = 'pt-flow-zoom-selector';
      const drawer = documentLike.createElement('div');
      drawer.className = 'pt-flow-zoom-drawer';
      drawer.append(slider);
      selector.append(output, drawer);
      let hideTimer = null;
      let idleTimer = null;
      let operationSession = false;
      let hovered = false;
      let focused = false;
      let dragPointerId = null;
      const cancelHide = () => {
        if (hideTimer !== null) (viewportHost.clearTimeout || clearTimeout)(hideTimer);
        hideTimer = null;
      };
      const cancelIdle = () => {
        if (idleTimer !== null) (viewportHost.clearTimeout || clearTimeout)(idleTimer);
        idleTimer = null;
      };
      const setOpen = (open, immediate = false) => {
        cancelHide();
        if (!open) cancelIdle();
        selector.classList[immediate ? 'add' : 'remove']('is-immediate-close');
        selector.classList[open ? 'add' : 'remove']('is-open');
        output.setAttribute('aria-expanded', String(open));
        slider.tabIndex = open ? 0 : -1;
      };
      const scheduleIdle = () => {
        cancelIdle();
        if (!operationSession || dragPointerId !== null) return;
        idleTimer = (viewportHost.setTimeout || setTimeout)(() => {
          idleTimer = null;
          // A completed pointer operation may expire even while the range
          // still owns focus or the stationary pointer remains over it.
          if (dragPointerId === null) setOpen(false);
        }, 1000);
      };
      const scheduleHide = () => {
        cancelHide();
        if (hovered || focused || dragPointerId !== null) return;
        hideTimer = (viewportHost.setTimeout || setTimeout)(() => {
          hideTimer = null;
          if (!hovered && !focused && dragPointerId === null) setOpen(false);
        }, 240);
      };
      selector.addEventListener('pointerenter', () => { hovered = true; setOpen(true); scheduleIdle(); });
      selector.addEventListener('pointerleave', () => { hovered = false; scheduleHide(); });
      selector.addEventListener('focusin', () => { focused = true; setOpen(true); });
      selector.addEventListener('focusout', event => {
        focused = Boolean(selector.contains?.(event.relatedTarget));
        scheduleHide();
      });
      slider.addEventListener('pointerdown', event => {
        cancelCamera();
        operationSession = true;
        cancelIdle();
        dragPointerId = event.pointerId ?? 1;
        setOpen(true);
        slider.setPointerCapture?.(dragPointerId);
      });
      const finishDrag = event => {
        if (dragPointerId === null || (event.pointerId !== undefined && event.pointerId !== dragPointerId)) return;
        const pointerId = dragPointerId;
        dragPointerId = null;
        if (event.type !== 'lostpointercapture' && slider.hasPointerCapture?.(pointerId)) slider.releasePointerCapture?.(pointerId);
        scheduleHide();
        scheduleIdle();
      };
      slider.addEventListener('pointermove', scheduleIdle);
      slider.addEventListener('input', () => { operationSession = true; setOpen(true); scheduleIdle(); });
      slider.addEventListener('keydown', event => {
        if (!['ArrowLeft', 'ArrowRight', 'ArrowUp', 'ArrowDown', 'Home', 'End', 'PageUp', 'PageDown'].includes(event.key)) return;
        operationSession = true;
        setOpen(true);
        scheduleIdle();
      });
      ['pointerup', 'pointercancel', 'lostpointercapture'].forEach(type => slider.addEventListener(type, finishDrag));
      selector.addEventListener('keydown', event => {
        if (event.key !== 'Escape') return;
        event.preventDefault?.(); event.stopPropagation?.();
        if (dragPointerId !== null) finishDrag({ pointerId: dragPointerId });
        if (documentLike.activeElement === slider) output.focus?.();
        setOpen(false, true);
      });
      setOpen(false);
      zoomControlsCleanup = () => { cancelHide(); cancelIdle(); };
      activeZoomSlider = slider;
      activeZoomOutput = output;
      controls.append(button('zoom-out', '−', '缩小（Alt＋滚轮缩放）', () => changeZoom((cameraAnimation?.zoomTarget ?? currentZoom) - (currentOptions.zoomStep || 5), { animate: true })), selector,
        button('zoom-in', '+', '放大（Alt＋滚轮缩放）', () => changeZoom((cameraAnimation?.zoomTarget ?? currentZoom) + (currentOptions.zoomStep || 5), { animate: true })),
        button('fit-width', '⛶', '适应宽度', () => fitToViewport({ userInitiated: true })), makeRecenterButton());
      return controls;
    }

    function removeTemplateHint() {
      if (templateHintTimer !== null) {
        (viewportHost.clearTimeout || clearTimeout)(templateHintTimer);
        templateHintTimer = null;
      }
      activeTemplateHint?.remove?.();
      activeTemplateHint = null;
    }

    function cancelTemplateHover() {
      if (templateHoverTimer !== null) {
        (viewportHost.clearTimeout || clearTimeout)(templateHoverTimer);
        templateHoverTimer = null;
      }
      hoveredTemplateNode = null;
      if (hoveredNodes.size) {
        for (const node of hoveredNodes) node.classList.remove('is-hovered');
        hoveredNodes.clear();
      }
    }

    function showTemplateHint(templateName, color, event, anchor) {
      if (currentOptions.showTemplateHints === false) return;
      if (!templateName) return;
      const portal = documentLike.body && typeof documentLike.body.append === 'function'
        ? documentLike.body : activeOverlay;
      if (!portal) return;
      removeTemplateHint();
      const hint = documentLike.createElement('div');
      hint.className = 'pt-flow-template-hint';
      portal.append(hint);
      activeTemplateHint = hint;
      hint.textContent = templateName;
      hint.style.position = 'fixed';
      hint.style.pointerEvents = 'none';
      hint.style.opacity = '1';
      hint.style?.setProperty?.('--pt-flow-template-color', color || 'var(--pt-flow-accent)');
      const graphStyle = viewportHost.getComputedStyle?.(activeGraph || container.querySelector?.('.pt-flow-graph'));
      ['--pt-flow-card', '--pt-flow-fg', '--pt-flow-accent'].forEach((property) => {
        const value = graphStyle?.getPropertyValue?.(property)?.trim();
        if (value) hint.style?.setProperty?.(property, value);
      });
      positionTemplateHint(hint, event, anchor, portal);
      hint.classList.add('is-visible');
      if (reducedCameraMotion()) hint.style.animation = 'none';
      hint.addEventListener?.('animationend', () => {
        if (activeTemplateHint === hint) removeTemplateHint();
      }, { once: true });
      templateHintTimer = (viewportHost.setTimeout || setTimeout)(() => {
        if (activeTemplateHint === hint) removeTemplateHint();
      }, 1550);
      templateHintTimer?.unref?.();
    }

    function positionTemplateHint(hint, event, anchor, portal = hint.parentNode) {
      if (!hint || !portal) return;
      const bounds = portal === documentLike.body ? null : portal.getBoundingClientRect?.();
      const viewportWidth = Number(viewportHost.innerWidth) || Number(documentLike.body?.clientWidth) || 0;
      const viewportHeight = Number(viewportHost.innerHeight) || Number(documentLike.body?.clientHeight) || 0;
      const eventLeft = Number(event?.clientX);
      const eventTop = Number(event?.clientY);
      const anchorBounds = anchor?.getBoundingClientRect?.();
      const anchorLeft = Number(anchorBounds?.left) + Number(anchorBounds?.width || 0) / 2;
      const anchorTop = Number(anchorBounds?.top) - 8;
      const left = Number.isFinite(eventLeft) ? eventLeft - Number(bounds?.left || 0)
        : (Number.isFinite(anchorLeft) ? anchorLeft - Number(bounds?.left || 0) : (viewportWidth ? viewportWidth / 2 : 50));
      const top = Number.isFinite(eventTop) ? eventTop - Number(bounds?.top || 0) - 8
        : (Number.isFinite(anchorTop) ? anchorTop - Number(bounds?.top || 0) : (viewportHeight ? viewportHeight / 2 : 50));
      const width = bounds ? Number(bounds.width) : viewportWidth;
      hint.style.left = width ? `${Math.max(8, Math.min(width - 8, left))}px` : '50%';
      hint.style.top = `${Math.max(28, top)}px`;
    }

    function scheduleTemplateHint(templateName, color, event, anchor) {
      if (!templateName || destroyed) return;
      cancelTemplateHover();
      hoveredTemplateNode = anchor;
      if (anchor) {
        anchor.classList.add('is-hovered');
        hoveredNodes.add(anchor);
      }
      const lang = anchor?.dataset?.flowLanguage;
      const path = anchor?.dataset?.flowPath;
      if (lang && path && model?.mode === 'bilingual') {
        const pair = model.leaves.find(entry => entry[lang]?.path === path);
        const otherLang = lang === 'english' ? 'chinese' : 'english';
        const counterpartPath = pair?.[otherLang]?.path;
        if (counterpartPath) {
          const counterpart = pathNodeIndex.get(`${otherLang}:${counterpartPath}`);
          if (counterpart && counterpart !== anchor) {
            counterpart.classList.add('is-hovered');
            hoveredNodes.add(counterpart);
          }
        }
      }
      removeTemplateHint();
      templateHoverTimer = (viewportHost.setTimeout || setTimeout)(() => {
        templateHoverTimer = null;
        if (!destroyed && hoveredTemplateNode === anchor && anchor?.parentNode) {
          showTemplateHint(templateName, color, event, anchor);
        }
      }, currentOptions.tooltipDelay ?? 250);
      templateHoverTimer?.unref?.();
    }

    function renderSvgScene(root, languageFlows) {
      if (!languageFlows.length || !documentLike?.createElement) return null;
      const childColors = new Map();
      for (let f = 0; f < languageFlows.length; f++) {
        const flowNodes = languageFlows[f].flow.nodes || [];
        for (let i = 0; i < flowNodes.length; i++) {
          const record = flowNodes[i];
          const owners = record.templateOwners;
          if (!owners || !owners.length) continue;
          const parent = record.templateToken;
          let colors = childColors.get(parent);
          if (!colors) childColors.set(parent, colors = new Map());
          for (let j = 0; j < owners.length; j++) {
            const owner = owners[j];
            const identity = owner?.row || owner?.token;
            if (owner?.token && (owner.row || owner.token !== parent) && !colors.has(identity)) {
              const index = colors.size;
              const color = index < TEMPLATE_COLORS.length - 1
                ? templateColor((record.templateIndex ?? 0) + index + 1)
                : `hsl(${((index * 137.508 + (record.templateIndex ?? 0) * 31) % 360).toFixed(2)} 42% 61%)`;
              colors.set(identity, color);
            }
          }
        }
      }
      const svgElement = documentLike.createElementNS
        ? (name) => documentLike.createElementNS('http://www.w3.org/2000/svg', name)
        : (name) => documentLike.createElement(name);
      const layoutOptions = flowLayoutSettings(currentOptions);
      // Keep a full curve reach and a readable lane even for one-line nodes.
      const NODE_GAP = layoutOptions.branchVerticalGap;
      const BRANCH_GAP = layoutOptions.branchHorizontalGap;
      const FORK_GAP = NODE_GAP + 4;
      // Respect explicit layout widths. Fitting the camera handles narrow
      // panels; a second hidden cap made the settings appear unresponsive.
      const NODE_MAX_WIDTH = layoutOptions.nodeMaxWidth;
      const BRANCH_LEAF_MAX_WIDTH = layoutOptions.branchLeafMaxWidth;
      const EMPTY_WIDTH = 56;
      const NODE_MIN_WIDTH = 44;
      const NODE_HORIZONTAL_PADDING = 24;
      const FONT_SIZE = flowFontSize(currentOptions);
      const LINE_HEIGHT = FONT_SIZE + 5;
      const LABEL_FONT = `${FONT_SIZE}px "IBM Plex Mono","Noto Sans SC","Consolas",monospace`;
      let measurementContext = measureContextByDoc.get(documentLike);
      if (measurementContext === undefined) {
        const measurementCanvas = documentLike.createElement('canvas');
        measurementContext = measurementCanvas.getContext?.('2d') || null;
        measureContextByDoc.set(documentLike, measurementContext);
      }
      let canvasFontCache = null;
      if (measurementContext) {
        measurementContext.font = LABEL_FONT;
        canvasFontCache = fontWidthCache.get(LABEL_FONT);
        if (!canvasFontCache) {
          const ascii = new Float64Array(128);
          for (let c = 0; c < 128; c++) ascii[c] = measurementContext.measureText(String.fromCharCode(c)).width;
          canvasFontCache = { ascii, other: new Map() };
          fontWidthCache.set(LABEL_FONT, canvasFontCache);
        }
      }
      const fallbackAsciiWidth = FONT_SIZE * 0.6;
      const fallbackTabWidth = FONT_SIZE * 2.4;

      function charWidthCanvas(ch, code) {
        if (code < 128) return canvasFontCache.ascii[code];
        let w = canvasFontCache.other.get(ch);
        if (w === undefined) {
          w = measurementContext.measureText(ch).width;
          if (canvasFontCache.other.size < 4096) canvasFontCache.other.set(ch, w);
        }
        return w;
      }

      function labelLines(record, maxWidth) {
        const label = record.type === 'token' ? `⟦${record.node.value}⟧` : String(record.node.value || '[空]');
        const contentMaxWidth = Math.max(1, maxWidth - NODE_HORIZONTAL_PADDING);
        const rawLines = label.indexOf('\n') < 0 && label.indexOf('\r') < 0 ? [label] : label.split(/\r?\n/);
        const lines = [];
        let naturalWidth = 0;
        if (measurementContext) {
          for (let r = 0; r < rawLines.length; r++) {
            const line = rawLines[r];
            if (!line) { lines.push(''); continue; }
            const fullWidth = measurementContext.measureText(line).width;
            if (fullWidth > naturalWidth) naturalWidth = fullWidth;
            if (fullWidth <= contentMaxWidth) { lines.push(line); continue; }
            let segStart = 0;
            let segWidth = 0;
            const len = line.length;
            let i = 0;
            while (i < len) {
              const code = line.charCodeAt(i);
              let step = 1;
              if (code >= 0xd800 && code <= 0xdbff && i + 1 < len) {
                const next = line.charCodeAt(i + 1);
                if (next >= 0xdc00 && next <= 0xdfff) step = 2;
              }
              const ch = step === 1 ? line[i] : line.slice(i, i + 2);
              const cw = charWidthCanvas(ch, step === 1 ? code : 0x10000);
              if (i > segStart && segWidth + cw > contentMaxWidth) {
                // Verify boundary against actual Canvas kerning when near limit.
                const exact = measurementContext.measureText(line.slice(segStart, i + step)).width;
                if (exact > contentMaxWidth) {
                  lines.push(line.slice(segStart, i));
                  segStart = i;
                  segWidth = cw;
                  i += step;
                  continue;
                }
                segWidth = exact;
              } else {
                segWidth += cw;
              }
              i += step;
            }
            lines.push(line.slice(segStart));
          }
        } else {
          // Single-pass O(L) width accumulation + wrapping with zero regex/Array.from.
          for (let r = 0; r < rawLines.length; r++) {
            const line = rawLines[r];
            if (!line) { lines.push(''); continue; }
            let segStart = 0;
            let segWidth = 0;
            let lineWidth = 0;
            const len = line.length;
            let i = 0;
            while (i < len) {
              const code = line.charCodeAt(i);
              let step = 1;
              if (code >= 0xd800 && code <= 0xdbff && i + 1 < len) {
                const next = line.charCodeAt(i + 1);
                if (next >= 0xdc00 && next <= 0xdfff) step = 2;
              }
              const cw = (step === 2 || code > 0xff) ? FONT_SIZE : (code === 9 ? fallbackTabWidth : fallbackAsciiWidth);
              lineWidth += cw;
              if (i > segStart && segWidth + cw > contentMaxWidth) {
                lines.push(line.slice(segStart, i));
                segStart = i;
                segWidth = cw;
              } else {
                segWidth += cw;
              }
              i += step;
            }
            if (lineWidth > naturalWidth) naturalWidth = lineWidth;
            lines.push(line.slice(segStart));
          }
        }
        return {
          lines: lines.length ? lines : [''],
          width: Math.max(NODE_MIN_WIDTH, Math.min(maxWidth, naturalWidth + NODE_HORIZONTAL_PADDING)),
        };
      }

      // Two-pass O(N) layout: measureLayout computes dimensions bottom-up with
      // zero intermediate node/edge array copies, then emitLayout projects final
      // coordinates top-down in one linear pass (eliminating O(depth*nodes) shifts).
      function measureLayout(record, flow) {
        if (!record) return { kind: 'empty', width: EMPTY_WIDTH, height: 0, entry: null, exit: null };
        const node = record.node;
        if (node.type === 'text' && !String(node.value ?? '').trim()) {
          return { kind: 'empty', width: 0, height: 0, entry: null, exit: null };
        }
        if (node.type === 'text' || node.type === 'token') {
          const maxWidth = record.path.indexOf('/option:') >= 0 ? BRANCH_LEAF_MAX_WIDTH : NODE_MAX_WIDTH;
          const measured = labelLines(record, maxWidth);
          const lines = measured.lines;
          const width = measured.width;
          const height = Math.max(46, lines.length * LINE_HEIGHT + 20);
          return {
            kind: 'leaf', record, lines, width, height,
            entry: { x: width * 0.5, y: 0 }, exit: { x: width * 0.5, y: height },
          };
        }
        if (node.type === 'sequence') {
          const rawChildren = node.children || [];
          const children = [];
          let width = 0;
          for (let i = 0; i < rawChildren.length; i++) {
            const box = measureLayout(flow.byPath.get(rawChildren[i].path), flow);
            if (!box.entry) continue;
            children.push(box);
            if (box.width > width) width = box.width;
          }
          if (!children.length) return { kind: 'empty', width: EMPTY_WIDTH, height: 0, entry: null, exit: null };
          let height = 0;
          const offsetsY = new Array(children.length);
          let prevHeight = 0;
          for (let i = 0; i < children.length; i++) {
            const child = children[i];
            const spacing = i ? Math.max(NODE_GAP, Math.ceil(Math.max(prevHeight, child.height) * 0.12)) : 0;
            const y = height + spacing;
            offsetsY[i] = y;
            height = y + child.height;
            prevHeight = child.height;
          }
          const first = children[0];
          const last = children[children.length - 1];
          return {
            kind: 'sequence', width, height, children, offsetsY,
            entry: { x: (width - first.width) * 0.5 + first.entry.x, y: offsetsY[0] + first.entry.y },
            exit: { x: (width - last.width) * 0.5 + last.exit.x, y: offsetsY[children.length - 1] + last.exit.y },
          };
        }
        const rawOptions = node.options || [];
        const options = [];
        for (let i = 0; i < rawOptions.length; i++) {
          options.push(measureLayout(flow.byPath.get(rawOptions[i].path), flow));
        }
        if (!options.length) options.push({ kind: 'empty', width: EMPTY_WIDTH, height: 0, entry: null, exit: null });
        let contentWidth = BRANCH_GAP * Math.max(0, options.length - 1);
        let maxHeight = 0;
        for (let i = 0; i < options.length; i++) {
          const opt = options[i];
          contentWidth += opt.width > EMPTY_WIDTH ? opt.width : EMPTY_WIDTH;
          if (opt.height > maxHeight) maxHeight = opt.height;
        }
        const mergeY = FORK_GAP + maxHeight + FORK_GAP;
        return {
          kind: 'fork', width: contentWidth, height: mergeY + 5, options, mergeY,
          entry: { x: contentWidth * 0.5, y: 0 }, exit: { x: contentWidth * 0.5, y: mergeY + 5 },
        };
      }

      function emitLayout(box, ox, oy, out) {
        if (!box || box.kind === 'empty') return;
        if (box.kind === 'leaf') {
          out.nodes.push({
            record: box.record, lines: box.lines,
            x: ox + box.width * 0.5, y: oy + box.height * 0.5,
            width: box.width, height: box.height,
          });
          return;
        }
        if (box.kind === 'sequence') {
          const children = box.children;
          const offsetsY = box.offsetsY;
          let prevExitX = 0, prevExitY = 0;
          for (let i = 0; i < children.length; i++) {
            const child = children[i];
            const cx = ox + (box.width - child.width) * 0.5;
            const cy = oy + offsetsY[i];
            emitLayout(child, cx, cy, out);
            if (i) {
              out.edges.push({
                from: { x: prevExitX, y: prevExitY },
                to: { x: cx + child.entry.x, y: cy + child.entry.y },
              });
            }
            prevExitX = cx + child.exit.x;
            prevExitY = cy + child.exit.y;
          }
          return;
        }
        const forkX = ox + box.width * 0.5;
        const forkY = oy + 5;
        const mergeY = oy + box.mergeY;
        out.junctions.push({ x: forkX, y: forkY, kind: 'fork' }, { x: forkX, y: mergeY, kind: 'merge' });
        let x = ox;
        const options = box.options;
        for (let i = 0; i < options.length; i++) {
          const option = options[i];
          const laneWidth = option.width > EMPTY_WIDTH ? option.width : EMPTY_WIDTH;
          if (option.entry) {
            const cx = x + (laneWidth - option.width) * 0.5;
            const cy = oy + FORK_GAP;
            emitLayout(option, cx, cy, out);
            out.edges.push(
              { from: { x: forkX, y: forkY + 5 }, to: { x: cx + option.entry.x, y: cy + option.entry.y } },
              { from: { x: cx + option.exit.x, y: cy + option.exit.y }, to: { x: forkX, y: mergeY - 5 } },
            );
          } else {
            out.edges.push({ from: { x: forkX, y: forkY + 5 }, to: { x: forkX, y: mergeY - 5 }, viaX: x + laneWidth * 0.5 });
          }
          x += laneWidth + BRANCH_GAP;
        }
      }

      const viewportWidth = Number(container.clientWidth) || Number(root.clientWidth) || 0;
      const viewportHeight = Number(currentOptions.externalScrollElement?.clientHeight)
        || Number(container.clientHeight) || Number(root.clientHeight) || 0;
      // At minimum manual zoom, every edge still has half a visible viewport
      // beyond it so that dragging can bring that edge to the viewport center.
      const canvasMarginX = Math.max(320, Math.ceil(viewportWidth));
      const canvasMarginY = Math.max(260, Math.ceil(viewportHeight));
      const labelHeight = 24;
      const treeGap = 56;
      const stacked = languageFlows.length > 1 && viewportWidth > 0 && viewportWidth < 760;
      const measuredLayouts = languageFlows.map(({ language, flow }) => ({ language, box: measureLayout(flow.byPath.get('root'), flow) }));
      let widest = 1;
      for (let i = 0; i < measuredLayouts.length; i++) {
        if (measuredLayouts[i].box.width > widest) widest = measuredLayouts[i].box.width;
      }
      let nextX = canvasMarginX;
      let nextY = canvasMarginY;
      let maxSceneHeight = 1;
      const scenes = measuredLayouts.map(({ language, box }) => {
        const x = stacked ? canvasMarginX + (widest - box.width) * 0.5 : nextX;
        const y = stacked ? nextY : canvasMarginY;
        const scene = { width: box.width, height: box.height, nodes: [], junctions: [], edges: [] };
        emitLayout(box, x, y + labelHeight, scene);
        if (scene.height > maxSceneHeight) maxSceneHeight = scene.height;
        const item = { language, scene, centerX: x + box.width * 0.5, labelY: y + 12, centerY: y + labelHeight + box.height * 0.5 };
        nextX += box.width + treeGap;
        nextY += box.height + labelHeight + treeGap;
        return item;
      });
      const contentWidth = stacked ? widest + canvasMarginX * 2 : Math.max(1, nextX - treeGap + canvasMarginX);
      const contentHeight = stacked ? nextY - treeGap + canvasMarginY
        : maxSceneHeight + canvasMarginY * 2 + labelHeight;
      for (let i = 0; i < scenes.length; i++) {
        if (!flowSceneGeometryValid(scenes[i].scene, contentWidth, contentHeight, 0)) {
          throw new Error('flow scene geometry invariant violated');
        }
      }
      const svg = svgElement('svg');
      svg.classList?.add('flow-graph-svg');
      if (!svg.classList) svg.setAttribute('class', 'flow-graph-svg');
      const ceilW = Math.ceil(contentWidth);
      const ceilH = Math.ceil(contentHeight);
      svg.setAttribute('viewBox', `0 0 ${ceilW} ${ceilH}`);
      svg.setAttribute('width', String(ceilW));
      svg.setAttribute('height', String(ceilH));
      svg.dataset.flowSceneWidth = String(ceilW);
      svg.dataset.flowSceneHeight = String(ceilH);
      svg.dataset.flowMarginY = String(canvasMarginY);
      svg.style?.setProperty?.('--pt-flow-scene-width', `${ceilW}px`);
      svg.setAttribute('role', 'img');
      svg.setAttribute('aria-label', model.mode === 'bilingual' ? 'Ink 中英对照分支结构图' : `Ink ${model.mode === 'chinese' ? '中文' : '英文'}分支结构图`);
      svg.dataset.flowDirection = 'top-to-bottom';
      svg.dataset.flowLanes = stacked ? 'stacked' : 'side-by-side';

      for (let s = 0; s < scenes.length; s++) {
        const { language, scene } = scenes[s];
        const prefix = language === 'chinese' ? 'chinese' : 'english';
        const nodes = scene.nodes;
        if (!nodes.length) continue;
        let minL = Infinity, maxR = -Infinity, minT = Infinity, maxB = -Infinity;
        for (let i = 0; i < nodes.length; i++) {
          const p = nodes[i];
          const hw = p.width * 0.5, hh = p.height * 0.5;
          if (p.x - hw < minL) minL = p.x - hw;
          if (p.x + hw > maxR) maxR = p.x + hw;
          if (p.y - hh < minT) minT = p.y - hh;
          if (p.y + hh > maxB) maxB = p.y + hh;
        }
        root.dataset[`${prefix}Left`] = String(minL);
        root.dataset[`${prefix}Right`] = String(maxR);
        root.dataset[`${prefix}Top`] = String(minT);
        root.dataset[`${prefix}Bottom`] = String(maxB);
      }

      const defs = svgElement('defs');
      const marker = svgElement('marker');
      const markerId = `pt-flow-arrow-${++markerSerial}`;
      const markerUrl = `url(#${markerId})`;
      marker.setAttribute('id', markerId); marker.setAttribute('markerWidth', '7'); marker.setAttribute('markerHeight', '7');
      marker.setAttribute('markerUnits', 'userSpaceOnUse');
      marker.setAttribute('refX', '6'); marker.setAttribute('refY', '3.5'); marker.setAttribute('orient', 'auto');
      const arrow = svgElement('path'); arrow.setAttribute('d', 'M0,0 L7,3.5 L0,7 z'); arrow.setAttribute('fill', 'context-stroke');
      marker.append(arrow); defs.append(marker); svg.append(defs);
      const pointKeyXY = (x, y) => (Math.round(x * 100) + 10000000) * 20000000 + (Math.round(y * 100) + 10000000);
      const curveReach = (startY, endY) => Math.max(6, Math.min(36, (endY - startY) * 0.45));
      for (let s = 0; s < scenes.length; s++) {
        const { language, scene, centerX, centerY, labelY } = scenes[s];
        const treeLayer = svgElement('g'); treeLayer.classList?.add('flow-language-tree'); treeLayer.dataset.flowLanguage = language;
        pathNodeIndex.set(`${language}:root`, treeLayer);
        const label = svgElement('text'); label.classList?.add('flow-language-label'); label.dataset.flowLanguage = language;
        label.setAttribute('x', String(centerX)); label.setAttribute('y', String(labelY)); label.setAttribute('text-anchor', 'middle');
        label.textContent = language === 'chinese' ? '中文' : 'ENGLISH';
        const edgeLayer = svgElement('g'); edgeLayer.classList?.add('edgePaths');
        const nodeLayer = svgElement('g'); nodeLayer.classList?.add('nodes');
        treeLayer.append(label, edgeLayer, nodeLayer); svg.append(treeLayer);
        root.dataset[language === 'chinese' ? 'chineseCenterX' : 'englishCenterX'] = String(centerX);
        root.dataset[language === 'chinese' ? 'chineseCenterY' : 'englishCenterY'] = String(centerY);
        const edges = scene.edges;
        for (let i = 0; i < edges.length; i++) {
          const { from, to, viaX } = edges[i];
          const pathEl = svgElement('path'); pathEl.classList?.add('edgePath');
          pathEl.setAttribute('marker-end', markerUrl);
          if (viaX === undefined) {
            const reach = curveReach(from.y, to.y);
            pathEl.setAttribute('d', `M ${from.x} ${from.y} C ${from.x} ${from.y + reach}, ${to.x} ${to.y - reach}, ${to.x} ${to.y}`);
          } else {
            const middleY = (from.y + to.y) * 0.5;
            const upperReach = curveReach(from.y, middleY);
            const lowerReach = curveReach(middleY, to.y);
            pathEl.setAttribute('d', `M ${from.x} ${from.y} C ${from.x} ${from.y + upperReach}, ${viaX} ${middleY - upperReach}, ${viaX} ${middleY} C ${viaX} ${middleY + lowerReach}, ${to.x} ${to.y - lowerReach}, ${to.x} ${to.y}`);
            const empty = svgElement('text'); empty.classList?.add('flow-empty-branch');
            empty.textContent = '∅'; empty.setAttribute('x', String(viaX + 8));
            empty.setAttribute('y', String(middleY));
            nodeLayer.append(empty);
          }
          edgeLayer.append(pathEl);
        }
        const anchors = new Map();
        const junctions = scene.junctions;
        for (let i = 0; i < junctions.length; i++) {
          const point = junctions[i];
          const circle = svgElement('circle'); circle.classList?.add('junction');
          if (point.kind === 'fork') circle.classList?.add('fork');
          else if (point.kind === 'merge') circle.classList?.add('merge');
          circle.dataset.flowJunction = point.kind;
          circle.setAttribute('cx', String(point.x)); circle.setAttribute('cy', String(point.y)); circle.setAttribute('r', '2.5');
          anchors.set(pointKeyXY(point.x, point.y), circle);
          anchors.set(pointKeyXY(point.x, point.y - 5), circle);
          anchors.set(pointKeyXY(point.x, point.y + 5), circle);
          nodeLayer.append(circle);
        }
        const nearbyAnchorsByEndpoint = new Map();
        const addNearbyAnchor = (x, y, anchor) => {
          const key = pointKeyXY(x, y);
          const nearby = nearbyAnchorsByEndpoint.get(key);
          if (nearby) { if (nearby.indexOf(anchor) < 0) nearby.push(anchor); }
          else nearbyAnchorsByEndpoint.set(key, [anchor]);
        };
        for (let i = 0; i < edges.length; i++) {
          const edge = edges[i];
          const fromAnchor = anchors.get(pointKeyXY(edge.from.x, edge.from.y));
          const toAnchor = anchors.get(pointKeyXY(edge.to.x, edge.to.y));
          if (toAnchor) addNearbyAnchor(edge.from.x, edge.from.y, toAnchor);
          if (fromAnchor) addNearbyAnchor(edge.to.x, edge.to.y, fromAnchor);
        }
        const nodes = scene.nodes;
        for (let i = 0; i < nodes.length; i++) {
          const point = nodes[i];
          const rec = point.record;
          const group = svgElement('g'); group.classList?.add('pt-flow-node', 'node', 'graph-text-node');
          group.dataset.flowPath = rec.path; group.dataset.nodePath = rec.path; group.dataset.flowType = rec.type; group.dataset.flowLanguage = language;
          pathNodeIndex.set(`${language}:${rec.path}`, group);
          group.dataset.flowRaw = rec.raw; group.setAttribute('role', 'treeitem');
          if (rec.type === 'token') {
            group.dataset.flowToken = rec.node.value;
            group.style?.setProperty('--pt-flow-token-color', tokenColor(rec.node.value).css);
          }
          const tmplToken = rec.templateToken;
          if (tmplToken) {
            const tmplNum = String((rec.templateIndex ?? 0) + 1);
            const tmplColor = rec.templateColor || templateColor(rec.templateIndex);
            group.dataset.flowTemplate = tmplToken;
            group.dataset.flowTemplateNumber = tmplNum;
            group.dataset.flowTemplateColor = tmplColor;
            group.style?.setProperty('--pt-flow-template-color', tmplColor);
          }
          const leftX = point.x - point.width * 0.5;
          const topY = point.y - point.height * 0.5;
          const rect = svgElement('rect');
          rect.setAttribute('x', String(leftX)); rect.setAttribute('y', String(topY));
          rect.setAttribute('width', String(point.width)); rect.setAttribute('height', String(point.height));
          rect.setAttribute('rx', '7');
          group.append(rect);
          const topAnchors = nearbyAnchorsByEndpoint.get(pointKeyXY(point.x, topY));
          const botAnchors = nearbyAnchorsByEndpoint.get(pointKeyXY(point.x, topY + point.height));
          let nearbyAnchors = null;
          if (topAnchors && botAnchors) {
            nearbyAnchors = topAnchors.slice();
            for (let a = 0; a < botAnchors.length; a++) {
              if (nearbyAnchors.indexOf(botAnchors[a]) < 0) nearbyAnchors.push(botAnchors[a]);
            }
          } else nearbyAnchors = topAnchors || botAnchors || null;
          const owners = rec.templateOwners;
          let childOwner = null;
          if (owners && owners.length) {
            if (owners.length === 1) {
              const o = owners[0];
              if (o?.token && (o.row || o.token !== tmplToken)) childOwner = o;
            } else {
              const seenOwners = new Set();
              for (let j = 0; j < owners.length; j++) {
                const o = owners[j];
                if (!o?.token || (!o.row && o.token === tmplToken)) continue;
                const id = o.row || o.token;
                if (seenOwners.has(id)) continue;
                seenOwners.add(id);
                childOwner = o;
              }
            }
          }
          if (childOwner) {
            group.dataset.flowChildTemplate = childOwner.token;
            const childColor = childColors.get(tmplToken).get(childOwner.row || childOwner.token);
            group.dataset.flowChildColor = childColor;
            group.style?.setProperty('--pt-flow-child-color', childColor);
          }
          if (tmplToken) {
            group.setAttribute('aria-label', `模板 ${group.dataset.flowTemplateNumber}：${tmplToken}${childOwner ? ` / 子模板：${childOwner.token}` : ''}`);
            const badge = svgElement('text'); badge.classList?.add('flow-slot-number');
            badge.textContent = group.dataset.flowTemplateNumber;
            badge.setAttribute('x', String(leftX + 5));
            badge.setAttribute('y', String(topY + 11));
            group.append(badge);
          }
          const text = svgElement('text'); text.classList?.add('nodeLabel'); text.setAttribute('x', String(point.x));
          text.setAttribute('y', String(point.y - ((point.lines.length - 1) * LINE_HEIGHT * 0.5))); text.setAttribute('text-anchor', 'middle');
          const lines = point.lines;
          const strX = String(point.x);
          const strLH = String(LINE_HEIGHT);
          for (let l = 0; l < lines.length; l++) {
            const span = svgElement('tspan'); span.setAttribute('x', strX); span.setAttribute('dy', l ? strLH : '0'); span.textContent = lines[l]; text.append(span);
          }
          group.append(text);
          const hintLabel = tmplToken ? `${childOwner ? '母模板：' : ''}${tmplToken}${childOwner ? `\n子模板：${childOwner.token}` : ''}` : '';
          group.addEventListener('click', (event) => {
            if (consumePanSuppressedClick(group)) return;
            event.stopPropagation();
            if (hintLabel) showTemplateHint(hintLabel, group.dataset.flowTemplateColor, event, group);
          });
          if (hintLabel) {
            group.addEventListener('pointerenter', (event) => {
              if (nearbyAnchors) for (let a = 0; a < nearbyAnchors.length; a++) nearbyAnchors[a].classList.add('is-emphasized');
              scheduleTemplateHint(hintLabel, group.dataset.flowTemplateColor, event, group);
            });
            group.addEventListener('pointermove', (event) => {
              if (hoveredTemplateNode !== group) return;
              if (activeTemplateHint) positionTemplateHint(activeTemplateHint, event, group);
            });
            group.addEventListener('pointerleave', () => {
              if (nearbyAnchors) for (let a = 0; a < nearbyAnchors.length; a++) nearbyAnchors[a].classList.remove('is-emphasized');
              if (hoveredTemplateNode !== group) return;
              cancelTemplateHover();
              removeTemplateHint();
            });
          } else if (nearbyAnchors) {
            group.addEventListener('pointerenter', () => { for (let a = 0; a < nearbyAnchors.length; a++) nearbyAnchors[a].classList.add('is-emphasized'); });
            group.addEventListener('pointerleave', () => { for (let a = 0; a < nearbyAnchors.length; a++) nearbyAnchors[a].classList.remove('is-emphasized'); });
          }
          nodeLayer.append(group);
        }
      }
      root.append(svg);
      activeSvg = svg;
      return svg;
    }

    function renderLayoutKey(opts, mode, theme) {
      const l = flowLayoutSettings(opts);
      const vw = Number(container.clientWidth) || Number(activeRoot?.clientWidth) || 0;
      const lanes = mode === 'bilingual' && vw > 0 && vw < 760 ? 'stacked' : 'side-by-side';
      return `${mode}|${theme}|${lanes}|${flowFontSize(opts)}|${l.nodeMaxWidth}|${l.branchLeafMaxWidth}|${l.branchHorizontalGap}|${l.branchVerticalGap}|${opts.externalVerticalScroll === true}`;
    }

    function render(nextOptions = {}) {
      if (destroyed) return controller;
      if (nextOptions.autoFollowCurrent !== undefined) {
        autoFollowCurrent = nextOptions.autoFollowCurrent !== false;
      }
      // Same-sentence O(1) fast path: when switching rows inside the same
      // root sentence (matching sentence + version, no overlay/reset/layout
      // change), preserve the existing SVG and update classes/preferences only.
      const mergedOptions = { ...currentOptions, ...nextOptions };
      const nextSentence = nextOptions.sentence;
      const nextVersion = nextOptions.version ?? nextSentence?.version;
      const nextMode = normalizeLanguageMode(mergedOptions.mode);
      const nextTheme = mergedOptions.theme || initialOptions.theme || 'light';
      const nextKey = renderLayoutKey(mergedOptions, nextMode, nextTheme);
      const validControlsHost = value => value && typeof value.replaceChildren === 'function';
      const standaloneControlsHost = validControlsHost(mergedOptions.controlsHost) ? mergedOptions.controlsHost : null;
      const languageControlsHost = validControlsHost(mergedOptions.languageControlsHost)
        ? mergedOptions.languageControlsHost : (standaloneControlsHost || activeOverlay);
      const navigationControlsHost = validControlsHost(mergedOptions.navigationControlsHost)
        ? mergedOptions.navigationControlsHost : (standaloneControlsHost || activeOverlay);
      if (activeSvg && activeGraph && activeRoot && mergedOptions.resetView !== true
        && !currentRowOverlay(nextOptions)
        && nextSentence != null && nextVersion != null
        && nextSentence === lastRenderedSentence && nextVersion === lastRenderedVersion
        && nextKey === lastRenderedKey
        && languageControlsHost === activeLanguageControlsHost
        && navigationControlsHost === activeNavigationControlsHost
        && mergedOptions.externalScrollElement === currentOptions.externalScrollElement) {
        currentOptions = mergedOptions;
        updatePreferences(nextOptions);
        const requested = nextOptions.activePaths || nextOptions.highlightPaths;
        if ((Array.isArray(requested) && requested.length) || (requested && !Array.isArray(requested))) {
          applyHighlights(requested, { focus: mergedOptions.focusActive === true });
        }
        return controller;
      }

      cancelCamera();
      cancelTemplateHover();
      if (activeRoot) rememberViewState(activeRoot);
      panCleanup();
      currentOptions = mergedOptions;
      pathNodeIndex = new Map();
      currentEntryNodes.clear();
      currentEntryRootNodes.clear();
      activeSvg = null;
      if (currentOptions.resetView === true) {
        viewInitialized = false;
        userMoved = false;
        currentOptions.resetView = false;
      }
      model = buildModel(currentOptions);
      lastRenderedSentence = currentOptions.sentence ?? null;
      lastRenderedVersion = (currentOptions.version ?? currentOptions.sentence?.version) ?? null;
      lastRenderedKey = renderLayoutKey(currentOptions, model.mode, currentOptions.theme || initialOptions.theme || 'light');
      const nextSceneIdentity = modelSceneIdentity(model, currentOptions);
      // Sentence transitions and translation refreshes retain the same view.
      // Only first paint or explicit reset may initialize the camera.
      const shouldInitializeView = !viewInitialized;
      sceneIdentity = nextSceneIdentity;
      const root = documentLike.createElement('div');
      root.className = 'pt-flow-graph';
      root.setAttribute('role', 'tree');
      root.dataset.mode = model.mode;
      root.dataset.theme = currentOptions.theme || initialOptions.theme || 'light';
      root.style?.setProperty?.('--pt-flow-font',`${flowFontSize(currentOptions)}px`);
      if (Number.isFinite(currentOptions.motionDuration)) root.style?.setProperty?.('--pt-motion-fast',`${currentOptions.motionDuration}ms`);
      root.style?.setProperty?.('--pt-current-weight',currentOptions.highlightBold === false ? '400' : '700');
      const strength = Math.max(0,Math.min(100,currentOptions.highlightStrength ?? 58));
      root.style?.setProperty?.('--pt-current-strength',`${strength}%`);
      if (strength === 0) root.style?.setProperty?.('--pt-current-glow','none');
      if (currentOptions.externalVerticalScroll === true) root.dataset.externalVerticalScroll = 'true';
      root.style.cursor = 'grab';
      const viewport = documentLike.createElement('div');
      viewport.className = 'pt-flow-viewport';
      viewport.style.cursor = 'grab';
      const overlay = documentLike.createElement('div');
      overlay.className = 'pt-flow-overlay';
      activeOverlay = overlay;
      const layoutOptions = flowLayoutSettings(currentOptions);
      root.style?.setProperty?.('--pt-flow-node-max-width', `${layoutOptions.nodeMaxWidth}px`);
      root.style?.setProperty?.('--pt-flow-leaf-max-width', `${layoutOptions.branchLeafMaxWidth}px`);
      root.style?.setProperty?.('--pt-flow-branch-horizontal-gap', `${layoutOptions.branchHorizontalGap}px`);
      root.style?.setProperty?.('--pt-flow-branch-vertical-gap', `${layoutOptions.branchVerticalGap}px`);
      const externalScrollElement = currentOptions.externalScrollElement;
      const pan = { pointerId: null, startX: 0, startY: 0, scrollLeft: 0, scrollTop: 0, externalScrollTop: 0, sceneOffsetY: 0, dragging: false, target: null };
      let pendingPan = null;
      const paintPan = () => {
        if (!pendingPan) return;
        const { dx, dy } = pendingPan;
        pendingPan = null;
        viewport.scrollLeft = pan.scrollLeft - dx;
        if (currentOptions.externalVerticalScroll === true) {
          verticalSceneOffset = pan.sceneOffsetY + dy / pan.scale;
          if (pan.svg) pan.svg.style.transform = `translateY(${verticalSceneOffset * pan.scale}px)`;
          pan.sceneHeight = Math.max(0, pan.baseSceneHeight + verticalSceneOffset * pan.scale);
          root.style?.setProperty?.('--pt-flow-scene-height', `${pan.sceneHeight}px`);
        } else viewport.scrollTop = pan.scrollTop - dy;
        rememberViewState(viewport);
      };
      let spacePressed = false;
      const onKeyDown = event => {
        if ((event.code === 'Space' || event.key === ' ') && !event.target?.closest?.('input,textarea,select,[contenteditable="true"]')) {
          spacePressed = true;
          if (event.target === viewport || event.target?.closest?.('.pt-flow-graph')) event.preventDefault?.();
        }
      };
      const onKeyUp = event => { if (event.code === 'Space' || event.key === ' ') spacePressed = false; };
      const onPointerDown = (event) => {
        if (event.button !== undefined && event.button !== 0 && event.button !== 1) return;
        if (event.target?.closest?.('.pt-flow-controls,.pt-flow-recenter,.pt-flow-zoom')) return;
        cancelCamera();
        pendingPan = null;
        event.preventDefault?.();
        documentLike.getSelection?.()?.removeAllRanges?.();
        cancelTemplateHover();
        removeTemplateHint();
        pan.pointerId = event.pointerId ?? 1;
        pan.startX = Number(event.clientX) || 0;
        pan.startY = Number(event.clientY) || 0;
        pan.scrollLeft = Number(viewport.scrollLeft) || 0;
        pan.scrollTop = Number(viewport.scrollTop) || 0;
        pan.externalScrollTop = Number(externalScrollElement?.scrollTop) || 0;
        pan.sceneOffsetY = verticalSceneOffset || 0;
        pan.svg = activeSvg || viewport.querySelector?.('.flow-graph-svg');
        pan.scale = Number(viewport.dataset.flowScale) || currentZoom / 100;
        pan.baseSceneHeight = Number(pan.svg?.dataset.flowSceneHeight || 0) * pan.scale;
        pan.dragging = false;
        pan.target = closestFlowNode(event.target);
        viewport.setPointerCapture?.(pan.pointerId);
      };
      const onPointerMove = (event) => {
        if (pan.pointerId === null || (event.pointerId !== undefined && event.pointerId !== pan.pointerId)) return;
        const dx = (Number(event.clientX) || 0) - pan.startX;
        const dy = (Number(event.clientY) || 0) - pan.startY;
        if (!pan.dragging && Math.hypot(dx, dy) < 4) return;
        pan.dragging = true;
        viewInitialized = true;
        userMoved = true;
        viewport.style.cursor = 'grabbing';
        root.classList.add('is-panning');
        pendingPan = { dx, dy };
        queueCameraPaint(paintPan);
        event.preventDefault?.();
      };
      const onScroll = () => {
        const left = Number(viewport.scrollLeft);
        const top = Number(viewport.scrollTop);
        if (cameraAnimation !== null) {
          const leftUser = Number.isFinite(left) && (expectedScrollLeft === null || Math.abs(left - expectedScrollLeft) > 2);
          const topUser = currentOptions.externalVerticalScroll !== true
            && Number.isFinite(top) && (expectedScrollTop === null || Math.abs(top - expectedScrollTop) > 2);
          if (leftUser || topUser) {
            cancelCamera();
            viewInitialized = true;
            userMoved = true;
            rememberViewState(viewport);
          }
          return;
        }
        if ((Number.isFinite(left) && left !== storedScrollLeft)
          || (currentOptions.externalVerticalScroll !== true && Number.isFinite(top) && top !== storedScrollTop)) {
          viewInitialized = true;
          userMoved = true;
        }
        rememberViewState(viewport);
      };
      const onExternalScroll = () => {
        const top = Number(externalScrollElement?.scrollTop);
        if (cameraAnimation !== null) {
          if (Number.isFinite(top) && (expectedExternalScrollTop === null || Math.abs(top - expectedExternalScrollTop) > 2)) {
            cancelCamera();
            viewInitialized = true;
            userMoved = true;
            rememberViewState(viewport);
          }
          return;
        }
        if (Number.isFinite(top) && top !== storedExternalScrollTop) {
          viewInitialized = true;
          userMoved = true;
        }
        rememberViewState(viewport);
      };
      const onUserInterrupt = () => {
        if (cameraAnimation !== null) {
          cancelCamera();
          viewInitialized = true;
          userMoved = true;
        }
      };
      const cleanupExternalScroll = () => {
        externalScrollElement?.removeEventListener?.('scroll', onExternalScroll);
        externalScrollElement?.removeEventListener?.('wheel', onUserInterrupt);
        externalScrollElement?.removeEventListener?.('touchstart', onUserInterrupt);
        if (externalScrollCleanupByContainer.get(container) === cleanupExternalScroll) {
          externalScrollCleanupByContainer.delete(container);
        }
      };
      const publishPanHeight = () => {
        const anchor = captureCameraAnchor();
        if (currentOptions.externalVerticalScroll === true && Number.isFinite(pan.sceneHeight)) currentOptions.onSceneHeight?.(pan.sceneHeight);
        if (anchor && currentOptions.externalVerticalScroll === true) applyZoom(currentZoom, viewport, false, true, false, { anchor, continuous: true });
        rememberViewState(viewport);
      };
      const finishPan = (event) => {
        if (pan.pointerId === null || (event?.pointerId !== undefined && event.pointerId !== pan.pointerId)) return;
        if (pan.dragging && Number.isFinite(event?.clientX) && Number.isFinite(event?.clientY)) onPointerMove(event);
        flushCameraPaint();
        const wasDragging = pan.dragging;
        if (wasDragging && pan.target) panSuppressedTarget = pan.target;
        const releasedPointerId = pan.pointerId;
        pan.pointerId = null;
        pan.dragging = false;
        pan.target = null;
        if (event?.type !== 'lostpointercapture') viewport.releasePointerCapture?.(releasedPointerId);
        viewport.style.cursor = 'grab';
        root.classList.remove('is-panning');
        if (wasDragging) publishPanHeight();
      };
      const onWheel = event => {
        const priorTarget = cameraAnimation?.zoomTarget;
        cancelCamera();
        if (!event.altKey || event.ctrlKey || event.metaKey) return;
        event.preventDefault?.();
        const unit = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? (viewport.clientHeight || 200) : 1;
        const delta = Math.max(-120, Math.min(120, Number(event.deltaY || 0) * unit));
        const baseZoom = priorTarget ?? currentZoom;
        const nextZoom = baseZoom * Math.exp(-delta * .0015 * (currentOptions.wheelZoomSensitivity || 100) / 100);
        changeZoom(nextZoom, {
          point: { x: Number(event.clientX), y: Number(event.clientY) },
          animate: !reducedCameraMotion() && typeof viewportHost.requestAnimationFrame === 'function',
          duration: 110,
        });
      };
      viewport.addEventListener('pointerdown', onPointerDown);
      const preventNativeDrag = event => event.preventDefault?.();
      viewport.addEventListener('dragstart', preventNativeDrag);
      viewport.addEventListener('pointermove', onPointerMove);
      viewport.addEventListener('pointerup', finishPan);
      viewport.addEventListener('pointercancel', finishPan);
      viewport.addEventListener('lostpointercapture', finishPan);
      viewport.addEventListener('touchstart', onUserInterrupt, { passive: true });
      const pointerupTarget = documentLike.defaultView || documentLike;
      pointerupTarget?.addEventListener?.('pointerup', finishPan);
      pointerupTarget?.addEventListener?.('keydown', onKeyDown);
      pointerupTarget?.addEventListener?.('keyup', onKeyUp);
      viewport.addEventListener('scroll', onScroll);
      viewport.addEventListener('wheel', onWheel, { passive: false });
      externalScrollElement?.addEventListener?.('scroll', onExternalScroll);
      externalScrollElement?.addEventListener?.('wheel', onUserInterrupt, { passive: true });
      externalScrollElement?.addEventListener?.('touchstart', onUserInterrupt, { passive: true });
      if (externalScrollElement) externalScrollCleanupByContainer.set(container, cleanupExternalScroll);
      panCleanup = () => {
        root.classList.remove('is-panning');
        cancelCamera();
        pendingPan = null;
        viewport.removeEventListener?.('pointerdown', onPointerDown);
        viewport.removeEventListener?.('dragstart', preventNativeDrag);
        viewport.removeEventListener?.('pointermove', onPointerMove);
        viewport.removeEventListener?.('pointerup', finishPan);
        viewport.removeEventListener?.('pointercancel', finishPan);
        viewport.removeEventListener?.('lostpointercapture', finishPan);
        viewport.removeEventListener?.('touchstart', onUserInterrupt);
        pointerupTarget?.removeEventListener?.('pointerup', finishPan);
        pointerupTarget?.removeEventListener?.('keydown', onKeyDown);
        pointerupTarget?.removeEventListener?.('keyup', onKeyUp);
        viewport.removeEventListener?.('scroll', onScroll);
        viewport.removeEventListener?.('wheel', onWheel);
        cleanupExternalScroll();
        pan.pointerId = null;
      };
      const resolvedLanguageHost = validControlsHost(currentOptions.languageControlsHost)
        ? currentOptions.languageControlsHost : (standaloneControlsHost || overlay);
      const resolvedNavigationHost = validControlsHost(currentOptions.navigationControlsHost)
        ? currentOptions.navigationControlsHost : (standaloneControlsHost || overlay);
      const removeOwnedControls = (hostElement, controls) => {
        controls.forEach(control => removeOwnedNode(hostElement, control));
      };
      removeOwnedControls(activeLanguageControlsHost, activeLanguageControls);
      removeOwnedControls(activeNavigationControlsHost, activeNavigationControls);
      activeLanguageControlsHost = resolvedLanguageHost;
      activeNavigationControlsHost = resolvedNavigationHost;
      const nextLanguageControls = makeControls();
      const nextNavigationControls = makeZoomControls(viewport);
      nextLanguageControls.classList.toggle('is-docked', resolvedLanguageHost !== overlay);
      nextNavigationControls.classList.toggle('is-docked', resolvedNavigationHost !== overlay);
      if (resolvedLanguageHost === resolvedNavigationHost) {
        resolvedLanguageHost.replaceChildren(nextLanguageControls, nextNavigationControls);
      }
      else {
        resolvedLanguageHost.replaceChildren(nextLanguageControls);
        resolvedNavigationHost.replaceChildren(nextNavigationControls);
      }
      activeLanguageControls = [nextLanguageControls];
      activeNavigationControls = [nextNavigationControls];
      const languages = model.mode === 'bilingual'
        ? ['english', 'chinese']
        : [model.mode];
      const languageFlows = languages.map(language => ({ language, flow: model.flows?.[language] })).filter(item => item.flow);
      if (!languageFlows.some(item => item.flow.nodes?.some(node => node.type === 'text' || node.type === 'token'))) {
        const empty = documentLike.createElement('span');
        empty.className = 'pt-flow-empty';
        empty.textContent = '等待句子数据';
        viewport.append(empty);
      } else {
        renderSvgScene(viewport, languageFlows);
      }
      root.append(viewport, overlay);
      container.replaceChildren(root);
      activeGraph = root;
      activeRoot = viewport;
      viewport.scrollLeft = storedScrollLeft;
      viewport.scrollTop = currentOptions.externalVerticalScroll === true ? 0 : storedScrollTop;
      if (externalScrollElement && Number.isFinite(storedExternalScrollTop)) externalScrollElement.scrollTop = storedExternalScrollTop;
      applyZoom(currentZoom, viewport, false, true, false, { continuous: true });
      if (shouldInitializeView && activeSvg) {
        fitToViewport({ onlyIfUnmoved: false, userInitiated: false });
        centerLanguage(lastLanguage, false);
      } else {
        rememberViewState(viewport);
      }
      const requested = currentOptions.activePaths || currentOptions.highlightPaths || selectedPaths;
      if ((Array.isArray(requested) && requested.length) || (requested && !Array.isArray(requested))) {
        applyHighlights(requested, { focus: currentOptions.focusActive === true });
      }
      if (currentEntryPaths.length) applyCurrentEntry(currentEntryPaths);
      return controller;
    }

    function highlight(paths, options = {}) {
      applyHighlights(paths, { focus: options.focus === true });
      return paths;
    }

    function highlightCurrent(paths) {
      applyCurrentEntry(paths);
      return paths;
    }

    function clear() {
      selectedPath = null;
      selectedPaths = [];
      container.querySelectorAll('.pt-flow-node.is-selected').forEach((node) => node.classList.remove('is-selected'));
      container.querySelector('.pt-flow-graph')?.classList.remove('is-current-template');
      container.querySelectorAll('.flow-language-tree').forEach((node) => node.classList.remove('is-current-template'));
    }

    function clearCurrentEntry() {
      currentEntryPaths = [];
      currentEntryNodes.forEach(node => node.classList.remove('is-current-entry'));
      currentEntryRootNodes.forEach(node => node.classList.remove('is-current-entry-root'));
      currentEntryNodes.clear();
      currentEntryRootNodes.clear();
    }

    function destroy() {
      cancelCamera();
      documentLike.removeEventListener?.('visibilitychange', onCameraVisibility);
      zoomControlsCleanup();
      destroyed = true;
      resizeObserver?.disconnect?.();
      resizeObserver = null;
      cancelTemplateHover();
      if (activeRoot) rememberViewState(activeRoot);
      panCleanup();
      panCleanup = () => {};
      removeTemplateHint();
      activeRoot = null;
      activeSvg = null;
      activeOverlay = null;
      lastRenderedSentence = null;
      lastRenderedVersion = null;
      lastRenderedKey = null;
      activeLanguageControls.forEach(control => removeOwnedNode(activeLanguageControlsHost, control));
      activeNavigationControls.forEach(control => removeOwnedNode(activeNavigationControlsHost, control));
      activeLanguageControlsHost = null;
      activeNavigationControlsHost = null;
      activeLanguageControls = [];
      activeNavigationControls = [];
      activeZoomSlider = null;
      activeZoomOutput = null;
      removeOwnedNode(container, activeGraph);
      activeGraph = null;
    }

   const controller = {
    render, highlight, highlightCurrent, select: highlight, clearSelection: clear,
    clearCurrentEntry, clear, destroy, setMode,
    setZoom(value, options = {}) { return changeZoom(value, options); },
    cancelCamera,
    get cameraAnimating() { return cameraAnimation !== null; },
    get autoFollowCurrent() { return autoFollowCurrent; },
    setAutoFollow,
    updatePreferences,
    followCurrent,
    centerOn,
    fit(options) { return fitToViewport(options || {}); },
    fitToViewport(options) { return fitToViewport(options || {}); },
    getState, setState, resetView,
    center(language) { return centerLanguage(language, true); },
    recenter(language) { return centerLanguage(language, true); },
    get zoom() { return currentZoom; }, get mode() { return model?.mode; },
    get targetLanguage() { return lastLanguage; }, get model() { return model; },
   };
    controller.serializeSelection = () => serializeSelection(model?.selection || {});
    controller.selectedText = () => model ? resolveSelection(model.english, model.selection) : '';
   const rendered = render(initialOptions);
   const ResizeObserverCtor = viewportHost.ResizeObserver || documentLike.defaultView?.ResizeObserver;
   if (typeof ResizeObserverCtor === 'function') {
     resizeObserver = new ResizeObserverCtor((entries) => {
       if (destroyed || !activeRoot) return;
       const entryWidth = Number(entries?.[0]?.contentRect?.width);
       const width = Number(activeRoot.clientWidth) || (Number.isFinite(entryWidth) ? entryWidth : 0);
       if (!(width > 0) || width === lastMeasuredWidth) return;
       const svg = activeSvg || activeRoot.querySelector?.('.flow-graph-svg');
       const lanes = width < 760 ? 'stacked' : 'side-by-side';
       if (model?.mode === 'bilingual' && svg?.dataset.flowLanes !== lanes) render({});
       // A real user pan/zoom/scroll owns the viewport.  Record the width so
       // the same resize notification cannot refit repeatedly, but leave all
       // view coordinates untouched.
       if (userMoved || currentOptions.autoFitOnResize === false) { lastMeasuredWidth = width; rememberViewState(activeRoot); return; }
       fitToViewport({ onlyIfUnmoved: true });
     });
     resizeObserver.observe(container);
   }
   return rendered;
  }

  const api = {
    parse,
    serialize,
    collectLeaves,
    templateCompleteText,
    buildModel,
    render: createGraph,
    buildFlowModel,
    tokenHue,
    tokenColor,
    templateColor,
    snapZoom,
    zoomScrollPosition,
    flowLayoutSettings,
    flowSceneGeometryValid,
    createSelectionState,
    selectOption,
    resolveSelection,
    serializeSelection,
    deserializeSelection,
  };
  if (typeof module === 'object' && module.exports) module.exports = api;
  const namespace = host.SorceryParaTranz || (host.SorceryParaTranz = {});
  namespace.flow = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

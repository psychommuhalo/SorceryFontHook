// sorcery-paratranz-review:module=15-core
(function installCore(root) {
  'use strict';

  const text = value => String(value ?? '');
  const field = (row, names) => {
    for (const name of names) if (row?.[name] != null && row[name] !== '') return row[name];
    return '';
  };
  const SHARD_RE = /^(.+)\.__ptpart-(\d+)-of-(\d+)\.json$/i;
  const physicalRoute = value => text(value).trim().replace(/\\/g, '/');
  function normalizeRoute(value) {
    const route = physicalRoute(value);
    const part = route.match(SHARD_RE);
    return part ? `${part[1]}.json` : route;
  }
  const routeKey = value => normalizeRoute(text(value).replace(/[?#].*$/, '')).toLowerCase();

  function compositeKey(...parts) {
    return parts.map(part => text(part).replace(/[\u0000\u0001]/g, value => '\u0001' + value)).join('\u0000');
  }

  function rowIdentity(row) {
    const position = field(row, ['rowIndex', '__rowIndex', 'row_index', 'occurrence', 'occurrenceIndex',
      'occurrence_index', 'rootRowIndex', 'root_row_index', 'index']);
    const file = row?.file;
    const path = physicalRoute(field(row, ['physicalRoute', 'physical_route', '__file', 'relative_path',
      'relativePath', 'path']) || (typeof file === 'object'
      ? field(file, ['relative_path', 'relativePath', 'path', 'filename', 'name']) : file)
      || text(row?.provenance).replace(/#\d+$/, ''));
    const physical = path || text(field(row, ['fileId', 'file_id', '__fileId']) || file?.id);
    const logical = field(row, ['logicalRoute', 'logical_route', 'logicalFile', 'logical_file', 'sourceRoute', 'source_route']);
    return {
      key: text(field(row, ['key', 'stringKey', 'string_key', 'relativeKey', 'sentenceKey', 'rootKey'])).trim(),
      id: text(field(row, ['id', 'stringId', 'string_id', 'rowId', 'csv_id'])).trim(),
      index: position !== '' && Number.isFinite(Number(position)) ? Number(position) : null,
      physical,
      route: normalizeRoute(logical || path),
      original: text(field(row, ['original', 'source', 'english', 'sourceText'])),
    };
  }

  function sourcePointer(row) {
    return text(field(row, ['sourcePointer', 'source_pointer', 'pointer'])
      || field(row?.__ptContext, ['sourcePointer', 'source_pointer'])
      || text(row?.context).match(/(?:^|\n)\s*Source pointer\s*[:：]\s*([^\n]*)/i)?.[1]).trim();
  }

  function rowIdentityKey(row, mode) {
    const { key, id, index, physical, route, original } = rowIdentity(row);
    if (mode === 'draft') return compositeKey(route, index, key, /^\d+$/.test(id) ? id : '', normalizedSource(original));
    if (mode === 'writeback') {
      const pointer = sourcePointer(row);
      return physical || key || id || index !== null || pointer
        ? compositeKey(physical, key, index, pointer, index === null && !pointer ? id : '') : '';
    }
    if (key) {
      const routeIdentity = routeKey(route);
      if (id) return compositeKey('key', routeIdentity, key, 'id', id);
      if (index !== null) return compositeKey('key', routeIdentity, key, 'row', physical.toLowerCase(), index);
      return compositeKey('key', routeIdentity, key, 'source', normalizedSource(original));
    }
    if (id) return compositeKey('id', id);
    return index === null ? row : compositeKey('row', physical.toLowerCase(), index);
  }

  const normalizedSource = value => value.replace(/\r\n?/g, '\n').trim();

  function sameLogicalFile(left, right) {
    if (left === right) return true;
    if (!left || !right) return false;
    const aRoute = left.logicalRoute || rowIdentity(left).route;
    const bRoute = right.logicalRoute || rowIdentity(right).route;
    if (aRoute && bRoute) return aRoute === bRoute || routeKey(aRoute) === routeKey(bRoute);
    const aId = left.__fileId ?? left.fileId ?? left.file_id ?? left.file?.id;
    const bId = right.__fileId ?? right.fileId ?? right.file_id ?? right.file?.id;
    return aId == null || bId == null || String(aId) === String(bId);
  }

  function sameRow(left, right, options = {}) {
    return compareRows(left, right, options, false);
  }

  function sameWritebackRow(left, right) {
    return compareRows(left, right, { writeback: true }, true);
  }

  function compareRows(left, right, options, exactWriteback) {
    if (!left || !right) return false;
    if (left === right) return true;
    if (exactWriteback && !sameLogicalFile(left, right)) return false;
    const a = rowIdentity(left);
    const b = rowIdentity(right);
    if (a.route && b.route && routeKey(a.route) !== routeKey(b.route)) return false;
    if (a.key !== b.key || (a.index !== null && b.index !== null && a.index !== b.index)) return false;
    const differentShard = a.physical && b.physical && a.physical.toLowerCase() !== b.physical.toLowerCase();
    const sameId = a.id && a.id === b.id;
    if (exactWriteback && differentShard && !sameId) return false;
    if (options.writeback || options.owner) {
      const leftPointer = sourcePointer(left);
      const rightPointer = sourcePointer(right);
      if ((leftPointer && rightPointer && leftPointer !== rightPointer)
        || (a.original && b.original && normalizedSource(a.original) !== normalizedSource(b.original))) return false;
      if (options.writeback) {
        if (a.id || b.id) return Boolean(a.id && a.id === b.id
          && (a.index !== null || b.index !== null || leftPointer === rightPointer));
        if (a.index !== null || b.index !== null) return a.index === b.index;
        return Boolean(leftPointer && leftPointer === rightPointer);
      }
      if (differentShard && !sameId && !(leftPointer && leftPointer === rightPointer)) return false;
      if (!Array.isArray(options.universe) && a.original && b.original && !a.id && !b.id
          && !leftPointer && !rightPointer) return false;
    }
    if (options.requireSource && (!a.key || !a.original || normalizedSource(a.original) !== normalizedSource(b.original))) return false;
    if (!a.key) return a.id || b.id ? Boolean(a.id && a.id === b.id) : a.index !== null && a.index === b.index;
    if (a.original && b.original && a.original !== b.original && options.exactSource?.(left, right)) return false;
    const universe = options.universe;
    if (Array.isArray(universe)) {
      const count = options.count || ((row, identity) => universe.filter(candidate => {
        const other = rowIdentity(candidate);
        return other.key === identity.key && (!identity.route || !other.route || routeKey(identity.route) === routeKey(other.route));
      }).length);
      if (count(left, a) > 1 || count(right, b) > 1) {
        if (options.owner && (sourcePointer(left) || sourcePointer(right)))
          return Boolean(sourcePointer(left) && sourcePointer(left) === sourcePointer(right));
        if (a.id || b.id) return Boolean(a.id && a.id === b.id);
        return !options.owner && a.index !== null && a.index === b.index;
      }
      return true;
    }
    if (a.id && b.id) return a.id === b.id;
    return options.requireSource || Boolean(a.id || b.id || a.index !== null || b.index !== null
      || normalizedSource(a.original) === normalizedSource(b.original));
  }

  const entities = { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'", nbsp: '\u00a0' };
  function decodeHtmlEntities(value) {
    return text(value).replace(/&(?:amp|lt|gt|quot|apos|nbsp|#x[0-9a-f]+|#[0-9]+);/gi, match => {
      const name = match.slice(1, -1).toLowerCase();
      if (name[0] !== '#') return entities[name];
      const code = name[1] === 'x' ? parseInt(name.slice(2), 16) : parseInt(name.slice(1), 10);
      return code >= 0 && code <= 0x10ffff ? String.fromCodePoint(code) : match;
    });
  }

  function matchingBrace(source, start = 0) {
    if (source[start] !== '{') return -1;
    let depth = 0;
    for (let index = start; index < source.length; index++) {
      if (source[index] === '{') depth++;
      else if (source[index] === '}' && --depth === 0) return index;
    }
    return -1;
  }

  function braceGroups(value) {
    const source = text(value);
    const groups = [];
    const openings = [];
    const errors = [];
    let start = -1;
    for (let index = 0; index < source.length; index += 1) {
      if (source[index] === '{') {
        if (!openings.length) start = index;
        openings.push(index);
      } else if (source[index] === '}') {
        if (!openings.length) errors.push({ start: index, end: index + 1, message: '多余 }' });
        else {
          openings.pop();
          if (!openings.length) groups.push({ start, end: index + 1, value: source.slice(start, index + 1) });
        }
      }
    }
    for (const index of openings) errors.push({ start: index, end: index + 1, message: '缺少 }' });
    return { groups, unbalanced: errors.length > 0, errors: errors.sort((a, b) => a.start - b.start) };
  }

  function isBranchOpening(source, index) {
    if (!source.startsWith('{{', index)) return false;
    const close = matchingBrace(source, index + 1);
    return close >= 0 && source[close + 1] === '}';
  }

  function parseBraceExpr(source) {
    if (typeof source !== 'string') throw new TypeError('sentence source must be a string');
    let position = 0;

    function parseSequence(stop, opening) {
      const children = [];
      let literal = '';
      const flush = () => {
        if (literal) children.push({ type: 'text', value: literal, fixed: true });
        literal = '';
      };
      while (position < source.length) {
        const character = source[position];
        if (stop && (character === '|' || (stop === 'choice' ? character === '}' : source.startsWith('}}', position)))) break;
        if (character === '⟦') {
          flush();
          const end = source.indexOf('⟧', position + 1);
          if (end < 0) throw new SyntaxError(`Unbalanced token at position ${position}`);
          children.push({ type: 'token', value: source.slice(position + 1, end), raw: source.slice(position, end + 1) });
          position = end + 1;
        } else if (character === '{') {
          flush();
          const reference = source.slice(position).match(/^\{BuildingBlock:[^{}]+\}/);
          if (reference) {
            children.push({ type: 'text', value: reference[0], fixed: true, opaqueReference: true, templateRows: [] });
            position += reference[0].length;
          } else {
            children.push(parseDelimited(isBranchOpening(source, position) ? 'branch' : 'choice', position));
          }
        } else {
          if (character === '}' && !stop) throw new SyntaxError(`Unbalanced "}" at position ${position}`);
          literal += character;
          position++;
        }
      }
      if (stop && position >= source.length) throw new SyntaxError(`Unbalanced "{" at position ${opening}`);
      flush();
      return { type: 'sequence', children };
    }

    function parseDelimited(kind, opening) {
      const options = [];
      const width = kind === 'branch' ? 2 : 1;
      position += width;
      do {
        options.push(parseSequence(kind, opening));
      } while (source[position] === '|' && ++position);
      position += width;
      return { type: kind, options };
    }

    return parseSequence(null, -1);
  }

  function serializeBraceExpr(ast) {
    if (!ast || typeof ast !== 'object') throw new TypeError('AST node is required');
    if (ast.type === 'sequence') return (ast.children || []).map(serializeBraceExpr).join('');
    if (ast.type === 'text') return text(ast.value);
    if (ast.type === 'token') return `⟦${text(ast.value)}⟧`;
    if (ast.type === 'choice') return `{${(ast.options || []).map(serializeBraceExpr).join('|')}}`;
    if (ast.type === 'branch') return `{{${(ast.options || []).map(serializeBraceExpr).join('|')}}}`;
    throw new TypeError(`Unknown AST node type: ${ast.type}`);
  }

  const api = { rowIdentity, rowIdentityKey, sameRow, sameLogicalFile, sameWritebackRow, sourcePointer, decodeHtmlEntities,
    normalizeRoute, physicalRoute, routeKey, compositeKey, SHARD_RE, matchingBrace, braceGroups, isBranchOpening,
    parseBraceExpr, serializeBraceExpr };
  (root.SorceryParaTranz ||= {}).core = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

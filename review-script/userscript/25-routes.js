// sorcery-paratranz-review:module=25-routes
// Route helpers shared by sentence reconstruction and the ParaTranz UI.  A
// sharded upload has one logical translation route, but every physical part
// remains a separate API file.  Keep both names available so route matching
// can join the parts without making their string ids interchangeable.
(function installRoutes(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.routes = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createRoutes(root) {
  'use strict';

  const { SHARD_RE, physicalRoute: corePhysicalRoute, normalizeRoute: coreLogicalRoute, routeKey } = root.SorceryParaTranz?.core || require('./15-core.js');

  const CACHE_LIMIT = 1024;
  const physicalCache = new Map();
  const logicalCache = new Map();
  const routeKeyCache = new Map();

  function physicalRoute(value) {
    if (typeof value !== 'string') return corePhysicalRoute(value);
    if (!value) return '';
    let hit = physicalCache.get(value);
    if (hit !== undefined) return hit;
    hit = corePhysicalRoute(value);
    if (physicalCache.size >= CACHE_LIMIT) physicalCache.clear();
    physicalCache.set(value, hit);
    return hit;
  }

  function logicalRoute(value) {
    if (typeof value !== 'string') return coreLogicalRoute(value);
    if (!value) return '';
    let hit = logicalCache.get(value);
    if (hit !== undefined) return hit;
    const physical = physicalRoute(value);
    hit = shardInfo(physical)?.logical ?? physical;
    if (logicalCache.size >= CACHE_LIMIT) logicalCache.clear();
    logicalCache.set(value, hit);
    return hit;
  }

  function cachedRouteKey(value) {
    if (typeof value !== 'string') return routeKey(value);
    let hit = routeKeyCache.get(value);
    if (hit !== undefined) return hit;
    hit = routeKey(value);
    if (routeKeyCache.size >= CACHE_LIMIT) routeKeyCache.clear();
    routeKeyCache.set(value, hit);
    return hit;
  }

  function routeInfo(value) {
    const physical = physicalRoute(value);
    const logical = logicalRoute(physical);
    return { physical, logical, sharded: physical !== logical };
  }

  function ensureTopology(rows, route, options) {
    return root.SorceryParaTranz?.topology?.ensureForRows?.(rows, route, options);
  }

  const filePath = file => {
    if (!file || typeof file !== 'object') return '';
    const raw = file.relative_path || file.relativePath || file.path || file.filePath || file.filename || file.name;
    return raw ? physicalRoute(raw) : '';
  };
  const fileId = file => file?.id ?? file?.file_id ?? file?.fileId;
  const now = () => globalThis.performance?.now() ?? Date.now();
  const scheduled = [];
  let channel;

  function scheduleTask(callback) {
    if (typeof MessageChannel !== 'function') return setTimeout(callback, 0);
    if (!channel) {
      channel = new MessageChannel();
      channel.port1.onmessage = () => {
        scheduled.shift()();
        if (!scheduled.length) channel.port1.unref?.();
      };
    }
    scheduled.push(callback);
    channel.port1.ref?.();
    channel.port2.postMessage(null);
  }

  function shardInfo(physical) {
    const match = SHARD_RE.exec(physical);
    return match && { physical, logical: match[1] + '.json', number: Number(match[2]), total: Number(match[3]) };
  }

  // ParaTranz merges retain old of-N names. Validate surviving parts only.
  function orderShards(entries, suffix = '') {
    const total = entries[0].total;
    const ids = new Set();
    const numbers = new Set();
    for (const { id, number, total: count } of entries) {
      if (!Number.isSafeInteger(total) || total < 1 || count !== total
        || !Number.isSafeInteger(number) || number < 1 || number > total
        || ids.has(id) || numbers.has(number)) {
        throw new Error('文件分片编号冲突' + suffix);
      }
      ids.add(id);
      numbers.add(number);
    }
    return entries.sort((left, right) => left.number - right.number);
  }

  function siblingFiles(files, selectedId) {
    const targetId = String(selectedId);
    const selected = Array.isArray(files) && files.find(file => String(fileId(file)) === targetId);
    if (!selected) return [];
    const selectedPart = shardInfo(filePath(selected));
    if (!selectedPart) return [selected];
    const route = cachedRouteKey(selectedPart.physical);
    const entries = [];
    for (const file of files) {
      const part = shardInfo(filePath(file));
      if (part && part.total === selectedPart.total && cachedRouteKey(part.physical) === route) {
        entries.push({ ...part, file, id: String(fileId(file)) });
      }
    }
    return orderShards(entries).map(entry => entry.file);
  }

  // Export groups use exact output paths. Ordinary files stay independent even
  // when two inputs have the same name and key.
  function readingGroups(files, pathOf = filePath, idOf = fileId) {
    const groups = [];
    const sharded = new Map();
    files.forEach((file, index) => {
      const part = shardInfo(pathOf(file));
      let group = part && sharded.get(part.logical);
      if (!group) {
        group = { file, index, sharded: !!part, entries: [], remaining: 0, parts: new Map(), failed: false };
        groups.push(group);
        if (part) sharded.set(part.logical, group);
      }
      group.entries.push({ file, index, id: idOf(file), ...part });
      group.remaining += 1;
    });
    for (const [path, group] of sharded) orderShards(group.entries, '：' + path);
    return groups;
  }

  function reconstructionRows(group) {
    if (!group.sharded) return group.parts.get(group.index);
    const combined = [];
    for (const entry of group.entries) {
      group.parts.get(entry.index).forEach((row, index) => {
        // Reconstruction needs a continuous position across parts while each
        // writeback target retains the physical file and occurrence.
        const physicalIndex = row?.__physicalRowIndex ?? row?.rowIndex ?? row?.__rowIndex ?? row?.row_index
          ?? row?.occurrence ?? row?.occurrenceIndex ?? row?.occurrence_index ?? index;
        combined.push({ ...row, __fileId: entry.id, __file: entry.physical, logicalRoute: entry.logical,
          __physicalRowIndex: physicalIndex, rowIndex: combined.length, __rowIndex: combined.length });
      });
    }
    return combined;
  }

  function annotateSlicePhysical(rows, out, start, end, id, physical, logical) {
    for (let index = start; index < end; index += 1) {
      const row = rows[index];
      out[index] = {
        ...row,
        __fileId: id,
        __file: physical,
        logicalRoute: logical,
        __rowIndex: row.__rowIndex ?? row.rowIndex ?? row.row_index ?? index,
      };
    }
  }

  function annotateSliceDynamic(rows, out, start, end, id, state) {
    let { lastRaw, lastPhys, lastLog } = state;
    for (let index = start; index < end; index += 1) {
      const row = rows[index];
      const rowFile = row.file;
      const rawPath = row.__file
        || (rowFile && typeof rowFile === 'object'
          ? (rowFile.relative_path || rowFile.relativePath || rowFile.path || rowFile.filePath || rowFile.filename || rowFile.name)
          : '')
        || row.relative_path || row.relativePath || row.path
        || (typeof rowFile === 'string' ? rowFile : '');
      let rowPath;
      let rowLogical;
      if (!rawPath) {
        rowPath = '';
        rowLogical = row.logicalRoute || '';
      } else if (rawPath === lastRaw) {
        rowPath = lastPhys;
        rowLogical = row.logicalRoute || lastLog;
      } else {
        lastRaw = rawPath;
        rowPath = lastPhys = physicalRoute(rawPath);
        lastLog = logicalRoute(rowPath);
        rowLogical = row.logicalRoute || lastLog;
      }
      out[index] = {
        ...row,
        __fileId: id,
        __file: rowPath,
        logicalRoute: rowLogical,
        __rowIndex: row.__rowIndex ?? row.rowIndex ?? row.row_index ?? index,
      };
    }
    state.lastRaw = lastRaw;
    state.lastPhys = lastPhys;
    state.lastLog = lastLog;
  }

  // Combine transport parts only. Each row keeps its physical occurrence and
  // API target; a logical reading group never changes writeback ownership.
  async function loadFileGroup(api, selectedId, selectedRows, files, options = {}) {
    const { signal, schedule: overrideSchedule, siblings = siblingFiles(files, selectedId) } = options;
    const group = siblings.length ? siblings : [{ id: selectedId }];
    const checkCancelled = () => {
      if (signal?.aborted) throw Object.assign(new Error('读取已取消'), { name: 'AbortError' });
    };
    const customSchedule = typeof overrideSchedule === 'function';
    const schedule = customSchedule ? overrideSchedule : scheduleTask;
    const yieldToInput = () => new Promise(resolve => schedule(resolve));
    const batch = customSchedule ? 256 : 2048;
    checkCancelled();

    const annotatePart = async (file, pending) => {
      const id = fileId(file);
      const physical = filePath(file);
      const rows = Array.isArray(pending) ? pending : await pending;
      if (!Array.isArray(rows)) throw new Error('无法读取文件分片');
      checkCancelled();
      const len = rows.length;
      const annotated = new Array(len);
      if (!len) return annotated;
      const logical = physical ? logicalRoute(physical) : '';
      let sliceStart = customSchedule ? 0 : now();
      if (physical) {
        for (let start = 0; start < len; start += batch) {
          checkCancelled();
          if (customSchedule ? len > batch : now() - sliceStart >= 12) {
            await yieldToInput();
            checkCancelled();
            if (!customSchedule) sliceStart = now();
          }
          const end = start + batch < len ? start + batch : len;
          annotateSlicePhysical(rows, annotated, start, end, id, physical, logical);
        }
      } else {
        const state = { lastRaw: null, lastPhys: '', lastLog: '' };
        for (let start = 0; start < len; start += batch) {
          checkCancelled();
          if (customSchedule ? len > batch : now() - sliceStart >= 12) {
            await yieldToInput();
            checkCancelled();
            if (!customSchedule) sliceStart = now();
          }
          const end = start + batch < len ? start + batch : len;
          annotateSliceDynamic(rows, annotated, start, end, id, state);
        }
      }
      return annotated;
    };

    const targetId = String(selectedId);
    if (group.length === 1) {
      const file = group[0];
      const id = fileId(file);
      const pending = String(id) === targetId ? selectedRows : api.fileStrings(id, options);
      const result = await annotatePart(file, pending);
      await ensureTopology(result, filePath(file), { signal, refresh: options.refreshTopology });
      checkCancelled();
      return result;
    }

    // Start all transports before annotating a response already in memory.
    const reads = new Array(group.length);
    for (let part = 0; part < group.length; part += 1) {
      const id = fileId(group[part]);
      reads[part] = String(id) === targetId ? selectedRows : api.fileStrings(id, options);
    }
    const parts = await Promise.all(group.map((file, part) => annotatePart(file, reads[part])));
    checkCancelled();
    let total = 0;
    for (let i = 0; i < parts.length; i += 1) total += parts[i].length;
    const combined = new Array(total);
    let offset = 0;
    for (let i = 0; i < parts.length; i += 1) {
      const partRows = parts[i];
      for (let j = 0, n = partRows.length; j < n; j += 1) combined[offset++] = partRows[j];
    }
    await ensureTopology(combined, filePath(group[0]), { signal, refresh: options.refreshTopology });
    checkCancelled();
    return combined;
  }

  return { SHARD_RE, physicalRoute, logicalRoute, routeInfo, cachedRouteKey, shardInfo, orderShards,
    readingGroups, reconstructionRows, siblingFiles, loadFileGroup };
});

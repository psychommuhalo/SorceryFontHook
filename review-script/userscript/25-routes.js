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
    const part = physical.indexOf('.__ptpart-') >= 0 || physical.indexOf('.__PTPART-') >= 0
      || physical.toLowerCase().indexOf('.__ptpart-') >= 0 ? SHARD_RE.exec(physical) : null;
    hit = part ? `${part[1]}.json` : physical;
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

  function siblingFiles(files, selectedId) {
    if (!Array.isArray(files) || !files.length) return [];
    const targetId = String(selectedId);
    let selected = null;
    for (let i = 0; i < files.length; i += 1) {
      if (String(fileId(files[i])) === targetId) { selected = files[i]; break; }
    }
    if (!selected) return [];
    const selectedPath = filePath(selected);
    const selectedPart = SHARD_RE.exec(selectedPath);
    if (!selectedPart) return [selected];
    const total = Number(selectedPart[3]);
    if (!Number.isSafeInteger(total) || total < 1) throw new Error('文件分片编号冲突');
    const selectedRoute = cachedRouteKey(selectedPath);
    const matched = [];
    for (let i = 0; i < files.length; i += 1) {
      const file = files[i];
      const path = filePath(file);
      const match = SHARD_RE.exec(path);
      if (match && cachedRouteKey(path) === selectedRoute && Number(match[3]) === total) {
        matched.push({ file, part: Number(match[2]), id: String(fileId(file)) });
      }
    }
    matched.sort((a, b) => a.part - b.part);
    // A ParaTranz merge retains the destination file name. The old part
    // count describes upload packaging, not how many files still exist.
    // Read the surviving files; sentence membership is checked on the rows.
    const seenIds = new Set();
    const seenParts = new Set();
    const siblings = new Array(matched.length);
    for (let i = 0; i < matched.length; i += 1) {
      const entry = matched[i];
      if (!Number.isSafeInteger(entry.part) || entry.part < 1 || entry.part > total
        || seenIds.has(entry.id) || seenParts.has(entry.part)) {
        throw new Error('文件分片编号冲突');
      }
      seenIds.add(entry.id);
      seenParts.add(entry.part);
      siblings[i] = entry.file;
    }
    return siblings;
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

  return { SHARD_RE, physicalRoute, logicalRoute, routeInfo, siblingFiles, loadFileGroup };
});

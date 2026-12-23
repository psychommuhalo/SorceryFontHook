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

  const { SHARD_RE, physicalRoute, normalizeRoute: logicalRoute, routeKey } = root.SorceryParaTranz?.core || require('./15-core.js');

  function routeInfo(value) {
    const physical = physicalRoute(value);
    const logical = logicalRoute(physical);
    return { physical, logical, sharded: physical !== logical };
  }

  const filePath = file => physicalRoute(file?.relative_path || file?.relativePath || file?.path || file?.filePath || file?.filename || file?.name);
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
    const list = Array.isArray(files) ? files : [];
    const selected = list.find(file => String(fileId(file)) === String(selectedId));
    if (!selected) return [];
    const selectedPart = SHARD_RE.exec(filePath(selected));
    if (!selectedPart) return [selected];
    const total = Number(selectedPart[3]);
    const selectedRoute = routeKey(filePath(selected));
    const siblings = list.filter(file => {
      const path = filePath(file);
      const match = SHARD_RE.exec(path);
      return match && routeKey(path) === selectedRoute && Number(match[3]) === total;
    }).sort((a, b) => Number(SHARD_RE.exec(filePath(a))[2]) - Number(SHARD_RE.exec(filePath(b))[2]));
    const numbers = siblings.map(file => Number(SHARD_RE.exec(filePath(file))[2]));
    // A ParaTranz merge retains the destination file name. The old part
    // count describes upload packaging, not how many files still exist.
    // Read the surviving files; sentence membership is checked on the rows.
    if (!Number.isSafeInteger(total) || total < 1
      || new Set(siblings.map(file => String(fileId(file)))).size !== siblings.length
      || new Set(numbers).size !== numbers.length
      || numbers.some(number => !Number.isSafeInteger(number) || number < 1 || number > total)) {
      throw new Error('文件分片编号冲突');
    }
    return siblings;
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
    checkCancelled();
    // Start all transports before annotating a response already in memory.
    const readPart = async id => api.fileStrings(id, options);
    const reads = group.map(file => {
      const id = fileId(file);
      return String(id) === String(selectedId) ? selectedRows : readPart(id);
    });
    const parts = await Promise.all(group.map(async (file, part) => {
      const id = fileId(file);
      const pending = reads[part];
      const rows = Array.isArray(pending) ? pending : await pending;
      if (!Array.isArray(rows)) throw new Error('无法读取文件分片');
      checkCancelled();
      const physical = filePath(file);
      const logical = logicalRoute(physical);
      const annotated = new Array(rows.length);
      const batch = customSchedule ? 256 : 1024;
      let sliceStart = customSchedule ? 0 : now();
      for (let index = 0; index < rows.length; index += 1) {
        if (index % batch === 0) {
          checkCancelled();
          if (customSchedule ? rows.length > batch : now() - sliceStart >= 12) {
            await yieldToInput();
            checkCancelled();
            if (!customSchedule) sliceStart = now();
          }
        }
        const row = rows[index];
        const rowPath = physical || physicalRoute(row.__file || filePath(row.file) || row.relative_path
          || row.relativePath || row.path || (typeof row.file === 'string' ? row.file : ''));
        annotated[index] = { ...row, __fileId: id, __file: rowPath, logicalRoute: physical ? logical : row.logicalRoute || logicalRoute(rowPath),
          __rowIndex: row.__rowIndex ?? row.rowIndex ?? row.row_index ?? index };
      }
      return annotated;
    }));
    checkCancelled();
    return parts.length === 1 ? parts[0] : [].concat(...parts);
  }

  return { SHARD_RE, physicalRoute, logicalRoute, routeInfo, siblingFiles, loadFileGroup };
});

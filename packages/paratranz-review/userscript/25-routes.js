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

  const { SHARD_RE, physicalRoute, normalizeRoute: logicalRoute } = root.SorceryParaTranz?.core || require('./15-core.js');

  function routeInfo(value) {
    const physical = physicalRoute(value);
    const logical = logicalRoute(physical);
    return { physical, logical, sharded: physical !== logical };
  }

  const filePath = file => physicalRoute(file?.relative_path || file?.relativePath || file?.path || file?.filePath || file?.filename || file?.name);
  const fileId = file => file?.id ?? file?.file_id ?? file?.fileId;

  function siblingFiles(files, selectedId) {
    const list = Array.isArray(files) ? files : [];
    const selected = list.find(file => String(fileId(file)) === String(selectedId));
    if (!selected) return [];
    const selectedPart = SHARD_RE.exec(filePath(selected));
    if (!selectedPart) return [selected];
    const total = Number(selectedPart[3]);
    const siblings = list.filter(file => {
      const match = SHARD_RE.exec(filePath(file));
      return match && match[1] === selectedPart[1] && Number(match[3]) === total;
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
    const group = siblingFiles(files, selectedId);
    if (!group.length) return selectedRows;
    const checkCancelled = () => {
      if (options.signal?.aborted) throw Object.assign(new Error('读取已取消'), { name: 'AbortError' });
    };
    const schedule = typeof options.schedule === 'function' ? options.schedule : callback => setTimeout(callback, 0);
    const yieldToInput = () => new Promise(resolve => schedule(resolve));
    const parts = await Promise.all(group.map(async file => {
      const id = fileId(file);
      const rows = String(id) === String(selectedId) ? selectedRows
        : await api.fileStrings(id, options);
      if (!Array.isArray(rows)) throw new Error('无法读取文件分片');
      const physical = filePath(file);
      const logical = logicalRoute(physical);
      const annotated = [];
      for (let index = 0; index < rows.length; index += 1) {
        if (index % 256 === 0) {
          checkCancelled();
          if (rows.length > 256) await yieldToInput();
        }
        const row = rows[index];
        annotated.push({ ...row, __fileId: id, __file: physical, logicalRoute: logical,
          __rowIndex: row.__rowIndex ?? row.rowIndex ?? row.row_index ?? index });
      }
      return annotated;
    }));
    checkCancelled();
    return parts.flat();
  }

  return { SHARD_RE, physicalRoute, logicalRoute, routeInfo, siblingFiles, loadFileGroup };
});

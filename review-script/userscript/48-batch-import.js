// sorcery-paratranz-review:module=48-batch-import
(function (root) {
  'use strict';
  const ns = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const header = /^\[(\d+):(\d+):(\d+)\] /;

  function sentenceId(row, project, fileId) {
    const file = row.__fileId ?? row.fileId ?? row.file_id ?? fileId;
    return '[' + project + ':' + file + ':' + row.id + '] ';
  }

  function record(sentence, project, fileId) {
    const value = ns.writeback.copyAnchoredSentence(sentence).replace(/\r?\n/g, '<br>');
    return sentenceId(sentence.row, project, fileId) + value;
  }

  function parse(text) {
    const entries = [], errors = [], seen = new Set(), duplicates = new Set();
    const lines = text.replace(/^\uFEFF/, '').split(/\r?\n/);
    for (const [index, line] of lines.entries()) {
      if (!line.trim()) continue;
      const match = header.exec(line);
      if (!match) { errors.push('第 ' + (index + 1) + ' 行句头无效'); continue; }
      const [prefix, project, file, id] = match;
      if (seen.has(prefix)) {
        duplicates.add(prefix);
        errors.push(prefix + '句头重复');
      }
      seen.add(prefix);
      entries.push({ prefix, project, file, id, value: line.slice(prefix.length) });
    }
    return { entries: entries.filter(item => !duplicates.has(item.prefix)), errors };
  }

  async function preview(text, project, { api, routes, sentences, writeback }) {
    const { entries, errors } = parse(text);
    const groups = new Map(), updates = new Map();
    if (!entries.length) return { accepted: 0, errors, updates: [] };
    const files = await api.files(project);
    const filesById = new Map(files.map(file => [String(file.id ?? file.file_id ?? file.fileId), file]));
    for (const item of entries) {
      if (item.project !== String(project) || !filesById.has(item.file)) {
        errors.push(item.prefix + '项目或文件不匹配');
        continue;
      }
      if (!groups.has(item.file)) {
        const siblings = routes.siblingFiles(files, item.file);
        const group = { file: item.file, siblings, items: [] };
        for (const part of siblings) groups.set(String(part.id ?? part.file_id ?? part.fileId), group);
      }
      groups.get(item.file).items.push(item);
    }
    let accepted = 0;
    for (const { file: first, siblings, items } of new Set(groups.values())) {
      const rows = await routes.loadFileGroup(api, first, api.fileStrings(first), files, { siblings });
      const byId = new Map(rows.map(row => [String(row.id), row]));
      const fastIndex = sentences.buildFastIndex(rows);
      let started = performance.now();
      for (const { prefix, file, id, value } of items) {
        if (performance.now() - started > 12) {
          await new Promise(resolve => setTimeout(resolve, 0));
          started = performance.now();
        }
        const row = byId.get(id);
        const sentence = row && String(row.__fileId) === file && sentences.rebuildCurrent(rows, row, { fastIndex });
        if (!sentence || String(sentence.row.id) !== id) { errors.push(prefix + '原句已变化'); continue; }
        if (record(sentence, project, file) === prefix + value) { accepted++; continue; }
        const result = writeback.reverseMapInput(sentence, sentence.rows, value, 'complete', { requireAnchors: true });
        if (!result.ok || result.diagnostics?.length) { errors.push(prefix + '请检查锚点和分支结构'); continue; }
        const changed = result.updates.filter(edit => edit.translation !== (edit.row.translation ?? ''));
        if (changed.some(edit => Number(edit.row.stage) === 5 || !edit.row.id ||
          (updates.has(edit.row.id) && updates.get(edit.row.id).translation !== edit.translation))) {
          errors.push(prefix + '词条已审核或修改冲突');
          continue;
        }
        for (const edit of changed) updates.set(edit.row.id, edit);
        accepted++;
      }
    }
    return { accepted, errors, updates: [...updates.values()] };
  }

  function single(text, row, project) {
    const value = text.replace(/^\uFEFF/, '');
    if (!value.split('\n').some(line => header.test(line))) return value;
    const { entries, errors } = parse(value);
    if (errors.length || entries.length !== 1) throw new Error('多句请拖入 TXT 文件');
    if (entries[0].prefix !== sentenceId(row, project)) throw new Error('句头与当前词条不匹配');
    return entries[0].value;
  }

  ns.batchImport = { record, parse, single, preview };
  if (typeof module === 'object' && module.exports) module.exports = ns.batchImport;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

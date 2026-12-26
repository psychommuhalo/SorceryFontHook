// sorcery-paratranz-review:module=48-export
(function installReviewExport(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.reviewExport = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createReviewExport(root) {
  'use strict';

  const { SHARD_RE, normalizeRoute, physicalRoute, compositeKey } = root.SorceryParaTranz?.core || require('./15-core.js');
  const { TOKEN_PATTERN, TOKEN_RE, isTemplateRow } = root.SorceryParaTranz?.sentences || require('./30-sentences.js');
  const adjacentTokens = new RegExp(`(${TOKEN_PATTERN.source})\\s+(?=${TOKEN_PATTERN.source})`, 'g');

  const AGGREGATE_NAME = 'Sorcery-ParaTranz-完整句中英对照.txt';
  const TEMPLATE_SEQUENCE_NAME = 'Sorcery-ParaTranz-带模板序列完整句.txt';
  const UNTRANSLATED_NAME = 'Sorcery-ParaTranz-未翻译部分.txt';
  const UNTRANSLATED_DIRECTORY = '未翻译部分';
  const DEFAULT_CONCURRENCY = 6;
  const DEFAULT_TIME_BUDGET_MS = 8;
  let directorySequence = 0;

  function valueOf(item, names) {
    for (const name of names) if (item && item[name] != null) return item[name];
    return null;
  }

  function safeRelative(value) {
    const text = typeof value === 'string' ? physicalRoute(value) : '';
    if (!text || text.startsWith('/') || /^[^/]*:/.test(text)) return '';
    const parts = text.split('/');
    return parts.some(part => !part || part === '.' || part === '..') ? '' : parts.join('/');
  }

  function physicalFilePath(file) {
    return safeRelative(valueOf(file, ['relative_path', 'relativePath', 'path', 'filePath', 'filename', 'name']));
  }

  function filePath(file) {
    const physical = physicalFilePath(file);
    if (!physical) return '';
    return safeRelative(normalizeRoute(physical));
  }

  function fileId(file) {
    const value = valueOf(file, ['id', 'file_id', 'fileId', 'file']);
    const number = /^\d+$/.test(String(value == null ? '' : value)) ? Number(value) : null;
    return Number.isSafeInteger(number) && number > 0 ? number : null;
  }

  // Only explicit transport parts share a reconstruction scope. Equal normal
  // filenames remain independent so duplicate keys cannot borrow translations.
  function readingGroups(files) {
    const groups = [];
    const sharded = new Map();
    files.forEach((file, index) => {
      const physical = physicalFilePath(file);
      const match = SHARD_RE.exec(physical);
      let group = match ? sharded.get(filePath(file)) : null;
      if (!group) {
        group = { file, index, sharded: !!match, entries: [], remaining: 0, parts: new Map(), failed: false };
        groups.push(group);
        if (match) sharded.set(filePath(file), group);
      }
      group.entries.push({ file, index, number: match ? Number(match[2]) : 0, total: match ? Number(match[3]) : 0 });
      group.remaining += 1;
    });
    for (const group of groups) {
      if (!group.sharded) continue;
      const total = group.entries[0].total;
      if (!Number.isSafeInteger(total) || total < 1
        || new Set(group.entries.map(entry => fileId(entry.file))).size !== group.entries.length
        || new Set(group.entries.map(entry => entry.number)).size !== group.entries.length
        || group.entries.some(entry => entry.total !== total || !Number.isSafeInteger(entry.number) || entry.number < 1 || entry.number > total)) {
        throw new Error('文件分片编号冲突：' + filePath(group.file));
      }
      // Merged ParaTranz files may retain an old of-N filename. The current
      // inventory, rather than an absent obsolete part, defines the read set.
      group.entries.sort((left, right) => left.number - right.number);
    }
    return groups;
  }

  function reconstructionRows(group) {
    if (!group.sharded) return group.parts.get(group.index);
    const combined = [];
    for (const entry of group.entries) {
      const rows = group.parts.get(entry.index);
      rows.forEach((row, index) => {
        const physicalIndex = valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence', 'occurrenceIndex', 'occurrence_index']) ?? index;
        // These clones are used only for export. Physical/API ownership stays
        // exact; the independent logical position prevents per-part index 0
        // from merging two equal plain rows or reordering later part content.
        combined.push({ ...row, __fileId: fileId(entry.file), __file: physicalFilePath(entry.file),
          logicalRoute: filePath(entry.file), __physicalRowIndex: physicalIndex,
          rowIndex: combined.length, __rowIndex: combined.length });
      });
    }
    return combined;
  }

  function requireRows(rows) {
    if (!Array.isArray(rows)) throw new TypeError('无法读取文件词条：响应不是数组');
    return rows;
  }

  function reviewPath(relative) {
    const parts = relative.split('/');
    const name = parts.pop();
    const dot = name.lastIndexOf('.');
    const stem = dot > 0 ? name.slice(0, dot) : name;
    parts.push(stem + '_review.txt');
    return parts.join('/');
  }

  function oneLine(value) {
    return (typeof value === 'string' ? value : '').replace(/\r\n?/g, '\n').replace(/\n/g, '\\n').trim();
  }

  function rowSource(row) {
    return oneLine(valueOf(row, ['original', 'source']));
  }

  function rowTarget(row) {
    return oneLine(valueOf(row, ['translation', 'translated']));
  }

  function ownedRows(sentence) {
    if (Array.isArray(sentence?.consumedRows)) return sentence.consumedRows;
    return Array.isArray(sentence?.rows) ? sentence.rows : sentence?.row ? [sentence.row] : [];
  }

  function uiRows(sentence) {
    return Array.isArray(sentence?.rows) ? sentence.rows : sentence?.row ? [sentence.row] : [];
  }

  function expressionIdentity(value) {
    const groups = [];
    const emptyMarkers = [];
    const finishAlternative = (group, end) => {
      const alternative = value.slice(group.start, end);
      if (alternative.trim() === '∅') group.markers.push(group.start + alternative.indexOf('∅'));
    };
    for (let index = 0; index < value.length; index += 1) {
      const character = value[index];
      if (character === '{') groups.push({ start: index + 1, markers: [] });
      else if (character === '|' && groups.length) {
        const group = groups[groups.length - 1];
        finishAlternative(group, index);
        group.start = index + 1;
      } else if (character === '}' && groups.length) {
        const group = groups.pop();
        finishAlternative(group, index);
        emptyMarkers.push(...group.markers);
      }
    }
    if (!emptyMarkers.length) return value;
    const ignored = new Set(emptyMarkers);
    return value.split('').filter((character, index) => !ignored.has(index)).join('');
  }

  function hasAuthoredTranslation(row) {
    const target = rowTarget(row);
    return !!target && expressionIdentity(target) !== expressionIdentity(rowSource(row));
  }

  function hasTranslatedContent(row) {
    // Approval also records deliberate empty translations and unchanged
    // proper names. Those completed parts must not be exported as missing.
    return hasAuthoredTranslation(row) || (Number(row?.stage) > 0
      && typeof valueOf(row, ['translation', 'translated']) === 'string');
  }

  function hasTargetChange(row) {
    const source = rowSource(row), target = rowTarget(row);
    // Generated/copied skeletons can remove only the separator between two
    // adjacent tokens while all actual leaves remain untranslated. That is
    // not a second translation sentence. Do not ignore prose whitespace or
    // language: Latin text, punctuation and confirmed empty leaves are real
    // target changes and must remain visible.
    const identity = value => expressionIdentity(value).replace(adjacentTokens, '$1');
    return (Boolean(target) && identity(target) !== identity(source))
      || (Number(row?.stage) > 0 && valueOf(row, ['translation', 'translated']) === '' && Boolean(source));
  }

  function projectSentence(sentence, sentences) {
    const complete = sentences.completeSentenceView(sentence) || {};
    const members = ownedRows(sentence);
    const raw = members.length === 1 ? rowSource(members[0]) : '';
    const rawCompleteSource = oneLine(valueOf(sentence, ['rawCompleteSource']));
    const renderedSource = oneLine(complete.english);
    const rawContext = oneLine(valueOf(sentence?.context, ['rawFullSentence']));
    const matchingRawContext = rawContext
      && expressionIdentity(rawContext) === expressionIdentity(renderedSource)
      ? rawContext : '';
    // 30-sentences publishes rawCompleteSource when the reconstruction has a
    // reliable lossless source. During the compatibility window, the same
    // value remains in context.rawFullSentence; only use that fallback when it
    // describes this exact complete view, so a wider UI context cannot leak
    // into a publication pair.
    const completeSource = rawCompleteSource || matchingRawContext || renderedSource;
    const explicitConsumedScope = Array.isArray(sentence?.consumedRows);
    // A single plain row owns its original and translation. Context may span
    // independent paragraphs and is kept by review consumers; publishing it
    // with just this row's replacement would invent a partial translation.
    const plainRow = sentence?.kind === 'plain' && raw && !TOKEN_PATTERN.test(raw);
    if (explicitConsumedScope && !members.length) {
      return { source: '', target: '', members, completed: false, rawCompleteSource };
    }
    const source = plainRow ? raw : completeSource;
    const completed = members.some(hasTranslatedContent);
    let target = plainRow ? (completed ? rowTarget(members[0]) : source) : oneLine(complete.chinese);
    // Source rendering can spell an empty branch differently. Owning rows,
    // rather than rendered text or its language, establish a real target.
    if (!target && !completed) target = source;
    if ((members.length && !members.some(hasTargetChange))
        || (!members.length && sentence?.fallbackStatus === 'untranslated')) target = source;
    if (target && expressionIdentity(source) === expressionIdentity(target)) target = source;
    return { source, target, members, completed, rawCompleteSource };
  }

  function finishSteps(steps) {
    let step;
    while (!(step = steps.next()).done) { /* Synchronous public compatibility. */ }
    return step.value;
  }

  function* publicationProjections(rebuilt, sentences) {
    for (const sentence of Array.isArray(rebuilt) ? rebuilt : []) {
      const projection = projectSentence(sentence, sentences);
      const { source, members } = projection;
      if (sentence?.__legacyContextGroup && sentence.__legacyTemplates?.length === 0
          && members.length && members.every(row => /^BB\.[^.]+\.\d+$/.test(row.key))
          && !/[{}⟦⟧]/u.test(source)) {
        const paragraphs = source.split(/(?:<br\s*\/?\s*>\s*){2,}/iu).map(part => part.trim());
        const literals = new Set(paragraphs);
        if (paragraphs.length > 1 && members.every(row => literals.has(rowSource(row)))) {
          for (const row of members) {
            const original = rowSource(row);
            const completed = hasTranslatedContent(row);
            yield { source: original, target: completed ? rowTarget(row) : original, members: [row], completed };
          }
          continue;
        }
      }
      yield projection;
    }
  }

  function* pairSteps(rebuilt, sentences) {
    if (!sentences || typeof sentences.completeSentenceView !== 'function') {
      throw new TypeError('shared complete-sentence view is unavailable');
    }
    const result = [];
    for (const projection of publicationProjections(rebuilt, sentences)) {
      yield;
      if (projection.source) result.push([projection.source, projection.target]);
    }
    return result;
  }

  function pairsOf(rebuilt, sentences) {
    return finishSteps(pairSteps(rebuilt, sentences));
  }

  function occurrenceIdentity(row, file, index) {
    const path = physicalFilePath(row) || safeRelative(valueOf(row, ['__file', 'fileName'])) || physicalFilePath(file);
    const ownerId = valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file);
    const id = valueOf(row, ['id', 'stringId', 'string_id', 'rowId']);
    const occurrence = valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence', 'occurrenceIndex', 'occurrence_index']) ?? index;
    return compositeKey(path, ownerId, id, occurrence);
  }

  function missingRowParts(row) {
    const source = rowSource(row);
    if (!source || Number(row.stage) > 0 || hasAuthoredTranslation(row)) return null;
    const target = rowTarget(row);
    const template = TOKEN_PATTERN.test(source) || isTemplateRow(row);
    const visible = value => value.replace(/<[^>]*>/g, '').replace(/∅/g, '');
    const hasWords = value => /[\p{L}\p{N}]/u.test(visible(value));
    // A copied skeleton is untranslated only where it contains authored
    // fixed words. Slots, markup, empty alternatives and punctuation do not
    // create an extra translation task. Keep ordinary blank punctuation rows:
    // their actual punctuation may still need a Chinese equivalent.
    const fragments = template ? source.split(TOKEN_RE).map(oneLine).filter(hasWords)
      : target ? (hasWords(source) ? [source] : [])
        : visible(source).replace(/[{}|\s]/g, '') ? [source] : [];
    return fragments.length ? { fragments, reason: target ? 'source-copy' : 'blank' } : null;
  }

  function* untranslatedProjection(file, rebuilt, inputRows, sentences) {
    const missing = new Map();
    const rowList = Array.isArray(inputRows) ? inputRows : [];
    for (let index = 0; index < rowList.length; index += 1) {
      yield;
      const row = rowList[index];
      const parts = missingRowParts(row);
      if (!parts) continue;
      const identity = occurrenceIdentity(row, file, index);
      missing.set(identity, { identity, file: physicalFilePath(row) || safeRelative(row.__file) || physicalFilePath(file),
        fileId: valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file),
        id: valueOf(row, ['id', 'stringId', 'string_id', 'rowId']) ?? '',
        rowIndex: valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence']) ?? index,
        key: String(row.key ?? ''), original: rowSource(row), ...parts });
    }
    const entries = [];
    const consumed = new Set();
    let sentenceCount = 0;
    for (const { source, members, completed } of publicationProjections(rebuilt, sentences)) {
      yield;
      const ownedMissing = members.map(row => occurrenceIdentity(row, file, undefined))
        .filter(identity => missing.has(identity) && !consumed.has(identity));
      if (!ownedMissing.length) continue;
      sentenceCount += 1;
      if (source && !completed) {
        // A wholly untranslated sentence is listed once, with every missing
        // physical row retained in the separate statistics manifest.
        entries.push(source);
        ownedMissing.forEach(identity => consumed.add(identity));
      } else {
        for (const identity of ownedMissing) {
          entries.push(...missing.get(identity).fragments);
          consumed.add(identity);
        }
      }
    }
    for (const [identity, row] of missing) {
      yield;
      if (!consumed.has(identity)) entries.push(...row.fragments);
    }
    return { entries, missingRows: [...missing.values()], sentenceCount };
  }

  function pairText(pair) {
    return pair[0] === pair[1] ? pair[0] : pair[0] + '\n' + pair[1];
  }

  function* unresolvedRows(file, rebuilt) {
    const result = [];
    for (const sentence of Array.isArray(rebuilt) ? rebuilt : []) {
      yield;
      if (sentence?.fallbackStatus !== 'unresolved-template') continue;
      const members = ownedRows(sentence);
      const row = members.length ? members[0] : Array.isArray(sentence?.consumedRows) ? null : sentence.row;
      if (!row) continue;
      const ownerId = valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file);
      const id = valueOf(row, ['id', 'stringId', 'string_id', 'rowId']) ?? null;
      const rowIndex = valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index', 'occurrence']) ?? null;
      // API row/file ids prove physical identity across path aliases. Without
      // an id, use its physical occurrence; locator-less rows only deduplicate
      // when they are the same object, never merely the same text or key.
      const identity = id !== null ? compositeKey('id', ownerId, id)
        : rowIndex !== null ? compositeKey('occurrence', ownerId, rowIndex) : row;
      result.push({ identity, file: physicalFilePath(row) || safeRelative(row.__file) || physicalFilePath(file),
        fileId: ownerId, id, rowIndex, key: String(row.key ?? '') });
    }
    return result;
  }

  function* unresolvedAuthorRows(file, rebuilt, inputRows) {
    const result = [];
    let inputByKey = null;
    for (const sentence of authorIssueCandidates(rebuilt)) {
      yield;
      const issues = sentence?.authorTargetIssues || sentence?.unresolved_author_targets;
      if (!Array.isArray(issues) || !issues.length) continue;
      const members = ownedRows(sentence);
      for (const issue of issues) {
        yield;
        const target = issue?.translation;
        if (typeof target !== 'string' || !target.length
          || (!target.trim() && issue.sourceScopeViolation !== true)
          || typeof issue.key !== 'string' || !issue.key) continue;
        const issueIndex = valueOf(issue, ['row_index', 'rowIndex']);
        const issueOriginal = valueOf(issue, ['original', 'source']);
        const issueId = valueOf(issue, ['id', 'row_id', 'rowId']);
        const issueFileId = valueOf(issue, ['file_id', 'fileId', '__fileId']);
        const matches = members.filter(row => row.key === issue.key && valueOf(row, ['translation', 'translated']) === target
          && (issueOriginal == null || issueOriginal === valueOf(row, ['original', 'source']))
          && (issueId == null || String(issueId) === String(valueOf(row, ['id', 'stringId', 'string_id', 'rowId'])))
          && (issueFileId == null || String(issueFileId) === String(valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file)))
          && (issueIndex == null || issueIndex === valueOf(row, ['__rowIndex', 'rowIndex', 'row_index'])));
        if (matches.length !== 1) continue;
        const member = matches[0], memberId = valueOf(member, ['id', 'stringId', 'string_id', 'rowId']);
        const memberFileId = valueOf(member, ['__fileId', 'fileId', 'file_id']);
        const memberIndex = valueOf(member, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index']);
        // Revalidate against the export's actual input, not a stale or foreign
        // sentence object. Equal keys/text alone never resolve duplicate rows.
        if (!inputByKey) {
          inputByKey = new Map();
          const rows = Array.isArray(inputRows) ? inputRows : [];
          for (let index = 0; index < rows.length; index += 1) {
            yield;
            const row = rows[index];
            if (!inputByKey.has(row.key)) inputByKey.set(row.key, []);
            inputByKey.get(row.key).push({ row, index });
          }
        }
        const physical = (inputByKey.get(member.key) || []).filter(({ row, index }) =>
          row.key === member.key && valueOf(row, ['original', 'source']) === valueOf(member, ['original', 'source'])
          && valueOf(row, ['translation', 'translated']) === target
          && (memberId == null || String(valueOf(row, ['id', 'stringId', 'string_id', 'rowId'])) === String(memberId))
          && String(valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file)) === String(memberFileId ?? fileId(file))
          && (memberIndex == null || memberIndex === (valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index']) ?? index)));
        if (physical.length !== 1) continue;
        const { row, index } = physical[0];
        result.push({ identity: occurrenceIdentity(row, file, index),
          file: physicalFilePath(row) || safeRelative(row.__file) || physicalFilePath(file),
          fileId: valueOf(row, ['__fileId', 'fileId', 'file_id']) ?? fileId(file),
          id: valueOf(row, ['id', 'stringId', 'string_id', 'rowId']) ?? null,
          rowIndex: valueOf(row, ['__physicalRowIndex', 'rowIndex', '__rowIndex', 'row_index']) ?? index,
          key: row.key, original: valueOf(row, ['original', 'source']) || '', translation: target, stage: row.stage,
          missingTokens: [...(issue.missingTokens || issue.missing_tokens || [])], reason: issue.reason || 'source-proof-required' });
      }
    }
    return result;
  }

  function* authorIssueCandidates(rebuilt) {
    if (!Array.isArray(rebuilt)) return;
    yield* rebuilt;
    yield* rebuilt.authorDiagnostics || [];
  }

  function authorAppendix(records) {
    if (!records.length) return '';
    const lines = ['', '未闭合作者译文（只读，不可直接写回）'];
    for (const row of records) {
      lines.push(`key=${oneLine(row.key)}\trow_index=${row.rowIndex}\tstage=${row.stage}\treason=${oneLine(row.reason)}\tmissing_tokens=${row.missingTokens.join(',')}`,
        '原始骨架：' + oneLine(row.original), '作者译文：' + row.translation);
    }
    return lines.join('\n') + '\n';
  }

  function* artifactSteps(file, rebuilt, sentences, inputRows, options) {
    const path = filePath(file);
    const pairs = yield* pairSteps(rebuilt, sentences);
    const records = [];
    if (options.aipe) {
      for (const sentence of rebuilt) {
        if (sentence.row?.id && sentence.kind !== 'fallback') {
          records.push(options.aipe.record(sentence, options.projectId, fileId(file)));
        }
        yield;
      }
    }
    const authorTargets = yield* unresolvedAuthorRows(file, rebuilt, inputRows);
    const untranslated = options.exportUntranslatedParts
      ? yield* untranslatedProjection(file, rebuilt, inputRows, sentences) : null;
    const unresolved = yield* unresolvedRows(file, rebuilt);
    return pairs.length || untranslated?.missingRows.length || unresolved.length || authorTargets.length
      ? { sourcePath: path, path: reviewPath(path), pairs, records, untranslated, unresolved, authorTargets } : null;
  }

  async function artifactFrom(file, rebuilt, sentences, inputRows, options = {}) {
    const steps = artifactSteps(file, rebuilt, sentences, inputRows, options);
    const clock = () => root?.performance?.now?.() ?? Date.now();
    const budget = boundedInteger(options.timeBudgetMs, DEFAULT_TIME_BUDGET_MS, 1, 12);
    const checkCancelled = () => {
      checkAbort(options.signal);
      if (typeof options.isCancelled === 'function' && options.isCancelled()) throw abortError();
    };
    checkCancelled();
    let started = clock(), step;
    while (!(step = steps.next()).done) {
      if (clock() - started < budget) continue;
      checkCancelled();
      // A Promise-only yield stays in the same browser task and cannot paint.
      await new Promise(resolve => setTimeout(resolve, 0));
      checkCancelled();
      started = clock();
    }
    checkCancelled();
    return step.value;
  }

  function assembleExport(materialized, failures = [], options = {}) {
    const merged = new Map();
    const records = [];
    const unresolvedByIdentity = new Map();
    const authorsByIdentity = new Map();
    for (const item of Array.isArray(materialized) ? materialized : []) {
      if (!item) continue;
      for (const row of item.unresolved || []) if (!unresolvedByIdentity.has(row.identity)) unresolvedByIdentity.set(row.identity, row);
      for (const row of item.authorTargets || []) authorsByIdentity.set(row.identity + '\t' + row.reason, row);
      if (!merged.has(item.sourcePath)) merged.set(item.sourcePath, { ...item, pairs: [], authorTargets: [], authorTargetIdentities: new Set(), untranslated: { entries: [], missingRows: [], sentenceCount: 0 } });
      const output = merged.get(item.sourcePath);
      output.pairs.push(...item.pairs);
      if (options.aipe) records.push(...item.records);
      for (const row of item.authorTargets || []) {
        const identity = row.identity + '\t' + row.reason;
        if (!output.authorTargetIdentities.has(identity)) {
          output.authorTargetIdentities.add(identity);
          output.authorTargets.push(row);
        }
      }
      if (item.untranslated) {
        output.untranslated.entries.push(...item.untranslated.entries);
        output.untranslated.missingRows.push(...item.untranslated.missingRows);
        output.untranslated.sentenceCount += item.untranslated.sentenceCount;
      }
    }
    const artifacts = [...merged.values()].filter(item => item.pairs.length || item.authorTargets.length).map(item => ({
      path: item.path,
      sourcePath: item.sourcePath,
      count: item.pairs.length,
      text: item.pairs.map(pairText).join('\n\n') + '\n' + authorAppendix(item.authorTargets),
    }));
    const count = artifacts.reduce((sum, item) => sum + item.count, 0);
    let index = [`files=${artifacts.length} sentences=${count}`]
      .concat(artifacts.map(item => item.sourcePath + '\t' + item.count)).join('\n') + '\n';
    if (failures.length) {
      index += `failed=${failures.length}\n` + failures.map(failure => (
        `!\t${failure.path}\t${failure.message}`
      )).join('\n') + '\n';
    }
    if (failures.length) index = 'status=PARTIAL\n' + index;
    const unresolvedTemplateManifest = [...unresolvedByIdentity.values()].map(({ identity, ...row }) => row);
    const unresolvedTemplates = unresolvedTemplateManifest.length;
    if (unresolvedTemplates) {
      const cell = value => oneLine(String(value ?? '')).replace(/\t/g, '\\t');
      index += 'unresolved_templates=' + unresolvedTemplates + '\n'
        + 'unresolved_file\tfile_id\tid\trow_index\tkey\n'
        + unresolvedTemplateManifest.map(row => [row.file, row.fileId, row.id, row.rowIndex, row.key].map(cell).join('\t')).join('\n') + '\n';
    }
    const unresolvedAuthorTargetManifest = [...authorsByIdentity.values()].map(({ identity, ...row }) => row);
    if (unresolvedAuthorTargetManifest.length) {
      const cell = value => oneLine(String(value ?? '')).replace(/\t/g, '\\t');
      index += 'unresolved_author_targets=' + unresolvedAuthorTargetManifest.length + '\n'
        + 'unresolved_author_file\tfile_id\tid\trow_index\tkey\tstage\treason\tmissing_tokens\n'
        + unresolvedAuthorTargetManifest.map(row => [row.file, row.fileId, row.id, row.rowIndex, row.key, row.stage, row.reason, row.missingTokens.join(',')].map(cell).join('\t')).join('\n') + '\n';
    }
    const result = { files: artifacts.length, outputFiles: artifacts.length, sentences: count, artifacts, index, status: failures.length ? 'PARTIAL' : 'COMPLETE',
      unresolvedTemplates, unresolvedTemplateManifest, unresolvedAuthorTargets: unresolvedAuthorTargetManifest.length, unresolvedAuthorTargetManifest };
    if (options.aipe) result.aipe = { path: TEMPLATE_SEQUENCE_NAME,
      text: [...new Set(records)].join('\n') + '\n' };
    if (options.exportUntranslatedParts) {
      const values = [...merged.values()].filter(item => item.untranslated.missingRows.length || item.authorTargets.length);
      result.untranslatedManifest = values.flatMap(item => item.untranslated.missingRows);
      result.untranslatedRows = result.untranslatedManifest.length;
      result.untranslatedBlankRows = result.untranslatedManifest.filter(row => row.reason === 'blank').length;
      result.untranslatedSourceCopyRows = result.untranslatedManifest.filter(row => row.reason === 'source-copy').length;
      result.untranslatedSentences = values.reduce((sum, item) => sum + item.untranslated.sentenceCount, 0);
      result.untranslatedFiles = values.length;
      result.untranslatedArtifacts = values.map(item => ({
        path: UNTRANSLATED_DIRECTORY + '/' + item.path, sourcePath: item.sourcePath,
        count: item.untranslated.entries.length, rows: item.untranslated.missingRows.length,
        text: item.untranslated.entries.join('\n\n') + '\n' + authorAppendix(item.authorTargets),
      }));
      const cell = value => oneLine(String(value ?? '')).replace(/\t/g, '\\t');
      result.untranslatedIndex = [
        'status=' + result.status,
        'files=' + result.untranslatedFiles + ' rows=' + result.untranslatedRows + ' sentences=' + result.untranslatedSentences
          + ' blank_rows=' + result.untranslatedBlankRows + ' source_copy_rows=' + result.untranslatedSourceCopyRows,
        'file\tfile_id\tid\trow_index\tkey\treason\toriginal\tmissing_parts',
        ...result.untranslatedManifest.map(row => [row.file, row.fileId, row.id, row.rowIndex, row.key, row.reason, row.original, JSON.stringify(row.fragments)].map(cell).join('\t')),
      ].join('\n') + '\n';
    }
    return result;
  }

  async function buildExport(files, rowsById, sentences, options = {}) {
    if (!sentences || typeof sentences.rebuildFile !== 'function') throw new TypeError('shared sentence reconstruction is unavailable');
    if (typeof sentences.completeSentenceView !== 'function') throw new TypeError('shared complete-sentence view is unavailable');
    const materialized = [];
    const inputFiles = (Array.isArray(files) ? files : []).filter(file => fileId(file) != null && filePath(file));
    const groups = readingGroups(inputFiles);
    let completed = 0;
    for (const group of groups) {
      checkAbort(options.signal);
      for (const entry of group.entries) {
        const id = fileId(entry.file);
        const rows = rowsById instanceof Map ? rowsById.get(id) : rowsById?.[id];
        group.parts.set(entry.index, requireRows(rows));
      }
      const rows = reconstructionRows(group);
      group.parts.clear();
      const rebuilt = sentences.rebuildFile(rows, { path: group.sharded ? '' : physicalFilePath(group.file) });
      materialized.push(await artifactFrom(group.file, rebuilt, sentences, rows, options));
      completed += group.entries.length;
      options.onProgress?.({ phase: 'rebuild', current: completed, total: inputFiles.length, file: filePath(group.file), message: `正在重建 ${completed}/${inputFiles.length}` });
      if (options.yieldControl) await options.yieldControl();
    }
    checkAbort(options.signal);
    return assembleExport(materialized, [], options);
  }

  function abortError() {
    try { return new DOMException('Export cancelled', 'AbortError'); }
    catch (_) { const error = new Error('Export cancelled'); error.name = 'AbortError'; return error; }
  }

  function checkAbort(signal) {
    if (signal && signal.aborted) throw abortError();
  }

  function validateOutputPaths(outputs) {
    const files = new Map();
    const conflict = (left, right) => {
      const error = new Error('输出路径冲突：' + left.path + ' 与 ' + right.path);
      error.name = 'ExportPathConflictError';
      throw error;
    };
    for (const output of outputs) {
      const relative = safeRelative(output.path);
      if (!relative) throw new Error('输出路径无效：' + output.path);
      const key = relative.toLowerCase();
      if (files.has(key)) conflict(files.get(key), output);
      files.set(key, output);
    }
    // Every output is a file. Its ancestors must remain directories, including
    // the two completion indexes and optional untranslated subtree. Validate
    // the entire set before asking for any directory or writable file handle.
    for (const [key, output] of files) {
      const parts = key.split('/');
      for (let length = 1; length < parts.length; length += 1) {
        const ancestor = files.get(parts.slice(0, length).join('/'));
        if (ancestor) conflict(ancestor, output);
      }
    }
  }

  async function writeFile(directory, path, text, signal) {
    const parts = path.split('/');
    const name = parts.pop();
    let current = directory;
    for (const part of parts) {
      checkAbort(signal);
      current = await current.getDirectoryHandle(part, { create: true });
    }
    const handle = await current.getFileHandle(name, { create: true });
    const writable = await handle.createWritable();
    try { checkAbort(signal); await writable.write(text); checkAbort(signal); await writable.close(); checkAbort(signal); }
    catch (error) { await writable.abort?.(); throw error; }
  }

  function untranslatedAggregateText(result) {
    const sections = (result.untranslatedArtifacts || []).map(item => '# ' + item.sourcePath + '\n\n' + item.text);
    sections.push('# 未翻译词条统计\n\n' + (result.untranslatedIndex || 'files=0 rows=0 sentences=0\n'));
    return sections.join('\n') + '\n';
  }

  function aggregateText(result) {
    const sections = result.artifacts.map(item => `===== ${item.path} =====\n${item.text}`);
    return result.index.trimEnd() + '\n\n' + sections.join('\n');
  }

  function createDownloadLink(documentLike, windowLike, name, text, container) {
    if (!documentLike || !windowLike?.Blob || !windowLike.URL?.createObjectURL) throw new Error('browser download is unavailable');
    const url = windowLike.URL.createObjectURL(new windowLike.Blob([text], { type: 'text/plain;charset=utf-8' }));
    const anchor = documentLike.createElement('a');
    anchor.href = url;
    anchor.download = name;
    anchor.textContent = '点击下载汇总 TXT';
    anchor.className = 'btn btn-primary btn-sm';
    anchor.dataset.reviewExportDownload = 'true';
    (container || documentLike.body).appendChild(anchor);
    anchor.addEventListener?.('click', () => {
      const later = windowLike.setTimeout || setTimeout;
      later(() => windowLike.URL.revokeObjectURL?.(url), 60000);
    }, { once: true });
    return anchor;
  }

  function browserDownload(name, text) {
    return createDownloadLink(root.document, root, name, text);
  }

  function exportDirectoryName(now = new Date()) {
    const stamp = now.toISOString().replace(/[-:]/g, '').replace('T', '-');
    let nonce = '';
    try { nonce = root?.crypto?.randomUUID?.().replace(/-/g, '').slice(0, 12).toLowerCase() || ''; }
    catch (_) { /* Older browser contexts use the local random fallback. */ }
    if (!nonce) nonce = Math.random().toString(36).slice(2, 14).padEnd(12, '0');
    // The counter also distinguishes identical clocks/random values inside
    // one script instance; the nonce separates independent instances.
    return 'Sorcery-ParaTranz-review-' + stamp + '-' + nonce + '-' + (++directorySequence).toString(36);
  }

  function boundedInteger(value, fallback, minimum, maximum) {
    const number = Number(value);
    return Number.isInteger(number) ? Math.max(minimum, Math.min(maximum, number)) : fallback;
  }

  function failureOf(index, file, error) {
    return {
      index,
      id: fileId(file),
      path: filePath(file),
      message: String(error?.message || error || 'unknown error'),
    };
  }

  async function exportAll(options = {}) {
    const api = options.api;
    const sentences = options.sentences;
    const signal = options.signal;
    const progress = typeof options.onProgress === 'function' ? options.onProgress : () => {};
    if (!api || typeof api.files !== 'function' || typeof api.fileStrings !== 'function') throw new TypeError('ParaTranz API is unavailable');
    if (!api.token) throw new Error('请先保存 ParaTranz Token');
    if (!sentences || typeof sentences.rebuildFileAsync !== 'function') throw new TypeError('shared asynchronous sentence reconstruction is unavailable');
    if (typeof sentences.completeSentenceView !== 'function') throw new TypeError('shared complete-sentence view is unavailable');
    checkAbort(signal);
    progress({ phase: 'files', current: 0, total: 0, message: '正在读取文件列表…' });
    options = { ...options, projectId: options.projectId ?? api.projectId };
    const files = await api.files(options.projectId);
    if (!Array.isArray(files)) throw new TypeError('无法读取文件列表：响应不是数组');
    const validFiles = files.filter(file => fileId(file) != null && filePath(file));
    checkAbort(signal);
    const groups = readingGroups(validFiles);
    const groupsByIndex = new Map(groups.flatMap(group => group.entries.map(entry => [entry.index, group])));
    const artifactsByIndex = new Array(validFiles.length);
    const failures = [];
    const concurrency = Math.min(validFiles.length || 1, boundedInteger(options.concurrency, DEFAULT_CONCURRENCY, 1, 16));
    const timeBudgetMs = boundedInteger(options.timeBudgetMs, DEFAULT_TIME_BUDGET_MS, 1, 12);
    let nextIndex = 0;
    let completed = 0;
    let fetched = 0;
    let stopped = false;
    const onAbort = () => { stopped = true; };
    signal?.addEventListener?.('abort', onAbort, { once: true });
    const worker = async () => {
      while (!stopped) {
        checkAbort(signal);
        const index = nextIndex;
        nextIndex += 1;
        if (index >= validFiles.length) return;
        const file = validFiles[index];
        const path = filePath(file);
        const group = groupsByIndex.get(index);
        let rows = null;
        let settled = false;
        try {
          progress({ phase: 'fetch', current: completed, total: validFiles.length, file: path, message: `正在读取 ${index + 1}/${validFiles.length}：${path}` });
          rows = requireRows(await api.fileStrings(fileId(file), { signal }));
          if (stopped) return;
          checkAbort(signal);
          fetched += 1;
          if (!group.failed) group.parts.set(index, rows);
          group.remaining -= 1;
          settled = true;
          if (!group.remaining && !group.failed) {
            progress({ phase: 'rebuild', current: completed, total: validFiles.length, file: path, message: `正在重建：${path}` });
            const inputRows = reconstructionRows(group);
            group.parts.clear();
            await root.SorceryParaTranz?.topology?.ensureForRows?.(inputRows, path, { signal });
            checkAbort(signal);
            const rebuilt = await sentences.rebuildFileAsync(inputRows, {
              // A grouped part set must not be filtered down to one physical
              // filename. Every clone still carries its exact physical target.
              file: group.sharded ? '' : physicalFilePath(file),
              timeBudgetMs,
              isCancelled: () => stopped || !!signal?.aborted,
            });
            if (stopped) return;
            checkAbort(signal);
            artifactsByIndex[group.index] = await artifactFrom(group.file, rebuilt, sentences, inputRows,
              { ...options, timeBudgetMs, isCancelled: () => stopped || !!signal?.aborted });
          }
        } catch (error) {
          if (error?.name === 'AbortError' || signal?.aborted) {
            stopped = true;
            throw error?.name === 'AbortError' ? error : abortError();
          }
          if (!settled) group.remaining -= 1;
          group.failed = true;
          group.parts.clear();
          const failure = failureOf(index, file, error);
          failures.push(failure);
          progress({ phase: 'error', current: completed, total: validFiles.length, file: path, error: failure, message: `读取失败：${path}：${failure.message}` });
        } finally {
          rows = null;
          completed += 1;
          if (!stopped) progress({ phase: 'file', current: completed, total: validFiles.length, file: path, message: `已处理 ${completed}/${validFiles.length}` });
        }
      }
    };
    try {
      await Promise.all(Array.from({ length: concurrency }, () => worker()));
    } finally {
      signal?.removeEventListener?.('abort', onAbort);
    }
    checkAbort(signal);
    failures.sort((left, right) => left.index - right.index);
    const result = assembleExport(artifactsByIndex, failures, options);
    result.inventoryFiles = Array.isArray(files) ? files.length : 0;
    result.validFiles = validFiles.length;
    result.fetchedFiles = fetched;
    result.failedFiles = failures.length;
    result.failures = failures;
    checkAbort(signal);
    if (failures.length && !result.artifacts.length) {
      const error = new Error(`PARTIAL：导出不完整，${failures.length} 个失败，没有可发布文件`);
      error.result = result;
      throw error;
    }
    if (options.directoryHandle) {
      const outputs = result.artifacts.concat(result.aipe || [], result.untranslatedArtifacts || [],
        result.untranslatedIndex ? [{ path: UNTRANSLATED_DIRECTORY + '/index.txt', text: result.untranslatedIndex }] : [],
        [{ path: 'index.txt', text: result.index }]);
      validateOutputPaths(outputs);
      const directoryName = options.outputDirectoryName || exportDirectoryName(options.now);
      const outputDirectory = typeof options.directoryHandle.getDirectoryHandle === 'function'
        ? await options.directoryHandle.getDirectoryHandle(directoryName, { create: true })
        : options.directoryHandle;
      for (let index = 0; index < outputs.length; index += 1) {
        checkAbort(signal);
        progress({ phase: 'write', current: index, total: outputs.length, file: outputs[index].path, message: `正在写入 ${index + 1}/${outputs.length}` });
        await writeFile(outputDirectory, outputs[index].path, outputs[index].text, signal);
      }
      progress({ phase: 'done', current: validFiles.length, total: validFiles.length, message: `${failures.length ? 'PARTIAL：导出不完整' : '完成'}：${result.files} 个文件，${result.sentences} 条完整句${failures.length ? `，${failures.length} 个失败` : ''}` });
      return { ...result, mode: 'directory', directoryName };
    }
    const download = options.download || browserDownload;
    if (result.aipe) await download(result.aipe.path, result.aipe.text);
    await download(failures.length ? AGGREGATE_NAME.replace(/\.txt$/, '-PARTIAL.txt') : AGGREGATE_NAME, aggregateText(result));
    checkAbort(signal);
    if (options.exportUntranslatedParts) {
      await download(failures.length ? UNTRANSLATED_NAME.replace(/\.txt$/, '-PARTIAL.txt') : UNTRANSLATED_NAME, untranslatedAggregateText(result));
      checkAbort(signal);
    }
    progress({ phase: 'done', current: validFiles.length, total: validFiles.length, message: `${failures.length ? 'PARTIAL：导出不完整' : '完成'}：已下载 ${result.sentences} 条完整句${failures.length ? `，${failures.length} 个失败` : ''}` });
    return { ...result, mode: 'download' };
  }

  return { AGGREGATE_NAME, TEMPLATE_SEQUENCE_NAME, UNTRANSLATED_NAME, UNTRANSLATED_DIRECTORY, DEFAULT_CONCURRENCY, DEFAULT_TIME_BUDGET_MS, safeRelative, physicalFilePath, filePath, reviewPath, pairsOf, buildExport, aggregateText, untranslatedAggregateText, createDownloadLink, exportDirectoryName, exportAll };
});

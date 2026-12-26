import assert from 'node:assert/strict';
import { existsSync, readFileSync, readdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import test from 'node:test';
import routes from '../userscript/25-routes.js';
import sentences from '../userscript/30-sentences.js';
import flow from '../userscript/40-flow.js';
import owner from '../userscript/49-owner.js';

// SFH_H_CORPUS_ROOT points to an extracted utf8/模版句 directory.
const override = process.env.SFH_H_CORPUS_ROOT;
const corpus = override ? path.resolve(override) : fileURLToPath(new URL('../../utf8/模版句/', import.meta.url));
const shardName = /^(.+)\.__ptpart-(\d+)-of-(\d+)\.json$/i;
const templateSuffix = /\.__((?:body_|postpositive_)?template)__$/;
const isTemplate = row => sentences.isTemplateRow(row);
const tokensIn = value => value.match(/⟦[^⟧]+⟧/g) || [];
const deletionSpace = /^[\t-\r \u0085\u00a0\u1680\u2000-\u200a\u2028\u2029\u202f\u205f\u3000]*$/;
const han = /\p{Script=Han}/u;
const contextOf = row => row.context || '';
const stageOf = row => row.stage ?? 0;
const entities = new Map([['&amp;', '&'], ['&lt;', '<'], ['&gt;', '>'], ['&quot;', '"'], ['&#39;', "'"]]);
const aliases = new Map([['else', 'otherwise'], ['cyc', 'cycle'], ['seq', 'sequence'], ['rnd', 'random']]);
const clean = value => value.replace(/&(?:amp|lt|gt|quot|#39);/g, entity => entities.get(entity)).trim();
const alias = part => aliases.get(part) || part;
const slotLabels = row => [...contextOf(row).matchAll(/^\s*所属槽位[ \t]*[:：][ \t]*(.*)$/gm)].flatMap(match => tokensIn(match[1]));

function add(map, key, value) {
  if (!map.has(key)) map.set(key, []);
  map.get(key).push(value);
}

function openCorpus() {
  const physical = readdirSync(corpus, { recursive: true, withFileTypes: true })
    .filter(entry => entry.isFile() && entry.name.toLowerCase().endsWith('.json'))
    .map(entry => path.relative(corpus, path.join(entry.parentPath, entry.name)).split(path.sep).join('/')).sort();
  const logical = new Map();
  let nextRow = 0;
  physical.forEach((name, index) => {
    const match = shardName.exec(name);
    const route = match ? `${match[1]}.json` : name;
    const rows = JSON.parse(readFileSync(path.join(corpus, name), 'utf8').replace(/^\uFEFF/, ''));
    assert.ok(Array.isArray(rows), name);
    // Match GET /files/<id>/translation: no injected path or occurrence fields.
    add(logical, route, { name, id: index + 1, route, part: Number(match?.[2] || 0),
      total: Number(match?.[3] || 0), rows: rows.map(row => ({ ...row, id: ++nextRow })) });
  });
  const canonical = [];
  const incomplete = [];
  for (const [name, files] of logical) {
    const generations = new Map();
    for (const file of files) add(generations, file.total, file);
    const complete = [...generations].filter(([total, parts]) => total === 0
      ? parts.length === 1 : parts.length === total && new Set(parts.map(part => part.part)).size === total
        && parts.every(part => part.part >= 1 && part.part <= total));
    assert.equal(complete.length, 1, `${name} must have one complete export generation`);
    canonical.push(complete[0][1]);
    for (const [total, parts] of generations) if (total !== complete[0][0]) incomplete.push(parts);
  }
  return { physical, canonical, incomplete };
}

function ownerLabels(row) {
  return [...contextOf(row).matchAll(/^\s*所属模板[ \t]*[:：][ \t]*([^\r\n]+)$/gm)].map(match => match[1].trim());
}

// Read source addresses from the actual export grammar, independent of the
// script's generated compact links and its sentence-selection cache.
function address(row) {
  const body = (row.key.length === 255 && isTemplate(row)
    ? /^s([12])\.((?:stitches|buildingBlocks)\..+?)\.(\d+)-(\d+)(?:\.|$)/
    : /^s([12])\.((?:stitches|buildingBlocks)\..+)\.(\d+)-(\d+)\.root[^.]*\.__body_template__$/).exec(row.key);
  if (body && Number(body[3]) < Number(body[4])) {
    return { scope: body[1], path: body[2].split('.').map(alias), window: [Number(body[3]), Number(body[4])] };
  }
  if (!/\.__template__$/.test(row.key)) return null;
  const parts = row.key.split('.').slice(0, -1);
  const situation = parts.indexOf('situationContent');
  if (situation >= 0) return { scope: parts.slice(0, situation).join('.'), path: parts.slice(situation).map(alias) };
  const namespace = parts.findIndex(part => part === 'buildingBlocks' || part === 'stitches');
  if (/^Sorcery[12]$/.test(parts[0]) && namespace >= 0) {
    return { scope: parts[0].slice(-1), path: parts.slice(namespace).map(alias) };
  }
  return null;
}

function contains(parent, child) {
  if (parent.scope !== child.scope || parent.path.length >= child.path.length
      || !parent.path.every((part, index) => part === child.path[index])) return false;
  if (!parent.window) return true;
  const next = child.path[parent.path.length];
  return /^\d+$/.test(next) && Number(next) >= parent.window[0] && Number(next) < parent.window[1];
}

function skeletonScope(root, member, sourceAddress) {
  const memberPath = member.key.replace(/\[(\d+)\]/g, '.$1').split('.').map(alias);
  const window = sourceAddress?.window;
  let stem = sourceAddress?.path || root.key.replace(templateSuffix, '').split('.').map(alias);
  if (stem[0] === 'buildingBlocks') stem = ['BB', ...stem.slice(1)];
  else if (stem[0] === 'stitches') stem = stem.filter(part => part !== 'stitches' && part !== 'content');
  if (memberPath[0] === 'buildingBlocks') memberPath[0] = 'BB';
  if (sourceAddress?.path.includes('situationContent')) stem = root.key.replace(templateSuffix, '').split('.').map(alias);
  return contains({ scope: '', path: stem, window }, { scope: '', path: memberPath });
}

function sharedCallSlot(root, member, tokens) {
  const block = /^(?:BB\.|buildingBlocks\.)([^.[\]]+)/.exec(member.key)?.[1];
  if (!block) return false;
  return contextOf(root).split(/\r?\n/).some(line => {
    const [token, expression] = line.split(/\s+=\s+/, 2);
    return tokens.includes(token) && expression && (
      [...expression.matchAll(/\{BuildingBlock:([^}]+)\}/g)].some(match => match[1] === block)
      || [...expression.matchAll(/\b([A-Za-z_]\w*)\([^)]*\)/g)].some(match => match[1] === block));
  });
}

// Mutate only the selected API row, then require the visible text to match
// after restoring the text at the marker. Equal text elsewhere is immaterial.
function probeOccurrence(rows, index, row, sentence, target) {
  const marker = `验字标记${row.id}验字标记`;
  const original = row.translation;
  let probe;
  try {
    sentences.patchRowTranslation(index, row, target(marker));
    index.rendered.delete(row);
    probe = sentences.rebuildCurrent(rows, row, { fastIndex: index });
  } finally {
    sentences.patchRowTranslation(index, row, original);
    index.rendered.delete(row);
  }
  if (!sentence || probe?.row?.id !== sentence.row?.id || !probe.rows.some(member => member.id === row.id)) return null;
  const parts = sentences.completeSentenceView(probe).chinese.split(marker);
  return parts.length === 2 ? value => (parts[0] + value + parts[1]).trim() : null;
}

function tokenGaps(template) {
  const tokens = [{ 0: '', index: 0 }, ...template.matchAll(/⟦[^⟧]+⟧/g), { 0: '', index: template.length }];
  return tokens.slice(1).map(({ 0: right, index: end }, n) => {
    const { 0: left, index: offset } = tokens[n];
    const start = offset + left.length;
    return { left, right, gap: template.slice(start, end) };
  });
}

function fixedGapWitness(row, tree) {
  const owners = [...(tree?.views.values() || [])].filter(view => view.fixedRows?.some(member => member.id === row.id));
  if (owners.length !== 1) return null;
  const [view] = owners;
  if (sentences.approvedEmpty(view.row)) return { gap: '', owner: view.row.key };
  const display = view.displayTemplate;
  const sourceGaps = tokenGaps(view.sourceTemplate).filter(item => item.gap.trim() === row.original.trim());
  if (sourceGaps.length !== 1) return null;
  const [{ left, right }] = sourceGaps;
  const targetGaps = tokenGaps(display);
  const matchingGap = targetGaps.find(item => item.left === left && item.right === right);
  if (matchingGap && deletionSpace.test(matchingGap.gap)) {
    return { left, right, gap: matchingGap.gap, owner: view.row.key };
  }
  if (!view.targetTemplate) return null;
  const original = clean(row.original);
  if (matchingGap && clean(matchingGap.gap) === original
      && /(?:^|\/)FightScenes\//i.test(row.logicalRoute)) {
    return { owner: view.row.key, residual: matchingGap.gap };
  }
  if (original && !targetGaps.some(item => clean(item.gap).includes(original))) {
    return { left, right, gap: matchingGap?.gap ?? '', owner: view.row.key };
  }
  return null;
}

const runtimeReferences = /\{BuildingBlock:[^{}]+\}|\b[A-Za-z_]\w*\((?:…|\.\.\.)?\)|\[(?:The monster(?:'s)?|MONSTER TEXT|PLAYER TEXT)\]|〔动态片段〕/gi;
const hasChinese = value => han.test((value || '').replace(/⟦[^⟧]+⟧/g, '').replace(runtimeReferences, ''));

const tally = () => ({ total: 0, passed: 0, failures: {} });
function record(bucket, reason, sample) {
  bucket.total += 1;
  if (!reason) { bucket.passed += 1; return; }
  bucket.failures[reason] ??= { count: 0, examples: [] };
  const entry = bucket.failures[reason];
  entry.count += 1;
  if (entry.examples.length < 4) entry.examples.push(sample);
}

const metrics = () => ({ owner: tally(), ownerQualified: tally(), ownerQualifiedRoute: tally(),
  englishFlow: tally(), chineseFlow: tally(),
  ownerSkeleton: tally(), ownerNoInventory: tally(),
  ownerPlainFiles: tally(), ownerShards: tally(), ownerResolvable: tally(), ownerRows: tally(), ownerVisible: tally(),
  nested: tally(), nestedIndex: tally(), parentToChild: tally(), childToParent: tally(), nestedAncestors: 0,
  dynamicContext: tally(), dynamicAuthored: tally(), dynamicUntranslated: tally(), dynamicUntranslatedRows: [],
  dynamicOtherTargets: tally(), dynamicSlots: tally(), empty: tally(), emptyStage9: tally(),
  emptyBranches: tally(), emptyApprovalStages: tally(), emptyFixedGaps: [], retainedFightEnglish: [],
  pureTokens: tally(), pureTokenOrder: tally(), pureTokensWithChineseEvidence: tally(),
  pureTokenChineseVisible: tally(), pureTokenOutcomes: {},
  pureTokensWithoutDirectChineseEvidence: 0, pureTokensDisabled: 0, emptyByStage: {} });

function templateTree(sentence) {
  const edges = new Set();
  const views = new Map();
  const visit = view => {
    if (!view?.row || views.has(view.row.id)) return;
    views.set(view.row.id, view);
    for (const slot of view.slotBindings || []) for (const child of slot.childBodies || []) {
      edges.add(`${view.row?.id}/${child.id}`);
      visit(slot.childBindings?.get(child) || slot.childViews?.find(item => item.row.id === child.id));
    }
  };
  visit(sentence);
  return { edges, views };
}

function inspectRows(rows, logicalRoute, stats, allSkeletons, options = {}) {
  const index = sentences.buildFastIndex(rows);
  const templates = rows.filter(isTemplate);
  const byKey = new Map();
  const bySkeleton = new Map();
  const addresses = new Map();
  const byAddress = new Map();
  for (const row of templates) {
    add(byKey, row.key, row);
    add(bySkeleton, clean(row.original), row);
    const anchor = address(row);
    if (!anchor) continue;
    addresses.set(row, anchor);
    add(byAddress, JSON.stringify([anchor.scope, ...anchor.path]), row);
  }

  const expectedMembers = new Map();
  const expectedOwners = new Map();
  for (const row of rows) {
    const labels = ownerLabels(row);
    if (!labels.length) continue;
    let misses = 0;
    const observed = index.exactCompactOwners.get(row) || new Set();
    for (const label of labels) {
      // Older exports append ::original to the key. The logical route is
      // the first field for both formats, regardless of the shard generation.
      const [routeField, keyField, ...originalFields] = label.split('::');
      const qualified = keyField !== undefined;
      const taggedRoute = qualified ? routeField.replaceAll('\\', '/').toLowerCase() : '';
      const taggedOriginal = originalFields.length ? clean(originalFields.join('::')) : null;
      const candidates = (byKey.get(qualified ? keyField.trim() : label) || [])
        .filter(root => taggedOriginal === null || clean(root.original) === taggedOriginal);
      const skeleton = clean(label);
      const localSkeletons = qualified ? [] : bySkeleton.get(skeleton) || [];
      const slots = slotLabels(row);
      const matches = candidates.length || qualified ? candidates : localSkeletons
        .filter(root => slots.some(token => tokensIn(root.original).includes(token)) && skeletonScope(root, row, addresses.get(root)));
      const usable = matches.filter(root => root.id !== row.id);
      const file = logicalRoute.toLowerCase();
      const foreign = qualified && file !== taggedRoute && !file.endsWith(`/${taggedRoute}`);
      const reason = foreign ? 'foreign-route'
        : usable.length > 1 ? 'ambiguous-input-owner'
          : !usable.length ? localSkeletons.some(root => sharedCallSlot(root, row, slots)) ? 'shared-call-slot'
            : localSkeletons.length ? 'local-skeleton-without-occurrence-proof'
            : !qualified && allSkeletons.has(skeleton) ? 'skeleton-in-another-route' : 'missing-input-owner'
            : !observed.has(usable[0]) ? 'index-missed-owner' : '';
      const sample = { file: logicalRoute, key: row.key, owner: label };
      if (options.noInventory) { record(stats.ownerNoInventory, reason, sample); continue; }
      record(stats.owner, reason, sample);
      if (reason) misses += 1;
      record(qualified ? stats.ownerQualified : stats.ownerSkeleton, reason, sample);
      if (qualified) record(stats.ownerQualifiedRoute, foreign ? 'foreign-route' : '', { ...sample, taggedRoute });
      record(options.sharded ? stats.ownerShards : stats.ownerPlainFiles, reason, sample);
      if (usable.length === 1 && !(qualified && reason === 'foreign-route')) {
        if (!qualified) {
          assert.ok(owner.compactOwnedBy(row, usable[0], [...new Set([...candidates, ...localSkeletons])]),
            `${logicalRoute} ${row.key}: writeback missed ${usable[0].key}`);
        }
        record(stats.ownerResolvable, reason, sample);
        add(expectedMembers, usable[0], row);
        add(expectedOwners, row, usable[0]);
      }
    }
    if (!options.noInventory) record(stats.ownerRows, misses ? 'one-or-more-claims-missed' : '', { file: logicalRoute, key: row.key });
  }
  if (options.noInventory) return;

  const rebuilt = new Map();
  const current = row => {
    if (!rebuilt.has(row)) {
      // An earlier click can cache an enclosing sentence for this row. Each
      // measured click has to resolve independently in its own direction.
      index.rendered.delete(row);
      rebuilt.set(row, sentences.rebuildCurrent(rows, row, { fastIndex: index }));
    }
    return rebuilt.get(row);
  };
  const treeCache = new WeakMap();
  const treeFor = sentence => {
    if (!sentence) return null;
    if (!treeCache.has(sentence)) treeCache.set(sentence, templateTree(sentence));
    return treeCache.get(sentence);
  };
  for (const [child, childAddress] of addresses) {
    let closest = [];
    for (let length = childAddress.path.length - 1; length > 0; length--) {
      const sameDepth = (byAddress.get(JSON.stringify([childAddress.scope, ...childAddress.path.slice(0, length)])) || [])
        .filter(parent => contains(addresses.get(parent), childAddress));
      if (sameDepth.length && !closest.length) closest = sameDepth;
      stats.nestedAncestors += sameDepth.length;
    }
    if (!closest.length) continue;
    if (closest.length !== 1) {
      record(stats.nested, 'ambiguous-input-parent', { file: logicalRoute, child: child.key, parents: closest.map(parent => parent.key) });
      continue;
    }
    const [parent] = closest;
    const sample = { file: logicalRoute, parent: parent.key, child: child.key };
    const edge = `${parent.id}/${child.id}`;
    const selectedParent = treeFor(current(parent))?.edges.has(edge);
    const selectedChild = treeFor(current(child))?.edges.has(edge);
    record(stats.parentToChild, selectedParent ? '' : 'edge-missing', sample);
    record(stats.childToParent, selectedChild ? '' : 'edge-missing', sample);
    record(stats.nestedIndex, index.compactGroups.has(parent) && index.compactGroups.get(parent) === index.compactGroups.get(child)
      ? '' : 'different-compact-groups', sample);
    record(stats.nested, selectedParent && selectedChild ? '' : !selectedParent && !selectedChild ? 'both-directions-missing'
      : selectedParent ? 'child-to-parent-missing' : 'parent-to-child-missing', sample);
  }

  const checked = new Set();
  for (const root of templates) {
    const sentence = current(root);
    if (!sentence?.slotBindings?.length || checked.has(sentence.row.id)) continue;
    checked.add(sentence.row.id);
    const model = flow.templateCompleteText(sentence);
    const complete = sentences.completeSentenceView(sentence);
    for (const language of ['english', 'chinese']) {
      const rendered = model?.[language]?.trim();
      const expected = complete[language].trim();
      let offset = 0;
      if (rendered !== expected) {
        while (offset < expected.length && expected[offset] === rendered?.[offset]) offset++;
      }
      record(stats[`${language}Flow`], rendered === expected ? '' : 'flow-text-mismatch',
        { file: logicalRoute, key: sentence.row.key, expected: expected.slice(offset, offset + 32),
          rendered: rendered?.slice(offset, offset + 32) });
    }
  }

  const memberCache = new WeakMap();
  for (const [member, owners] of expectedOwners) for (const root of owners) {
    const sentence = current(root);
    if (sentence && !memberCache.has(sentence)) memberCache.set(sentence, new Set(sentence.rows.map(row => row.id)));
    const members = sentence && memberCache.get(sentence);
    record(stats.ownerVisible, members?.has(root.id) && members.has(member.id) ? '' : 'owner-view-missed-member',
      { file: logicalRoute, key: member.key, owner: root.key });
  }

  for (const row of rows) {
    const stage = stageOf(row);
    const target = row.translation;
    const approved = stage > 0 || (stage === 0 && target === ' ');
    const empty = approved && deletionSpace.test(target);
    const context = contextOf(row);
    const dynamic = context.includes('〔动态片段〕');
    const pure = isTemplate(row) && tokensIn(target).length > 0
      && deletionSpace.test(target.replace(/⟦[^⟧]+⟧/g, ''));
    if (pure && stage < 0) stats.pureTokensDisabled += 1;
    const activePure = pure && (approved || (stage === 0 && target.trim() !== row.original.trim()));
    if (!dynamic && !empty && !activePure) continue;
    const sentence = current(row);
    const shown = sentences.completeSentenceView(sentence).chinese;
    const member = sentence?.rows?.some(item => item.id === row.id);
    const sample = { file: logicalRoute, key: row.key, stage };

    if (dynamic) {
      const usesTarget = stage >= 0 && (approved || (target.trim() && target.trim() !== row.original.trim()));
      const authoredChinese = usesTarget && han.test(target.replace(/⟦[^⟧]+⟧/g, ''));
      const ownText = usesTarget ? (empty ? '' : target) : row.original;
      const template = isTemplate(row);
      const probe = member && probeOccurrence(rows, index, row, sentence, marker => template ? marker + target : marker);
      const matchesDisplay = probe && (template
        ? probe('') === shown.trim()
        : [ownText, ownText.trim()].some(value => probe(value) === shown.trim()));
      const reason = !member ? 'active-row-absent' : !probe ? 'occurrence-not-visible'
        : !matchesDisplay ? usesTarget ? 'authored-target-missing' : 'source-branch-missing' : '';
      record(stats.dynamicContext, reason, sample);
      record(authoredChinese ? stats.dynamicAuthored : usesTarget ? stats.dynamicOtherTargets : stats.dynamicUntranslated,
        reason, sample);
      if (!usesTarget) stats.dynamicUntranslatedRows.push({ ...sample, source: row.original, result: reason || 'source-branch-visible' });
      for (const match of context.matchAll(/^\s*(⟦[^⟧]+⟧)[ \t]*=[ \t]*〔动态片段〕[ \t]*\r?$/gm)) {
        const actual = (sentences.parseRowContext(row).slots || []).find(slot => slot.token === match[1]);
        record(stats.dynamicSlots, actual?.dynamicPlaceholder ? '' : 'placeholder-not-parsed', { ...sample, token: match[1] });
      }
    }
    if (empty) {
      const bucket = stats.emptyByStage[stage] ??= tally();
      const branch = sentence?.row?.id !== row.id;
      const probe = member && branch && probeOccurrence(rows, index, row, sentence, marker => marker);
      const gap = member && branch && !probe && fixedGapWitness(row, treeFor(sentence));
      if (gap?.residual) {
        const preview = sentences.completeSentenceView(sentence);
        assert.ok(preview.chinese.includes(gap.residual), gap.owner);
        assert.equal(preview.warning?.reason, 'untranslated_fight_english', gap.owner);
        stats.retainedFightEnglish.push({ ...sample, ...gap });
        continue;
      }
      if (gap) stats.emptyFixedGaps.push({ ...sample, ...gap, shown });
      const reason = !member ? 'active-row-absent' : !branch ? shown === '' ? '' : 'nonempty-target'
        : gap ? '' : !probe ? 'occurrence-not-visible' : probe('') === shown.trim() ? ''
          : [row.original, row.original.trim()].some(value => probe(value) === shown.trim())
            ? 'source-retained-at-occurrence' : 'deletion-not-proven';
      record(stats.empty, reason, sample);
      record(bucket, reason, sample);
      record(stage === 9 ? stats.emptyStage9 : stats.emptyApprovalStages, reason, sample);
      if (branch) record(stats.emptyBranches, reason, sample);
    }
    if (activePure) {
      const expected = new Set(tokensIn(row.original));
      const order = tokensIn(target);
      const available = (expectedMembers.get(row) || []).filter(memberRow => stageOf(memberRow) >= 0 && hasChinese(memberRow.translation)
        && slotLabels(memberRow).some(token => order.includes(token)));
      const valid = order.length === new Set(order).size && order.every(token => expected.has(token))
        && (approved || order.length === expected.size);
      if (!available.length) stats.pureTokensWithoutDirectChineseEvidence += 1;
      const view = treeFor(sentence)?.views.get(row.id);
      const expanded = view === sentence ? shown : view?.chineseComplete?.trim();
      const visible = view && (view === sentence || (expanded && shown.includes(expanded)));
      const bindings = (view?.slotBindings || []).filter(binding => order.includes(binding.token));
      const authoredLeafVisible = bindings.some(binding =>
        available.some(item => binding.rows.some(candidate => candidate.id === item.id)
          && binding.targetExpression?.includes(item.translation.trim())
          && expanded?.includes(item.translation.trim())));
      const runtime = bindings.filter(binding => binding.dynamicPlaceholder
        || binding.sourceExpression?.match(runtimeReferences));
      const runtimeVisible = runtime.length > 0 && runtime.every(binding => {
        const references = binding.sourceExpression?.match(runtimeReferences) || [];
        return expanded?.includes(binding.token) || (references.length && references.every(reference => expanded?.includes(reference)));
      });
      const sourceVisible = bindings.some(binding => {
        const expression = binding.targetExpression?.trim() || binding.sourceExpression?.trim();
        return expression && expanded?.includes(expression);
      });
      const visibleChinese = visible && hasChinese(expanded);
      const reason = !valid ? 'invalid-input-skeleton' : !member ? 'active-row-absent'
        : !visible ? 'template-expansion-not-visible'
          : available.length && !authoredLeafVisible ? 'authored-Chinese-missing'
            : !visibleChinese && bindings.some(binding => hasChinese(binding.targetExpression)) ? 'authored-Chinese-missing'
              : !visibleChinese && runtime.length && !runtimeVisible ? 'runtime-reference-not-visible'
                : !visibleChinese && !runtimeVisible && !sourceVisible ? 'template-expansion-not-visible' : '';
      const outcome = reason || (visibleChinese ? 'Chinese-visible' : runtimeVisible ? 'runtime-reference-visible' : 'no-Chinese-input');
      const used = tokensIn(view?.targetTemplate ?? view?.templateTranslation ?? '');
      record(stats.pureTokenOrder, !valid ? 'invalid-input-skeleton' : !view ? 'template-view-missing'
        : used.join('') !== order.join('') ? 'authored-order-missing' : '', { ...sample, expected: order, shown: used });
      record(stats.pureTokens, reason, sample);
      record(stats.pureTokenChineseVisible, reason || (visibleChinese ? '' : outcome), sample);
      const classified = stats.pureTokenOutcomes[outcome] ??= { ...tally(), examples: [] };
      record(classified, reason, sample);
      if (classified.examples.length < 4) classified.examples.push({ ...sample, shown: expanded });
      if (available.length) record(stats.pureTokensWithChineseEvidence, reason, sample);
    }
  }
}

async function scan(groups, stats, allFiles, allSkeletons) {
  let rowsRead = 0;
  for (const group of groups) {
    const first = group[0];
    const fileStrings = async id => {
      const file = group.find(item => item.id === id);
      assert.ok(file, `unrelated API file requested: ${id}`);
      return file.rows;
    };
    let primary;
    for (const selected of group) {
      const joined = await routes.loadFileGroup({ fileStrings }, selected.id, selected.rows, allFiles,
        { schedule: queueMicrotask });
      const expected = group.slice().sort((left, right) => left.part - right.part)
        .flatMap(file => file.rows.map((row, index) => [row.id, file.id, index, file.name, file.route]));
      assert.deepEqual(joined.map(row => [row.id, row.__fileId, row.__rowIndex, row.__file, row.logicalRoute]), expected, selected.name);
      primary ??= joined;
    }
    rowsRead += primary.length;
    try { inspectRows(primary, first.route, stats, allSkeletons, { sharded: !!first.total }); }
    catch (error) { throw new Error(`while scanning ${first.name}`, { cause: error }); }
    if (!first.total) {
      const withoutList = await routes.loadFileGroup({ fileStrings }, first.id, first.rows, [], { schedule: queueMicrotask });
      inspectRows(withoutList, first.route, stats, allSkeletons, { noInventory: true });
    }
  }
  return rowsRead;
}

test('template corpus through single-file and sharded ParaTranz API responses',
  { skip: !override && !existsSync(corpus) ? 'checkout has no utf8/模版句 corpus' : false }, async t => {
    const { physical, canonical, incomplete } = openCorpus();
    assert.ok(physical.length > 0, corpus);
    const files = [...canonical, ...incomplete].flat();
    const allSkeletons = new Set(canonical.flatMap(group => group.flatMap(file => file.rows
      .filter(isTemplate).map(row => clean(row.original)))));
    const current = metrics();
    const stale = metrics();
    const rows = await scan(canonical, current, files, allSkeletons);
    const staleRows = await scan(incomplete, stale, files, allSkeletons);
    const census = { physicalFiles: physical.length, logicalFiles: canonical.length,
      ordinaryFiles: canonical.filter(group => !group[0].total).length, canonicalRows: rows,
      incompleteFiles: incomplete.flat().map(file => file.name), incompleteRows: staleRows };
    t.diagnostic(`INPUT ${JSON.stringify(census)}`);
    for (const [metric, value] of Object.entries(current)) t.diagnostic(`CANONICAL ${metric} ${JSON.stringify(value)}`);
    if (incomplete.length) for (const metric of ['owner', 'ownerQualifiedRoute', 'nested', 'dynamicContext', 'empty', 'pureTokens', 'pureTokenOutcomes']) {
      t.diagnostic(`INCOMPLETE ${metric} ${JSON.stringify(stale[metric])}`);
    }
    assert.ok(current.owner.total && current.nested.total && current.dynamicContext.total
      && current.empty.total && current.pureTokens.total, 'all five denominators must be populated');
    assert.equal(stale.ownerQualifiedRoute.passed, stale.ownerQualifiedRoute.total, 'incomplete export logical owner routes');
    assert.equal(stale.ownerResolvable.passed, stale.ownerResolvable.total, 'incomplete export exact owner bindings');
    const thresholds = { ownerPlainFiles: 0.99, ownerNoInventory: 0.99, ownerQualifiedRoute: 1, ownerResolvable: 1, nested: 0.98,
      dynamicContext: 1, dynamicSlots: 1, empty: 1, pureTokens: 1, pureTokenOrder: 1, englishFlow: 1, chineseFlow: 1 };
    const missed = Object.entries(thresholds).filter(([metric, threshold]) =>
      !(current[metric].passed / current[metric].total >= threshold));
    assert.deepEqual(missed.map(([metric]) => `${metric} ${current[metric].passed}/${current[metric].total}`), []);
  });

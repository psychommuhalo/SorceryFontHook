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
  const files = [];
  let nextRow = 0;
  physical.forEach((name, index) => {
    const match = shardName.exec(name);
    const route = match ? `${match[1]}.json` : name;
    const rows = JSON.parse(readFileSync(path.join(corpus, name), 'utf8').replace(/^\uFEFF/, ''));
    assert.ok(Array.isArray(rows), name);
    // Match GET /files/<id>/translation: no injected path or occurrence fields.
    files.push({ name, id: index + 1, route, part: Number(match?.[2] || 0),
      total: Number(match?.[3] || 0), rows: rows.map(row => ({ ...row, id: ++nextRow })) });
  });
  const canonical = [];
  const incomplete = [];
  for (const [name, group] of Map.groupBy(files, file => file.route)) {
    const generations = Map.groupBy(group, file => file.total);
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

// Substitute one occurrence and restore it before checking any other row.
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
  if (sentences.approvedEmpty(view.row)) return true;
  const sourceGaps = tokenGaps(view.sourceTemplate).filter(item => item.gap.trim() === row.original.trim());
  if (sourceGaps.length !== 1) return null;
  const [{ left, right }] = sourceGaps;
  const targetGaps = tokenGaps(view.displayTemplate);
  const matchingGap = targetGaps.find(item => item.left === left && item.right === right);
  if (matchingGap && deletionSpace.test(matchingGap.gap)) return true;
  if (!view.targetTemplate) return false;
  const original = clean(row.original);
  if (matchingGap && clean(matchingGap.gap) === original && /(?:^|\/)FightScenes\//i.test(row.logicalRoute)) {
    return { owner: view.row.key, residual: matchingGap.gap };
  }
  return original && !targetGaps.some(item => clean(item.gap).includes(original));
}

const runtimeReferences = /\{BuildingBlock:[^{}]+\}|\b[A-Za-z_]\w*\((?:…|\.\.\.)?\)|\[(?:The monster(?:'s)?|MONSTER TEXT|PLAYER TEXT)\]|〔动态片段〕/gi;
const hasChinese = value => han.test((value || '').replace(/⟦[^⟧]+⟧/g, '').replace(runtimeReferences, ''));

const thresholds = { ownerPlainFiles: 0.99, ownerNoInventory: 0.99, nested: 0.98,
  ownerQualifiedRoute: 1, ownerResolvable: 1, dynamicContext: 1, dynamicSlots: 1,
  empty: 1, pureTokens: 1, pureTokenOrder: 1, englishFlow: 1, chineseFlow: 1 };
function metrics() {
  return Object.fromEntries([...Object.keys(thresholds), 'owner', 'ownerVisible', 'nestedIndex'].map(key => [key, { total: 0, missed: 0 }]));
}
function check(bucket, valid, sample) {
  bucket.total++;
  if (valid) return;
  bucket.missed++;
  bucket.firstFailure ??= sample;
}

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

function inspectRows(rows, logicalRoute, stats, options = {}) {
  const index = sentences.buildFastIndex(rows);
  const templates = rows.filter(isTemplate);
  const byKey = Map.groupBy(templates, row => row.key);
  const bySkeleton = Map.groupBy(templates, row => clean(row.original));
  const addresses = new Map(templates.map(row => [row, address(row)]).filter(([, anchor]) => anchor));
  const keyOf = ({ scope, path }) => JSON.stringify([scope, ...path]);
  const byAddress = Map.groupBy(addresses.keys(), row => keyOf(addresses.get(row)));
  const expectedMembers = new Map();
  for (const row of rows) {
    for (const label of ownerLabels(row)) {
      const [path, key, ...original] = label.split('::');
      const route = path.replaceAll('\\', '/').toLowerCase();
      const file = logicalRoute.toLowerCase();
      const local = key === undefined || file === route || file.endsWith('/' + route);
      const candidates = (byKey.get(key?.trim() ?? label) || [])
        .filter(root => !original.length || clean(root.original) === clean(original.join('::')));
      const skeletons = key === undefined ? bySkeleton.get(clean(label)) || [] : [];
      const slots = slotLabels(row);
      const matches = candidates.length || key !== undefined ? candidates : skeletons.filter(root =>
        slots.some(token => tokensIn(root.original).includes(token)) && skeletonScope(root, row, addresses.get(root)));
      const usable = matches.filter(root => root.id !== row.id);
      const exact = local && usable.length === 1;
      const found = exact && index.exactCompactOwners.get(row)?.has(usable[0]);
      const sample = { file, key: row.key, owner: label };
      if (!options.sharded) check(options.noInventory ? stats.ownerNoInventory : stats.ownerPlainFiles, found, sample);
      if (options.noInventory) continue;
      check(stats.owner, found, sample);
      if (key !== undefined) check(stats.ownerQualifiedRoute, local, sample);
      if (!exact) continue;
      if (key === undefined) assert.ok(owner.compactOwnedBy(row, usable[0], [...new Set([...candidates, ...skeletons])]), row.key);
      check(stats.ownerResolvable, found, sample);
      add(expectedMembers, usable[0], row);
    }
  }
  if (options.noInventory) return;

  const rebuilt = new Map();
  function current(row) {
    if (rebuilt.has(row)) return rebuilt.get(row);
    // Resolve each click independently of any previously cached enclosing view.
    index.rendered.delete(row);
    const sentence = sentences.rebuildCurrent(rows, row, { fastIndex: index });
    rebuilt.set(row, sentence);
    return sentence;
  }
  for (const [child, childAddress] of addresses) {
    let closest = [];
    for (let length = childAddress.path.length - 1; length > 0; length--) {
      const key = keyOf({ scope: childAddress.scope, path: childAddress.path.slice(0, length) });
      closest = (byAddress.get(key) || []).filter(parent => contains(addresses.get(parent), childAddress));
      if (closest.length) break;
    }
    if (!closest.length) continue;
    const [parent] = closest;
    const sample = { file: logicalRoute, parent: parent.key, child: child.key };
    const edge = `${parent.id}/${child.id}`;
    const linked = row => templateTree(current(row)).edges.has(edge);
    check(stats.nestedIndex, index.compactGroups.has(parent) && index.compactGroups.get(parent) === index.compactGroups.get(child), sample);
    check(stats.nested, [parent, child].map(linked).every(Boolean) && closest.length === 1, sample);
  }

  for (const [root, members] of expectedMembers) {
    const visible = new Set(current(root)?.rows.map(row => row.id));
    for (const member of members) check(stats.ownerVisible, visible.has(root.id) && visible.has(member.id), member.key);
  }
  const checked = new Set();
  for (const root of templates) {
    const sentence = current(root);
    if (!sentence?.slotBindings?.length || checked.has(sentence.row.id)) continue;
    checked.add(sentence.row.id);
    const model = flow.templateCompleteText(sentence);
    const complete = sentences.completeSentenceView(sentence);
    for (const language of ['english', 'chinese']) {
      check(stats[language + 'Flow'], model?.[language]?.trim() === complete[language].trim(), sentence.row.key);
    }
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
    const activePure = pure && (approved || (stage === 0 && target.trim() !== row.original.trim()));
    if (!dynamic && !empty && !activePure) continue;
    const sentence = current(row);
    const preview = sentences.completeSentenceView(sentence);
    const shown = preview.chinese;
    const member = sentence?.rows?.some(item => item.id === row.id);
    const sample = { file: logicalRoute, key: row.key, stage };

    if (dynamic) {
      const usesTarget = stage >= 0 && (approved || (target.trim() && target.trim() !== row.original.trim()));
      const ownText = usesTarget ? (empty ? '' : target) : row.original;
      const template = isTemplate(row);
      const probe = member && probeOccurrence(rows, index, row, sentence, marker => template ? marker + target : marker);
      const matchesDisplay = probe && (template
        ? probe('') === shown.trim()
        : [ownText, ownText.trim()].some(value => probe(value) === shown.trim()));
      check(stats.dynamicContext, matchesDisplay, sample);
      for (const match of context.matchAll(/^\s*(⟦[^⟧]+⟧)[ \t]*=[ \t]*〔动态片段〕[ \t]*\r?$/gm)) {
        const actual = (sentences.parseRowContext(row).slots || []).find(slot => slot.token === match[1]);
        check(stats.dynamicSlots, actual?.dynamicPlaceholder, { ...sample, token: match[1] });
      }
    }
    if (empty) {
      const branch = sentence?.row?.id !== row.id;
      const probe = member && branch && probeOccurrence(rows, index, row, sentence, marker => marker);
      const gap = member && branch && !probe && fixedGapWitness(row, templateTree(sentence));
      if (gap?.residual) {
        assert.ok(preview.chinese.includes(gap.residual), gap.owner);
        assert.equal(preview.warning?.reason, 'untranslated_fight_english', gap.owner);
        continue;
      }
      const deleted = branch ? gap || (probe && probe('') === shown.trim()) : shown === '';
      check(stats.empty, member && deleted, sample);
    }

    if (activePure) {
      const expected = new Set(tokensIn(row.original));
      const order = tokensIn(target);
      const available = (expectedMembers.get(row) || []).filter(memberRow => stageOf(memberRow) >= 0 && hasChinese(memberRow.translation)
        && slotLabels(memberRow).some(token => order.includes(token)));
      const valid = order.length === new Set(order).size && order.every(token => expected.has(token))
        && (approved || order.length === expected.size);
      const view = templateTree(sentence)?.views.get(row.id);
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
      const hasAuthoredText = available.length || bindings.some(binding => hasChinese(binding.targetExpression));
      const content = visibleChinese || (!hasAuthoredText && (runtime.length ? runtimeVisible : sourceVisible));
      check(stats.pureTokens, valid && member && visible && content && (!available.length || authoredLeafVisible), sample);
      const used = tokensIn(view?.targetTemplate ?? view?.templateTranslation ?? '');
      check(stats.pureTokenOrder, valid && view && used.join('') === order.join(''), sample);
    }
  }
}

async function scan(groups, stats, allFiles) {
  let rowsRead = 0;
  for (const group of groups) {
    const [first] = group;
    const fileStrings = id => group.find(item => item.id === id).rows;
    const load = (file, files) => routes.loadFileGroup({ fileStrings }, file.id, file.rows, files, { schedule: queueMicrotask });
    const expected = group.toSorted((left, right) => left.part - right.part)
      .flatMap(file => file.rows.map((row, index) => [row.id, file.id, index, file.name, file.route]));
    let primary;
    for (const selected of group) {
      const joined = await load(selected, allFiles);
      assert.deepEqual(joined.map(row => [row.id, row.__fileId, row.__rowIndex, row.__file, row.logicalRoute]), expected, selected.name);
      primary ??= joined;
    }
    rowsRead += primary.length;
    inspectRows(primary, first.route, stats, { sharded: !!first.total });
    if (!first.total) inspectRows(await load(first, []), first.route, stats, { noInventory: true });
  }
  return rowsRead;
}

test('ParaTranz corpus preserves ownership, nesting, bilingual flow, dynamic slots, deletions and token order',
  { skip: !override && !existsSync(corpus) ? 'checkout has no utf8/模版句 corpus' : false }, async t => {
    const { physical, canonical, incomplete } = openCorpus();
    assert.ok(physical.length > 0, corpus);
    const files = [...canonical, ...incomplete].flat();
    const current = metrics();
    const stale = metrics();
    const rows = await scan(canonical, current, files);
    const staleRows = await scan(incomplete, stale, files);
    t.diagnostic(JSON.stringify({ physicalFiles: physical.length, canonicalRows: rows, incompleteRows: staleRows }));
    for (const name of ['ownerQualifiedRoute', 'ownerResolvable']) assert.equal(stale[name].missed, 0, name);
    assert.ok(current.owner.total);
    for (const name of Object.keys(current)) {
      const { total, missed, firstFailure } = current[name];
      t.diagnostic(name + ' ' + (total - missed) + '/' + total);
      if (name in thresholds) assert.ok((total - missed) / total >= thresholds[name], name + ' ' + JSON.stringify(firstFailure));
    }
  });

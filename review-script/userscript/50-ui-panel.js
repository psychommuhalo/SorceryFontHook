// sorcery-paratranz-review:module=50-ui-panel
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const ROOT_ID = 'sorcery-paratranz-review';
  const STYLE_ID = `${ROOT_ID}-style`;
  const UI_KEY = '__sorceryParaTranzReviewUI';
  const LIFECYCLE_KEY = '__sorceryParaTranzReviewLifecycle';
  const FILE_CACHE_SIZE = 2;
  const translationOf = row => String(row?.translation ?? row?.translated ?? '');
  const fileIdOf = row => row?.fileId ?? row?.file_id ?? row?.__fileId ?? row?.file?.id;
  const pathname = location => location?.pathname || String(location?.href || location || '').replace(/^[^:]+:\/\/[^/]+/, '').split(/[?#]/, 1)[0];
  const projectFromLocation = location => Number(/^\/projects\/(\d+)(?:\/|$)/.exec(pathname(location))?.[1]) || null;
  const isStringsRoute = location => /^\/projects\/\d+\/strings(?:\/|$)/.test(pathname(location));
  const reviewVersion = () => String(namespace.bundle?.VERSION || '开发版');

  const styles = `
    #${ROOT_ID}{--pt-panel:#fff;--pt-ink:#242b38;--pt-muted:#536174;--pt-line:#d4dae3;--pt-accent:#2367b5;
      box-sizing:border-box;display:flex;flex-direction:column;flex:1 1 auto;min-height:0;height:100%;max-height:100%;
      color:var(--pt-ink);background:var(--pt-panel);font:14px/1.5 system-ui,sans-serif}
    #${ROOT_ID}[data-viewport-limited="true"]{max-height:calc(100dvh - 3rem)}
    #${ROOT_ID}[data-theme="dark"]{--pt-panel:#202631;--pt-ink:#edf1f9;--pt-muted:#bdc9da;--pt-line:#465269;--pt-accent:#92c6fc;color-scheme:dark}
    #${ROOT_ID} [hidden]{display:none!important}
    #${ROOT_ID} button:not(.pt-flow-control),#${ROOT_ID} input:not([data-flow-zoom]),#${ROOT_ID} select{font:inherit;color:inherit;background:var(--pt-panel);border:1px solid var(--pt-line);border-radius:4px;max-width:100%}
    #${ROOT_ID} button:not(.pt-flow-control){padding:.15rem .45rem;cursor:pointer;transition:background-color .12s,border-color .12s}
    #${ROOT_ID} button:not(:disabled):hover,#${ROOT_ID} button:focus-visible{border-color:var(--pt-accent)}
    #${ROOT_ID} button:disabled{opacity:.48;cursor:default}
    #${ROOT_ID} .pt-head{display:flex;align-items:center;gap:.4rem;padding:.4rem .6rem;border-bottom:1px solid var(--pt-line)}
    #${ROOT_ID} .pt-head strong{flex:1}
    #${ROOT_ID} .pt-body{flex:1;min-height:0;overflow:auto;overscroll-behavior:contain}
    #${ROOT_ID} .pt-card{padding:.55rem .7rem;border-bottom:1px solid var(--pt-line)}
    #${ROOT_ID} .pt-label{font-size:.82em;color:var(--pt-muted);margin-top:.25rem}
    #${ROOT_ID} .pt-source,#${ROOT_ID} .pt-translation{font-size:1.1em;white-space:pre-wrap;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-translation[contenteditable="true"]{border:1px solid var(--pt-line);border-radius:4px;padding:.25rem;min-height:1.5em}
    #${ROOT_ID} mark{background:transparent;color:inherit;border-bottom:2px solid var(--slot-color)}
    #${ROOT_ID} mark[role="button"]{cursor:pointer}
    #${ROOT_ID} mark.is-current-entry{background:color-mix(in srgb,var(--slot-color) 26%,transparent)}
    #${ROOT_ID} .pt-settings{overflow:auto;max-height:42dvh;padding:.55rem .7rem;border-bottom:1px solid var(--pt-line);transition:opacity .12s,transform .12s}
    #${ROOT_ID} .pt-settings section{display:flex;align-items:center;flex-wrap:wrap;gap:.4rem .65rem;margin-bottom:.55rem}
    #${ROOT_ID} .pt-settings strong{min-width:2em}
    #${ROOT_ID} [data-state="error"],#${ROOT_ID} [data-error="true"]{color:#b53832}
    #${ROOT_ID}[data-theme="dark"] [data-state="error"],#${ROOT_ID}[data-theme="dark"] [data-error="true"]{color:#ffaba6}
    #${ROOT_ID} [data-field="fallback-status"]:not(:empty){padding:.3rem .7rem;color:var(--pt-muted)}
    #${ROOT_ID} .pt-flow-tools{position:relative;z-index:6;overflow:visible;display:flex;flex:0 0 auto;flex-wrap:wrap;
      align-items:center;justify-content:space-between;gap:.4rem;padding:.35rem .6rem;border-bottom:1px solid var(--pt-line);background:var(--pt-panel)}
    #${ROOT_ID} .pt-flow-tools>div{display:contents}
    #${ROOT_ID} .pt-writeback-dialog{position:fixed;inset:0;z-index:1050;display:grid;place-items:center;background:#0006}
    #${ROOT_ID} .pt-writeback-dialog section[role="dialog"]{width:min(42rem,92vw);max-height:85vh;overflow:auto;
      background:var(--pt-panel);border:1px solid var(--pt-line);border-radius:8px;padding:1rem}
    #${ROOT_ID} .pt-writeback-dialog article{white-space:pre-wrap;padding:.5rem;border:1px solid var(--pt-line);margin:.4rem 0}
    #${ROOT_ID} .pt-preselection-ui{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:.5rem}
    #${ROOT_ID} .pt-preselection-ui>.pt-preselection-card{margin:0}
    #${ROOT_ID} .pt-preselection-card{display:flex;align-items:flex-start;gap:.6rem;touch-action:none;user-select:none;overflow-wrap:anywhere}
    #${ROOT_ID} .pt-preselection-card[data-drop-target="true"]{border-color:var(--pt-accent)}
    #${ROOT_ID} .pt-preselection-card[data-dragging="true"]{opacity:.35}
    #${ROOT_ID} .pt-preselection-handle{cursor:grab}
    #${ROOT_ID} .pt-preselection-batch-heading,#${ROOT_ID} .pt-preselection-batch-progress,#${ROOT_ID} .pt-preselection-batch-nav,
    #${ROOT_ID} .pt-preselection-error,#${ROOT_ID} .pt-preselection-unmatched{grid-column:1/-1}
    #${ROOT_ID} .pt-preselection-source{color:var(--pt-muted);font-size:.9em}
    #${ROOT_ID} .pt-preselection-batch-nav{display:flex;justify-content:space-between}
    .sorcery-layout-resize-handle{position:absolute;top:0;bottom:0;right:var(--pt-sidebar-right-width,320px);width:6px;z-index:5;cursor:col-resize;touch-action:none}
    .sorcery-layout-resize-handle:hover,.sorcery-layout-resize-handle:focus-visible{background:#5086c2}
    @starting-style{#${ROOT_ID} .pt-settings{opacity:0;transform:translateY(-.2rem)}}
    @media(prefers-reduced-motion:reduce){#${ROOT_ID} button,#${ROOT_ID} .pt-settings{transition:none}}
  `;

  function themeOf(document, setting, view) {
    if (setting !== 'auto') return setting;
    for (const node of [document.documentElement, document.body]) {
      const theme = node?.dataset?.theme || node?.dataset?.bsTheme;
      if (theme === 'light' || theme === 'dark') return theme;
      const classes = String(node?.className || '').split(/\s+/);
      if (classes.includes('theme-dark') || classes.includes('dark')) return 'dark';
      if (classes.includes('theme-light') || classes.includes('light')) return 'light';
    }
    const body = document.body;
    const color = view?.getComputedStyle?.(body)?.backgroundColor || body?.style?.backgroundColor || '';
    const rgb = color.match(/^rgba?\(\s*([\d.%]+)[,\s]+([\d.%]+)[,\s]+([\d.%]+)(?:[,\s/]+([\d.%]+))?\s*\)$/i);
    if (!rgb) return 'light';
    const [red, green, blue] = rgb.slice(1, 4).map(value => parseFloat(value) * (value.endsWith('%') ? 2.55 : 1));
    const alpha = rgb[4] ? parseFloat(rgb[4]) / (rgb[4].endsWith('%') ? 100 : 1) : 1;
    const brightness = (0.2126 * red + 0.7152 * green + 0.0722 * blue) * alpha + 255 * (1 - alpha);
    return brightness < 128 ? 'dark' : 'light';
  }

  function findRow(index, query, core) {
    if (!index || !query) return null;
    if (index.rowPos?.has(query)) return query;
    const wanted = core.rowIdentity(query);
    const file = fileIdOf(query);
    const byId = wanted.id ? index.byId.get(wanted.id) : null;
    const values = byId || (wanted.key ? index.byKey.get(wanted.key) : index.keylessByOccurrence?.get(wanted.index));
    const matches = (Array.isArray(values) ? values : values ? [values] : []).filter(row => {
      const actual = core.rowIdentity(row);
      const otherFile = fileIdOf(row);
      if (file != null && otherFile != null && String(file) !== String(otherFile)) return false;
      if (wanted.id && actual.id && actual.id !== wanted.id) return false;
      if (wanted.key && actual.key !== wanted.key) return false;
      if (wanted.original && actual.original.trim() !== wanted.original.trim()) return false;
      if (wanted.index !== null && actual.index !== null && actual.index !== wanted.index) return false;
      return !wanted.route || !actual.route || core.routeKey(actual.route) === core.routeKey(wanted.route);
    });
    return matches.length === 1 ? matches[0] : null;
  }

  function flowSentenceOptions(sentence, complete = {}) {
    const template = sentence.kind === 'template';
    const sourceTemplate = sentence.sourceTemplate || sentence.row?.original || sentence.source;
    const targetTemplate = sentence.targetTemplate ?? sentence.templateTranslation ?? '';
    const source = template ? sourceTemplate : complete.english ?? sentence.englishComplete ?? sentence.source ?? '';
    const translation = template ? targetTemplate || source
      : complete.chinese ?? sentence.chineseComplete ?? sentence.translation ?? source;
    return { ...sentence, sentence, version: sentence.version, source, translation, context: sentence.context,
      slotBindings: sentence.slotBindings || [], sourceTemplate: template ? sourceTemplate : undefined,
      targetTemplate: template ? targetTemplate : undefined, currentRowOverlay: null };
  }

  // Keep shared row references when moving the current sentence to the pop-out.
  function packFlowSentence(sentence) {
    if (!sentence) return null;
    const rows = [];
    const refs = new Map();
    const context = value => value && typeof value === 'object' ? ({
      sourceExpression: value.sourceExpression, fullSentence: value.fullSentence, slotLabels: value.tokens,
      slots: value.slots?.map(slot => ({ label: slot.token, expression: slot.expression })),
    }) : value;
    const ref = row => {
      if (!row) return -1;
      if (!refs.has(row)) {
        const { id, key, original, index, route, physical } = namespace.core.rowIdentity(row);
        refs.set(row, rows.length);
        rows.push({ id, key, original, stage: row.stage, rowIndex: index ?? undefined, logicalRoute: route,
          __file: route || !fileIdOf(row) ? physical : '',
          __fileId: fileIdOf(row), translation: translationOf(row), context: context(row.context), __ptContext: context(row.__ptContext) });
      }
      return refs.get(row);
    };
    const pack = value => ({ kind: value.kind, version: value.version, source: value.source, translation: value.translation,
      displayTemplate: value.displayTemplate, opaqueDisplay: value.opaqueDisplay, expandedTarget: value.expandedTarget,
      englishComplete: value.englishComplete, chineseComplete: value.chineseComplete, sourceTemplate: value.sourceTemplate,
      targetTemplate: value.targetTemplate, context: context(value.context), row: ref(value.row), members: (value.rows || []).map(ref),
      slotBindings: (value.slotBindings || []).map(binding => ({ label: binding.token, sourceIndex: binding.sourceIndex,
        sourceExpression: binding.sourceExpression, targetExpression: binding.targetExpression, rows: (binding.rows || []).map(ref),
        children: (binding.childBodies || []).map(ref), paths: [...(binding.childBodyPaths || [])].map(([row, path]) => [ref(row), path]),
        targetPaths: [...(binding.childTargetBodyPaths || [])].map(([row, path]) => [ref(row), path]),
        bindings: [...(binding.childBindings || [])].map(([row, child]) => [ref(row), pack(child)]),
      })),
    });
    return { value: pack(sentence), rows };
  }

  function unpackFlowSentence(snapshot) {
    if (!snapshot?.value) return null;
    const context = value => value && typeof value === 'object' ? ({ ...value, tokens: value.slotLabels,
      slots: value.slots?.map(slot => ({ token: slot.label, expression: slot.expression })) }) : value;
    const rows = snapshot.rows.map(row => ({ ...row, context: context(row.context), __ptContext: context(row.__ptContext) }));
    const unpack = value => ({ ...value, context: context(value.context), row: rows[value.row], rows: value.members.map(index => rows[index]),
      slotBindings: value.slotBindings.map(binding => ({ token: binding.label, sourceIndex: binding.sourceIndex,
        sourceExpression: binding.sourceExpression, targetExpression: binding.targetExpression, rows: binding.rows.map(index => rows[index]),
        childBodies: binding.children.map(index => rows[index]), childBodyPaths: new Map(binding.paths.map(([index, path]) => [rows[index], path])),
        childTargetBodyPaths: new Map(binding.targetPaths.map(([index, path]) => [rows[index], path])),
        childBindings: new Map(binding.bindings.map(([index, child]) => [rows[index], unpack(child)])),
      })),
    });
    return unpack(snapshot.value);
  }

  function createUI(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc?.body || !doc.createElement) return null;
    const existing = win[UI_KEY];
    if (existing && !existing.destroyed) return existing;
    const deps = { ...namespace, ...options.deps };
    const { api, core, flow, layout, popout, routes, sentences, site } = deps;
    const settingsApi = namespace.uiSettings;
    const writebackApi = namespace.uiWriteback;
    const readOnly = Boolean(options.isPopoutChild);
    const settings = options.settings ? settingsApi.normalizeSettings(options.settings) : settingsApi.loadSettings();
    const host = options.host || doc.createElement('section');
    host.id = ROOT_ID;
    host.className = 'tab sorcery-review-tab';
    host.dataset.theme = themeOf(doc, settings.theme, win);
    if (!doc.getElementById?.(STYLE_ID)) {
      const style = doc.createElement('style');
      style.id = STYLE_ID;
      style.textContent = styles;
      (doc.head || doc.body).appendChild(style);
    }
    host.innerHTML = `<div class="pt-head"><strong>Sorcery校对</strong>
      <button type="button" data-action="manual-refresh" title="刷新当前文件" aria-label="刷新当前文件" aria-busy="false">↻</button>
      <button type="button" data-action="open-popout" aria-label="独立窗口">↗</button>
      <button type="button" data-action="settings" aria-label="设置" aria-expanded="false">⚙</button></div>
      ${settingsApi.markup}
      <div class="pt-flow-tools" data-field="flow-tools"><div data-field="flow-language-controls"></div><div data-field="flow-navigation-controls"></div></div>
      <div class="pt-body"><div data-field="fallback-status" role="status"></div>
      <div class="pt-card" role="group" aria-label="完整句对照">
        <section data-complete-language="english"><div class="pt-label">原文</div><div class="pt-source" data-field="sentence"></div></section>
        <section data-complete-language="chinese"><div class="pt-label">译文</div><div class="pt-translation" data-field="translation"
          role="textbox" aria-label="完整中文译文" aria-multiline="true" spellcheck="false"></div>${writebackApi.markup}</section>
      </div>
      <div class="pt-flow" data-field="flow"></div></div>`;
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const english = field('sentence');
    const chinese = field('translation');
    const graph = field('flow');
    const graphTools = field('flow-tools');
    const panelStatus = field('fallback-status');
    const body = host.querySelector('.pt-body');
    const state = { window: win, host, deps, settings, rows: [], fileCache: new Map(), activeRow: null, activeSentence: null,
      resolvedRow: null, loadedFile: null, loadingFile: null, requestSerial: 0, error: '', tokenStatus: '', destroyed: false };
    win[UI_KEY] = state;
    let entry = null;
    let request = null;
    let inventory = null;
    let stopCurrent = null;
    let observing = false;
    let lastRenderKey = null;
    let lastFlowSentence = null;
    let lastFlowMode = '';
    let complete = null;
    let targets = new WeakMap();
    let highlighted = [];
    let shownRow = null;
    let markNodes = new Map();
    let liveEdit = null;
    let layoutSession = null;
    let popoutChild = null;
    let publishedSentence = null;
    const activeFile = () => String(site?.currentFileId?.(win.location) ?? fileIdOf(state.activeRow) ?? state.loadedFile ?? '');
    const setStatus = () => {
      settingsController.setApiStatus(state.error || state.tokenStatus, state.error);
      const message = state.error || (state.loadingFile ? '正在读取当前文件…' : '');
      if (panelStatus && panelStatus.textContent !== message) panelStatus.textContent = message;
    };

    function navigate(row) {
      if (!row || readOnly) return;
      const canonical = findRow(entry?.fastIndex, row, core);
      if (!canonical) return;
      const fileId = String(fileIdOf(canonical) ?? activeFile());
      if (core.rowIdentity(canonical).id) {
        onCurrent(canonical, { optimistic: true });
        site?.navigateTo?.({ candidates: [canonical] }, { fileId, document: doc });
      } else {
        const position = core.rowIdentity(canonical).index ?? entry.fastIndex.rowPos.get(canonical);
        if (fileId === activeFile() && site?.clickVisibleString?.(null, doc, canonical)) return;
        if (position != null) site?.setQuery?.(win.location, { file: fileId, page: Math.floor(position / 100) + 1 });
      }
    }

    function paint(element, value, language) {
      if (!element) return;
      const model = state.flowController?.model;
      const leaves = model?.languageLeaves?.[language] || [];
      const chunks = [];
      let leafIndex = 0;
      function walk(node) {
        if (node.type === 'sequence') { node.children.forEach(walk); return; }
        if (node.type === 'choice' || node.type === 'branch') {
          const fence = node.type === 'branch' ? '{{' : '{';
          chunks.push(fence);
          node.options.forEach((branch, index) => { if (index) chunks.push('|'); walk(branch); });
          chunks.push(fence.replaceAll('{', '}'));
          return;
        }
        const leaf = leaves[leafIndex++];
        const text = node.type === 'token' ? `⟦${node.value}⟧` : String(node.value ?? '');
        chunks.push(leaf?.templateToken ? { text, leaf } : text);
      }
      if (model?.[language] && leaves.length) walk(model[language]);
      const rendered = chunks.map(chunk => typeof chunk === 'string' ? chunk : chunk.text).join('');
      if (!chunks.some(chunk => typeof chunk !== 'string') || rendered.trim() !== value.trim()) {
        element.textContent = value;
        return;
      }
      // The sentence retains the authored boundary whitespace even when its
      // flow template uses a different amount of padding.
      const keepBoundary = rendered === value;
      const start = keepBoundary ? 0 : rendered.length - rendered.trimStart().length;
      const end = keepBoundary ? rendered.length : rendered.trimEnd().length;
      let offset = 0;
      const nodes = chunks.map(chunk => {
        const raw = typeof chunk === 'string' ? chunk : chunk.text;
        const text = raw.slice(Math.max(start - offset, 0), Math.max(end - offset, 0));
        offset += raw.length;
        if (typeof chunk === 'string' || !text) return text;
        const { leaf } = chunk;
        const mark = doc.createElement('mark');
        mark.textContent = text;
        mark.dataset.slot = leaf.templateToken;
        mark.style.setProperty('--slot-color', leaf.templateColor || '#4b91d1');
        markNodes.set(`${language}:${leaf.path}`, mark);
        if (!readOnly && leaf.templateRows?.length === 1) {
          mark.tabIndex = 0;
          mark.setAttribute('role', 'button');
          mark.addEventListener('click', () => navigate(leaf.templateRows[0]));
          mark.addEventListener('keydown', event => {
            if (event.key === 'Enter' || event.key === ' ') { event.preventDefault(); navigate(leaf.templateRows[0]); }
          });
        }
        return mark;
      });
      if (keepBoundary) element.replaceChildren(...nodes);
      else element.replaceChildren(value.match(/^\s*/)[0], ...nodes, value.slice(value.trimEnd().length));
    }

    function highlight() {
      const { resolvedRow: row, activeSentence: sentence, flowController } = state;
      if (row && sentence && flowController?.model && !targets.has(row)) {
        targets.set(row, sentences.flowTargetForRow?.(sentence, row, flowController.model, sentence.rows, settings.flowLanguage));
      }
      const target = row && targets.get(row);
      state.flowController?.highlightCurrent?.(target?.paths || []);
      for (const mark of highlighted) mark.classList.toggle('is-current-entry', false);
      highlighted = (target?.paths || []).map(path => markNodes.get(path)).filter(Boolean);
      for (const mark of highlighted) mark.classList.toggle('is-current-entry', true);
    }

    function render() {
      if (state.destroyed) return;
      setStatus();
      const sentence = state.activeSentence;
      const viewChanged = lastRenderKey !== sentence || !complete;
      if (viewChanged) {
        targets = new WeakMap();
        lastRenderKey = sentence;
        complete = sentence ? sentences.completeSentenceView(sentence) : { english: '等待当前词条', chinese: '' };
        writeback.show(sentence, complete.chinese);
      }
      if (graph && graph.hidden === settings.flowEnabled) graph.hidden = !settings.flowEnabled;
      if (graphTools && graphTools.hidden === settings.flowEnabled) graphTools.hidden = !settings.flowEnabled;
      const theme = host.dataset.theme;
      const mode = core.compositeKey(settings.flowLanguage, theme);
      let flowChanged = false;
      if (graph && sentence && settings.flowEnabled && (lastFlowSentence !== sentence || lastFlowMode !== mode)) {
        const input = flowSentenceOptions(sentence, complete);
        const graphOptions = { mode: settings.flowLanguage, theme, externalVerticalScroll: true, externalScrollElement: body,
          languageControlsHost: field('flow-language-controls'), navigationControlsHost: field('flow-navigation-controls'),
          onModeChange(language) {
            if (settings.flowLanguage === language) return;
            if (readOnly) settings.flowLanguage = language;
            else Object.assign(settings, settingsApi.saveSettings({ ...settings, flowLanguage: language }));
            lastFlowMode = core.compositeKey(language, host.dataset.theme);
            targets = new WeakMap();
            highlight();
          },
          onSelect(_path, hit) {
            const row = sentences.rowsForFlowEntry?.(state.activeSentence, hit, state.activeSentence.rows)?.[0];
            navigate(row);
          },
        };
        try {
          if (state.flowController?.render) state.flowController.render({ ...input, ...graphOptions });
          else state.flowController = flow?.render?.(graph, input, graphOptions);
        } catch (_) {
          state.flowController?.destroy?.();
          state.flowController = null;
          graph.textContent = '流程图不可用';
        }
        lastFlowSentence = sentence;
        lastFlowMode = mode;
        targets = new WeakMap();
        flowChanged = true;
      } else if ((!sentence || !settings.flowEnabled) && state.flowController) {
        state.flowController.destroy?.();
        state.flowController = null;
        lastFlowSentence = null;
        targets = new WeakMap();
      }
      if (viewChanged || (flowChanged && !markNodes.size)) {
        markNodes = new Map();
        paint(english, complete.english, 'english');
        if (!writeback.editable) paint(chinese, complete.chinese, 'chinese');
      }
      if (viewChanged || shownRow !== state.resolvedRow || flowChanged) highlight();
      shownRow = state.resolvedRow;
      publishPopout();
    }

    function fallback(row) {
      return { kind: 'fallback', source: core.rowIdentity(row).original, translation: translationOf(row), row, rows: [row] };
    }

    function select() {
      const row = state.resolvedRow = findRow(entry?.fastIndex, state.activeRow, core);
      state.activeSentence = (row && sentences.rebuildCurrent(entry.rows, row, { fastIndex: entry.fastIndex }))
        || (state.activeRow ? fallback(state.activeRow) : null);
      render();
      writeback.applyDraft();
    }

    function patch(target, translation, fileEntry = entry, saved = false) {
      if (!fileEntry) return false;
      const row = findRow(fileEntry.fastIndex, target, core);
      if (!row) return false;
      if (saved) fileEntry.baselines.delete(row);
      else if (!fileEntry.baselines.has(row)) fileEntry.baselines.set(row, translationOf(row));
      return sentences.patchRowTranslation(fileEntry.fastIndex, row, translation);
    }

    function cancelRequest() {
      state.requestSerial++;
      request?.controller.abort();
      request = null;
      state.loadingFile = null;
      const button = action('manual-refresh');
      if (button) { button.disabled = false; button.setAttribute('aria-busy', 'false'); }
    }

    function useEntry(fileId, nextEntry) {
      state.fileCache.delete(nextEntry);
      state.fileCache.set(nextEntry, nextEntry);
      while (state.fileCache.size > FILE_CACHE_SIZE) state.fileCache.delete(state.fileCache.keys().next().value);
      entry = nextEntry;
      state.rows = entry.rows;
      state.loadedFile = fileId;
      state.loadingFile = null;
      state.error = '';
      if (liveEdit?.fileId === fileId) patch(liveEdit.row, liveEdit.translation);
      select();
    }

    async function loadFile(value, options = {}) {
      const fileId = String(value ?? '');
      if (!fileId || !api?.fileStrings || readOnly || state.destroyed) return { ok: false };
      if (!options.force && request?.fileId === fileId) return request.promise;
      cancelRequest();
      const cached = [...state.fileCache.values()].find(item => item.ids.has(fileId));
      if (!options.force && cached) { useEntry(fileId, cached); return { ok: true, rows: cached.rows }; }
      if (state.loadedFile !== fileId) { entry = null; state.rows = []; state.loadedFile = null; }
      const work = request = { fileId, controller: new AbortController() };
      const { signal } = work.controller;
      state.loadingFile = fileId;
      state.error = '';
      state.tokenStatus = '';
      const promise = work.promise = (async () => {
        try {
          if (!inventory || options.force) inventory = Promise.resolve(api.files?.()).catch(() => []);
          const fetchOptions = { signal, force: Boolean(options.force) };
          const first = api.fileStrings(fileId, fetchOptions);
          let group = [];
          const groupRows = inventory.then(files => {
            if (request !== work || state.destroyed || !routes) return first;
            group = routes.siblingFiles(files, fileId);
            return routes.loadFileGroup(api, fileId, first, files, { ...fetchOptions, siblings: group });
          });
          const [, rows] = await Promise.all([first, groupRows]);
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          if (!Array.isArray(rows)) throw new Error('无法读取当前文件');
          const ids = new Set([fileId, ...group.map(file => String(file.id ?? file.file_id ?? file.fileId))]);
          if (cached) state.fileCache.delete(cached);
          useEntry(fileId, { ids, rows, fastIndex: sentences.buildFastIndex(rows), baselines: new WeakMap() });
          return { ok: true, rows };
        } catch (error) {
          if (request !== work || state.destroyed) return { ok: false, cancelled: true };
          state.loadingFile = null;
          state.error = error?.message || '无法读取当前文件';
          select();
          return { ok: false, error };
        } finally {
          if (request === work) request = null;
        }
      })();
      select();
      return promise;
    }

    function onCurrent(row, event = {}) {
      if (state.destroyed || readOnly || event.state === 'ambiguous') return;
      if (event.state === 'loading-file') { const file = activeFile(); if (file) void loadFile(file); return; }
      const previous = state.activeRow;
      state.activeRow = row;
      if (!core.sameRow(previous, row)) { liveEdit = null; writeback.selectionChanged(); }
      if (!row) { select(); return; }
      const file = activeFile();
      const live = typeof row.translation === 'string' || typeof row.translated === 'string';
      if (event.reason === 'editor-change' && live) liveEdit = { fileId: file, row, translation: translationOf(row) };
      if (file && file !== state.loadedFile) { void loadFile(file); return; }
      const resolved = findRow(entry?.fastIndex, row, core);
      if (liveEdit?.row === row && resolved) patch(resolved, liveEdit.translation);
      select();
    }

    function onSetting(key) {
      for (const language of ['english', 'chinese']) {
        const element = host.querySelector(`[data-complete-language="${language}"]`);
        if (element) element.hidden = !settings[language === 'english' ? 'showEnglishSentence' : 'showChineseSentence'];
      }
      host.dataset.theme = themeOf(doc, settings.theme, win);
      if (key === 'reverseMappingEnabled' || key === 'writebackSubmitMode') {
        writeback.hide();
        complete = null;
      }
      render();
    }

    const settingsController = settingsApi.mount({ host, window: win, document: doc, deps, settings, readOnly, onChange: onSetting,
      onTokenChange() {
        const file = activeFile();
        cancelRequest();
        inventory = null;
        entry = null;
        state.fileCache.clear();
        liveEdit = null;
        state.rows = [];
        state.loadedFile = null;
        if (file) void loadFile(file, { force: true });
        else select();
      },
    });
    const writeback = writebackApi.mount({ host, window: win, document: doc, deps, settings, readOnly,
      currentRow: () => entry?.ids.has(activeFile()) ? findRow(entry.fastIndex, state.activeRow, core) : null,
      resolveUpdateRow: row => findRow(entry?.fastIndex, row, core),
      baselineForRow: row => entry?.baselines.get(row) ?? translationOf(row),
      onSaved(update, result) {
        if (liveEdit && core.sameRow(liveEdit.row, update.row)) liveEdit = null;
        for (const cached of state.fileCache.values()) patch(update.row, result.translation, cached, true);
      },
      afterSave: select,
    });

    function stopLayout() {
      layoutSession?.controller?.destroy?.();
      layoutSession?.handle.remove?.();
      layoutSession = null;
    }

    function syncLayout() {
      if (readOnly || !layout?.createLayoutController || !layout.isSupportedLayout) return;
      const sidebar = doc.querySelector?.('.sidebar-right');
      const native = site?.currentEditorState?.(doc);
      const parentOf = node => node?.parentElement || node?.parentNode;
      const parent = parentOf(sidebar);
      let editor = native?.root;
      while (editor && editor !== parent && parentOf(editor) !== parent) editor = parentOf(editor);
      const compact = win.innerWidth > 0 && win.innerWidth < 1200;
      const sameColumns = layoutSession && layoutSession.sidebar === sidebar && layoutSession.editor === editor && layoutSession.parent === parent;
      const supported = () => !compact && layout.isSupportedLayout({ document: doc, editor, sidebar, container: parent });
      if (sameColumns && parentOf(layoutSession.handle) === parent && supported()) return;
      stopLayout();
      if (!supported()) return;
      const handle = doc.createElement('div');
      handle.className = 'sorcery-layout-resize-handle';
      handle.setAttribute('data-sorcery-layout-resize', 'true');
      handle.setAttribute('role', 'separator');
      handle.setAttribute('aria-label', '调整编辑器与校对栏宽度');
      handle.tabIndex = 0;
      parent.insertBefore(handle, sidebar);
      const controller = layout.createLayoutController({ document: doc, editor, sidebar, container: parent, handle, storage: settingsApi.storage,
        onInvalid: stopLayout,
      });
      if (controller) layoutSession = { sidebar, editor, parent, handle, controller };
      else handle.remove();
    }

    function begin() {
      if (observing || readOnly || state.destroyed) return;
      observing = true;
      stopCurrent = site?.subscribeCurrent?.(onCurrent, { document: doc })
        || site?.onSentenceChange?.(onCurrent, { document: doc, raw: true });
      syncLayout();
    }

    function publishPopout() {
      if (!popoutChild || popoutChild.destroyed) return;
      const row = state.resolvedRow || state.activeRow;
      const key = row ? core.rowIdentityKey(row) : null;
      if (publishedSentence !== state.activeSentence) {
        publishedSentence = state.activeSentence;
        popoutChild.stateFromParent(packFlowSentence(publishedSentence), key, settings);
      } else popoutChild.highlightFromParent(key, settings);
    }

    const popoutManager = readOnly ? null : popout?.createPopout?.({ window: win, document: doc, role: 'parent',
      onShellReady(childDocument, childHost, childWindow) {
        if (!childDocument?.body || !childHost || !childWindow) return;
        if (popoutChild?.window === childWindow && !popoutChild.destroyed) return;
        popoutChild?.destroy();
        popoutChild = createUI({ document: childDocument, host: childHost, window: childWindow, deps: { ...deps, api: null }, settings,
          standalone: true, isPopoutChild: true });
        publishedSentence = undefined;
        publishPopout();
      },
    });
    state.popoutManager = popoutManager;
    state.stateFromParent = (snapshot, key, viewSettings) => {
      if (!readOnly) return;
      state.activeSentence = unpackFlowSentence(snapshot);
      state.rows = state.activeSentence?.rows || [];
      state.popoutRows = new Map(state.rows.map(row => [core.rowIdentityKey(row), row]));
      state.highlightFromParent(key, viewSettings);
    };
    state.highlightFromParent = (key, viewSettings) => {
      if (!readOnly || state.destroyed) return;
      state.resolvedRow = state.popoutRows?.get(key) || state.activeSentence?.row;
      if (Object.keys(settings).some(name => settings[name] !== viewSettings[name])) {
        Object.assign(settings, viewSettings);
        onSetting();
      } else render();
    };
    action('open-popout')?.addEventListener('click', () => {
      if (!popoutManager?.open()) {
        state.error = '浏览器未能打开独立窗口。';
        setStatus();
      }
    });
    const refresh = action('manual-refresh');
    if (readOnly) {
      if (refresh) refresh.hidden = true;
      const button = action('open-popout');
      if (button) button.hidden = true;
    }
    refresh?.addEventListener('click', async () => {
      const file = activeFile();
      if (!file || refresh.disabled || readOnly) return;
      const pending = state.loadFile(file, { force: true, reason: 'manual-refresh' });
      const serial = state.requestSerial;
      refresh.disabled = true;
      refresh.setAttribute('aria-busy', 'true');
      state.tokenStatus = '正在刷新当前文件译文…';
      setStatus();
      try {
        const result = await pending;
        if (state.destroyed || serial !== state.requestSerial || activeFile() !== file) return;
        state.tokenStatus = result?.ok ? '已刷新当前文件译文。' : '';
        if (!result?.ok && !result?.cancelled) state.error ||= result?.error?.message || '刷新失败';
      } finally {
        if (!state.destroyed && serial === state.requestSerial) {
          refresh.disabled = false;
          refresh.setAttribute('aria-busy', 'false');
          setStatus();
        }
      }
    });

    state.render = render;
    state.onCurrent = onCurrent;
    state.loadFile = loadFile;
    state.syncLayout = syncLayout;
    state.syncTheme = () => onSetting('theme');
    const onExit = event => { if (!event?.persisted) state.destroy(); };
    state.destroy = () => {
      if (state.destroyed) return;
      state.destroyed = true;
      cancelRequest();
      if (typeof stopCurrent === 'function') stopCurrent();
      else stopCurrent?.disconnect?.();
      state.flowController?.destroy?.();
      settingsController.destroy();
      writeback.destroy();
      popoutChild?.destroy();
      popoutManager?.close?.();
      stopLayout();
      win.removeEventListener?.('pagehide', onExit);
      win.removeEventListener?.('resize', syncLayout);
      state.mountController?.destroy?.();
      host.remove?.();
      state.fileCache.clear();
      if (win[UI_KEY] === state) win[UI_KEY] = null;
    };
    win.addEventListener?.('pagehide', onExit);
    win.addEventListener?.('resize', syncLayout);
    state.mount = () => {
      if (state.destroyed || state.mountController) return state.mountController;
      if (!options.standalone && site?.mountPanel) {
        state.mountController = site.mountPanel({ document: doc, element: host, reference: options.reference, onShow: begin });
        if (!state.mountController && !options.host) { state.destroy(); return null; }
      }
      if (!state.mountController) {
        if (!options.host) doc.body.appendChild(host);
        host.dataset.viewportLimited = String(!site?.hasPanelHeight?.(host.parentElement || host.parentNode, doc));
        begin();
      }
      return state.mountController;
    };
    if (!options.deferMount) state.mount();
    onSetting();
    return state.destroyed ? null : state;
  }

  function autoMount(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    const existing = win[UI_KEY];
    if (projectFromLocation(win.location) !== 14173 || !isStringsRoute(win.location)) {
      existing?.destroy?.();
      return null;
    }
    if (!doc?.body) return null;
    const site = options.deps?.site || namespace.site;
    const sidebar = doc.querySelector?.('.sidebar-right');
    const connected = node => Boolean(node && (sidebar?.contains?.(node) ?? doc.body.contains?.(node) ?? node.isConnected));
    if (existing && !existing.destroyed) {
      if (connected(existing.host) && (!existing.mountController?.tab || connected(existing.mountController.tab))) {
        existing.syncLayout();
        existing.syncTheme();
        return existing;
      }
      existing.destroy();
    }
    const reference = site?.findTabReference?.(doc, sidebar);
    if (!reference) return null;
    return createUI({ ...options, document: doc, window: win, reference });
  }

  function installLifecycle(options = {}) {
    const doc = options.document || root.document;
    const win = options.window || doc?.defaultView || root;
    if (!doc) return null;
    if (win[LIFECYCLE_KEY]) return win[LIFECYCLE_KEY];
    let queued = false;
    let destroyed = false;
    let observer = null;
    const history = win.history;
    const restoreHistory = [];
    const schedule = () => {
      if (queued || destroyed) return;
      queued = true;
      const enqueue = win.queueMicrotask || (callback => Promise.resolve().then(callback));
      enqueue(() => {
        queued = false;
        if (destroyed) return;
        if (projectFromLocation(win.location) !== 14173 || !isStringsRoute(win.location)) {
          observer?.disconnect();
          observer = null;
          autoMount({ ...options, document: doc, window: win });
          return;
        }
        if (!observer && doc.documentElement && win.MutationObserver) {
          observer = new win.MutationObserver(records => {
            const mounted = win[UI_KEY];
            const sidebar = mounted?.host?.closest?.('.sidebar-right');
            if (!mounted || !sidebar || !mounted.host.isConnected || mounted.mountController?.tab?.isConnected === false
              || records.some(record => record.type === 'attributes'
                && (record.target === doc.body || record.target === doc.documentElement))) schedule();
          });
          observer.observe(doc.documentElement, { childList: true, subtree: true, attributes: true,
            attributeFilter: ['class', 'role', 'data-theme', 'data-bs-theme'] });
          if (doc.body) observer.observe(doc.body, { attributes: true, attributeFilter: ['style'] });
        }
        autoMount({ ...options, document: doc, window: win });
      });
    };
    for (const name of ['pushState', 'replaceState']) {
      const original = history?.[name];
      if (typeof original !== 'function') continue;
      const wrapped = function (...args) { const result = original.apply(this, args); schedule(); return result; };
      history[name] = wrapped;
      restoreHistory.push(() => { if (history[name] === wrapped) history[name] = original; });
    }
    const events = ['popstate', 'hashchange'];
    for (const name of events) win.addEventListener?.(name, schedule);
    doc.addEventListener?.('DOMContentLoaded', schedule);
    doc.addEventListener?.('readystatechange', schedule);
    const lifecycle = { schedule, destroy() {
      destroyed = true;
      observer?.disconnect();
      for (const name of events) win.removeEventListener?.(name, schedule);
      doc.removeEventListener?.('DOMContentLoaded', schedule);
      doc.removeEventListener?.('readystatechange', schedule);
      restoreHistory.forEach(restore => restore());
      win[UI_KEY]?.destroy?.();
      if (win[LIFECYCLE_KEY] === lifecycle) win[LIFECYCLE_KEY] = null;
    } };
    win[LIFECYCLE_KEY] = lifecycle;
    schedule();
    return lifecycle;
  }

  const api = { ROOT_ID, createUI, autoMount, installLifecycle, reviewVersion, projectFromLocation, isStringsRoute,
    flowSentenceOptions, packFlowSentence, unpackFlowSentence };
  namespace.ui = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

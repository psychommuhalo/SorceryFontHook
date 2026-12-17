// sorcery-paratranz-review:module=50-ui-panel
(function (ns) {
  'use strict';
  const ROOT_ID = 'sorcery-paratranz-review';
  const style = `
    .sorcery-layout-resize-handle { flex:0 0 6px; cursor:col-resize; touch-action:none }
    .sorcery-layout-resize-handle:hover { background:#438bd5 }
    #${ROOT_ID} { font:14px/1.6 system-ui,sans-serif; color:inherit; min-width:0; max-height:100%;
      overflow:auto; padding:12px; box-sizing:border-box; flex-direction:column; --accent:#207a72;
      --rule:color-mix(in srgb,currentColor 18%,transparent) }
    #${ROOT_ID} > * { flex:none }
    #${ROOT_ID}[data-theme=light] { background:#fff; color:#20292c; color-scheme:light }
    #${ROOT_ID}[data-theme=dark] { background:#1c2126; color:#e8e9eb; color-scheme:dark; --accent:#56c9b4 }
    #${ROOT_ID} [hidden] { display:none }
    #${ROOT_ID} :is(button,select,textarea,input) { font:inherit; box-sizing:border-box; color:inherit;
      max-width:100%; background:transparent; border:1px solid var(--rule); border-radius:5px; padding:3px 7px }
    #${ROOT_ID} button { cursor:pointer }
    #${ROOT_ID} button:hover:not(:disabled) { border-color:var(--accent); color:var(--accent) }
    #${ROOT_ID} button:disabled { opacity:.48; cursor:default }
    #${ROOT_ID} .pt-header, #${ROOT_ID} form { display:flex; align-items:center; gap:6px; flex-wrap:wrap }
    #${ROOT_ID} .pt-header strong { margin-right:auto }
    #${ROOT_ID} .pt-header button { min-width:32px; min-height:32px }
    #${ROOT_ID} .pt-settings { padding:10px 0; border-bottom:1px solid var(--rule) }
    #${ROOT_ID} .pt-settings label { margin-right:8px }
    #${ROOT_ID} form { margin:8px 0 }
    #${ROOT_ID} form input { min-width:100px; flex:1 }
    #${ROOT_ID} .pt-source { white-space:pre-wrap; overflow-wrap:anywhere; padding:12px 0 }
    #${ROOT_ID} .pt-status { font-size:13px; overflow-wrap:anywhere; margin-top:6px }
    #${ROOT_ID} .pt-flow { min-height:220px; margin-top:12px; overflow:hidden }
    #${ROOT_ID} .pt-edit { border:none; min-width:0; padding:0; margin:0; overflow-wrap:anywhere }
    #${ROOT_ID} textarea { resize:vertical }
    #${ROOT_ID} [aria-current=true] { outline:2px solid var(--accent) }
  `;

  function addStyle(doc) {
    if (doc.getElementById(ROOT_ID + '-style')) return;
    const sheet = doc.createElement('style');
    sheet.id = ROOT_ID + '-style';
    sheet.textContent = style;
    doc.head.append(sheet);
  }

  function createPanel(projectId, reference) {
    const { api, site, core, routes, sentences, flow, structuredEdit, popout } = ns;
    const host = document.createElement('section');
    host.id = ROOT_ID;
    host.className = 'tab sorcery-review-tab';
    addStyle(document);
    host.innerHTML = `
      <div class="pt-header">
        <strong>Sorcery 校对</strong>
        <button type="button" data-action="refresh" title="刷新文件" aria-label="刷新文件">↻</button>
        <button type="button" data-action="popout" title="独立流程图" aria-label="独立流程图">↗</button>
        <button type="button" data-action="settings" title="设置" aria-label="设置" aria-expanded="false">⚙</button>
        <button type="button" data-action="save" disabled>保存</button>
      </div>
      <div class="pt-settings" hidden></div>
      <div class="pt-status" role="status"></div>
      <div class="pt-source"></div>
      <fieldset class="pt-edit"></fieldset>
      <div class="pt-flow"></div>`;
    const action = key => host.querySelector(`[data-action="${key}"]`);
    const save = action('save');
    const editor = host.querySelector('.pt-edit');
    const status = host.querySelector('.pt-status');
    const source = host.querySelector('.pt-source');
    const diagram = host.querySelector('.pt-flow');
    let drafts = new Map();
    let client, file, delta, selected, active, draft, graph, camera, popup, popupCamera;
    let currentFile = '', generation = 0, loading = false, saving = false;
    let layout, handle;

    function navigate(id) {
      const row = file.byId.get(String(id));
      if (row) site.navigateTo(row);
    }

    function renderPopup() {
      if (!popout.isBlank(popup) || !graph) return;
      popupCamera?.destroy();
      const doc = popup.document;
      addStyle(doc);
      doc.title = 'Sorcery 校对';
      const area = doc.createElement('section');
      area.id = ROOT_ID;
      area.dataset.theme = host.dataset.theme;
      area.style.height = '96vh';
      doc.body.replaceChildren(area);
      popupCamera = flow.render(area, graph, navigate);
      popupCamera.highlight(selected.id);
    }

    function changed() {
      const changes = structuredEdit.collectChanges(draft);
      const key = core.rowKey(active.rootRow);
      if (changes.length) drafts.set(key, draft);
      else drafts.delete(key);
      save.disabled = saving || loading || !changes.length;
      save.textContent = changes.length ? `保存 (${changes.length})` : '保存';
    }

    function select(row, force = false) {
      if (!force && row === selected) return;
      selected = row;
      const sentence = sentences.buildSentence(file.route, file.rowsByKey, row, delta);
      if (force || !active || !core.sameRow(sentence.rootRow, active.rootRow)) {
        active = sentence;
        source.textContent = active.rootRow.original;
        draft = drafts.get(core.rowKey(active.rootRow)) || structuredEdit.createDraft(active);
        editor.replaceChildren();
        structuredEdit.render(editor, draft, changed);
        changed();
        camera?.destroy();
        graph = flow.buildGraph(active);
        camera = flow.render(diagram, graph, navigate);
        renderPopup();
      }
      camera.highlight(row.id);
      if (popout.isBlank(popup)) popupCamera.highlight(row.id);
      for (const input of editor.querySelectorAll('[data-row-id]')) {
        input.setAttribute('aria-current', String(input.dataset.rowId === String(row.id)));
      }
    }

    const pendingFiles = new Map();
    function sync() {
      if (host.hidden || !host.isConnected || saving) return;
      const current = site.currentStringRow(document);
      const fileId = String(site.currentFileId(location) || current?.fileId || '');
      if (fileId && fileId !== currentFile) {
        load(fileId);
        return;
      }
      if (!current || !file || loading || editor.disabled) return;
      const row = file.byId.get(String(current.id)) || file.rowsByKey.get(core.rowKey(current));
      if (row) select(row);
    }

    async function load(fileId, refresh = false) {
      const request = ++generation;
      currentFile = fileId;
      const nextClient = api.createClient(projectId);
      loading = true;
      status.textContent = '正在读取文件…';
      save.disabled = editor.disabled = true;
      try {
        const [route, data] = await Promise.all([
          routes.loadRoute(nextClient, fileId), ns.topologyDelta.load(),
        ]);
        if (request !== generation) return;
        if (drafts.size && file) pendingFiles.set(file.route, file);
        if (refresh) pendingFiles.delete(route.route);
        file = pendingFiles.get(route.route) || route;
        pendingFiles.delete(file.route);
        client = nextClient;
        drafts = file.drafts ||= new Map();
        file.byId = new Map();
        for (const row of file.rowsByKey.values()) {
          if (row.id != null) file.byId.set(String(row.id), row);
        }
        delta = data;
        loading = editor.disabled = false;
        status.textContent = '';
        camera?.destroy();
        camera = graph = active = draft = selected = null;
        source.textContent = '';
        editor.replaceChildren();
        diagram.replaceChildren();
        if (popout.isBlank(popup)) popup.document.body.replaceChildren();
        sync();
      } catch (error) {
        if (request !== generation) return;
        loading = false;
        status.textContent = error.message;
      }
    }

    function refresh() {
      if (!saving && currentFile && (!drafts.size || confirm('刷新会清除未保存的修改，继续吗？'))) load(currentFile, true);
    }

    save.onclick = async () => {
      const request = generation;
      saving = save.disabled = editor.disabled = true;
      editor.inert = true;
      status.textContent = '正在保存…';
      try {
        await ns.writeback.save(draft, client);
        if (request !== generation) return;
        drafts.delete(core.rowKey(active.rootRow));
        select(selected, true);
        status.textContent = '已保存';
      } catch (error) {
        if (request === generation) status.textContent = error.message;
      } finally {
        saving = false;
        if (request === generation) {
          editor.disabled = false;
          editor.inert = false;
          changed();
        }
        sync();
      }
    };

    action('refresh').onclick = refresh;
    action('popout').onclick = () => {
      popup = popout.open();
      if (!popup) status.textContent = '请允许本页打开独立窗口';
      else renderPopup();
    };
    ns.uiSettings.bind(host, refresh, theme => {
      if (popout.isBlank(popup) && popup.document.getElementById(ROOT_ID)) {
        popup.document.getElementById(ROOT_ID).dataset.theme = theme;
      }
    });
    const mount = site.mountPanel({ document, element: host, reference, onShow: sync });
    if (!mount) return null;
    const sidebar = host.closest('.sidebar-right');
    const parent = sidebar?.parentElement;
    const column = sidebar?.previousElementSibling;
    if (column && ns.layout.isSupportedLayout({ editor: column, sidebar, container: parent })) {
      handle = document.createElement('div');
      handle.className = 'sorcery-layout-resize-handle';
      handle.setAttribute('role', 'separator');
      handle.setAttribute('aria-label', '调整校对栏宽度');
      parent.insertBefore(handle, sidebar);
      layout = ns.layout.createLayoutController({
        document, editor: column, sidebar, container: parent, handle, storage: core.storage,
      });
    }
    return {
      projectId, host, tab: mount.tab, sync,
      destroy() {
        generation++;
        camera?.destroy();
        popupCamera?.destroy();
        popout.close();
        layout?.destroy();
        handle?.remove();
        mount.destroy();
        host.remove();
      },
    };
  }

  let stop;
  function autoMount() {
    if (stop) return stop;
    const { site } = ns;
    let panel;
    function update() {
      const projectId = site.projectIdFromLocation(location);
      const visible = projectId && /^\/projects\/\d+\/strings(?:\/|$)/.test(location.pathname);
      if (panel && (!visible || projectId !== panel.projectId || !panel.host.isConnected || !panel.tab.isConnected)) {
        panel.destroy();
        panel = null;
      }
      if (!visible) return;
      if (panel) return panel.sync();
      const reference = site.findTabReference(document, document.querySelector('.sidebar-right'));
      if (reference) panel = createPanel(projectId, reference);
    }
    const disconnect = site.observeCurrent({ document, onChange: update });
    stop = () => {
      disconnect();
      panel?.destroy();
      stop = null;
    };
    window.addEventListener('pagehide', stop, { once: true });
    update();
    return stop;
  }

  ns.ui = { autoMount, reviewVersion: () => ns.bundle.VERSION };
})(globalThis.SorceryParaTranz);

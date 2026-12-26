// sorcery-paratranz-review:module=52-ui-settings
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const SETTINGS_KEY = 'sorcery-paratranz-settings';
  const DEFAULT = {
    theme: 'auto', showEnglishSentence: true, showChineseSentence: true,
    flowEnabled: true, autoFollowCurrent: true, flowLanguage: 'chinese',
    reverseMappingEnabled: false, writebackSubmitMode: 'draft', exportUntranslatedParts: false, exportAipe: false,
    projectIds: '', topologyBaseUrl: '',
  };
  const getter = typeof GM_getValue === 'function' ? GM_getValue : root.GM_getValue;
  const setter = typeof GM_setValue === 'function' ? GM_setValue : root.GM_setValue;
  const storage = {
    get(key, fallback) {
      try { return getter?.(key, fallback) ?? fallback; } catch (_) { return fallback; }
    },
    set(key, value) {
      if (!setter) return false;
      try { setter(key, value); return true; } catch { return false; }
    },
  };

  function normalizeSettings(value = {}) {
    const settings = { ...DEFAULT };
    for (const key of Object.keys(DEFAULT)) {
      if (typeof DEFAULT[key] === 'boolean' && value?.[key] != null) {
        settings[key] = [true, 'true', 1, '1'].includes(value[key]);
      }
    }
    if (['auto', 'light', 'dark'].includes(value?.theme)) settings.theme = value.theme;
    if (['english', 'chinese', 'bilingual'].includes(value?.flowLanguage)) settings.flowLanguage = value.flowLanguage;
    if (value?.writebackSubmitMode === 'api') settings.writebackSubmitMode = 'api';
    settings.projectIds = [...new Set(String(value?.projectIds || '').split(/[,，\s]+/)
      .filter(id => /^[1-9]\d*$/.test(id)))].join(', ');
    settings.topologyBaseUrl = namespace.topology?.normalizeBaseUrl(value?.topologyBaseUrl) || '';
    return settings;
  }

  function loadSettings() { return normalizeSettings(storage.get(SETTINGS_KEY, {})); }
  function saveSettings(value) {
    const settings = normalizeSettings(value);
    storage.set(SETTINGS_KEY, settings);
    return settings;
  }

  const GROUP_KEYS = {
    sentence: ['showEnglishSentence', 'showChineseSentence', 'flowEnabled', 'autoFollowCurrent', 'theme'],
    writeback: ['reverseMappingEnabled', 'writebackSubmitMode'],
    export: ['exportUntranslatedParts', 'exportAipe'],
  };

  const markup = `<div class="pt-settings" data-field="settings" hidden>
    <div class="pt-settings-groups">
      <section class="pt-settings-group" data-settings-group="sentence">
        <header class="pt-settings-group-header">
          <h3 class="pt-settings-title">阅读</h3>
          <button class="pt-button-tertiary pt-reset-group" type="button" data-reset-group="sentence" aria-label="恢复阅读默认设置" title="恢复默认">↺</button>
        </header>
        <div class="pt-settings-controls">
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="showEnglishSentence"><span>原文</span></label>
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="showChineseSentence"><span>译文</span></label>
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="flowEnabled"><span>流程图</span></label>
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="autoFollowCurrent"><span>切换词条自动居中</span></label>
          <label class="pt-select-field"><span>主题</span><select data-setting="theme"><option value="auto">跟随网站</option><option value="light">浅色</option><option value="dark">深色</option></select></label>
        </div>
      </section>
      <section class="pt-settings-group" data-settings-group="writeback">
        <header class="pt-settings-group-header">
          <h3 class="pt-settings-title">写回</h3>
          <button class="pt-button-tertiary pt-reset-group" type="button" data-reset-group="writeback" aria-label="恢复写回默认设置" title="恢复默认">↺</button>
        </header>
        <div class="pt-settings-controls">
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="reverseMappingEnabled"><span>允许写回</span></label>
          <label class="pt-select-field"><span>方式</span><select data-setting="writebackSubmitMode"><option value="draft">译文框草稿</option><option value="api">当前账号直接提交</option></select></label>
        </div>
      </section>
      <section class="pt-settings-group" data-settings-group="api">
        <header class="pt-settings-group-header">
          <h3 class="pt-settings-title">数据</h3>
        </header>
        <div class="pt-settings-controls pt-settings-stack">
          <label class="pt-token-field"><span>项目 ID</span><input type="text" data-setting="projectIds" placeholder="逗号分隔，留空支持全部项目"></label>
          <label class="pt-token-field"><span>S3/S4 卷拓扑地址</span><input type="url" data-setting="topologyBaseUrl" placeholder="https://" autocomplete="off" spellcheck="false"></label>
          <label class="pt-token-field"><span>Token</span><input type="password" data-token-input autocomplete="off" spellcheck="false" placeholder="ParaTranz API Token"></label>
          <div class="pt-token-row">
            <label class="pt-switch"><input type="checkbox" role="switch" data-token-remember><span>记住</span></label>
            <div class="pt-token-actions">
              <button class="pt-button-tertiary" type="button" data-action="clear-token">清除</button>
              <button class="pt-button-secondary" type="button" data-action="save-token">保存</button>
            </div>
          </div>
          <div class="pt-api-status" data-field="api-status" role="status"></div>
        </div>
      </section>
      <section class="pt-settings-group" data-settings-group="export">
        <header class="pt-settings-group-header">
          <h3 class="pt-settings-title">导出</h3>
          <button class="pt-button-tertiary pt-reset-group" type="button" data-reset-group="export" aria-label="恢复导出默认设置" title="恢复默认">↺</button>
        </header>
        <div class="pt-settings-controls pt-settings-stack">
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="exportUntranslatedParts"><span>另列未译片段</span></label>
          <label class="pt-switch"><input type="checkbox" role="switch" data-setting="exportAipe"><span>导出带模板序列完整句</span></label>
          <div class="pt-export-actions">
            <button class="pt-button-secondary" type="button" data-action="export-review">导出完整句</button>
            <button class="pt-button-tertiary" type="button" data-action="cancel-export" hidden>取消导出</button>
          </div>
          <span class="pt-export-status" data-field="export-status" role="status"></span>
        </div>
      </section>
    </div>
    <div class="pt-settings-footer">
      <small class="pt-review-version" data-field="review-version"></small>
    </div>
  </div>`;

  async function runReviewExport(options) {
    const { api, exporter, window, ...rest } = options;
    if (!api?.token) throw new Error('请先保存 ParaTranz Token');
    if (typeof exporter?.exportAll !== 'function') throw new Error('完整句导出模块不可用');
    const directoryHandle = typeof window?.showDirectoryPicker === 'function'
      ? await window.showDirectoryPicker({ mode: 'readwrite' }) : null;
    return exporter.exportAll({ ...rest, api, directoryHandle });
  }

  function mount({ host, window: win, document: doc, deps, settings, onChange, onTokenChange, readOnly }) {
    if (!readOnly) namespace.topology?.configure(settings.topologyBaseUrl);
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const { api, reviewExport: exporter, sentences } = deps;
    const panel = field('settings');
    const toggle = action('settings');
    const token = host.querySelector('[data-token-input]');
    const remember = host.querySelector('[data-token-remember]');
    const status = field('api-status');
    const exportButton = action('export-review');
    const cancelButton = action('cancel-export');
    const exportStatus = field('export-status');
    const downloads = [];
    let request = null;
    let destroyed = false;
    let drawerOpen = Boolean(panel && !panel.hidden);
    let drawerAnim = null;
    let drawerGroupsAnim = null;
    let drawerToken = 0;
    const reducedMotion = () => Boolean(win?.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches);
    const canAnimateDrawer = () => Boolean(panel && typeof panel.animate === 'function'
      && typeof win?.getComputedStyle === 'function' && !reducedMotion());
    const clearDrawerStyle = () => {
      if (!panel?.style) return;
      panel.style.overflow = '';
      panel.style.height = '';
      panel.style.paddingTop = '';
      panel.style.paddingBottom = '';
      panel.style.borderBottomWidth = '';
    };
    const stopDrawerAnim = () => {
      drawerAnim?.cancel?.();
      drawerGroupsAnim?.cancel?.();
      drawerAnim = null;
      drawerGroupsAnim = null;
      clearDrawerStyle();
    };
    const setDrawerOpen = nextOpen => {
      if (!panel) return;
      const token = ++drawerToken;
      drawerOpen = Boolean(nextOpen);
      toggle?.setAttribute('aria-expanded', String(drawerOpen));
      if (!canAnimateDrawer()) {
        stopDrawerAnim();
        panel.hidden = !drawerOpen;
        return;
      }
      const groups = panel.querySelector?.('.pt-settings-groups');
      if (drawerOpen) {
        const wasVisible = !panel.hidden;
        const startHeight = wasVisible ? (panel.getBoundingClientRect?.().height || 0) : 0;
        const startCs = wasVisible ? win.getComputedStyle(panel) : null;
        const startOpacity = startCs ? (parseFloat(startCs.opacity) || 0) : 0;
        const startPadTop = startCs ? startCs.paddingTop : '0px';
        const startPadBottom = startCs ? startCs.paddingBottom : '0px';
        stopDrawerAnim();
        panel.hidden = false;
        const endHeight = panel.getBoundingClientRect?.().height || panel.offsetHeight || 0;
        if (!(endHeight > 0)) return;
        const endCs = win.getComputedStyle(panel);
        const endPadTop = endCs.paddingTop || '10px';
        const endPadBottom = endCs.paddingBottom || '10px';
        const endBorder = endCs.borderBottomWidth || '1px';
        panel.style.overflow = 'hidden';
        drawerAnim = panel.animate([
          { height: `${startHeight}px`, opacity: startOpacity, paddingTop: startPadTop, paddingBottom: startPadBottom, borderBottomWidth: wasVisible ? endBorder : '0px' },
          { height: `${endHeight}px`, opacity: 1, paddingTop: endPadTop, paddingBottom: endPadBottom, borderBottomWidth: endBorder },
        ], { duration: 220, easing: 'cubic-bezier(.22, 1, .36, 1)' });
        if (groups && typeof groups.animate === 'function') {
          drawerGroupsAnim = groups.animate([
            { opacity: wasVisible ? startOpacity : 0, transform: 'translateY(-4px)' },
            { opacity: 1, transform: 'translateY(0)' },
          ], { duration: 220, easing: 'cubic-bezier(.22, 1, .36, 1)' });
        }
        const finish = () => {
          if (token !== drawerToken) return;
          drawerAnim = null;
          drawerGroupsAnim = null;
          clearDrawerStyle();
        };
        drawerAnim.onfinish = finish;
        drawerAnim.oncancel = finish;
      } else {
        const startHeight = panel.getBoundingClientRect?.().height || panel.offsetHeight || 0;
        if (!(startHeight > 0)) {
          stopDrawerAnim();
          panel.hidden = true;
          return;
        }
        const cs = win.getComputedStyle(panel);
        const startOpacity = parseFloat(cs.opacity);
        const padTop = cs.paddingTop || '10px';
        const padBottom = cs.paddingBottom || '10px';
        const borderBottom = cs.borderBottomWidth || '1px';
        stopDrawerAnim();
        panel.style.overflow = 'hidden';
        drawerAnim = panel.animate([
          { height: `${startHeight}px`, opacity: Number.isFinite(startOpacity) ? startOpacity : 1, paddingTop: padTop, paddingBottom: padBottom, borderBottomWidth: borderBottom },
          { height: '0px', opacity: 0, paddingTop: '0px', paddingBottom: '0px', borderBottomWidth: '0px' },
        ], { duration: 160, easing: 'cubic-bezier(.4, 0, .2, 1)' });
        if (groups && typeof groups.animate === 'function') {
          drawerGroupsAnim = groups.animate([
            { opacity: 1, transform: 'translateY(0)' },
            { opacity: 0, transform: 'translateY(-4px)' },
          ], { duration: 150, easing: 'cubic-bezier(.4, 0, .2, 1)' });
        }
        drawerAnim.onfinish = () => {
          if (token !== drawerToken) return;
          drawerAnim = null;
          drawerGroupsAnim = null;
          panel.hidden = true;
          clearDrawerStyle();
        };
      }
    };
    const clearDownloads = () => {
      for (const link of downloads.splice(0)) {
        if (link.href?.startsWith('blob:')) win.URL?.revokeObjectURL?.(link.href);
        link.remove?.();
      }
    };
    const setExportStatus = (message, state = 'running') => {
      if (!exportStatus) return;
      exportStatus.textContent = message;
      exportStatus.dataset.state = state;
    };
    if (field('review-version')) field('review-version').textContent = `版本 ${namespace.ui.reviewVersion()}`;
    if (token && !readOnly) token.value = api?.token || '';
    if (remember) remember.checked = Boolean(token?.value);
    if (readOnly && toggle) toggle.hidden = true;
    toggle?.addEventListener('click', () => setDrawerOpen(!drawerOpen));
    const controls = [...(panel?.querySelectorAll('[data-setting]') || [])];
    const resetButtons = [...(panel?.querySelectorAll('[data-reset-group]') || [])];
    const syncControls = () => {
      for (const control of controls) {
        if (control.type === 'checkbox') control.checked = settings[control.dataset.setting];
        else control.value = settings[control.dataset.setting];
      }
      for (const button of resetButtons) {
        const keys = GROUP_KEYS[button.dataset.resetGroup] || [];
        button.disabled = readOnly || keys.every(key => settings[key] === DEFAULT[key]);
      }
    };
    const change = (key, value) => {
      Object.assign(settings, saveSettings({ ...settings, [key]: value }));
      if (key === 'topologyBaseUrl') namespace.topology?.configure(settings.topologyBaseUrl);
      syncControls();
      onChange(key);
    };
    syncControls();
    for (const control of controls) control.addEventListener('change', () => {
      change(control.dataset.setting, control.type === 'checkbox' ? control.checked : control.value);
    });
    for (const button of resetButtons) button.addEventListener('click', () => {
      if (readOnly) return;
      const keys = GROUP_KEYS[button.dataset.resetGroup] || [];
      const changed = keys.filter(key => settings[key] !== DEFAULT[key]);
      if (!changed.length) return;
      const patch = {};
      for (const key of changed) patch[key] = DEFAULT[key];
      Object.assign(settings, saveSettings({ ...settings, ...patch }));
      syncControls();
      for (const key of changed) onChange(key);
    });
    action('save-token')?.addEventListener('click', () => {
      if (readOnly) return;
      if (!remember?.checked) api?.clearToken?.();
      api?.setToken?.(token?.value, Boolean(remember?.checked));
      if (token) token.value = api?.token || '';
      onTokenChange();
    });
    action('clear-token')?.addEventListener('click', () => {
      if (readOnly) return;
      api?.clearToken?.();
      if (token) token.value = '';
      if (remember) remember.checked = false;
      onTokenChange();
    });
    exportButton?.addEventListener('click', async () => {
      if (request || destroyed || readOnly) return;
      const controller = request = new AbortController();
      exportButton.disabled = true;
      if (cancelButton) cancelButton.hidden = false;
      clearDownloads();
      setExportStatus('正在准备导出…');
      try {
        const files = [];
        const result = await runReviewExport({ window: win, api, exporter, sentences,
          projectId: api.projectId, signal: controller.signal, exportUntranslatedParts: settings.exportUntranslatedParts,
          aipe: settings.exportAipe ? deps.batchImport : null,
          onProgress: progress => { if (!destroyed && !controller.signal.aborted) setExportStatus(progress.message); },
          download: (name, text) => files.push({ name, text }),
        });
        if (destroyed) return;
        if (controller.signal.aborted) { setExportStatus('已取消导出。', 'cancelled'); return; }
        const partial = Boolean(result.failures?.length) || result.status === 'PARTIAL';
        const destination = result.mode === 'directory' ? `已写入 ${result.directoryName}` : 'TXT 已准备，可点击下载';
        setExportStatus(partial ? `导出不完整。${destination}` : destination, partial ? 'partial' : 'done');
        for (const { name, text } of files) {
          const link = exporter.createDownloadLink?.(doc, win, name, text, exportStatus);
          if (link) downloads.push(link);
        }
      } catch (error) {
        if (destroyed) return;
        if (controller.signal.aborted || error?.name === 'AbortError') setExportStatus('已取消导出。', 'cancelled');
        else setExportStatus(`导出失败：${error?.message || error}`, 'error');
      } finally {
        request = null;
        if (!destroyed) {
          exportButton.disabled = false;
          if (cancelButton) cancelButton.hidden = true;
        }
      }
    });
    cancelButton?.addEventListener('click', () => request?.abort());
    return { change, setApiStatus(message, error) {
      if (status && status.textContent !== message) status.textContent = message;
      if (status && status.dataset.error !== String(Boolean(error))) status.dataset.error = String(Boolean(error));
    }, destroy() { destroyed = true; drawerToken += 1; stopDrawerAnim(); request?.abort(); clearDownloads(); } };
  }

  const api = { SETTINGS_KEY, DEFAULT, storage, normalizeSettings, loadSettings, saveSettings, runReviewExport, markup, mount };
  namespace.uiSettings = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
  if (root.document) namespace.ui?.installLifecycle();
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

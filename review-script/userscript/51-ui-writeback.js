// sorcery-paratranz-review:module=51-ui-writeback
(function (root) {
  'use strict';
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const DRAFTS_KEY = 'sorcery-paratranz-writeback-drafts';
  const markup = `<div class="pt-writeback-actions" data-writeback-actions hidden>
    <button class="pt-button-secondary" type="button" data-action="aipe-import" title="也可将 TXT 拖入面板">导入 TXT 草稿</button>
    <input data-field="aipe-file" type="file" accept=".txt" hidden>
    <span data-field="aipe-status" role="status"></span>
    <button class="pt-button-primary" type="button" data-action="writeback-preview" disabled>预览写回</button>
  </div><div class="pt-writeback-dialog" data-field="writeback-dialog" hidden>
    <section class="pt-writeback-dialog-content" role="dialog" aria-modal="true" aria-label="写回确认">
      <header class="pt-writeback-dialog-header">
        <h3 class="pt-writeback-dialog-title">确认写回</h3>
        <button class="pt-icon-button pt-writeback-close" type="button" data-action="writeback-close" aria-label="关闭">×</button>
      </header>
      <div class="pt-writeback-dialog-scroll">
        <div class="pt-writeback-status" data-field="writeback-status" role="status"></div>
        <div class="pt-writeback-assignments" data-field="writeback-assignments" hidden></div>
        <div class="pt-writeback-preview" data-field="writeback-preview"></div>
      </div>
      <footer class="pt-writeback-dialog-footer">
        <button class="pt-button-primary" type="button" data-action="writeback-apply" disabled>确认</button>
      </footer>
    </section>
  </div>`;

  const modeFor = (sentence, value) => sentence?.kind === 'template' && /⟦[^⟧]+⟧/.test(value) ? 'template' : 'complete';
  const translationOf = row => String(row?.translation ?? row?.translated ?? '');
  const targetOf = update => String(update?.translation ?? update?.value ?? '');
  const idOf = update => Number(namespace.core.rowIdentity(update?.row).id || update?.id);

  async function writebackUpdates(api, updates, session, onSaved) {
    const ids = updates.map(idOf);
    if (ids.some(id => !Number.isSafeInteger(id) || id <= 0) || new Set(ids).size !== ids.length) {
      throw new Error('写回需要唯一的有效词条 ID');
    }
    if (updates.some(update => Number(update.row?.stage) === 5)) throw new Error('词条已审核，未提交译文。');
    const outcomes = [];
    for (let start = 0; start < updates.length; start += 3) {
      const batch = updates.slice(start, start + 3);
      const results = await Promise.allSettled(batch.map(async (update, offset) => {
        const id = ids[start + offset];
        const baseline = update.baseline ?? translationOf(update.row);
        const result = await api.saveStringAsCurrentUser({ id, baseline }, targetOf(update), session);
        if (!result?.writebackReceipt?.accountName) {
          throw Object.assign(new Error('服务器未确认修改账号，请刷新核对结果。'), { uncertain: true });
        }
        return result;
      }));
      for (const [offset, result] of results.entries()) {
        const update = batch[offset];
        outcomes.push({ update, ...result });
        if (result.status === 'fulfilled') onSaved?.(update, result.value);
      }
      if (results.some(result => result.status === 'rejected')) {
        for (const update of updates.slice(start + batch.length)) outcomes.push({ update, status: 'skipped' });
        break;
      }
    }
    return outcomes;
  }

  function fillTargetMatches(target, editor, core = namespace.core) {
    if (!target || !editor) return false;
    if (target === editor) return true;
    const a = core.rowIdentity(target);
    const b = core.rowIdentity(editor);
    const file = row => String(row.fileId ?? row.file_id ?? row.__fileId ?? row.file?.id ?? '');
    if (a.id && b.id && a.id !== b.id) return false;
    if (a.key && b.key && a.key !== b.key) return false;
    if (a.original && b.original && a.original.trim() !== b.original.trim()) return false;
    if (file(target) && file(editor) && file(target) !== file(editor)) return false;
    if (a.index !== null && b.index !== null && a.index !== b.index) return false;
    if (a.id && b.id) return true;
    return Boolean(a.key && b.key && a.original && b.original
      && (a.index === null || b.index !== null || file(target) && file(target) === file(editor)));
  }

  function mount({ host, window: win, document: doc, deps, settings, readOnly,
    currentRow, resolveUpdateRow, baselineForRow, onSaved, afterSave, onEditorMode }) {
    const { core, site, api, writeback, owner, assignmentUi } = deps;
    const field = name => host.querySelector(`[data-field="${name}"]`);
    const action = name => host.querySelector(`[data-action="${name}"]`);
    const editor = field('translation');
    const actions = host.querySelector('[data-writeback-actions]');
    const preview = action('writeback-preview');
    const apply = action('writeback-apply');
    const dialog = field('writeback-dialog');
    const dialogContent = dialog?.querySelector?.('.pt-writeback-dialog-content');
    const details = field('writeback-preview');
    const assignmentHost = field('writeback-assignments');
    const status = field('writeback-status');
    const project = String(api?.projectId ?? namespace.ui?.projectFromLocation(win.location));
    const batch = deps.batchImport;
    let importing = 0;
    const storage = namespace.uiSettings.storage;
    let sentence = null;
    let complete = '';
    let draft = null;
    let plan = null;
    let cards = null;
    let confirmed = [];
    let composing = false;
    let submitting = false;
    let editable = false;
    let destroyed = false;
    let applied = null;
    let draftTimer = null;
    let dialogAnim = null;
    let contentAnim = null;
    let dialogToken = 0;

    const canAnimateDialog = () => Boolean(dialog && typeof dialog.animate === 'function'
      && !win?.matchMedia?.('(prefers-reduced-motion: reduce)')?.matches);
    const stopDialogAnim = () => {
      dialogAnim?.cancel?.();
      contentAnim?.cancel?.();
      dialogAnim = null;
      contentAnim = null;
    };
    const setStatus = (message, state = '') => {
      if (status) { status.textContent = message; status.dataset.state = state; }
    };
    const hide = (animate = false) => {
      dialogToken += 1;
      const token = dialogToken;
      stopDialogAnim();
      cards?.destroy();
      cards = null;
      confirmed = [];
      plan = null;
      importing++;
      if (apply) apply.textContent = '确认';
      if (notice?.textContent === '正在核对原句…') notice.textContent = '';
      if (!dialog || dialog.hidden) return;
      if (!animate || !canAnimateDialog()) {
        dialog.hidden = true;
        return;
      }
      dialogAnim = dialog.animate(
        [{ opacity: 1 }, { opacity: 0 }],
        { duration: 150, easing: 'cubic-bezier(.4, 0, .2, 1)' },
      );
      if (dialogContent && typeof dialogContent.animate === 'function') {
        contentAnim = dialogContent.animate(
          [{ opacity: 1, transform: 'translateY(0) scale(1)' }, { opacity: 0, transform: 'translateY(6px) scale(.985)' }],
          { duration: 150, easing: 'cubic-bezier(.4, 0, .2, 1)' },
        );
      }
      dialogAnim.onfinish = () => {
        if (token !== dialogToken) return;
        dialogAnim = null;
        contentAnim = null;
        dialog.hidden = true;
      };
    };
    const destroy = () => { destroyed = true; win.clearTimeout?.(draftTimer); hide(false); };
    const scopedDrafts = () => storage.get(DRAFTS_KEY, {}) || {};
    const identity = row => core.rowIdentityKey(row, 'draft');
    function saveDrafts(updates) {
      const store = scopedDrafts();
      const entries = { ...store[project] };
      for (const { row, ...update } of updates) {
        const key = identity(row);
        entries[key] = { identity: key, current: translationOf(row), translation: targetOf(update), savedAt: Date.now() };
      }
      if (!storage.set(DRAFTS_KEY, { ...store, [project]: entries })) {
        setStatus('本地草稿保存失败，请检查脚本存储空间后重试', 'error');
        return;
      }
      if (plan.batch) {
        const hint = settings.writebackSubmitMode === 'draft' ? '' : '，切换到「译文框草稿」后可使用';
        notice.textContent = '已生成 ' + updates.length + ' 条本地草稿' + hint;
      }
      hide();
      applied = null;
      applyDraft();
    }

    function applyDraft(retry = true) {
      if (destroyed || readOnly || !settings.reverseMappingEnabled || settings.writebackSubmitMode !== 'draft') return;
      const row = currentRow();
      if (!row || Number(row.stage) === 5 || applied === row) return;
      const entry = scopedDrafts()[project]?.[identity(row)];
      if (typeof entry?.translation !== 'string') return;
      const native = site.currentEditorRow?.(doc) || site.currentEditorState?.(doc);
      if (!native?.control || !fillTargetMatches(row, native, core) || resolveUpdateRow(native) !== row) {
        if (retry && draftTimer === null) draftTimer = win.setTimeout?.(() => {
          draftTimer = null;
          applyDraft(false);
        }, 40) ?? null;
        return;
      }
      if (translationOf(native) !== entry.translation && translationOf(native) !== entry.current) return;
      applied = row;
      if (translationOf(native) === entry.translation) return;
      native.control.value = entry.translation;
      native.control.dispatchEvent(new win.Event('input', { bubbles: true }));
    }

    function show(nextSentence, chinese) {
      const previous = sentence;
      if (previous !== nextSentence || complete !== chinese) {
        const sameOwner = previous && nextSentence && core.sameRow(previous.row, nextSentence.row);
        if (!sameOwner || !composing) { draft = null; composing = false; }
        sentence = nextSentence;
        complete = chinese;
        if (!submitting) hide();
      }
      const enabled = Boolean(!readOnly && settings.reverseMappingEnabled && sentence && sentence.kind !== 'fallback');
      const rows = sentence?.rows || [];
      editable = Boolean(enabled && (sentence.kind !== 'template' || !owner?.rootTemplate
        || owner.rootTemplate(sentence, rows).available || writeback?.exactLeafGroupAvailable?.(sentence, rows)));
      if (actions) actions.hidden = !editable;
      if (notice && previous !== nextSentence) notice.textContent = '';
      const importButton = action('aipe-import');
      if (importButton) importButton.hidden = !editable;
      if (preview) preview.hidden = !editable;
      if (editor) {
        editor.dataset.writebackEditor = String(editable);
        editor.setAttribute('contenteditable', String(editable));
        editor.setAttribute('aria-readonly', String(!editable));
        if (editable && !composing && editor.textContent !== (draft ?? complete)) editor.textContent = draft ?? complete;
      }
      if (preview) preview.disabled = !editable || composing || !(draft ?? complete).trim();
      onEditorMode?.(editable);
    }

    function readInput() {
      return String(editor?.innerText ?? editor?.textContent ?? '').replace(/\r\n?/g, '\n');
    }

    function compute(assignments = []) {
      const rows = sentence?.rows || [];
      const result = writeback.reverseMapInput(sentence, rows, draft ?? complete, modeFor(sentence, draft ?? complete), {
        assignmentMode: 'compatible', ...(assignments.length ? { assignments } : {}),
      });
      const pending = (result?.updates || []).filter(update => translationOf(update.row) !== targetOf(update));
      const updates = pending.map(update => {
        const row = resolveUpdateRow(update.row);
        return row ? { ...update, row, baseline: baselineForRow(row) } : null;
      });
      return { result, updates: updates.filter(Boolean), missing: updates.includes(null) };
    }

    function refreshPlan() {
      const assignments = cards?.valid ? cards.getAssignments() : [];
      const scopes = new Set(assignments.map(item => item.parentPath || ''));
      const accepted = [...confirmed.filter(item => !scopes.has(item.parentPath || '')), ...assignments];
      try {
        plan = compute(accepted);
      } catch (error) {
        if (apply) apply.disabled = true;
        setStatus(error?.message || '无法生成写回计划', 'error');
        return;
      }
      const { result, updates, missing } = plan;
      const blocked = missing || updates.some(update => Number(update.row.stage) === 5);
      const diagnostics = result?.diagnostics || [];
      const choices = result?.assignmentChoices || [];
      if (apply) apply.disabled = submitting || !result?.ok || !updates.length || blocked || diagnostics.length > 0;
      renderChanges(updates);
      const diagnostic = diagnostics.map((item, index) => item.summary || writeback.templateDiagnostic?.(item, index)).filter(Boolean).join('；');
      setStatus(blocked ? (missing ? '词条身份已变化，请重新预览。' : '词条已审核')
        : diagnostic || (updates.length ? '' : '没有需要写回的修改。'), blocked || diagnostics.length ? 'error' : '');
      if (!result?.ok && choices.length && !blocked && assignmentUi?.mountPreselectionCards) {
        const key = core.compositeKey(...choices.map(item => `${item.parentPath || ''}:${item.groupIndex ?? ''}`));
        if (assignments.length && cards?.choiceKey !== key) confirmed = accepted;
        if (!cards || cards.choiceKey !== key) {
          cards?.destroy();
          if (assignmentHost) assignmentHost.hidden = false;
          cards = assignmentUi.mountPreselectionCards(assignmentHost, choices, { document: doc, onChange: refreshPlan });
          cards.choiceKey = key;
        }
      } else if (result?.ok && assignments.length) confirmed = accepted;
    }

    function renderChanges(updates) {
      details?.replaceChildren();
      const display = writeback.previewPlan?.({ updates }) || [];
      for (const item of display) {
        if (!item.changed) continue;
        const card = doc.createElement('article');
        card.className = 'pt-writeback-update-card';
        const label = doc.createElement('span');
        label.className = 'pt-writeback-entry-label';
        label.textContent = String(item.source ?? '');
        const diff = doc.createElement('div');
        diff.className = 'pt-writeback-diff';
        const before = doc.createElement('span');
        before.className = 'pt-writeback-before';
        before.textContent = item.current ? String(item.current) : '（空）';
        if (!item.current) before.dataset.empty = 'true';
        const arrow = doc.createElement('span');
        arrow.className = 'pt-writeback-arrow';
        arrow.setAttribute?.('aria-hidden', 'true');
        arrow.textContent = '→';
        const after = doc.createElement('span');
        after.className = 'pt-writeback-after';
        after.textContent = item.next ? String(item.next) : '（空）';
        if (!item.next) after.dataset.empty = 'true';
        diff.append(before, arrow, after);
        card.append(label, diff);
        details?.appendChild(card);
      }
    }

    const notice = field('aipe-status');
    const picker = field('aipe-file');
    async function importFile(file) {
      if (!editable || submitting || !file || !batch) return;
      if (!/\.txt$/i.test(file.name)) { notice.textContent = '请选择 TXT 文件'; return; }
      hide();
      const token = importing;
      notice.textContent = '正在核对原句…';
      try {
        const result = await batch.preview(await file.text(), project, deps);
        if (destroyed || token !== importing) return;
        plan = { batch: true, updates: result.updates };
        dialog.hidden = false;
        assignmentHost.hidden = true;
        apply.disabled = !result.updates.length;
        apply.textContent = '生成本地草稿';
        renderChanges(result.updates);
        setStatus('通过 ' + result.accepted + ' 句，变更 ' + result.updates.length + ' 条，拦截 ' + result.errors.length + ' 句');
        for (const message of result.errors) {
          const line = doc.createElement('p');
          line.textContent = message;
          details.appendChild(line);
        }
      } catch (error) {
        if (token === importing) notice.textContent = error.message;
      } finally {
        if (notice.textContent === '正在核对原句…' && token === importing) notice.textContent = '';
      }
    }
    action('aipe-import')?.addEventListener('click', () => picker.click());
    picker?.addEventListener('change', () => { void importFile(picker.files[0]); picker.value = ''; });
    host.addEventListener('dragover', event => {
      if (editable && event.dataTransfer?.types.includes('Files')) event.preventDefault();
    });
    host.addEventListener('drop', event => {
      if (!editable || !event.dataTransfer?.files.length) return;
      event.preventDefault();
      return importFile(event.dataTransfer.files[0]);
    });
    editor?.addEventListener('paste', event => {
      if (!editable || !event.clipboardData) return;
      const raw = event.clipboardData.getData('text/plain').replace(/\r\n?/g, '\n');
      event.preventDefault();
      let clean;
      try { clean = batch.single(raw, sentence.row, project); }
      catch (error) { notice.textContent = error.message; return; }
      const value = writeback.normalizeSmartPaste(clean);
      const selection = win.getSelection?.();
      if (selection?.rangeCount && editor.contains(selection.anchorNode)) {
        const range = selection.getRangeAt(0);
        range.deleteContents();
        const text = doc.createTextNode(value);
        range.insertNode(text);
        selection.collapse(text, value.length);
      } else editor.textContent = value;
      editorChanged();
    });

    function editorChanged() {
      if (composing || !editable || destroyed) return;
      draft = readInput();
      hide();
      preview.disabled = !draft.trim();
    }

    editor?.addEventListener('compositionstart', () => {
      if (!editable) return;
      composing = true;
      hide();
      if (preview) preview.disabled = true;
    });
    editor?.addEventListener('compositionend', () => { composing = false; editorChanged(); });
    editor?.addEventListener('input', event => { if (!event.isComposing) editorChanged(); });
    preview?.addEventListener('click', () => {
      if (!editable || composing || submitting || destroyed) return;
      hide(false);
      dialog.hidden = false;
      if (assignmentHost) assignmentHost.hidden = true;
      refreshPlan();
      if (canAnimateDialog()) {
        const token = ++dialogToken;
        dialogAnim = dialog.animate(
          [{ opacity: 0 }, { opacity: 1 }],
          { duration: 200, easing: 'cubic-bezier(.22, 1, .36, 1)' },
        );
        if (dialogContent && typeof dialogContent.animate === 'function') {
          contentAnim = dialogContent.animate(
            [{ opacity: 0, transform: 'translateY(8px) scale(.985)' }, { opacity: 1, transform: 'translateY(0) scale(1)' }],
            { duration: 200, easing: 'cubic-bezier(.22, 1, .36, 1)' },
          );
        }
        dialogAnim.onfinish = () => {
          if (token !== dialogToken) return;
          dialogAnim = null;
          contentAnim = null;
        };
      }
      apply?.focus?.();
    });
    action('writeback-close')?.addEventListener('click', () => hide(true));
    dialog?.addEventListener('click', event => { if (event.target === dialog && !submitting) hide(true); });
    dialog?.addEventListener('keydown', event => { if (event.key === 'Escape') hide(true); });
    apply?.addEventListener('click', async () => {
      if (!editable || !plan || apply.disabled || submitting || destroyed) return;
      if (plan.batch) return saveDrafts(plan.updates);
      refreshPlan();
      if (!plan || apply.disabled) return;
      const updates = plan.updates;
      if (settings.writebackSubmitMode === 'draft') return saveDrafts(updates);
      submitting = true;
      apply.disabled = true;
      setStatus('正在提交译文…');
      const account = site.currentUserIdentity?.(doc);
      const session = {
        requestAsCurrentUser: site.requestAsCurrentUser,
        currentUserIdentity() {
          const current = site.currentUserIdentity?.(doc);
          return account?.id != null && String(current?.id) === String(account.id) ? current : null;
        },
      };
      try {
        const outcomes = await writebackUpdates(api, updates, session, onSaved);
        if (destroyed) return;
        afterSave();
        const failures = outcomes.filter(item => item.status !== 'fulfilled');
        details?.replaceChildren();
        for (const [index, item] of outcomes.entries()) {
          const line = doc.createElement('p');
          line.className = 'pt-writeback-outcome';
          line.dataset.state = item.status === 'fulfilled' ? 'done' : item.status === 'skipped' ? 'skipped' : 'error';
          const label = item.status === 'fulfilled' ? `已由 ${item.value.writebackReceipt.accountName} 更新`
            : item.status === 'skipped' ? '未提交' : item.reason?.message || '提交失败';
          line.textContent = `词条 ${index + 1}：${label}`;
          details?.appendChild(line);
        }
        setStatus(failures.length ? '部分词条尚未提交，请检查结果。' : '译文已更新。', failures.length ? 'error' : 'done');
      } catch (error) {
        if (!destroyed) setStatus(error?.message || '写回失败。', 'error');
      } finally {
        submitting = false;
        plan = null;
      }
    });

    return { show, hide, destroy, applyDraft, get editable() { return editable; },
      selectionChanged() { applied = null; if (!submitting) hide(); applyDraft(); } };
  }

  const api = { DRAFTS_KEY, markup, mount, fillTargetMatches, writebackUpdates };
  namespace.uiWriteback = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis));

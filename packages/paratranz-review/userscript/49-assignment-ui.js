// sorcery-paratranz-review:module=49-assignment-ui
(function installAssignmentUi(root, factory) {
  'use strict';
  const api = factory(root);
  if (root) {
    const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
    namespace.assignmentUi = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow
  : (typeof window !== 'undefined' ? window : globalThis), function createAssignmentUi(root) {
  'use strict';
  const { splitAlternatives } = root.SorceryParaTranz?.sentences || require('./30-sentences.js');

  function resolveDocument(options, host) {
    return options?.document || host?.ownerDocument
      || (typeof document !== 'undefined' ? document : null);
  }

  function appendText(documentLike, parent, value, className) {
    const element = documentLike.createElement('span');
    if (className) element.className = className;
    element.textContent = String(value ?? '');
    parent.appendChild(element);
    return element;
  }

  // This surface deals in whole choice groups. Source cards keep their
  // position, while target groups move only across structurally compatible
  // cards. Exact candidate references are retained solely in this closure.
  function mountPreselectionCards(host, choices, options = {}) {
    const documentLike = resolveDocument(options, host);
    if ((choices || []).length && choices.every(choice => choice.fullNestedAssignments === true)) {
      const element = documentLike.createElement('section');
      element.className = 'pt-preselection-nested-parent';
      const controllers = choices.map((choice, index) => {
        const parentCard = documentLike.createElement('article');
        parentCard.className = 'pt-preselection-parent-card';
        appendText(documentLike, parentCard, `模板 ${index + 1}`, 'pt-preselection-source');
        element.appendChild(parentCard);
        const branchChoices = (choice.branches || []).map(branch => ({
          displayText: branch.displayText,
          candidates: (choice.candidates || []).map((candidate, slotIndex) => ({
            ...candidate, rootSlotRef: undefined, parentPath: `nested-ui-${index}`, slotIndex,
          })).filter(candidate => !Array.isArray(branch.compatibleCandidateRefs)
            || branch.compatibleCandidateRefs.includes(candidate.candidateRef)),
        }));
        return mountPreselectionCards(parentCard, branchChoices, { ...options, onChange: () => options.onChange?.({ reason: 'order' }) });
      });
      host.appendChild(element);
      return { element, get valid() { return controllers.every(controller => controller.valid); },
        getAssignments() { return controllers.map((controller, index) => ({
          parentPath: choices[index].parentPath, groupIndex: choices[index].groupIndex,
          nestedBranches: controller.getAssignments().map(item => ({
            branchIndex: choices[index].branches[item.groupIndex].branchIndex, candidateRef: item.candidateRef,
          })),
        })); },
        destroy() { controllers.forEach(controller => controller.destroy()); element.remove?.(); } };
    }
    if ((choices || []).some(choice => choice.candidates?.some(candidate => candidate.rootSlotRef))) {
      const element = documentLike.createElement('section');
      element.className = 'pt-preselection-nested-parent';
      choices.forEach((choice, groupIndex) => {
        const card = documentLike.createElement('article');
        card.className = 'pt-preselection-parent-card';
        appendText(documentLike, card, `模板 ${groupIndex + 1}：嵌套结构无法完整对应`, 'pt-preselection-error');
        (choice.candidates || []).forEach(candidate => {
          const child = documentLike.createElement('div');
          child.className = 'pt-preselection-nested';
          appendText(documentLike, child, candidate.sourceText || '', 'pt-preselection-source');
          appendText(documentLike, child, candidate.displayText || '', 'pt-preselection-target');
          card.appendChild(child);
        });
        element.appendChild(card);
      });
      host.appendChild(element);
      // The legacy nested-owner mapper accepts only a single child choice.
      // It cannot account for every edited alternative, so this UI must not
      // manufacture a full-branch confirmation from that partial contract.
      return { element, valid: false, getAssignments() { return []; }, destroy() { element.remove?.(); } };
    }
    const element = documentLike.createElement('section');
    element.className = 'pt-assignment-ui pt-preselection-ui';
    element.setAttribute?.('aria-label', '写回预选');
    const sources = new Map();
    (choices || []).forEach((choice, groupIndex) => {
      (choice.candidates || []).forEach(candidate => {
        const ref = candidate.slotRef || candidate.candidateRef;
        if (!ref) return;
        if (!sources.has(ref)) sources.set(ref, { ref, candidate, entries: new Map() });
        sources.get(ref).entries.set(groupIndex, candidate);
      });
    });
    const cards = [...sources.values()].sort((a, b) => (a.candidate.slotIndex ?? 0) - (b.candidate.slotIndex ?? 0));
    let order = choices.map((_, index) => index);
    let active = 0;
    let pointerDrag = null;
    let destroyed = false;
    const handles = [];
    const nodes = [];
    const view = documentLike.defaultView;
    const reducedMotion = () => Boolean(view?.matchMedia?.('(prefers-reduced-motion: reduce)').matches);
    const animations = new Set();
    const shifts = new Map();
    function animate(node, frames, duration = 180, easing = 'cubic-bezier(.2,.8,.2,1)') {
      if (reducedMotion() || !node?.animate) return null;
      const animation = node.animate(frames, { duration, easing });
      animations.add(animation);
      animation.finished.then(() => animations.delete(animation), () => animations.delete(animation));
      return animation;
    }
    const parent = card => card.candidate.parentPath || String(card.candidate.ownerPath || 'root').replace(/\/slot:\d+$/, '');
    const count = card => card.candidate.leafCount ?? card.candidate.leafOccurrences?.length ?? 1;
    const structure = card => {
      const occurrences = card.candidate.leafOccurrences;
      if (Array.isArray(occurrences) && occurrences.length) {
        return occurrences.map(item => `${item.empty ? 'e' : 'v'}${item.nested ? 'n' : ''}`).join(',');
      }
      return String(card.candidate.structureFingerprint || card.candidate.branchStructure || '');
    };
    const batchKey = card => `${parent(card)}\u0000${count(card)}\u0000${structure(card)}`;
    const batchByKey = new Map();
    cards.forEach((card, position) => {
      const key = batchKey(card);
      if (!batchByKey.has(key)) batchByKey.set(key, { key, count: count(card), parentPath: parent(card), positions: [] });
      batchByKey.get(key).positions.push(position);
    });
    const batches = [...batchByKey.values()].filter(batch => batch.positions.length > 1);
    let currentBatch = 0;
    const confirmedBatches = new Set();
    const detailedOrders = new Map();
    const detailedMode = options.displayMode === 'detailed';
    const choiceLeaves = choice => splitAlternatives(choice?.raw ?? choice?.displayText).map(value => value.trim());
    const peers = index => cards.map((card, position) => ({ card, position }))
      .filter(({ card }) => batchKey(card) === batchKey(cards[index]));
    const matchingValid = next => cards.length === choices.length && cards.every((card, index) => card.entries.has(next[index]));
    const allBatchesConfirmed = () => matchingValid(order) && confirmedBatches.size === batches.length;
    const valid = next => matchingValid(next) && confirmedBatches.size === batches.length;
    if (!valid(order) && cards.length === choices.length) {
      const match = (index, used, path) => {
        if (index === cards.length) return path;
        for (const group of cards[index].entries.keys()) {
          if (used.has(group)) continue;
          const result = match(index + 1, new Set([...used, group]), [...path, group]);
          if (result) return result;
        }
        return null;
      };
      order = match(0, new Set(), []) || order;
    }
    const assignments = () => cards.map((card, index) => {
      const groupIndex = order[index];
      const candidate = card.entries.get(groupIndex);
      return candidate ? { groupIndex, parentPath: candidate.parentPath, token: candidate.token, slotRef: candidate.slotRef,
        candidateRef: candidate.candidateRef, ownerPath: candidate.ownerPath,
        ownerRef: candidate.ownerRef,
        texts: detailedMode ? (detailedOrders.get(candidate.slotRef || candidate.candidateRef) || choiceLeaves(choices[groupIndex]))
          .filter(value => String(value).trim() && String(value).trim() !== '∅').slice() : [] } : null;
    }).filter(Boolean).sort((a, b) => a.groupIndex - b.groupIndex);
    function movedOrder(from, to) {
      if (destroyed || !cards[from] || !cards[to]) return null;
      const positions = peers(from).map(item => item.position);
      if (!positions.includes(to)) return null;
      const values = positions.map(index => order[index]);
      const [value] = values.splice(positions.indexOf(from), 1);
      values.splice(positions.indexOf(to), 0, value);
      const next = order.slice();
      positions.forEach((position, index) => { next[position] = values[index]; });
      return matchingValid(next) ? next : null;
    }
    function move(from, to) {
      if (pointerDrag || from === to) return false;
      const next = movedOrder(from, to);
      if (!next) return false;
      order = next;
      const batchIndex = batches.findIndex(batch => batch.positions.includes(from));
      for (let index = Math.max(0, batchIndex); index < batches.length; index += 1) confirmedBatches.delete(index);
      active = to; render(); handles[active]?.focus?.();
      options.onChange?.({ reason: 'order', assignments: assignments(), valid: allBatchesConfirmed() });
      return true;
    }
    function confirmBatch() {
      if (!matchingValid(order) || !batches.length) return false;
      confirmedBatches.add(currentBatch);
      if (currentBatch < batches.length - 1) currentBatch += 1;
      render();
      options.onChange?.({ reason: 'batch-confirmed', assignments: assignments(), valid: allBatchesConfirmed() });
      return true;
    }
    function showBatch(index) {
      if (!batches.length) return false;
      currentBatch = Math.max(0, Math.min(batches.length - 1, index));
      render();
      return true;
    }
    function render() {
      element.replaceChildren(); handles.length = 0; nodes.length = 0;
      element.dataset.cardMode = detailedMode ? 'detailed' : 'simple';
      const matched = matchingValid(order);
      if (!matched) {
        appendText(documentLike, element, '分支无法完整对应', 'pt-preselection-error');
        const unmatched = documentLike.createElement('div');
        unmatched.className = 'pt-preselection-unmatched';
        appendText(documentLike, unmatched, '待对应译文', 'pt-preselection-source');
        choices.forEach(choice => appendText(documentLike, unmatched, choice.displayText || choice.raw || '（空）', 'pt-preselection-target'));
        element.appendChild(unmatched);
      }
      if (batches.length) {
        const heading = documentLike.createElement('header');
        heading.className = 'pt-preselection-batch-heading';
        const batchTitle = documentLike.createElement('strong');
        batchTitle.textContent = `第 ${currentBatch + 1} / ${batches.length} 组 · ${batches[currentBatch].count} 个叶槽`;
        const batchMeta = documentLike.createElement('span');
        batchMeta.textContent = batches[currentBatch].parentPath === 'root' ? '主模板' : '子模板';
        heading.append(batchTitle, batchMeta); element.appendChild(heading);
        const progress = documentLike.createElement('div');
        progress.className = 'pt-preselection-batch-progress';
        progress.setAttribute?.('role', 'progressbar');
        progress.setAttribute?.('aria-valuemin', '0'); progress.setAttribute?.('aria-valuemax', String(batches.length));
        progress.setAttribute?.('aria-valuenow', String(confirmedBatches.size));
        progress.style?.setProperty?.('--pt-batch-progress', String(Math.round(confirmedBatches.size / batches.length * 100)));
        const progressText = documentLike.createElement('span');
        progressText.textContent = `${confirmedBatches.size} / ${batches.length} 组已确认`;
        progress.appendChild(progressText); element.appendChild(progress);
      }
      const visiblePositions = batches.length ? batches[currentBatch].positions : cards.map((_card, index) => index);
      visiblePositions.forEach(index => {
        const card = cards[index];
        const node = documentLike.createElement('article');
        node.className = 'pt-preselection-card';
        node.dataset.preselectionCard = String(index);
        const handle = documentLike.createElement('button');
        handle.type = 'button'; handle.className = 'pt-preselection-handle';
        handle.textContent = '⠿'; handle.setAttribute?.('aria-label', `拖动槽位 ${index + 1}`);
        const movable = matched && peers(index).length > 1;
        handle.disabled = !movable;
        handle.draggable = false;
        handle.setAttribute?.('aria-disabled', String(!movable));
        handle.addEventListener?.('focus', () => { active = index; });
        node.draggable = false;
        node.addEventListener?.('pointerdown', event => {
          active = index; handle.focus?.();
          if (!movable || event.button !== 0 || event.isPrimary === false || pointerDrag) return;
          event.preventDefault?.(); event.stopPropagation?.();
          startDrag(event, index, node);
        });
        handle.addEventListener?.('keydown', event => {
          if (pointerDrag) return;
          if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
            event.preventDefault?.();
            const next = visiblePositions.indexOf(index) + (event.key === 'ArrowLeft' ? -1 : 1);
            active = visiblePositions[Math.max(0, Math.min(visiblePositions.length - 1, next))];
            handles[active]?.focus?.();
          } else if (/^[1-9]$/.test(String(event.key))) {
            event.preventDefault?.(); const target = peers(index)[Number(event.key) - 1]?.position;
            if (target != null) move(index, target);
          }
        });
        node.addEventListener?.('dragstart', event => event.preventDefault?.());
        node.addEventListener?.('lostpointercapture', event => {
          if (pointerDrag?.pointerId === event.pointerId) finishDrag(false);
        });
        const textBox = documentLike.createElement('div');
        textBox.className = 'pt-preselection-pair';
        appendText(documentLike, textBox, card.candidate.sourceText || `模板 ${index + 1}`, 'pt-preselection-source');
        if (matched) appendText(documentLike, textBox, choices[order[index]]?.displayText || choices[order[index]]?.raw || '（空）', 'pt-preselection-target');
        if (detailedMode && matched) {
          const sourceLeaves = (card.candidate.leafOccurrences || []).map(item => item.value || (item.empty ? '∅' : ''));
          const key = card.ref;
          const values = detailedOrders.get(key) || choiceLeaves(choices[order[index]]);
          if (!detailedOrders.has(key)) detailedOrders.set(key, values.slice());
          if (sourceLeaves.length === values.length && sourceLeaves.length > 1) {
            const detail = documentLike.createElement('div');
            detail.className = 'pt-preselection-detail-leaves';
            sourceLeaves.forEach((sourceValue, leafIndex) => {
              const mini = documentLike.createElement('div');
              mini.className = 'pt-preselection-detail-pair';
              const sourceLeaf = appendText(documentLike, mini, sourceValue || '∅（空槽）', 'pt-preselection-detail-leaf');
              sourceLeaf.dataset.language = 'en';
              const target = documentLike.createElement('button');
              target.type = 'button'; target.draggable = true;
              target.className = 'pt-preselection-detail-leaf'; target.dataset.language = 'zh';
              target.dataset.leafIndex = String(leafIndex); target.dataset.slotRef = key;
              target.textContent = values[leafIndex] || '∅（空槽）';
              target.draggable = Boolean(values[leafIndex] && values[leafIndex] !== '∅');
              target.setAttribute?.('aria-label', `中文叶项 ${leafIndex + 1}，拖动调整顺序`);
              target.addEventListener?.('pointerdown', event => event.stopPropagation?.());
              target.addEventListener?.('dragstart', event => {
                event.stopPropagation?.();
                event.dataTransfer?.setData?.('text/plain', `${key}:${leafIndex}`);
                if (event.dataTransfer) event.dataTransfer.effectAllowed = 'move';
              });
              target.addEventListener?.('dragover', event => { event.preventDefault?.(); event.stopPropagation?.(); });
              target.addEventListener?.('drop', event => {
                event.preventDefault?.(); event.stopPropagation?.();
                const payload = String(event.dataTransfer?.getData?.('text/plain') || '');
                const split = payload.lastIndexOf(':');
                if (split < 0 || payload.slice(0, split) !== key) return;
                const from = Number(payload.slice(split + 1)); const to = Number(target.dataset.leafIndex);
                if (!Number.isInteger(from) || !Number.isInteger(to) || from === to) return;
                if (!values[from] || values[from] === '∅' || !values[to] || values[to] === '∅') return;
                const next = values.slice(); const [value] = next.splice(from, 1); next.splice(to, 0, value);
                detailedOrders.set(key, next);
                const batchIndex = batches.findIndex(batch => batch.positions.includes(index));
                for (let batch = Math.max(0, batchIndex); batch < batches.length; batch += 1) confirmedBatches.delete(batch);
                render(); options.onChange?.({ reason: 'leaf-order', assignments: assignments(), valid: allBatchesConfirmed() });
              });
              mini.appendChild(target); detail.appendChild(mini);
            });
            textBox.appendChild(detail);
          }
        }
        const nested = card.candidate.nestedOwner?.children || [];
        nested.forEach((child, childIndex) => {
          const childCard = documentLike.createElement('div');
          childCard.className = 'pt-preselection-nested';
          appendText(documentLike, childCard, child.sourceText || `嵌套模板 ${childIndex + 1}`, 'pt-preselection-source');
          if (child.targetText) appendText(documentLike, childCard, child.targetText, 'pt-preselection-target');
          textBox.appendChild(childCard);
        });
        // Later batches retain their occurrence indices, including gaps for hidden slots.
        node.append(handle, textBox); handles[index] = handle; nodes[index] = node; element.appendChild(node);
      });
      if (batches.length) {
        const navigation = documentLike.createElement('nav');
        navigation.className = 'pt-preselection-batch-nav';
        const back = documentLike.createElement('button');
        back.type = 'button'; back.className = 'pt-button-tertiary'; back.textContent = '上一组';
        back.disabled = currentBatch === 0;
        back.addEventListener?.('click', () => showBatch(currentBatch - 1));
        const confirm = documentLike.createElement('button');
        confirm.type = 'button'; confirm.className = 'pt-button-primary';
        confirm.textContent = confirmedBatches.has(currentBatch) && currentBatch === batches.length - 1 ? '已确认全部' : '确认本组';
        confirm.disabled = !matched || (confirmedBatches.has(currentBatch) && currentBatch === batches.length - 1);
        confirm.addEventListener?.('click', confirmBatch);
        navigation.append(back, confirm); element.appendChild(navigation);
      }
    }

    function startDrag(event, index, node) {
      // A fresh grab takes over immediately from any settling ghost.
      const rect = node.getBoundingClientRect();
      animations.forEach(animation => animation.cancel()); animations.clear();
      shifts.forEach(animation => animation.cancel()); shifts.clear();
      const ghost = node.cloneNode(true);
      ghost.className = 'pt-preselection-card pt-preselection-ghost';
      ghost.removeAttribute('data-preselection-card');
      ghost.setAttribute('aria-hidden', 'true'); ghost.inert = true;
      Object.assign(ghost.style, { width: `${rect.width}px`, left: '0px', top: '0px', pointerEvents: 'none' });
      (element.closest?.('.pt-writeback-dialog') || host).appendChild(ghost);
      const placeholder = documentLike.createElement('div');
      placeholder.className = 'pt-preselection-placeholder';
      placeholder.setAttribute('aria-hidden', 'true');
      placeholder.style.height = `${Math.min(rect.height, 96)}px`;
      placeholder.style.display = 'none'; element.appendChild(placeholder);
      pointerDrag = { index, target: index, pointerId: event.pointerId, node, ghost, placeholder,
        x: event.clientX, y: event.clientY, offsetX: event.clientX - rect.left,
        offsetY: event.clientY - rect.top, scroll: element.closest?.('.pt-writeback-dialog-scroll'), frame: null,
        boxes: nodes.map(item => item.getBoundingClientRect()), dropAllowed: true };
      pointerDrag.scrollStart = pointerDrag.scroll?.scrollTop || 0;
      node.dataset.dragging = 'true'; element.dataset.dragging = 'true';
      node.setPointerCapture?.(event.pointerId);
      positionGhost();
      animate(ghost, [{ scale: '1', boxShadow: '0 2px 6px #0002' },
        { scale: '1.018', boxShadow: '0 8px 20px #0002' }], 240, 'cubic-bezier(.22,1,.36,1)');
      documentLike.addEventListener?.('keydown', cancelKey, true);
      pointerDrag.frame = view?.requestAnimationFrame?.(scrollFrame);
    }
    function positionGhost() {
      const drag = pointerDrag;
      // Translation follows the pointer exactly; lifting and snapping never
      // animate this live transform or take control of the pointer position.
      if (drag) drag.ghost.style.transform = `translate3d(${drag.x - drag.offsetX}px,${drag.y - drag.offsetY}px,0)`;
    }
    function updateAlignment(drag, targetIndex, scrolled) {
      const target = targetIndex == null || targetIndex === drag.index ? null : drag.boxes[targetIndex];
      const source = drag.boxes[drag.index];
      const nearest = distances => {
        const sorted = distances.sort((a, b) => a[1] - b[1]);
        return sorted[0][1] <= 10 ? sorted[0][0] : '';
      };
      const left = drag.x - drag.offsetX, top = drag.y - drag.offsetY;
      const x = target ? nearest([['start', Math.abs(left - target.left)],
        ['center', Math.abs(left + source.width / 2 - target.left - target.width / 2)],
        ['end', Math.abs(left + source.width - target.right)]]) : '';
      const y = target ? nearest([['start', Math.abs(top - target.top + scrolled)],
        ['center', Math.abs(top + source.height / 2 - target.top - target.height / 2 + scrolled)],
        ['end', Math.abs(top + source.height - target.bottom + scrolled)]]) : '';
      drag.placeholder.dataset.alignX = x; drag.placeholder.dataset.alignY = y;
    }
    function clearReorderTimer(drag) {
      if (drag.reorderTimer != null) (view?.clearTimeout || clearTimeout)(drag.reorderTimer);
      drag.reorderTimer = null;
      drag.pendingTarget = null;
    }
    function targetAtPointer(force = false) {
      const drag = pointerDrag;
      if (!drag) return;
      const hit = documentLike.elementFromPoint?.(drag.x, drag.y);
      const bounds = element.getBoundingClientRect();
      const inside = hit && element.contains(hit) && drag.x >= bounds.left && drag.x <= bounds.right
        && drag.y >= bounds.top && drag.y <= bounds.bottom;
      const scrolled = (drag.scroll?.scrollTop || 0) - drag.scrollStart;
      // Hit-test stable layout slots, not the animated cards. This avoids
      // oscillating across an item that is still moving away from the pointer.
      const distance = box => Math.hypot(drag.x - (box.left + box.width / 2), drag.y - (box.top + box.height / 2 - scrolled));
      const index = inside ? drag.boxes.reduce((best, box, position) => best == null || distance(box) < distance(drag.boxes[best]) ? position : best, null) : null;
      const next = index == null ? null : movedOrder(drag.index, index);
      const to = next ? index : null;
      drag.dropAllowed = to != null;
      drag.dropIndex = to;
      updateAlignment(drag, to, scrolled);
      nodes.forEach(node => { delete node.dataset.dropTarget; });
      if (to != null) nodes[to].dataset.dropTarget = 'true';
      if (to == null || to === drag.target) { clearReorderTimer(drag); return; }
      const target = drag.boxes[to];
      Object.assign(drag.placeholder.style, { display: '', top: `${target.top - scrolled - bounds.top}px`,
        left: `${target.left - bounds.left}px`, width: `${target.width}px`, height: `${target.height}px` });
      if (force) { clearReorderTimer(drag); previewTarget(drag, to, bounds, scrolled); return; }
      if (drag.pendingTarget === to) return;
      clearReorderTimer(drag);
      drag.pendingTarget = to;
      // Passing over a slot only updates its marker; resting there previews insertion.
      drag.reorderTimer = (view?.setTimeout || setTimeout)(() => {
        drag.reorderTimer = null;
        if (pointerDrag !== drag || drag.pendingTarget !== to || drag.dropIndex !== to) return;
        drag.pendingTarget = null;
        previewTarget(drag, to, element.getBoundingClientRect(), (drag.scroll?.scrollTop || 0) - drag.scrollStart);
      }, 140);
    }
    function previewTarget(drag, to, bounds, scrolled) {
      drag.target = to;
      const positions = peers(drag.index).map(item => item.position), visual = nodes.map((_, index) => index);
      const peersOrder = positions.slice(), [source] = peersOrder.splice(positions.indexOf(drag.index), 1);
      peersOrder.splice(positions.indexOf(to), 0, source);
      positions.forEach((position, index) => { visual[position] = peersOrder[index]; });
      visual.forEach((original, position) => {
        const node = nodes[original], box = drag.boxes[original], target = drag.boxes[position];
        const dx = target.left - box.left, dy = target.top - box.top;
        const current = node.getBoundingClientRect(), currentX = current.left - box.left, currentY = current.top - (box.top - scrolled);
        shifts.get(node)?.cancel();
        node.style.transform = `translate(${dx}px,${dy}px)`;
        const animation = original === drag.index || (Math.abs(currentX - dx) < .5 && Math.abs(currentY - dy) < .5) ? null
          : animate(node, [{ transform: `translate(${currentX}px,${currentY}px)` }, { transform: `translate(${dx}px,${dy}px)` }], 240, 'cubic-bezier(.22,1,.36,1)');
        if (animation) shifts.set(node, animation);
        if (original === drag.index) {
          Object.assign(drag.placeholder.style, { display: '', top: `${target.top - scrolled - bounds.top}px`,
            left: `${target.left - bounds.left}px`, width: `${target.width}px`, height: `${target.height}px` });
        }
      });
    }
    function scrollFrame(timestamp) {
      const drag = pointerDrag;
      if (!drag) return;
      if (drag.scroll) {
        const box = drag.scroll.getBoundingClientRect(), edge = Math.min(56, box.height / 4);
        const proximity = edge > 0 ? drag.y < box.top + edge ? -(box.top + edge - drag.y) / edge
          : drag.y > box.bottom - edge ? (drag.y - box.bottom + edge) / edge : 0 : 0;
        const elapsed = Math.min(32, Math.max(0, timestamp - (drag.lastFrame ?? timestamp - 16.67))) / 16.67;
        // Quadratic acceleration is gentle on entering the edge band and
        // reaches its cap only close to the boundary, independent of refresh rate.
        const delta = drag.x >= box.left - 24 && drag.x <= box.right + 24
          ? Math.sign(proximity) * Math.min(1, Math.abs(proximity)) ** 2 * 18 * elapsed : 0;
        if (delta) { drag.scroll.scrollTop += delta; targetAtPointer(); }
      }
      drag.lastFrame = timestamp;
      drag.frame = view?.requestAnimationFrame?.(scrollFrame);
    }
    function cancelKey(event) {
      if (event.key === 'Escape' && pointerDrag) {
        event.preventDefault(); event.stopPropagation(); finishDrag(false);
      }
    }
    function finishDrag(commit) {
      const drag = pointerDrag;
      if (!drag) return;
      clearReorderTimer(drag);
      pointerDrag = null;
      view?.cancelAnimationFrame?.(drag.frame);
      documentLike.removeEventListener?.('keydown', cancelKey, true);
      // Null the state before releasing capture: lostpointercapture is a cancel
      // only while a gesture is active, never a second drop or a rollback.
      if (drag.node.hasPointerCapture?.(drag.pointerId)) drag.node.releasePointerCapture(drag.pointerId);
      drag.placeholder.remove(); delete element.dataset.dragging;
      const previousBoxes = nodes.reduce((boxes, node, position) => boxes.set(order[position], node.getBoundingClientRect()), new Map());
      const draggedGroup = order[drag.index];
      shifts.forEach(animation => animation.cancel()); shifts.clear();
      nodes.forEach(node => { node.style.transform = ''; delete node.dataset.dragging; delete node.dataset.dropTarget; });
      const to = commit && drag.dropAllowed && drag.dropIndex != null ? drag.dropIndex : drag.index;
      const moved = move(drag.index, to);
      // Bridge the preview to the committed DOM so a quick drop never snaps its neighbours.
      nodes.forEach((node, position) => {
        if (order[position] === draggedGroup) return;
        const before = previousBoxes.get(order[position]), after = node.getBoundingClientRect();
        if (!before) return;
        const dx = before.left - after.left, dy = before.top - after.top;
        if (Math.abs(dx) < .5 && Math.abs(dy) < .5) return;
        animate(node, [{ transform: `translate(${dx}px,${dy}px)` }, { transform: 'translate(0px,0px)' }], 260, 'cubic-bezier(.22,1,.36,1)');
      });
      const destination = nodes[moved ? to : drag.index]?.getBoundingClientRect();
      // Keep the landing card above neighbours that are still passing its slot.
      animate(nodes[moved ? to : drag.index], [{ zIndex: 1, opacity: .65 },
        { zIndex: 1, opacity: 1 }], 260, 'cubic-bezier(.22,1,.36,1)');
      const start = drag.ghost.style.transform;
      const end = destination ? `translate3d(${destination.left}px,${destination.top}px,0)` : start;
      const animation = animate(drag.ghost, [{ transform: start, scale: '1.018', opacity: .9, boxShadow: '0 8px 20px #0002' },
        { transform: end, scale: '1', opacity: 0, boxShadow: '0 2px 6px #0001' }], 260, 'cubic-bezier(.22,1,.36,1)');
      if (animation) animation.finished.then(() => drag.ghost.remove(), () => drag.ghost.remove());
      else drag.ghost.remove();
      handles[moved ? to : drag.index]?.focus?.();
    }
    element.addEventListener?.('pointermove', event => {
      if (!pointerDrag || event.pointerId !== pointerDrag.pointerId) return;
      event.preventDefault?.(); event.stopPropagation?.();
      pointerDrag.x = event.clientX; pointerDrag.y = event.clientY;
      positionGhost(); targetAtPointer();
    });
    element.addEventListener?.('pointerup', event => {
      if (pointerDrag?.pointerId !== event.pointerId) return;
      event.preventDefault?.(); event.stopPropagation?.();
      pointerDrag.x = event.clientX; pointerDrag.y = event.clientY; targetAtPointer(true); finishDrag(true);
    });
    element.addEventListener?.('pointercancel', event => { if (pointerDrag?.pointerId === event.pointerId) finishDrag(false); });
    render(); host.appendChild(element);
    return { element, getAssignments: assignments, get valid() { return valid(order); }, move, showBatch, confirmBatch,
      destroy() { destroyed = true; finishDrag(false); animations.forEach(animation => animation.cancel()); animations.clear(); element.remove?.(); } };
  }

  return { mountPreselectionCards };
});

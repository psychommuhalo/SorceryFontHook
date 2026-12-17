// sorcery-paratranz-review:module=49-structured-edit
(function (ns) {
  'use strict';
  const { rowKey } = ns.core || require('./15-core.js');
  const isSlot = part => part.kind === 'slot';
  const serialize = node => node.parts.map(part => isSlot(part) ? part.token : part.text).join('');

  const styles = `
    .spt-structured-edit, .spt-structured-edit__nested {
      display:flex; flex-wrap:wrap; align-items:center; gap:.35rem; min-width:0;
    }
    .spt-structured-edit textarea { vertical-align:middle; min-width:5rem; max-width:100% }
    .spt-structured-edit__slot {
      display:inline-flex; flex-wrap:wrap; align-items:center; gap:.25rem; max-width:100%;
      padding:.25rem; border:1px solid var(--accent); border-radius:.5rem;
    }
    .spt-structured-edit__token { cursor:grab; user-select:none }
    .spt-structured-edit__token:active { cursor:grabbing }
    .spt-structured-edit__branch { font-size:.85em; opacity:.8 }
  `;

  function createDraft(sentence) {
    const rows = new Map(sentence.rows.map(row => [rowKey(row), row]));
    const edits = new Map();

    function copyNode(source) {
      const key = rowKey(source.rootRow);
      if (edits.has(key)) return edits.get(key).node;
      const node = { ...source };
      edits.set(key, { row: rows.get(key), saved: serialize(source), node });
      node.parts = source.parts.map(part => {
        if (!isSlot(part)) return { ...part };
        const { leaves, ...slot } = part;
        slot.children = part.children.map(child => {
          if (child.kind === 'template') return { ...child, node: copyNode(child.node) };
          const key = rowKey(child);
          if (!edits.has(key)) {
            const translation = child.translation ?? '';
            edits.set(key, { row: rows.get(key), saved: translation, translation });
          }
          const edit = edits.get(key);
          return {
            ...child,
            get translation() { return edit.translation; },
            set translation(value) { edit.translation = value; },
          };
        });
        return slot;
      });
      return node;
    }

    const draft = copyNode(sentence);
    draft.edits = edits;
    return draft;
  }

  function* pendingEdits(draft) {
    for (const edit of draft.edits.values()) {
      const translation = edit.node ? serialize(edit.node) : edit.translation;
      if (translation !== edit.saved) yield { edit, translation };
    }
  }

  function collectChanges(draft) {
    return Array.from(pendingEdits(draft), ({ edit, translation }) => ({ id: edit.row.id, translation }));
  }

  function render(container, draft, onChange) {
    const doc = container.ownerDocument;
    const styleId = 'spt-structured-edit-style';
    if (!doc.getElementById(styleId)) {
      const style = doc.createElement('style');
      style.id = styleId;
      style.textContent = styles;
      doc.head.append(style);
    }
    container.classList.add('spt-structured-edit');
    container.replaceChildren();
    const inputs = new Map();
    const views = new Map();
    let dragged;
    container.ondrop = event => {
      if (dragged) event.preventDefault();
    };

    function input(part) {
      const literal = part.kind === 'literal';
      const field = literal ? 'text' : 'translation';
      const key = literal ? part : rowKey(part);
      const box = doc.createElement('textarea');
      box.rows = 1;
      box.dataset.kind = part.kind;
      box.dataset.rowId = String(part.rowId);
      box.value = part[field];
      box.title = literal ? part.origText : part.original;
      box.setAttribute('aria-label', literal ? '模板文字' : '分支译文');
      if (!literal) box.placeholder = '∅';
      const peers = inputs.get(key) || [];
      peers.push(box);
      inputs.set(key, peers);
      box.oninput = event => {
        part[field] = box.value;
        for (const peer of peers) if (peer !== box) peer.value = box.value;
        onChange(draft, event);
      };
      return box;
    }

    function branch(label) {
      const span = doc.createElement('span');
      span.className = 'spt-structured-edit__branch';
      span.textContent = label;
      return span;
    }

    function arrange(node, view) {
      let next = null;
      let lastSlot = true;
      for (let i = node.parts.length - 1; i >= 0; --i) {
        const part = node.parts[i];
        const { element, previous, following } = view.elements.get(part);
        if (following) {
          following.disabled = lastSlot;
          previous.disabled = false;
          lastSlot = false;
        }
        if (element.parentNode !== view.parent || element.nextSibling !== next) view.parent.insertBefore(element, next);
        next = element;
      }
      const first = node.parts.find(isSlot);
      if (first) view.elements.get(first).previous.disabled = true;
    }

    function move(node, part, target, event) {
      if (container.disabled || !target || part === target) return;
      const slots = node.parts.filter(isSlot);
      const targetIndex = slots.indexOf(target);
      slots.splice(slots.indexOf(part), 1);
      slots.splice(targetIndex, 0, part);
      let index = 0;
      for (let i = 0; i < node.parts.length; ++i) {
        if (isSlot(node.parts[i])) node.parts[i] = slots[index++];
      }
      for (const view of views.get(node)) arrange(node, view);
      onChange(draft, event);
    }

    function drawSlot(node, part, view) {
      const element = doc.createElement('span');
      element.className = 'spt-structured-edit__slot';
      element.dataset.kind = 'slot';
      const token = doc.createElement('span');
      token.className = 'spt-structured-edit__token';
      token.textContent = part.token;
      token.draggable = true;
      token.ondragstart = event => {
        if (container.disabled) {
          event.preventDefault();
          return;
        }
        dragged = { view, part };
        event.dataTransfer.effectAllowed = 'move';
        event.dataTransfer.setData('text/plain', part.token);
      };
      token.ondragend = () => { dragged = null; };
      element.ondragover = event => {
        if (!dragged) return;
        event.stopPropagation();
        event.preventDefault();
        event.dataTransfer.dropEffect = dragged.view === view && !container.disabled ? 'move' : 'none';
      };
      element.ondrop = event => {
        if (!dragged) return;
        event.stopPropagation();
        event.preventDefault();
        if (dragged.view !== view) return;
        const source = dragged.part;
        dragged = null;
        move(node, source, part, event);
      };

      function button(direction, symbol, label) {
        const control = doc.createElement('button');
        control.type = 'button';
        control.dataset.move = String(direction);
        control.textContent = symbol;
        control.title = label;
        control.setAttribute('aria-label', label);
        control.onclick = event => {
          const slots = node.parts.filter(isSlot);
          move(node, part, slots[slots.indexOf(part) + direction], event);
        };
        return control;
      }

      const previous = button(-1, '←', '前移槽位');
      const following = button(1, '→', '后移槽位');
      element.append(token, previous, following);
      for (const child of part.children) {
        if (child.kind === 'leaf') {
          const label = doc.createElement('label');
          label.append(branch(child.branchLabel), input(child));
          element.append(label);
        } else {
          const group = doc.createElement('span');
          group.className = 'spt-structured-edit__nested';
          group.append(branch(child.branchLabel));
          drawNode(child.node, group);
          element.append(group);
        }
      }
      if (part.op.startsWith('cond:') && part.op.endsWith('?')) element.append(branch('∅'));
      return { element, previous, following };
    }

    function drawNode(node, parent) {
      const view = { parent, elements: new Map() };
      const copies = views.get(node) || [];
      copies.push(view);
      views.set(node, copies);
      for (const part of node.parts) {
        view.elements.set(part, isSlot(part) ? drawSlot(node, part, view) : { element: input(part) });
      }
      arrange(node, view);
    }

    drawNode(draft, container);
  }

  ns.structuredEdit = { createDraft, collectChanges, pendingEdits, render };
  if (typeof module === 'object' && module.exports) module.exports = ns.structuredEdit;
})(globalThis.SorceryParaTranz ||= {});

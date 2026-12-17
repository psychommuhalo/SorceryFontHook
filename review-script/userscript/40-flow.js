// sorcery-paratranz-review:module=40-flow

(function installFlow(root, factory) {
  'use strict';
  const api = factory();
  const namespace = root.SorceryParaTranz ||= {};
  namespace.flow = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis, function createFlowApi() {
  'use strict';

  const text = value => value == null ? '' : String(value);
  const CARD_WIDTH = 220;
  const LINE_HEIGHT = 17;

  function wrapLabel(label) {
    const wrapped = [];
    let start = 0;
    for (;;) {
      const newline = label.indexOf('\n', start);
      let end = newline < 0 ? label.length : newline;
      if (newline > start && label.charCodeAt(end - 1) === 13) end--;
      let width = 0;
      for (let i = start; i < end; i++) {
        const code = label.charCodeAt(i);
        const advance = code > 0xff ? 15 : 10;
        if (width + advance > CARD_WIDTH - 24) {
          wrapped.push(label.slice(start, i));
          start = i;
          width = 0;
        }
        if (code >= 0xd800 && code <= 0xdbff && i + 1 < end) {
          const next = label.charCodeAt(i + 1);
          if (next >= 0xdc00 && next <= 0xdfff) i++;
        }
        width += advance;
      }
      wrapped.push(label.slice(start, end));
      if (newline < 0) return wrapped;
      start = newline + 1;
    }
  }

  function operationLabel(value) {
    const op = text(value);
    return /^cond:\d+(?:_then)?\?$/.test(op) ? `${op} ∅` : op;
  }

  function leafLabel(leaf) {
    const original = text(leaf.original);
    const translation = text(leaf.translation);
    const body = translation && translation !== original ? `${original}\n${translation}` : original || translation;
    return leaf.branchLabel ? `${leaf.branchLabel}\n${body}` : body || `行 ${text(leaf.rowId)}`;
  }

  function literalLabel(part) {
    const original = text(part.origText);
    const value = text(part.text);
    return original && value && original !== value ? `${original}\n${value}` : value || original || `行 ${text(part.rowId)}`;
  }

  function buildGraph(sentence) {
    const graph = {
      route: text(sentence.route),
      rootRow: sentence.rootRow,
      sentence,
      nodes: [],
      edges: [],
      nodeById: new Map(),
      highlighted: new Set(),
      highlightedRowId: null,
    };

    function addNode(data, parent, id) {
      const node = {
        ...data,
        id,
        kind: data.kind,
        label: text(data.label),
        rowId: data.rowId ?? null,
        parent: parent?.id || null,
        children: [],
        depth: parent ? parent.depth + 1 : 0,
      };
      graph.nodes.push(node);
      graph.nodeById.set(id, node);
      if (parent) {
        parent.children.push(node);
        graph.edges.push({ from: parent.id, to: id });
      }
      return node;
    }

    function addLeaf(child, parent, id) {
      return addNode({
        kind: 'leaf', rowId: child.rowId, key: text(child.key),
        original: text(child.original), translation: text(child.translation), stage: child.stage,
        branchLabel: text(child.branchLabel), label: leafLabel(child),
      }, parent, id);
    }

    function addTemplate(child, parent, id) {
      const label = text(child.branchLabel);
      const template = addNode({
        kind: 'template', rowId: child.node.rootRow.id, branchLabel: label, label: label || '模板',
      }, parent, id);
      child.node.parts.forEach((part, index) => addPart(part, template, `${id}.p${index}`));
    }

    function addSlot(part, parent, id) {
      const slot = addNode({
        kind: 'slot', token: text(part.token), slotIndex: part.slotIndex,
        op: text(part.op), label: [text(part.token), operationLabel(part.op)].filter(Boolean).join('\n'),
      }, parent, id);
      part.children.forEach((child, index) => {
        const childId = `${id}.c${index}`;
        if (child.kind === 'leaf') addLeaf(child, slot, childId);
        else addTemplate(child, slot, childId);
      });
      return slot;
    }

    function addPart(part, parent, id) {
      if (part.kind === 'literal') {
        return addNode({
          kind: 'literal', rowId: part.rowId, text: text(part.text), origText: text(part.origText),
          label: literalLabel(part),
        }, parent, id);
      }
      return addSlot(part, parent, id);
    }

    const root = addNode({ kind: 'root', rowId: graph.rootRow?.id, label: graph.route || '句子' }, null, 'root');
    sentence.parts.forEach((part, index) => addPart(part, root, `p${index}`));

    let nextY = 24;
    graph.width = 520;
    function place(node, depth) {
      node.depth = depth;
      node.x = 24 + depth * (CARD_WIDTH + 40);
      node.width = CARD_WIDTH;
      node.labelLines = wrapLabel(node.label);
      node.height = Math.max(48, node.labelLines.length * LINE_HEIGHT + 22);
      const top = nextY;
      node.children.forEach(child => place(child, depth + 1));
      const bottom = Math.max(nextY, top + node.height + 24);
      node.y = (top + bottom - 24 - node.height) / 2;
      nextY = bottom;
      graph.width = Math.max(graph.width, node.x + node.width + 24);
    }
    place(root, 0);
    graph.height = Math.max(140, nextY);
    return graph;
  }

  function highlight(graph, rowIdValue) {
    const active = new Set();
    const wanted = rowIdValue == null ? null : String(rowIdValue);
    graph.nodes.forEach(node => { node.highlighted = false; });
    if (wanted !== null) {
      graph.nodes.forEach(node => {
        if (node.rowId == null || String(node.rowId) !== wanted) return;
        let current = node;
        while (current) {
          if (active.has(current.id)) break;
          active.add(current.id);
          current = graph.nodeById.get(current.parent) || null;
        }
      });
    }
    graph.nodes.forEach(node => { node.highlighted = active.has(node.id); });
    graph.highlighted = active;
    graph.highlightedRowId = rowIdValue == null ? null : rowIdValue;
    return active;
  }

  function svgElement(documentLike, name) {
    return documentLike.createElementNS('http://www.w3.org/2000/svg', name);
  }

  function attr(node, name, value) {
    node.setAttribute(name, String(value));
  }

  function render(container, graph, onSelectRowId) {
    if (!container) throw new TypeError('flow container is required');
    const documentLike = container.ownerDocument || globalThis.document;
    if (!documentLike) throw new TypeError('flow document is required');
    const model = graph;
    const viewport = documentLike.createElement('div');
    viewport.className = 'pt-flow-viewport';
    viewport.style.overflow = 'auto';
    viewport.style.position = 'relative';
    const svg = svgElement(documentLike, 'svg');
    attr(svg, 'class', 'pt-flow-svg');
    attr(svg, 'role', 'group');
    attr(svg, 'aria-label', '句子流程图');
    attr(svg, 'viewBox', `0 0 ${model.width} ${model.height}`);
    const edgeLayer = svgElement(documentLike, 'g');
    attr(edgeLayer, 'class', 'flow-edges');
    const nodeLayer = svgElement(documentLike, 'g');
    attr(nodeLayer, 'class', 'flow-nodes');
    const nodeElements = new Map();
    const edgeElements = [];
    let scale = 1;
    let destroyed = false;

    model.edges.forEach(edge => {
      const from = model.nodeById.get(edge.from);
      const to = model.nodeById.get(edge.to);
      const path = svgElement(documentLike, 'path');
      const x1 = from.x + from.width;
      const y1 = from.y + from.height / 2;
      const x2 = to.x;
      const y2 = to.y + to.height / 2;
      const middle = x1 + Math.max(18, (x2 - x1) / 2);
      attr(path, 'class', 'flow-edge');
      attr(path, 'd', `M${x1},${y1} C${middle},${y1} ${middle},${y2} ${x2},${y2}`);
      edgeLayer.appendChild(path);
      edgeElements.push({ edge, element: path });
    });

    model.nodes.forEach(node => {
      const group = svgElement(documentLike, 'g');
      attr(group, 'class', 'pt-flow-node');
      attr(group, 'data-flow-node-id', node.id);
      attr(group, 'data-flow-kind', node.kind);
      if (node.rowId != null) attr(group, 'data-flow-row-id', node.rowId);
      attr(group, 'transform', `translate(${node.x},${node.y})`);
      const rect = svgElement(documentLike, 'rect');
      attr(rect, 'width', node.width); attr(rect, 'height', node.height); attr(rect, 'rx', 10);
      const label = svgElement(documentLike, 'text');
      attr(label, 'x', 12); attr(label, 'y', 22);
      node.labelLines.forEach((line, index) => {
        const span = svgElement(documentLike, 'tspan');
        attr(span, 'x', 12); attr(span, 'dy', index ? LINE_HEIGHT : 0);
        span.textContent = line;
        label.appendChild(span);
      });
      group.append(rect, label);
      if (node.rowId != null && onSelectRowId) {
        attr(group, 'role', 'button');
        attr(group, 'tabindex', 0);
        const select = event => {
          if (destroyed) return;
          event.preventDefault?.();
          event.stopPropagation?.();
          paint(highlight(model, node.rowId));
          onSelectRowId(node.rowId);
        };
        group.addEventListener('click', select);
        group.addEventListener('keydown', event => {
          if (event.key === 'Enter' || event.key === ' ') select(event);
        });
      }
      nodeLayer.appendChild(group);
      nodeElements.set(node.id, group);
    });
    svg.append(edgeLayer, nodeLayer);
    viewport.appendChild(svg);
    container.replaceChildren(viewport);

    const style = documentLike.createElement('style');
    style.dataset.flowStyle = 'true';
    style.textContent = `
      .pt-flow-viewport { width:100%; min-height:180px; max-height:100%; background:Canvas }
      .pt-flow .pt-flow-viewport { max-height:65dvh }
      .pt-flow-svg { display:block; max-width:none; font:13px system-ui,sans-serif; fill:CanvasText }
      .pt-flow-svg text { white-space:pre }
      .flow-edge { fill:none; stroke:#b7c1cc; stroke-width:2 }
      .pt-flow-node rect { fill:Canvas; stroke:#aeb8c3; stroke-width:1.2 }
      .pt-flow-node[data-flow-kind="slot"] rect { fill:color-mix(in srgb,Canvas 85%,#6b92c2); stroke:#6b92c2 }
      .pt-flow-node[data-flow-kind="root"] rect { fill:color-mix(in srgb,Canvas 85%,#698c83); stroke:#698c83 }
      .pt-flow-node[role="button"] { cursor:pointer }
      .pt-flow-node.is-highlighted rect, .pt-flow-node:focus-visible rect { stroke:#b66c00; stroke-width:2 }
      .pt-flow-node.is-highlighted rect { fill:color-mix(in srgb,Canvas 67%,#ffbc3f) }
      .pt-flow-node.is-dimmed { opacity:.35 }
      .flow-edge.is-highlighted { stroke:#b66c00; stroke-width:3 }
      .flow-edge.is-dimmed { opacity:.3 }
    `;
    documentLike.head?.appendChild(style);

    function paint(active = model.highlighted) {
      const hasHighlight = active.size > 0;
      nodeElements.forEach((element, id) => {
        element.classList.toggle('is-highlighted', active.has(id));
        element.classList.toggle('is-dimmed', hasHighlight && !active.has(id));
      });
      edgeElements.forEach(({ edge, element }) => {
        const selected = active.has(edge.from) && active.has(edge.to);
        element.classList.toggle('is-highlighted', selected);
        element.classList.toggle('is-dimmed', hasHighlight && !selected);
      });
    }

    function applyScale() {
      attr(svg, 'width', model.width * scale);
      attr(svg, 'height', model.height * scale);
      attr(svg, 'data-zoom', Math.round(scale * 100));
    }

    const onWheel = event => {
      if (!event.ctrlKey && !event.altKey) return;
      event.preventDefault?.();
      const delta = event.deltaY * (event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? viewport.clientHeight : 1);
      const next = Math.max(.5, Math.min(2.5, scale * Math.exp(-delta * .001)));
      if (next === scale) return;
      const rect = viewport.getBoundingClientRect();
      const x = event.clientX - rect.left;
      const y = event.clientY - rect.top;
      const ratio = next / scale;
      const left = (viewport.scrollLeft + x) * ratio - x;
      const top = (viewport.scrollTop + y) * ratio - y;
      scale = next;
      applyScale();
      viewport.scrollLeft = left;
      viewport.scrollTop = top;
    };
    viewport.addEventListener?.('wheel', onWheel, { passive: false });
    applyScale();
    paint();

    return {
      highlight(rowIdValue) {
        const active = highlight(model, rowIdValue);
        paint(active);
        return active;
      },
      destroy() {
        if (destroyed) return;
        destroyed = true;
        viewport.removeEventListener?.('wheel', onWheel);
        style.remove?.();
        viewport.remove();
      },
    };
  }

  return { buildGraph, highlight, render };
});

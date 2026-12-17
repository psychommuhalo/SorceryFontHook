import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const flow = require('../userscript/40-flow.js');
const { indexRows } = require('../userscript/25-routes.js');
const { buildSentence } = require('../userscript/30-sentences.js');

class ClassList {
  constructor(owner) { this.owner = owner; this.values = new Set(); }
  add(...names) { names.forEach(name => this.values.add(name)); }
  contains(name) { return this.values.has(name); }
  toggle(name, force) {
    const next = force === undefined ? !this.contains(name) : force;
    next ? this.add(name) : this.values.delete(name);
    return next;
  }
}

class Element {
  constructor(document, tagName) {
    this.ownerDocument = document;
    this.tagName = tagName.toUpperCase();
    this.children = [];
    this.parentNode = null;
    this.dataset = {};
    this.attributes = {};
    this.listeners = new Map();
    this.classList = new ClassList(this);
    this.style = {};
    this.textContent = '';
    this.scrollLeft = this.scrollTop = 0;
  }
  set className(value) {
    this._className = String(value);
    this.classList.values = new Set(this._className.split(/\s+/).filter(Boolean));
  }
  get className() { return this._className || ''; }
  append(...children) { children.forEach(child => this.appendChild(child)); }
  appendChild(child) { child.parentNode = this; this.children.push(child); return child; }
  replaceChildren(...children) { this.children = []; this.append(...children); }
  setAttribute(name, value) {
    const stringValue = String(value);
    this.attributes[name] = stringValue;
    if (name === 'class') this.classList.values = new Set(stringValue.split(/\s+/));
    if (name.startsWith('data-')) this.dataset[name.slice(5).replace(/-([a-z])/g, (_, letter) => letter.toUpperCase())] = stringValue;
  }
  getBoundingClientRect() { return { left: 20, top: 10 }; }
  addEventListener(type, listener) {
    const listeners = this.listeners.get(type) || [];
    listeners.push(listener);
    this.listeners.set(type, listeners);
  }
  removeEventListener(type, listener) {
    this.listeners.set(type, (this.listeners.get(type) || []).filter(item => item !== listener));
  }
  dispatchEvent(event) {
    event.target ||= this;
    (this.listeners.get(event.type) || []).forEach(listener => listener(event));
    if (event.bubbles !== false) this.parentNode?.dispatchEvent(event);
  }
  querySelectorAll(selector) {
    const wanted = selector.match(/\.([\w-]+)/)?.[1];
    const found = [];
    const visit = node => node.children.forEach(child => {
      if (!wanted || child.classList.contains(wanted)) found.push(child);
      visit(child);
    });
    visit(this);
    return found;
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
  remove() {
    if (!this.parentNode) return;
    this.parentNode.children = this.parentNode.children.filter(child => child !== this);
    this.parentNode = null;
  }
}

class Document {
  constructor() { this.head = new Element(this, 'head'); this.body = new Element(this, 'body'); }
  createElement(tagName) { return new Element(this, tagName); }
  createElementNS(namespace, tagName) {
    assert.equal(namespace, 'http://www.w3.org/2000/svg');
    const element = new Element(this, tagName);
    Object.defineProperty(element, 'className', { get: () => ({ baseVal: element.attributes.class || '' }) });
    return element;
  }
}

const leaf = (rowId, original, translation, branchLabel = '') => ({
  kind: 'leaf', rowId, key: `row.${rowId}`, original, translation, stage: 2, branchLabel,
});

function sentence() {
  return {
    route: 'memory/Sorcery2/demo.json',
    rootRow: { id: 100, key: 'demo.__template__' },
    rows: [],
    parts: [
      { kind: 'literal', text: '开始', origText: 'Start', rowId: 101 },
      {
        kind: 'slot', token: '⟦Choice:01⟧', slotIndex: 0, op: 'cond:1_then?',
        children: [
          leaf(201, 'one', '一', 'then'),
          {
            kind: 'template', branchLabel: 'otherwise',
            node: {
              route: 'memory/Sorcery2/demo.json', rootRow: { id: 202, key: 'demo.two.__template__' }, rows: [],
              parts: [
                { kind: 'literal', text: 'two', origText: 'two', rowId: 202 },
                { kind: 'slot', token: '⟦Inner:02⟧', slotIndex: 1, op: 'cyc',
                  children: [leaf(203, 'red', '红', 'cycle')] },
              ],
            },
          },
        ],
        leaves: [leaf(999, 'legacy fallback', '不应出现')],
      },
    ],
  };
}

test('buildGraph consumes sentence parts and nested SentenceNode values', () => {
  assert.equal(globalThis.SorceryParaTranz.flow, flow);
  const graph = flow.buildGraph(sentence());
  assert.equal(graph.route, 'memory/Sorcery2/demo.json');
  assert.equal(graph.nodes.find(node => node.kind === 'slot').label, '⟦Choice:01⟧\ncond:1_then? ∅');
  assert.deepEqual(graph.nodes.filter(node => node.rowId != null && node.kind !== 'root').map(node => node.rowId), [101, 201, 202, 202, 203]);
  assert.equal(graph.nodes.some(node => node.rowId === 999), false);
  assert.equal(graph.nodes.find(node => node.kind === 'literal' && node.rowId === 101).label, 'Start\n开始');
  assert.equal(graph.nodes.filter(node => node.kind === 'template').length, 1);
  assert.ok(graph.edges.length >= graph.nodes.length - 1);
});

test('highlight selects the row and its owning path by native numeric id', () => {
  const graph = flow.buildGraph(sentence());
  const active = flow.highlight(graph, 203);
  const leafNode = graph.nodes.find(node => node.rowId === 203);
  const slotNode = graph.nodes.find(node => node.kind === 'slot' && node.token === '⟦Inner:02⟧');
  assert.ok(active.has(leafNode.id));
  assert.ok(active.has(slotNode.id));
  assert.ok(active.has('root'));
  assert.equal(graph.highlightedRowId, 203);
  const template = graph.nodes.find(node => node.kind === 'template');
  assert.ok(flow.highlight(graph, 202).has(template.id));
  assert.equal(flow.highlight(graph, null).size, 0);
});

test('renders the order, operation and empty branch from the v3 sentence builder', () => {
  const route = 'demo.json';
  const outer = '⟦Choice:01⟧';
  const inner = '⟦Choice:02⟧';
  const root = { id: 1, key: 'root.__body_template__', original: outer, translation: outer };
  const nested = { id: 2, key: 'root.nested.__template__', original: inner, translation: inner };
  const one = { id: 3, key: 'root.nested.one', original: 'one', translation: '一', stage: 2 };
  const two = { id: 4, key: 'root.nested.two', original: 'two', translation: '二', stage: 2 };
  const rows = indexRows([root, nested, one, two], route);
  const delta = { v: 3, d: { [route]: {
    [root.key]: [[0, 'cond:1?', ['~nested.__template__']]],
    [nested.key]: [[0, 'rnd', [two.key, one.key]]],
  } } };
  const graph = flow.buildGraph(buildSentence(route, rows, one, delta));
  assert.equal(graph.rootRow, root);
  assert.deepEqual(graph.nodes.filter(node => node.kind === 'slot').map(node => node.label), [
    outer + '\ncond:1? ∅', inner + '\nrnd',
  ]);
  assert.deepEqual(graph.nodes.filter(node => node.kind === 'leaf').map(node => node.rowId), [4, 3]);
  assert.ok(flow.highlight(graph, 2).has(graph.nodes.find(node => node.kind === 'template').id));
});

test('long localizations fit their own row and stay inside the SVG', () => {
  const input = sentence();
  const localized = '选择一段很长的译文，'.repeat(14);
  input.parts[0].text = localized;
  const graph = flow.buildGraph(input);
  const literal = graph.nodes.find(node => node.kind === 'literal');
  const slot = graph.nodes.find(node => node.kind === 'slot');
  assert.equal(literal.labelLines.slice(1).join(''), localized);
  assert.ok(literal.height > 82);
  assert.ok(literal.y + literal.height < slot.y);
  assert.ok(graph.nodes.every(node => node.y + node.height <= graph.height));
});

test('render draws SVG nodes, zooms with modifier wheel, dispatches row selection, and destroys cleanly', () => {
  const document = new Document();
  const container = document.createElement('div');
  const selected = [];
  const graph = flow.buildGraph(sentence());
  const view = flow.render(container, graph, rowId => selected.push(rowId));
  const svg = container.querySelector('.pt-flow-svg');
  assert.ok(svg);
  assert.ok(container.querySelectorAll('.pt-flow-node').some(node => node.children[1].children.some(line => line.textContent.includes('∅'))));
  const row = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowRowId === '203');
  assert.ok(row);
  row.dispatchEvent({ type: 'click' });
  assert.deepEqual(selected, [203]);
  assert.equal(row.classList.contains('is-highlighted'), true);
  const viewport = container.querySelector('.pt-flow-viewport');
  const before = svg.dataset.zoom;
  const width = Number(svg.attributes.width);
  viewport.scrollLeft = 150;
  viewport.scrollTop = 70;
  viewport.dispatchEvent({ type: 'wheel', deltaY: -120 });
  assert.equal(svg.dataset.zoom, before);
  viewport.dispatchEvent({ type: 'wheel', altKey: true, deltaY: -120, clientX: 45, clientY: 40, preventDefault() {} });
  assert.notEqual(svg.dataset.zoom, before);
  const zoom = Number(svg.attributes.width) / width;
  assert.ok(Math.abs((viewport.scrollLeft + 25) / zoom - 175) < 1e-6);
  assert.ok(Math.abs((viewport.scrollTop + 30) / zoom - 100) < 1e-6);
  view.highlight(101);
  const literal = container.querySelectorAll('.pt-flow-node').find(node => node.dataset.flowRowId === '101');
  assert.equal(literal.classList.contains('is-highlighted'), true);
  view.destroy();
  assert.equal(container.children.length, 0);
  assert.equal(document.head.children.length, 0);
});

class ClassList {
  constructor(owner) { this.owner = owner; this.values = new Set(); }
  add(...values) { values.forEach(value => this.values.add(String(value))); this.sync(); }
  remove(...values) { values.forEach(value => this.values.delete(String(value))); this.sync(); }
  contains(value) { return this.values.has(String(value)); }
  toggle(value, force) {
    const next = force === undefined ? !this.contains(value) : Boolean(force);
    next ? this.values.add(String(value)) : this.values.delete(String(value));
    this.sync();
    return next;
  }
  sync() { this.owner._className = [...this.values].join(' '); }
}

class TextNode {
  constructor(text) { this.nodeType = 3; this.textContent = String(text); this.parentNode = null; }
  contains(target) { return target === this; }
}

function dataKey(name) {
  return name.slice(5).replace(/-([a-z])/g, (_match, letter) => letter.toUpperCase());
}

function parseAttributes(raw) {
  const attributes = {};
  const pattern = /([^\s=/>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g;
  let match;
  while ((match = pattern.exec(raw))) attributes[match[1]] = match[2] ?? match[3] ?? match[4] ?? '';
  return attributes;
}

function selectorParts(selector) {
  return String(selector || '').split(',').map(part => part.trim()).filter(Boolean);
}

function matchesSimple(node, selector) {
  if (!node || node.nodeType === 3) return false;
  let rest = selector.trim();
  const tag = rest.match(/^[a-zA-Z][\w-]*/);
  if (tag) {
    if (node.tagName !== tag[0].toUpperCase()) return false;
    rest = rest.slice(tag[0].length);
  }
  for (const id of rest.matchAll(/#([\w-]+)/g)) if (node.id !== id[1]) return false;
  for (const classMatch of rest.matchAll(/\.([\w-]+)/g)) if (!node.classList.contains(classMatch[1])) return false;
  for (const attr of rest.matchAll(/\[([\w-]+)(?:=["']?([^\]"']*)["']?)?\]/g)) {
    const name = attr[1];
    const expected = attr[2];
    const actual = node.getAttribute(name);
    if (actual === null) return false;
    if (expected !== undefined && actual !== expected) return false;
  }
  return true;
}

function matches(node, selector) {
  return selectorParts(selector).some(part => {
    const parts = part.split(/\s+/).filter(Boolean);
    if (!parts.length || !matchesSimple(node, parts.at(-1))) return false;
    let ancestor = node.parentNode;
    for (let index = parts.length - 2; index >= 0; index -= 1) {
      while (ancestor && !matchesSimple(ancestor, parts[index])) ancestor = ancestor.parentNode;
      if (!ancestor) return false;
      ancestor = ancestor.parentNode;
    }
    return true;
  });
}

class Element {
  constructor(document, tagName) {
    this.ownerDocument = document;
    this.nodeType = 1;
    this.tagName = String(tagName).toUpperCase();
    this.children = [];
    this.parentNode = null;
    this.dataset = {};
    this.attributes = {};
    this.listeners = {};
    this.classList = new ClassList(this);
    this.style = {
      setProperty: (name, value) => { this.style[name] = String(value); },
      removeProperty: name => { delete this.style[name]; },
      getPropertyValue: name => this.style[name] || '',
    };
    this.hidden = false;
    this.textContent = '';
    this.clientHeight = 600;
    this.clientWidth = 600;
    this.scrollTop = 0;
    this.scrollHeight = 600;
  }
  get className() { return this._className || ''; }
  set className(value) {
    this._className = String(value || '');
    this.classList.values = new Set(this._className.split(/\s+/).filter(Boolean));
  }
  get innerText() { return this.textContent; }
  set innerText(value) { this.textContent = value; }
  set innerHTML(value) {
    this.children = [];
    this._textContent = '';
    const stack = [this];
    const tokens = String(value || '').split(/(<[^>]*>)/g).filter(Boolean);
    for (const token of tokens) {
      if (!token.startsWith('<')) {
        if (token) stack.at(-1).appendChild(new TextNode(token));
        continue;
      }
      if (/^<\//.test(token)) { if (stack.length > 1) stack.pop(); continue; }
      if (/^<!/.test(token)) continue;
      const match = token.match(/^<\s*([\w-]+)([^>]*)>/);
      if (!match) continue;
      const node = this.ownerDocument.createElement(match[1]);
      const attrs = parseAttributes(match[2]);
      Object.entries(attrs).forEach(([name, attrValue]) => node.setAttribute(name, attrValue));
      stack.at(-1).appendChild(node);
      if (!/\/(?:\s*)>$/.test(token) && !new Set(['INPUT', 'BR', 'HR', 'IMG', 'META', 'LINK']).has(node.tagName)) stack.push(node);
    }
  }
  get textContent() {
    if (this.children.length) return this.children.map(child => child.textContent || '').join('');
    return this._textContent || '';
  }
  set textContent(value) {
    this.children = []; this._textContent = String(value ?? '');
    if (this._textContent) this.appendChild(new TextNode(this._textContent));
  }
  append(...nodes) { nodes.forEach(node => this.appendChild(node)); }
  appendChild(node) {
    if (node == null) return node;
    if (node.parentNode) node.parentNode.children = node.parentNode.children.filter(item => item !== node);
    node.parentNode = this;
    this.children.push(node);
    return node;
  }
  insertBefore(node, before) {
    this.appendChild(node);
    if (before) { this.children.pop(); this.children.splice(this.children.indexOf(before), 0, node); }
    return node;
  }
  get nextSibling() { return this.parentNode?.children[this.parentNode.children.indexOf(this) + 1] || null; }
  cloneNode(deep) {
    const clone = this.ownerDocument.createElement(this.tagName);
    clone.className = this.className; clone.textContent = this.textContent;
    if (deep) this.children.forEach(child => clone.appendChild(child.cloneNode?.(true) || new TextNode(child.textContent)));
    return clone;
  }
  removeAttribute(name) { delete this.attributes[name]; if (name.startsWith('data-')) delete this.dataset[dataKey(name)]; }
  setPointerCapture(id) { this.captureId = id; }
  hasPointerCapture(id) { return this.captureId === id; }
  releasePointerCapture(id) { if (this.captureId === id) { this.captureId = null; this.dispatchEvent({ type: 'lostpointercapture', pointerId: id }); } }
  replaceChildren(...nodes) { this.children = []; this._textContent = ''; this.append(...nodes); }
  remove() { if (this.parentNode) this.parentNode.children = this.parentNode.children.filter(item => item !== this); this.parentNode = null; }
  setAttribute(name, value) {
    const stringValue = String(value);
    this.attributes[name] = stringValue;
    if (name === 'id') this.id = stringValue;
    if (name === 'class') this.className = stringValue;
    if (name === 'hidden') this.hidden = true;
    if (name.startsWith('data-')) this.dataset[dataKey(name)] = stringValue;
  }
  getAttribute(name) { return Object.prototype.hasOwnProperty.call(this.attributes, name) ? this.attributes[name] : name.startsWith('data-') ? this.dataset[dataKey(name)] ?? null : null; }
  addEventListener(type, listener) { (this.listeners[type] ||= []).push(listener); }
  removeEventListener(type, listener) { this.listeners[type] = (this.listeners[type] || []).filter(item => item !== listener); }
  dispatchEvent(event = {}) {
    event.target ||= this;
    event.currentTarget = this;
    (this.listeners[event.type] || []).forEach(listener => listener(event));
    if (event.bubbles !== false) this.parentNode?.dispatchEvent?.(event);
    return true;
  }
  querySelectorAll(selector) {
    const result = [];
    const visit = node => {
      node.children.forEach(child => {
        if (matches(child, selector)) result.push(child);
        if (child.children) visit(child);
      });
    };
    visit(this);
    return result;
  }
  querySelector(selector) { return this.querySelectorAll(selector)[0] || null; }
  closest(selector) { let node = this; while (node) { if (matches(node, selector)) return node; node = node.parentNode; } return null; }
  contains(target) { return target === this || this.children.some(child => child.contains?.(target)); }
  getBoundingClientRect() { return { top: 0, left: 0, right: this.clientWidth, bottom: this.clientHeight, width: this.clientWidth, height: this.clientHeight }; }
}

export class Document {
  constructor() {
    this.listeners = {};
    this.head = new Element(this, 'head');
    this.body = new Element(this, 'body');
    this.documentElement = new Element(this, 'html');
    this.defaultView = { visualViewport: { height: 900, addEventListener() {}, removeEventListener() {} } };
  }
  createElement(tagName) { return new Element(this, tagName); }
  addEventListener(type, listener) { (this.listeners[type] ||= []).push(listener); }
  removeEventListener(type, listener) { this.listeners[type] = (this.listeners[type] || []).filter(item => item !== listener); }
  dispatchEvent(event) { (this.listeners[event.type] || []).forEach(listener => listener(event)); }
  createTextNode(value) { return new TextNode(value); }
  getElementById(id) { return [this.head, this.body].flatMap(root => [root, ...root.querySelectorAll('*')]).find(node => node.id === id) || null; }
}

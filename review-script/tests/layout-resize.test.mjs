import assert from 'node:assert/strict';
import test from 'node:test';
import layout from '../userscript/46-layout.js';
import { Document } from './fixtures/assignment-document.mjs';

const limits = { minWidth: 240, maxWidth: 700, minEditorWidth: 360 };
function harness(width, options) {
  const document = new Document();
  document.defaultView.innerWidth = 1000;
  document.body.clientWidth = width;
  document.body.innerHTML = '<main class="editor"></main><div></div><aside class="sidebar-right"></aside>';
  const [editor, handle, sidebar] = document.body.children;
  sidebar.style.width = '123px';
  const controller = layout.createLayoutController({ document, editor, sidebar, handle, ...limits, ...options });
  return { controller, editor, handle, sidebar };
}

test('clamping reserves editor space in the viewport and in a narrower editor row', () => {
  for (const [viewportWidth, requested, expected] of [[1000, 900, 640], [540, 500, 180]]) {
    assert.equal(layout.clampSidebarWidth(requested, { ...limits, viewportWidth }), expected);
  }
  const container = { clientWidth: 564 };
  for (const width of [320, 100]) assert.equal(layout.clampSidebarWidth(width, { ...limits, container }), 204);
  const { controller } = harness(564, { initialWidth: 500 });
  assert.equal(controller.getWidth(), 204);
  controller.destroy();
});

for (const end of ['pointerup', 'pointercancel', 'lostpointercapture']) {
  test('sidebar drag and persistence on ' + end, () => {
    const storage = { value: 420, get() { return this.value; }, set(key, value) { this.value = value; } };
    const { handle, controller, sidebar, editor } = harness(1000, { storage });
    const fire = (type, clientX) => handle.dispatchEvent({ type, clientX, button: 0, pointerId: 7, preventDefault() {} });
    assert.equal(controller.getWidth(), 420);
    fire('pointerdown', 700);
    assert.ok(handle.hasPointerCapture(7));
    fire('pointermove', 650);
    assert.equal(controller.getWidth(), 470);
    assert.partialDeepStrictEqual(sidebar.style, { width: '470px', flexBasis: '470px' });
    for (const node of [editor, sidebar]) assert.equal(node.style['--pt-sidebar-right-width'], '470px');
    fire(end, 650);
    if (end === 'pointerup') assert.equal(handle.hasPointerCapture(7), false);
    const stopped = controller.getWidth();
    fire('pointermove', 400);
    assert.equal(controller.getWidth(), stopped);
    assert.equal(storage.value, end === 'pointerup' ? 470 : 420);
    controller.destroy();
    assert.equal(sidebar.style.width, '123px');
    for (const type of ['pointerdown', 'pointermove']) assert.equal(handle.listeners[type].length, 0);
  });
}

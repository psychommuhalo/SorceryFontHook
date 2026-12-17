// sorcery-paratranz-review:module=47-popout
(function installPopout(root) {
  'use strict';
  let child = null;

  function isBlank(target) {
    try {
      return Boolean(target && !target.closed && target.location.href === 'about:blank' && target.document.body);
    } catch {
      return false;
    }
  }

  function open(options = {}) {
    const view = options.window || root;
    if (isBlank(child)) {
      child.focus?.();
      return child;
    }
    const opener = options.open || view.open;
    if (typeof opener !== 'function') return null;
    const target = opener.call(view, 'about:blank', '_blank', 'popup,width=1280,height=900,resizable=yes,scrollbars=yes');
    child = isBlank(target) ? target : null;
    return child;
  }

  function close(target = child) {
    if (target === child) child = null;
    if (isBlank(target)) target.close();
    return true;
  }
  const api = { open, close, isBlank };
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  namespace.popout = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis);

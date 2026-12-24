// sorcery-paratranz-review:module=47-popout

/*
 * A small, dependency-free transport for the optional review pop-out.
 *
 * The parent page remains the source of truth.  This module only transports
 * already-rendered review state; credentials are deliberately excluded from
 * both the URL and state messages.  It is also usable in a userscript test
 * harness where `window`, `BroadcastChannel`, or a real child window do not
 * exist.
 */
(function installPopout(host, factory) {
  'use strict';
  const api = factory(host);
  if (host) {
    const namespace = host.SorceryParaTranz || (host.SorceryParaTranz = {});
    namespace.popout = api;
  }
  if (typeof module === 'object' && module.exports) module.exports = api;
})(typeof unsafeWindow !== 'undefined' ? unsafeWindow : (typeof window !== 'undefined' ? window : globalThis), function createPopoutApi(global) {
  'use strict';

  const MESSAGE_KIND = 'sorcery-paratranz-review';
  const POP_OUT_FLAG = 'sorceryReview';
  const DEFAULT_TARGET = 'sorcery-paratranz-review-popout';
  const DEFAULT_FEATURES = 'popup,width=1280,height=900,resizable=yes,scrollbars=yes';
  const SHELL_ROOT_ID = 'sorcery-paratranz-review';
  // Keep the bootstrap style separate from 50-ui's full stylesheet. The UI
  // module can therefore mount into this root and replace/remove this style
  // without its getElementById singleton guard mistaking the bootstrap CSS
  // for the production sheet.
  const SHELL_STYLE_ID = 'sorcery-paratranz-review-shell-style';
  // Keep the pop-out a deliberately inert document.  The review UI module
  // owns rendering into this root when it is available; no ParaTranz markup,
  // URL, or caller-provided state is ever written into the child document.
  const SHELL_HTML = '<!doctype html><html><head><meta charset="utf-8"><title>Sorcery校对</title><style id="' + SHELL_STYLE_ID + '">html,body{margin:0;height:100%;min-height:100%;background:#ffffff;color:#1a2220;color-scheme:light;font:14px/1.55 system-ui,-apple-system,"Segoe UI","PingFang SC","Noto Sans SC",sans-serif;transition:background-color 180ms cubic-bezier(.22,1,.36,1),color 180ms cubic-bezier(.22,1,.36,1)}@media(prefers-color-scheme:dark){html,body{background:#191e24;color:#ebf0f3;color-scheme:dark}}html[data-theme="light"],html[data-theme="light"] body,html:has(#' + SHELL_ROOT_ID + '[data-theme="light"]),body:has(#' + SHELL_ROOT_ID + '[data-theme="light"]){background:#ffffff;color:#1a2220;color-scheme:light}html[data-theme="dark"],html[data-theme="dark"] body,html:has(#' + SHELL_ROOT_ID + '[data-theme="dark"]),body:has(#' + SHELL_ROOT_ID + '[data-theme="dark"]){background:#191e24;color:#ebf0f3;color-scheme:dark}@media(prefers-reduced-motion:reduce){html,body{transition:none}}body{padding:0;box-sizing:border-box;overflow:hidden}#' + SHELL_ROOT_ID + '{display:flex;flex-direction:column;height:100%;min-height:100dvh;box-sizing:border-box}</style></head><body><section id="' + SHELL_ROOT_ID + '" class="sorcery-review-tab" data-sorcery-popout-shell="true" role="tabpanel"></section></body></html>';
  // Use a broad key check: camelCase names such as `accessToken` must be
  // treated exactly like snake_case `access_token` when sanitising URLs and
  // snapshots.  Values are never inspected or logged.
  const SENSITIVE_KEY = /(token|secret|password|credential|authorization|bearer)/i;
  let idSerial = 0;

  function text(value) {
    return value == null ? '' : String(value);
  }

  function randomPart() {
    try {
      if (global?.crypto?.randomUUID) return global.crypto.randomUUID();
      if (global?.crypto?.getRandomValues) {
        const bytes = new Uint32Array(3);
        global.crypto.getRandomValues(bytes);
        return [...bytes].map(value => value.toString(36)).join('-');
      }
    } catch (_) { /* a deterministic fallback is fine for a per-page id */ }
    return `${Date.now().toString(36)}-${Math.random().toString(36).slice(2)}`;
  }

  function makeId(prefix) {
    idSerial += 1;
    return `${prefix}${randomPart()}-${idSerial.toString(36)}`;
  }

  function ownOrigin(root) {
    try {
      if (root?.location?.origin && root.location.origin !== 'null') return root.location.origin;
      // about:blank inherits its opener's security origin, even though its
      // Location reports "null". postMessage cannot use that string as an
      // origin. Accessing opener.location also verifies same-origin access.
      if (root?.location?.href === 'about:blank' && root.opener?.location?.origin
        && root.opener.location.origin !== 'null') return root.opener.location.origin;
      return new URL(root?.location?.href || 'https://paratranz.cn/').origin;
    } catch (_) {
      return 'https://paratranz.cn';
    }
  }

  function omitSensitiveParams(url) {
    for (const key of [...url.searchParams.keys()]) {
      if (SENSITIVE_KEY.test(key)) url.searchParams.delete(key);
    }
    // A hash can be copied into logs just as easily as a query string.
    if (url.hash) {
      try {
        const hash = new URLSearchParams(url.hash.slice(1));
        let changed = false;
        for (const key of [...hash.keys()]) {
          if (SENSITIVE_KEY.test(key)) {
            hash.delete(key);
            changed = true;
          }
        }
        if (changed) url.hash = hash.toString() ? `#${hash}` : '';
      } catch (_) { /* opaque hashes are retained */ }
    }
    return url;
  }

  function popoutUrl(root, value) {
    const origin = ownOrigin(root);
    let url;
    try {
      url = new URL(value || root?.location?.href || '/', root?.location?.href || `${origin}/`);
    } catch (_) {
      url = new URL('/', `${origin}/`);
    }
    // Never allow an arbitrary URL to become the transport target.  A caller
    // may pass a relative path, but the opened document must be same-origin.
    if (url.origin !== origin) url = new URL(root?.location?.href || '/', `${origin}/`);
    omitSensitiveParams(url);
    // The mode marker is intentionally the only parameter we add.  Channel
    // and session ids are private runtime values exchanged over postMessage;
    // keeping them out of the URL avoids leaking them via history/referrers.
    url.searchParams.set(POP_OUT_FLAG, 'popout');
    return url.href;
  }

  function cloneState(value, seen = new WeakSet()) {
    if (value == null || typeof value !== 'object') return value;
    if (seen.has(value)) return null;
    seen.add(value);
    if (Array.isArray(value)) {
      const result = value.map(item => cloneState(item, seen));
      seen.delete(value);
      return result;
    }
    const result = {};
    for (const [key, child] of Object.entries(value)) {
      if (SENSITIVE_KEY.test(key)) continue;
      result[key] = cloneState(child, seen);
    }
    seen.delete(value);
    return result;
  }

  function buildShellDom(documentLike) {
    if (!documentLike?.createElement) return false;
    const html = documentLike.documentElement || documentLike.appendChild?.(documentLike.createElement('html'));
    if (!html) return false;
    const head = documentLike.head || html.appendChild?.(documentLike.createElement('head'));
    const body = documentLike.body || html.appendChild?.(documentLike.createElement('body'));
    if (!head || !body) return false;
    // Remove any stale page DOM before appending the inert review shell.
    head.replaceChildren?.();
    body.replaceChildren?.();
    const style = documentLike.createElement('style');
    style.id = SHELL_STYLE_ID;
    style.textContent = SHELL_HTML.match(/<style id="[^>]+">([\s\S]*?)<\/style>/)?.[1] || '';
    const root = documentLike.createElement('section');
    root.id = SHELL_ROOT_ID;
    root.className = 'sorcery-review-tab';
    root.setAttribute?.('data-sorcery-popout-shell', 'true');
    root.setAttribute?.('role', 'tabpanel');
    head.append(style);
    body.append(root);
    return true;
  }

  function writeShell(popup) {
    let documentLike;
    try { documentLike = popup?.document; } catch (_) { return false; }
    if (!documentLike) return false;
    try {
      if (typeof documentLike.open === 'function' && typeof documentLike.write === 'function' && typeof documentLike.close === 'function') {
        documentLike.open();
        documentLike.write(SHELL_HTML);
        documentLike.close();
        return true;
      }
      return buildShellDom(documentLike);
    } catch (_) {
      // Some browser contexts deny document.write; the DOM path is safer and
      // still guarantees that only our static shell is left in the popup.
      try { return buildShellDom(documentLike); } catch (_) { return false; }
    }
  }

  function shellRoot(popup) {
    try { return popup?.document?.getElementById?.(SHELL_ROOT_ID) || null; } catch (_) { return null; }
  }

  function isWindowClosed(value) {
    if (!value) return true;
    try { return value.closed === true; } catch (_) { return true; }
  }

  function createPopout(options = {}) {
    const root = options.window || global;
    const role = options.role === 'child' || options.child ? 'child' : 'parent';
    let channelId = text(options.channelId || (role === 'parent' ? makeId('sorcery-review-') : ''));
    let sessionId = text(options.sessionId || (role === 'parent' ? makeId('session-') : ''));
    const targetOrigin = ownOrigin(root);
    const listeners = new Set();
    const disconnectListeners = new Set();
    const closeListeners = new Set();
    let popup = options.popup || (role === 'child' ? root?.opener || null : null);
    let channel = null;
    let monitor = null;
    let closed = false;
    let disconnected = false;
    let handshakeComplete = role === 'parent' || Boolean(channelId && sessionId);
    let reviewContent = null;
    let mount = typeof options.mount === 'function' ? options.mount : null;

    function message(type, payload) {
      const result = { kind: MESSAGE_KIND, type, channelId, sessionId };
      if (payload !== undefined) result.payload = cloneState(payload);
      return result;
    }

    function emitDisconnect(reason) {
      if (disconnected || closed) return false;
      disconnected = true;
      disconnectListeners.forEach(listener => {
        try { listener(reason || 'opener-disconnected', manager); } catch (_) { /* listener isolation */ }
      });
      return true;
    }

    function connectionPeer() {
      return role === 'child' ? (root?.opener || popup) : popup;
    }

    function checkConnection() {
      if (closed) return false;
      const peer = connectionPeer();
      const openerSlot = role === 'child' && root && ('opener' in Object(root));
      if (!peer || isWindowClosed(peer) || (openerSlot && !root.opener)) {
        emitDisconnect(role === 'child' ? 'opener-disconnected' : 'popout-closed');
        return false;
      }
      return true;
    }

    function sendToPeer(packet, destination) {
      const peer = destination || connectionPeer();
      if (!peer || isWindowClosed(peer)) {
        // Parent state may be prepared before the first user click opens a
        // popup; that is not a disconnect and should remain retryable.
        if (role === 'parent' && !popup && !destination) return false;
        checkConnection();
        return false;
      }
      try {
        if (typeof peer.postMessage === 'function') peer.postMessage(packet, targetOrigin);
        else return false;
        return true;
      } catch (_) {
        emitDisconnect('postMessage-failed');
        return false;
      }
    }

    function onChannelMessage(event) {
      handleMessage({ data: event?.data, origin: targetOrigin, source: null });
    }

    function startChannel() {
      if (channel || !channelId || typeof root?.BroadcastChannel !== 'function') return channel;
      try {
        channel = new root.BroadcastChannel(channelId);
        channel.addEventListener?.('message', onChannelMessage);
      } catch (_) { channel = null; }
      return channel;
    }

    function startMonitor() {
      if (monitor || options.autoMonitor === false) return;
      const set = root?.setInterval || global?.setInterval;
      if (typeof set !== 'function') return;
      monitor = set(() => { checkConnection(); }, Number(options.monitorInterval) || 500);
    }

    function stopMonitor() {
      if (monitor == null) return;
      const clear = root?.clearInterval || global?.clearInterval;
      if (typeof clear === 'function') clear(monitor);
      monitor = null;
    }

    function attach(target) {
      if (target) popup = target;
      startChannel();
      root?.addEventListener?.('message', handleMessage);
      startMonitor();
      if (role === 'child') {
        if (!handshakeComplete) {
          sendToPeer({ kind: MESSAGE_KIND, type: 'hello', protocol: 1 }, root?.opener || popup);
        } else {
          const ready = message('ready');
          sendToPeer(ready, root?.opener || popup);
          channel?.postMessage?.(ready);
        }
      }
      return manager;
    }

    function open(initialState) {
      if (closed) return null;
      let shellNeedsBootstrap = false;
      if (popup && !isWindowClosed(popup)) {
        popup.focus?.();
        // Re-opening must not erase a live child UI; only rebuild a window
        // that was externally navigated away from our shell.
        shellNeedsBootstrap = !shellRoot(popup);
      } else if (role === 'parent') {
        const opener = options.open || root?.open;
        if (typeof opener !== 'function') return null;
        // Open an about:blank same-origin document and replace it with our
        // inert review shell.  Navigating to ParaTranz would load its page
        // layout and can leak URL/query state; all review data travels below
        // through the origin- and source-checked message channel.
        popup = opener.call(root, '', options.stableName || options.target || DEFAULT_TARGET, options.features || DEFAULT_FEATURES);
        shellNeedsBootstrap = true;
      }
      if (shellNeedsBootstrap) writeShell(popup);
      // Install the parent message listener before mounting any child UI. The
      // child mount may synchronously attach and send its hello handshake.
      attach(popup);
      // Consumers such as 50-ui may mount the complete review panel directly
      // into this document. The callback receives only the isolated shell
      // document/root; it never needs to inspect or navigate ParaTranz DOM.
      if (typeof options.onShellReady === 'function') {
        try { options.onShellReady(popup?.document || null, shellRoot(popup), popup); } catch (_) { /* optional mount hook */ }
      }
      const init = message('init', initialState === undefined ? undefined : { review: initialState });
      sendToPeer(init);
      if (initialState !== undefined) publish({ review: initialState });
      return popup;
    }

    function publish(payload) {
      if (closed) return false;
      const safe = cloneState(payload);
      if (safe && typeof safe === 'object' && Object.prototype.hasOwnProperty.call(safe, 'review')) reviewContent = safe.review;
      const packet = message('state', safe);
      let sent = sendToPeer(packet);
      if (!sent && channel) {
        try { channel.postMessage(packet); sent = true; } catch (_) { /* no transport */ }
      }
      return sent;
    }

    function handleMessage(event) {
      const packet = event?.data;
      if (!packet || packet.kind !== MESSAGE_KIND) return false;
      if (event?.origin && event.origin !== targetOrigin) return false;
      const peer = connectionPeer();
      if (event?.source && peer && event.source !== peer) return false;
      if (packet.type === 'hello') {
        // A hello is accepted only from the exact WindowProxy returned by
        // this manager's own window.open call.  In particular, do not accept
        // arbitrary same-origin messages while no popup is attached yet.
        if (role !== 'parent' || !popup || !event?.source || event.source !== popup) return false;
        popup = event.source;
        handshakeComplete = true;
        sendToPeer({ kind: MESSAGE_KIND, type: 'handshake', protocol: 1, channelId, sessionId }, event.source);
        startChannel();
        if (reviewContent != null) sendToPeer(message('state', { review: reviewContent }), event.source);
        return true;
      }
      if (packet.type === 'handshake') {
        if (role !== 'child' || !event?.source || (root?.opener && event.source !== root.opener)) return false;
        if (!packet.channelId || !packet.sessionId) return false;
        channelId = text(packet.channelId);
        sessionId = text(packet.sessionId);
        handshakeComplete = true;
        popup = event.source;
        startChannel();
        const ready = message('ready');
        sendToPeer(ready, event.source);
        channel?.postMessage?.(ready);
        return true;
      }
      if (!handshakeComplete || packet.channelId !== channelId || packet.sessionId !== sessionId) return false;
      if (packet.type === 'ready') {
        if (role === 'parent') {
          sendToPeer(message('init', reviewContent == null ? undefined : { review: reviewContent }), event.source || popup);
          if (reviewContent != null) sendToPeer(message('state', { review: reviewContent }), event.source || popup);
        }
        return true;
      }
      if (packet.type === 'state' || packet.type === 'init') {
        const payload = cloneState(packet.payload);
        if (payload && typeof payload === 'object' && Object.prototype.hasOwnProperty.call(payload, 'review')) {
          reviewContent = payload.review;
          if (mount) {
            try { mount(reviewContent, manager); } catch (_) { /* UI mount failures do not break transport */ }
          }
        }
        listeners.forEach(listener => {
          try { listener(payload, packet, manager); } catch (_) { /* listener isolation */ }
        });
        return true;
      }
      if (packet.type === 'close') {
        emitDisconnect('peer-closed');
        // A remote close is terminal for this transport too.  Tear down the
        // listener/channel immediately; do not attempt to notify the peer
        // again (it has already gone away).
        close({ notify: false, closeWindow: false });
        return true;
      }
      return false;
    }

    function mountReviewContent(content, callback) {
      reviewContent = cloneState(content);
      if (typeof callback === 'function') mount = callback;
      if (mount) {
        try { mount(reviewContent, manager); } catch (_) { /* UI mount failures are isolated */ }
      }
      publish({ review: reviewContent });
      return reviewContent;
    }

    function close(closeOptions = {}) {
      if (closed) return false;
      const packet = message('close');
      try { channel?.postMessage?.(packet); } catch (_) { /* closing is best effort */ }
      if (closeOptions.notify !== false) sendToPeer(packet);
      closed = true;
      stopMonitor();
      root?.removeEventListener?.('message', handleMessage);
      channel?.removeEventListener?.('message', onChannelMessage);
      channel?.close?.();
      channel = null;
      if (role === 'parent' && closeOptions.closeWindow !== false) {
        try { popup?.close?.(); } catch (_) { /* browser may deny close */ }
      }
      popup = null;
      closeListeners.forEach(listener => {
        try { listener(manager); } catch (_) { /* listener isolation */ }
      });
      listeners.clear();
      disconnectListeners.clear();
      closeListeners.clear();
      return true;
    }

    const manager = {
      role,
      get channelId() { return channelId; },
      get sessionId() { return sessionId; },
      targetOrigin,
      get popup() { return popup; },
      get channel() { return channel; },
      get reviewContent() { return reviewContent; },
      get closed() { return closed; },
      get disconnected() { return disconnected; },
      open,
      attach,
      publish,
      mountReviewContent,
      setMount(callback) { mount = typeof callback === 'function' ? callback : null; return manager; },
      onState(listener) { if (typeof listener === 'function') listeners.add(listener); return () => listeners.delete(listener); },
      onDisconnect(listener) {
        if (typeof listener !== 'function') return () => {};
        if (disconnected) {
          try { listener('opener-disconnected', manager); } catch (_) { /* listener isolation */ }
          return () => {};
        }
        disconnectListeners.add(listener);
        return () => disconnectListeners.delete(listener);
      },
      onClose(listener) { if (typeof listener === 'function') closeListeners.add(listener); return () => closeListeners.delete(listener); },
      handleMessage,
      checkConnection,
      close,
    };

    startChannel();
    if (role === 'child' && options.autoConnect !== false) attach(popup);
    return manager;
  }

  function openPopout(options = {}, initialState) {
    return createPopout(options).open(initialState);
  }

  return {
    MESSAGE_KIND,
    createPopout,
    openPopout,
    sanitizeUrl: value => popoutUrl(global, value),
  };
});

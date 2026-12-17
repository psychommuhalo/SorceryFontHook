// sorcery-paratranz-review:module=52-ui-settings
(function (ns) {
  'use strict';
  const key = 'sorcery-paratranz-settings';

  function bind(host, refresh, onTheme) {
    const { storage, readToken, writeToken } = ns.core;
    const values = storage.get(key, {});
    const settings = host.querySelector('.pt-settings');
    settings.innerHTML = `
      <label>主题 <select name="theme">
        <option value="auto">跟随页面</option><option value="light">浅色</option><option value="dark">深色</option>
      </select></label>
      <label><input type="checkbox" name="showEnglishSentence">原文</label>
      <label><input type="checkbox" name="flowEnabled">流程图</label>
      <form><input type="password" aria-label="ParaTranz API Token" autocomplete="off">
        <button type="submit">保存令牌</button><button type="button">清除</button>
      </form>
      <small data-field="review-version">Sorcery 校对 v${ns.ui.reviewVersion()}</small>`;
    const theme = settings.querySelector('select');
    const english = settings.querySelector('[name=showEnglishSentence]');
    const flow = settings.querySelector('[name=flowEnabled]');
    const form = settings.querySelector('form');
    const token = form.querySelector('input');
    theme.value = values.theme || 'auto';
    english.checked = values.showEnglishSentence !== false;
    flow.checked = values.flowEnabled !== false;

    function apply() {
      host.dataset.theme = theme.value;
      onTheme(theme.value);
      host.querySelector('.pt-source').hidden = !english.checked;
      host.querySelector('.pt-flow').hidden = !flow.checked;
      token.placeholder = readToken() ? '已保存令牌' : 'ParaTranz API Token';
    }
    settings.onchange = event => {
      if (event.target === token) return;
      storage.set(key, { theme: theme.value, showEnglishSentence: english.checked, flowEnabled: flow.checked });
      apply();
    };
    function setToken(value) {
      writeToken(value);
      token.value = '';
      apply();
      refresh();
    }
    form.onsubmit = event => {
      event.preventDefault();
      if (token.value.trim()) setToken(token.value);
    };
    form.querySelector('[type=button]').onclick = () => setToken('');
    const toggle = host.querySelector('[data-action=settings]');
    toggle.onclick = () => {
      settings.hidden = !settings.hidden;
      toggle.setAttribute('aria-expanded', String(!settings.hidden));
    };
    apply();
  }

  ns.uiSettings = { bind };
})(globalThis.SorceryParaTranz);

// sorcery-paratranz-review:module=51-ui-writeback
(function installWriteback(root, factory) {
  const namespace = root.SorceryParaTranz || (root.SorceryParaTranz = {});
  const api = factory(namespace);
  namespace.writeback = api;
  if (typeof module === 'object' && module.exports) module.exports = api;
})(globalThis, function (namespace) {
  'use strict';

  async function save(draft, api) {
    const pending = [...namespace.structuredEdit.pendingEdits(draft)];
    for (const { edit, translation } of pending) {
      await api.saveStringAsCurrentUser(edit.row.id, translation);
      edit.saved = edit.row.translation = translation;
    }
  }

  return { save };
});

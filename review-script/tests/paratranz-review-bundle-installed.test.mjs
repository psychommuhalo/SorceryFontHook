import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

test('installed bundle expands real nested complete sentences instead of exposing slot tokens', async () => {
  await import(process.env.SORCERY_REVIEW_TEST_BUNDLE
    ? pathToFileURL(resolve(process.env.SORCERY_REVIEW_TEST_BUNDLE)).href
    : '../userscript/sorcery-paratranz-review.user.js');
  for (const [name, side, forbidden, expected] of [
    ['elvin', 'playerLines', /⟦(?:BearDownOnHim|ButHeIsToo):/, /趁他转身时击中了他的侧腹/],
    ['assassin', 'monsterLines', /⟦(?:ButHeHasUnderestimated|YourOwnBladeIs|BladesMeetInA):/, /双剑相交/],
  ]) {
    const file = '../../utf8/模版句/Sorcery1/FightScenes/' + name + '_extract.csv.json';
    const key = 'Sorcery1.' + name + '.situationContent.opening.plays.' + side + '.strong.0.0.__template__';
    const rows = JSON.parse(readFileSync(new URL(file, import.meta.url)));
    const rebuilt = globalThis.SorceryParaTranz.sentences.rebuildCurrent(rows, rows.find(row => row.key === key));
    assert.equal(rebuilt.row.key, key);
    assert.doesNotMatch(rebuilt.englishComplete, /⟦[^⟦⟧]+⟧/);
    assert.doesNotMatch(rebuilt.chineseComplete, forbidden);
    assert.match(rebuilt.chineseComplete, expected);
  }
});

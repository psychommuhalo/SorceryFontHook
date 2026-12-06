import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

test('installed bundle expands real nested complete sentences instead of exposing slot tokens', async () => {
  await import(process.env.SORCERY_REVIEW_TEST_BUNDLE
    ? pathToFileURL(resolve(process.env.SORCERY_REVIEW_TEST_BUNDLE)).href
    : '../userscript/sorcery-paratranz-review.user.js');
  const cases = [
    {
      file: '../../../../Localization/Sorcery1/FightScenes/elvin_extract.csv.json',
      key: 'Sorcery1.elvin.situationContent.opening.plays.playerLines.strong.0.0.__template__',
      forbidden: /⟦(?:BearDownOnHim|ButHeIsToo):/,
      expected: /趁他转身时击中了他的侧腹/,
    },
    {
      file: '../../../../Localization/Sorcery1/FightScenes/assassin_extract.csv.json',
      key: 'Sorcery1.assassin.situationContent.opening.plays.monsterLines.strong.0.0.__template__',
      forbidden: /⟦(?:ButHeHasUnderestimated|YourOwnBladeIs|BladesMeetInA):/,
      expected: /双剑相交/,
    },
  ];
  for (const fixture of cases) {
    const rows = JSON.parse(readFileSync(new URL(fixture.file, import.meta.url), 'utf8'));
    const selected = rows.find(row => row.key === fixture.key);
    const rebuilt = globalThis.SorceryParaTranz.sentences.rebuildCurrent(rows, selected);
    assert.equal(rebuilt?.row?.key, fixture.key);
    assert.doesNotMatch(rebuilt?.englishComplete || '', /⟦[^⟦⟧]+⟧/);
    assert.doesNotMatch(rebuilt?.chineseComplete || '', fixture.forbidden);
    assert.match(rebuilt?.chineseComplete || '', fixture.expected);
  }
});

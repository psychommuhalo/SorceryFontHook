import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import test from 'node:test';
import {Document} from './fixtures/assignment-document.mjs';
import cards from '../userscript/49-assignment-ui.js';

test('S2 preselection swaps the two occurrences locally and requires confirmation', () => {
  const person = JSON.parse(readFileSync(new URL('../../../tests/fixtures/s2_stub_person_postpositive.json',import.meta.url)));
  const slots = person.sourceSkeleton.match(/⟦[^⟧]+⟧/g);
  const choices = slots.map((_,groupIndex) => ({groupIndex, raw:['{一个|一位}','{你见过的|}'][groupIndex], candidates:slots.map((token,slotIndex)=>({slotIndex,token,parentPath:'person',slotRef:`s2:person:${slotIndex}`,candidateRef:`${groupIndex}:${slotIndex}`,leafCount:2}))}));
  const document=new Document(), changes=[];
  const controller=cards.mountPreselectionCards(document.body,choices,{document,onChange:event=>changes.push(event)});
  assert.equal(controller.element.querySelectorAll('input').length,0);
  assert.equal(controller.valid,false);
  assert.equal(controller.move(0,1),true);
  assert.equal(controller.valid,false);
  assert.deepEqual(controller.getAssignments().map(item=>item.token),person.reorderedSkeleton.match(/⟦[^⟧]+⟧/g));
  assert.deepEqual(controller.getAssignments().map(item=>[item.slotRef,item.candidateRef]),[['s2:person:1','0:1'],['s2:person:0','1:0']]);
  assert.equal(changes[0].reason,'order');
  controller.confirmBatch();
  assert.equal(controller.valid,true);
  const saved=controller.getAssignments();
  for (const destination of [-1,0,2,99]) assert.equal(controller.move(0,destination),false);
  assert.deepEqual(controller.getAssignments(),saved);
  controller.destroy();
  assert.equal(document.body.children.length,0);
});

const slot = (groupIndex,slotIndex) => ({parentPath:'root',token:'⟦Repeated:01⟧',leafCount:2,slotIndex,slotRef:`owner:${slotIndex}`,candidateRef:`${groupIndex}:${slotIndex}`});
const mount = edges => {
  const document = new Document();
  return cards.mountPreselectionCards(document.body,edges.map((indices,groupIndex)=>({groupIndex,displayText:'同文',candidates:indices.map(index=>slot(groupIndex,index))})),{document});
};
test('one-to-one assignment follows candidate refs even when every visible token and translation matches', () => {
  const controller = mount([[1],[0]]);
  assert.deepEqual(controller.getAssignments().map(item=>[item.groupIndex,item.slotRef,item.candidateRef]),[[0,'owner:1','0:1'],[1,'owner:0','1:0']]);
  assert.equal(controller.move(0,1),false);
});
test('ambiguous peers require confirmation and impossible matches never confirm', () => {
  const peers=mount([[0,1],[0,1]]);
  assert.equal(peers.valid,false);
  peers.move(0,1); peers.confirmBatch();
  assert.equal(peers.valid,true);
  assert.deepEqual(peers.getAssignments().map(item=>item.slotRef),['owner:1','owner:0']);
  const missing=mount([[0],[0]]);
  assert.equal(missing.valid,false);
  assert.equal(missing.confirmBatch(),false);
});

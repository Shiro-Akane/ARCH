import test from 'node:test';
import assert from 'node:assert/strict';
import {canQueuePreview,previewInputIssue} from '../src/data/previewScheduling.ts';
import type {CoreParameter} from '../src/host/previewContracts.ts';
const parameters=[{key:'x_pos',type:'float'}] as CoreParameter[];
test('only an owned live session accepts replacement edits during generation',()=>{
 const status = {
  ready:true, state:'generating' as const, requestId:'active',
  session:{generation:1, processToken:'worker', stage:'setup'},
  queue:{activeRequestId:'active', pendingRequestId:'pending', replacedPending:0}
 };
 for (const id of ['active','pending']) {
  assert.ok(canQueuePreview(status,id));
  assert.equal(canQueuePreview(null,id),false);
  assert.equal(canQueuePreview({...status,ready:false},id),false);
  assert.equal(canQueuePreview({...status,state:'cancelled'},id),false);
  assert.equal(canQueuePreview({...status,session:undefined},id),false);
  assert.equal(canQueuePreview({...status,session:{...status.session,stage:'complete'}},id),false);
 }
 assert.equal(canQueuePreview(status,'foreign'),false);
 assert.equal(canQueuePreview(status,null),false);
});
test('automatic Preview holds incomplete known numeric input without changing raw text',()=>{
 for(const token of ['-','+','.','1e','1e-','NaN','Infinity','1x','1e999','1e-999']){
  const text='x_pos = '+token+' # editing\nunknown = keep\n';
  assert.match(previewInputIssue(text,parameters)??'',/^x_pos:/);
  assert.equal(text,'x_pos = '+token+' # editing\nunknown = keep\n');
 }
 for(const token of ['.3','0.32','3e-1','-0.3'])assert.equal(previewInputIssue('x_pos='+token,parameters),undefined);
});
test('unknown model types and omitted keys never inherit invented numeric constraints',()=>{
 assert.equal(previewInputIssue('custom=-',parameters),undefined);
 assert.equal(previewInputIssue('x_pos=-',undefined),undefined);
 assert.equal(previewInputIssue('# missing x_pos',parameters),undefined);
});

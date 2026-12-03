import test from 'node:test';
import assert from 'node:assert/strict';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';
import {validateBuildEvents,validateBuildSnapshot} from '../src/host/BuildAdapter.ts';
import {validateConfigureStatus} from '../src/host/ConfigureAdapter.ts';

test('build responses reject incompatible protocol, stale project/build ID and unordered output',()=>{
 const snapshot={protocolVersion:PROTOCOL_VERSION,projectId:'p',configured:false,state:'not-configured',
  mappingState:'unknown',binaryState:'freshness-unknown',freshnessReason:'none',changedInputs:[]};
 assert.equal(validateBuildSnapshot(snapshot,'p').state,'not-configured');
 for(const invalid of [{...snapshot,lastSuccessfulBuild:{}},{...snapshot,latestResult:{projectId:'wrong'}},
  {...snapshot,protocolVersion:'1.1'}])assert.throws(()=>validateBuildSnapshot(invalid,'p'));
 assert.throws(()=>validateBuildSnapshot(snapshot,'other'));
 const events={protocolVersion:PROTOCOL_VERSION,projectId:'p',buildId:'b',events:[],truncated:false,lastSequence:0};
 validateBuildEvents(events,'p','b');
 assert.throws(()=>validateBuildEvents(events,'p','old'));
 assert.throws(()=>validateBuildEvents({...events,events:[{projectId:'p',buildId:'b',sequence:0,kind:'stdout'}]},'p','b'));
});

test('Configure response requires current project/version and truthful operation identity',()=>{
 const base={protocolVersion:PROTOCOL_VERSION,projectId:'p',active:false,available:false};
 assert.equal(validateConfigureStatus(base,'p').available,false);
 for(const value of [{...base,projectId:'old'},{...base,protocolVersion:'old'},{...base,active:true}]){
  assert.throws(()=>validateConfigureStatus(value,'p'));
 }
 const id='00000000-0000-0000-0000-000000000001';
 const success={protocolVersion:PROTOCOL_VERSION,projectId:'p',active:false,profileId:'cpu',operationId:id,latest:{id,profileId:'cpu',state:'succeeded',exitCode:0}};
 assert.equal(validateConfigureStatus(success,'p').latest?.state,'succeeded');
 assert.throws(()=>validateConfigureStatus({...success,latest:{...success.latest,exitCode:1}},'p'));
 assert.throws(()=>validateConfigureStatus({...success,operationId:'old'},'p'));
});

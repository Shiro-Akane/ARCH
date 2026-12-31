import test from 'node:test';
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {validateRunPreparation,validateRunAcceptance,validateRunStatus,validateExecutionPreflight} from '../src/host/RunAdapter.ts';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';
const id='11111111-1111-4111-8111-111111111111';
const expected={projectId:'p',caseId:'Sod',mode:'run' as const,configRevision:'a'.repeat(64),configPath:'case.par',binaryPath:'bin/ARCH'};
async function fixture(){
 const inspection=JSON.parse(await readFile(new URL('../../tests/api/fixtures/configuration/sod-valid.json',import.meta.url),'utf8'));
 inspection.identity={caseId:'Sod',configRevision:expected.configRevision,requestId:id};
 const fingerprint={sha256:expected.configRevision,size:4,modifiedTime:'2026-10-02T00:00:00Z'};
 return {protocolVersion:PROTOCOL_VERSION,projectId:'p',planId:id,caseId:'Sod',mode:'run',createdAt:'2026-10-02T00:00:00Z',
  binary:{relativePath:'bin/ARCH',fingerprint,sourceClaim:'compiled-version-only'},config:{relativePath:'case.par',fingerprint},
  inspection,pathChecks:[],issues:[],canConfirm:true,simulationReadiness:'core-startup-pending',checkpointPath:null,
  backend:{schemaVersion:'1.0',version:'1',kind:'execution-preflight',status:'ok',
   identity:{caseId:'Sod',configRevision:expected.configRevision,requestId:id},
   execution:{meshConstruction:'not_executed',timeStepping:'not_executed'},
   data:{requestedBackend:'cpu',resolvedBackend:'cpu',linearSolver:'denselu',fallbackReason:''},diagnostics:[]},
  pendingChecks:['Core startup']};
}
test('build hints must match the missing capability and cannot enable an unimplemented model',async()=>{
 const {backend}=await fixture();
 const check=(code:string,option:string,value='ON')=>validateExecutionPreflight({...backend,status:'error',data:null,
  diagnostics:[{severity:'error',code,message:'Missing capability',remediation:{option,value}}]},backend.identity);
 for(const feature of ['CUDA','SRHD_CUDA','KLU','CUDSS']){
  const option='ARCH_ENABLE_'+feature;
  assert.equal(check(feature+'_NOT_BUILT',option).diagnostics[0].remediation?.option,option);
 }
 assert.throws(()=>check('CUDA_NOT_BUILT','ARCH_ENABLE_KLU'));
 assert.throws(()=>check('SRHD_CUDA_NOT_BUILT','ARCH_ENABLE_CUDA'));
 assert.throws(()=>check('CUDA_RUNTIME_UNAVAILABLE','ARCH_ENABLE_SRHD_CUDA'));
 assert.throws(()=>check('CUDSS_NOT_BUILT','ARCH_ENABLE_CUDSS','OFF'));
 assert.throws(()=>check('HYDRO_MODEL_NOT_IMPLEMENTED','ARCH_ENABLE_SRHD'));
 assert.throws(()=>check('CUDA_RUNTIME_UNAVAILABLE','ARCH_ENABLE_CUDA'));
 assert.throws(()=>check('CUDSS_RUNTIME_UNAVAILABLE','ARCH_ENABLE_CUDSS'));
 const withHint=(overrides:Record<string,unknown>)=>validateExecutionPreflight({...backend,status:'error',data:null,
  diagnostics:[{severity:'error',code:'CUDA_NOT_BUILT',message:'Missing CUDA',
   remediation:{option:'ARCH_ENABLE_CUDA',value:'ON'},...overrides}]},backend.identity);
 assert.throws(()=>withHint({parameterKey:42}));
 assert.throws(()=>withHint({remediation:{option:'ARCH_ENABLE_CUDA',value:'ON',command:'unexpected'}}));
 assert.equal(withHint({remediation:undefined}).status,'error');
});
test('client Run plan rejects stale input/project/binary and false readiness claims',async()=>{
 const good=await fixture();assert.equal(validateRunPreparation(good,expected).planId,id);
 for(const bad of [
  {...good,projectId:'other'},
  {...good,caseId:'Other'},
  {...good,binary:{...good.binary,relativePath:'other/ARCH'}},
  {...good,binary:{...good.binary,sourceClaim:'current'}},
  {...good,config:{...good.config,fingerprint:{...good.config.fingerprint,sha256:'b'.repeat(64)}}},
  {...good,issues:['error']},
  {...good,pathChecks:[{key:'out_dir',role:'output-directory',cwd:'/project',resolvedPath:'/project/output',status:'error',message:'Not writable'}]},
  {...good,simulationReadiness:'ready'},
  {...good,backend:null},
  {...good,backend:{...good.backend,identity:{...good.backend.identity,configRevision:'b'.repeat(64)}}},
  {...good,backend:{...good.backend,execution:{...good.backend.execution,timeStepping:'started'}}},
  {...good,backend:{...good.backend,data:{...good.backend.data,resolvedBackend:'cuda'}}},
  {...good,inspection:{...good.inspection,status:'error',completeness:{...good.inspection.completeness,state:'invalid'}}},
 ])assert.throws(()=>validateRunPreparation(bad,expected));
 assert.throws(()=>validateRunPreparation({...good,mode:'restart'}, {...expected,mode:'restart'}),/checkpoint missing/);
});
test('model-aware preflight must agree with inspection, including missing identity',async()=>{
 const good=await fixture();
 const model={...good.inspection.parameters.find((p:{key:string})=>p.key==='solver'),
  key:'hydro_model',rawValue:'newtonian',parsedValue:'newtonian',resolvedValue:'newtonian'};
 good.inspection.parameters.push(model);
 assert.throws(()=>validateRunPreparation(good,expected),/hydrodynamic model/);
 const reply=(hydroModel:string)=>({...good,backend:{...good.backend,data:{...good.backend.data,hydroModel}}});
 assert.equal(validateRunPreparation(reply('newtonian'),expected).backend?.data?.hydroModel,'newtonian');
 assert.throws(()=>validateRunPreparation(reply('srhd'),expected),/hydrodynamic model/);
 model.resolvedValue='srhd';
 assert.equal(validateRunPreparation(reply('srhd'),expected).backend?.data?.hydroModel,'srhd');
 const heat=reply('srhd');
 Object.assign(heat.backend.data,{diffusionIntegrator:'sr_heat_rk2',heatRelaxationSeconds:1e-11});
 assert.equal(validateRunPreparation(heat,expected).backend?.data?.heatRelaxationSeconds,1e-11);
 for(const value of [0,-1,Infinity,NaN,undefined,'1']){
  Object.assign(heat.backend.data,{heatRelaxationSeconds:value});
  assert.throws(()=>validateRunPreparation(heat,expected),/selection/);
 }
 for(const diffusionIntegrator of ['rkl2',['none'],['sr_heat_rk2']]){
  Object.assign(heat.backend.data,{diffusionIntegrator,heatRelaxationSeconds:undefined});
  assert.throws(()=>validateRunPreparation(heat,expected),/selection/);
 }
 const device=reply('srhd');
 const selected=good.inspection.parameters.find((p:{key:string})=>p.key==='compute_backend');
 Object.assign(device.backend.data,{requestedBackend:'cuda',resolvedBackend:'cuda'});
 assert.throws(()=>validateRunPreparation(device,expected),/selection/);
 for(const requestedBackend of ['cuda','auto']){
  selected.resolvedValue=requestedBackend;
  Object.assign(device.backend.data,{requestedBackend,diffusionIntegrator:'sr_heat_rk2',heatRelaxationSeconds:1e-11});
  assert.equal(validateRunPreparation(device,expected).backend?.data?.resolvedBackend,'cuda');
 }
 Object.assign(device.backend.data,{linearSolver:'cudss'});
 assert.throws(()=>validateRunPreparation(device,expected),/selection/);
 selected.resolvedValue='cpu';
 assert.throws(()=>validateRunPreparation(reply('grhd'),expected),/selection/);
 assert.throws(()=>validateRunPreparation(reply('newtonian'),expected),/hydrodynamic model/);
});
test('client handoff/status keeps exact run ownership and verified completion semantics',()=>{
 const state={runId:id,state:'succeeded',workerPid:10,startedAt:'2026-10-02T00:00:00Z',finishedAt:'2026-10-02T00:00:01Z',exitCode:0};
 const accepted={protocolVersion:PROTOCOL_VERSION,projectId:'p',runId:id,terminalPid:9,state};
 assert.equal(validateRunAcceptance(accepted,'p').runId,id);
 assert.equal(validateRunStatus({...state,protocolVersion:PROTOCOL_VERSION,projectId:'p'},'p',id).exitCode,0);
 const headless={protocolVersion:PROTOCOL_VERSION,projectId:'p',runId:id,workerPid:10,headless:true,state:{...state,state:'running',finishedAt:undefined,exitCode:undefined}};
 assert.equal(validateRunAcceptance(headless,'p').workerPid,10);
 for(const bad of [{...accepted,projectId:'other'},{...accepted,state:{...state,runId:'other'}},
  {...accepted,state:{...state,exitCode:1}},{...accepted,state:{...state,finishedAt:undefined}},
  {...accepted,terminalPid:undefined},{...headless,workerPid:undefined},{...headless,terminalPid:9}])
  assert.throws(()=>validateRunAcceptance(bad,'p'));
});

import {validateRunHistory} from '../src/host/RunAdapter.ts';
test('history preserves unknown status and rejects stale projects or invented successful records',()=>{
 const item={runId:'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa',state:null,diagnostic:'Supervisor unavailable'};
 const response={protocolVersion:PROTOCOL_VERSION,projectId:'p',records:[item]};
 assert.equal(validateRunHistory(response,'p')[0].state,null);
 assert.throws(()=>validateRunHistory(response,'old'));
 assert.throws(()=>validateRunHistory({...response,records:[{...item,diagnostic:null}]},'p'));
 assert.throws(()=>validateRunHistory({...response,records:[item,item]},'p'));
});

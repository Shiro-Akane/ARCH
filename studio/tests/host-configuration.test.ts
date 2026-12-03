import test from 'node:test';
import assert from 'node:assert/strict';
import {ConfigurationAdapter} from '../host/configuration.ts';
import {previewFixture} from './preview-fixture.ts';
import {createHostServer,listenLocal} from '../host/server.ts';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';
test('configuration rejects browser command authority and stale config identity before spawning',async()=>{
 const f=await previewFixture();try{
  const adapter=new ConfigurationAdapter(f.preview);
  const request={projectId:'p',caseId:'Sod' as const,configText:f.request.configText,configRevision:f.request.configRevision};
  for(const extra of [{program:'/bin/sh'},{argv:[]},{args:[]},{cwd:'/tmp'},{env:{}},{shell:true},{caseId:'Other'},{projectId:'other'},{configRevision:'old'},{configText:'x'.repeat(1048577)},{configText:'\0'}])await assert.rejects(adapter.inspect({...request,...extra} as never),/Invalid configuration/);
 }finally{await f.cleanup();}
});
test('configuration endpoints retain exact origin, protocol and request field boundaries',async()=>{
 const f=await previewFixture();const reader={configuration:new ConfigurationAdapter(f.preview),snapshot:()=>({session:{projectId:'p'},host:{}}) as never,refresh:async()=>({}) as never};
 const server=createHostServer(reader,'http://127.0.0.1:4179');try{
  await listenLocal(server,0);const url=`http://127.0.0.1:${(server.address() as {port:number}).port}/api/configuration/inspect`;
  const headers={Origin:'http://127.0.0.1:4179','X-ARCH-Studio':'1','X-ARCH-Protocol':PROTOCOL_VERSION,'Content-Type':'application/json'};
  assert.equal((await fetch(url,{method:'POST',headers:{...headers,Origin:'http://evil'},body:'{}'})).status,403);
  assert.equal((await fetch(url,{method:'POST',headers:{...headers,'X-ARCH-Protocol':'1.2'},body:'{}'})).status,426);
  assert.equal((await fetch(url,{method:'POST',headers,body:JSON.stringify({projectId:'p',caseId:'Sod',configText:f.request.configText,configRevision:f.request.configRevision,shell:true})})).status,400);
 }finally{await new Promise<void>(resolve=>server.close(()=>resolve()));await f.cleanup();}
});

import {copyFile,readFile,writeFile} from 'node:fs/promises';
import {inputs,makeManifest,saveManifest} from '../host/buildManifest.ts';
import {createHash} from 'node:crypto';
test('fixed inspection process returns exact stdin identity, retains structured errors and rejects changed build',async()=>{
 const f=await previewFixture();try{
  const bin=f.root+'/build/bin';
  await copyFile(new URL('../../tests/api/fixtures/configuration/sod-valid.json',import.meta.url),bin+'/sod-valid.json');
  await copyFile(new URL('./fixtures/mainline-config-schema.json',import.meta.url),bin+'/schema.json');
  const script=`#!${process.execPath}
const {createHash}=require('node:crypto');
const [command,caseId,stdinFlag,requestFlag,requestId]=process.argv.slice(2);
if(command==='--preview-capabilities'){
 console.log(JSON.stringify({schemaVersion:'1.0',kind:'preview-capabilities',cases:['Sod'],dimensions:[1]}));
}else if(command==='--config-schema'){
 console.log(JSON.stringify(require('./schema.json')));
}else if(command==='--inspect-config' && stdinFlag==='--config-stdin' && requestFlag==='--request-id'){
 let input='';
 process.stdin.setEncoding('utf8');
 process.stdin.on('data',chunk=>input+=chunk);
 process.stdin.on('end',()=>{
  const result=require('./sod-valid.json');
  result.identity={caseId,requestId,configRevision:createHash('sha256').update(input).digest('hex')};
  if(input.includes('invalid')){
   result.status='error';
   result.completeness.state='invalid';
   result.diagnostics=[{severity:'error',code:'INVALID_INTEGER',parameterKey:'nblockx1',message:'invalid',module:'Grid',conditionId:'always',expected:{type:'int',units:null},locations:[],relatedKeys:[]}];
   process.exitCode=3;
  }
  setTimeout(()=>console.log(JSON.stringify(result)),input.includes('slow')?100:0);
 });
}else{
 process.exitCode=2;
}
`;
  await writeFile(bin+'/ARCH',script,{mode:0o755});await writeFile(f.root+'/disk.par','original');
  await saveManifest(f.p,await makeManifest(f.p,'p','configuration-build',new Date().toISOString(),await inputs(f.p),undefined,{}));await f.build.initialize();
  const adapter=new ConfigurationAdapter(f.preview);
  const request=(configText:string)=>({projectId:'p',caseId:'Sod' as const,configText,configRevision:createHash('sha256').update(configText).digest('hex')});
  const result=await adapter.inspect(request('nblockx1=8\n# unsaved\n'));
  assert.equal(result.identity.configRevision,request('nblockx1=8\n# unsaved\n').configRevision);assert.equal(result.identity.buildId,'configuration-build');assert.equal(await readFile(f.root+'/disk.par','utf8'),'original');
  assert.equal((await adapter.inspect(request('invalid'))).core.status,'error');
  const pending=adapter.inspect(request('slow'));await new Promise(resolve=>setTimeout(resolve,40));await writeFile(f.root+'/case.cpp','changed');await assert.rejects(pending,/current successful Preview build|Build changed/);
 }finally{await f.cleanup();}
});

test('static registry survives overlapping schema requests without enabling Preview',async()=>{
 const f=await previewFixture();
 try{
  const bin=f.root+'/build/bin';
  await copyFile(new URL('../../tests/api/fixtures/workflow/registered-cases.json',import.meta.url),bin+'/registry.json');
  await copyFile(new URL('./fixtures/mainline-config-schema.json',import.meta.url),bin+'/schema.json');
  const script=`#!${process.execPath}
const fs=require('node:fs');
const command=process.argv[2];
fs.appendFileSync('static-commands.log',command+'\\n');
const result=command==='--list-cases'?require('./registry.json'):require('./schema.json');
setTimeout(()=>console.log(JSON.stringify(result)),100);
`;
  await writeFile(bin+'/ARCH',script,{mode:0o755});
  const adapter=new ConfigurationAdapter({root:f.root,projectId:'p',binaryRelativePath:'build/bin/ARCH'});
  const [catalog,cases,alsoCases]=await Promise.all([adapter.schema(),adapter.discovery(),adapter.discovery()]);
  assert.equal(cases.binarySha256,catalog.binarySha256);
  assert.deepEqual(cases,alsoCases);
  assert.ok(cases.buildId.startsWith('selected-binary:'));
  assert.deepEqual(cases.fieldModels,[]);assert.equal(cases.amr,null);
  assert.equal((await readFile(f.root+'/static-commands.log','utf8')).split('\n').filter(x=>x==='--list-cases').length,1);
  assert.equal((await f.preview.readiness()).ready,false);
 }finally{await f.cleanup();}
});

test('configuration rejects pending selected source before inspecting or mutating input',async()=>{
 const f=await previewFixture();try{
  const adapter=new ConfigurationAdapter(f.preview);adapter.assertCase=async()=>{throw new Error('pending source binding');};
  await assert.rejects(adapter.inspect({projectId:'p',caseId:'Sod',configText:f.request.configText,configRevision:f.request.configRevision}),/pending source binding/);
  assert.equal((await f.preview.readiness()).ready,true);
 }finally{await f.cleanup();}
});

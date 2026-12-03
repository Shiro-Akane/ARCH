import {PROTOCOL_VERSION} from '../src/host/contracts.ts';
import test from 'node:test';import assert from 'node:assert/strict';
import {createHostServer,listenLocal} from '../host/server.ts';
import type {ProjectSnapshot} from '../src/host/contracts.ts';
const snapshot:ProjectSnapshot={host:{protocolVersion:PROTOCOL_VERSION,hostKind:'local',platform:'test',projectRoot:'/project',capabilities:{readProject:true,writeConfig:false,build:false,preview:false,watchFiles:false}},session:{projectId:'id',displayName:'project',projectRoot:'/project',sourceState:'unknown',configFileState:'unknown',binaryState:'unknown',mapping:'unknown',metadata:'unavailable',openedAt:new Date().toISOString(),refreshedAt:new Date().toISOString()}};
test('loopback host skeleton, narrow routes, exact Origin and body rejection',async t=>{
 const server=createHostServer({snapshot:()=>snapshot,refresh:async()=>snapshot},'http://127.0.0.1:5173');await listenLocal(server,0);t.after(()=>new Promise<void>(r=>server.close(()=>r())));
 const address=server.address();assert.ok(address&&typeof address!=='string');assert.equal(address.address,'127.0.0.1');const base=`http://127.0.0.1:${address.port}`;
 const headers={Origin:'http://127.0.0.1:5173','X-ARCH-Studio':'1','X-ARCH-Protocol':PROTOCOL_VERSION};
 assert.equal((await fetch(base+'/api/project',{headers})).status,200);
 assert.equal((await fetch(base+'/api/project')).status,403);
 assert.equal((await fetch(base+'/api/project',{headers:{...headers,Origin:'http://evil.example'}})).status,403);
 for(const route of ['/exec','/api/project/%2e%2e/secret','/api/project/files?path=/etc/passwd'])assert.equal((await fetch(base+route,{headers})).status,404);
 assert.equal((await fetch(base+'/shell',{headers,method:'POST'})).status,404);
 assert.equal((await fetch(base+'/api/project/refresh',{headers,method:'POST',body:JSON.stringify({command:'id'})})).status,400);
 assert.equal((await fetch(base+'/api/project?path=../secret',{headers})).status,404);
});

test('desktop-owned Host requires its launch token in addition to protocol and Origin',async t=>{
 const token='a'.repeat(64);
 const server=createHostServer({snapshot:()=>snapshot,refresh:async()=>snapshot},'http://127.0.0.1:5173',{token});
 await listenLocal(server,0);t.after(()=>new Promise<void>(r=>server.close(()=>r())));
 const address=server.address();assert.ok(address&&typeof address!=='string');
 const base='http://127.0.0.1:'+address.port;
 const headers={Origin:'http://127.0.0.1:5173','X-ARCH-Studio':'1','X-ARCH-Protocol':PROTOCOL_VERSION};
 for(const extra of [{},{'X-ARCH-Desktop-Token':'wrong'}])assert.equal((await fetch(base+'/api/health',{headers:{...headers,...extra}})).status,403);
 const response=await fetch(base+'/api/health',{headers:{...headers,'X-ARCH-Desktop-Token':token}});
 assert.equal(response.status,200);assert.equal((await response.json()).desktopToken,token);
 assert.equal((await fetch(base+'/api/health',{headers:{...headers,Origin:'http://evil.example','X-ARCH-Desktop-Token':token}})).status,403);
});

test('read-only SSH authorizes exact reads and publishes a token-free renderer health response',async t=>{
 const token='test-owner',origin='http://127.0.0.1:5173';
 const server=createHostServer({snapshot:()=>snapshot,refresh:async()=>assert.fail('Unexpected refresh')},origin,{token,readOnly:true});
 await listenLocal(server,0);t.after(()=>new Promise<void>(resolve=>server.close(()=>resolve())));
 const url='http://127.0.0.1:'+(server.address() as {port:number}).port;
 const headers={origin,'x-arch-studio':'1','x-arch-protocol':PROTOCOL_VERSION,'x-arch-desktop-token':token};
 const read=(route:string,method='GET')=>fetch(url+route,{method,headers});
 assert.equal((await (await read('/api/health')).json()).desktopToken,token);
 const health=await (await fetch(url+'/api/health',{headers:{...headers,'x-arch-public-health':'1'}})).json();
 assert.deepEqual(health,{protocolVersion:PROTOCOL_VERSION,status:'ready',projectId:snapshot.session.projectId});
 const project=await (await read('/api/project')).json();
 assert.equal(project.host.capabilities.readProject,true);
 for(const [key,value] of Object.entries(project.host.capabilities))if(key!=='readProject')assert.equal(value,false,key);
 for(const route of ['/api/config/save','/api/build','/api/run','/api/project/refresh'])assert.equal((await read(route,'POST')).status,403,route);
 for(const route of ['/api/config','/api/project/','/api/project?extra=1'])assert.equal((await read(route)).status,403,route);
 assert.equal((await read('/api/project','HEAD')).status,403);
 assert.equal((await fetch(url+'/api/project',{headers:{...headers,'x-arch-desktop-token':'another-session'}})).status,403);
 assert.equal((await fetch(url+'/api/project',{headers:{...headers,'x-arch-protocol':'0'}})).status,426);
});

if(process.platform==='linux')test('fixed SSH entry verifies protocol and site allocation before opening a project',async t=>{
 const {spawnSync}=await import('node:child_process');
 const {mkdtemp,writeFile,rm}=await import('node:fs/promises');
 const {hostname,userInfo,tmpdir}=await import('node:os');
 const {join}=await import('node:path');
 const {fileURLToPath}=await import('node:url');
 const directory=await mkdtemp(join(tmpdir(),'arch-ssh-policy-'));
 t.after(()=>rm(directory,{recursive:true,force:true}));
 const policy=join(directory,'policy.json'),user=userInfo().username,node=hostname();
 await writeFile(policy,JSON.stringify({site:'test',user,node,allocation:{variable:'ARCH_TEST_ALLOCATION',value:'granted'},projects:{}}));
 const bootstrap={site:'test',user,node,allocation:'granted',token:'a'.repeat(64),origin:'http://127.0.0.1:3212',
  port:41601,protocol:PROTOCOL_VERSION,project:'unknown',build:'cpu'};
 for(const [protocol,allocation,expected] of [
  ['0','granted',/Incompatible Studio SSH protocol/],
  [PROTOCOL_VERSION,'expired',/node or allocation mismatch/],
  [PROTOCOL_VERSION,'granted',/Project is not registered/],
 ] as const){
  const res=spawnSync(process.execPath,[fileURLToPath(new URL('../host/ssh.ts',import.meta.url))],{
   input:JSON.stringify({...bootstrap,protocol})+'\n',encoding:'utf8',timeout:5000,
   env:{...process.env,ARCH_STUDIO_SSH_POLICY:policy,ARCH_TEST_ALLOCATION:allocation}});
  assert.equal(res.status,1);assert.equal(res.stdout,'');assert.match(res.stderr,expected);
 }
});

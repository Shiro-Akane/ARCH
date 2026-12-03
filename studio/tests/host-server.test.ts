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
 assert.equal(response.status,200);
 const health=await response.json();assert.equal(health.desktopToken,token);assert.equal(health.projectId,snapshot.session.projectId);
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
 for(const [protocol,allocation,transport,expected] of [
  ['0','granted','forward',/Incompatible Studio SSH protocol/],
  [PROTOCOL_VERSION,'expired','forward',/node or allocation mismatch/],
  [PROTOCOL_VERSION,'granted','stdio',/site policy does not enable/],
  [PROTOCOL_VERSION,'granted','forward',/Project is not registered/],
 ] as const){
  const res=spawnSync(process.execPath,[fileURLToPath(new URL('../host/ssh.ts',import.meta.url))],{
   input:JSON.stringify({...bootstrap,protocol,transport,port:transport==='stdio'?null:bootstrap.port})+'\n',encoding:'utf8',timeout:5000,
   env:{...process.env,ARCH_STUDIO_SSH_POLICY:policy,ARCH_TEST_ALLOCATION:allocation}});
  assert.equal(res.status,1);assert.equal(res.stdout,'');assert.match(res.stderr,expected);
 }
});

test('stdio streams reach only the bound Studio Host and retain its access checks',async t=>{
 const {connect}=await import('node:http2');
 const {Duplex,PassThrough}=await import('node:stream');
 const {serveSshRequests}=await import('../host/ssh.ts');
 const [input,output]=[new PassThrough(),new PassThrough()];
 const origin='http://127.0.0.1:5173',token='owner';
 const {ConfigureRunner}=await import('../host/configureRunner.ts');
 const underlying=structuredClone(snapshot);
 underlying.host.capabilities.build=true;
 const configure=new ConfigureRunner({id:'local-recipe',sourceRoot:'/project',buildDirRelative:'build',generator:'Ninja',definitions:{}});
 const server=createHostServer({snapshot:()=>underlying,refresh:async()=>underlying,configure},origin,
  {token,stdio:true,allowBuild:false,runUnavailable:'Use the allocation owner.'});
 const remote=serveSshRequests(server,Duplex.from({readable:input,writable:output}));
 const client=connect('http://studio-ssh',{createConnection:()=>Duplex.from({readable:output,writable:input})});
 t.after(()=>{client.destroy();remote.destroy();});
 const probe=(route:string,headers:Record<string,string>={})=>new Promise<{status:number;body:string}>((resolve,reject)=>{
  const stream=client.request({':path':route,':authority':'studio-ssh',origin,'x-arch-studio':'1','x-arch-protocol':PROTOCOL_VERSION,'x-arch-desktop-token':token,...headers});
  let status=0,body='';
  stream.once('response',fields=>{status=fields[':status']!;});
  stream.setEncoding('utf8').on('data',chunk=>{body+=chunk;});
  stream.once('end',()=>resolve({status,body}));stream.once('error',reject);stream.end();
 });
 assert.equal(server.listening,false);
 const results=await Promise.all([
  probe('/api/project'),probe('/api/configure/status'),probe('/api/run',{':method':'POST'}),probe('/api/build',{':method':'POST'}),
  probe('/api/health',{':authority':'another-host'}),probe('/api/health',{origin:'http://127.0.0.1:3333'}),
  probe('/api/health',{'x-arch-desktop-token':'retired'}),probe('/other-service'),
 ]);
 assert.deepEqual(results.map(r=>r.status),[200,200,409,403,403,403,403,403]);
 assert.equal(JSON.parse(results[0].body).host.capabilities.build,false);
 assert.equal(JSON.parse(results[1].body).profileId,undefined);
});

if (process.platform==='linux') test('allocation owner accepts only its private socket and binds each attachment to the live grant', {timeout:15000}, async t=>{
 const {spawn,spawnSync}=await import('node:child_process');
 const {mkdtemp,readdir,writeFile,chmod,rm}=await import('node:fs/promises');
 const {hostname,userInfo,tmpdir}=await import('node:os');
 const {join}=await import('node:path');
 const {fileURLToPath}=await import('node:url');
 const {once}=await import('node:events');
 const directory=await mkdtemp(join(tmpdir(),'arch-allocation-'));
 t.after(()=>rm(directory,{force:true,recursive:true}));
 const policy=join(directory,'policy.json'), entry=fileURLToPath(new URL('../host/ssh.ts',import.meta.url));
 const deployment={site:'test',transport:'stdio',node:hostname(),user:userInfo().username,allocation:{variable:'SLURM_JOB_ID',value:'123'},projects:{}};
 await writeFile(policy,JSON.stringify(deployment));
 const env={...process.env,ARCH_STUDIO_SSH_POLICY:policy,ARCH_STUDIO_SSH_SOCKET_DIR:directory,SLURM_JOB_ID:'123',SLURM_STEP_ID:'batch'};
 const invoke=(mode:string,overrides:Record<string,string>={})=>spawnSync(process.execPath,[entry,mode],{timeout:3000,encoding:'utf8',env:{...env,...overrides}});
 await chmod(directory,0o750);
 assert.match(invoke('--serve-allocation').stderr,/0700/);
 await chmod(directory,0o700);
 assert.match(invoke('--serve-allocation',{SLURM_STEP_ID:'1'}).stderr,/batch script/);
 const owner=spawn(process.execPath,[entry,'--serve-allocation'],{env,stdio:['ignore','pipe','pipe']});
 const closed=once(owner,'close'); t.after(async()=>{owner.kill();await closed;});
 await Promise.race([once(owner.stdout,'data'),closed.then(()=>{throw Error('Allocation owner exited before startup.');})]);
 assert.equal((await readdir(directory)).filter(n=>n.endsWith('.sock')).length,1);
 assert.match(invoke('--serve-allocation').stderr,/EADDRINUSE|address already in use/);
 assert.match(invoke('--attach-allocation',{SLURM_JOB_ID:'retired'}).stderr,/live allocation/);
 const client=spawn(process.execPath,[entry,'--attach-allocation'],{env:{...env,SLURM_STEP_ID:'2'},stdio:['pipe','pipe','pipe']});
 const clientClosed=once(client,'close');t.after(async()=>{client.kill();await clientClosed;});
 client.stdin.write('{"protocol":"old"}\n');
 const [answer]=await once(client.stdout,'data');
 const error=JSON.parse(answer.toString());assert.equal(error.kind,'ssh-error');assert.match(error.message,/Incompatible Studio SSH protocol/);
 client.stdin.end();
 owner.kill();await closed;
 assert.deepEqual(await readdir(directory),['policy.json']);
 // A hard kill can leave an orphaned socket. A second start must leave that
 // path alone; the operator can select a new private directory for this grant.
 const crashed=spawn(process.execPath,[entry,'--serve-allocation'],{env,stdio:['ignore','pipe','ignore']});
 const crashExit=once(crashed,'close');
 t.after(async()=>{crashed.kill('SIGKILL');await crashExit;});
 await once(crashed.stdout,'data');
 crashed.kill('SIGKILL');await crashExit;
 assert.match(invoke('--serve-allocation').stderr,/fresh private directory/);
 assert.equal((await readdir(directory)).filter(n=>n.endsWith('.sock')).length,1);
});

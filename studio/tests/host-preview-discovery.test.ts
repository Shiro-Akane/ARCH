import test,{mock} from 'node:test';
import assert from 'node:assert/strict';
import {readFile,writeFile} from 'node:fs/promises';
import {previewFixture} from './preview-fixture.ts';
import {makeManifest,inputs,saveManifest} from '../host/buildManifest.ts';
import {profilesFromModels} from '../host/previewProfile.ts';
import {validateModelCapabilities} from '../src/host/previewValidation.ts';

test('runtime model dimensions create separate bounded Host-owned profiles',()=>{
 const models=validateModelCapabilities([{caseId:'Gaussian',dimensions:[1,2,3],
  geometries:['cartesian','spherical','cylindrical'],previewBackend:'cpu',
  fields:['DENS','PRES','VELZ'],maxFields:8,maxResponseBytes:8388608,
  samplingByDimension:[
   {dimension:1,defaultShape:[512],minPerAxis:2,maxPerAxis:4096,maxTotalSamples:4096},
   {dimension:2,defaultShape:[128,128],minPerAxis:2,maxPerAxis:256,maxTotalSamples:65536},
   {dimension:3,defaultShape:[32,32,32],minPerAxis:2,maxPerAxis:64,maxTotalSamples:32768}]}]);
 const profiles=profilesFromModels(models,'managed-build');
 assert.deepEqual(profiles.map(p=>p.dimension),[1,2,3]);
 assert.equal(new Set(profiles.map(p=>p.id)).size,3);
 assert.ok(profiles.every(p=>p.caseId==='Gaussian'&&p.buildProfileId==='managed-build'));
 assert.deepEqual(profiles[2].defaultShape,[32,32,32]);
 assert.equal(profiles[2].maxSampleCount,32768);
 const invalid=structuredClone(models);
 invalid[0].samplingByDimension![2].defaultShape=[64,64,64];
 assert.throws(()=>validateModelCapabilities(invalid),/model sampling/);
});

test('Host shutdown reaps an outstanding capability query and forbids restart',async()=>{
 const f=await previewFixture();
 try{
  const pidFile=f.root+'/capability.pid';
  const script='#!'+process.execPath+'\n'
   +'require("node:fs").writeFileSync('+JSON.stringify(pidFile)+',String(process.pid));'
   +'process.on("SIGTERM",()=>{});setInterval(()=>{},100);\n';
  await writeFile(f.root+'/build/bin/ARCH',script,{mode:0o755});
  const manifest=await makeManifest(f.p,'p','query-build',new Date().toISOString(),await inputs(f.p),undefined,{});
  await saveManifest(f.p,manifest);await f.build.initialize();
  const readiness=f.preview.readiness();
  let pid=0;const until=Date.now()+2000;
  while(!pid&&Date.now()<until){
   try{pid=Number(await readFile(pidFile,'utf8'));}catch{/* wait for actual child */}
   if(!pid)await new Promise(r=>setTimeout(r,10));
  }
  assert.ok(pid>0,'actual capability child must be running');
  process.kill(pid,0);
  const started=Date.now();await f.preview.shutdown();
  assert.ok(Date.now()-started<1000,'shutdown must promptly reap the query');
  assert.throws(()=>process.kill(pid,0),(e:unknown)=>(e as NodeJS.ErrnoException).code==='ESRCH');
  assert.equal((await readiness).ready,false);
  await assert.rejects(f.preview.start(f.request),/Host is closed/);
 }finally{await f.preview.shutdown();await f.cleanup();}
});


test('known changed compiler/build inputs disable Preview even when fixed inputs and old binary still match',async()=>{
 const f=await previewFixture();
 try{
  const snapshot=f.build.snapshot.bind(f.build);
  const replacement=mock.method(f.build,'snapshot',()=>({...snapshot(),binaryState:'needs-build' as const,changedInputs:['actual/compiler/header.h']}));
  assert.equal((await f.preview.readiness()).ready,false);
  assert.match(f.preview.snapshot().reason!,/compiler inputs changed/);
  await assert.rejects(f.preview.start(f.request),/Build required/);
  assert.equal(f.preview.isActive(),false);
  replacement.mock.restore();
  assert.equal((await f.preview.readiness()).ready,true);
 }finally{await f.preview.shutdown();await f.cleanup();}
});

test('first request validates the existing profile ID against the selected binary budget', async () => {
 const f = await previewFixture('ok', 0, true);
 try {
  const binary = f.root + '/build/bin/ARCH';
  const caps = JSON.parse(await readFile(new URL('../../tests/api/fixtures/grid/capabilities.json', import.meta.url), 'utf8'));
  const cellular = caps.modelCapabilities.find((model: {caseId: string}) => model.caseId === 'CellularDet');
  cellular.sampling.maxPerAxis = 128;
  cellular.sampling.maxTotalSamples = 16384;
  await writeFile(binary, '#!' + process.execPath + '\nconsole.log(' + JSON.stringify(JSON.stringify(caps)) + ');\n');
  const manifest = await makeManifest(f.p, 'p', 'bounded', new Date().toISOString(), await inputs(f.p), undefined, {});
  await saveManifest(f.p, manifest);
  await f.build.initialize();
  await assert.rejects(f.preview.start({...f.request, requestedShape:[129, 2]}), /sampling shape/);
  assert.equal(f.preview.snapshot().profile.id, 'cellular-initial-cpu');
  assert.equal(f.preview.snapshot().profile.maxSampleCount, 16384);
 } finally { await f.preview.shutdown(); await f.cleanup(); }
});

test('late capability responses from a replaced build preserve the current profiles', async (t) => {
 for (const oldFails of [false, true]) {
  await t.test(oldFails ? 'old query fails' : 'old query succeeds', async (t) => {
   const f = await previewFixture();
   try {
    const snapshot = f.build.snapshot.bind(f.build);
    const oldBuild = snapshot().lastSuccessfulBuild!;
    let currentBuild = oldBuild;
    t.mock.method(f.build, 'snapshot', () => ({...snapshot(), lastSuccessfulBuild:currentBuild}));
    t.mock.method(f.build, 'requireBuildEvidence', async () => currentBuild);
    const originalCaps = JSON.parse(await readFile(new URL('../../tests/api/fixtures/grid/capabilities.json', import.meta.url), 'utf8'));
    const oldStarted = Promise.withResolvers<void>();
    const releaseOld = Promise.withResolvers<void>();
    const queries = f.preview as unknown as {capabilities(id:string):Promise<unknown>};
    t.mock.method(queries, 'capabilities', async (id:string) => {
     if (id !== oldBuild.buildId) return {...originalCaps, modelCapabilities:undefined};
     oldStarted.resolve();
     await releaseOld.promise;
     if (oldFails) throw new Error('Old build capability failure');
     return originalCaps;
    });
    const oldQuery = f.preview.readiness();
    await oldStarted.promise;
    currentBuild = {...oldBuild, buildId:'replacement'};
    const latest = await f.preview.readiness();
    assert.equal(latest.ready,true);
    assert.deepEqual(latest.profiles?.map(p=>p.caseId),['Sod']);
    releaseOld.resolve();
    assert.deepEqual(await oldQuery, latest);
    assert.deepEqual(f.preview.snapshot(), latest);
   } finally { await f.preview.shutdown(); await f.cleanup(); }
  });
 }
});

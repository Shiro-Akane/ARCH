/** Linux and Windows end-to-end observer check. Run under a process and memory guard
 * with Node 24+, Studio dependencies and a built ARCH. The output project
 * must be new. No terminal window is needed. The ordinary Run worker owns
 * the real process, private log, output reservations and checkpoints.
 * On Windows use ARCH.exe from a local desktop preset with its trusted
 * windows-tools.json, process supervisor, publisher and adjacent DLLs.
 */
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { copyFile, mkdir, readFile, readdir, realpath, writeFile } from 'node:fs/promises';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { checkScene, sedovScene } from '../io/studio_volume.mjs';
import { windowsRunBootstrap } from '../../studio/host/windowsRun.ts';
import { openProject } from '../../studio/host/project.ts';
import { createHostServer, listenLocal } from '../../studio/host/server.ts';
import { PROTOCOL_VERSION } from '../../studio/src/host/contracts.ts';
import { readPlotHistory, readCandidates, matchPublication, recoverPublication } from '../../studio/src/host/plotHistory.ts';
import { validatePlotfileAudit } from '../../studio/src/host/plotfileAudit.ts';

const [out,exe,caseId,input,backend='cpu',model] = process.argv.slice(2);
const windows=process.platform==='win32';
assert((windows || process.platform==='linux') && out && exe && caseId && input && ['cpu','cuda'].includes(backend),
    'Usage: node studio_run.mjs NEW_PROJECT ARCH CASE FILE [cpu|cuda] [newtonian|srhd]');
assert(model===undefined || model==='newtonian' || model==='srhd');
await mkdir(resolve(out));
const project=await realpath(resolve(out));
const root=fileURLToPath(new URL('../../',import.meta.url));
const worker=fileURLToPath(new URL('../../studio/host/runWorker.ts',import.meta.url));
const config='run.par';
const binary=windows?'ARCH.exe':'ARCH';
const sha=text=>createHash('sha256').update(text).digest('hex');
function parameter(text,key,value) {
    const pattern=new RegExp('^'+key+'[ \\t]*=.*$','m');
    const setting=key+' = '+value;
    return pattern.test(text)?text.replace(pattern,setting):text+'\n'+setting+'\n';
}
const executable=await realpath(resolve(exe));
await copyFile(executable,join(project,binary));
let configureProfile;
if (windows) {
    const bin=dirname(executable);
    const manifest=join(dirname(bin),'studio','windows-tools.json');
    const windowsTools=JSON.parse(await readFile(manifest,'utf8'));
    configureProfile={id:'local-desktop-test',sourceRoot:project,buildDirRelative:'build',
        generator:'Ninja',definitions:[],windowsTools};
    for (const file of await readdir(bin,{withFileTypes:true})) {
        if (file.isFile() && /\.dll$/i.test(file.name))
            await copyFile(join(bin,file.name),join(project,file.name));
    }
}
if (caseId==='BurnGradient') {
    const dir='EOS_toolkit/tables/helmholtz';
    await mkdir(join(project,dir),{recursive:true});
    await copyFile(join(root,dir,'helm_table.dat'),join(project,dir,'helm_table.dat'));
}
const scene=input==='--sedov-volume';
if (scene) assert(caseId==='Sedov' && model==='newtonian');
const source=await readFile(scene?join(root,'simulation/Sedov/Sedov.par'):resolve(input),'utf8');
let original=parameter(scene?sedovScene(source):source,'compute_backend',backend);
original=parameter(original,'out_dir','output');
if (model) original=parameter(original,'hydro_model',model);
const episodes=[];
async function observe(text,mode) {
    await writeFile(join(project,config),text);
    const configRevision=sha(text);
    let done;
    const projectOptions={project,config,binary,configureProfile};
    const reader=await openProject({...projectOptions,runHooks:{
        terminal:async directory=>{
            const args=windows?windowsRunBootstrap(directory,configureProfile.windowsTools):[directory];
            const child=spawn(process.execPath,[worker,...args],{cwd:project,shell:false,windowsHide:true,
                stdio:['ignore','ignore','inherit']});
            done=new Promise((resolve,reject)=>{
                child.once('error',reject);
                child.once('close',(code,signal)=>resolve({code,signal}));
            });
            return {pid:child.pid,exited:()=>child.exitCode!==null||child.signalCode!==null};
        }
    }});
    const projectId=reader.snapshot().session.projectId;
    const plan=await reader.runPreparation.prepare({projectId,caseId,configRevision,mode});
    assert.ok(plan.canConfirm,plan.issues.join('\n'));
    assert.equal(plan.backend.data.resolvedBackend,backend);
    const realized=plan.backend.data.hydroModel;
    if (model) assert.equal(realized,model);
    const accepted=await reader.runs.start({projectId,planId:plan.planId,
        confirmation:'run-saved-input-with-compiled-binary'});
    const runId=accepted.runId;
    const first=await reader.runs.plots(runId);
    assert.equal(first.runId,runId);
    assert.deepEqual(await done,{code:0,signal:null});
    assert.equal((await reader.runs.observe(runId)).state,'succeeded');
    // A second Host replays the private history entirely from disk.
    const monitor=await openProject(projectOptions);
    const id=monitor.snapshot().session.projectId;
    const origin='http://127.0.0.1:5173';
    const server=createHostServer(monitor,origin);
    await listenLocal(server,0);
    const url='http://127.0.0.1:'+server.address().port;
    const headers={Origin:origin,'X-ARCH-Studio':'1','X-ARCH-Protocol':PROTOCOL_VERSION};
    function post(route,body) {
        return fetch(url+route,{headers:{...headers,'Content-Type':'application/json'},
            method:'POST',body:JSON.stringify(body)});
    }
    async function request(route,body) {
        const r=await (body?post(route,body):fetch(url+route,{headers}));
        const data=await r.json();
        assert.equal(r.status,200,JSON.stringify(data.error));
        return data;
    }
    try {
        const endpoint='/api/run/'+runId+'/';
        let h;
        for (let i=0;i<30;++i) {
            h=readPlotHistory(await request(endpoint+'plots'),id,runId);
            if (!h.catchingUp) break;
        }
        assert(!h.catchingUp && !h.rejected && !h.partial && h.frames.length);
        assert.equal(h.config,configRevision);
        assert.equal(h.mode,mode);
        if (scene) assert.deepEqual(h.frames.map(f=>f.index),[0,1,2]);
        const scan=readCandidates(await request(endpoint+'plot-candidates'),id,h);
        for (const frame of h.frames) {
            const relativePath=frame.relativePath;
            assert.ok(scan.candidates.includes(relativePath));
            const body=await request('/api/plotfile/audit-metadata',{projectId:id,relativePath});
            const read=validatePlotfileAudit(body,id,relativePath);
            matchPublication(read,h,frame);
            const recorded=read.audit.candidateSourceIdentity;
            assert.equal(recorded.hydroModel,realized);
            assert.equal(recorded.resolvedBackend,backend);
            if (scene) await checkScene(read,request,post);
            assert.deepEqual(recoverPublication(read,{...h,frames:[]}),frame);
            for (const previous of episodes) {
                assert.notEqual(previous.runId,h.runId);
                assert.throws(()=>recoverPublication(read,{...previous,frames:[]}));
            }
        }
        episodes.push(h);
        console.log(caseId,realized,backend,mode,h.runId,h.frames.map(r=>[r.index,r.time,r.bytes]));
    } finally {
        await new Promise(resolve=>server.close(resolve));
    }
}
await observe(original,'run');
if (caseId==='SrWave') {
    const middle='output/SrWave_chk_0001.h5';
    let restart=parameter(original,'out_dir','resumed');
    restart=parameter(restart,'restart','true');
    restart=parameter(restart,'restart_file',middle);
    await observe(restart,'restart');
}
await writeFile(join(project,'observation.json'),JSON.stringify(episodes,null,2),{flag:'wx'});

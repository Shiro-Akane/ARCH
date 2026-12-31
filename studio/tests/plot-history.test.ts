import { test } from 'node:test';
import assert from 'node:assert/strict';
import { appendFile, mkdir, mkdtemp, rename, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { PlotLog } from '../host/plotLog.ts';
import { holdPlot, plotChoices, matchPublication, readPlotHistory, readCandidates, recoverPublication, skipped } from '../src/host/plotHistory.ts';
import type { AuditResponse } from '../src/host/plotfileAudit.ts';
import { PROTOCOL_VERSION } from '../src/host/contracts.ts';

const runId='36affd87-eef4-423c-9684-2148faf07868';
const plotRun='8d3d3d50-da6c-4494-974d-e829fecdd02a';
const cfg='a'.repeat(64), exe='b'.repeat(64), sha='c'.repeat(64), eff='e'.repeat(64);
const fingerprint=(sha256:string)=>({sha256,size:20,modifiedTime:'2025-01-02T00:00:00.000Z'});
const file=(index:number)=>'output dir/模拟_plt_'+String(index).padStart(4,'0')+'.h5';
const line=(i:number,f=file(i))=>'[ARCH-PLT-1] '+[runId,plotRun,i,i*1e-8,320,sha,cfg,exe,eff,Buffer.from(f).toString('hex')].join(' ')+'\n';

async function fixture() {
    const root=await mkdtemp(path.join(tmpdir(),'arch-plot-history-'));
    const directory=path.join(root,'studio','.local','runs',runId);
    await mkdir(directory,{recursive:true});
    const output=path.join(root,'output dir');
    await mkdir(output);
    const job={projectRoot:root, caseId:'SrWave', mode:'restart' as const, runId,
        configFingerprint:fingerprint(cfg),binaryFingerprint:fingerprint(exe),
        outputDirectories:[{path:output,canonicalPath:output}]};
    return {job,log:new PlotLog(job),file:path.join(directory,'console.log'),
        close:()=>rm(root,{recursive:true,force:true})};
}

test('announcements are scoped, complete, monotone and replayable after Host restart',async()=>{
    const f=await fixture();
    try {
        assert.equal((await f.log.poll()).frames.length,0);
        await writeFile(f.file,'noise\n'+line(15).slice(0,-1));
        assert.equal((await f.log.poll()).partial,true);
        assert.equal((await f.log.poll()).frames.length,0);
        const bad=[line(15),line(14),line(16).replace(runId,plotRun),line(16).replace(plotRun,runId),
            line(16).replace(cfg,exe),line(16).replace(exe,sha),line(16).replace(eff,sha),
            line(16,'elsewhere/a_plt_0016.h5'),line(16,'output dir/../'+file(16)),
            line(16,file(16)+'.partial-ab'),line(16,file(15)),line(16).replace(String(16e-8),'NaN')];
        await appendFile(f.file,'\r\n'+bad.join('')+line(18));
        const [a,b]=await Promise.all([f.log.poll(),f.log.poll()]);
        assert.deepEqual(a,b);
        assert.equal(a.rejected,bad.length);
        assert.deepEqual(a.frames.map(r=>r.index),[15,18]);
        assert.deepEqual(await new PlotLog(f.job).poll(),a);
        const history={...a,protocolVersion:PROTOCOL_VERSION,projectId:'p'};
        assert.equal(readPlotHistory(history,'p',runId).frames[1].relativePath,file(18));
        assert.throws(()=>readPlotHistory(history,'p',plotRun));
        assert.throws(()=>readPlotHistory({...history,frames:[...a.frames].reverse()},'p',runId));
        assert.throws(()=>readPlotHistory({...history,frames:[{...a.frames[0],relativePath:'../'+file(15)}]},'p',runId));
        await rename(f.file,f.file+'.old');
        await writeFile(f.file,line(22));
        await assert.rejects(f.log.poll(),/replaced|truncated/);
    } finally {await f.close();}
});

test('scan budget, long lines, gaps, skipped frames and oversize announcements are explicit',async()=>{
    const f=await fixture();
    try {
        await writeFile(f.file,'[ARCH-PLT-1] '+'x'.repeat(1024*1024+160)+'\n'+
            Array.from({length:65},(_,i)=>line(i)).join('')+line(66).replace('320 '+sha,'67108865 -'));
        const first=await f.log.poll();
        assert.equal(first.catchingUp,true);
        assert.equal(first.frames.length,0);
        const last=await f.log.poll();
        assert.equal(last.catchingUp,false);
        assert.equal(last.frames.length,32);
        // The displayed notice aged out while the next audit was in flight.
        const next=last.frames.at(-1)!;
        const old={...last.frames[0],index:2,relativePath:file(2)};
        const held=holdPlot({receipt:old,recovered:false},next,false);
        assert.equal(held.receipt,old);
        assert.equal(held.recovered,false);
        assert.equal(plotChoices(last.frames,held)[1],old);
        assert.equal(plotChoices(last.frames,null),last.frames);
        assert.equal(plotChoices(last.frames,holdPlot(undefined,next,false)),last.frames);
        assert.equal(holdPlot({receipt:old,recovered:true},next,false).recovered,true);
        assert.equal(last.rejected,1);
        assert.equal(last.omitted,34);
        assert.equal(last.frames[0].index,0);
        assert.equal(last.frames.at(-1)!.index,66);
        assert.equal(last.frames.at(-1)!.sha256,null);
    } finally {await f.close();}
});

test('a valid announcement alone does not authenticate a replaced or unrelated HDF5 file',async()=>{
    const f=await fixture();
    try {
        await writeFile(f.file,line(0));
        const h=await f.log.poll(), r=h.frames[0];
        const source={relativePath:file(0),audit:{file:{sha256:sha,bytes:320},time:0,timeUnit:'s',
            completion:{state:'complete'},candidateSourceIdentity:{version:'arch-plot-identity-1',runId:plotRun,studioPublication:runId+'/0',
                caseId:'SrWave',binarySha256:exe,rawConfigSha256:cfg,effectiveConfigSha256:eff}}} as unknown as AuditResponse;
        matchPublication(source,h,r);
        assert.deepEqual(recoverPublication(source,{...h,frames:[]}),r);
        assert.strictEqual(recoverPublication(source,h),r);
        assert.throws(()=>recoverPublication(source,{...h,config:sha,frames:[]}));
        assert.throws(()=>recoverPublication(source,{...h,frames:[{...r,sha256:cfg}]}));
        for (const owner of [undefined,plotRun+'/0',runId+'/1']) {
            const id={...source.audit.candidateSourceIdentity!,studioPublication:owner};
            const mismatch={...source,audit:{...source.audit,candidateSourceIdentity:id}};
            assert.throws(()=>matchPublication(mismatch,h,r));
            assert.throws(()=>recoverPublication(mismatch,{...h,frames:[]}));
        }
        for (const patch of [{plotRun:runId},{sha256:cfg},{sha256:null},{time:1e-8},{bytes:319},
            {relativePath:file(1)},{effective:cfg}])
            assert.throws(()=>matchPublication(source,h,{...r,...patch}));
        source.audit.completion.state='unknown';
        assert.throws(()=>matchPublication(source,h,r));
    } finally {await f.close();}
});

test('split prefixes and skipped publications distinguish restart numbering from a fresh Run',async()=>{
    const f=await fixture();
    try {
        await writeFile(f.file,line(7).slice(0,4));
        assert.equal((await f.log.poll()).partial,true);
        await appendFile(f.file,line(7).slice(4)+line(10));
        const h=await f.log.poll();
        assert.equal(h.partial,false);
        assert.equal(skipped(h,undefined,7),'');
        assert.match(skipped(h,undefined,10),/#7 through #9/);
        assert.match(skipped({...h,mode:'run'},undefined,7),/#0 through #6/);
        assert.match(skipped(h,7,10),/#8 through #9/);
        assert.equal(skipped(h,10,7),'');
    } finally {await f.close();}
});

test('a bounded rescan lists candidates only under reserved project output folders',async()=>{
    const f=await fixture();
    try {
        const h=await f.log.poll();
        for (const relative of [file(3),file(1)+'.partial','other_plt_0002.h5','output dir/test_chk_0001.h5'])
            await writeFile(path.join(f.job.projectRoot,relative),'untrusted');
        const projectId='p';
        const listed={...await f.log.candidates(),projectId,protocolVersion:PROTOCOL_VERSION};
        assert.deepEqual(readCandidates(listed,projectId,h),{candidates:[file(3)],truncated:false});
        for (const patch of [{runId:plotRun},{binary:sha},{projectId:'other'},{candidates:['../'+file(3)]}])
            assert.throws(()=>readCandidates({...listed,...patch},projectId,h));
        for(const prefix of ['\0','\n','\x1f','\x7f','\u0085','\\','%',':','../','./','/','dir//'])
            assert.throws(()=>readCandidates({...listed,candidates:[prefix+file(3)]},projectId,h));
        for(let i=4;i<133;++i)await writeFile(path.join(f.job.projectRoot,file(i)),'');
        const many=await f.log.candidates();
        assert.equal(many.candidates.length,128);
        assert.equal(many.truncated,true);
    } finally {await f.close();}
});

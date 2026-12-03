import test from 'node:test';
import assert from 'node:assert/strict';
import {randomUUID} from 'node:crypto';
import {mkdtemp,mkdir,writeFile,readFile,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import path from 'node:path';
import {submitSlurm,observeSlurm,cancelSlurm,cachedSlurm} from '../host/slurm.ts';

test('Slurm reconciles a lost submit reply, requires current job ownership to cancel, and retains accounting evidence',
    {skip:process.platform!=='linux'},async t=>{
    const root=await mkdtemp(path.join(tmpdir(),'arch-slurm-')),runId=randomUUID();
    const dir=path.join(root,'studio','.local','runs',runId),bin=path.join(root,'bin');
    const originalPath=process.env.PATH;
    t.after(async()=>{process.env.PATH=originalPath;delete process.env.ARCH_TEST_SLURM;await rm(root,{recursive:true,force:true});});
    await mkdir(dir,{recursive:true});await mkdir(bin);
    const profile={site:'test',cluster:'unit',user:'engineer',account:'science',partition:'cpu',cpus:2,memoryMiB:512,timeMinutes:1};
    await writeFile(path.join(dir,'job.json'),JSON.stringify({runId,projectRoot:root,scheduler:profile,createdAt:new Date().toISOString()}));
    for(const program of ['sbatch','squeue','sacct','scancel']){
        const script='#!/bin/sh\nset -eu\nprintf "%s\\n" "$*" >> "$ARCH_TEST_SLURM/'+program+'.log"\ncat "$ARCH_TEST_SLURM/'+program+'.reply"\n';
        await writeFile(path.join(bin,program),script,{mode:0o700});
        await writeFile(path.join(root,program+'.reply'),'');
    }
    process.env.ARCH_TEST_SLURM=root;process.env.PATH=bin+':'+originalPath;
    const name='arch-'+runId;
    const queue=(user:string,state:string,node:string)=>writeFile(path.join(root,'squeue.reply'),['57',user,'science','cpu',state,node,name].join('|')+'\n');
    await queue('engineer','PENDING','');
    const results=await Promise.all([1,2].map(()=>submitSlurm(root,runId,profile,'/work/run-worker.mjs')));
    assert.ok(results.some(result=>result.jobId==='57'));
    assert.equal((await readFile(path.join(root,'sbatch.log'),'utf8')).trim().split('\n').length,1);
    assert.match(await readFile(path.join(root,'sbatch.log'),'utf8'),/--clusters=unit .*--nodes=1/);
    await queue('another','RUNNING','cn07');
    await assert.rejects(cancelSlurm(root,runId,profile),/Cannot cancel/);
    await assert.rejects(observeSlurm(root,runId,{...profile,account:'other'}),/belong/);
    await queue('engineer','RUNNING','cn07');
    assert.equal((await observeSlurm(root,runId,profile)).phase,'running');
    await queue('engineer','RUNNING','cn08');
    await assert.rejects(cancelSlurm(root,runId,profile),/ownership changed/);
    await queue('engineer','RUNNING','cn07');
    assert.ok((await cancelSlurm(root,runId,profile)).stopRequested);
    assert.match(await readFile(path.join(root,'scancel.log'),'utf8'),/--nodelist=cn07 57/);
    await writeFile(path.join(root,'squeue.reply'),'');
    assert.equal((await observeSlurm(root,runId,profile)).phase,'unknown');
    await writeFile(path.join(root,'sacct.reply'),'57|engineer|science|cpu|COMPLETED|cn07|'+name+'|unit|0:0\n');
    assert.equal((await observeSlurm(root,runId,profile)).phase,'succeeded');
    assert.match(await readFile(path.join(root,'sacct.log'),'utf8'),/--parsable2 .*--format=JobIDRaw,User,Account/);
    await writeFile(path.join(root,'sacct.reply'),'');
    assert.equal((await cachedSlurm(root,runId,profile)).phase,'succeeded');
});

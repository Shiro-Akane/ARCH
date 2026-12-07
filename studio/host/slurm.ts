/** Submit one frozen Studio run to Slurm. Only the site policy selects resources.
 * A missing sbatch reply is reconciled by the unique run name; only the original
 * confirmation may submit. History reads the receipt without polling the site.
 */
import {execFile} from 'node:child_process';
import {promisify} from 'node:util';
import {open,link,unlink} from 'node:fs/promises';
import {constants} from 'node:fs';
import {randomUUID} from 'node:crypto';
import path from 'node:path';
import {checkedPath} from './files.ts';
import type {SchedulerObservation} from '../src/host/runContracts.ts';

const execute = promisify(execFile);
const token = /^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,127}$/;
const runPattern = /^[a-f0-9]{8}-(?:[a-f0-9]{4}-){3}[a-f0-9]{12}$/;
export interface SlurmProfile {
    site:string; user:string; account:string; cluster:string; partition:string;
    cpus:number; memoryMiB:number; timeMinutes:number;
}
export function validateSlurmProfile(profile:SlurmProfile) {
    for (const field of ['site','user','account','cluster','partition'] as const) {
        if (typeof profile[field] !== 'string' || !token.test(profile[field])) throw new Error('Invalid Slurm site '+field+'.');
    }
    for (const field of ['cpus','memoryMiB','timeMinutes'] as const) {
        if (!Number.isSafeInteger(profile[field]) || profile[field] < 1) throw new Error('Invalid Slurm site '+field+'.');
    }
    return profile;
}
const quote = (value:string) => "'"+value.replaceAll("'","'\\''")+"'";
const namespace = (id:string) => 'arch-'+id;
async function command(program:string,args:string[]) {
    return (await execute(program,args,{encoding:'utf8',timeout:12000,maxBuffer:256*1024,windowsHide:true})).stdout;
}
async function directory(root:string,id:string) {
    if (!runPattern.test(id)) throw new Error('Invalid scheduled run ID.');
    return checkedPath(root,'studio/.local/runs/'+id);
}
// Publish immutable scheduler facts atomically; another Host may be recovering
// the same acknowledgement at the same time. A conflicting observation is fatal.
async function syncDirectory(dir:string) {
    const handle=await open(dir,constants.O_RDONLY|constants.O_DIRECTORY);
    try {await handle.sync();} finally {await handle.close();}
}
async function fact(dir:string,name:string,value?:string):Promise<string|undefined> {
    const target=path.join(dir,'slurm-'+name);
    if (value!==undefined) {
        const temporary=target+'.'+randomUUID();
        const handle=await open(temporary,'wx',0o600);
        try {
            await handle.writeFile(value);await handle.sync();await handle.close();
            try {await link(temporary,target);await syncDirectory(dir);} catch(error) {
                if ((error as NodeJS.ErrnoException).code!=='EEXIST') throw error;
            }
        } finally {await handle.close();await unlink(temporary);}
    }
    let file;
    try {file=await open(target,constants.O_RDONLY|constants.O_NOFOLLOW);}
    catch(error){if ((error as NodeJS.ErrnoException).code==='ENOENT') return;throw error;}
    try {
        const stat=await file.stat();
        if (!stat.isFile()||stat.size>2048) throw new Error('Invalid scheduler receipt.');
        const result=await file.readFile('utf8');
        if(value!==undefined && result!==value) throw new Error('Scheduler ownership changed.');
        return result;
    } finally {await file.close();}
}
export function sameSlurmSite(left:SlurmProfile,right:SlurmProfile) {
    return (['user','site','cluster','account','partition'] as const).every(key=>left[key]===right[key]);
}
const unknown=(detail:string,jobId?:string):SchedulerObservation=>({phase:'unknown',jobId:jobId??null,detail});
function phase(state:string,exitCode?:string):SchedulerObservation['phase'] {
    const base=state.trim().split(/[ +]/,1)[0];
    if (['PENDING','CONFIGURING','REQUEUED','RESIZING'].includes(base)) return 'pending';
    if (['RUNNING','COMPLETING','SUSPENDED','STOPPED','SIGNALING','STAGE_OUT'].includes(base)) return 'running';
    if (base==='COMPLETED') return exitCode==='0:0'?'succeeded':exitCode?'failed':'unknown';
    if (base==='CANCELLED') return 'cancelled';
    if (['FAILED','TIMEOUT','NODE_FAIL','OUT_OF_MEMORY','PREEMPTED','BOOT_FAIL','DEADLINE','REVOKED'].includes(base)) return 'failed';
    return 'unknown';
}
async function frozenOwner(dir:string,id:string,profile:SlurmProfile) {
    validateSlurmProfile(profile);
    const file=await open(path.join(dir,'job.json'),constants.O_RDONLY|constants.O_NOFOLLOW);
    try {
        if ((await file.stat()).size>16384) throw new Error('Invalid scheduler job.');
        const job=JSON.parse(await file.readFile('utf8'));
        if(job.runId!==id || !job.scheduler || !sameSlurmSite(job.scheduler,profile) ||
           path.join(job.projectRoot,'studio','.local','runs',id)!==dir) throw new Error('Scheduled run does not belong to this site and project.');
        return job.createdAt as string;
    } finally {await file.close();}
}
export async function cachedSlurm(root:string,id:string,profile:SlurmProfile):Promise<SchedulerObservation> {
    const dir=await directory(root,id);
    await frozenOwner(dir,id,profile);
    const terminal=await fact(dir,'terminal');
    if (terminal) return JSON.parse(terminal);
    const jobId=await fact(dir,'id');
    return jobId ? {phase:'submitted',jobId,detail:'Submitted to '+profile.partition+'. Refresh for current state.'}
        : unknown('Submission outcome unknown. Refresh the scheduler record before retrying.');
}
export async function observeSlurm(root:string,id:string,profile:SlurmProfile):Promise<SchedulerObservation> {
    const dir=await directory(root,id);
    const created=await frozenOwner(dir,id,profile);
    const receipt=await cachedSlurm(root,id,profile);
    if (['succeeded','failed','cancelled'].includes(receipt.phase)) return receipt;
    const jobId=receipt.jobId;
    const name=namespace(id);
    const selector=jobId?['--jobs='+jobId]:['--name='+name,'--user='+profile.user];
    const flags=['--clusters='+profile.cluster,'--noheader',...selector];
    try {
        // -M restricts squeue to this cluster; %c is a CPU count, not a cluster.
        const queue=await command('squeue',[...flags,'--format=%i|%u|%a|%P|%T|%N|%j']).catch(error=>{
            if(jobId && /Invalid job id/i.test(error.stderr??''))return '';throw error;
        });
        let rows=queue.trim().split(/\r?\n/).filter(Boolean).map(line=>[...line.trim().split('|').map(field=>field.trim()),profile.cluster,'']);
        const fromAccounting = rows.length===0;
        if (fromAccounting) {
            const since = new Date(Date.parse(created)-86400000).toISOString().slice(0,10);
            const accounting=await command('sacct',[...flags,'--allocations','--parsable2','--starttime='+since,
                '--format=JobIDRaw,User,Account,Partition,State,NodeList,JobName,Cluster,ExitCode']);
            rows=accounting.trim().split(/\r?\n/).filter(Boolean).map(line=>line.trim().split('|').map(field=>field.trim()));
        }
        if (rows.length!==1) return unknown(rows.length?'Ambiguous scheduler identity.':'Scheduler has no matching record.',jobId??undefined);
        const [found,user,account,partition,state,node,jobName,cluster,exitCode]=rows[0];
        if (!/^\d+$/.test(found) || (jobId && found!==jobId) || jobName!==name || user!==profile.user ||
            account!==profile.account || partition!==profile.partition || cluster!==profile.cluster) {
            return unknown('Scheduler job, owner, cluster or partition differs from the frozen run.',jobId??undefined);
        }
        await fact(dir,'id',found);
        const observed=phase(state,exitCode);
        if (observed==='running') {
            if (!token.test(node)) return unknown('Single-node allocation identity unavailable.',found);
            await fact(dir,'node',node);
        }
        const result:SchedulerObservation={jobId:found,phase:observed,detail:[state,exitCode&&'exit '+exitCode,node&&'on '+node].filter(Boolean).join(' · ')};
        if (fromAccounting && ['succeeded','failed','cancelled'].includes(observed)) {
            await fact(dir,'terminal',JSON.stringify(result));
        }
        return result;
    } catch(error) {
        return unknown(error instanceof Error?error.message.slice(0,512):'Scheduler unavailable.',jobId??undefined);
    }
}
export async function submitSlurm(root:string,id:string,profile:SlurmProfile,worker:string):Promise<SchedulerObservation> {
    const dir=await directory(root,id);
    await frozenOwner(dir,id,profile);
    if (!path.isAbsolute(worker)) throw new Error('A fixed site worker path is required.');
    // Reserve the attempt before contacting Slurm. A crash before its reply
    // cannot create a second allocation when the same confirmation is replayed.
    const intent=path.join(dir,'slurm-submit');
    try {await (await open(intent,'wx',0o600)).close();await syncDirectory(dir);}
    catch(error){if ((error as NodeJS.ErrnoException).code==='EEXIST') return observeSlurm(root,id,profile);throw error;}
    const name=namespace(id);
    let reply:string;
    try {
        reply=await command('sbatch',['--parsable','--clusters='+profile.cluster,'--account='+profile.account,
            '--partition='+profile.partition,'--job-name='+name,'--nodes=1','--ntasks=1','--no-requeue',
            '--cpus-per-task='+profile.cpus,'--mem='+profile.memoryMiB+'M','--time='+profile.timeMinutes,
            '--chdir='+root,'--output='+dir+'/slurm-%j.log',
            '--wrap=exec '+[process.execPath,worker,dir].map(quote).join(' ')]);
    } catch(error) {
        const code=(error as NodeJS.ErrnoException).code;
        if (code==='ENOENT'||code==='EACCES'||code==='ENOEXEC') {
            throw new Error('Slurm submission could not start ('+code+'). Check the site entry before preparing another run.',{cause:error});
        }
        // A failed CLI can still have submitted. Reconcile the original run first.
        const observed=await observeSlurm(root,id,profile);
        const diagnostic=String((error as {stderr?:string}).stderr??'').trim().slice(0,256);
        if (observed.phase==='unknown' && diagnostic) return {...observed,detail:observed.detail+' sbatch: '+diagnostic};
        return observed;
    }
    const ids=reply.trim().split(/\r?\n/).map(line=>/^(\d+)(?:;([\w.-]+))?$/.exec(line.trim())).filter(x=>x!==null);
    if(ids.length===1 && (!ids[0][2]||ids[0][2]===profile.cluster)) {
        await fact(dir,'id',ids[0][1]);return cachedSlurm(root,id,profile);
    }
    return observeSlurm(root,id,profile);
}
export async function cancelSlurm(root:string,id:string,profile:SlurmProfile) {
    const observed=await observeSlurm(root,id,profile);
    if (!observed.jobId || !['pending','running'].includes(observed.phase))
        throw new Error('Cannot cancel without an active, matching scheduler record: '+observed.detail);
    // Submit ownership filters in the same scancel call, including the observed
    // node for an active allocation. Slurm performs the final ownership check.
    const node=observed.phase==='running'?await fact(await directory(root,id),'node'):undefined;
    await command('scancel',['--clusters='+profile.cluster,'--user='+profile.user,'--account='+profile.account,
        '--partition='+profile.partition,'--name='+namespace(id),...(node?['--nodelist='+node]:[]),observed.jobId]);
    return {runId:id,stopRequested:true};
}

/** Index the job's own console rather than claiming files by directory order.
 * One bounded read per poll, complete lines only. A fresh Host can replay
 * from byte zero. The HDF reader must still verify every displayed receipt.
 */
import { lstat, open, opendir } from 'node:fs/promises';
import { constants } from 'node:fs';
import path from 'node:path';
import { checkedPath, projectRoot, selectedPath } from './files.ts';
import { historySize, isPublicationPath, nextReceipt, plotId, validReceipt } from '../src/host/plotHistory.ts';
import type { PlotHistory, Receipt } from '../src/host/plotHistory.ts';
import type { RunJob } from './runWorker.ts';

const prefix = '[ARCH-PLT-1] ';
const readBudget = 1024*1024;
const lineBudget = 4608;
type Owner = Pick<RunJob,'projectRoot'|'caseId'|'mode'|'runId'|'configFingerprint'|'binaryFingerprint'|'outputDirectories'>;

function decode(job:Owner,line:string) {
    const items = line.trimEnd().split(' ');
    const [,owner,plotRun,index,stamp,size,sha,raw,exe,effective,name] = items;
    if (items.length !== 11 || owner !== job.runId || raw !== job.configFingerprint.sha256
        || exe !== job.binaryFingerprint.sha256 || !/^(0|[1-9]\d{0,9})$/.test(index)
        || !/^[1-9]\d{0,15}$/.test(size) || !/^\d+(\.\d+)?(e[-+]?\d+)?$/.test(stamp)
        || !/^(?:[0-9a-f]{2}){1,2048}$/.test(name))
        throw Error('Malformed publication receipt.');
    const file = new TextDecoder('utf-8',{fatal:true}).decode(Buffer.from(name,'hex'));
    if (file.split('/').includes('..') || file.includes('\\')) throw Error('Unexpected Plotfile location.');
    const absolute=path.resolve(job.projectRoot,file);
    const relativePath=selectedPath(path.relative(job.projectRoot,absolute).split(path.sep).join('/'));
    if (!job.outputDirectories.some(dir => path.relative(dir.path,path.dirname(absolute))===''))
        throw Error('File is outside the reserved output directories.');
    const result={plotRun,index:Number(index),time:Number(stamp),bytes:Number(size),
        sha256:sha==='-'?null:sha,effective,relativePath};
    if (!validReceipt(result)) throw Error('Invalid formal Plotfile receipt.');
    return result;
}

export class PlotLog {
    private readonly frames:Receipt[]=[];
    private readonly job:Owner;
    private rejected=0;
    private omitted=0;
    private cursor=0;
    private fragment='';
    private skip=false;
    private fileId?:string;
    private pending?:Promise<PlotHistory>;

    constructor(job:Owner) {
        if (!plotId.test(job.runId) || !path.isAbsolute(job.projectRoot) || !Array.isArray(job.outputDirectories)
            || job.outputDirectories.length>16 || job.outputDirectories.some(dir=>!path.isAbsolute(dir.path)))
            throw Error('Invalid Run owner or output roots.');
        this.job=job;
    }

    private ingest(chunk:string) {
        const lines=(this.fragment+chunk).split('\n');
        this.fragment=lines.pop()!;
        for (const line of lines) {
            if (this.skip) { this.skip=false; continue; }
            if (!line.startsWith(prefix)) continue;
            if (line.length>lineBudget) { this.rejected++; continue; }
            try {
                const frame=decode(this.job,line);
                if (!nextReceipt(this.frames.at(-1),frame)) { this.rejected++; continue; }
                this.frames.push(frame);
                if (this.frames.length>historySize) {
                    this.frames.splice(1,1); // keep the first announcement for Init comparison
                    this.omitted++;
                }
            } catch { this.rejected++; }
        }
        if (this.fragment.length>lineBudget) {
            if (!this.skip && this.fragment.startsWith(prefix)) this.rejected++;
            this.skip=true;
            this.fragment='';
        }
    }

    /** Explicit recovery only. Enumerate names without claiming ownership
     * or opening HDF5. A later isolated read must prove the Run binding. */
    async candidates() {
        const {projectRoot:root,caseId,runId,configFingerprint,binaryFingerprint} = this.job;
        const entries = new Set<string>();
        let visited = 0, truncated = false;
        for (const {path:directory,canonicalPath} of this.job.outputDirectories) {
            const parent = path.relative(root,directory).split(path.sep).join('/');
            if (parent==='..' || parent.startsWith('../') || path.isAbsolute(parent)) continue;
            try {
                const folder = parent ? await checkedPath(root,parent) : await projectRoot(root);
                if (path.relative(folder,canonicalPath)!=='' || path.relative(folder,directory)!=='') continue;
                const before = await lstat(folder,{bigint:true});
                if (!before.isDirectory()) continue;
                const found: string[] = [];
                const dir = await opendir(folder);
                for await (const file of dir) {
                    if (++visited>2048 || entries.size+found.length>=128) { truncated=true; break; }
                    if (!file.isFile()) continue;
                    const candidate = parent ? parent+'/'+file.name : file.name;
                    if (!isPublicationPath(candidate)) continue;
                    found.push(selectedPath(candidate));
                }
                const after = await lstat(parent ? await checkedPath(root,parent) : await projectRoot(root),{bigint:true});
                if (!after.isDirectory() || after.dev!==before.dev || after.ino!==before.ino)
                    throw Error('Output directory changed during the scan.');
                for (const name of found) entries.add(name);
                if (truncated) break;
            } catch (error) {
                if ((error as NodeJS.ErrnoException).code!=='ENOENT') throw error;
            }
        }
        return {caseId,runId,config:configFingerprint.sha256,binary:binaryFingerprint.sha256,
            candidates:Array.from(entries).sort(),truncated};
    }

    poll() {
        if (!this.pending) this.pending=this.read().finally(()=>{this.pending=undefined;});
        return this.pending;
    }

    private async read(): Promise<PlotHistory> {
        const job=this.job;
        const relative='studio/.local/runs/'+job.runId+'/console.log';
        let catchingUp=false;
        try {
            const file=await checkedPath(job.projectRoot,relative);
            const before=await lstat(file,{bigint:true});
            if (!before.isFile() || before.nlink!==1n) throw Error('Expected a private Run console.');
            const handle=await open(file,constants.O_RDONLY|constants.O_NOFOLLOW|constants.O_NONBLOCK);
            try {
                const stat=await handle.stat({bigint:true});
                const id=stat.dev+'/'+stat.ino;
                if (!stat.isFile() || before.ino!==stat.ino || before.dev!==stat.dev
                    || (this.fileId!==undefined && id!==this.fileId) || stat.size<BigInt(this.cursor))
                    throw Error('The Run console was replaced or truncated. Check its integrity before restarting the Studio Host.');
                const available=stat.size-BigInt(this.cursor);
                const buffer=Buffer.alloc(Number(available>BigInt(readBudget)?BigInt(readBudget):available));
                const n=buffer.length ? (await handle.read(buffer,0,buffer.length,this.cursor)).bytesRead : 0;
                const after=await lstat(await checkedPath(job.projectRoot,relative),{bigint:true});
                if (after.dev!==stat.dev || after.ino!==stat.ino || after.size<stat.size || after.nlink!==1n)
                    throw Error('Run output changed during observation.');
                this.fileId=id;
                if (n) this.ingest(buffer.toString('latin1',0,n));
                this.cursor+=n;
                catchingUp=after.size>BigInt(this.cursor);
            } finally { await handle.close(); }
        } catch (error) {
            if (this.fileId || (error as NodeJS.ErrnoException).code!=='ENOENT') throw error;
        }
        return {runId:job.runId,caseId:job.caseId,mode:job.mode,binary:job.binaryFingerprint.sha256,
            config:job.configFingerprint.sha256,frames:[...this.frames],catchingUp,
            partial:!this.skip && !!this.fragment && (prefix.startsWith(this.fragment) || this.fragment.startsWith(prefix)),rejected:this.rejected,omitted:this.omitted};
    }
}

/**
 * Prepare and hand off confirmed production runs to their independent terminal.
 * Validate request identity and owned records before launch or Stop. The worker
 * retains process supervision after Host/window exit; historical records alone
 * are not evidence that a process is still alive or a computation passed.
 */
import { cachedSlurm, cancelSlurm, observeSlurm, submitSlurm, sameSlurmSite } from './slurm.ts';
import type { SlurmProfile } from './slurm.ts';
import { PlotLog } from './plotLog.ts';
import { verifyRunSupervisor } from './runSupervisor.ts';
import { spawn } from 'node:child_process';
import { access, mkdir, open, opendir, readFile, writeFile } from 'node:fs/promises';
import { constants } from 'node:fs';
import { randomUUID } from 'node:crypto';
import { hostname, userInfo } from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { checkedPath } from './files.ts';
import { BuildError } from './buildRunner.ts';
import { validateRunConfirmation,type RunPreparationRunner,type ConfirmRunRequest } from './runPreparation.ts';
import type { RunJob, RunState } from './runWorker.ts';
import { createPrivateRunDirectory, windowsRunBootstrap, spawnWindowsConsoleRun } from './windowsRun.ts';
import type { WindowsRunTools } from './windowsRun.ts';
import type { NativeLinuxTools } from './linux-tools.mjs';
interface TerminalHandle {
    pid: number;
    exited: () => boolean;
}
export interface RunAllocationHooks {
    site: string;
    user: string;
    node: string;
    allocation: string | null;
    allocationVariable?: string;
    /** Absolute standalone runWorker .mjs or native TypeScript module. */
    workerEntry: string;
}
export interface RunControllerHooks {
    /** Module-only test seam; never accepted by HTTP or a browser request. */
    terminal?: (directory: string, runId: string) => Promise<TerminalHandle>;
    /** Host composition only; never populated from HTTP or job.json. */
    windowsTools?: WindowsRunTools;
    linuxTools?: NativeLinuxTools;
    /** Trusted headless site allocation; never accepted from HTTP or job.json. */
    allocation?: RunAllocationHooks;
    slurm?: SlurmProfile;
}
export class RunController {
    private preparing: RunPreparationRunner;
    private readonly observed = new Map<string,{ owner:string; log:PlotLog }>();
    private hooks: RunControllerHooks;
    private launching?: {planId:string;done:ReturnType<RunController['handoff']>};
    constructor(preparing: RunPreparationRunner, hooks: RunControllerHooks = {}) { this.preparing = preparing; this.hooks = hooks; }
    isLaunching() { return !!this.launching; }
    private currentAllocation(): RunAllocationHooks | undefined {
        const allocation = this.hooks.allocation;
        if (!allocation)
            return undefined;
        for (const key of ['site', 'user', 'node'] as const)
            if (typeof allocation[key] !== 'string' || !allocation[key] || allocation[key].length > 256)
                throw new BuildError('Site allocation handoff is misconfigured.', 409);
        if (!(allocation.allocation === null || (typeof allocation.allocation === 'string' && allocation.allocation.length > 0 && allocation.allocation.length <= 256)))
            throw new BuildError('Site allocation handoff is misconfigured.', 409);
        if (typeof allocation.workerEntry !== 'string' || !path.isAbsolute(allocation.workerEntry))
            throw new BuildError('Site Run worker entry must be an absolute path.', 409);
        if (allocation.allocationVariable && process.env[allocation.allocationVariable] !== allocation.allocation)
            throw new BuildError('The configured site allocation has expired or changed.', 409);
        if (allocation.user !== userInfo().username || allocation.node !== hostname())
            throw new BuildError('Site account or node no longer matches the trusted allocation.', 409);
        return allocation;
    }
    private verifyAllocation(job: RunJob,active=true) {
        if (job.scheduler) {
            if (!this.hooks.slurm || !sameSlurmSite(job.scheduler,this.hooks.slurm))
                throw new BuildError('Scheduled run belongs to a different execution site.',409);
            return;
        }
        if (!job.allocation) {
            if (active && this.hooks.allocation) throw new BuildError('This run belongs to a different execution site.',409);
            return;
        }
        const allocation = this.currentAllocation();
        if (!allocation)
            throw new BuildError('Run belongs to a site allocation that is not configured on this Host.', 409);
        if (allocation.site !== job.allocation.site || allocation.user !== job.allocation.user ||
            active && (allocation.node !== job.allocation.node || allocation.allocation !== job.allocation.allocation))
            throw new BuildError('Run allocation subject no longer matches the confirmed job.', 409);
    }
    private async readJob(directory: string, runId: string): Promise<RunJob> {
        const file = await open(path.join(directory,'job.json'), constants.O_RDONLY | constants.O_NOFOLLOW);
        try {
            if ((await file.stat()).size > 16384)
                throw new BuildError('Invalid run job.', 502);
            const job = JSON.parse(await file.readFile('utf8')) as RunJob;
            if (!job || job.runId !== runId || job.projectRoot !== this.preparing.root)
                throw new BuildError('Run owner mismatch.', 409);
            return job;
        }
        finally {
            await file.close();
        }
    }
    private async stateIfPresent(runId: string): Promise<RunState | undefined> {
        try {
            await access(await checkedPath(this.preparing.root, 'studio/.local/runs/' + runId + '/state.json'));
        }
        catch (e) {
            if ((e as NodeJS.ErrnoException).code === 'ENOENT')
                return undefined;
            throw e;
        }
        return this.status(runId);
    }
    private async resumeRemote(request:ConfirmRunRequest,directory:string) {
        const runId=request.planId;
        let job:RunJob;
        try {job=await this.readJob(directory,runId);}
        catch(error) {
            if ((error as NodeJS.ErrnoException).code==='ENOENT' || error instanceof SyntaxError)
                throw new BuildError('Remote confirmation is recorded but its handoff is incomplete; outcome is unknown. Run '+runId,502);
            throw error;
        }
        if (job.confirmedProjectId!==request.projectId)
            throw new BuildError('Run belongs to a different project session; recover it from Run history.',409);
        this.verifyAllocation(job);
        const projectId=this.preparing.projectId;
        if (job.scheduler) return {projectId,runId,scheduled:await observeSlurm(this.preparing.root,runId,this.hooks.slurm!)};
        const state=await this.stateIfPresent(runId);
        if (!state) throw new BuildError('Worker acknowledgement is missing; outcome is unknown. Run '+runId,502);
        return {projectId,runId,headless:true as const,workerPid:state.workerPid,state};
    }
    private async directory(runId: string) {
        if (!/^[a-f0-9]{8}-[a-f0-9-]{27}$/.test(runId))
            throw new BuildError('Invalid run ID.');
        try {
            return await checkedPath(this.preparing.root, 'studio/.local/runs/' + runId);
        }
        catch (e) {
            if ((e as NodeJS.ErrnoException).code === 'ENOENT')
                throw new BuildError('Run not found.', 404);
            throw e;
        }
    }
    private headlessEnvironment(): Record<string, string> {
        const environment: Record<string, string> = {};
        for (const [key, value] of Object.entries(process.env))
            if (value !== undefined && !['DISPLAY', 'XAUTHORITY', 'WAYLAND_DISPLAY'].includes(key))
                environment[key] = value;
        environment.PATH ??= '/usr/bin:/bin';
        environment.LANG ??= 'C.UTF-8';
        return environment;
    }
    private async headless(directory: string): Promise<TerminalHandle> {
        const allocation = this.hooks.allocation!;
        const log = await open(directory + '/worker.log', 'wx', 0o600);
        try {
            const child = spawn(process.execPath, [allocation.workerEntry, directory], {
                cwd: this.preparing.root, shell: false, detached: true, stdio: ['ignore', log.fd, log.fd], env: this.headlessEnvironment()
            });
            await new Promise<void>((resolve, reject) => { child.once('spawn', resolve); child.once('error', reject); });
            child.unref();
            return { pid: child.pid!, exited: () => child.exitCode !== null || child.signalCode !== null };
        }
        finally {
            await log.close();
        }
    }
    private async terminal(directory: string, runId: string): Promise<TerminalHandle> {
        if (process.platform === 'win32')
            return this.windowsTerminal(directory);
        const xterm = this.hooks.linuxTools?.xterm ?? '/usr/bin/xterm';
        const xtermDir = path.posix.dirname(xterm);
        const terminalPath = xtermDir === '/usr/bin' || xtermDir === '/bin' ? '/usr/bin:/bin' : xtermDir + ':/usr/bin:/bin';
        const stderr = await open(directory + '/terminal.log', 'wx', 0o600);
        try {
            const environment: Record<string, string> = { PATH: terminalPath, HOME: process.env.HOME ?? '', LANG: 'C.UTF-8' };
            for (const key of ['DISPLAY', 'XAUTHORITY', 'XDG_RUNTIME_DIR', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'])
                if (process.env[key])
                    environment[key] = process.env[key]!;
            const child = spawn(xterm, ['-hold', '-fa', 'Monospace', '-fs', '11', '-T', 'ARCH ' + runId, '-e',
                process.execPath, fileURLToPath(new URL('./runWorker.ts', import.meta.url)), directory], {
                cwd: this.preparing.root, shell: false, detached: true, stdio: ['ignore', stderr.fd, stderr.fd], env: environment
            });
            await new Promise<void>((resolve, reject) => { child.once('spawn', resolve); child.once('error', reject); });
            child.unref();
            return { pid: child.pid!, exited: () => child.exitCode !== null || child.signalCode !== null };
        }
        finally {
            await stderr.close();
        }
    }
    private async windowsTerminal(directory: string): Promise<TerminalHandle> {
        const tools = this.hooks.windowsTools;
        if (!tools)
            throw new BuildError('Native Windows Run supervisor is not configured.', 409);
        const stderr = await open(directory + '/terminal.log', 'wx', 0o600);
        try {
            const child = spawnWindowsConsoleRun(process.execPath, [fileURLToPath(new URL('./runWorker.ts', import.meta.url)),
                ...windowsRunBootstrap(directory,tools)], tools, {
                cwd: this.preparing.root, stdio: ['ignore', stderr.fd, stderr.fd]
            });
            await new Promise<void>((resolve, reject) => { child.once('spawn', resolve); child.once('error', reject); });
            child.unref();
            return { pid: child.pid!, exited: () => tools.terminal ? child.exitCode !== null && child.exitCode !== 0 : child.exitCode !== null || child.signalCode !== null };
        }
        finally {
            await stderr.close();
        }
    }
    async start(request: ConfirmRunRequest) {
        validateRunConfirmation(request,this.preparing.projectId);
        if (this.launching) {
            if (this.hooks.allocation && this.launching.planId===request.planId) return this.launching.done;
            throw new BuildError('Run handoff already active.',409);
        }
        const done=this.handoff(request);
        this.launching={planId:request.planId,done};
        try {return await done;} finally {this.launching=undefined;}
    }
    private async handoff(request:ConfirmRunRequest) {
        const allocation = this.currentAllocation();
        if (allocation) {
            // A remote plan already has a random UUID. Reserving its run directory
            // also claims the confirmation, before any worker or scheduler starts.
            let existing:string|undefined;
            try {existing=await this.directory(request.planId);} catch(error) {
                if (!(error instanceof BuildError && error.status===404)) throw error;
            }
            if(existing) return this.resumeRemote(request,existing);
            try {
                await access(allocation.workerEntry, constants.R_OK);
            }
            catch {
                throw new BuildError('Site Run worker entry is unavailable.', 409);
            }
        }
        else if (!this.hooks.terminal) {
            if (process.platform === 'win32' && !this.hooks.windowsTools)
                throw new BuildError('Native Windows Run supervisor is not configured.', 409);
            if (process.platform === 'linux' && !process.env.DISPLAY)
                throw new BuildError('Linux display unavailable; independent Run terminal required.', 409);
            if (process.platform !== 'linux' && process.platform !== 'win32')
                throw new BuildError('Independent Run terminal is unavailable on this platform.', 409);
            try {
                if (process.platform === 'linux')
                    await access(this.hooks.linuxTools?.xterm ?? '/usr/bin/xterm', constants.X_OK);
            }
            catch {
                throw new BuildError('Install xterm in the Linux project environment before Run/Restart.', 409);
            }
        }
        const confirmed = await this.preparing.consume(request), runId = allocation ? request.planId : randomUUID(), root = this.preparing.root;
        for (const relative of ['studio','studio/.local','studio/.local/runs']) {
            await mkdir(root + '/' + relative, { mode: 0o700 }).catch((e: NodeJS.ErrnoException) => { if (e.code !== 'EEXIST')
                throw e; });
            await checkedPath(root, relative);
        }
        if(process.platform==='win32') await createPrivateRunDirectory(root,runId,this.hooks.windowsTools!);
        else {
            try {await mkdir(root+'/studio/.local/runs/'+runId,{mode:0o700});}
            catch(error) {
                if (allocation && (error as NodeJS.ErrnoException).code==='EEXIST')
                    return this.resumeRemote(request,await this.directory(runId));
                throw error;
            }
        }
        const directory = await this.directory(runId), plan = confirmed.plan;
        const job: RunJob = { version: '1', runId, projectRoot: root, caseId: plan.caseId, mode: plan.mode,
            binaryRelativePath: plan.binary.relativePath, binaryFingerprint: plan.binary.fingerprint,
            configRelativePath: plan.config.relativePath, configFingerprint: plan.config.fingerprint,
            inputRelativePath: 'studio/.local/runs/' + runId + '/input.par', confirmedBinary: 'compiled-version', createdAt: new Date().toISOString(), checkpoint: confirmed.checkpoint, outputDirectories: confirmed.outputDirectories };
        if (allocation) job.confirmedProjectId=request.projectId;
        if (this.hooks.slurm) job.scheduler = this.hooks.slurm;
        else if (allocation)
            job.allocation = { site: allocation.site, user: allocation.user, node: allocation.node, allocation: allocation.allocation, allocationVariable: allocation.allocationVariable };
        await writeFile(directory + '/input.par', confirmed.configText, { flag: 'wx', mode: 0o400 });
        await writeFile(directory + '/job.json', JSON.stringify(job, null, 2), { flag: 'wx', mode: 0o600 });
        await writeFile(directory + '/confirmation.json', JSON.stringify({ request, confirmedAt: job.createdAt, plan }, null, 2), { flag: 'wx', mode: 0o600 });
        if(job.scheduler) {
            const scheduled = await submitSlurm(root,runId,job.scheduler,allocation!.workerEntry);
            return {projectId:this.preparing.projectId,runId,scheduled};
        }
        let terminal: TerminalHandle;
        try {
            terminal = allocation ? await this.headless(directory) : await (this.hooks.terminal ?? ((d, id) => this.terminal(d, id)))(directory, runId);
        }
        catch (e) {
            await writeFile(directory + '/stop-request', runId, { flag: 'wx', mode: 0o600 });
            throw e;
        }
        if (!allocation)
            await writeFile(directory + '/terminal.json', JSON.stringify({ pid: terminal.pid, runId }), { flag: 'wx', mode: 0o600 });
        const deadline = Date.now() + 10000;
        while (Date.now() < deadline) {
            const state = await this.stateIfPresent(runId);
            if (state)
                return {projectId:this.preparing.projectId,runId,state,...(allocation
                    ? {headless:true as const,workerPid:state.workerPid} : {terminalPid:terminal.pid})};
            if (terminal.exited())
                break;
            await new Promise(resolve => setTimeout(resolve, 50));
        }
        if (allocation)
            throw new BuildError('Worker acknowledgement is missing; outcome is unknown. Inspect Run history for '+runId+'.', 502);
        // A late local terminal may still pick up this job after the handoff timed out.
        await writeFile(directory + '/stop-request', runId, { flag: 'wx', mode: 0o600 });
        throw new BuildError('Run handoff unconfirmed; Stop requested for run ' + runId + '. Inspect its retained state before retrying.', 502);
    }
    async plots(runId:string) { return (await this.plotLog(runId)).poll(); }
    async plotCandidates(runId:string) { return (await this.plotLog(runId)).candidates(); }
    private async plotLog(runId:string) {
        const directory=await this.directory(runId);
        const job=await this.readJob(directory,runId);
        this.verifyAllocation(job);
        const owner=JSON.stringify(job);
        let item=this.observed.get(runId);
        if (item && item.owner!==owner) throw new BuildError('The Run owner changed during observation.',409);
        if (!item) {
            item={owner,log:new PlotLog(job)};
            if (this.observed.size>=4) this.observed.delete(this.observed.keys().next().value!);
            this.observed.set(runId,item);
        }
        return item.log;
    }
    async observe(runId:string) {
        const job=await this.readJob(await this.directory(runId),runId);
        if (!job.scheduler) return this.status(runId);
        this.verifyAllocation(job);
        const scheduled=await observeSlurm(this.preparing.root,runId,this.hooks.slurm!);
        if (scheduled.phase==='succeeded' || scheduled.phase==='failed' || scheduled.phase==='cancelled') {
            try {
                const state=await this.stateIfPresent(runId);
                if (state?.finishedAt) return {...state,scheduled};
            } catch(error) {
                return {runId,scheduled,workerDiagnostic:error instanceof Error?error.message:'Worker state unavailable.'};
            }
        }
        return {runId,scheduled};
    }
    async status(runId: string): Promise<RunState> {
        const directory = await this.directory(runId);
        const file = await open(await checkedPath(this.preparing.root, 'studio/.local/runs/' + runId + '/state.json'), constants.O_RDONLY | constants.O_NOFOLLOW);
        try {
            const size = (await file.stat()).size;
            if (size > 16384)
                throw new BuildError('Invalid run state.', 502);
            const state = JSON.parse(await file.readFile('utf8')) as RunState;
            if (state.runId !== runId || !['starting', 'running', 'succeeded', 'failed', 'stopped'].includes(state.state) || !Number.isInteger(state.workerPid) || state.workerPid <= 0)
                throw new BuildError('Run state identity mismatch.', 502);
            const job = await this.readJob(directory, runId);
            this.verifyAllocation(job,state.state === 'starting' || state.state === 'running');
            await verifyRunSupervisor(state, this.hooks.windowsTools);
            return state;
        }
        finally {
            await file.close();
        }
    }
    async history() {
        const root = this.preparing.root, entries: string[] = [];
        let directory: string;
        try {
            directory = await checkedPath(root, 'studio/.local/runs');
        }
        catch (e) {
            if ((e as NodeJS.ErrnoException).code === 'ENOENT')
                return [];
            throw e;
        }
        const handle = await opendir(directory);
        for await (const entry of handle) {
            if (!entry.isDirectory() || !/^[a-f0-9]{8}-[a-f0-9-]{27}$/.test(entry.name))
                continue;
            entries.push(entry.name);
            if (entries.length > 1000)
                throw new BuildError('Run history exceeds 1000 records; history is unavailable rather than silently truncated.', 413);
        }
        const records = [];
        for (const runId of entries) {
            try {
                const file = await open(await checkedPath(root, 'studio/.local/runs/' + runId + '/job.json'), constants.O_RDONLY | constants.O_NOFOLLOW);
                let job: RunJob;
                try {
                    if ((await file.stat()).size > 16384)
                        throw new Error('Oversized run job');
                    job = JSON.parse(await file.readFile('utf8')) as RunJob;
                }
                finally {
                    await file.close();
                }
                if (job.runId !== runId || job.projectRoot !== root || job.version !== '1' || typeof job.caseId !== 'string' || typeof job.configRelativePath !== 'string' || typeof job.createdAt !== 'string' || !job.configFingerprint || !/^[a-f0-9]{64}$/.test(job.configFingerprint.sha256))
                    throw new Error('Invalid saved run identity');
                if (job.scheduler) {
                    this.verifyAllocation(job);
                    const scheduled=await cachedSlurm(root,runId,this.hooks.slurm!);
                    records.push({runId,caseId:job.caseId,configPath:job.configRelativePath,configSha:job.configFingerprint.sha256,
                        createdAt:job.createdAt,scheduled,state:null,diagnostic:scheduled.detail});
                    continue;
                }
                let state: RunState | null = null, diagnostic: string | null = null;
                try {
                    state = await this.status(runId);
                }
                catch (e) {
                    diagnostic = e instanceof Error ? e.message : 'Run status unavailable';
                }
                records.push({ runId, caseId: job.caseId, configPath: job.configRelativePath, configSha: job.configFingerprint.sha256, createdAt: job.createdAt, state, diagnostic });
            }
            catch (e) {
                records.push({ runId, diagnostic: e instanceof Error ? e.message : 'Run record unreadable', state: null });
            }
        }
        return records.sort((a, b) => (b.createdAt ?? '').localeCompare(a.createdAt ?? '') || a.runId.localeCompare(b.runId));
    }
    async stop(runId: string) {
        const frozen=await this.readJob(await this.directory(runId),runId);
        this.verifyAllocation(frozen);
        if (frozen.scheduler) return cancelSlurm(this.preparing.root,runId,this.hooks.slurm!);
        const state = await this.status(runId);
        if (!['starting', 'running'].includes(state.state))
            throw new BuildError('Run already finished.', 409);
        const directory = await this.directory(runId);
        // Re-read immediately before requesting Stop so a changed allocation
        // subject or owner cannot act on a stale status observation.
        await writeFile(directory + '/stop-request', runId, { flag: 'wx', mode: 0o600 }).catch(async (e: NodeJS.ErrnoException) => {
            if (e.code !== 'EEXIST' || await readFile(directory + '/stop-request', 'utf8') !== runId)
                throw e;
        });
        return { runId, stopRequested: true };
    }
}

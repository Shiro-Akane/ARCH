/**
 * Supervise one confirmed production job independently of the desktop Host.
 * Workflow: validate the saved job and input identities, reserve outputs, launch
 * the binary in an owned process group, persist state, and reap on completion.
 * Stop targets captured PID/start-tick identities and escalates only those members;
 * terminal closure and a stale process-group number do not prove ownership.
 */
import { reserveRunOutputs } from './runOutput.ts';
import type { RunOutputDirectory, RunOutputReservation } from './runOutput.ts';
import { checkpointFilesystemIdentity } from './runCheckpoint.ts';
import type { RunCheckpoint } from './runCheckpoint.ts';
import { spawn } from 'node:child_process';
import type { ChildProcess } from 'node:child_process';
import { open, readFile, readdir, rename, unlink } from 'node:fs/promises';
import path from 'node:path';
import { hostname, userInfo } from 'node:os';
import { fileURLToPath } from 'node:url';
import { randomUUID } from 'node:crypto';
import { checkedPath, fingerprint, projectRoot } from './files.ts';
import { sameFingerprint, validateFingerprint, readConfig } from './config.ts';
import type { FileFingerprint } from '../src/host/contracts.ts';
import type { RunAllocationSubject } from '../src/host/runContracts.ts';
import { linuxCoreEnvironment, terminateOwned } from './hostProcess.ts';
import { requireWindowsProcessIdentity, spawnWindowsOwned, windowsProcessIdentity, windowsWorkerBootstrap, parseWindowsRunBootstrap } from './windowsRun.ts';
import type { WindowsRunTools } from './windowsRun.ts';
export interface RunJob {
    version: '1';
    runId: string;
    projectRoot: string;
    caseId: string;
    mode: 'run' | 'restart';
    binaryRelativePath: string;
    binaryFingerprint: FileFingerprint;
    configRelativePath: string;
    configFingerprint: FileFingerprint;
    inputRelativePath: string;
    confirmedProjectId?: string;
    confirmedBinary: 'compiled-version';
    createdAt: string;
    checkpoint?: RunCheckpoint;
    outputDirectories: RunOutputDirectory[];
    allocation?: RunAllocationSubject;
    scheduler?: import("./slurm.ts").SlurmProfile;
}
import type { RunState } from '../src/host/runContracts.ts';
export type { RunState } from '../src/host/runContracts.ts';
// After /proc/PID/stat's final ')', offsets 0/2/19 are state/process-group/
// starttime (kernel fields 3/5/22). Parse from that delimiter so spaces in the
// command name cannot shift identity checks used by groupMembers and Stop.
async function processTicks(pid: number) {
    try {
        const text = await readFile('/proc/' + pid + '/stat', 'utf8');
        return text.slice(text.lastIndexOf(')') + 2).split(' ')[19];
    }
    catch {
        return undefined;
    }
}
async function groupMembers(group: number) {
    const result: {
        pid: number;
        ticks: string;
    }[] = [];
    for (const entry of await readdir('/proc')) {
        if (!/^\d+$/.test(entry))
            continue;
        const fields = await readFile('/proc/' + entry + '/stat', 'utf8').then(text => text.slice(text.lastIndexOf(')') + 2).split(' ')).catch(() => undefined);
        if (fields && fields[0] !== 'Z' && Number(fields[2]) === group)
            result.push({ pid: Number(entry), ticks: fields[19] });
    }
    return result;
}
async function finishOwnedStop(members: {
    pid: number;
    ticks: string;
}[], deadline: number) {
    // The group leader may exit before a TERM-ignoring child. Keep the identities
    // captured while we owned the group, rather than signal a potentially reused PGID.
    let remaining = members;
    while (remaining.length) {
        remaining = (await Promise.all(remaining.map(async (member) => {
            const fields = await readFile('/proc/' + member.pid + '/stat', 'utf8').then(text => text.slice(text.lastIndexOf(')') + 2).split(' ')).catch(() => undefined);
            return fields && fields[0] !== 'Z' && fields[19] === member.ticks ? member : undefined;
        }))).filter((member): member is {
            pid: number;
            ticks: string;
        } => !!member);
        if (!remaining.length)
            return;
        if (Date.now() >= deadline) {
            for (const member of remaining)
                if (await processTicks(member.pid) === member.ticks)
                    try {
                        process.kill(member.pid, 'SIGKILL');
                    }
                    catch (e) {
                        if ((e as NodeJS.ErrnoException).code !== 'ESRCH')
                            throw e;
                    }
            return;
        }
        await new Promise(resolve => setTimeout(resolve, 50));
    }
}
async function store(directory: string, state: RunState) {
    const temp = path.join(directory, '.state-' + randomUUID() + '.tmp');
    let file: Awaited<ReturnType<typeof open>> | undefined, stored = false;
    try {
        file = await open(temp, 'wx', 0o600);
        await file.writeFile(JSON.stringify(state, null, 2) + '\n');
        await file.sync();
        await file.close();
        file = undefined;
        const target = path.join(directory, 'state.json');
        for (let attempt = 0; ; attempt++) {
            try { await rename(temp, target); break; }
            catch (e) {
                const code = (e as NodeJS.ErrnoException).code;
                if (process.platform !== 'win32' || attempt >= 5 || !['EACCES', 'EBUSY', 'EPERM'].includes(code ?? ''))
                    throw e;
                await new Promise(resolve => setTimeout(resolve, 20));
            }
        }
        stored = true;
    }
    finally {
        await file?.close().catch(() => undefined);
        if (!stored) await unlink(temp).catch(() => undefined);
    }
}
/** Atomic owner-state replacement; exported for bounded failure-path tests. */
export async function writeRunState(directory: string, state: RunState) {
    await store(directory, state);
}
function waitClosed(child: ChildProcess, timeout: number) {
    if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve();
    return new Promise<void>(resolve => {
        let settled = false;
        const finish = () => { if (!settled) { settled = true; clearTimeout(timer); resolve(); } };
        const timer = setTimeout(finish, timeout);
        child.once('close', finish);
    });
}
function validateJob(job: RunJob) {
    if (job.version !== '1' || !/^[-a-f0-9]{36}$/.test(job.runId) || !['run', 'restart'].includes(job.mode) ||
        job.confirmedBinary !== 'compiled-version' || !path.isAbsolute(job.projectRoot) || !/^[A-Za-z][A-Za-z0-9_]*$/.test(job.caseId))
        throw new Error('Invalid confirmed run identity.');
    if (job.mode === 'restart' && (!job.checkpoint || !path.isAbsolute(job.checkpoint.path) ||
        job.checkpoint.path.includes('\0') || typeof job.checkpoint.filesystemIdentity !== 'string' ||
        !job.checkpoint.filesystemIdentity || job.checkpoint.filesystemIdentity.length > 16384))
        throw new Error('Restart checkpoint handoff identity is required.');
    if (job.mode === 'run' && job.checkpoint)
        throw new Error('Unexpected checkpoint identity in Run.');
    if (!Array.isArray(job.outputDirectories) || job.outputDirectories.length > 16 || job.outputDirectories.some(d => !d ||
        typeof d.path !== 'string' || typeof d.canonicalPath !== 'string' || !path.isAbsolute(d.path) || !path.isAbsolute(d.canonicalPath) ||
        d.path.includes('\0') || d.canonicalPath.includes('\0')))
        throw new Error('Confirmed output directory identity is required; prepare again.');
    validateFingerprint(job.binaryFingerprint);
    validateFingerprint(job.configFingerprint);
    if (job.allocation !== undefined) {
        const allocation = job.allocation;
        if (!allocation || typeof allocation.site !== 'string' || !allocation.site || allocation.site.length > 256 ||
            typeof allocation.user !== 'string' || !allocation.user || allocation.user.length > 256 ||
            typeof allocation.node !== 'string' || !allocation.node || allocation.node.length > 256 ||
            !(allocation.allocation === null || (typeof allocation.allocation === 'string' && allocation.allocation.length > 0 && allocation.allocation.length <= 256)))
            throw new Error('Invalid site allocation subject.');
    }
}
/**
 * A site allocation carries module/device/OMP/Slurm runtime environment through
 * the worker into Core. Local terminals keep the existing minimal environment.
 */
function coreEnvironment(job: RunJob): NodeJS.ProcessEnv {
    if (!job.allocation && !job.scheduler) return { PATH: '/usr/bin:/bin', HOME: process.env.HOME ?? '', LANG: 'C.UTF-8' };
    const environment = linuxCoreEnvironment(true);
    for (const key of ['OMP_NUM_THREADS','OMP_PLACES','OMP_PROC_BIND','OMP_DYNAMIC','OMP_STACKSIZE',
        'SLURM_JOB_ID','SLURM_CPUS_PER_TASK','SLURM_JOB_NUM_NODES','ROCR_VISIBLE_DEVICES','HIP_VISIBLE_DEVICES']) {
        if (process.env[key] !== undefined) environment[key] = process.env[key];
    }
    if (job.scheduler) {
        const granted = Number(process.env.SLURM_CPUS_PER_TASK);
        if (!Number.isSafeInteger(granted) || granted < job.scheduler.cpus) throw new Error('Scheduled CPU allocation differs from the frozen request.');
        environment.OMP_NUM_THREADS = String(job.scheduler.cpus);
        environment.OMP_THREAD_LIMIT = String(job.scheduler.cpus);
    }
    return environment;
}
/** Runs in the independent terminal, never in the Studio/Preview process group. */
export async function executeRun(job: RunJob, directory: string, windowsTools?: WindowsRunTools): Promise<RunState> {
    validateJob(job);
    const linux = process.platform === 'linux', windows = process.platform === 'win32';
    if (!linux && !windows)
        throw new Error('Run requires a supported native project platform.');
    if (linux && await projectRoot(job.projectRoot) !== job.projectRoot)
        throw new Error('Run requires the selected Linux project.');
    if (linux && job.allocation && (userInfo().username !== job.allocation.user || hostname() !== job.allocation.node))
        throw new Error('Run allocation account or node no longer matches the confirmed job.');
    if (job.scheduler && (userInfo().username !== job.scheduler.user || !/^\d+$/.test(process.env.SLURM_JOB_ID ?? '') ||
        process.env.SLURM_JOB_NAME !== 'arch-'+job.runId || process.env.SLURM_JOB_ACCOUNT !== job.scheduler.account ||
        process.env.SLURM_CLUSTER_NAME !== job.scheduler.cluster || process.env.SLURM_JOB_PARTITION !== job.scheduler.partition ||
        process.env.SLURM_JOB_NUM_NODES !== '1')) throw new Error('Scheduled worker identity differs from the frozen run.');
    if (job.allocation?.allocationVariable && process.env[job.allocation.allocationVariable] !== job.allocation.allocation)
        throw new Error('Run allocation no longer matches the confirmed grant.');
    if (windows && !windowsTools)
        throw new Error('Native Windows Run supervisor is not configured.');
    const expected = 'studio/.local/runs/' + job.runId;
    if (await checkedPath(job.projectRoot, expected) !== directory || job.inputRelativePath !== expected + '/input.par')
        throw new Error('Run directory does not match the owned run identity.');
    const state: RunState = { runId: job.runId, state: 'starting', workerPid: process.pid, startedAt: new Date().toISOString() };
    if (linux) {
        state.workerStartTicks = await processTicks(process.pid);
        state.bootId = (await readFile('/proc/sys/kernel/random/boot_id', 'utf8')).trim();
    }
    else {
        const identity = windowsProcessIdentity(windowsTools!, process.pid);
        if (!identity.alive)
            throw new Error('Windows Run worker identity unavailable.');
        state.windowsWorker = { version: 'windows-v1', pid: identity.pid, creationTime: identity.creationTime };
    }
    const claim = await open(path.join(directory, 'worker.lock'), 'wx', 0o600);
    await claim.close();
    await store(directory, state);
    let owned: ChildProcess | undefined;
    let outputReservations: RunOutputReservation[] = [];
    let output: Awaited<ReturnType<typeof open>> | undefined, tail: Awaited<ReturnType<typeof open>> | undefined;
    try {
        if ((await readFile(directory + '/stop-request', 'utf8').catch(() => '')).trim() === job.runId) {
            state.state = 'stopped';
            return state;
        }
        const original = await readConfig(job.projectRoot, job.configRelativePath, job.runId);
        if (!sameFingerprint(original.fingerprint, job.configFingerprint))
            throw new Error('Saved configuration changed after confirmation.');
        const input = await readConfig(job.projectRoot, job.inputRelativePath, job.runId);
        if (input.fingerprint.sha256 !== job.configFingerprint.sha256 || input.fingerprint.size !== job.configFingerprint.size)
            throw new Error('Run input copy does not match the confirmed saved bytes.');
        const binary = await fingerprint(job.projectRoot, job.binaryRelativePath, 'executable');
        if (!binary.exists || binary.error || !binary.sha256 || binary.size === undefined || !binary.modifiedTime ||
            !sameFingerprint({ sha256: binary.sha256, size: binary.size, modifiedTime: binary.modifiedTime }, job.binaryFingerprint))
            throw new Error('Selected binary changed after confirmation.');
        if (job.checkpoint) {
            let identity: string | undefined;
            try {
                identity = await checkpointFilesystemIdentity(job.checkpoint.path);
            }
            catch { /* reject unreadable checkpoint */ }
            if (identity !== job.checkpoint.filesystemIdentity)
                throw new Error('Restart checkpoint changed after confirmation; prepare again.');
        }
        outputReservations = await reserveRunOutputs(job.outputDirectories);
        const executable = await checkedPath(job.projectRoot, job.binaryRelativePath);
        const inputPath = await checkedPath(job.projectRoot, job.inputRelativePath);
        output = await open(path.join(directory, 'console.log'), 'wx', 0o600);
        tail = await open(path.join(directory, 'console.log'), 'r');
        // Direct file descriptors avoid a broken GUI/terminal stdout pipe killing Core.
        let child: ChildProcess;
        if (windows) {
            const lockKeys = outputReservations.map(file => {
                if (!file.lockKey) throw new Error('Windows output lock keys are unavailable.');
                return file.lockKey;
            });
            child = spawnWindowsOwned(executable, [job.caseId, inputPath], {
                cwd: job.projectRoot, stdio: ['pipe', output.fd, output.fd], env: { ARCH_STUDIO_RUN_ID:job.runId }
            }, state.windowsWorker!, windowsTools!, lockKeys);
        }
        else child = spawn(executable, [job.caseId, inputPath], { cwd: job.projectRoot, detached: true, shell: false,
            env: { ...coreEnvironment(job), ARCH_STUDIO_RUN_ID:job.runId },
            stdio: ['ignore', output.fd, output.fd, ...outputReservations.map(file => {
                if (file.fd === undefined) throw new Error('Linux output reservation descriptor is unavailable.');
                return file.fd;
            })] });
        owned = child;
        child.stdin?.on('error',()=>undefined);
        let ended = false, spawnError: Error | undefined, code: number | null = null, signal: NodeJS.Signals | null = null;
        child.once('error', e => { spawnError = e; ended = true; });
        child.once('close', (c, s) => { code = c; signal = s; ended = true; });
        state.processId = child.pid;
        if (linux) {
            state.processStartTicks = child.pid ? await processTicks(child.pid) : undefined;
            if (state.processStartTicks)
                state.processIdentity = 'captured';
        }
        else if (child.pid) {
            try {
                const helper = windowsProcessIdentity(windowsTools!, child.pid);
                state.windowsHelper = { version: 'windows-v1', pid: helper.pid, creationTime: helper.creationTime };
                state.processIdentity = helper.alive ? 'captured' : 'exited-before-observation';
            }
            catch { state.processIdentity = 'exited-before-observation'; }
        }
        state.state = 'running';
        await store(directory, state);
        let stopMembers: {
            pid: number;
            ticks: string;
        }[] = [];
        let stopped = false, stopIncomplete=false, killAt = 0, position = 0, consoleAvailable = true, consoleReady = true;
        const consoleError = () => { consoleAvailable = false; };
        process.stdout.on('error', consoleError);
        const forward = async () => {
            if (!consoleAvailable || !consoleReady)
                return;
            const buffer = Buffer.alloc(65536), result = await tail!.read(buffer, 0, buffer.length, position);
            position += result.bytesRead;
            if (result.bytesRead && !process.stdout.write(buffer.subarray(0, result.bytesRead))) {
                consoleReady = false;
                process.stdout.once('drain', () => { consoleReady = true; });
            }
        };
        try {
            while (!ended) {
                await forward();
                const stop = await readFile(path.join(directory, 'stop-request'), 'utf8').catch(() => '');
                if (stop.trim() === job.runId && !stopped) {
                    stopped = true;
                    if (linux) {
                        killAt = Date.now() + 2000;
                        if (child.pid && state.processStartTicks && await processTicks(child.pid) === state.processStartTicks) {
                            stopMembers = await groupMembers(child.pid);
                            try {
                                process.kill(-child.pid, 'SIGTERM');
                            }
                            catch (e) {
                                if ((e as NodeJS.ErrnoException).code !== 'ESRCH')
                                    throw e;
                            }
                        }
                    }
                    else {
                        // The helper is the held owner of exactly this Job. Its inherited
                        // lock handles remain in Core until the Job has drained.
                        if (!child.pid || !state.windowsHelper)
                            throw new Error('Windows Run helper identity unavailable; outcome unknown.');
                        requireWindowsProcessIdentity(windowsTools!, state.windowsHelper);
                        child.stdin?.end('!');
                        killAt=Date.now()+12000;
                    }
                }
                if(stopped&&windows&&Date.now()>=killAt&&child.exitCode===null&&child.signalCode===null){
                    stopIncomplete=true;terminateOwned(child,'SIGKILL');
                }
                if (stopped && linux && Date.now() >= killAt && child.pid && state.processStartTicks && await processTicks(child.pid) === state.processStartTicks)
                    try {
                        process.kill(-child.pid, 'SIGKILL');
                    }
                    catch (e) {
                        if ((e as NodeJS.ErrnoException).code !== 'ESRCH')
                            throw e;
                    }
                await new Promise(resolve => setTimeout(resolve, 100));
            }
            if (stopped && linux)
                await finishOwnedStop(stopMembers, killAt);
            await forward();
        }
        finally {
            process.stdout.off('error', consoleError);
        }
        if (spawnError)
            throw spawnError;
        state.state = stopped ? (windows&&(stopIncomplete||signal!==null||code===null||code===125)?'failed':'stopped') : code === 0 ? 'succeeded' : 'failed';
        if(stopped&&state.state==='failed')state.error='Stop cleanup was not confirmed; inspect the retained log and process identities.';
        state.exitCode = code;
        state.signal = signal;
        if (linux && !state.processStartTicks)
            state.processIdentity = 'exited-before-observation';
    }
    catch (e) {
        // A supervisor failure must not silently abandon its live Core process.
        if (linux && owned?.pid && state.processStartTicks && await processTicks(owned.pid) === state.processStartTicks) {
            const members = await groupMembers(owned.pid);
            try {
                process.kill(-owned.pid, 'SIGTERM');
            }
            catch { /* process may already have exited */ }
            await finishOwnedStop(members, Date.now() + 2000);
        }
        else if (windows && owned?.pid && state.windowsHelper) {
            try {
                requireWindowsProcessIdentity(windowsTools!, state.windowsHelper);
                terminateOwned(owned, 'SIGKILL');
                await waitClosed(owned, 10000);
            }
            catch { /* identity changed; never signal a reused PID */ }
        }
        state.state = 'failed';
        state.error = e instanceof Error ? e.message : 'Run failed';
    }
    finally {
        await tail?.close();
        await output?.close();
        await Promise.all(outputReservations.map(file => file.close()));
        state.finishedAt = new Date().toISOString();
        await store(directory, state);
    }
    return state;
}
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
    const bootstrap=process.platform==='win32'&&process.argv[2]==='--run-bootstrap'?parseWindowsRunBootstrap(process.argv.slice(2)):undefined;
    const directory = path.resolve(bootstrap?.directory??process.argv[2]??'');
    try {
        // The executable path is Host-created argv, deliberately not mutable job.json.
        const windowsTools = process.platform === 'win32' ? bootstrap?.windowsTools??windowsWorkerBootstrap(process.argv.slice(3)) : undefined;
        if (process.platform === 'win32' && !windowsTools)
            throw new Error('Trusted native Windows worker bootstrap is required.');
        if (process.platform !== 'win32' && process.argv.length > 3)
            throw new Error('Unexpected Run worker arguments.');
        const job = JSON.parse(await readFile(path.join(directory, 'job.json'), 'utf8')) as RunJob;
        const state = await executeRun(job, directory, windowsTools);
        console.log('\nARCH run ' + state.runId + ': ' + state.state + '\nLog: ' + path.join(directory, 'console.log'));
        process.exitCode = state.state === 'succeeded' ? 0 : 1;
    }
    catch (e) {
        console.error(e instanceof Error ? e.message : String(e));
        process.exitCode = 1;
    }
}

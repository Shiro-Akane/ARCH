/**
 * Own an explicit CMake Configure request and its cancellation boundary.
 * Validate project paths, create the File API request, collect tool output and
 * refresh the selected profile only on successful completion. Configure creates
 * no scientific state and does not by itself establish a fresh executable.
 */
import path from 'node:path';
import { mkdir, readFile, readdir, stat, writeFile } from 'node:fs/promises';
import type { ChildProcess } from 'node:child_process';
import {spawnOwned, terminateOwned} from './hostProcess.ts';
import type {WindowsHostTools} from './hostProcess.ts';
import { StringDecoder } from 'node:string_decoder';
import { randomUUID, createHash } from 'node:crypto';
import { checkedPath, selectedPath } from './files.ts';
import { BuildLog } from './buildLog.ts';
import {lockSiteBuild} from './buildAttempt.ts';
import type {FileHandle} from 'node:fs/promises';
import {siteBuildEnvironment,type SiteBuildTools} from './buildEnvironment.ts';
import {linuxToolSearchPath,type NativeLinuxTools} from './linux-tools.mjs';
import { configuredHydro, hydroChoices, hydroDefinitions } from './hydroCache.ts';
import type { HydroBackend } from './hydroCache.ts';
import type { HydroBuild } from '../src/host/hydroBuild.ts';
import { resolveHostCmake } from './buildProfile.ts';
import { readCMakeConfigurationEvidence, sameCMakePath } from './cmakeEvidence.ts';
import type { CMakeConfigurationEvidence } from './cmakeEvidence.ts';
/** Created by Host configuration only. Never deserialize this type from HTTP. */
export interface ConfigureProfile {
    id: string;
    sourceRoot: string;
    buildDirRelative: string;
    generator: 'Ninja' | 'Unix Makefiles';
    hydroBackend?: HydroBackend;
    definitions: Readonly<Record<string, string>>;
    /** Explicit trusted Host setup. Browser requests cannot select tools/env. */
    windowsTools?: WindowsHostTools;
    siteBuildTools?: SiteBuildTools;
    linuxTools?: NativeLinuxTools;
}
export interface ConfigureResult {
    id: string;
    profileId: string;
    requestedProfileId: string;
    hydro?: HydroBuild;
    state: 'succeeded' | 'failed' | 'cancelled';
    /** Tool status, or native supervisor failure status; stderr retains attribution. */
    exitCode: number | null;
    error?: string;
    evidence?: CMakeConfigurationEvidence;
}
async function directory(root: string, relative: string) {
    selectedPath(relative);
    let prefix = '';
    for (const part of relative.split('/')) {
        prefix = prefix ? prefix + '/' + part : part;
        await mkdir(path.join(root, prefix)).catch((e: NodeJS.ErrnoException) => { if (e.code !== 'EEXIST')
            throw e; });
        if (!(await stat(await checkedPath(root, prefix))).isDirectory())
            throw new Error('Configure destination is not a directory.');
    }
    return checkedPath(root, relative);
}
/** Serial fixed-argv operation. Configure success never creates a Build Manifest. */
export class ConfigureRunner {
    beforeStart?: () => Promise<void>;
    onConfiguredHydro?: (hydro: HydroBuild | undefined) => void;
    readonly profile: ConfigureProfile;
    private active = false;
    private log?: BuildLog;
    private child?: ChildProcess;
    private cancelled = false;
    private killTimer?: ReturnType<typeof setTimeout>;
    private latest?: ConfigureResult;
    private completed: Promise<void> = Promise.resolve();
    private resolveCompleted?: () => void;
    private closing = false;
    constructor(profile: ConfigureProfile) { this.profile = structuredClone(profile); }
    private choices() {
        const p = this.profile;
        return p.hydroBackend && !p.siteBuildTools ? hydroChoices(p.id,p.hydroBackend) : [];
    }
    accepts(id: string) {
        return id === this.profile.id || this.choices().some(choice=>choice.id===id);
    }
    snapshot() { return { choices:this.choices(), operationId: this.log?.buildId, profileId: this.profile.id, active: this.active, processId: this.processId, latest: this.latest ? structuredClone(this.latest) : undefined }; }
    async shutdown() { this.closing = true; this.cancel(); await this.completed; }
    isActive() { return this.active; }
    get processId() { return this.child?.pid; }
    cancel() {
        if (!this.active)
            return;
        this.cancelled = true;
        const pid = this.child?.pid;
        if (pid) {
            try {
                terminateOwned(this.child!, 'SIGTERM');
            }
            catch (e) {
                if ((e as NodeJS.ErrnoException).code !== 'ESRCH')
                    throw e;
            }
            if (!this.killTimer)
                this.killTimer = setTimeout(() => {
                    if (this.child?.pid === pid) {
                        try {
                            terminateOwned(this.child!, 'SIGKILL');
                        }
                        catch (e) {
                            if ((e as NodeJS.ErrnoException).code !== 'ESRCH')
                                this.log?.append('stderr', 'Could not terminate Configure process group.');
                        }
                    }
                }, 2000);
        }
    }
    events(operationId?: string) { if (operationId !== undefined && operationId !== this.log?.buildId)
        throw new Error('Unknown Configure operation.'); return this.log?.snapshot(); }
    cancelOperation(operationId: string) { if (operationId !== this.log?.buildId)
        throw new Error('Unknown Configure operation.'); this.cancel(); return this.snapshot(); }
    async run(projectId: string, profileId: string): Promise<ConfigureResult> {
        if (this.closing)
            throw new Error('Configure Host is shutting down.');
        if (this.active)
            throw new Error('Configure already active.');
        const choice = this.choices().find(c=>c.id===profileId);
        if (profileId !== this.profile.id && !choice)
            throw new Error('Unknown Host Configure profile.');
        this.active = true;
        this.cancelled = false;
        this.completed = new Promise(resolve => { this.resolveCompleted = resolve; });
        const id = randomUUID(), result: ConfigureResult = { id, profileId:this.profile.id, requestedProfileId:profileId, state: 'failed', exitCode: null };
        this.log = new BuildLog(projectId, id);
        let lease: FileHandle | undefined;
        try {
            await this.beforeStart?.();
            const p = this.profile;
            if ((!['linux','win32'].includes(process.platform)) || !['Ninja', 'Unix Makefiles'].includes(p.generator) ||
                (process.platform === 'win32' && (!p.windowsTools || p.generator !== 'Ninja')))
                throw new Error('Unsupported Configure platform or generator.');
            await checkedPath(p.sourceRoot, 'CMakeLists.txt');
            const overrides = choice ? hydroDefinitions(choice.build) : {};
            const definitions = Object.entries({...p.definitions, ...overrides}).sort(([a], [b]) => a.localeCompare(b));
            if (definitions.some(([key, value]) => !/^[_A-Za-z][_A-Za-z0-9]*$/.test(key) || typeof value !== 'string' || value.includes('\0')))
                throw new Error('Invalid Host Configure definition.');
            const build = await directory(p.sourceRoot, p.buildDirRelative);
            if(p.siteBuildTools)lease=await lockSiteBuild(build);
            const ownershipFile = p.buildDirRelative + '/.arch-studio-configure-owner.json';
            const ownership = JSON.stringify({ sourceRoot: p.sourceRoot, buildDirectory: build, profileId: p.id,
                profileSha256: createHash('sha256').update(JSON.stringify(p)).digest('hex') });
            let cache: string | undefined;
            try {
                cache = await readFile(await checkedPath(p.sourceRoot, p.buildDirRelative + '/CMakeCache.txt'), 'utf8');
            }
            catch (e) {
                if ((e as NodeJS.ErrnoException).code !== 'ENOENT')
                    throw e;
            }
            if (cache !== undefined) {
                const lines = cache.split(/\r?\n/);
                // Match the same native host spelling used by CMake's cache;
                // do not rebind another tree or fold directory/file case.
                const bound = (key: string, expected: string) => {
                    const prefix = key + ':INTERNAL=';
                    if (process.platform !== 'win32') return lines.includes(prefix + expected);
                    const values = lines.filter(line => line.startsWith(prefix)).map(line => line.slice(prefix.length));
                    return values.length === 1 && sameCMakePath(values[0], expected);
                };
                if (!bound('CMAKE_HOME_DIRECTORY', p.sourceRoot) || !bound('CMAKE_CACHEFILE_DIR', build) ||
                    !lines.includes('CMAKE_GENERATOR:INTERNAL=' + p.generator))
                    throw new Error('Existing CMake tree binding or generator differs; refusing to migrate it.');
            }
            else if ((await readdir(build)).length) {
                let saved: string | undefined;
                try {
                    saved = await readFile(await checkedPath(p.sourceRoot, ownershipFile), 'utf8');
                }
                catch (e) {
                    if ((e as NodeJS.ErrnoException).code !== 'ENOENT')
                        throw e;
                }
                if (saved !== ownership)
                    throw new Error('Unconfigured build directory is not empty or owned by this Configure profile.');
            }
            // Preserve ownership across an interrupted first configure; never clean its files.
            try {
                await writeFile(path.join(p.sourceRoot, ownershipFile), ownership, { flag: 'wx' });
            }
            catch (e) {
                if ((e as NodeJS.ErrnoException).code !== 'EEXIST')
                    throw e;
                await checkedPath(p.sourceRoot, ownershipFile);
            }
            const query = await directory(p.sourceRoot, p.buildDirRelative + '/.cmake/api/v1/query');
            for (const name of ['cmakeFiles-v1', 'codemodel-v2', 'cache-v2', 'toolchains-v1']) {
                // Existing query is preserved; a symlink is never followed or overwritten.
                try {
                    await writeFile(path.join(query, name), '', { flag: 'wx' });
                }
                catch (e) {
                    if ((e as NodeJS.ErrnoException).code !== 'EEXIST')
                        throw e;
                    await checkedPath(p.sourceRoot, p.buildDirRelative + '/.cmake/api/v1/query/' + name);
                }
            }
            if (this.cancelled)
                throw new Error('Configure cancelled.');
            if (choice) this.log.append('stdout', 'Explicit model selection '
                + Object.entries(overrides).map(([k,v])=>'-D'+k+'='+v).join(' ')+'\n');
            const args = ['-S', p.sourceRoot, '-B', build, '-G', p.generator, ...definitions.map(([k, v]) => '-D' + k + '=' + v)];
            await new Promise<void>((resolve, reject) => {
                const child = spawnOwned(resolveHostCmake(p), args, { cwd: p.sourceRoot, shell: false, env: p.siteBuildTools ? siteBuildEnvironment() : { PATH: linuxToolSearchPath(p.linuxTools), HOME: process.env.HOME, LANG: 'C.UTF-8' }, stdio: lease ? ['ignore', 'pipe', 'pipe', lease.fd] : ['ignore', 'pipe', 'pipe'] }, p.windowsTools);
                this.child = child;
                for (const [stream, kind] of [[child.stdout, 'stdout'], [child.stderr, 'stderr']] as const) {
                    const decoder = new StringDecoder('utf8');
                    stream!.on('data', (b: Buffer) => this.log?.append(kind, decoder.write(b)));
                    stream!.on('end', () => { const tail = decoder.end(); if (tail)
                        this.log?.append(kind, tail); });
                }
                child.once('error', reject);
                child.once('close', (code) => { result.exitCode = code; if (code === 0)
                    resolve();
                else
                    reject(new Error(process.platform === 'win32' ? 'CMake Configure command or process supervisor failed; inspect the retained log.' : 'CMake Configure failed.')); });
            });
            if (this.cancelled)
                throw new Error('Configure cancelled.');
            const reply = await checkedPath(p.sourceRoot, p.buildDirRelative + '/.cmake/api/v1/reply');
            const indexes = (await readdir(reply)).filter(n => /^index-.*\.json$/.test(n)).sort();
            if (!indexes.length)
                throw new Error('CMake did not publish a File API index.');
            const index: unknown = JSON.parse(await readFile(path.join(reply, indexes.at(-1)!), 'utf8'));
            const objects = (index as {
                objects?: {
                    kind: string;
                    jsonFile: string;
                }[];
            })?.objects;
            const entry = Array.isArray(objects) ? objects.find(o => o.kind === 'cmakeFiles') : undefined;
            if (!entry || typeof entry.jsonFile !== 'string' || path.basename(entry.jsonFile) !== entry.jsonFile)
                throw new Error('Missing CMake configuration input evidence.');
            result.evidence = await readCMakeConfigurationEvidence(p.sourceRoot, build, path.join(reply, entry.jsonFile));
            if (this.cancelled)
                throw new Error('Configure cancelled.');
            if (p.hydroBackend) {
                const actual = await configuredHydro(p.sourceRoot,p.buildDirRelative,p.hydroBackend);
                if (choice && JSON.stringify(choice.build) !== JSON.stringify(actual))
                    throw Error('CMake did not apply the selected models. Check the project revision and cache.');
                if (this.cancelled) throw Error('Configure cancelled.');
                this.onConfiguredHydro?.(actual);
                if (actual) result.hydro=actual;
            }
            result.state = 'succeeded';
        }
        catch (e) {
            delete result.evidence;
            if (this.cancelled)
                result.state = 'cancelled';
            result.error = e instanceof Error ? e.message : 'Configure failed';
            this.log.append('stderr', result.error);
        }
        finally {
            await lease?.close();
            this.latest = structuredClone(result);
            if (this.killTimer)
                clearTimeout(this.killTimer);
            this.killTimer = undefined;
            this.child = undefined;
            this.log.append('state', undefined, result.state);
            this.active = false;
            this.resolveCompleted?.();
            this.resolveCompleted = undefined;
        }
        return result;
    }
}

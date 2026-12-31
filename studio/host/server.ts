import type {WindowsHostTools} from './hostProcess.ts';
/**
 * Route loopback HTTP requests to the selected project's existing service owners.
 * Validate origin/desktop token, method and bounded typed body before dispatch;
 * serialize one response and preserve typed failures. Project-operation conflicts
 * are rejected here, while Core owns physics and each controller owns child
 * process/resource lifetime. A disconnected Plotfile response cancels its reader.
 */
import { encodeVolume } from '../src/host/plotfileVolume.ts';
import { readProjectPlotfileVolume } from './projectPlotfileMetadata.ts';
import { stringifyPlotfile } from './plotfileJson.ts';
import { readProjectPlotfileMetadata, readProjectPlotfileFieldSlice, readProjectPlotfileOverview, readProjectPlotfilePoint } from './projectPlotfileMetadata.ts';
import { PlotfileReadError } from './isolatedPlotfileMetadata.ts';
import type { RunController } from './runController.ts';
import type { ConfirmRunRequest } from './runPreparation.ts';
import type { RunPreparationRunner, PrepareRunRequest } from './runPreparation.ts';
import type { ConfigureRunner } from './configureRunner.ts';
import type { WorkflowRunner } from './workflow.ts';
import type { WorkflowRequest } from '../src/host/workflowContracts.ts';
import type { ConfigurationAdapter } from './configuration.ts';
import type { ConfigurationRequest } from '../src/host/configurationContracts.ts';
import type { PreviewRunner } from './previewRunner.ts';
import type { RealPreviewRequest } from '../src/host/previewContracts.ts';
import { BuildError } from './buildRunner.ts';
import type { BuildRunner } from './buildRunner.ts';
import { PROTOCOL_VERSION } from '../src/host/contracts.ts';
import type { OpenConfigRequest, ConfigReadResponse, SaveConfigRequest, SaveConfigAsRequest, ConfigWriteResponse } from '../src/host/contracts.ts';
import { ConfigError } from './config.ts';
import { createServer } from 'node:http';
import type { Server } from 'node:http';
import type { ProjectSnapshot } from '../src/host/contracts.ts';
export interface ProjectReader {
    /** Trusted module-only context; never serialized into the snapshot or accepted from HTTP. */
    nativeTools?(): WindowsHostTools | undefined;
    runs?: RunController;
    runPreparation?: RunPreparationRunner;
    configure?: ConfigureRunner;
    workflow?: WorkflowRunner;
    configuration?: ConfigurationAdapter;
    preview?: PreviewRunner;
    readSource?(): Promise<unknown>;
    build?: BuildRunner;
    openConfig?(request: OpenConfigRequest): Promise<ConfigWriteResponse>;
    saveConfig?(request: SaveConfigRequest): Promise<ConfigWriteResponse>;
    saveConfigAs?(request: SaveConfigAsRequest): Promise<ConfigWriteResponse>;
    readConfig?(): Promise<ConfigReadResponse>;
    snapshot(): ProjectSnapshot;
    refresh(): Promise<ProjectSnapshot>;
}
export function createHostServer(reader: ProjectReader, origin: string, desktop?: {
    token: string;
    readOnly?: boolean;
    stdio?: boolean;
    runUnavailable?: string;
    allowBuild?: boolean;
}): Server {
    const configureSnapshot = () => ({ protocolVersion: PROTOCOL_VERSION, projectId: reader.snapshot().session.projectId, ...(desktop?.allowBuild !== false && reader.configure ? reader.configure.snapshot() : { active: false, available: false }) });
    const allowed = new URL(origin);
    if (allowed.protocol !== 'http:' || allowed.hostname !== '127.0.0.1' || allowed.origin !== origin)
        throw new Error('UI origin must be an exact http://127.0.0.1:PORT origin');
    return createServer(async (req, res) => {
        const send = (status: number, value: unknown, plotfile = false) => { res.writeHead(status, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store', 'X-Content-Type-Options': 'nosniff' }); res.end(plotfile ? stringifyPlotfile(value) : JSON.stringify(value)); };
        if (desktop && req.headers['x-arch-desktop-token'] !== desktop.token) {
            send(403, { error: 'Desktop ownership rejected' });
            return;
        }
        const ownedAuthority = desktop?.stdio
            ? req.headers[':authority'] === 'studio-ssh' && !req.headers.host
            : req.headers.host === `127.0.0.1:${req.socket.localPort}`;
        if (!ownedAuthority || req.headers.origin !== origin) {
            send(403, { error: 'Host or Origin rejected' });
            return;
        }
        res.setHeader('Access-Control-Allow-Origin', origin);
        res.setHeader('Vary', 'Origin');
        if (desktop?.readOnly && (req.method !== 'GET' || !['/api/health', '/api/project', '/api/build/profile', '/api/cases'].includes(req.url ?? ''))) {
            req.resume();
            send(403, { error: 'This SSH session permits read-only project, build and case queries.' });
            return;
        }
        if (desktop?.allowBuild === false && req.method === 'POST' &&
            (req.url === '/api/build' || req.url === '/api/configure' || req.url?.startsWith('/api/configure/'))) {
            req.resume();
            send(403, {error:'This site has not enabled remote compilation.'});
            return;
        }
        const previewCancel = /^\/api\/preview\/([a-f0-9-]{36})\/cancel$/.exec(req.url ?? '');
        const volumeQuery = req.url === '/api/plotfile/audit-volume';
        const plotfileAudit = volumeQuery || req.url === '/api/plotfile/audit-metadata' || req.url === '/api/plotfile/audit-slice' || req.url === '/api/plotfile/audit-overview' || req.url === '/api/plotfile/audit-point';
        const previewStart = req.url === '/api/preview';
        const workflowStart = req.url === '/api/workflow';
        const workflowCancel = /^\/api\/workflow\/([a-f0-9-]{36})\/cancel$/.exec(req.url ?? '');
        const runStart = req.url === '/api/run';
        if (runStart && req.method === 'POST' && desktop?.runUnavailable) {
            req.resume();
            send(409,{error:desktop.runUnavailable});
            return;
        }
        const runOperation = /^\/api\/run\/([a-f0-9-]{36})(\/stop|\/plots|\/plot-candidates)?$/.exec(req.url ?? '');
        const prepareRun = req.url === '/api/run/prepare';
        const inspectConfig = req.url === '/api/configuration/inspect';
        const configureOperation = /^\/api\/configure\/([a-f0-9-]{36})\/(events|cancel)$/.exec(req.url ?? '');
        const eventMatch = /^\/api\/build\/([a-f0-9-]{36})\/events$/.exec(req.url ?? '');
        const routes = ['/api/plotfile/audit-volume', '/api/plotfile/audit-point', '/api/plotfile/audit-overview', '/api/plotfile/audit-metadata', '/api/plotfile/audit-slice', '/api/runs', '/api/run', '/api/run/prepare', '/api/configure', '/api/configure/status', '/api/cases', '/api/workflow', '/api/workflow/status', '/api/configuration/schema', '/api/configuration/inspect', '/api/preview', '/api/preview/status', '/api/source', '/api/build', '/api/build/profile', '/api/build/status', '/api/config/open', '/api/config/save', '/api/config/save-as', '/api/config', '/api/health', '/api/host', '/api/project', '/api/project/files', '/api/project/refresh'];
        if (!routes.includes(req.url ?? '') && !eventMatch && !configureOperation && !previewCancel && !workflowCancel && !runOperation) {
            send(404, { error: 'Unknown endpoint' });
            return;
        }
        if (req.method === 'OPTIONS') {
            res.setHeader('Access-Control-Allow-Methods', 'GET, POST');
            res.setHeader('Access-Control-Allow-Headers', 'X-ARCH-Studio, X-ARCH-Protocol, Content-Type');
            send(200, {});
            return;
        }
        if (req.headers['x-arch-studio'] !== '1') {
            send(403, { error: 'Studio request header required' });
            return;
        }
        if (req.headers['x-arch-protocol'] !== PROTOCOL_VERSION) {
            send(426, { error: { code: 'protocol-error', message: 'Local Host version is incompatible with this Studio build.' } });
            return;
        }
        const refresh = req.url === '/api/project/refresh';
        const buildRequest = req.url === '/api/build';
        const configureRequest = req.url === '/api/configure';
        const openConfig = req.url === '/api/config/open';
        const write = req.url === '/api/config/save' || req.url === '/api/config/save-as';
        if (req.method !== (plotfileAudit || runStart || runOperation?.[2] === '/stop' || prepareRun || refresh || openConfig || write || buildRequest || configureRequest || configureOperation?.[2] === 'cancel' || previewStart || inspectConfig || previewCancel || workflowStart || workflowCancel ? 'POST' : 'GET')) {
            send(405, { error: 'Method not allowed' });
            return;
        }
        // Status endpoints are argument-free; typed operations below have their
        // own body schemas. Reject an unexpected body rather than ignoring it.
        if (!plotfileAudit && !runStart && !prepareRun && !openConfig && !write && !buildRequest && !configureRequest && !previewStart && !inspectConfig && !workflowStart && (req.headers['transfer-encoding'] || (req.headers['content-length'] && req.headers['content-length'] !== '0'))) {
            req.resume();
            send(400, { error: 'Request bodies are forbidden' });
            return;
        }
        try {
            if (req.url === '/api/runs') {
                if (!reader.runs)
                    throw new BuildError('Run controller unavailable.', 404);
                send(200, { protocolVersion: PROTOCOL_VERSION, projectId: reader.snapshot().session.projectId, records: await reader.runs.history() });
                return;
            }
            if (runOperation) {
                if (!reader.runs)
                    throw new BuildError('Run controller unavailable.', 404);
                send(200, { protocolVersion: PROTOCOL_VERSION, projectId: reader.snapshot().session.projectId, ...await (runOperation[2] === '/plots'
                    ? reader.runs.plots(runOperation[1]) : runOperation[2] === '/plot-candidates'
                        ? reader.runs.plotCandidates(runOperation[1]) : runOperation[2] === '/stop'
                        ? reader.runs.stop(runOperation[1]) : reader.runs.observe(runOperation[1])) });
                return;
            }
            if (configureOperation) {
                if (!reader.configure)
                    throw new BuildError('Configure unavailable', 404);
                if (reader.configure.snapshot().operationId !== configureOperation[1])
                    throw new BuildError('Unknown Configure operation.', 404);
                if (configureOperation[2] === 'cancel') {
                    reader.configure.cancelOperation(configureOperation[1]);
                    send(200, configureSnapshot());
                }
                else
                    send(200, reader.configure.events(configureOperation[1]));
                return;
            }
            if (req.url === '/api/cases') {
                const { configuration, workflow } = reader;
                const registry = configuration && (() => configuration.discovery());
                if (workflow && !desktop?.readOnly)
                    send(200, await workflow.discovery(registry));
                else if (registry)
                    send(200, await registry());
                else
                    throw new BuildError('Case discovery unavailable', 404);
                return;
            }
            if (req.url === '/api/workflow/status') {
                if (!reader.workflow)
                    throw new BuildError('Workflow unavailable', 404);
                send(200, reader.workflow.snapshot());
                return;
            }
            if (workflowCancel) {
                if (!reader.workflow)
                    throw new BuildError('Workflow unavailable', 404);
                send(200, await reader.workflow.cancel(workflowCancel[1]));
                return;
            }
            if (req.url === '/api/configuration/schema') {
                if (!reader.configuration)
                    throw new BuildError('Configuration schema unavailable', 404);
                send(200, await reader.configuration.schema());
                return;
            }
            if (previewCancel) {
                if (!reader.preview)
                    throw new BuildError('Preview unavailable', 404);
                send(200, reader.preview.cancel(previewCancel[1]));
                return;
            }
            if (req.url === '/api/preview/status') {
                if (!reader.preview)
                    throw new BuildError('No authoritative Preview Profile configured.', 404);
                send(200, await reader.preview.readiness());
                return;
            }
            if (req.url === '/api/source') {
                if (!reader.readSource)
                    throw new BuildError('Selected source unavailable', 404);
                send(200, await reader.readSource());
                return;
            }
            if (eventMatch) {
                if (!reader.build)
                    throw new BuildError('Build unavailable', 404);
                send(200, reader.build.events(eventMatch[1]));
                return;
            }
            if (req.url === '/api/build/profile' || req.url === '/api/build/status') {
                if (reader.build && !reader.build.isActive() && !reader.configure?.isActive()) {
                    await reader.build.validate();
                    await reader.build.refreshFreshness();
                }
                send(200, reader.build?.snapshot() ?? { protocolVersion: PROTOCOL_VERSION, projectId: reader.snapshot().session.projectId, configured: false, state: 'not-configured', reason: 'No Host-owned Build Profile selected.', mappingState: 'unknown', binaryState: 'freshness-unknown', freshnessReason: 'No build provenance.', changedInputs: [] });
                return;
            }
            if (req.url === '/api/configure/status') {
                send(200, configureSnapshot());
                return;
            }
            if (plotfileAudit || runStart || prepareRun || openConfig || write || buildRequest || configureRequest || previewStart || inspectConfig || workflowStart) {
                if (write && (!reader.snapshot().host.capabilities.writeConfig || !reader.saveConfig || !reader.saveConfigAs)) {
                    send(403, { error: { code: 'write-failed', message: 'This host does not support configuration writes.' } });
                    return;
                }
                if (req.headers['content-type'] !== 'application/json') {
                    send(400, { error: { code: 'protocol-error', message: 'Expected application/json.' } });
                    return;
                }
                // The interactive JSON body gets 10 seconds and 1 MiB before decoding.
                // These are HTTP work bounds, independent of Core's scientific controls;
                // request failure never publishes a truncated configuration.
                const body = await new Promise<string>((resolve, reject) => { let size = 0; const chunks: Buffer[] = []; let failed = false; const timer = setTimeout(() => { failed = true; reject(new ConfigError('protocol-error', 'Request body timed out.')); req.resume(); }, 10000); req.on('data', (b: Buffer) => { if (failed)
                    return; size += b.length; if (size > 1024 * 1024) {
                    failed = true;
                    clearTimeout(timer);
                    reject(new ConfigError('payload-too-large', 'Request exceeds 1 MiB.'));
                    return;
                } chunks.push(b); }); req.on('end', () => { clearTimeout(timer); if (!failed) {
                    try {
                        resolve(new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks)));
                    }
                    catch {
                        reject(new ConfigError('protocol-error', 'Request must be valid UTF-8.'));
                    }
                } }); req.on('error', () => { clearTimeout(timer); reject(new ConfigError('protocol-error', 'Request body could not be read.')); }); });
                let data: unknown;
                try {
                    data = JSON.parse(body);
                }
                catch {
                    throw new ConfigError('protocol-error', 'Invalid JSON body.');
                }
                if (!data || typeof data !== 'object' || Array.isArray(data))
                    throw new ConfigError('protocol-error', 'Expected a configuration request.');
                const r = data as Record<string, unknown>;
                if (reader.runs?.isLaunching())
                    throw new BuildError('Run terminal handoff active; wait before other project operations.', 409);
                if (reader.runPreparation?.isActive())
                    throw new BuildError('Run preparation is active; wait before other project operations.', 409);
                if (reader.configure?.isActive())
                    throw new BuildError('Configure is active; wait before other project operations.', 409);
                if (plotfileAudit) {
                    const snapshot = reader.snapshot(), projectId = snapshot.session.projectId, root = snapshot.host.projectRoot;
                    const controller = new AbortController(), cancel = () => { if (!res.writableEnded)
                        controller.abort(); };
                    res.once('close', cancel);
                    try {
                        const result = await (volumeQuery
                            ? readProjectPlotfileVolume(root, projectId, data, controller.signal, reader.nativeTools?.())
                            : req.url === '/api/plotfile/audit-metadata'
                            ? readProjectPlotfileMetadata(root, projectId, data, controller.signal, reader.nativeTools?.())
                            : req.url === '/api/plotfile/audit-point' ? readProjectPlotfilePoint(root, projectId, data, controller.signal, reader.nativeTools?.()) : req.url === '/api/plotfile/audit-overview' ? readProjectPlotfileOverview(root, projectId, data, controller.signal, reader.nativeTools?.()) : readProjectPlotfileFieldSlice(root, projectId, data, controller.signal, reader.nativeTools?.()));
                        const current = reader.snapshot();
                        if (current.session.projectId !== projectId || current.host.projectRoot !== root)
                            throw new ConfigError('changed-externally', 'Project session changed during Plotfile audit.');
                        if (res.destroyed) return;
                        if ('volume' in result) {
                            const { volume, ...header } = result;
                            const packet = encodeVolume({ ...header, info: volume.info }, volume.values);
                            res.writeHead(200, { 'Content-Type': 'application/octet-stream',
                                'Content-Length': packet.length, 'Cache-Control': 'no-store',
                                'X-Content-Type-Options': 'nosniff' });
                            res.end(packet);
                        } else send(200, result, true);
                    }
                    catch (error) {
                        if (res.destroyed)
                            return;
                        if (error instanceof PlotfileReadError)
                            throw error;
                        if (error instanceof ConfigError)
                            throw error;
                        throw new ConfigError('read-error', (error instanceof Error ? error.message : 'Plotfile audit failed.').slice(0, 1024));
                    }
                    finally {
                        res.removeListener('close', cancel);
                    }
                    return;
                }
                if (openConfig) {
                    if (!reader.openConfig)
                        throw new ConfigError('read-error', 'Configuration selection is unavailable on this Host.');
                    if (Object.keys(r).length !== 2 || typeof r.projectId !== 'string' || typeof r.relativePath !== 'string')
                        throw new ConfigError('protocol-error', 'Open accepts only projectId and relativePath.');
                    if (reader.build?.isActive() || reader.preview?.isActive() || reader.workflow?.isActive())
                        throw new BuildError('Project operation active; cancel or wait.', 409);
                    send(200, await reader.openConfig(r as unknown as OpenConfigRequest));
                    return;
                }
                if (runStart) {
                    if (!reader.runs)
                        throw new BuildError('Run controller unavailable.', 404);
                    if (reader.build?.isActive() || reader.preview?.isActive() || reader.workflow?.isActive())
                        throw new BuildError('Project operation active; cancel or wait.', 409);
                    send(202, { protocolVersion: PROTOCOL_VERSION, ...await reader.runs.start(r as unknown as ConfirmRunRequest) });
                    return;
                }
                if (prepareRun) {
                    if (!reader.runPreparation)
                        throw new BuildError('No selected binary for run preparation.', 404);
                    if (reader.build?.isActive() || reader.preview?.isActive() || reader.workflow?.isActive())
                        throw new BuildError('Project operation active; cancel or wait.', 409);
                    send(200, { protocolVersion: PROTOCOL_VERSION, ...await reader.runPreparation.prepare(r as unknown as PrepareRunRequest) });
                    return;
                }
                if (workflowStart) {
                    if (!reader.workflow)
                        throw new BuildError('Workflow unavailable', 404);
                    send(202, await reader.workflow.start(r as unknown as WorkflowRequest));
                    return;
                }
                if (inspectConfig) {
                    if (!reader.configuration)
                        throw new BuildError('Configuration inspection unavailable', 404);
                    send(200, await reader.configuration.inspect(r as unknown as ConfigurationRequest));
                    return;
                }
                if (previewStart) {
                    if (!reader.preview)
                        throw new BuildError('Preview unavailable', 404);
                    send(202, await reader.preview.start(r as unknown as RealPreviewRequest));
                    return;
                }
                if (configureRequest) {
                    if (Object.keys(r).length !== 2 || typeof r.projectId !== 'string' || typeof r.profileId !== 'string')
                        throw new BuildError('Configure accepts only projectId and profileId.');
                    if (r.projectId !== reader.snapshot().session.projectId)
                        throw new BuildError('Project session changed.', 409);
                    if (!reader.configure)
                        throw new BuildError('No Host-owned Configure profile.', 404);
                    if (reader.build?.isActive() || reader.preview?.isActive() || reader.workflow?.isActive() || reader.configure.isActive())
                        throw new BuildError('Project operation active; cancel or wait.', 409);
                    if (!reader.configure.accepts(r.profileId))
                        throw new BuildError('Unknown Configure profile.');
                    // run claims its active slot synchronously; no browser argv or env is forwarded.
                    void reader.configure.run(r.projectId, r.profileId);
                    send(202, configureSnapshot());
                    return;
                }
                if (buildRequest) {
                    if (Object.keys(r).length !== 2 || typeof r.projectId !== 'string' || typeof r.profileId !== 'string')
                        throw new BuildError('Build accepts only projectId and profileId.');
                    if (!reader.build)
                        throw new BuildError('Build not configured.');
                    send(202, await reader.build.start(r.projectId, r.profileId));
                    return;
                }
                const save = req.url === '/api/config/save';
                const keys = save ? ['projectId', 'relativePath', 'expectedFingerprint', 'text'] : ['projectId', 'destinationRelativePath', 'text'];
                if (Object.keys(r).length !== keys.length || Object.keys(r).some(k => !keys.includes(k)) || typeof r.projectId !== 'string' || typeof r.text !== 'string' || typeof r[save ? 'relativePath' : 'destinationRelativePath'] !== 'string')
                    throw new ConfigError('protocol-error', 'Unexpected or missing configuration fields.');
                send(200, save ? await reader.saveConfig!(data as SaveConfigRequest) : await reader.saveConfigAs!(data as SaveConfigAsRequest));
                return;
            }
            if (req.url === '/api/config') {
                if (!reader.readConfig) {
                    send(404, { error: 'Config unavailable' });
                    return;
                }
                send(200, await reader.readConfig());
                return;
            }
            const project = refresh ? await reader.refresh() : reader.snapshot();
            const result = desktop?.allowBuild === false
                ? { ...project, host: { ...project.host, capabilities: { ...project.host.capabilities, build: false } } }
                : project;
            if (req.url === '/api/health')
                send(200, { protocolVersion: result.host.protocolVersion, status: 'ready', ...(desktop ? { projectId: result.session.projectId } : {}), ...(desktop && req.headers['x-arch-public-health'] !== '1' ? { desktopToken: desktop.token } : {}) });
            else if (desktop?.readOnly && req.url === '/api/project')
                send(200, { ...result, host: { ...result.host, capabilities: { readProject: true, writeConfig: false, build: false, preview: false, watchFiles: false } } });
            else if (req.url === '/api/host')
                send(200, result.host);
            else if (req.url === '/api/project/files')
                send(200, [result.session.caseSource, result.session.parameterFile, result.session.executable].filter(Boolean));
            else
                send(200, result);
        }
        catch (error) {
            if (error instanceof PlotfileReadError)
                send(error.code === 'BUSY' ? 409 : error.code === 'TIMEOUT' ? 504 : error.code === 'OUTPUT_LIMIT' ? 413 : error.code === 'CANCELLED' ? 499 : 422, { error: { code: error.code, message: error.message } });
            else if (error instanceof BuildError)
                send(error.status, { error: { code: 'build-error', message: error.message } });
            else if (error instanceof ConfigError)
                send(error.info.code === 'not-found' ? 404 : error.info.code === 'payload-too-large' ? 413 : ['changed-externally', 'destination-exists'].includes(error.info.code) ? 409 : error.info.code === 'permission-denied' ? 403 : 400, { error: error.info });
            else
                send(503, { error: 'Project refresh failed; previous session retained' });
        }
    });
}
export async function listenLocal(server: Server, port: number): Promise<void> {
    await new Promise<void>((resolve, reject) => { server.once('error', reject); server.listen(port, '127.0.0.1', () => { server.off('error', reject); resolve(); }); });
}

/** Close the transport immediately. Owned compilation drains and confirmed runs
 * keep their independent worker when either a desktop or SSH session ends. */
export async function closeDesktopHost(server: Server, reader: ProjectReader) {
    server.close();
    server.closeAllConnections();
    await Promise.all([reader.configure?.shutdown(), reader.preview?.shutdown()]);
    while (reader.build?.isActive()) await new Promise(resolve => setTimeout(resolve, 100));
}

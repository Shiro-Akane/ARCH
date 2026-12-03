/** Fixed SSH entry. The deployment supplies the site policy outside the checkout.
 * SSH stdin carries one bounded selection and remains open for the session lifetime.
 */
import {Duplex} from 'node:stream';
import type {Server} from 'node:http';
import {performServerHandshake,Http2ServerRequest,Http2ServerResponse} from 'node:http2';
import {readFile,realpath} from 'node:fs/promises';
import {hostname,userInfo} from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {validateSlurmProfile,type SlurmProfile} from './slurm.ts';
import type {SiteBuildTools} from './buildProfile.ts';
import {openDesktopProject} from './desktopProject.ts';
import {createHostServer,listenLocal,closeDesktopHost} from './server.ts';
import {allocationEndpoint,transientSlurmStep} from './sshAllocation.ts';
import {selectedPath} from './files.ts';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';

interface Policy {
  site: string;
  transport?: 'forward'|'stdio';
  user: string;
  node: string;
  allocation?: {variable: string; value: string};
  projects: Record<string, {root: string; builds: Record<string, string>;
    workbench?: {buildTools?: SiteBuildTools; slurm?: Omit<SlurmProfile,'site'|'user'>}}>;
}

function readBootstrap() {
  return new Promise<string>((resolve, reject) => {
    let bytes = Buffer.alloc(0);
    function read(chunk: Buffer) {
      if (bytes.length + chunk.length > 8192) {
        reject(new Error('SSH bootstrap exceeds its limit.'));
        return;
      }
      bytes = Buffer.concat([bytes, chunk]);
      const end = bytes.indexOf(10);
      if (end < 0) return;
      process.stdin.off('data', read);
      process.stdin.pause();
      if (end !== bytes.length - 1) {
        reject(new Error('Unexpected SSH bootstrap data.'));
        return;
      }
      resolve(bytes.subarray(0, end).toString('utf8'));
    }
    process.stdin.on('data', read);
    process.stdin.once('end', () => reject(new Error('SSH input closed.')));
  });
}

async function main() {
  if (process.platform !== 'linux' || Number(process.versions.node.split('.')[0]) < 24) {
    throw new Error('SSH Host requires Linux and Node 24+.');
  }
  const mode=process.argv[2];
  if (mode !== undefined) {
    if (process.argv.length !== 3 || !['--serve-allocation','--attach-allocation'].includes(mode)) throw new Error('Unknown SSH Host entry mode.');
    return allocationEndpoint(mode==='--serve-allocation'?'owner':'attach',fileURLToPath(import.meta.url));
  }
  const lifetime = new AbortController();
  const close = () => lifetime.abort();
  function stopInput() {
    close();
    process.stdin.destroy();
  }
  process.stdin.once('end', close);
  process.stdin.once('error', close);
  process.once('SIGTERM', stopInput);
  process.once('SIGHUP', stopInput);
  const req = JSON.parse(await readBootstrap());
  const transport=req.transport ?? 'forward';
  if (transport!=='forward' && transport!=='stdio') throw new Error('Unknown SSH Host transport.');
  const stdio=transport==='stdio';
  if (!stdio) {process.stdin.once('data', stopInput); process.stdin.resume();}
  if (req.protocol !== PROTOCOL_VERSION) throw new Error('Incompatible Studio SSH protocol.');
  if (typeof req.token !== 'string' || !/^[a-f0-9]{64}$/.test(req.token) ||
      (stdio ? req.port !== null : !Number.isInteger(req.port) || req.port < 1024 || req.port > 65535) ||
      typeof req.site !== 'string' || !req.site || typeof req.origin !== 'string' ||
      !/^http:\/\/127\.0\.0\.1:[1-9][0-9]{0,4}$/.test(req.origin)) {
    throw new Error('Invalid SSH bootstrap.');
  }
  const policyFile = process.env.ARCH_STUDIO_SSH_POLICY;
  if (!policyFile || !path.isAbsolute(policyFile)) throw new Error('The SSH entry needs an absolute site policy path.');
  const policy: Policy = JSON.parse(await readFile(policyFile, 'utf8'));
  if ((policy.transport ?? 'forward') !== transport) throw new Error('The site policy does not enable this SSH transport.');
  const user = userInfo().username, node = hostname(), allocation = policy.allocation;
  if (policy.site !== req.site || user !== policy.user || user !== req.user || node !== policy.node || node !== req.node ||
      (allocation && (!allocation.value || !allocation.variable || process.env[allocation.variable] !== allocation.value)) ||
      (allocation?.value ?? null) !== req.allocation) {
    throw new Error('SSH site, account, node or allocation mismatch.');
  }
  if (typeof req.project !== 'string' || !Object.hasOwn(policy.projects, req.project)) throw new Error('Project is not registered at this site.');
  const project = policy.projects[req.project];
  if (typeof req.build !== 'string' || !Object.hasOwn(project.builds, req.build)) throw new Error('Existing build is not registered at this site.');
  const access = req.access ?? 'read-only';
  if (access !== 'read-only' && access !== 'workbench') throw new Error('Unknown SSH access mode.');
  const workbench = access === 'workbench';
  if (workbench && (!project.workbench || typeof project.workbench !== 'object')) {
    throw new Error('This project permits read-only SSH access.');
  }
  const root = await realpath(project.root);
  if (root !== project.root) throw new Error('Site project must be a canonical absolute path.');
  const buildDir = selectedPath(project.builds[req.build]);
  if (lifetime.signal.aborted) return;
  if (req.config !== undefined && (!workbench || typeof req.config !== 'string' || !req.config.endsWith('.par'))) throw new Error('Select a project-relative workbench .par file.');
  const config = req.config === undefined ? undefined : selectedPath(req.config);
  const slurm = workbench && project.workbench?.slurm
    ? validateSlurmProfile({...project.workbench.slurm,site:policy.site,user}) : undefined;
  const execution = {site: policy.site, user, node, allocation: allocation?.value ?? null,
    allocationVariable: allocation?.variable, workerEntry: fileURLToPath(new URL('./arch-studio-run-worker.mjs', import.meta.url))};
  const opened = await openDesktopProject({cwd: root, project: root, buildDir, config}, {
    registeredRoot: true, registryOnly: !workbench,
    ...(workbench ? {runHooks: {allocation: execution,slurm}, siteBuildTools: project.workbench?.buildTools} : {}),
  });
  const {session} = opened.reader.snapshot();
  if (!session.executable?.exists) throw new Error('Registered compiled executable unavailable.');
  if (lifetime.signal.aborted) return;

  const runUnavailable = !slurm && transientSlurmStep(process.env)
    ? 'This SSH step ends at disconnect. Use the allocation-owned Host before confirming a run.' : undefined;
  const server = createHostServer(opened.reader, req.origin, {token: req.token, stdio, runUnavailable, readOnly: !workbench, allowBuild: !!project.workbench?.buildTools});
  if (!stdio) await listenLocal(server, req.port);
  function stopServer() {
    void closeDesktopHost(server, opened.reader).catch(error => {console.error(error.message); process.exitCode = 1;});
  }
  if (lifetime.signal.aborted) { stopServer(); return; }
  lifetime.signal.addEventListener('abort', stopServer, {once: true});
  console.log(JSON.stringify({kind: 'ssh-ready', protocol: PROTOCOL_VERSION, transport, port: req.port, token: req.token,
    site: policy.site, user, node, allocation: allocation?.value ?? null, project: req.project, build: req.build, buildDir, projectId: session.projectId, access, caseId: opened.caseId, root, queue:slurm?.partition}));
  if (stdio) {
    const channel = serveSshRequests(server, Duplex.from({readable:process.stdin,writable:process.stdout}));
    channel.on('error',stopInput);
    channel.once('close',stopInput);
    lifetime.signal.addEventListener('abort',()=>channel.destroy(),{once:true});
  }
}
/** Present one fixed Host to a multiplexed stdio session. Node handles framing,
 * backpressure and request cancellation; the existing Host receives each API call. */
export function serveSshRequests(server: Server, io: Duplex) {
  const channel = performServerHandshake(io, {
    settings: {maxConcurrentStreams:16, enablePush:false, maxHeaderListSize:16384},
  });
  channel.on('stream',(stream,headers,_flags,rawHeaders) => {
    stream.on('error',()=>{}); // A renderer can cancel an individual request.
    if (headers[':scheme'] !== 'http' || !['GET','POST'].includes(headers[':method']??'') ||
        !headers[':path']?.startsWith('/api/')) {
      stream.respond({':status':403});
      stream.end();
      return;
    }
    server.emit('request',new Http2ServerRequest(stream,headers,{},rawHeaders),new Http2ServerResponse(stream));
  });
  return channel;
}

if (process.argv[1] && await realpath(process.argv[1]) === fileURLToPath(import.meta.url)) void main().catch(error => {
  console.error(error instanceof Error ? error.message : 'SSH Host startup failed.');
  process.stdin.destroy();
  process.exitCode = 1;
});

/** Fixed SSH entry. The deployment supplies the site policy outside the checkout.
 * SSH stdin carries one bounded selection and remains open for the session lifetime.
 */
import {readFile,realpath} from 'node:fs/promises';
import {hostname,userInfo} from 'node:os';
import path from 'node:path';
import {openDesktopProject} from './desktopProject.ts';
import {createHostServer,listenLocal} from './server.ts';
import {selectedPath} from './files.ts';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';

interface Policy {
  site: string;
  user: string;
  node: string;
  allocation?: {variable: string; value: string};
  projects: Record<string, {root: string; builds: Record<string, string>}>;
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
  process.stdin.once('data', stopInput);
  if (req.protocol !== PROTOCOL_VERSION) throw new Error('Incompatible Studio SSH protocol.');
  if (typeof req.token !== 'string' || !/^[a-f0-9]{64}$/.test(req.token) ||
      !Number.isInteger(req.port) || req.port < 1024 || req.port > 65535 ||
      typeof req.site !== 'string' || !req.site || typeof req.origin !== 'string' ||
      !/^http:\/\/127\.0\.0\.1:[1-9][0-9]{0,4}$/.test(req.origin)) {
    throw new Error('Invalid SSH bootstrap.');
  }
  const policyFile = process.env.ARCH_STUDIO_SSH_POLICY;
  if (!policyFile || !path.isAbsolute(policyFile)) throw new Error('The SSH entry needs an absolute site policy path.');
  const policy: Policy = JSON.parse(await readFile(policyFile, 'utf8'));
  const user = userInfo().username, node = hostname(), allocation = policy.allocation;
  if (policy.site !== req.site || user !== policy.user || user !== req.user || node !== policy.node || node !== req.node ||
      (allocation && (!allocation.value || !allocation.variable || process.env[allocation.variable] !== allocation.value)) ||
      (allocation?.value ?? null) !== req.allocation) {
    throw new Error('SSH site, account, node or allocation mismatch.');
  }
  if (typeof req.project !== 'string' || !Object.hasOwn(policy.projects, req.project)) throw new Error('Project is not registered at this site.');
  const project = policy.projects[req.project];
  if (typeof req.build !== 'string' || !Object.hasOwn(project.builds, req.build)) throw new Error('Existing build is not registered at this site.');
  const root = await realpath(project.root);
  if (root !== project.root) throw new Error('Site project must be a canonical absolute path.');
  const buildDir = selectedPath(project.builds[req.build]);
  if (lifetime.signal.aborted) return;
  const opened = await openDesktopProject({cwd: root, project: root, buildDir}, {registryOnly: true});
  const {session} = opened.reader.snapshot();
  if (!session.executable?.exists) throw new Error('Registered compiled executable unavailable.');
  if (lifetime.signal.aborted) return;

  const server = createHostServer(opened.reader, req.origin, {token: req.token, readOnly: true});
  await listenLocal(server, req.port);
  function stopServer() {
    server.close();
    server.closeAllConnections();
  }
  if (lifetime.signal.aborted) { stopServer(); return; }
  lifetime.signal.addEventListener('abort', stopServer, {once: true});
  console.log(JSON.stringify({kind: 'ssh-ready', protocol: PROTOCOL_VERSION, port: req.port, token: req.token,
    site: policy.site, user, node, allocation: allocation?.value ?? null, project: req.project, build: req.build, buildDir, projectId: session.projectId}));
}
void main().catch(error => {
  console.error(error instanceof Error ? error.message : 'SSH Host startup failed.');
  process.stdin.destroy();
  process.exitCode = 1;
});

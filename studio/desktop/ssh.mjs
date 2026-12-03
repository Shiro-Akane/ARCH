/** Electron owns one system SSH child. Site aliases, account and node come
 * from the operator's desktop settings. The renderer supplies selection IDs.
 */
import {spawn} from 'node:child_process';
import {randomBytes,randomInt} from 'node:crypto';
import {readFile} from 'node:fs/promises';
import {request} from 'node:http';
import {createServer} from 'node:net';
import {once} from 'node:events';
import path from 'node:path';

const label = /^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/;
const protocol = '1.3';


/** Read exactly the first bounded readiness frame before publishing any route. */
async function readReady(child, bootstrap, diagnostic) {
  const frame = Promise.withResolvers();
  let line = '';
  function fail(error) {
    frame.reject(new Error('SSH connection or remote entry failed. ' + (diagnostic() || error?.message || '')));
  }
  function read(chunk) {
    line += chunk.toString();
    if (line.length > 8192) {
      frame.reject(new Error('SSH readiness exceeds its limit.'));
      return;
    }
    const end = line.indexOf('\n');
    if (end < 0) return;
    try {
      frame.resolve(JSON.parse(line.slice(0, end)));
    } catch {
      frame.reject(new Error('Invalid SSH Host readiness.'));
    }
  }
  child.once('error', fail);
  child.once('close', fail);
  child.stdout.on('data', read);
  const timer = setTimeout(() => frame.reject(new Error('SSH Host readiness timed out.')), 30000);
  try {
    child.stdin.write(JSON.stringify(bootstrap) + '\n');
    return await frame.promise;
  } finally {
    clearTimeout(timer);
    child.off('error', fail);
    child.off('close', fail);
    child.stdout.off('data', read);
  }
}

function readHealth(port, headers, diagnostic) {
  return new Promise((resolve, reject) => {
    const req = request({hostname: '127.0.0.1', port, path: '/api/health', headers, signal: AbortSignal.timeout(5000)}, res => {
      let body = '';
      res.on('data', chunk => {
        body += chunk;
        if (body.length > 4096) req.destroy(new Error('SSH health response exceeds its limit.'));
      });
      res.on('error', reject);
      res.on('end', () => {
        try {
          if (res.statusCode !== 200) throw new Error('SSH Host rejected health or protocol.');
          resolve(JSON.parse(body));
        } catch (error) {
          reject(error);
        }
      });
    });
    req.on('error', error => reject(new Error('SSH forwarding or health unavailable. ' + error.message + ' ' + diagnostic())));
    req.end();
  });
}

export async function connectSsh(selection, {sitesFile, origin, signal, onDisconnect = () => {}, sshConfig}) {
  const {site, project, build} = selection;
  if (![site, project, build].every(value => typeof value === 'string' && label.test(value))) {
    throw new Error('Choose a registered site, project and build.');
  }
  const sites = JSON.parse(await readFile(sitesFile, 'utf8'));
  const entry = Object.hasOwn(sites, site) ? sites[site] : null;
  if (!entry || !label.test(entry.host ?? '') || !entry.user || !entry.node ||
      !Object.hasOwn(entry.projects, project) || !Array.isArray(entry.projects[project]) || !entry.projects[project].includes(build)) {
    throw new Error('Unknown SSH site, project or existing build in desktop settings.');
  }

  // OpenSSH binds the local port itself. If another owner wins the race,
  // ExitOnForwardFailure aborts this session before Main publishes it.
  const probe = createServer();
  probe.listen(0, '127.0.0.1');
  await once(probe, 'listening');
  const localPort = probe.address().port;
  await new Promise(resolve => probe.close(resolve));
  let remotePort;
  do { remotePort = randomInt(49152, 65536); } while (remotePort === localPort);
  const token = randomBytes(32).toString('hex');
  const bootstrap = {site, project, build, user: entry.user, node: entry.node, allocation: entry.allocation ?? null,
    origin, port: remotePort, protocol, token};

  signal?.throwIfAborted();
  const program = process.platform === 'win32' ? path.join(process.env.SystemRoot, 'System32', 'OpenSSH', 'ssh.exe') : '/usr/bin/ssh';
  const args = [...(sshConfig ? ['-F', sshConfig] : []), '-T', '-x', '-a',
    '-o', 'StrictHostKeyChecking=yes', '-o', 'BatchMode=yes', '-o', 'ConnectionAttempts=1', '-o', 'ConnectTimeout=10',
    '-o', 'ExitOnForwardFailure=yes', '-o', 'ControlMaster=no', '-o', 'ControlPath=none', '-o', 'ForkAfterAuthentication=no',
    '-o', 'StdinNull=no', '-o', 'ServerAliveInterval=10', '-o', 'ServerAliveCountMax=2',
    '-L', '127.0.0.1:' + localPort + ':127.0.0.1:' + remotePort, '--', entry.host, '~/.local/bin/arch-studio-ssh-host'];
  const child = spawn(program, args, {shell: false, windowsHide: true, stdio: ['pipe', 'pipe', 'pipe']});
  let diagnostic = '', published = false, alive = true, stopping = false;
  child.stderr.on('data', chunk => { diagnostic = (diagnostic + chunk).replaceAll(token, '[private]').slice(-2048); });
  child.stdin.on('error', () => {}); // The child exit reports a closed bootstrap pipe.
  child.on('error', error => { diagnostic = error.message; });
  const stop = () => {
    if (stopping || !alive) return;
    stopping = true;
    child.stdin.end();
    child.kill();
  };
  const closed = new Promise(resolve => child.once('close', () => {
    alive = false;
    signal?.removeEventListener('abort', stop);
    if (published) onDisconnect();
    resolve();
  }));
  signal?.addEventListener('abort', stop, {once: true});
  try {
    const diagnostics = () => diagnostic.trim();
    const hello = await readReady(child, bootstrap, diagnostics);
    const identity = ['site', 'project', 'build', 'user', 'node', 'allocation', 'port', 'protocol', 'token'];
    if (hello?.kind !== 'ssh-ready' || !identity.every(key => hello[key] === bootstrap[key]) ||
        typeof hello.buildDir !== 'string' || !/^[a-f0-9-]{36}$/.test(hello.projectId)) {
      throw new Error('Incompatible SSH Host readiness or session identity.');
    }
    const headers = {host: '127.0.0.1:' + remotePort, origin, 'x-arch-studio': '1', 'x-arch-protocol': protocol, 'x-arch-desktop-token': token};
    const health = await readHealth(localPort, headers, diagnostics);
    if (!alive || health.status !== 'ready' || health.protocolVersion !== protocol ||
        health.desktopToken !== token || health.projectId !== hello.projectId) {
      throw new Error('SSH health or session identity mismatch.');
    }
    signal?.throwIfAborted();
    published = true;
    return {port: localPort, authorityPort: remotePort, token, projectId: hello.projectId, buildDir: hello.buildDir,
      get connected() { return alive; },
      async close() { published = false; stop(); await closed; }};
  } catch (error) {
    stop();
    await closed;
    throw error;
  }
}

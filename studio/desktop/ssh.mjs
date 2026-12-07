/** Electron owns one system SSH child. Site aliases, account and node come
 * from the operator's desktop settings. The renderer supplies selection IDs.
 */
import {spawn} from 'node:child_process';
import {randomBytes,randomInt} from 'node:crypto';
import {readFile} from 'node:fs/promises';
import {request} from 'node:http';
import {connect as connectHttp2} from 'node:http2';
import {Duplex} from 'node:stream';
import {createServer} from 'node:net';
import {once} from 'node:events';
import path from 'node:path';

const label = /^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$/;
const protocol = '1.3';

/** Read exactly the first bounded readiness frame before publishing any route. */
async function readReady(child, bootstrap, diagnostic) {
  const frame = Promise.withResolvers();
  let line = Buffer.alloc(0);
  function fail(error) {
    frame.reject(new Error('SSH connection or remote entry failed. ' + (diagnostic() || error?.message || '')));
  }
  function read() {
    let chunk;
    while ((chunk = child.stdout.read()) !== null) {
      const end = chunk.indexOf(10);
      const bytes = end < 0 ? chunk : chunk.subarray(0, end);
      if (line.length + bytes.length > 8192) {
        frame.reject(new Error('SSH readiness exceeds its limit.'));
        return;
      }
      line = Buffer.concat([line, bytes]);
      if (end < 0) continue;
      child.stdout.off('readable', read);
      if (end + 1 < chunk.length) child.stdout.unshift(chunk.subarray(end + 1));
      try {
        frame.resolve(JSON.parse(line.toString('utf8')));
      } catch {
        frame.reject(new Error('Invalid SSH Host readiness.'));
      }
      return;
    }
  }
  child.once('error', fail);
  child.once('close', fail);
  child.stdout.on('readable', read);
  const timer = setTimeout(() => frame.reject(new Error('SSH Host readiness timed out.')), 30000);
  try {
    child.stdin.write(JSON.stringify(bootstrap) + '\n');
    return await frame.promise;
  } finally {
    clearTimeout(timer);
    child.off('error', fail);
    child.off('close', fail);
    child.stdout.off('readable', read);
  }
}

function readHealth(send, headers, diagnostic) {
  return new Promise((resolve, reject) => {
    const req = send('GET', '/api/health', headers, (res, status) => {
      let body = '';
      res.on('data', chunk => {
        body += chunk;
        if (body.length > 4096) req.destroy(new Error('SSH health response exceeds its limit.'));
      });
      res.on('error', reject);
      res.on('end', () => {
        try {
          if (status !== 200) throw new Error('SSH Host rejected health or protocol.');
          resolve(JSON.parse(body));
        } catch (error) {
          reject(error);
        }
      });
    });
    const timer = setTimeout(() => req.destroy(new Error('Health check timed out.')), 5000);
    req.once('close', () => {
      clearTimeout(timer);
      reject(new Error('SSH Host closed before the health response completed.'));
    });
    req.on('error', error => reject(new Error('SSH forwarding or health unavailable. ' + error.message + ' ' + diagnostic())));
    req.end();
  });
}

export async function connectSsh(selection, {sitesFile, origin, signal, onDisconnect = () => {}, sshConfig}) {
  const {site, project, build, access = 'read-only', config} = selection;
  if (!['read-only','workbench'].includes(access) ||
      (config !== undefined && (access !== 'workbench' || typeof config !== 'string' || config.length > 2048))) {
    throw new Error('Invalid remote workbench selection.');
  }
  if (![site, project, build].every(value => typeof value === 'string' && label.test(value))) {
    throw new Error('Choose a registered site, project and build.');
  }
  const sites = JSON.parse(await readFile(sitesFile, 'utf8'));
  const entry = Object.hasOwn(sites, site) ? sites[site] : null;
  if (!entry || !label.test(entry.host ?? '') || !entry.user || !entry.node ||
      !Object.hasOwn(entry.projects, project) || !Array.isArray(entry.projects[project]) || !entry.projects[project].includes(build)) {
    throw new Error('Unknown SSH site, project or existing build in desktop settings.');
  }

  const transport = entry.transport ?? 'forward';
  if (transport !== 'forward' && transport !== 'stdio') throw new Error('Unknown SSH transport in site settings.');
  let localPort, remotePort = null;
  if (transport === 'forward') {
    const probe = createServer();
    probe.listen(0, '127.0.0.1');
    await once(probe, 'listening');
    localPort = probe.address().port;
    await new Promise(resolve => probe.close(resolve));
    do { remotePort = randomInt(49152,65536); } while (remotePort === localPort);
  }
  const token = randomBytes(32).toString('hex');
  const bootstrap = {site, project, build, access, ...(config ? {config} : {}), user: entry.user, node: entry.node, allocation: entry.allocation ?? null,
    origin, transport, port: remotePort, protocol, token};

  signal?.throwIfAborted();
  const program = process.platform === 'win32' ? path.join(process.env.SystemRoot, 'System32', 'OpenSSH', 'ssh.exe') : '/usr/bin/ssh';
  const args = [...(sshConfig ? ['-F', sshConfig] : []), '-T', '-x', '-a',
    '-o', 'StrictHostKeyChecking=yes', '-o', 'BatchMode=yes', '-o', 'ConnectionAttempts=1', '-o', 'ConnectTimeout=10',
    '-o', 'ExitOnForwardFailure=yes', '-o', 'ControlMaster=no', '-o', 'ControlPath=none', '-o', 'ForkAfterAuthentication=no',
    '-o', 'StdinNull=no', '-o', 'ServerAliveInterval=10', '-o', 'ServerAliveCountMax=2',
    ...(transport==='stdio' ? ['-o','ClearAllForwardings=yes'] : ['-L','127.0.0.1:'+localPort+':127.0.0.1:'+remotePort]), '--', entry.host, '~/.local/bin/arch-studio-ssh-host'];
  const child = spawn(program, args, {shell: false, windowsHide: true, stdio: ['pipe', 'pipe', 'pipe']});
  let http2;
  let diagnostic = '', published = false, alive = true, stopping = false;
  child.stderr.on('data', chunk => { diagnostic = (diagnostic + chunk).replaceAll(token, '[private]').slice(-2048); });
  child.stdin.on('error', () => {}); // The child exit reports a closed bootstrap pipe.
  child.on('error', error => { diagnostic = error.message; });
  const stop = () => {
    if (stopping || !alive) return;
    stopping = true;
    http2?.destroy();
    child.stdin.end();
    child.kill();
  };
  const closed = new Promise(resolve => child.once('close', () => {
    alive = false;
    http2?.destroy();
    signal?.removeEventListener('abort', stop);
    if (published) onDisconnect();
    resolve();
  }));
  signal?.addEventListener('abort', stop, {once: true});
  try {
    const diagnostics = () => diagnostic.trim();
    const hello = await readReady(child, bootstrap, diagnostics);
    if (hello?.kind==='ssh-error' && typeof hello.message==='string') {
      throw new Error('SSH Host rejected the session. '+hello.message.replaceAll(token,'[private]').slice(0,1024));
    }
    const identity = ['site', 'project', 'build', 'user', 'node', 'allocation', 'port', 'protocol', 'token'];
    if ((hello?.transport ?? 'forward')!==transport || (hello?.access ?? 'read-only') !== access ||
        (access === 'workbench' && (typeof hello.root !== 'string' || !hello.root.startsWith('/') || typeof hello.caseId !== 'string')) ||
        hello?.kind !== 'ssh-ready' || !identity.every(key => hello[key] === bootstrap[key]) ||
        typeof hello.buildDir !== 'string' || !/^[a-f0-9-]{36}$/.test(hello.projectId)) {
      throw new Error('Incompatible SSH Host readiness or session identity.');
    }
    const authority = transport === 'stdio' ? 'studio-ssh' : '127.0.0.1:'+remotePort;
    let send;
    if (transport === 'stdio') {
      // One authenticated command serves Studio API streams. No destination
      // address or executable is carried in an application request.
      http2 = connectHttp2('http://studio-ssh', {
        createConnection: () => Duplex.from({readable:child.stdout, writable:child.stdin}),
      });
      http2.on('error', error => { diagnostic = error.message; stop(); });
      http2.once('close', stop);
      send = (method, route, headers, receive) => {
        const allowed = {};
        for (const key of ['origin','content-type','content-length','x-arch-studio','x-arch-protocol','x-arch-desktop-token','x-arch-public-health']) {
          if (headers[key] !== undefined) allowed[key] = headers[key];
        }
        const stream = http2.request({...allowed, ':authority':authority, ':method':method, ':path':route}, {endStream:false});
        stream.once('response', fields => {
          const {':status':status, ...responseHeaders} = fields;
          receive(stream, status, responseHeaders);
        });
        return stream;
      };
    } else {
      send = (method, route, headers, receive) => request({hostname:'127.0.0.1',port:localPort,method,path:route,headers},
        res=>receive(res,res.statusCode,res.headers));
    }
    const headers = {host:authority,origin,'x-arch-studio':'1','x-arch-protocol':protocol,'x-arch-desktop-token':token};
    const health = await readHealth(send, headers, diagnostics);
    if (!alive || stopping || health.status !== 'ready' || health.protocolVersion !== protocol ||
        health.desktopToken !== token || health.projectId !== hello.projectId) {
      throw new Error('SSH health or session identity mismatch.');
    }
    signal?.throwIfAborted();
    published = true;
    return {access,send,authority,root: hello.root, queue: typeof hello.queue==='string'?hello.queue:undefined, caseId: hello.caseId, port: localPort, authorityPort: remotePort, token, projectId: hello.projectId, buildDir: hello.buildDir,
      get connected() { return alive; },
      async close() { published = false; stop(); await closed; }};
  } catch (error) {
    stop();
    await closed;
    throw error;
  }
}

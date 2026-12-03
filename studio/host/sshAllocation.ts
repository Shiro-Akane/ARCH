/** Keep the SSH Host in the allocation that owns its Run workers. A short SSH
 * step attaches its byte streams to the fixed Host through a private local socket.
 */
import {spawn} from 'node:child_process';
import {createHash} from 'node:crypto';
import {chmod,lstat,readFile,realpath} from 'node:fs/promises';
import {createConnection,createServer} from 'node:net';
import {hostname,userInfo} from 'node:os';
import path from 'node:path';
import {once} from 'node:events';

export function transientSlurmStep(env: NodeJS.ProcessEnv) {
  const step = env.SLURM_STEP_ID ?? env.SLURM_STEPID;
  return Boolean(env.SLURM_JOB_ID && step && step !== 'batch');
}

async function allocationSocket() {
  const directory = process.env.ARCH_STUDIO_SSH_SOCKET_DIR;
  if (!directory || !path.isAbsolute(directory) || await realpath(directory) !== directory) {
    throw new Error('Set a canonical allocation-private socket directory on the compute node.');
  }
  const owner = process.getuid!();
  const info = await lstat(directory);
  if (!info.isDirectory() || info.uid !== owner || (info.mode & 0o777) !== 0o700) {
    throw new Error('The allocation socket directory must belong to the current user and have mode 0700.');
  }
  const policyFile = process.env.ARCH_STUDIO_SSH_POLICY;
  if (!policyFile || !path.isAbsolute(policyFile)) throw new Error('An absolute SSH site policy is required.');
  const policy = JSON.parse(await readFile(policyFile,'utf8'));
  const allocation = policy.allocation;
  if (policy.transport !== 'stdio' || !policy.site || policy.user !== userInfo().username ||
      policy.node !== hostname() || !allocation?.variable || !allocation.value ||
      process.env[allocation.variable] !== allocation.value) {
    throw new Error('The SSH site, account, node and live allocation must match the socket owner.');
  }
  const identity = [policy.site,policy.user,policy.node,allocation.variable,allocation.value];
  const key = createHash('sha256').update(JSON.stringify(identity)).digest('hex').slice(0,24);
  const socketPath = path.join(directory,'studio-'+key+'.sock');
  if (Buffer.byteLength(socketPath) > 107) throw new Error('Choose a shorter local allocation socket directory.');
  return socketPath;
}

export async function allocationEndpoint(mode: 'owner'|'attach', hostEntry: string) {
  if (process.platform !== 'linux') throw new Error('The SSH allocation endpoint requires Linux.');
  const socketPath = await allocationSocket();
  if (mode === 'attach') {
    const file = await lstat(socketPath);
    if (!file.isSocket() || file.uid !== process.getuid!() || (file.mode & 0o077) !== 0) {
      throw new Error('Allocation Host socket identity or permissions changed.');
    }
    const socket = createConnection(socketPath);
    await once(socket,'connect');
    socket.on('error',error=>{console.error(error.message);process.exitCode=1;});
    process.stdin.on('error',()=>socket.destroy());
    process.stdout.on('error',()=>socket.destroy());
    process.stdin.pipe(socket);
    socket.pipe(process.stdout,{end:false});
    socket.once('close',()=>process.stdin.destroy());
    return;
  }
  if (transientSlurmStep(process.env)) throw new Error('Start the allocation owner from the batch script, before any transient srun step.');
  // Run workers inherit this batch's cgroup, even when their SSH session closes.
  process.umask(0o077);
  const clients = new Set<import('node:net').Socket>();
  const server = createServer({allowHalfOpen:true}, socket=>{
    clients.add(socket);
    const host = spawn(process.execPath,[hostEntry],{stdio:['pipe','pipe','pipe']});
    let started = false, diagnostic = '';
    host.stdout.once('data',()=>{started=true;});
    host.stderr.on('data',chunk=>{
      diagnostic=(diagnostic+chunk).slice(-1024);
      process.stderr.write(chunk);
    });
    host.stdin.on('error',()=>socket.destroy());
    host.on('error',()=>socket.destroy());
    socket.on('error',()=>host.stdin.end());
    socket.on('close',()=>{clients.delete(socket);host.stdin.end();host.stdout.resume();});
    host.once('close',()=>{
      if (!socket.destroyed && !started) {
        socket.end(JSON.stringify({kind:'ssh-error',message:diagnostic.trim() || 'Allocation Host stopped before readiness.'})+'\n');
      } else socket.end();
    });
    socket.pipe(host.stdin);
    host.stdout.pipe(socket,{end:false});
  });
  server.maxConnections=8;
  server.listen(socketPath);
  try {
    await once(server,'listening');
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code === 'EADDRINUSE') {
      throw new Error('Allocation socket address already in use (EADDRINUSE). Attach to the live owner, or use a fresh private directory after a crash.',{cause:error});
    }
    throw error;
  }
  try {
    await chmod(socketPath,0o600);
  } catch (error) {
    server.close();
    throw error;
  }
  function close() {
    server.close(); // net removes only the socket bound by this server.
    for (const socket of clients) socket.destroy();
  }
  process.once('SIGTERM',close);
  process.once('SIGINT',close);
  console.log('Allocation Host ready.');
}

/** Packaged desktop entrypoint. Only Electron main supplies this launch envelope. */
import {createHostServer,listenLocal,closeDesktopHost} from './server.ts';
import {openDesktopProject} from './desktopProject.ts';
import {parseWindowsTools} from './windows-tools.mjs';
import type {NativeWindowsTools} from './windows-tools.mjs';
import {parseLinuxTools} from './linux-tools.mjs';
import type {NativeLinuxTools} from './linux-tools.mjs';
async function main(){
const launch=JSON.parse(Buffer.from(process.argv[2]??'', 'base64url').toString('utf8')) as {project?:string;cwd:string;source?:string;config?:string;binary?:string;caseId?:string;buildDir?:string;origin:string;token:string;windowsTools?:NativeWindowsTools;linuxTools?:NativeLinuxTools};
if(!/^[a-f0-9]{64}$/.test(launch.token))throw new Error('Invalid desktop ownership token.');
const windowsTools=launch.windowsTools===undefined?undefined:parseWindowsTools(JSON.stringify(launch.windowsTools));
const linuxTools=launch.linuxTools===undefined?undefined:parseLinuxTools(JSON.stringify(launch.linuxTools));
if(windowsTools&&process.platform!=='win32')throw new Error('Native Windows Host tools required.');
if(linuxTools&&process.platform!=='linux')throw new Error('Native Linux Host tools required.');
if(process.platform==='win32'&&!windowsTools)throw new Error('Trusted Windows desktop tools are required.');
const {root,reader,caseId,config,selectedSource}=await openDesktopProject(launch,{windowsTools,linuxTools});
const server=createHostServer(reader,launch.origin,{token:launch.token});
await listenLocal(server,0);
const port=(server.address() as {port:number}).port;
console.log(JSON.stringify({kind:'desktop-ready',port,pid:process.pid,project:root,caseId,config,selectedSource,token:launch.token}));
let closing: Promise<void>|undefined;
const close = () => closing ??= closeDesktopHost(server, reader);
process.stdin.resume();process.stdin.on('end',()=>void close());
process.stdin.on('data',()=>void close());
for(const signal of ['SIGINT','SIGTERM'] as const)process.on(signal,()=>void close());

}
void main().catch(error=>{console.error(error instanceof Error?error.message:'Desktop Host startup failed.');process.exitCode=1;});

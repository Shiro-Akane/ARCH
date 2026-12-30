/**
 * Own the Electron window, launch selection and managed loopback Host.
 * Resolve the native or explicitly selected WSL project/runtime, authenticate the preload/Host bootstrap and
 * serve built renderer assets. Closing the window cancels owned Preview/Configure
 * and closes Host; Build drains and confirmed terminal runs retain their separate
 * supervisor. Renderer code receives bounded capabilities through preload.
 */
const {app,BrowserWindow,ipcMain,dialog}=require('electron');
const {spawn,execFile}=require('node:child_process');
const {createServer,request:httpRequest}=require('node:http');
const {readFile,stat,mkdir,appendFile}=require('node:fs/promises');
const path=require('node:path');
const {randomBytes}=require('node:crypto');
let win,assets,origin,owned,ready,distro,linuxUser,dirty=false,closing=false;
let remote,remoteOpening,launching=false,workbenchSite;
const root=__dirname;
const linux=process.platform==='linux';
let nativeWindows=process.platform==='win32';
const hostPath=()=>nativeWindows?path.win32:path.posix;
const contentRoot=app.isPackaged?root:path.dirname(root);
const singleInstance=app.requestSingleInstanceLock();
function liveWindow(candidate=win){return candidate&&typeof candidate.isDestroyed==='function'&&!candidate.isDestroyed()?candidate:undefined;}
app.on('second-instance',()=>{const current=liveWindow();if(current){if(current.isMinimized())current.restore();current.focus();void dialog.showMessageBox(current,{message:'ARCH Studio is already open.',detail:'Close the current project window before launching another project.'});}});
const log=async(message)=>{await mkdir(app.getPath('userData'),{recursive:true});await appendFile(path.join(app.getPath('userData'),'desktop.log'),new Date().toISOString()+' '+message+'\n');};
function exec(program,args){return new Promise((resolve,reject)=>execFile(program,args,{windowsHide:true,encoding:'utf8',timeout:15000,maxBuffer:1024*1024},(e,out,err)=>e?reject(new Error(err.trim()||e.message)):resolve(out.trim())));}
async function wsl(args){if(linux)return exec(args[0],args.slice(1));try{return await exec('wsl.exe',[...(distro?['-d',distro]:[]),...(linuxUser?['-u',linuxUser]:[]),'--exec',...args]);}catch(error){throw new Error('WSL environment '+(distro??'(default distribution)')+' could not complete this operation. Check WSL installation, selected distribution and project path, then retry. '+error.message,{cause:error});}}
async function mapPath(value){
 if(linux){if(typeof value!=='string'||value.includes('\0'))throw new Error('Invalid Linux path.');return path.resolve(value);}
 const {windowsAssociation}=await import('./arguments.mjs');const a=windowsAssociation(value,distro);
 if(nativeWindows){if(a.linux||!a.windows||!/^[A-Za-z]:[\\/]/.test(a.windows))throw new Error('Choose an absolute local Windows path.');return a.windows;}
 if(a.distro)distro=a.distro;return a.linux??wsl(['/usr/bin/wslpath','-u',a.windows]);
}
async function stopHost(){
 if(remoteOpening){
  const pending=remoteOpening;
  pending.controller.abort();
  const session=await pending.done.catch(()=>undefined);
  await session?.close();
 }
 if(remote){const session=remote;remote=undefined;await session.close();}
 if(!owned)return;const child=owned;
 await log('shutdown requested owned Host transport PID '+child.pid);
 child.stdin.end();
 if(child.exitCode!==null||child.signalCode!==null){owned=null;ready=null;return;}
 await new Promise(resolve=>child.once('close',resolve));
 await log('owned Host exited; transport PID '+child.pid);
 owned=null;ready=null;
}
async function launch(options){
 if(launching||remote||owned||closing)throw new Error('Close the current project before opening another.');
 launching=true;
 try{
  if(!options?.site)return await launchLocal(options);
  if(Object.keys(options).some(key=>!['site','project','build','access','config'].includes(key)))throw new Error('Invalid SSH selection.');
  const {connectSsh}=await import('./ssh.mjs');
  const controller=new AbortController();
  const done=connectSsh(options,{origin,signal:controller.signal,sshConfig:process.env.ARCH_STUDIO_SSH_CONFIG,sitesFile:process.env.ARCH_STUDIO_SSH_SITES||path.join(app.getPath('userData'),'ssh-sites.json'),
   onDisconnect:()=>{remote=undefined;liveWindow()?.webContents.send('desktop:ssh-lost');}});
  remoteOpening={controller,done};
  try{
   const session=await done;
   if(!session.connected||closing||controller.signal.aborted){await session.close();throw new Error('SSH connection closed.');}
   remote=session;
   if(session.access==='workbench'){
    workbenchSite=options.site;
    try {
     await createWindow({endpoint:origin,project:session.root,caseId:session.caseId,sshSite:options.site,queue:session.queue,sessionId:session.projectId},'/index.html');
    } catch(error) {workbenchSite=undefined;remote=undefined;await session.close();throw error;}
   }
   return {projectId:session.projectId,buildDir:session.buildDir};
  }finally{remoteOpening=undefined;}
 }finally{launching=false;}
}
async function launchLocal(options){
 if(owned)throw new Error('An owned project is already open. Close this window before changing project.');
 const allowed=['project','binary','case','config','source','distro','cwd','build-dir'];
 if(!options||Object.keys(options).some(k=>!allowed.includes(k))||Object.values(options).some(v=>typeof v!=='string'||v.includes('\0')))throw new Error('Invalid desktop launch options.');
 distro=options.distro||undefined;linuxUser=undefined;
 const {hostEnvironment}=await import('./arguments.mjs');
 nativeWindows=hostEnvironment(options,process.platform)==='win32';
 const paths=hostPath();
 const inheritedCwd=options.cwd||process.cwd(),selection=options.project||options.source;
 const localSelection=nativeWindows&&/^[A-Za-z]:[\\/]/.test(selection??'');
 const launchCwd=localSelection&&!/^[A-Za-z]:[\\/]/.test(inheritedCwd)?options.project||path.win32.dirname(selection):inheritedCwd;
 const cwd=await mapPath(launchCwd);
 const project=options.project?await mapPath(options.project):undefined;
 const source=options.source ? (/^(?:[A-Za-z]:|\\\\|\/)/.test(options.source)?await mapPath(options.source):paths.resolve(cwd,options.source)) : undefined;
 if(!nativeWindows){const owner=await wsl(['/usr/bin/stat','-c','%U',project??source??cwd]);
  if(!/^[a-z_][a-z0-9_-]*[$]?$/.test(owner))throw new Error('Cannot resolve Linux project owner. Choose a Linux ARCH project.');linuxUser=owner;}
 const values={cwd,project};
 for(const key of ['binary','config','source'])if(options[key])values[key]=/^(?:[A-Za-z]:|\\\\|\/)/.test(options[key])?await mapPath(options[key]):paths.resolve(project??cwd,options[key]);
 let runtime,windowsTools,linuxTools,environment;
 if(nativeWindows){
  const {selectWindowsNode}=await import('./node-runtime.mjs');
  const {loadWindowsToolsFromEnvironment,windowsHostEnvironment}=await import(app.isPackaged?'./host/windows-tools.mjs':'../host/windows-tools.mjs');
  windowsTools=await loadWindowsToolsFromEnvironment();
  runtime=await selectWindowsNode({explicit:process.env.ARCH_STUDIO_NODE,bundled:app.isPackaged?path.join(contentRoot,'runtime','node.exe'):undefined,searchPath:process.env.PATH,probe:candidate=>exec(candidate,['--print','JSON.stringify({node:process.versions.node,electron:process.versions.electron,platform:process.platform,arch:process.arch})'])});
  environment=windowsHostEnvironment(windowsTools);
 }else{
  const home=await wsl(['/usr/bin/printenv','HOME']);
  if(linux){
   const {selectLinuxNode}=await import('./node-runtime.mjs');
   const {loadLinuxToolsFromEnvironment}=await import(app.isPackaged?'./host/linux-tools.mjs':'../host/linux-tools.mjs');
   linuxTools=await loadLinuxToolsFromEnvironment();
   runtime=await selectLinuxNode({explicit:process.env.ARCH_STUDIO_NODE,bundled:app.isPackaged?path.join(contentRoot,'runtime','node'):undefined,searchPath:process.env.PATH,home,probe:candidate=>exec(candidate,['--version'])});
  }
  else {for(const candidate of [home+'/.local/opt/node-studio/bin/node','/usr/bin/node']){try{const version=await wsl([candidate,'--version']);if(Number(version.match(/^v(\d+)/)?.[1])>=24){runtime=candidate;break;}}catch{/* next explicit prerequisite candidate */}}}
 }
 if(!runtime)throw new Error('Linux Node 24+ missing in the selected environment. Install a supported Node runtime, then reopen ARCH Studio.');
 const entry=await mapPath(path.join(contentRoot,'host','desktop.ts'));
 const token=randomBytes(32).toString('hex');
 const payload=Buffer.from(JSON.stringify({...values,caseId:options.case,buildDir:options['build-dir']?(/^(?:[A-Za-z]:|\\\\|\/)/.test(options['build-dir'])?await mapPath(options['build-dir']):paths.resolve(project??cwd,options['build-dir'])):undefined,origin,token,...(windowsTools?{windowsTools}:{}),...(linuxTools?{linuxTools}:{})})).toString('base64url');
 const direct=linux||nativeWindows;
 const child=spawn(direct?runtime:'wsl.exe',direct?[entry,payload]:[...(distro?['-d',distro]:[]),...(linuxUser?['-u',linuxUser]:[]),'--exec',runtime,entry,payload],{windowsHide:true,shell:false,detached:false,...(environment?{env:environment}:{}),stdio:['pipe','pipe','pipe']});owned=child;
 let errors='';child.stderr.on('data',b=>{errors=(errors+b.toString()).slice(-16000);});child.stdin.on('error',()=>{});
 try{
  ready=await new Promise((resolve,reject)=>{
   let text='';const timer=setTimeout(()=>reject(new Error('Local Host startup timed out. '+errors)),nativeWindows?90000:25000);
   const fail=()=>{clearTimeout(timer);reject(new Error('Local Host failed: '+errors));};
   child.once('error',fail);child.once('close',fail);
   child.stdout.on('data',b=>{text+=b.toString();if(text.length>65536){clearTimeout(timer);reject(new Error('Host readiness output exceeded limit.'));return;}const end=text.indexOf('\n');if(end<0)return;try{const value=JSON.parse(text.slice(0,end));if(value.kind!=='desktop-ready'||value.token!==token||!Number.isInteger(value.port)||value.port<1||value.port>65535)throw new Error('Invalid Host readiness identity.');clearTimeout(timer);resolve(value);}catch(e){clearTimeout(timer);reject(e);}});
  });
  let connected=false,lastError='';
  for(let attempt=0;attempt<30;attempt++){
   try{const health=await fetch('http://127.0.0.1:'+ready.port+'/api/health',{headers:{Origin:origin,'X-ARCH-Studio':'1','X-ARCH-Protocol':'1.3','X-ARCH-Desktop-Token':token},signal:AbortSignal.timeout(1000)});
    if(!health.ok||(await health.json()).desktopToken!==token)throw new Error('Port belongs to an unverified service.');
    connected=true;break;
   }catch(e){lastError=e.message+' '+(e.cause?.code??'');await new Promise(r=>setTimeout(r,300));}
  }
  if(!connected)throw new Error('Owned Local Host connection unavailable: '+lastError+'. No unrelated service was adopted.');
  await log('ready '+JSON.stringify({transportPid:child.pid,hostPid:ready.pid,port:ready.port,project:ready.project,caseId:ready.caseId,hostPlatform:nativeWindows?'win32':linux?'linux':'wsl',distro,linuxUser}));
  await createWindow({endpoint:origin,caseId:ready.caseId,project:ready.project,selectedSource:ready.selectedSource},'/index.html');
 }catch(e){await stopHost();throw e;}
}
async function createWindow(bootstrap,page){
 const old=win;
 const title=bootstrap.sshSite?'ARCH Studio — '+bootstrap.sshSite+' · '+path.posix.basename(bootstrap.project):bootstrap.project?'ARCH Studio — '+hostPath().basename(bootstrap.project):'ARCH Studio — Open project';
 win=new BrowserWindow({width:1440,height:940,minWidth:1000,minHeight:640,title:'ARCH Studio',show:false,webPreferences:{preload:path.join(root,'preload.cjs'),contextIsolation:true,nodeIntegration:false,sandbox:true,additionalArguments:['--arch-bootstrap='+JSON.stringify({...bootstrap,platform:process.platform,nativeHost:!bootstrap.sshSite&&(linux||nativeWindows)})]}});
 const created=win;
 created.on('page-title-updated',event=>event.preventDefault());
 created.setTitle(title);
 created.webContents.setWindowOpenHandler(()=>({action:'deny'}));
 created.webContents.on('will-navigate',(event,url)=>{if(new URL(url).origin!==origin)event.preventDefault();});
 created.on('close',event=>{if(closing)return;event.preventDefault();void shutdown();});
 await created.loadURL(origin+page);
 const current=liveWindow(created);
 if(current){current.setTitle(title);current.show();}
 await log('window ready '+JSON.stringify({page,electron:process.versions.electron,platform:process.platform,visible:!!current?.isVisible()}));
 if(old&&!old.isDestroyed())old.destroy();
}
async function closeOwned({window,isDirty,stopHost,closeAssets,quit,showMessageBox,log,setClosing}){
 const live=()=>liveWindow(window());
 if(isDirty()){const current=live();if(current){const choice=await showMessageBox(current,{type:'warning',buttons:['Keep editing','Discard unsaved copy and close'],defaultId:0,cancelId:0,message:'The Working Copy has unsaved changes.'});if(live()&&choice.response===0)return;}}
 setClosing(true);
 const current=live();if(current)current.setTitle('ARCH Studio — shutting down Host (waiting for active Build if needed)');
 try{let failure;try{await stopHost();}catch(error){failure=error;}try{await closeAssets();}catch(error){failure??=error;}if(failure)throw failure;await log('desktop clean shutdown');const final=live();if(final)final.destroy();quit();}
 catch(error){setClosing(false);await log('shutdown failed: '+error.message);const failed=live();const options={type:'error',message:failed?'Shutdown failed; window kept open.':'Shutdown failed; application could not close cleanly.',detail:error.message};if(failed)await showMessageBox(failed,options);else await showMessageBox(undefined,options);}
}
async function shutdown(){
 if(closing)return;
 await closeOwned({window:()=>win,isDirty:()=>dirty,stopHost,closeAssets:async()=>{const {closeAssets:close}=await import('./close-assets.mjs');await close(assets);},quit:()=>app.quit(),showMessageBox:(target,options)=>target?dialog.showMessageBox(target,options):dialog.showMessageBox(options),log:message=>log(message).catch(error=>console.error(error)),setClosing:value=>{closing=value;}});
}
function senderAllowed(event){if(!liveWindow()||event.sender!==win.webContents||new URL(event.senderFrame.url).origin!==origin)throw new Error('Unexpected desktop sender.');}
app.whenReady().then(async()=>{
 if(!singleInstance){closing=true;app.quit();return;}
 assets=createServer(async(req,res)=>{
  try{
   if(req.headers.host!==new URL(origin).host){res.writeHead(403).end();return;}
   const pathname=new URL(req.url,origin).pathname;
   if(pathname.startsWith('/api/')){
    const session=remote??ready;
    if(!session||(remote?req.headers['x-arch-session']!==remote.projectId:req.headers['x-arch-session']!==undefined)||req.headers['x-arch-studio']!=='1'||req.headers['x-arch-protocol']!=='1.3'||(req.headers.origin&&req.headers.origin!==origin)){res.writeHead(403).end();return;}
    const headers={...req.headers,host:session.authority??'127.0.0.1:'+session.port,origin,'x-arch-desktop-token':session.token,'x-arch-public-health':'1'};
    const receive=(body,status,fields)=>{
     if(session!==remote&&session!==ready){body.destroy();res.writeHead(503).end();return;}
     res.writeHead(status??502,fields);body.on('error',()=>res.destroy());body.pipe(res);
    };
    const upstream=remote?session.send(req.method,req.url,headers,receive):
     httpRequest({hostname:'127.0.0.1',port:session.port,path:req.url,method:req.method,headers},r=>receive(r,r.statusCode,r.headers));
    res.once('close',()=>{if(!res.writableEnded)upstream.destroy();});
    upstream.on('error',()=>{if(!res.headersSent)res.writeHead(502);res.end('Owned Host unavailable');});req.pipe(upstream);return;
   }
   const native=['/launcher.html','/launcher.js','/launcher.css'];
   const assetsDir=!app.isPackaged&&process.env.ARCH_STUDIO_ASSETS_DIR?path.resolve(process.env.ARCH_STUDIO_ASSETS_DIR):path.join(contentRoot,'dist');
   const base=native.includes(pathname)?root:assetsDir;
   const target=path.resolve(base,'.'+decodeURIComponent(pathname==='/'?'/index.html':pathname));
   if(!target.startsWith(base+path.sep)||!(await stat(target)).isFile()){res.writeHead(404).end();return;}
   const mime={'.html':'text/html','.js':'text/javascript','.css':'text/css','.wasm':'application/wasm','.json':'application/json','.svg':'image/svg+xml'};
   res.writeHead(200,{'Content-Type':mime[path.extname(target)]??'application/octet-stream','X-Content-Type-Options':'nosniff','Cache-Control':'no-store','Content-Security-Policy':"default-src 'self'; script-src 'self' 'unsafe-eval' 'wasm-unsafe-eval'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; worker-src 'self' blob:; connect-src 'self'; object-src 'none'; base-uri 'self'; frame-ancestors 'none'"});res.end(await readFile(target));
  }catch{res.writeHead(404).end();}
 });
 await new Promise((resolve,reject)=>{assets.once('error',reject);assets.listen(0,'127.0.0.1',resolve);});origin='http://127.0.0.1:'+assets.address().port;
 ipcMain.handle('desktop:open-path',async event=>{
  senderAllowed(event);if(!ready)throw new Error('No managed project.');
  if(!linux&&!nativeWindows)throw new Error('Open a configuration through the selected WSL project.');
  const d=await dialog.showOpenDialog(win,{title:'Open project configuration',defaultPath:ready.project,properties:['openFile'],filters:[{name:'ARCH configuration',extensions:['par']}]});
  if(d.canceled)return null;
  const selected=d.filePaths[0];if(typeof selected!=='string')throw new Error('No configuration selected.');
  const {configurationRelativePath}=await import('./arguments.mjs');
  return configurationRelativePath(ready.project,selected,nativeWindows?'win32':'linux');
 });
 ipcMain.handle('desktop:pick-project',async event=>{senderAllowed(event);const d=await dialog.showOpenDialog(win,{title:'Choose managed ARCH project',properties:['openDirectory']});return d.canceled?null:d.filePaths[0];});
 ipcMain.handle('desktop:launch',async(event,options)=>{senderAllowed(event);try{return await launch(options)??{};}catch(e){return {error:e.message};}});
 ipcMain.handle('desktop:ssh-close',async event=>{
  senderAllowed(event);
  if(workbenchSite&&dirty){
   const answer=await dialog.showMessageBox(win,{type:'warning',buttons:['Keep editing','Discard and disconnect'],defaultId:0,cancelId:0,message:'The remote Working Copy has unsaved changes.'});
   if(answer.response!==1)return;
  }
  if(remote){const session=remote;remote=undefined;await session.close();}
  if(workbenchSite){workbenchSite=undefined;dirty=false;await createWindow({},'/launcher.html');}
 });
 ipcMain.handle('desktop:save-path',async(event,name)=>{senderAllowed(event);if(!ready||typeof name!=='string')throw new Error('No managed project.');const distribution=linux||nativeWindows?'':distro||await exec('wsl.exe',['--exec','/usr/bin/printenv','WSL_DISTRO_NAME']);const rootWin=linux||nativeWindows?ready.project:'\\\\wsl.localhost\\'+distribution+ready.project.replaceAll('/','\\');const parent=liveWindow();if(!parent)throw new Error('Window closed.');const d=await dialog.showSaveDialog(parent,{title:'Save new project configuration',defaultPath:path.join(rootWin,path.basename(name)),filters:[{name:'ARCH configuration',extensions:['par']}]});if(d.canceled||!d.filePath)return null;const mapped=await mapPath(d.filePath);const {configurationRelativePath}=await import('./arguments.mjs');return configurationRelativePath(ready.project,mapped,nativeWindows?'win32':'linux');});
 ipcMain.on('desktop:dirty',(event,value)=>{senderAllowed(event);dirty=value===true;});
 const {parseLaunchArgs}=await import('./arguments.mjs');
 try{const entryIndex=process.argv.findIndex((value,index)=>index>0&&path.resolve(value)===__filename);
  const args=app.isPackaged?process.argv.slice(1):process.argv.slice(entryIndex>=1?entryIndex+1:2);
  if(args.length===0)await createWindow({},'/launcher.html');
  else await launch(parseLaunchArgs(args,process.cwd()));}
 catch(e){await log('launch failed: '+e.message);await createWindow({error:e.message},'/launcher.html');}
}).catch(async e=>{await log(e.message);app.quit();});
app.on('window-all-closed',()=>{if(!closing)void shutdown();});
app.on('before-quit',event=>{if(!closing){event.preventDefault();void shutdown();}});
module.exports={closeOwned};

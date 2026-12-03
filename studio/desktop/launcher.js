/**
 * Collect the desktop's project/source/build selection in the launcher form.
 * Submit only the declared launch envelope through the preload bridge. Host checks
 * canonical paths, build freshness and model identity before Core use.
 */
const api=window.archDesktop;
if(api.platform==='linux')document.getElementById('distro-field').hidden=true;
document.getElementById('pick').onclick=async()=>{
 try{const p=await api.pickProject();if(p)document.getElementById('project').value=p;}
 catch(e){document.getElementById('status').textContent=e.message;}
};
document.getElementById('launch').onclick=async()=>{
 const status=document.getElementById('status'),button=document.getElementById('launch');
 status.textContent='Preparing managed Local Host…';button.disabled=true;
 try{
  const options={};
  for(const key of ['project','config','binary','case','source','distro','build-dir']){
   if(key==='distro'&&api.platform==='linux')continue;
   const value=document.getElementById(key).value;
   if(value)options[key]=value;
  }
  const result=await api.launch(options);
  if(result.error)status.textContent=result.error;
 }catch(e){status.textContent=e.message;}
 finally{button.disabled=false;}
};
if(api.error)document.getElementById('status').textContent=api.error;

const sshForm=document.getElementById('ssh-form'),disconnect=document.getElementById('ssh-close');
const sshStatus=document.getElementById('ssh-status'),details=document.getElementById('ssh-details');
let connectionAttempt=0;
function clearRemote(message){
 connectionAttempt++;details.textContent='';sshStatus.textContent=message;
 sshForm.hidden=false;disconnect.hidden=true;document.getElementById('ssh-connect').disabled=false;document.getElementById('ssh-workbench').disabled=false;
}
api.onSshLost(()=>clearRemote('SSH connection lost. Reconnect to inspect the build again.'));
disconnect.onclick=async()=>{await api.closeSsh();clearRemote('Disconnected.');};
sshForm.onsubmit=async event=>{
 event.preventDefault();
 const attempt=++connectionAttempt;
 const selection=Object.fromEntries(['site','project','build'].map(key=>[key,document.getElementById('ssh-'+key).value.trim()]));
 const workbench=event.submitter?.id==='ssh-workbench';
 if(workbench){
  selection.access='workbench';
  const config=document.getElementById('ssh-config').value.trim();
  if(config)selection.config=config;
 }
 document.getElementById('ssh-workbench').disabled=true;
 document.getElementById('ssh-connect').disabled=true;sshStatus.textContent='Opening the selected SSH build…';
 try{
  const session=await api.launch(selection);
  if(attempt!==connectionAttempt)return;
  if(session.error)throw new Error(session.error);
  if(workbench)return;
  const headers={'X-ARCH-Studio':'1','X-ARCH-Protocol':'1.3','X-ARCH-Session':session.projectId};
  async function read(route){
   const res=await fetch('/api/'+route,{headers});if(!res.ok)throw new Error('Could not read '+route+' ('+res.status+').');return res.json();
  }
  const [project,build,registry]=await Promise.all(['project','build/profile','cases'].map(read));
  if(attempt!==connectionAttempt)return;
  if(project.session.projectId!==session.projectId||build.projectId!==session.projectId||registry.projectId!==session.projectId||
     project.session.executable.sha256!==registry.binarySha256)throw new Error('Remote build identity changed. Reconnect to inspect it again.');
  details.textContent=[project.host.projectRoot,session.buildDir,project.session.executable.relativePath,
   'SHA-256 '+registry.binarySha256,'Cases: '+registry.cases.map(c=>c.caseId).join(', ')].join('\n');
  sshStatus.textContent='Connected to '+selection.site+' (read-only).';sshForm.hidden=true;disconnect.hidden=false;
 }catch(e){if(attempt===connectionAttempt){await api.closeSsh();clearRemote(e.message);}}
};

/**
 * Build a confirmation-bound Run/Restart proposal from saved inputs and Core inspection.
 * Check binary/configuration/checkpoint identity and output paths before handing
 * the proposal to RunController. Preparation never launches evolution and cannot
 * replace the user's explicit confirmation of the compiled version.
 */
import {canonicalOutputDirectory} from './runOutput.ts';
import type {RunOutputDirectory} from './runOutput.ts';
import {checkpointFilesystemIdentity} from './runCheckpoint.ts';
import {execFile} from 'node:child_process';
import {linuxCoreEnvironment,captureOwned} from './hostProcess.ts';
import type {WindowsHostTools} from './hostProcess.ts';
import {randomUUID} from 'node:crypto';
import {checkedPath,fingerprint} from './files.ts';
import {sameFingerprint} from './config.ts';
import {BuildError} from './buildRunner.ts';
import {pathPreflight} from './pathPreflight.ts';
import {validateRegistry} from '../src/host/workflowValidation.ts';
import {validateConfigurationSchema,validateConfigurationInspection} from '../src/host/configurationValidation.ts';
import {validateExecutionPreflight} from '../src/host/RunAdapter.ts';
import type {ConfigReadResponse,FileFingerprint} from '../src/host/contracts.ts';
import type {ConfigurationSchema} from '../src/host/configurationContracts.ts';
import type {PrepareRunRequest,ConfirmRunRequest,RunPreparation,ExecutionPreflight} from '../src/host/runContracts.ts';
export type {PrepareRunRequest,ConfirmRunRequest,RunPreparation} from '../src/host/runContracts.ts';
export function validateRunConfirmation(request:ConfirmRunRequest,projectId:string) {
  const keys=['projectId','planId','confirmation'];
  if(!request||Object.keys(request).length!==keys.length||Object.keys(request).some(k=>!keys.includes(k))||
   request.projectId!==projectId||typeof request.planId!=='string'||!/^([a-f0-9]{8}-)([a-f0-9]{4}-){3}[a-f0-9]{12}$/.test(request.planId)||request.confirmation!=='run-saved-input-with-compiled-binary')
   throw new BuildError('Explicit saved-input/compiled-binary confirmation required.');
}
async function resolveOutputs(plan:Pick<RunPreparation,'pathChecks'|'inspection'>):Promise<RunOutputDirectory[]>{
 return Promise.all(plan.pathChecks.filter(check=>check.role==='output-directory'&&check.resolvedPath&&check.status==='ok'&&
  plan.inspection.parameters.find(p=>p.key===check.key)?.applicability.state!=='not-applicable').map(async check=>
   ({path:check.resolvedPath!,canonicalPath:await canonicalOutputDirectory(check.resolvedPath!)})));
}
/** Saved-input and backend preflight on the selected binary, independent of Preview freshness. */
export class RunPreparationRunner {
 assertCase?:(caseId:string)=>Promise<void>;
 private active=false;
 private prepared?:{plan:RunPreparation;schema:ConfigurationSchema;checkpointIdentity?:string;outputDirectories:RunOutputDirectory[]};
 readonly root:string;readonly projectId:string;readonly binaryRelativePath:string;
 private config:()=>Promise<ConfigReadResponse>;
 private windowsTools?:WindowsHostTools;
 constructor(root:string,projectId:string,binaryRelativePath:string,config:()=>Promise<ConfigReadResponse>,windowsTools?:WindowsHostTools){
  this.root=root;this.projectId=projectId;this.binaryRelativePath=binaryRelativePath;this.config=config;this.windowsTools=windowsTools;
 }
 isActive(){return this.active;}
 private async binary():Promise<FileFingerprint>{
  const f=await fingerprint(this.root,this.binaryRelativePath,'executable');
  if(!f.exists||f.error||!f.sha256||f.size===undefined||!f.modifiedTime)throw new BuildError('Selected executable unavailable.',409);
  return {sha256:f.sha256,size:f.size,modifiedTime:f.modifiedTime};
 }
 private async query(args:string[],text=''):Promise<unknown>{
  const executable=await checkedPath(this.root,this.binaryRelativePath);
  if(process.platform==='win32')return this.queryWindows(executable,args,text);
  if(process.platform!=='linux')throw new BuildError('Unsupported Core run preflight platform.',502);
  return new Promise((resolve,reject)=>{
   const child=execFile(executable,args,{cwd:this.root,shell:false,encoding:'utf8',timeout:10000,maxBuffer:8*1024*1024,
    env:linuxCoreEnvironment()},(error,stdout)=>{
     if(error&&error.code!==3&&error.code!==7){reject(new BuildError('Core run preflight failed or exceeded its bounds.',502));return;}
     try{resolve(JSON.parse(stdout));}catch{reject(new BuildError('Malformed Core run preflight response.',502));}
    });
   child.stdin?.on('error',()=>undefined);child.stdin?.end(text);
  });
 }
 private async queryWindows(executable:string,args:string[],text:string):Promise<unknown>{
  try{
   const result=await captureOwned(executable,args,text,this.root,this.windowsTools);
   if(![0,3,7].includes(result.code??-1))throw new Error('Core command failed.');
   return JSON.parse(result.stdout);
  }catch{throw new BuildError('Core run preflight failed or exceeded its bounds.',502);}
 }

 private async checkExecution(caseId:string,saved:ConfigReadResponse):Promise<ExecutionPreflight>{
  const requestId=randomUUID(),executable=await checkedPath(this.root,this.binaryRelativePath);
  const result=await captureOwned(executable,['--check-run',caseId,'--config-stdin','--request-id',requestId],saved.text,this.root,this.windowsTools,{purpose:'execution-preflight'});
  if(![0,3].includes(result.code??-1))throw new BuildError('Core execution preflight failed. Rebuild the selected Core with --check-run support and check its runtime libraries.',502);
  let value:unknown;
  try{value=JSON.parse(result.stdout);}catch{throw new BuildError('Malformed Core execution preflight response.',502);}
  const checked=validateExecutionPreflight(value,{caseId,requestId,configRevision:saved.fingerprint.sha256});
  if((result.code===0)!==(checked.status==='ok'))throw new BuildError('Core execution preflight exit status contradicts its response.',502);
  return checked;
 }

 async prepare(request:PrepareRunRequest):Promise<RunPreparation>{
  const keys=['projectId','caseId','configRevision','mode'];
  if(!request||Object.keys(request).length!==keys.length||Object.keys(request).some(k=>!keys.includes(k))||
   request.projectId!==this.projectId||typeof request.caseId!=='string'||!request.caseId||request.caseId.length>128||
   !['run','restart'].includes(request.mode)||typeof request.configRevision!=='string'||!/^[a-f0-9]{64}$/.test(request.configRevision))
   throw new BuildError('Invalid run preparation request.');
  if(this.active)throw new BuildError('Run preparation already active.',409);
  this.active=true;this.prepared=undefined;
  try{
   await this.assertCase?.(request.caseId);
   const saved=await this.config();
   if(saved.projectId!==this.projectId||saved.fingerprint.sha256!==request.configRevision)
    throw new BuildError('Save the exact Working Copy before preparing Run/Restart.',409);
   const binary=await this.binary();
   const registry=validateRegistry(await this.query(['--list-cases']));
   if(!registry.some(c=>c.caseId===request.caseId))throw new BuildError('Case is not registered in the selected binary.');
   const schema=validateConfigurationSchema(await this.query(['--config-schema']));
   const requestId=randomUUID();
   const inspection=validateConfigurationInspection(await this.query(['--inspect-config',request.caseId,'--config-stdin','--request-id',requestId],saved.text),
    {caseId:request.caseId,configRevision:request.configRevision,requestId});
   const allPaths=await pathPreflight(schema,inspection,this.root);
   const pathChecks=allPaths.filter(check=>inspection.parameters.find(p=>p.key===check.key)?.applicability.state!=='not-applicable');
   const issues:string[]=[];
   for(const d of inspection.diagnostics)
    if(d.severity==='error'&&d.parameterKey==='hydro_model')issues.push(d.message);
   if(inspection.status!=='ok'||inspection.completeness.state!=='complete'||inspection.diagnostics.some(d=>d.severity==='error')||Object.values(inspection.coverage).some(v=>!v))
    issues.push('Core declared configuration checks are incomplete or invalid.');
   for(const check of pathChecks){
    const parameter=inspection.parameters.find(p=>p.key===check.key);
    if(check.status==='error'||check.status==='unable-to-check'||(check.status==='not-set'&&parameter?.requirement.required===true))
     issues.push(check.key+': '+check.message);
   }
   const value=(key:string)=>inspection.parameters.find(p=>p.key===key)?.resolvedValue;
   const restart=value('restart');
   if(typeof restart!=='boolean')issues.push('Core did not resolve the restart mode.');
   else if(restart!==(request.mode==='restart'))issues.push(request.mode==='run'?'Saved configuration requests Restart; select Restart explicitly.':'Restart requires restart=true in the explicitly saved configuration.');
   const checkpointPath=request.mode==='restart'?pathChecks.find(p=>p.key==='restart_file')?.resolvedPath??null:null;
   if(request.mode==='restart'&&!checkpointPath)issues.push('Restart checkpoint path is unavailable.');
   const backend=issues.length?null:await this.checkExecution(request.caseId,saved);
   if(backend?.data&&backend.data.hydroModel!==inspection.parameters.find(p=>p.key==='hydro_model')?.resolvedValue)
    throw new BuildError('The hydrodynamic model changed during preparation. Check the selected binary and prepare again.',409);
   if(backend?.status==='error')for(const diagnostic of backend.diagnostics)
    if(diagnostic.severity==='error'){
     // RunControls presents these as text. A build option never authorizes a build.
     const hint=diagnostic.remediation;
     const option=hint ? '-D'+hint.option+'='+hint.value : '';
     const key=diagnostic.parameterKey ? diagnostic.parameterKey+': ' : '';
     issues.push(key+diagnostic.message+(option&&!diagnostic.message.includes(option)?' CMake option: '+option:''));
    }
   const latest=await this.config();
   if(latest.relativePath!==saved.relativePath||!sameFingerprint(latest.fingerprint,saved.fingerprint)||!sameFingerprint(await this.binary(),binary))
    throw new BuildError('Configuration or executable changed during run preparation.',409);
   const plan:RunPreparation={planId:randomUUID(),projectId:this.projectId,caseId:request.caseId,mode:request.mode,createdAt:new Date().toISOString(),
    binary:{relativePath:this.binaryRelativePath,fingerprint:binary,sourceClaim:'compiled-version-only'},
    config:{relativePath:saved.relativePath,fingerprint:saved.fingerprint},inspection,pathChecks,issues,backend,
    canConfirm:issues.length===0,simulationReadiness:'core-startup-pending',checkpointPath,
    pendingChecks:['Core repeats Setup and backend checks at launch','Initial mesh and runtime allocation',
     ...(request.mode==='restart'?['Core checkpoint identity/layout and continuation compatibility']:[])]};
   const checkpointIdentity=checkpointPath&&plan.canConfirm?await checkpointFilesystemIdentity(checkpointPath):undefined;
   const outputDirectories=plan.canConfirm?await resolveOutputs(plan):[];
   this.prepared={plan:structuredClone(plan),schema,checkpointIdentity,outputDirectories};
   return plan;
  }finally{this.active=false;}
 }
 async consume(request:ConfirmRunRequest){
  validateRunConfirmation(request,this.projectId);
  if(this.active)throw new BuildError('Run preparation already active.',409);
  const prepared=this.prepared;
  if(!prepared||prepared.plan.planId!==request.planId||!prepared.plan.canConfirm||
   Date.now()-Date.parse(prepared.plan.createdAt)>5*60*1000)throw new BuildError('Run plan unavailable, invalid or expired; prepare again.',409);
  this.prepared=undefined;this.active=true;
  try{
   const plan=prepared.plan;await this.assertCase?.(plan.caseId);const saved=await this.config();
   if(saved.projectId!==this.projectId||saved.relativePath!==plan.config.relativePath||
    !sameFingerprint(saved.fingerprint,plan.config.fingerprint)||!sameFingerprint(await this.binary(),plan.binary.fingerprint))
    throw new BuildError('Saved input or binary changed after preparation; prepare again.',409);
   const checks=await pathPreflight(prepared.schema,plan.inspection,this.root);
   for(const check of checks){
    const p=plan.inspection.parameters.find(p=>p.key===check.key);
    if(p?.applicability.state==='not-applicable')continue;
    if(check.status==='error'||check.status==='unable-to-check'||(check.status==='not-set'&&p?.requirement.required===true))
     throw new BuildError('Resource preflight changed: '+check.key+': '+check.message,409);
   }
   if(plan.checkpointPath){
    let identity:string|undefined;
    try{identity=await checkpointFilesystemIdentity(plan.checkpointPath);}catch{/* reject disappeared/unreadable checkpoint */}
    if(!prepared.checkpointIdentity||identity!==prepared.checkpointIdentity)
     throw new BuildError('Restart checkpoint changed after preparation; prepare again.',409);
   }
   const backend=await this.checkExecution(plan.caseId,saved);
   if(backend.status!=='ok'||JSON.stringify(backend.data)!==JSON.stringify(plan.backend?.data))
    throw new BuildError('Execution backend availability changed or the hydrodynamic model changed. Prepare Run again to review the selection.',409);
   if(!sameFingerprint((await this.config()).fingerprint,plan.config.fingerprint)||!sameFingerprint(await this.binary(),plan.binary.fingerprint))
    throw new BuildError('Saved input or binary changed during execution preflight; prepare again.',409);
   const outputDirectories=await resolveOutputs({...plan,pathChecks:checks});
   if(JSON.stringify(outputDirectories)!==JSON.stringify(prepared.outputDirectories))
    throw new BuildError('Output directory changed after preparation; prepare again.',409);
   return {plan:structuredClone(plan),configText:saved.text,outputDirectories,
    checkpoint:plan.checkpointPath?{path:plan.checkpointPath,filesystemIdentity:prepared.checkpointIdentity!}:undefined};
  }finally{this.active=false;}
 }
}

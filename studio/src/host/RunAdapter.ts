/**
 * Validate prepared/confirmed Run and Restart messages and persisted run state.
 * Check project, input, executable and operation association on fixed Host routes.
 * Host retains launch/Stop authority; client records cannot prove a process is live.
 */
import type {FileFingerprint} from './contracts.ts';
import {PROTOCOL_VERSION} from './contracts.ts';
import {record} from './previewValidation.ts';
import {validateConfigurationInspection} from './configurationValidation.ts';
import type {SchedulerObservation,PrepareRunRequest,RunPreparation,RunState,RunAcceptance,ExecutionPreflight} from './runContracts.ts';
const uuid=(v:unknown)=>typeof v==='string'&&/^[a-f0-9]{8}-[a-f0-9-]{27}$/.test(v);
const text=(v:unknown)=>typeof v==='string'&&v.length>0;
const fingerprint=(v:unknown):v is FileFingerprint=>record(v)&&typeof v.sha256==='string'&&/^[a-f0-9]{64}$/.test(v.sha256)&&Number.isSafeInteger(v.size)&&Number(v.size)>=0&&typeof v.modifiedTime==='string'&&Number.isFinite(Date.parse(v.modifiedTime));
function scope(v:unknown,projectId:string){if(!record(v)||v.protocolVersion!==PROTOCOL_VERSION||v.projectId!==projectId)throw new Error('Stale or incompatible Run response.');}
// Compile options are display hints. They never authorize a build.
function validBuildHint(code:unknown,hint:unknown){
 if(hint===undefined)return true;
 if(!record(hint)||hint.value!=='ON'||Object.keys(hint).some(key=>key!=='option'&&key!=='value'))return false;
 return (code==='CUDA_NOT_BUILT'&&hint.option==='ARCH_ENABLE_CUDA')||
  (code==='SRHD_CUDA_NOT_BUILT'&&hint.option==='ARCH_ENABLE_SRHD_CUDA')||
  (code==='KLU_NOT_BUILT'&&hint.option==='ARCH_ENABLE_KLU')||
  (code==='CUDSS_NOT_BUILT'&&hint.option==='ARCH_ENABLE_CUDSS');
}
const oneOf=(v:unknown,choices:readonly string[])=>typeof v==='string'&&choices.includes(v);
export function validateExecutionPreflight(v:unknown,expected:{caseId:string;configRevision:string;requestId:string}):ExecutionPreflight{
 if(!record(v)||v.schemaVersion!=='1.0'||v.version!=='1'||v.kind!=='execution-preflight'||!oneOf(v.status,['ok','error'])||
  !record(v.identity)||v.identity.caseId!==expected.caseId||v.identity.configRevision!==expected.configRevision||v.identity.requestId!==expected.requestId||
  !record(v.execution)||v.execution.meshConstruction!=='not_executed'||v.execution.timeStepping!=='not_executed'||
  !Array.isArray(v.diagnostics)||v.diagnostics.length>128||v.diagnostics.some(d=>!record(d)||!oneOf(d.severity,['info','warning','error'])||
   (d.parameterKey!=null&&typeof d.parameterKey!=='string')||(d.remediation!==undefined&&d.severity!=='error')||!validBuildHint(d.code,d.remediation)||
   !text(d.code)||String(d.code).length>256||typeof d.message!=='string'||d.message.length>65536))
  throw new Error('Core execution preflight does not match the saved input.');
 if(v.status==='error'){
  if(v.data!==null||!v.diagnostics.some(d=>record(d)&&d.severity==='error'))throw new Error('Invalid execution preflight failure.');
 }else{
  const d=v.data;
  if(!record(d)||(d.hydroModel!==undefined&&d.hydroModel!=='newtonian'&&d.hydroModel!=='srhd')||
   (d.hydroModel==='srhd'&&!oneOf(d.linearSolver,['none','denselu']))||
   (d.diffusionIntegrator!==undefined&&!oneOf(d.diffusionIntegrator,d.hydroModel==='srhd'?['none','sr_heat_rk2']:['none','rkl1','rkl2']))||
   (d.diffusionIntegrator==='sr_heat_rk2'
    ? typeof d.heatRelaxationSeconds!=='number'||!Number.isFinite(d.heatRelaxationSeconds)||d.heatRelaxationSeconds<=0
    : d.heatRelaxationSeconds!==undefined)||
   !oneOf(d.requestedBackend,['cpu','cuda','auto'])||!oneOf(d.resolvedBackend,['cpu','cuda'])||
   !oneOf(d.linearSolver,['none','denselu','sparseklu','cudss'])||typeof d.fallbackReason!=='string'||d.fallbackReason.length>65536||
   v.diagnostics.some(x=>record(x)&&x.severity==='error')||
   (d.requestedBackend!=='auto'&&(d.requestedBackend!==d.resolvedBackend||d.fallbackReason!==''))||
   (d.requestedBackend==='auto'&&((d.resolvedBackend==='cpu')!==!!d.fallbackReason)))
   throw new Error('Contradictory execution backend selection.');
 }
 return v as unknown as ExecutionPreflight;
}
// Core chooses the executor. Both Host and renderer check its saved request.
export function backendInputIssue(inspection:RunPreparation['inspection'],data:ExecutionPreflight['data']){
 if(!data)return;
 const value=(key:string)=>inspection.parameters.find(p=>p.key===key)?.resolvedValue;
 // Older binaries omit the model in both replies.
 if(data.hydroModel!==value('hydro_model'))
  return 'The hydrodynamic model differs between inspection and execution preflight.';
 const requested=value('compute_backend');
 if(requested!==undefined&&(typeof requested!=='string'||requested.trim().toLowerCase()!==data.requestedBackend))
  return 'The backend selection differs between inspection and execution preflight.';
}
export function validateRunPreparation(v:unknown,expected:PrepareRunRequest&{configPath:string;binaryPath:string}):RunPreparation{
 scope(v,expected.projectId);
 if(!record(v)||!uuid(v.planId)||v.caseId!==expected.caseId||v.mode!==expected.mode||!text(v.createdAt)||
  !record(v.binary)||v.binary.relativePath!==expected.binaryPath||v.binary.sourceClaim!=='compiled-version-only'||!fingerprint(v.binary.fingerprint)||
  !record(v.config)||v.config.relativePath!==expected.configPath||!fingerprint(v.config.fingerprint)||v.config.fingerprint.sha256!==expected.configRevision||
  !Array.isArray(v.issues)||v.issues.some(i=>typeof i!=='string')||typeof v.canConfirm!=='boolean'||
  v.simulationReadiness!=='core-startup-pending'||!(v.checkpointPath===null||text(v.checkpointPath))||
  !Array.isArray(v.pendingChecks)||!v.pendingChecks.length||v.pendingChecks.some(i=>!text(i))||!Array.isArray(v.pathChecks))
  throw new Error('Run plan does not match the selected saved input and binary.');
 if(!record(v.inspection)||!record(v.inspection.identity)||!uuid(v.inspection.identity.requestId))throw new Error('Run inspection identity missing.');
 const inspection=validateConfigurationInspection(v.inspection,{caseId:expected.caseId,configRevision:expected.configRevision,requestId:String(v.inspection.identity.requestId)});
 if(v.backend!==null){
  if(!record(v.backend)||!record(v.backend.identity)||!uuid(v.backend.identity.requestId))throw new Error('Execution preflight identity missing.');
  const checked=validateExecutionPreflight(v.backend,{caseId:expected.caseId,configRevision:expected.configRevision,requestId:String(v.backend.identity.requestId)});
  const mismatch=backendInputIssue(inspection,checked.data);
  if(mismatch)throw new Error(mismatch);
 }
 if(v.canConfirm&&(v.issues.length||!record(v.backend)||v.backend.status!=='ok'||inspection.status!=='ok'||inspection.completeness.state!=='complete'||inspection.diagnostics.some(d=>d.severity==='error')))
  throw new Error('Contradictory Run readiness.');
 for(const p of v.pathChecks)if(!record(p)||!text(p.key)||!text(p.cwd)||!(p.resolvedPath===null||text(p.resolvedPath))||
  !['input-file','output-directory'].includes(String(p.role))||!['ok','error','not-set','unable-to-check'].includes(String(p.status))||typeof p.message!=='string')
  throw new Error('Malformed Run resource check.');
 if(v.canConfirm){
  if(v.mode==='restart'&&!text(v.checkpointPath))throw new Error('Restart checkpoint missing from Run plan.');
  for(const check of v.pathChecks){
   const parameter=inspection.parameters.find(p=>p.key===check.key);
   if(parameter?.applicability.state==='not-applicable')continue;
   if(check.status==='error'||check.status==='unable-to-check'||(check.status==='not-set'&&parameter?.requirement.required===true))
    throw new Error('Contradictory Run path readiness.');
  }
 }
 return v as unknown as RunPreparation;
}
export function validateRunState(v:unknown,runId:string):RunState{
 if(!record(v)||v.runId!==runId||!['starting','running','succeeded','failed','stopped'].includes(String(v.state))||
  !Number.isInteger(v.workerPid)||Number(v.workerPid)<1||!text(v.startedAt)||
  (v.processId!==undefined&&(!Number.isInteger(v.processId)||Number(v.processId)<1))||
  (v.error!==undefined&&typeof v.error!=='string')||
  (v.exitCode!==undefined&&v.exitCode!==null&&!Number.isInteger(v.exitCode))||
  (v.signal!==undefined&&v.signal!==null&&typeof v.signal!=='string')||
  (v.finishedAt!==undefined&&!text(v.finishedAt)))throw new Error('Malformed or mismatched Run state.');
 if(['succeeded','failed','stopped'].includes(String(v.state))&&!v.finishedAt)throw new Error('Terminal Run state lacks completion identity.');
 if(v.state==='succeeded'&&v.exitCode!==0)throw new Error('Successful Run has no zero exit code.');
 return v as unknown as RunState;
}
export function validateRunAcceptance(v:unknown,projectId:string):RunAcceptance{
 scope(v,projectId);
 if(!record(v)||!uuid(v.runId)||(v.headless!==undefined&&typeof v.headless!=='boolean'))throw new Error('Invalid Run handoff.');
 const terminal=Number.isInteger(v.terminalPid)&&Number(v.terminalPid)>=1;
 const worker=Number.isInteger(v.workerPid)&&Number(v.workerPid)>=1;
 if(v.terminalPid!==undefined&&!terminal)throw new Error('Invalid terminal Run handoff.');
 if(v.workerPid!==undefined&&!worker)throw new Error('Invalid headless Run handoff.');
 if(v.headless===true?( !worker||v.terminalPid!==undefined ):!terminal)throw new Error('Run handoff identity is incomplete.');
 validateRunState(v.state,String(v.runId));return v as unknown as RunAcceptance;
}
export function validateRunStatus(v:unknown,projectId:string,runId:string){scope(v,projectId);return validateRunState(v,runId);}

function scheduler(value:unknown):SchedulerObservation {
 if(!record(value)||!['submitted','pending','running','succeeded','failed','cancelled','unknown'].includes(String(value.phase))||
    !(typeof value.jobId==='string'&&/^\d+$/.test(value.jobId)||value.phase==='unknown'&&value.jobId===null)||
    !text(value.detail))throw new Error('Invalid scheduler observation.');
 return value as unknown as SchedulerObservation;
}
export function scheduledRun(value:unknown,projectId:string,expectedRunId?:string) {
 if(!record(value)||!Object.hasOwn(value,'scheduled'))return;
 scope(value,projectId);
 if(!uuid(value.runId)||(expectedRunId!==undefined&&value.runId!==expectedRunId))throw new Error('Invalid scheduled run identity.');
 return {runId:String(value.runId),scheduled:scheduler(value.scheduled)};
}
export interface RunHistoryRecord {scheduled?:SchedulerObservation;runId:string;caseId?:string;configPath?:string;configSha?:string;createdAt?:string;state:RunState|null;diagnostic:string|null}
export function validateRunHistory(v:unknown,projectId:string):RunHistoryRecord[]{
 scope(v,projectId);
 if(!record(v)||!Array.isArray(v.records)||v.records.length>1000)throw new Error('Invalid Run history.');
 const seen=new Set<string>();
 return v.records.map((entry:unknown)=>{
  if(!record(entry)||!uuid(entry.runId)||seen.has(String(entry.runId))||
   !(entry.diagnostic===null||text(entry.diagnostic)))throw new Error('Invalid Run history record.');
  seen.add(String(entry.runId));
  if(entry.scheduled!==undefined)scheduler(entry.scheduled);
  if(entry.state!==null)validateRunState(entry.state,String(entry.runId));
  else if(!text(entry.diagnostic))throw new Error('Unknown Run status requires a diagnostic.');
  for(const key of ['caseId','configPath','createdAt'])if(entry[key]!==undefined&&!text(entry[key]))throw new Error('Invalid Run history identity.');
  if(entry.configSha!==undefined&&(typeof entry.configSha!=='string'||!/^[a-f0-9]{64}$/.test(entry.configSha)))throw new Error('Invalid saved input hash.');
  return entry as unknown as RunHistoryRecord;
 });
}

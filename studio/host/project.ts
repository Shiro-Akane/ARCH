import {windowsConfigAvailable} from './windowsFilePublish.ts';
/**
 * Compose a canonical project reader from existing Host service owners.
 * Bind selected files, build/configuration/Preview and run controllers to one
 * project identity. This composition layer supplies services to HTTP; it does
 * not duplicate their filesystem rules or Core numerical decisions.
 */
import type {RunControllerHooks} from './runController.ts';
import {RunController} from './runController.ts';
import {RunPreparationRunner} from './runPreparation.ts';
import {LOCAL_CPU_PROFILE_ID,localCpuProfile} from './localBuildProfile.ts';
import {ConfigureRunner} from './configureRunner.ts';
import type {ConfigureProfile} from './configureRunner.ts';
import {WorkflowRunner} from './workflow.ts';
import {ConfigurationAdapter} from './configuration.ts';
import {PreviewRunner} from './previewRunner.ts';
import {PREVIEW_PROFILES} from './previewProfile.ts';
import {readSource} from './source.ts';
import {BuildError,BuildRunner} from './buildRunner.ts';
import {requireCompiledSourceCase} from './desktopSource.ts';
import {validateExistingBuildProfile} from './existingBuildProfile.ts';
import type {BuildProfile} from '../src/host/contracts.ts';
import {atomicSave,publishConfig} from './atomicConfig.ts';
import {ConfigError} from './config.ts';
import type {OpenConfigRequest,SaveConfigRequest,SaveConfigAsRequest,ConfigReadResponse,ConfigWriteResponse} from '../src/host/contracts.ts';
import {configuredHydro} from './hydroCache.ts';
import {readConfig} from './config.ts';
import path from 'node:path';import {randomUUID} from 'node:crypto';
import {fingerprint,projectRoot,selectedPath} from './files.ts';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';
import type {ProjectSnapshot,ProjectFileRef} from '../src/host/contracts.ts';
export interface ProjectOptions { project:string; runHooks?:RunControllerHooks; case?:string; config?:string; binary?:string; buildProfile?:string; configureProfile?:ConfigureProfile; trustedBuildProfile?:BuildProfile; selectedSource?:string; requestedCaseId?:string }
export async function openProject(options:ProjectOptions) {
 const root=await projectRoot(options.project);
 const local=options.buildProfile===LOCAL_CPU_PROFILE_ID&&!options.trustedBuildProfile?localCpuProfile(root):undefined;
 if(local){if(options.configureProfile)throw new Error('Local CPU profile owns its Configure settings.');options.configureProfile=local.configure;}
 const selectedProfile=options.trustedBuildProfile??local?.build;
 if(options.trustedBuildProfile&&(selectedProfile?.id!==options.buildProfile||selectedProfile?.managedSourceRoot!==root))throw new Error('Trusted Host profile identity differs from the managed project.');
 if(options.configureProfile){
  if(options.configureProfile.sourceRoot!==root)throw new Error('Configure source root differs from managed project.');
  if(selectedProfile&&(selectedProfile.managedSourceRoot!==root||selectedProfile.buildDirRelative!==options.configureProfile.buildDirRelative))
   throw new Error('Configure and Build profiles must use the same managed source and build directory.');
 }
 if(selectedProfile){if(options.case&&options.case!==selectedProfile.sourceRelativePath)throw new Error('Selected source differs from fixed Build Profile.');if(options.binary&&options.binary!==selectedProfile.outputBinaryRelative)throw new Error('Selected binary differs from fixed Build Profile.');options.case=selectedProfile.sourceRelativePath;options.binary=selectedProfile.outputBinaryRelative;}
 for(const value of [options.case,options.config,options.binary])if(value!==undefined)selectedPath(value);
 const read=async(value:string|undefined,kind:ProjectFileRef['kind'])=>value===undefined?undefined:await fingerprint(root,value,kind);
 const [caseSource,parameterFile,executable]=await Promise.all([read(options.case,'case-source'),read(options.config,'parameter'),read(options.binary,'executable')]);
 const nativeWrites=process.platform==='win32'&&await windowsConfigAvailable(options.configureProfile?.windowsTools);
 const state=(file:ProjectFileRef|undefined)=>!file||file.error?'unknown' as const:!file.exists?'missing' as const:'available' as const;
 let result:ProjectSnapshot={host:{protocolVersion:PROTOCOL_VERSION,hostKind:'local',platform:process.platform,projectRoot:root,capabilities:{readProject:true,writeConfig:process.platform==='linux'||nativeWrites,build:false,preview:false,watchFiles:false}},session:{projectId:randomUUID(),displayName:path.basename(root),projectRoot:root,caseSource,parameterFile,executable,sourceState:state(caseSource),configFileState:state(parameterFile),binaryState:state(executable),mapping:'unknown',metadata:'unavailable',openedAt:new Date().toISOString(),refreshedAt:new Date().toISOString()}};
 const runPreparation=options.binary?new RunPreparationRunner(root,result.session.projectId,options.binary,()=>serial(()=>readConfig(root,options.config,result.session.projectId)),options.configureProfile?.windowsTools):undefined;
 const runs=runPreparation?new RunController(runPreparation,{...options.runHooks,windowsTools:options.configureProfile?.windowsTools,linuxTools:options.configureProfile?.linuxTools}):undefined;
 let build:BuildRunner|undefined;
 const configure=options.configureProfile?new ConfigureRunner(options.configureProfile):undefined;
 if(options.buildProfile){
  if(!selectedProfile)throw new Error('Unknown Host build profile');
  build=new BuildRunner(root,result.session.projectId,selectedProfile,{
   siteBuildTools:options.configureProfile?.siteBuildTools,windowsTools:options.configureProfile?.windowsTools,
   linuxTools:options.configureProfile?.linuxTools
  });
  if(configure?.profile.hydroBackend){
   if(build.profile.id===LOCAL_CPU_PROFILE_ID){
    try{build.setConfiguredHydro(await configuredHydro(root,build.profile.buildDirRelative,'cpu'));}
    catch(error){if((error as NodeJS.ErrnoException).code!=='ENOENT')throw error;}
   }
   configure.onConfiguredHydro=hydro=>build!.setConfiguredHydro(hydro);
  }
  result.host.capabilities.build=(await build.initialize()).configured;
 }
 const previewProfiles=selectedProfile?PREVIEW_PROFILES.map(profile=>({...profile,buildProfileId:selectedProfile.id})):[];
 const preview=build?new PreviewRunner(build,previewProfiles[0],{windowsTools:options.configureProfile?.windowsTools},previewProfiles):undefined;
 const workflow=preview?new WorkflowRunner(preview):undefined;
 if(preview)preview.externalBusy=()=>(workflow?.isActive()??false)||(configure?.isActive()??false)||(runPreparation?.isActive()??false)||(runs?.isLaunching()??false);
 if(preview&&build){build.executionBlocked=()=>preview.isActive()||(workflow?.isActive()??false)||(configure?.isActive()??false)||(runPreparation?.isActive()??false)||(runs?.isLaunching()??false);result.host.capabilities.preview=(await preview.readiness()).ready;}
 if(build&&!preview)build.executionBlocked=()=>(configure?.isActive()??false)||(runPreparation?.isActive()??false)||(runs?.isLaunching()??false);
 if(options.trustedBuildProfile&&build){if(configure&&build.profile.id.startsWith('studio-existing-'))configure.beforeStart=()=>validateExistingBuildProfile(root,build!.profile,options.configureProfile?.windowsTools,options.configureProfile?.siteBuildTools,options.configureProfile?.linuxTools,true);const retire=build.beforeStart;build.beforeStart=async()=>{if(build!.profile.id.startsWith('studio-existing-'))await validateExistingBuildProfile(root,build!.profile,options.configureProfile?.windowsTools,options.configureProfile?.siteBuildTools,options.configureProfile?.linuxTools);await retire?.();};}
 if(configure&&build){
  const validate=build.beforeStart;
  build.beforeStart=async()=>{
   const last=configure.snapshot().latest;
   if(last&&last.state!=='succeeded')throw new BuildError('The last Configure was interrupted or failed. Run Configure successfully before Build.',409);
   await validate?.();
  };
 }
 const baseline=structuredClone(result.session);
 const changed=(a:ProjectFileRef|undefined,b:ProjectFileRef|undefined)=>Boolean(a&&b&&(a.exists!==b.exists||a.sha256!==b.sha256||a.size!==b.size||a.modifiedTime!==b.modifiedTime));
 async function refresh(){
  if(await projectRoot(root)!==root)throw new Error('Project root identity changed');
  const next=await Promise.all([read(options.case,'case-source'),read(options.config,'parameter'),read(options.binary,'executable')]);
  const keys=['caseSource','parameterFile','executable'] as const;
  const session=structuredClone(result.session);
  for(let i=0;i<keys.length;i++){
   const key=keys[i],file=next[i],previous=result.session[key];
   session[key]=file?.error&&previous?{...previous,error:file.error}:file;
   const current=session[key];if(current&&!current.error)current.changed=changed(baseline[key],current);
  }
  session.sourceState=state(session.caseSource);if(session.sourceState==='available'&&session.caseSource?.changed)session.sourceState='changed';
  session.configFileState=state(session.parameterFile);if(session.configFileState==='available'&&session.parameterFile?.changed)session.configFileState='changed-externally';
  session.binaryState=state(session.executable);session.refreshedAt=new Date().toISOString();
  if(build){result.host.capabilities.build=(await build.validate()).configured;await build.refreshFreshness();}if(preview)result.host.capabilities.preview=(await preview.readiness()).ready;result={host:result.host,session};return structuredClone(result);
 }
 let queue:Promise<unknown>=Promise.resolve();
 function serial<T>(operation:()=>Promise<T>):Promise<T>{const next=queue.then(operation);queue=next.catch(()=>undefined);return next;}
 async function saved(read:ConfigReadResponse):Promise<ConfigWriteResponse>{options.config=read.relativePath;const current=await fingerprint(root,read.relativePath,'parameter');result.session.parameterFile=current;baseline.parameterFile=structuredClone(current);result.session.configFileState=current.error?'unknown':current.exists?'available':'missing';result.session.refreshedAt=new Date().toISOString();return {...read,project:structuredClone(result)};}
 function projectId(id:string){if(id!==result.session.projectId)throw new ConfigError('protocol-error','Project session changed. Reconnect before saving.');}
 const configuration=options.binary?new ConfigurationAdapter({root,projectId:result.session.projectId,binaryRelativePath:options.binary,windowsTools:options.configureProfile?.windowsTools}):undefined;
 if(options.selectedSource){
  if(!configuration)throw new BuildError('Selected source has no configured executable owner. Close this project and reopen it with its compiled binary.',409);
  const assertCase=async(caseId:string)=>{
   const registry=await configuration.discovery();
   // Keep the exact source/digest owner; expose association failures as conflicts.
   let resolved:string;
   try{resolved=await requireCompiledSourceCase(root,options.selectedSource!,registry.cases,options.requestedCaseId);}
   catch(error){throw new BuildError(error instanceof Error?error.message:'Selected source association could not be verified.',409);}
   if(caseId!==resolved)throw new BuildError('Requested case differs from the exact selected source registration. Close this project and reopen the source for the intended model.',409);
  };
  configuration.assertCase=assertCase;if(runPreparation)runPreparation.assertCase=assertCase;
  if(workflow)workflow.assertCase=assertCase;if(preview)preview.assertCase=assertCase;
 }
 return {runs,runPreparation,configure,build,preview,workflow,configuration,nativeTools:()=>options.configureProfile?.windowsTools?structuredClone(options.configureProfile.windowsTools):undefined,readSource:()=>readSource(root,options.case,result.session.projectId),snapshot:()=>{result.host.capabilities.preview=preview?.snapshot().ready??false;return structuredClone(result);},refresh:()=>serial(refresh),readConfig:()=>serial(()=>readConfig(root,options.config,result.session.projectId)),
  openConfig:(request:OpenConfigRequest)=>serial(async()=>{projectId(request.projectId);return saved(await readConfig(root,request.relativePath,result.session.projectId));}),
  saveConfig:(request:SaveConfigRequest)=>serial(async()=>{projectId(request.projectId);if(request.relativePath!==options.config)throw new ConfigError('invalid-path','Save may only update the current associated configuration.');return saved(await atomicSave(root,request.relativePath,result.session.projectId,request.text,request.expectedFingerprint,{windowsTools:options.configureProfile?.windowsTools}));}),
  saveConfigAs:(request:SaveConfigAsRequest)=>serial(async()=>{projectId(request.projectId);return saved(await publishConfig(root,request.destinationRelativePath,result.session.projectId,request.text,undefined,true,{windowsTools:options.configureProfile?.windowsTools}));})};
}

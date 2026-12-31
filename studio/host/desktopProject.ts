/**
 * Resolve an Electron launch into one canonical project and Host reader.
 * Workflow: discover or validate the root, bind an explicit source/build/binary,
 * and expose only the selected case/configuration. A missing build leaves Core
 * actions unavailable instead of selecting an unrelated executable.
 */
import path from 'node:path';
import {realpath,stat} from 'node:fs/promises';
import {desktopRegistry,registeredSourceCase} from './desktopSource.ts';
import {localCpuProfile} from './localBuildProfile.ts';
import {checkedPath,fingerprint} from './files.ts';
import {existingBuildProfile} from './existingBuildProfile.ts';
import {openProject} from './project.ts';
import type {ProjectOptions} from './project.ts';
import type {SiteBuildTools,NativeLinuxTools} from './buildProfile.ts';
import {sameCMakePath} from './cmakeEvidence.ts';
import type {WindowsHostTools} from './hostProcess.ts';

/** Semantic launcher inputs; no shell, argument vector or browser build settings. */
export interface DesktopProjectLaunch {project?:string;cwd:string;source?:string;config?:string;binary?:string;caseId?:string;buildDir?:string}

/** Find one existing ARCH source root without creating or rebinding a checkout. */
async function discoverRoot(start:string){
 let current=await realpath(start);if(!(await stat(current)).isDirectory())current=path.dirname(current);
 for(;;){
  if(await stat(path.join(current,'CMakeLists.txt')).then(s=>s.isFile(),()=>false)
   &&await stat(path.join(current,'simulation')).then(s=>s.isDirectory(),()=>false))return current;
  const parent=path.dirname(current);if(parent===current)throw new Error('ARCH project not found. Choose a project containing CMakeLists.txt and simulation/.');current=parent;
 }
}

/** Open the workbench before Configure/Build, without claiming compiled readiness.
 * An absent executable keeps every Core operation behind its existing validation.
 * Existing executable registration remains authoritative and is never fabricated.
 */
export async function openDesktopProject(launch:DesktopProjectLaunch,context:{windowsTools?:WindowsHostTools;linuxTools?:NativeLinuxTools;registryOnly?:boolean;registeredRoot?:boolean;runHooks?:ProjectOptions["runHooks"];siteBuildTools?:SiteBuildTools}={}){
 if(process.platform==='win32'&&!context.windowsTools)throw new Error('Trusted Windows desktop tools are required.');
 const root=await discoverRoot(launch.project??launch.source??launch.cwd);
 if((context.registryOnly||context.registeredRoot)&&root!==launch.project)throw new Error('The registered directory is not an ARCH project root.');
 function relative(input:string){
  const rel=path.relative(root,path.resolve(launch.cwd,input));
  if(rel==='..'||rel.startsWith('..'+path.sep)||path.isAbsolute(rel))throw new Error('Selected file is outside the managed project.');
  return rel.split(path.sep).join('/');
 }
 const binary=launch.binary?relative(launch.binary):undefined;
 const local=localCpuProfile(root,context.windowsTools,context.linuxTools);
 const existing=launch.buildDir?await existingBuildProfile(root,relative(launch.buildDir),binary,context.windowsTools,context.siteBuildTools,context.linuxTools):undefined;
 const profile=existing?.build??(!binary||binary===local.build.outputBinaryRelative?local.build:undefined);
 if(!profile)throw new Error('Select the existing build directory for this project and executable using --build-dir.');
 const srExample='simulation/SrWave/SrWave.par';
 let config=launch.config?relative(launch.config):launch.caseId==='SrWave'?srExample:'simulation/Sod/Sod.par';
 const selectedSource=launch.source?relative(launch.source):undefined;
 if(selectedSource){
  if(!selectedSource.startsWith('simulation/')||!selectedSource.endsWith('.cpp'))throw new Error('New user source must be a .cpp file under the project simulation/ directory.');
  const selected=await checkedPath(root,selectedSource);if(!(await stat(selected)).isFile())throw new Error('Selected source is not a regular file.');
 }
 const chosen=selectedSource?{...profile,sourceRelativePath:selectedSource,caseId:undefined,
  trackedInputs:[...new Set([...profile.trackedInputs,selectedSource])]}:profile;
 const reader=await openProject({project:root,config,buildProfile:chosen.id,runHooks:context.runHooks,
  ...((existing||selectedSource||process.platform==='win32'||context.linuxTools)?{trustedBuildProfile:chosen,configureProfile:existing?.configure??(chosen.id===local.build.id?local.configure:undefined)}:{}),
  ...(selectedSource?{selectedSource,requestedCaseId:launch.caseId}:{})});
 let caseId=launch.caseId??'Sod',registrationPending=false;
 const executable=reader.snapshot().session.executable;
 if(executable?.error)throw new Error(executable.error);
 if(executable?.exists){
  const registry=await desktopRegistry(reader);
  if(selectedSource){
   const matches=registry.cases.filter(c=>c.inspection.sourceFile!==null&&sameCMakePath(path.resolve(root,c.inspection.sourceFile),path.resolve(root,selectedSource)));
   if(matches.length>1)throw new Error('Selected source has ambiguous compiled registration.');
   if(matches.length===1){
    caseId=registeredSourceCase(registry.cases,root,selectedSource,launch.caseId);
    registrationPending=matches[0].inspection.compiledSourceSha256!==(await fingerprint(root,selectedSource,'case-source')).sha256;
   }else registrationPending=true;
  }else if(!context.registryOnly && !launch.caseId && !registry.cases.some(c=>c.caseId==='Sod')
    && registry.cases.some(c=>c.caseId==='SrWave')){
   // A configured tree can still contain the previous executable. Use
   // the actual registry and never replace an explicit file or case.
   caseId='SrWave';
   if(!launch.config){
    const example=await fingerprint(root,srExample,'parameter');
    if(example.exists&&!example.error){
     await reader.openConfig({projectId:reader.snapshot().session.projectId,relativePath:srExample});
     config=srExample;
    }
   }
  }else if(context.registryOnly || (context.registeredRoot && !launch.caseId && !registry.cases.some(c=>c.caseId===caseId))){
   caseId=registry.cases[0]?.caseId??'';
  }else if(!registry.cases.some(c=>c.caseId===caseId))throw new Error('Selected case is not registered by this binary.');
 }else registrationPending=true;
 return {root,reader,caseId,config,selectedSource,registrationPending};
}

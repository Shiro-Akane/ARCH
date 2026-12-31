import type {WindowsHostTools} from './hostProcess.ts';
/**
 * Bind Plotfile queries to the selected project and file fingerprint.
 * Validate scope before isolated reading and recheck identity afterwards so a
 * concurrent file/project change cannot publish a response for another selection.
 * Typed query validation and HDF decoding remain in their existing owners.
 */
import type {VolumeResult} from '../src/host/plotfileVolume.ts';
import {copyVolumeRequest} from '../src/host/plotfileVolume.ts';
import {readPlotfileVolumeIsolated} from './isolatedPlotfileMetadata.ts';
import {copyPointRequest} from '../src/host/plotfilePoint.ts';
import {copyOverviewRequest} from '../src/host/plotfileOverview.ts';
/** Project-scoped read audit, not a scientific result provider. */
import {stat} from 'node:fs/promises';
import {checkedPath,projectRoot} from './files.ts';
import {inspectPlotfileMetadataIsolated,readPlotfileFieldSliceIsolated,readPlotfileOverviewIsolated,readPlotfilePointIsolated} from './isolatedPlotfileMetadata.ts';
import {copyPlotfileSliceRequest} from './plotfileSliceRequest.ts';
import {PROTOCOL_VERSION} from '../src/host/contracts.ts';

async function readScoped(root:string,projectId:string,request:unknown,mode:'metadata'|'slice'|'overview'|'point'|'volume',signal?:AbortSignal,windowsTools?:WindowsHostTools){
 if(!request||typeof request!=='object'||Array.isArray(request))throw Error('Expected plotfile audit request.');
 const isVolume=mode==='volume',isSlice=mode==='slice',isOverview=mode==='overview',isPoint=mode==='point';
 const data=request as Record<string,unknown>,keys=isVolume?['projectId','relativePath','volume','expectedFileSha256']:isPoint?['projectId','relativePath','pointQuery','expectedFileSha256']:isOverview?['projectId','relativePath','overview','expectedFileSha256']:isSlice?['projectId','relativePath','slice','expectedFileSha256']:['projectId','relativePath'];
 if(Object.keys(data).length!==keys.length||Object.keys(data).some(k=>!keys.includes(k))||
    typeof data.projectId!=='string'||typeof data.relativePath!=='string')
  throw Error('Plotfile audit accepts only explicit project/file identity and bounded selection.');
 if(data.projectId!==projectId)throw Error('Project session changed.');
 // Copy request identity before any await; caller mutation cannot relabel results.
 const relativePath=data.relativePath,expected=data.expectedFileSha256;
 const volume=isVolume?copyVolumeRequest(data.volume):undefined;
 const point=isPoint?copyPointRequest(data.pointQuery):undefined;
 const overview=isOverview?copyOverviewRequest(data.overview):undefined;
 const slice=isSlice?copyPlotfileSliceRequest(data.slice):undefined;
 if((mode!=='metadata')&&(typeof expected!=='string'||!/^([a-f0-9]{64})$/.test(expected)))throw Error('Expected file SHA-256 is required.');
 if(await projectRoot(root)!==root)throw Error('Project root identity changed.');
 const target=await checkedPath(root,relativePath);
 const result:Awaited<ReturnType<typeof inspectPlotfileMetadataIsolated>>&{volume?:VolumeResult}
  =volume?await readPlotfileVolumeIsolated(target,volume,{signal,windowsTools}):point?await readPlotfilePointIsolated(target,point,{signal,windowsTools}):overview?await readPlotfileOverviewIsolated(target,overview,{signal,windowsTools}):slice?await readPlotfileFieldSliceIsolated(target,slice,{signal,windowsTools}):await inspectPlotfileMetadataIsolated(target,{signal,windowsTools});
 if((mode!=='metadata')&&result.file.sha256!==expected)throw Error('Selected plotfile no longer matches requested file SHA-256.');
 // Pinning in the worker does not prove that the selected name still refers to it.
 const latest=await stat(await checkedPath(root,relativePath),{bigint:true});
 if(latest.dev.toString()!==result.file.device||latest.ino.toString()!==result.file.inode||
    latest.size!==BigInt(result.file.bytes)||latest.mtimeNs.toString()!==result.file.mtimeNs||latest.ctimeNs.toString()!==result.file.ctimeNs)
  throw Error('Selected plotfile changed during read audit.');
 return {protocolVersion:PROTOCOL_VERSION,projectId,relativePath,result};
}
export async function readProjectPlotfileMetadata(root:string,projectId:string,request:unknown,signal?:AbortSignal,windowsTools?:WindowsHostTools){
 const {result,...identity}=await readScoped(root,projectId,request,'metadata',signal,windowsTools);
 return {...identity,metadata:result};
}
export function readProjectPlotfileFieldSlice(root:string,projectId:string,request:unknown,signal?:AbortSignal,windowsTools?:WindowsHostTools){
 return readScoped(root,projectId,request,'slice',signal,windowsTools);
}

export function readProjectPlotfileOverview(root:string,projectId:string,request:unknown,signal?:AbortSignal,windowsTools?:WindowsHostTools){
 return readScoped(root,projectId,request,'overview',signal,windowsTools);
}

export function readProjectPlotfilePoint(root:string,projectId:string,request:unknown,signal?:AbortSignal,windowsTools?:WindowsHostTools){
 return readScoped(root,projectId,request,'point',signal,windowsTools);
}


export async function readProjectPlotfileVolume(root:string,projectId:string,request:unknown,signal?:AbortSignal,windowsTools?:WindowsHostTools){
 const {result,...identity}=await readScoped(root,projectId,request,'volume',signal,windowsTools);
 if(!result.volume)throw Error('Missing volume selection.');
 const {volume,...metadata}=result;
 return {...identity,metadata,volume};
}

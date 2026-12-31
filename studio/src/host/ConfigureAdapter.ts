/**
 * Validate Configure status against the selected project and operation identity.
 * A completed Configure describes a build tree, not a fresh executable or an
 * approved simulation input.
 */
import {validHydro,type HydroChoice,type HydroBuild} from './hydroBuild.ts';
import {PROTOCOL_VERSION} from './contracts.ts';
export interface ConfigureStatus {
 choices?: HydroChoice[];
 protocolVersion:string;projectId:string;active:boolean;available?:false;profileId?:string;operationId?:string;
 latest?:{id:string;profileId:string;requestedProfileId?:string;hydro?:HydroBuild;state:'succeeded'|'failed'|'cancelled';exitCode:number|null;error?:string};
}
function record(v:unknown):v is Record<string,unknown>{return !!v&&typeof v==='object'&&!Array.isArray(v);}
const uuid=(v:unknown)=>typeof v==='string'&&/^[a-f0-9-]{36}$/.test(v);
export function validateConfigureStatus(value:unknown,projectId:string):ConfigureStatus{
 if(!record(value)||value.protocolVersion!==PROTOCOL_VERSION||value.projectId!==projectId||typeof value.active!=='boolean')
  throw new Error('Incompatible or stale Configure response.');
 if(value.choices!==undefined){
  if(!Array.isArray(value.choices)||value.choices.length>4||value.available===false)
   throw new Error('Invalid model choices.');
  const ids=new Set<string>();
  for(const choice of value.choices){
   if(!record(choice)||typeof choice.id!=='string'||!/^[-_a-zA-Z0-9]+$/.test(choice.id)
      ||!choice.id.startsWith(value.profileId+'-')||ids.has(choice.id)||!validHydro(choice.build))
    throw new Error('Invalid model profile.');
   ids.add(choice.id);
  }
 }
 if(value.available===false){
  if(value.active||value.profileId!==undefined||value.operationId!==undefined||value.latest!==undefined)throw new Error('Unavailable Configure has operation state.');
 }else{
  if(typeof value.profileId!=='string'||!value.profileId)throw new Error('Missing Host Configure profile.');
  if(value.operationId!==undefined&&!uuid(value.operationId))throw new Error('Invalid Configure operation ID.');
  if(value.active&&!uuid(value.operationId))throw new Error('Active Configure has no operation ID.');
  if(value.latest!==undefined){
   const r=value.latest;
   if(!record(r)||!uuid(r.id)||r.profileId!==value.profileId||!['succeeded','failed','cancelled'].includes(String(r.state))||
      (r.exitCode!==null&&!Number.isInteger(r.exitCode))||(r.error!==undefined&&typeof r.error!=='string')||
      (!value.active&&r.id!==value.operationId)||(r.state==='succeeded'&&r.exitCode!==0))
    throw new Error('Malformed Configure result.');
   if(r.hydro!==undefined&&(r.state!=='succeeded'||!validHydro(r.hydro)))
    throw new Error('Malformed configured models.');
   if(r.requestedProfileId!==undefined&&r.requestedProfileId!==value.profileId){
    const choice=Array.isArray(value.choices)&&value.choices.find(c=>c.id===r.requestedProfileId);
    if(!choice||(r.state==='succeeded'&&(choice.build.models!==(r.hydro as HydroBuild)?.models||
       choice.build.srhdCuda!==(r.hydro as HydroBuild)?.srhdCuda)))
     throw new Error('Unexpected Configure model selection.');
   }
  }
 }
 return value as unknown as ConfigureStatus;
}

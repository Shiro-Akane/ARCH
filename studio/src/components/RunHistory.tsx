/**
 * Present retained run records and owned Stop actions. A recorded running label alone does not prove a supervisor is live or the computation completed.
 */
import {useEffect,useState} from 'react';
import {RunPlots} from './RunPlots';
import {buildRequest} from '../host/BuildAdapter';
import {scheduledRun,validateRunHistory} from '../host/RunAdapter';
import type {SchedulerObservation} from '../host/runContracts';
import type {RunHistoryRecord} from '../host/RunAdapter';
export function RunHistory({projectId,refreshKey}:{projectId?:string;refreshKey?:string}){
 const [result,setResult]=useState<{projectId:string;records:RunHistoryRecord[];error?:string}>();
 const [observations,setObservations]=useState<Record<string,SchedulerObservation>>({});
 async function refreshJob(runId:string){
  if(!projectId)return;
  const key=projectId+'/'+runId;
  try {
   const answer=scheduledRun(await buildRequest('/api/run/'+runId),projectId,runId);
   if(!answer)throw new Error('Scheduler response missing.');
   setObservations(previous=>({...previous,[key]:answer.scheduled}));
  }catch(error){setObservations(previous=>({...previous,[key]:{jobId:null,phase:'unknown',detail:error instanceof Error?error.message:'Scheduler unavailable.'}}));}
 }
 const [stopping,setStopping]=useState<string>();
 useEffect(()=>{
  if(!projectId)return;
  let gone=false,timer:ReturnType<typeof setTimeout>;
  async function refresh(){
   try{
    const records=validateRunHistory(await buildRequest('/api/runs'),projectId!);
    if(!gone)setResult({projectId:projectId!,records});
   }catch(e){if(!gone)setResult({projectId:projectId!,records:[],error:e instanceof Error?e.message:'Run history unavailable.'});}
   finally{if(!gone)timer=setTimeout(()=>void refresh(),3000);}
  }
  void refresh();return()=>{gone=true;clearTimeout(timer);};
 },[projectId,refreshKey]);
 async function stop(runId:string){
  setStopping(runId);
  try{await buildRequest('/api/run/'+runId+'/stop',undefined,'POST');}
  catch(e){setResult(previous=>previous&&previous.projectId===projectId?{...previous,error:e instanceof Error?e.message:'Stop request failed.'}:previous);}
  finally{setStopping(undefined);}
 }
 if(!projectId)return null;
 const current=result?.projectId===projectId?result:undefined;
 return <details className="run-history"><summary>Saved run history</summary>
  <p>These records belong to their saved inputs. Closing Studio does not stop a computation.</p>
  {current?.error&&<p role="alert">{current.error}</p>}
  {!current&&<p role="status">Loading saved runs…</p>}
  {current&&!current.error&&!current.records.length&&<p>No saved runs.</p>}
  <div style={{maxHeight:'25vh',overflow:'auto'}}>{current?.records.map(item=>{const scheduled=observations[projectId+'/'+item.runId]??item.scheduled;return <details key={item.runId}>
   <summary>{item.caseId??'Unknown model'} · {scheduled?.phase??item.state?.state??'status unknown'} · {item.runId}</summary>
   <p>Config: {item.configPath??'unavailable'} · Created: {item.createdAt??'unknown'}</p>
   <p>Input SHA-256: <code>{item.configSha??'unavailable'}</code></p>
   {scheduled && <div><p>Slurm job {scheduled.jobId??'unconfirmed'} · {scheduled.detail}</p>
    <button onClick={()=>void refreshJob(item.runId)}>Refresh scheduler status</button>
    {['pending','running'].includes(scheduled.phase)&&<button disabled={!!stopping} onClick={()=>void stop(item.runId)}>Cancel scheduled job</button>}</div>}
   {!scheduled&&item.diagnostic&&<p role="alert">{item.diagnostic}</p>}
   {item.state?.error&&<p role="alert">{item.state.error}</p>}
   {item.state&&<p>Core PID: {item.state.processId??'not started'} · Exit: {item.state.exitCode??item.state.signal??'pending'}</p>}
   {item.configSha&&item.caseId&&<RunPlots projectId={projectId} runId={item.runId}
    caseId={item.caseId} configSha={item.configSha} finished={!!item.state?.finishedAt}/>}
   {item.state&&!item.state.finishedAt&&<button disabled={!!stopping} onClick={()=>void stop(item.runId)}>{stopping===item.runId?'Requesting Stop…':'Stop this run'}</button>}
  </details>;})}</div>
 </details>;
}

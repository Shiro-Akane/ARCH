/**
 * Present the current initialization workflow actions and state. Action callbacks preserve request identity and leave execution to the owning controller.
 */
import {RunControls} from './RunControls';
import type {WorkingCopy} from '../data/RealInitPreviewProvider';
import {selectedBinaryDigest} from '../host/BuildProjectRefresh';
import {useConfigure} from '../host/useConfigure';
import {useState} from 'react';
import {useHost} from '../host/hostContext';
import {useBuild,BuildOutput} from '../host/BuildProvider';
import {useCoreParameters} from '../state/coreParameters';
import {compiledHydro, hydroLabel} from '../host/hydroBuild';
import {useWorkflow} from '../state/workflowContext';
export function WorkflowBar({copy=null}:{copy?:WorkingCopy|null}){
 const {connected,snapshot}=useHost();const {status,error,pending,start}=useBuild();const {preview}=useWorkflow();
 const configure=useConfigure();
 const [open,setOpen]=useState(false);
 const {schema}=useCoreParameters();
 const session=snapshot?.session;
 const [selection,setSelection]=useState<{project:string,id:string}>();
 const choices=configure.status?.choices;
 const wanted=selection && selection.project===session?.projectId ? choices?.find(c=>c.id===selection.id) : undefined;
 const latest=configure.status?.latest;
 const configuredHere=latest?.state==='succeeded'&&latest.profileId===status?.profile?.id;
 // Configure can finish before the next independent Build status poll.
 const recipe=(configuredHere&&latest.hydro)||status?.profile?.hydro;
 const actual=compiledHydro(schema,session?.projectId,connected?selectedBinaryDigest(status,session):undefined);
 const mismatch=recipe&&actual&&(recipe.models!==actual.models||
  (recipe.srhdCuda!==undefined&&recipe.srhdCuda!==actual.device));
 const failed=!!latest&&!configuredHere;
 const building=pending||!!status?.activeBuildId;
 const canBuild=connected&&(snapshot?.host.capabilities.build||configuredHere)&&!failed&&!wanted&&!!status?.configured&&!building&&!configure.status?.active&&!configure.pending;
 const canConfigure=connected&&!!configure.status?.profileId&&!building&&!configure.pending&&!configure.status.active;
 function submitConfigure(){
  setOpen(true);
  void configure.start(wanted?.id).then(accepted=>{
   if(accepted)setSelection(previous=>previous===selection?undefined:previous);
  });
 }
 const configureReason=configure.status?.profileId?'Configure the selected Host-owned build profile. Configuration does not build or update the executable.':'Configure unavailable: select a Host-owned Configure profile.';
 return <RunControls copy={copy} operation={configure.status?.operationId ?? ''} busy={building||!!configure.status?.active||configure.pending||preview.state==='running'}>
  {({actions:runActions,status:runStatus,details:runDetails})=><footer className="real-workflow" aria-label="Real Config workflow">
   <div className="workflow-primary-actions" role="group" aria-label="Workflow actions">
    {!!choices?.length&&<select value={wanted?.id??''} disabled={!canConfigure}
      aria-label="Models for Configure" title="Select a model set for the next Configure. The working copy is preserved."
      onChange={e=>setSelection({project:session!.projectId,id:e.target.value})}>
      <option value="">Keep model settings</option>
      {choices.map(c=><option key={c.id} value={c.id}>{hydroLabel(c.build)}</option>)}
    </select>}
    <button disabled={!canConfigure} title={configureReason} onClick={submitConfigure}>{configure.status?.active?'Configuring…':'Configure'}</button>{configure.status?.active&&<button disabled={configure.pending} onClick={()=>void configure.cancel()}>Cancel Configure</button>}
    <button disabled={!canBuild} title={wanted?'Configure the selected models first.':failed?'Retry Configure before building.':canBuild?'Build the managed source using the fixed Host profile.':building?'Build is active.':status?.reason??'Connect a configured Build Host.'} onClick={()=>{setOpen(true);void start();}}>{building?'Building…':'Build'}</button>
    <button disabled={!preview.enabled} title={preview.reason} onClick={preview.generate}>Update Preview</button>
    {runActions}
    <button className="workflow-terminal-toggle" aria-expanded={open} aria-controls="workflow-terminal" title="Show Configure / Build output. Closing the terminal drawer does not cancel tasks." onClick={()=>setOpen(v=>!v)}>Terminal</button>
   </div>
   <div className="workflow-status" aria-label="Workflow status">
    <span role="status">Configure: {configure.status?.active?'running':configure.status?.latest?.state??'not run'} · Build: {status?.state??'unavailable'} · Preview: {preview.state}</span>
    {(recipe||actual||wanted)&&<span role="status">
      {wanted?'Next Configure · '+hydroLabel(wanted.build):''}
      {recipe&&(wanted?' · ':'')+(failed||configure.status?.active?'Last configuration · ':'Configured · ')+hydroLabel(recipe)}
      {(wanted||recipe)?' / ':''}Executable · {building?'rechecking':actual?.label??'not verified'}
      {!building&&mismatch&&' · Build and check the selected executable again'}
    </span>}
    {runStatus}
   </div>
   <div className="workflow-run-details">{runDetails}</div>
   <details className="workflow-availability"><summary>Action availability</summary><p>{configureReason}</p>{!!choices?.length&&<p>Choose models, then Configure and Build. Configure preserves other settings. Changing the recipe does not switch a running job. Check the executable above and prepare a new Run after Build.</p>}<p>Preview: {preview.reason}</p><p>Run / Restart: inspect the saved configuration, confirm the compiled binary and output destination, then start the managed process.</p></details>
   {error&&<p role="alert">{error}</p>}{configure.error&&<p role="alert">{configure.error}</p>}{configure.status?.latest?.error&&<p role="alert">{configure.status.latest.error}</p>}
   <section id="workflow-terminal" className="workflow-terminal" hidden={!open} aria-label="Configure / Build terminal">
    <header className="workflow-terminal-heading"><h3>Configure / Build terminal</h3><button onClick={()=>setOpen(false)}>Close terminal</button></header>
    <p>Configure / Build output · closing this drawer does not cancel tasks.</p><p>{configureReason}</p><BuildOutput/>{configure.log?.truncated&&<p>Earlier Configure output truncated.</p>}<pre className="build-log" tabIndex={0} aria-label="Configure output">{configure.log?.events.map(e=>'['+e.kind+'] '+(e.text??e.state??'')).join('\n')??'No Configure output.'}</pre>
   </section>
  </footer>}
 </RunControls>;
}

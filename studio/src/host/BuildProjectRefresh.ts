/**
 * Reconcile a successful managed build with the selected project executable.
 * Refresh once per observed identity transition and reject a mismatched digest.
 * Refreshing files never reads or saves the unsaved configuration working copy.
 */
import type {BuildSnapshot,ProjectSession,ProjectSnapshot} from './contracts.ts';

function selectedOutput(build: BuildSnapshot | undefined, s: ProjectSession) {
    const m = build?.lastSuccessfulBuild;
    if (!build || !m || build.activeBuildId || build.state !== 'succeeded'
        || build.latestResult?.state !== 'succeeded' || build.latestResult.buildId !== m.buildId
        || build.projectId !== s.projectId || m.projectId !== s.projectId
        || m.managedSourceRoot !== s.projectRoot || !s.executable
        || m.outputBinary.relativePath !== s.executable.relativePath
        || m.outputBinary.absolutePath !== s.projectRoot+'/'+s.executable.relativePath) return;
    return m;
}

/** A successful Build can replace ARCH before the project refresh returns.
 * Don't attach the predecessor's schema to the new file in that interval.
 */
export function selectedBinaryDigest(build?: BuildSnapshot, session?: ProjectSession) {
    const file = session?.executable;
    if (!file?.exists || file.error || session?.binaryState !== 'available' || build?.activeBuildId) return;
    const output = selectedOutput(build, session);
    if (output && output.outputBinary.fingerprint.sha256 !== file.sha256) return;
    return file.sha256;
}

export class BuildProjectRefresh {
 private attempted=new Set<string>();
 private errors=new Map<string,Error>();
 async observe(build:BuildSnapshot,project:ProjectSnapshot|null,
  refresh:()=>Promise<ProjectSnapshot>,current:()=>boolean,accept:(project:ProjectSnapshot)=>void){
  const s=project?.session;
  if(!s?.executable)return;
  const m=selectedOutput(build,s);
  if(!m||m.outputBinary.fingerprint.sha256===s.executable.sha256)return;
  const key=JSON.stringify([s.projectId,m.buildId,m.outputBinary.fingerprint.sha256,s.executable.sha256]);
  if(this.attempted.has(key)){const error=this.errors.get(key);if(error)throw error;return;}
  this.attempted.add(key);
  try{
  const updated=await refresh();
  if(!current()){this.attempted.delete(key);return;}
  if(updated.session.projectId!==s.projectId||updated.session.projectRoot!==s.projectRoot
   ||updated.session.executable?.relativePath!==s.executable.relativePath
   ||updated.session.executable.sha256!==m.outputBinary.fingerprint.sha256){
   throw new Error('Build succeeded, but refreshed project binary does not match its manifest. Refresh Project State to inspect the current identity.');
  }
  accept(updated);
  }catch(error){
   if(!current()){this.attempted.delete(key);return;}
   const failure=error instanceof Error?error:new Error('Build succeeded, but project identity refresh failed. Refresh Project State.');
   this.errors.set(key,failure);throw failure;
  }
 }
}

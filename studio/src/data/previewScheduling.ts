/**
 * Check whether the current textual edits can form a Preview request.
 * Use observed parameter metadata for an early user-facing diagnostic. Core's
 * inspection and Setup/Init still decide whether the actual request is valid.
 */
import {effectiveEntries,parsePar} from './ParDocument.ts';
import type {CoreParameter,PreviewStatus} from '../host/previewContracts.ts';
import {standardValueError} from './standardValidation.ts';

/** An owned, running session accepts a newer edit. During negotiation or
 * cancellation, keep the latest draft locally until the previous job retires. */
export function canQueuePreview(
 status:Pick<PreviewStatus,'ready'|'state'|'session'|'queue'|'requestId'>|null,
 owned:string|null
):boolean {
 if (!owned || !status?.ready || status.state !== 'generating' || !status.session ||
     status.session.stage === 'complete') return false;
 return status.requestId === owned || status.queue?.pendingRequestId === owned;
}

/** Only types actually observed by this matching Core build/model may gate automatic work. */
export function previewInputIssue(text:string,parameters:CoreParameter[]|undefined):string|undefined {
 const entries=new Map(effectiveEntries(parsePar(text)).map(entry=>[entry.key,entry.value]));
 for(const parameter of parameters??[]){
  const raw=entries.get(parameter.key);
  if(raw===undefined||!['float','int'].includes(parameter.type??''))continue;
  const error=standardValueError({type:parameter.type as 'float'|'int',constraints:{}},raw);
  if(error)return parameter.key+': '+error;
 }
 return undefined;
}

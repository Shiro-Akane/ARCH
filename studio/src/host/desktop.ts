import {PROTOCOL_VERSION} from './contracts.ts';
/**
 * Read the bounded Electron preload bridge or select the development Host endpoint.
 * The renderer obtains connection/launch metadata without acquiring Node access.
 * Host still authenticates requests and validates the selected project.
 */
interface DesktopBridge { endpoint?:string;caseId?:string;project?:string;selectedSource?:string;openPath?:()=>Promise<string|null>;sessionId?:string;queue?:string;sshSite?:string;closeSsh?:()=>Promise<void>;onSshLost?:(listener:()=>void)=>()=>void;savePath?:(name:string)=>Promise<string|null>;setDirty:(value:boolean)=>void }
declare global {interface Window {archDesktop?:DesktopBridge}}
export const desktop=typeof window==='undefined'?undefined:window.archDesktop;
export const hostEndpoint=desktop?.endpoint??'http://127.0.0.1:4180';

export const hostHeaders: Record<string,string> = {
  'X-ARCH-Studio':'1', 'X-ARCH-Protocol':PROTOCOL_VERSION,
  ...(desktop?.sessionId ? {'X-ARCH-Session':desktop.sessionId} : {}),
};

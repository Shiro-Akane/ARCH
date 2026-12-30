/** Shared validation for build-local Linux tools at Electron Main and Host bootstrap boundaries. */
export interface NativeLinuxTools {
 cmake:string;
 makeProgram?:string;
 ninja?:string;
 xterm?:string;
}
export function linuxExecutable(value:unknown):string;
export function parseLinuxTools(text:string):NativeLinuxTools;
export function loadLinuxTools(text:string):Promise<NativeLinuxTools>;
export function loadLinuxToolsFromEnvironment(environment?:NodeJS.ProcessEnv):Promise<NativeLinuxTools|undefined>;
export function linuxToolSearchPath(tools?:NativeLinuxTools,basePath?:string):string;

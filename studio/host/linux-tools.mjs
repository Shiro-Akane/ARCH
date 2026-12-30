/** Main-owned native Linux prerequisites; never read from renderer or project data. */
import path from 'node:path';
import process from 'node:process';
import {readFile,stat} from 'node:fs/promises';

const executableKeys=['cmake','makeProgram','ninja','xterm'];
const localPosix=value=>typeof value==='string'&&value.startsWith('/')&&!value.includes('\0')&&path.posix.isAbsolute(value);

export function linuxExecutable(value){
 if(!localPosix(value))throw new Error('Absolute local Linux executable path required.');
 return value;
}

export function parseLinuxTools(text){
 let value;
 try{value=JSON.parse(text);}catch{throw new Error('Set ARCH_STUDIO_LINUX_TOOLS to the trusted Linux tool configuration.');}
 if(!value||typeof value!=='object'||Array.isArray(value)||Object.keys(value).some(key=>!executableKeys.includes(key)))
  throw new Error('Invalid Linux tool configuration fields.');
 linuxExecutable(value.cmake);
 const result={cmake:value.cmake};
 for(const key of ['makeProgram','ninja','xterm']){
  if(value[key]!==undefined)result[key]=linuxExecutable(value[key]);
 }
 return result;
}

export async function loadLinuxTools(text){
 const tools=parseLinuxTools(text);
 for(const key of executableKeys){
  if(tools[key]!==undefined&&!(await stat(tools[key])).isFile())
   throw new Error(`Linux ${key} is not a file.`);
 }
 return tools;
}

/** Optional build-local manifest fallback; returns undefined when unset. */
export async function loadLinuxToolsFromEnvironment(environment=process.env){
 if(environment.ARCH_STUDIO_LINUX_TOOLS!==undefined)
  return loadLinuxTools(environment.ARCH_STUDIO_LINUX_TOOLS);
 const file=environment.ARCH_STUDIO_LINUX_TOOLS_FILE;
 if(file===undefined)return undefined;
 if(!localPosix(file))throw new Error('Set ARCH_STUDIO_LINUX_TOOLS or an absolute local ARCH_STUDIO_LINUX_TOOLS_FILE.');
 return loadLinuxTools(await readFile(file,'utf8'));
}

export function linuxToolSearchPath(tools,basePath='/usr/local/bin:/usr/bin:/bin'){
 if(!tools)return basePath;
 const seen=new Set();
 const entries=[];
 for(const key of ['cmake','ninja','makeProgram']){
  if(tools[key]!==undefined){
   const dir=path.posix.dirname(linuxExecutable(tools[key]));
   if(!seen.has(dir)){seen.add(dir);entries.push(dir);}
  }
 }
 for(const dir of basePath.split(':')){
  if(dir&&!seen.has(dir)){seen.add(dir);entries.push(dir);}
 }
 return entries.join(':');
}

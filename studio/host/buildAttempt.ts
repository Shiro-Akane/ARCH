/** A new SSH Host may open the same shared build tree while the previous Host
 * drains. The lock belongs to the open file description, held by the Host and
 * its compiler. Only a matching successful manifest completes the saved ID. */
import {spawn} from 'node:child_process';
import {constants} from 'node:fs';
import {open} from 'node:fs/promises';
import path from 'node:path';

const marker = '.arch-studio-build-attempt';

export async function lockSiteBuild(directory: string, buildId?: string) {
 const file = await open(path.join(directory,marker),
  constants.O_RDWR|constants.O_CREAT|constants.O_NOFOLLOW|constants.O_NONBLOCK,0o600);
 try {
  const stat=await file.stat();
  if(!stat.isFile()||stat.nlink!==1)throw new Error('Invalid site build ownership file.');
  await new Promise<void>((resolve,reject)=>{
   const child=spawn('/usr/bin/flock',['--nonblock','3'],{stdio:['ignore','ignore','ignore',file.fd]});
   child.once('error',reject);
   child.once('close',code=>code===0?resolve():reject(new Error(code===1?
    'Another Host is using this site build directory.':'Site build directory locking is unavailable.')));
  });
  if(buildId){
   await file.truncate();
   await file.writeFile(buildId);
   await file.sync();
  }
  return file;
 }catch(error){await file.close();throw error;}
}

export async function unresolvedSiteBuild(directory: string, manifestId?: string) {
 let file;
 try{file=await open(path.join(directory,marker),constants.O_RDONLY|constants.O_NOFOLLOW|constants.O_NONBLOCK);}
 catch(error){if((error as NodeJS.ErrnoException).code==='ENOENT')return false;throw error;}
 try{
  const stat=await file.stat();
  if(!stat.isFile()||stat.nlink!==1||stat.size>36)throw new Error('Invalid site build ownership file.');
  const id=await file.readFile('utf8');
  return id!==''&&id!==manifestId;
 }finally{await file.close();}
}

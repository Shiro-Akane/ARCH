import test from 'node:test';
import assert from 'node:assert/strict';
import {access,mkdtemp,mkdir,writeFile,readFile,cp,rm} from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import {execFile} from 'node:child_process';
import {promisify} from 'node:util';
import {loadLinuxToolsFromEnvironment,linuxToolSearchPath,parseLinuxTools} from '../host/linux-tools.mjs';

const execute=promisify(execFile);
const cmake=process.env.ARCH_TEST_CMAKE??'cmake';
const repository=new URL('../../',import.meta.url);

for(const generator of process.platform==='win32'?['Ninja']:['Ninja','Unix Makefiles'])
test(`Studio ${generator} installs once per locked runtime, isolates assets out-of-source and repairs a removed module tree`,async t=>{
 const root=await mkdtemp(path.join(os.tmpdir(),'arch studio dependencies '));
 t.after(()=>rm(root,{recursive:true,force:true}));
 const studio=path.join(root,'studio');
 await mkdir(path.join(studio,'src'),{recursive:true});
 await mkdir(path.join(root,'cmake','studio'),{recursive:true});
 await mkdir(path.join(root,'cmake','project'),{recursive:true});
 await cp(new URL('cmake/project/WindowsRuntime.cmake',repository),path.join(root,'cmake','project','WindowsRuntime.cmake'));
 for(const name of ['Studio.cmake','WindowsTools.cmake','LinuxTools.cmake','EnsureDependencies.cmake','EnsureAssets.cmake','arch-studio.in','arch-studio.cmd.in'])
  await cp(new URL('cmake/studio/'+name,repository),path.join(root,'cmake','studio',name));
 for(const name of ['index.html','tsconfig.json','vite.config.ts'])await writeFile(path.join(studio,name),'');
 await writeFile(path.join(studio,'package.json'),'{}');
 await writeFile(path.join(studio,'package-lock.json'),'{}');
 await writeFile(path.join(studio,'src','example.ts'),'first source');
 const npm=path.join(root,'npm-test.mjs');
 await writeFile(npm,`#!${process.execPath}
import {appendFileSync,existsSync,mkdirSync,readFileSync,rmSync,writeFileSync} from 'node:fs';
import path from 'node:path';
const [command,...args]=process.argv.slice(2);
if(command==='ci'){
 if(JSON.stringify(args)!==JSON.stringify(['--ignore-scripts','--no-audit','--no-fund']))throw new Error('Install flags changed');
 appendFileSync('calls.log','ci\\n');
 if(existsSync('fail-install'))process.exit(3);
 rmSync('node_modules',{recursive:true,force:true});
 for(const dir of ['typescript/bin','vite','electron'])mkdirSync('node_modules/'+dir,{recursive:true});
 for(const file of ['.package-lock.json','typescript/bin/tsc','vite/package.json','electron/package.json'])writeFileSync('node_modules/'+file,'{}');
}else if(command==='run'&&args[0]==='build'){
 if(args[1]!=='--'||args[2]!=='--outDir'||!args[3])throw new Error('Missing build output directory');
 const dist=args[3];
 appendFileSync('calls.log','build\\n');
 mkdirSync(dist,{recursive:true});
 writeFileSync(path.join(dist,'index.html'),readFileSync('src/example.ts'));
 if(existsSync('fail-build'))process.exit(4);
 writeFileSync(path.join(dist,'bundle.js'),'compiled');
 if(existsSync('public/logo.txt'))writeFileSync(path.join(dist,'logo.txt'),readFileSync('public/logo.txt'));
}else throw new Error('Unexpected npm command');
`,{mode:0o755});
 await writeFile(path.join(root,'CMakeLists.txt'),`cmake_minimum_required(VERSION 3.22)
project(StudioDependencies NONE)
if(WIN32)
 foreach(target ARCH arch_windows_process arch_windows_build_publish)
  add_executable(\${target} IMPORTED)
  set_target_properties(\${target} PROPERTIES IMPORTED_LOCATION "\${ARCH_STUDIO_NODE}")
 endforeach()
 set(CMAKE_RC_COMPILER "\${ARCH_STUDIO_NODE}")
 set(ARCH_STUDIO_OBJDUMP "\${ARCH_STUDIO_NODE}")
else()
 add_custom_target(ARCH)
endif()
set(ARCH_RUNTIME_OUTPUT_DIRECTORY "\${CMAKE_BINARY_DIR}/bin")
include(cmake/project/WindowsRuntime.cmake)
include(cmake/studio/Studio.cmake)
`);
 const configure=async(build:string,extra:string[]=[])=>execute(cmake,['-S',root,'-B',path.join(root,build),'-G',generator,'-DARCH_BUILD_STUDIO=ON','-DARCH_STUDIO_NODE='+process.execPath,
  ...(process.platform==='win32'?['-DARCH_STUDIO_NPM_CLI='+npm]:['-DARCH_STUDIO_NPM='+npm]),
  ...(generator==='Ninja'&&process.env.ARCH_TEST_NINJA?['-DCMAKE_MAKE_PROGRAM='+process.env.ARCH_TEST_NINJA]:[]),
  ...extra],{timeout:30000});
 const build=(directory='build-a')=>execute(cmake,['--build',path.join(root,directory),'--target','arch-studio-assets'],{timeout:30000});
 const calls=async()=>((await readFile(path.join(studio,'calls.log'),'utf8')).trim().split('\n'));
 const distA=path.join(root,'build-a','studio','dist');
 const distB=path.join(root,'build-b','studio','dist');
 await configure('build-a');await build();assert.deepEqual(await calls(),['ci','build']);
 await assert.rejects(access(path.join(studio,'dist')),{code:'ENOENT'});
 await assert.rejects(access(path.join(studio,'.local')),{code:'ENOENT'});
 if(process.platform==='linux'){
  const manifestFile=path.join(root,'build-a','studio','linux-tools.json');
  const loaded=await loadLinuxToolsFromEnvironment({ARCH_STUDIO_LINUX_TOOLS_FILE:manifestFile});
  assert.ok(loaded);
  assert.ok(loaded.cmake);
  assert.ok(linuxToolSearchPath(loaded).includes(path.posix.dirname(loaded.cmake)));
  const launcher=await readFile(path.join(root,'build-a','bin','arch-studio'),'utf8');
  assert.ok(launcher.includes('ARCH_STUDIO_ASSETS_DIR='));
  assert.ok(launcher.includes('ARCH_STUDIO_LINUX_TOOLS_FILE='));
 }
 await build();assert.deepEqual(await calls(),['ci','build'],'unchanged build should neither install nor rebuild');
 await writeFile(path.join(studio,'src','example.ts'),'edited source');await build();
 assert.deepEqual(await calls(),['ci','build','build']);assert.equal(await readFile(path.join(distA,'index.html'),'utf8'),'edited source');
 await writeFile(path.join(studio,'package-lock.json'),'{"revision":1}');await build();
 assert.deepEqual(await calls(),['ci','build','build','ci','build']);
 await rm(path.join(studio,'node_modules'),{recursive:true});await build();
 assert.deepEqual(await calls(),['ci','build','build','ci','build','ci','build']);
 await configure('build-b');await build('build-b');
 assert.deepEqual(await calls(),['ci','build','build','ci','build','ci','build','build'],
  'a second isolated build tree reuses node_modules and builds its own out-of-source dist');
 assert.equal(await readFile(path.join(distB,'index.html'),'utf8'),'edited source');
 await configure('build-shared',['-DARCH_STUDIO_OUTPUT_DIRECTORY='+path.join(root,'build-a','studio')]);
 await build('build-shared');
 assert.deepEqual(await calls(),['ci','build','build','ci','build','ci','build','build'],
  'an explicit shared output directory reuses both the install and the complete asset bundle');
 await writeFile(path.join(studio,'package-lock.json'),'{"revision":2}');
 await Promise.all([build('build-a'),build('build-b')]);
 const concurrent=(await calls()).slice(8);
 assert.equal(concurrent.filter(x=>x==='ci').length,1,'concurrent trees serialize one checkout install');
 assert.equal(concurrent.filter(x=>x==='build').length,2,'concurrent trees publish their own isolated bundles');
 await assert.rejects(access(path.join(studio,'dist')),{code:'ENOENT'});
 await assert.rejects(access(path.join(studio,'.local')),{code:'ENOENT'});
 const priorCiCount=(await calls()).filter(x=>x==='ci').length;
 await writeFile(path.join(studio,'fail-install'),'fail');await writeFile(path.join(studio,'package-lock.json'),'{"revision":3}');
 await assert.rejects(build(),/Command failed/);
 await rm(path.join(studio,'fail-install'));await build();
 assert.equal((await calls()).filter(x=>x==='ci').length,priorCiCount+2,'failed install is retried');
 await writeFile(path.join(studio,'fail-build'),'fail');
 await writeFile(path.join(studio,'src','example.ts'),'next version');
 await assert.rejects(build(),/Command failed/);
 assert.equal(await readFile(path.join(distA,'index.html'),'utf8'),'edited source',
  'a rejected build cannot publish its partial output');
 await rm(path.join(studio,'fail-build'));await build('build-b');
 assert.equal(await readFile(path.join(distB,'index.html'),'utf8'),'next version');
 await build('build-a');
 assert.equal(await readFile(path.join(distA,'index.html'),'utf8'),'next version');
 await rm(path.join(distA,'bundle.js'));await build();
 assert.equal(await readFile(path.join(distA,'bundle.js'),'utf8'),'compiled');
 await writeFile(path.join(distA,'bundle.js'),'damaged');await build();
 assert.equal(await readFile(path.join(distA,'bundle.js'),'utf8'),'compiled');
 const stamp=path.join(distA,'.arch-assets');
 for(const broken of ['', 'truncated']) {
  await writeFile(stamp,broken);await build();
  const fields=(await readFile(stamp,'utf8')).trimEnd().split(/\r?\n/);
  assert.equal(fields.length,2);
  for(const digest of fields)assert.match(digest,/^[0-9a-f]{64}$/);
 }
 await mkdir(path.join(studio,'public'));
 await writeFile(path.join(studio,'public/logo.txt'),'untracked icon');await build();
 assert.equal(await readFile(path.join(distA,'logo.txt'),'utf8'),'untracked icon');
 const published=await calls();
 await writeFile(path.join(studio,'.env.production'),'VITE_ARCH_NAME=example');await build();
 assert.deepEqual((await calls()).slice(published.length),['build']);
 const repaired=await calls();await build('build-shared');assert.deepEqual(await calls(),repaired);
 await assert.rejects(access(path.join(studio,'dist')),{code:'ENOENT'});
 await assert.rejects(access(path.join(studio,'.local')),{code:'ENOENT'});
});

test('Linux tool manifest parser rejects relative paths, unknown keys and invalid overrides',async()=>{
 assert.equal(await loadLinuxToolsFromEnvironment({}),undefined);
 assert.deepEqual(parseLinuxTools('{"cmake":"/usr/bin/cmake","ninja":"/usr/bin/ninja"}'),{cmake:'/usr/bin/cmake',ninja:'/usr/bin/ninja'});
 for(const invalid of ['not-json','{}','{"cmake":"cmake"}','{"cmake":"/usr/bin/cmake","extra":"/bin/sh"}','{"cmake":"/usr/bin/cmake\\u0000"}'])
  assert.throws(()=>parseLinuxTools(invalid));
 await assert.rejects(loadLinuxToolsFromEnvironment({ARCH_STUDIO_LINUX_TOOLS_FILE:'relative.json'}),/absolute local/);
});

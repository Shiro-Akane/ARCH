import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { tmpdir } from 'node:os';
import { createHostServer, listenLocal } from '../host/server.ts';
import { openProject } from '../host/project.ts';
import { LOCAL_CPU_PROFILE_ID } from '../host/localBuildProfile.ts';
import { profileFingerprint } from '../host/buildProfile.ts';
import { existingBuildProfile, validateExistingBuildProfile } from '../host/existingBuildProfile.ts';
import { hydroChoices, hydroFromCache, hydroDefinitions } from '../host/hydroCache.ts';
import { compiledHydro } from '../src/host/hydroBuild.ts';
import { validateConfigureStatus } from '../src/host/ConfigureAdapter.ts';
import type { SchemaResponse } from '../src/host/configurationContracts.ts';
import { PROTOCOL_VERSION } from '../src/host/contracts.ts';

test('CUDA profiles preserve the backend, including BOTH with host-only SRHD',()=>{
    const choices = hydroChoices('selected','cuda');
    assert.deepEqual(choices.map(c=>hydroDefinitions(c.build)),[
        {ARCH_HYDRO_MODELS:'NEWTONIAN'},
        {ARCH_HYDRO_MODELS:'SRHD',ARCH_ENABLE_SRHD_CUDA:'ON'},
        {ARCH_HYDRO_MODELS:'BOTH',ARCH_ENABLE_SRHD_CUDA:'ON'},
        {ARCH_HYDRO_MODELS:'BOTH',ARCH_ENABLE_SRHD_CUDA:'OFF'}
    ]);
    const cache = 'ARCH_HYDRO_MODELS:STRING=BOTH\r\nARCH_ENABLE_CUDA:BOOL=ON\r\nARCH_ENABLE_SRHD_CUDA:BOOL=OFF\r\n';
    assert.deepEqual(hydroFromCache(cache,'cuda'),choices[3].build);
    assert.equal(hydroFromCache('','cpu'),undefined);
    assert.throws(()=>hydroFromCache(cache,'cpu'));
    for (const invalid of [cache+cache,cache.replace('BOTH','SRHD'),cache.replace('BOTH','INVALID'),
        cache.replace('STRING','UNINITIALIZED'),cache.replace('OFF','opaque')])
        assert.throws(()=>hydroFromCache(invalid,'cuda'));
    const status = {protocolVersion:PROTOCOL_VERSION,projectId:'p',active:false,profileId:'selected',choices};
    assert.deepEqual(validateConfigureStatus(status,'p').choices,choices);
    for (const invalid of [choices.concat(choices),[{id:'foreign',build:{models:'SRHD'}}],
        [{id:'selected-injected',build:{models:'SRHD',script:'x'}}]])
        assert.throws(()=>validateConfigureStatus({...status,choices:invalid},'p'));
});

test('schema capabilities must match the selected executable and project',()=>{
    const capabilities=(n:boolean,s:boolean,d?:boolean)=>({
        projectId:'p',binarySha256:'a'.repeat(64),core:{parameters:[{key:'hydro_model',options:{
            srhdCudaAvailable:d,choices:[{value:'newtonian',available:n},{value:'srhd',available:s}]
        }}]}
    }) as unknown as SchemaResponse;
    const digest='a'.repeat(64);
    assert.equal(compiledHydro(capabilities(true,true,true),'p',digest)?.models,'BOTH');
    assert.equal(compiledHydro(capabilities(false,true,false),'p',digest)?.device,false);
    assert.equal(compiledHydro(capabilities(false,true),'p',digest)?.device,undefined);
    for(const item of [capabilities(false,false),capabilities(true,false,true)])
        assert.equal(compiledHydro(item,'p',digest),undefined);
    assert.equal(compiledHydro(capabilities(true,false),'p','b'.repeat(64)),undefined);
    assert.equal(compiledHydro(capabilities(true,false),'other',digest),undefined);
});

// Exercise actual CMake, File API, cache ownership and loopback validation.
// This small project makes no claim about the scientific executable.
const source = [
    'cmake_minimum_required(VERSION 3.20)',
    'project(ControlledHydro CXX)',
    'option(ARCH_ENABLE_CUDA "Device" OFF)',
    'set(ARCH_HYDRO_MODELS NEWTONIAN CACHE STRING "Set")',
    'file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/bin")',
    'add_executable(ARCH stub.cpp)',
    'set_target_properties(ARCH PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${ARCH_RUNTIME_OUTPUT_DIRECTORY}")',
].join('\n');

test('Configure accepts only Host IDs, verifies cache, and retains user files on model changes',
    {skip:process.platform!=='linux'},async()=>{
    const root=await mkdtemp(path.join(tmpdir(),'arch hydro switch-'));
    const work='# preserve comment\nhydro_model = srhd\nuse_diffusion = true\ncustom_knob = 27\n';
    try {
        await writeFile(path.join(root,'CMakeLists.txt'),source);
        await writeFile(path.join(root,'stub.cpp'),'int main(){return 0;}\n');
        await writeFile(path.join(root,'CMakePresets.json'),'{"version":1}');
        await writeFile(path.join(root,'saved.par'),work);
        const reader=await openProject({project:root,buildProfile:LOCAL_CPU_PROFILE_ID,config:'saved.par'});
        const projectId=reader.snapshot().session.projectId, profile=reader.build!.profile;
        const server=createHostServer(reader,'http://127.0.0.1:5173');
        await listenLocal(server,0);
        try {
            const address=server.address();
            assert.ok(address&&typeof address!=='string');
            const url='http://127.0.0.1:'+address.port+'/api/configure';
            const headers={Origin:'http://127.0.0.1:5173','X-ARCH-Studio':'1',
                'X-ARCH-Protocol':PROTOCOL_VERSION,'Content-Type':'application/json'};
            const post=(profileId:string,extra={})=>fetch(url,{method:'POST',headers,body:JSON.stringify({projectId,profileId,...extra})});
            const choices=reader.configure!.snapshot().choices;
            assert.equal(choices.length,3);
            const id=choices[2].id;
            for(const bad of [id+'-HOST',id+' -S other','BOTH','-DARCH_HYDRO_MODELS=SRHD'])
                assert.equal((await post(bad)).status,400);
            assert.equal((await post(id,{definitions:{ARCH_ENABLE_CUDA:'ON'}})).status,400);
            const run=async (selected:string)=>{
                assert.equal((await post(selected)).status,202);
                for(let i=0;i<500 && reader.configure!.isActive();++i)
                    await new Promise(resolve=>setTimeout(resolve,20));
                const response=await fetch(url+'/status',{headers});
                const result=validateConfigureStatus(await response.json(),projectId);
                assert.equal(result.active,false);
                assert.equal(result.latest?.state,'succeeded',result.latest?.error);
                assert.equal(result.latest?.requestedProfileId,selected);
                assert.deepEqual(result.latest?.hydro,profile.hydro);
            };
            await run(id);
            assert.deepEqual(profile.hydro,{models:'BOTH'});
            const before=profileFingerprint(profile);
            const adopted=await existingBuildProfile(root,profile.buildDirRelative);
            assert.deepEqual(adopted.build.hydro,profile.hydro);
            assert.deepEqual(adopted.configure.definitions,{});
            const cache=await readFile(path.join(root,profile.buildDirRelative,'CMakeCache.txt'),'utf8');
            const tools={cmake:/^CMAKE_COMMAND:[^=]+=(.+)$/m.exec(cache)![1],
                ninja:/^CMAKE_MAKE_PROGRAM:[^=]+=(.+)$/m.exec(cache)![1]};
            const site=await existingBuildProfile(root,profile.buildDirRelative,undefined,undefined,tools);
            assert.equal(site.configure.hydroBackend,'cpu');
            const fixed=await openProject({project:root,buildProfile:site.build.id,
                trustedBuildProfile:site.build,configureProfile:site.configure});
            assert.equal(fixed.configure!.snapshot().choices.length,0);
            assert.deepEqual(fixed.build!.profile.hydro,{models:'BOTH'});
            await fixed.configure!.shutdown();
            await run(LOCAL_CPU_PROFILE_ID);
            assert.equal(profileFingerprint(profile),before);
            await run(choices[1].id);
            assert.deepEqual(profile.hydro,{models:'SRHD'});
            assert.notEqual(profileFingerprint(profile),before);
            await assert.rejects(validateExistingBuildProfile(root,adopted.build),/changed/);
            const reopened=await openProject({project:root,buildProfile:LOCAL_CPU_PROFILE_ID});
            assert.deepEqual(reopened.build!.profile.hydro,profile.hydro);
            assert.equal((await reopened.build!.validate()).configured,true);
            await reopened.configure!.shutdown();
            await run(choices[0].id);
            assert.deepEqual(profile.hydro,{models:'NEWTONIAN'});
            assert.equal(await readFile(path.join(root,'saved.par'),'utf8'),work);
            assert.equal(reader.build!.snapshot().lastSuccessfulBuild,undefined);
        } finally {
            await reader.configure!.shutdown();
            await new Promise<void>(resolve=>server.close(()=>resolve()));
        }
    } finally { await rm(root,{recursive:true,force:true}); }
});

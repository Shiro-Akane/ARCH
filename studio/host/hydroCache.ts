/** Model selection never changes the toolchain, directory, or CUDA backend.
 * Local users choose one of a bounded set of recipes owned by the Host.
 */
import { readFile, stat } from 'node:fs/promises';
import { checkedPath } from './files.ts';
import { validHydro } from '../src/host/hydroBuild.ts';
import type { HydroBuild, HydroChoice } from '../src/host/hydroBuild.ts';

export type HydroBackend = 'cpu' | 'cuda';
export function hydroChoices(id: string, backend: HydroBackend): HydroChoice[] {
    const cuda = backend === 'cuda';
    const choices: HydroBuild[] = [{models:'NEWTONIAN'}];
    for (const models of ['SRHD','BOTH'] as const)
        choices.push(cuda ? {models,srhdCuda:true} : {models});
    if (cuda) choices.push({models:'BOTH',srhdCuda:false});
    return choices.map(build=>({id:id+'-'+build.models+(build.srhdCuda===false?'-HOST':''),build}));
}

export function hydroDefinitions(build: HydroBuild) {
    return { ARCH_HYDRO_MODELS:build.models,
        ...(build.srhdCuda === undefined ? {} : {ARCH_ENABLE_SRHD_CUDA:build.srhdCuda?'ON':'OFF'}) };
}

function entry(cache: string, key: string, type: string) {
    const values = cache.split(/\r?\n/).filter(s=>s.startsWith(key+':'));
    if (!values.length) return;
    const prefix = key+':'+type+'=';
    if (values.length !== 1 || !values[0].startsWith(prefix))
        throw Error('Expected one typed CMake cache entry for '+key+'.');
    return values[0].slice(prefix.length);
}
function flag(cache: string, name: string) {
    const raw = entry(cache,name,'BOOL')?.toUpperCase();
    if (raw && ['ON','YES','TRUE','1'].includes(raw)) return true;
    if (raw && ['OFF','NO','FALSE','0'].includes(raw)) return false;
    throw Error('Check the CMake cache setting for '+name+'.');
}

export function hydroFromCache(cache: string, backend: HydroBackend): HydroBuild | undefined {
    const models = entry(cache,'ARCH_HYDRO_MODELS','STRING');
    if (models === undefined) return; // A tree from before model selection.
    const cuda = flag(cache,'ARCH_ENABLE_CUDA');
    if (cuda !== (backend === 'cuda'))
        throw Error('The CMake backend changed. Reopen the matching CPU or CUDA project.');
    const result = cuda && models !== 'NEWTONIAN'
        ? {models,srhdCuda:flag(cache,'ARCH_ENABLE_SRHD_CUDA')} : {models};
    if (!validHydro(result)) throw Error('Unsupported ARCH_HYDRO_MODELS or SRHD device combination.');
    return result;
}

export async function configuredHydro(root: string, dir: string, backend: HydroBackend) {
    const file = await checkedPath(root,dir+'/CMakeCache.txt');
    const info = await stat(file);
    if (!info.isFile() || info.size>2*1024*1024) throw Error('CMake cache exceeds the read budget.');
    return hydroFromCache(await readFile(file,'utf8'),backend);
}

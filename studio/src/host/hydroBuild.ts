/** The selected CMake recipe and the running executable answer different
 * questions. Always scope the latter to the schema of that exact binary.
 */
import type { SchemaResponse } from './configurationContracts.ts';

export const hydroSets = ['NEWTONIAN','SRHD','BOTH'] as const;
export type HydroBuild = {
    models: (typeof hydroSets)[number];
    /** Present only for a CUDA tree that includes SRHD. */
    srhdCuda?: boolean;
};
export type HydroChoice = { id: string; build: HydroBuild };

export function validHydro(x: unknown): x is HydroBuild {
    if (x === null || typeof x !== 'object') return false;
    const v = x as Record<string, unknown>;
    return hydroSets.some(name => name === v.models)
        && Object.keys(v).every(k => k === 'models' || k === 'srhdCuda')
        && (v.srhdCuda === undefined || (v.models !== 'NEWTONIAN' && typeof v.srhdCuda === 'boolean'))
        && !(v.models === 'SRHD' && v.srhdCuda === false);
}

export function hydroLabel(build: HydroBuild) {
    const set = build.models === 'BOTH' ? 'Newtonian + SRHD'
        : build.models === 'NEWTONIAN' ? 'Newtonian' : 'SRHD';
    return set + (build.srhdCuda === undefined ? '' : build.srhdCuda ? ' · SRHD CUDA' : ' · SRHD on CPU');
}

export function compiledHydro(schema: SchemaResponse | null, projectId?: string, digest?: string) {
    if (!schema || !digest || schema.projectId !== projectId || schema.binarySha256 !== digest) return;
    const options = schema.core.parameters.find(p=>p.key==='hydro_model')?.options;
    if (!options || !Array.isArray(options.choices)) return;
    const choices = options.choices;
    const availability = (key: string) => {
        const found = choices.filter((c:unknown)=>c && typeof c==='object' && 'value' in c && c.value===key);
        return found?.length === 1 ? found[0].available : undefined;
    };
    const newtonian = availability('newtonian'), srhd = availability('srhd');
    if (typeof newtonian !== 'boolean' || typeof srhd !== 'boolean' || !(newtonian || srhd)) return;
    const models = newtonian ? srhd ? 'BOTH' : 'NEWTONIAN' : 'SRHD';
    const device = options.srhdCudaAvailable;
    if (device !== undefined && (typeof device !== 'boolean' || device && !srhd)) return;
    const label = hydroLabel({models});
    return {models, device, label: label + (!srhd ? '' : device === true ? ' · SRHD CUDA'
        : device === false ? ' · SRHD on CPU' : ' · SRHD device unknown')};
}

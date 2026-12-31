/** Identity of one retained frame and its x-fastest display bins. No history
 * of raw plotfiles, paths or textures is persisted across Studio sessions.
 */
import type { AuditResponse } from '../host/plotfileAudit.ts';
import type { PreviewIdentity, RealPreviewData } from '../host/previewContracts.ts';
import type { Box3, Chord, Triple, VolumeRequest, VolumeResult } from '../host/plotfileVolume.ts';
import { axes3, triple, viewBox, volumeFields } from '../host/plotfileVolume.ts';
import type { VolumeField, VolumeGrid } from './initVolume.ts';

export interface InitReference {
    identity: PreviewIdentity;
    data: RealPreviewData;
    field: VolumeField;
}

export interface PlotFrame {
    source: AuditResponse;
    selection: VolumeRequest;
    grid: VolumeGrid;
    field: VolumeField;
    bounds: Box3;
    extrema: [number,number];
    highest: number;
    index?: number;
}

export function frameKey(source: AuditResponse, query: VolumeRequest, index?: number) {
    const a = source.audit, meta = a.candidateSourceIdentity;
    const declaration = a.fields.find(f => f.name === query.field)?.declaration;
    return JSON.stringify([source.projectId, source.relativePath, a.schemaVersion, a.file.sha256,
        meta?.version, meta?.runId, index, a.time, query.field, declaration, query.size, query.window]);
}

export function makeFrame(source: AuditResponse, { info, values }: VolumeResult, index?: number): PlotFrame {
    const selection = info.query;
    const scalar = volumeFields(source.audit).find(f => f.name === selection.field);
    if (!scalar || !values.length || selection.ray) throw Error('Expected a declared scalar display.');
    const bounds = viewBox(info.domain, selection.window);
    const shape = [...selection.size].reverse();
    const axes = axes3.map(a => {
        const n = selection.size[a];
        const step = (bounds.hi[a] - bounds.lo[a])/n;
        return { name:'x'+(a+1), unit:'cm',
            values: Array.from({length:n}, (_,i) => bounds.lo[a] + (i+.5)*step) };
    });
    const grid: VolumeGrid = { source: 'leaf-means', sampling: { count: values.length, shape }, axes };
    let min=Infinity, max=-Infinity;
    for (const v of values) { min=Math.min(min,v); max=Math.max(max,v); }
    const field = { key: scalar.name, displayName: scalar.name, unit: scalar.unit,
        min, max, values: Array.from(values) };
    return { source, selection, grid, field, bounds, highest: info.highestLevel, extrema: info.extrema, index };
}

export interface FrameSelection {
    frame: PlotFrame;
    selected: number;
}

// A cursor denotes the centre of a physical display bin. Retain it across
// publications only within the same run and the same spatial sampling.
export function selectFrame(frame: PlotFrame, previous?: FrameSelection): FrameSelection {
    const { source, selection: { size }, bounds } = frame;
    const old = previous?.frame;
    const run = source.audit.candidateSourceIdentity?.runId;
    if (previous && old && run && old.source.projectId === source.projectId
        && old.source.audit.candidateSourceIdentity?.runId === run
        && axes3.every(a => size[a] === old.selection.size[a]
            && bounds.lo[a] === old.bounds.lo[a] && bounds.hi[a] === old.bounds.hi[a]))
        return { frame, selected: previous.selected };
    const [nx,ny,nz] = size;
    return { frame, selected: Math.floor(nx/2) + nx*(Math.floor(ny/2) + ny*Math.floor(nz/2)) };
}

export function comparisonIssue({ source, selection, bounds, field }: PlotFrame, pin?: InitReference) {
    if (!pin) return 'Pin a 3D scalar in Initial State to compare with this frame.';
    const id = source.audit.candidateSourceIdentity;
    if (pin.identity.projectId !== source.projectId || id?.caseId !== pin.identity.caseId
        || id.binarySha256 !== pin.identity.binarySha256 || id.rawConfigSha256 !== pin.identity.configRevision)
        return 'Comparison requires the same project, case, executable and exact input bytes.';
    if (field.key !== pin.field.key || !field.unit || field.unit !== pin.field.unit)
        return 'Select the same scalar and unit as the pinned Init view.';
    for (const a of axes3) {
        const axis = pin.data.axes[a], x = axis.values;
        const dx = (bounds.hi[a]-bounds.lo[a])/x.length;
        const tolerance = 64 * Number.EPSILON * Math.max(Math.abs(bounds.lo[a]), Math.abs(bounds.hi[a]), dx);
        if (axis.unit !== 'cm' || selection.window.lo[a] !== 0 || selection.window.hi[a] !== 1
            || x.some((v,i) => Math.abs(v-(bounds.lo[a]+(i+.5)*dx)) > tolerance))
            return 'Comparison requires the full domain and matching physical bounds.';
    }
}

export function onSegment(chord: Chord, fraction: number): Triple {
    return triple(a => fraction === 1 ? chord.end[a] : fraction === 0 ? chord.start[a]
        : chord.start[a]+fraction*(chord.end[a]-chord.start[a]));
}

export function sliceBasis(size: Triple, axis: number, selected: number) {
    const horizontal = axis === 0 ? 1 : 0, vertical = axis === 2 ? 1 : 2;
    const stride: Triple = [1,size[0],size[0]*size[1]];
    const position = triple(i => Math.floor(selected/stride[i])%size[i]);
    const width=size[horizontal], height=size[vertical];
    return { horizontal, vertical, width, height, position,
        index: (x:number,y:number) => position[axis]*stride[axis] + x*stride[horizontal]+y*stride[vertical],
        move: (a:number, v:number) => selected + (v-position[a])*stride[a] };
}

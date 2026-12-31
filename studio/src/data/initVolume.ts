/**
 * Both displays use x1-fastest bins with piecewise-constant values. Picking
 * a Plotfile bin selects a mean. Native point lookup uses its own reader.
 */
import type { RealPreviewData, RealPreviewResult } from '../host/previewContracts.ts';

export type Vec3 = [number, number, number];
export type VolumeField = RealPreviewData['fields'][number];
export interface VolumeGrid {
    sampling: Pick<RealPreviewData['sampling'], 'count' | 'shape'>;
    axes: RealPreviewData['axes'];
    source?: 'leaf-means';
}
export interface VolumeStyle {
    mode: 'maximum' | 'opacity';
    opacity: number;
    threshold: number;
}
export interface Camera {
    yaw: number;
    pitch: number;
    zoom: number;
    clipAxis: number;
    clip: number;
}

const coordinates = [0, 1, 2] as const;
const scalarKeys = new Set(['DENS', 'PRES', 'TEMP', 'ENER', 'EINT']);

export function volumeEligible(data: RealPreviewData, key: string) {
    return data.dimension === 3 && data.kind === 'volume' && scalarKeys.has(key)
        && data.coordinates?.geometry === 'cartesian'
        && data.coordinates.representation === 'spatial-samples'
        && data.sampling.kind === 'uniform' && data.sampling.position === 'bin-center'
        && data.sampling.valueLocation === 'init-sample' && data.sampling.order === 'x1-fastest';
}

/** A flat index survives a field refresh only on the same registered grid. */
export function retainInitSample(previous: RealPreviewResult | undefined, next: RealPreviewResult, index: number | null) {
    const a = previous?.core.data, b = next.core.data;
    if (!previous || !a || !b || index === null || !Number.isInteger(index) || index < 0 || index >= b.sampling.count
        || previous.identity.projectId !== next.identity.projectId || previous.identity.caseId !== next.identity.caseId
        || a.dimension !== b.dimension || a.kind !== b.kind || a.sampling.order !== b.sampling.order
        || a.coordinates?.geometry !== b.coordinates?.geometry
        || a.coordinates?.representation !== b.coordinates?.representation
        || a.coordinates?.basis !== b.coordinates?.basis
        || a.sampling.shape.some((n,i) => n !== b.sampling.shape[i])
        || JSON.stringify(a.sampling.fixedCoordinates) !== JSON.stringify(b.sampling.fixedCoordinates)
        || a.axes.some((axis,i) => axis.name !== b.axes[i].name || axis.unit !== b.axes[i].unit
            || axis.values.some((x,j) => x !== b.axes[i].values[j]))) return null;
    return index;
}

function triple(get: (axis: number) => number): Vec3 {
    return [get(0), get(1), get(2)];
}

export function volumeGeometry(data: VolumeGrid) {
    const { shape, count } = data.sampling;
    if (shape.length !== 3 || shape.some(n => !Number.isInteger(n) || n < 2 || n > 64)
        || count > (data.source === 'leaf-means' ? 64**3 : 32768) || count !== shape[0] * shape[1] * shape[2] || data.axes.length !== 3)
        throw new Error('The volume exceeds its sampling limits or has an invalid shape.');
    const size = triple(i => shape[2 - i]);
    const spacing = triple(i => {
        const { values, unit } = data.axes[i];
        const step = (values[size[i] - 1] - values[0]) / (size[i] - 1);
        if (unit !== 'cm' || values.length !== size[i] || !Number.isFinite(step) || step <= 0
            || values.some((value, j) => !Number.isFinite(value) || (j > 0 && value <= values[j - 1])
                || Math.abs(value - (values[0] + step * j)) > 32 * Number.EPSILON
                   * Math.max(Math.abs(values[0]), Math.abs(values[size[i] - 1]), step)))
            throw new Error('Volume rendering requires uniformly spaced Cartesian sample centres in cm.');
        return step;
    });
    const physical = triple(i => size[i] * spacing[i]);
    const scale = Math.max(...physical);
    const span = triple(i => physical[i] / scale);
    if (!Number.isFinite(scale) || Math.min(...span) < 1e-4)
        throw new Error('The aspect ratio exceeds the reliable display precision. Use the native slices.');
    return { size, spacing, scale, span };
}
export type VolumeGeometry = ReturnType<typeof volumeGeometry>;

/** Display range is independent of the raw field. Negative texels mark log exclusions. */
export function displayVolume(field: VolumeField, log: boolean, fixed?: [number, number]) {
    const lower = fixed?.[0] ?? (log ? field.values.reduce((m, x) => x > 0 ? Math.min(x, m) : m, Infinity) : field.min);
    const upper = fixed?.[1] ?? field.max;
    if (log && field.max <= 0) throw new Error('Log scale requires a positive sample. Choose Linear.');
    if (![lower, upper, upper - lower].every(Number.isFinite) || upper < lower || (fixed && lower === upper)
        || (log && lower <= 0))
        throw new Error('Choose finite, increasing colour limits. Log scale needs a positive lower limit.');
    const lift = (v: number) => log ? Math.log(v) : v;
    const base = lift(lower), range = lift(upper) - base;
    if (lower !== upper && !(range > 0))
        throw new Error('The colour range is too narrow. Widen the limits or choose Linear.');
    let below = 0, above = 0, masked = 0;
    const texture = Float32Array.from(field.values, value => {
        if (!Number.isFinite(value)) throw new Error('The selected field contains a non-finite value.');
        if (log && value <= 0) { masked++; return -1; }
        if (value < lower) { below++; return 0; }
        if (value > upper) { above++; return 1; }
        return range === 0 ? 1 : (lift(value) - base) / range;
    });
    return { lower, upper, texture, below, above, masked };
}
export type VolumeDisplay = ReturnType<typeof displayVolume>;

export const initialCamera: Camera = { yaw: -0.55, pitch: 0.38, zoom: 1, clipAxis: 2, clip: 1 };

/** Unit camera basis, with world lengths expressed as fractions of the longest side. */
export function volumeView({ span, size }: VolumeGeometry, camera: Camera, aspect: number) {
    const { yaw, pitch, zoom, clipAxis, clip } = camera;
    // Remove the trigonometric residual at an exact quarter turn without
    // classifying shallow but nonzero incidence angles as parallel.
    const sine = (a: number) => a % Math.PI === 0 ? 0 : Math.sin(a);
    const cosine = (a: number) => Math.abs(a % Math.PI) === Math.PI/2 ? 0 : Math.cos(a);
    const right: Vec3 = [cosine(yaw), sine(yaw), 0];
    const up: Vec3 = [-sine(yaw)*sine(pitch), cosine(yaw)*sine(pitch), cosine(pitch)];
    const direction: Vec3 = [-sine(yaw)*cosine(pitch), cosine(yaw)*cosine(pitch), -sine(pitch)];
    const projected = (axis: Vec3) => span.reduce((total, s, i) => total + s * Math.abs(axis[i]), 0);
    const height = Math.max(projected(up), projected(right) / aspect) * 1.14 / zoom;
    const width = height * aspect;
    const lower = triple(i => -span[i] / 2);
    const upper = triple(i => span[i] * ((i === clipAxis ? clip : 1) - 0.5));
    // Interior faces belong to the higher bin. A ray lying on the outer
    // clipped face instead belongs to the final bin with positive width.
    const lastVisible = triple(i => {
        if (i !== clipAxis) return size[i] - 1;
        const bin = Math.floor(clip * size[i]);
        return clip <= bin / size[i] ? bin - 1 : bin;
    });
    return { right, up, direction, height, width, lower, upper, lastVisible };
}
export type VolumeView = ReturnType<typeof volumeView>;

export interface RaySegment {
    index: number;
    start: number;
    end: number;
}

/**
 * Intersect the clipped box then traverse bin faces along the selected ray.
 * u,v are fractional screen coordinates from the top left. Simultaneous edge
 * crossings advance all tied axes. Distances from the entry point are in cm.
 */
function clipRay(view: VolumeView, u: number, v: number) {
    const { lower, upper, direction, right, up, width, height } = view;
    const origin = triple(i => (u - 0.5) * width * right[i] + (0.5 - v) * height * up[i]);
    let entry = -Infinity, exit = Infinity;
    for (const i of coordinates) {
        if (direction[i] === 0) {
            if (origin[i] < lower[i] || origin[i] > upper[i]) return;
        } else {
            const a = (lower[i] - origin[i]) / direction[i], b = (upper[i] - origin[i]) / direction[i];
            entry = Math.max(entry, Math.min(a, b));
            exit = Math.min(exit, Math.max(a, b));
        }
    }
    if (exit > entry) return { entry, exit, origin };
}

/** Reuse the screen ray itself for a native chord. Only clamp endpoint
 * roundoff. Never extend the displayed path through a clipped-away slab.
 */
export function worldRay(view: VolumeView, { span }: VolumeGeometry, box: { lo: Vec3; hi: Vec3 },
                         u: number, v: number) {
    const ray = clipRay(view, u, v);
    if (!ray) return;
    const point = (t: number) => triple(i => {
        const x = ray.origin[i] + t*view.direction[i];
        const fraction = (Math.max(view.lower[i], Math.min(view.upper[i], x)) - view.lower[i]) / span[i];
        const value = box.lo[i] + fraction*(box.hi[i] - box.lo[i]);
        return Math.min(box.hi[i], Math.max(box.lo[i], value));
    });
    return { start: point(ray.entry), end: point(ray.exit) };
}

export function traceInitRay(geometry: VolumeGeometry, view: VolumeView, u: number, v: number) {
    const { scale, span, size } = geometry;
    const { lower, direction, lastVisible } = view;
    const segments: RaySegment[] = [];
    const clipped = clipRay(view, u, v);
    if (!clipped) return segments;
    const { entry, exit, origin } = clipped;
    // Compare event times at the precision of the slab and face calculations.
    // Merge tied events rather than removing short bins after integration.
    const tie = 8 * Number.EPSILON * Math.max(Math.abs(entry), Math.abs(exit));
    const step = triple(i => Math.sign(direction[i]));
    const cell = triple(i => {
        const atEntry = (origin[i] + entry * direction[i] - lower[i]) * size[i] / span[i];
        const first = step[i] < 0 ? Math.ceil(atEntry) - 1 : Math.floor(atEntry);
        return Math.min(lastVisible[i], Math.max(0, first));
    });
    const face = (i: number) => !step[i] ? Infinity :
        (((cell[i] + (step[i] > 0 ? 1 : 0)) - size[i]/2) * span[i] / size[i] - origin[i]) / direction[i];
    const next = triple(face);
    let t = entry;
    while (t < exit) {
        const crossing = Math.min(...next);
        const end = crossing >= exit - tie ? exit : crossing <= entry + tie ? entry : crossing;
        const startCm = (t - entry) * scale, endCm = (end - entry) * scale;
        if (endCm > startCm) segments.push({ index: (cell[2] * size[1] + cell[1]) * size[0] + cell[0],
            start: startCm, end: endCm });
        if (end >= exit) break;
        for (const i of coordinates) {
            if (next[i] > end + tie) continue;
            cell[i] += step[i];
            if (cell[i] < 0 || cell[i] > lastVisible[i]) return segments;
            next[i] = face(i);
        }
        t = Math.max(t, end);
    }
    return segments;
}

export type PickMode = 'maximum' | 'threshold' | 'manual';
/** Fraction along the clipped chord. The display marker and the native
 * point query must refer to the same depth, even within a single bin.
 */
export function probeDepth(bin: RaySegment, length: number, mode: PickMode, depth: number) {
    return mode === 'manual' ? depth : (bin.start + bin.end) / (2 * length);
}

export function pickInitSample(segments: RaySegment[], field: VolumeField, display: VolumeDisplay,
    mode: PickMode, threshold: number, depth: number) {
    if (!segments.length) return;
    if (mode === 'manual') {
        const distance = depth * segments[segments.length - 1].end;
        return segments.find(s => s.end > distance) ?? segments[segments.length - 1];
    }
    // Match uniform1f and the R32F display texture at threshold boundaries.
    const cutoff = Math.fround(threshold);
    let best: RaySegment | undefined;
    for (const s of segments) {
        if (display.texture[s.index] < cutoff) continue;
        if (mode === 'threshold') return s;
        if (!best || field.values[s.index] > field.values[best.index]) best = s;
    }
    return best;
}

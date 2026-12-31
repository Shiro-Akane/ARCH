/** A bounded display query, separate from metadata and exact point evidence.
 * Axes here are physical x,y,z. The HDF dimensions are [block,z,y,x].
 * A ray is a clipped segment in cm; it never integrates the display texture.
 */
import type { PlotfileAudit } from './plotfileAudit.ts';
import { record } from './previewValidation.ts';

export type Triple = [number, number, number];
export interface Box3 { lo: Triple; hi: Triple }
export interface Chord { start: Triple; end: Triple }
export interface VolumeRequest {
    field: string;
    size: Triple;
    window: Box3; // fractions of the physical domain
    ray?: Chord;
}
export interface Column { length: number; integral: number; cells: number }
export interface VolumeInfo {
    version: 'arch-volume-1';
    query: VolumeRequest;
    domain: Box3;
    extrema: [number, number];
    nativeCells: number;
    highestLevel: number;
    column?: Column;
}
export interface VolumeResult { info: VolumeInfo; values: Float64Array }
export const axes3 = [0, 1, 2] as const;
export const triple = (get: (axis: number) => number): Triple => [get(0), get(1), get(2)];
export const product = (v: Triple) => v[0] * v[1] * v[2];
export const volumeCellCap = 524288;
export const volumeBlockCap = 8192;
const headerCap = 65536;
export const volumePacketCap = 4 + headerCap + 8 * 64 ** 3;
export const fullBox = (): Box3 => ({ lo: [0, 0, 0], hi: [1, 1, 1] });

function vector(raw: unknown): Triple {
    if (!Array.isArray(raw) || raw.length !== 3 || !axes3.every(i => Number.isFinite(raw[i])))
        throw Error('Expected three finite coordinates.');
    return triple(i => raw[i]);
}
function box(raw: unknown): Box3 {
    if (!record(raw) || Object.keys(raw).length !== 2) throw Error('Expected volume bounds.');
    const lo = vector(raw.lo), hi = vector(raw.hi);
    if (axes3.some(i => hi[i] <= lo[i] || !Number.isFinite(hi[i] - lo[i])))
        throw Error('Volume spans must be positive and finite.');
    return { lo, hi };
}

export function copyVolumeRequest(raw: unknown): VolumeRequest {
    if (!record(raw) || Object.keys(raw).some(k => !['size', 'field', 'ray', 'window'].includes(k))
        || typeof raw.field !== 'string' || !/^[A-Za-z0-9_]{1,64}$/.test(raw.field))
        throw Error('Expected one named scalar and a bounded volume request.');
    const size = vector(raw.size), window = box(raw.window);
    if (size.some(n => !Number.isInteger(n) || n < 2 || n > 64)
        || axes3.some(i => window.lo[i] < 0 || window.hi[i] > 1))
        throw Error('Use 2 to 64 bins per axis and a window inside the unit box.');
    // A normalized face k/n can move by one ulp before translation
    // into bin coordinates. Limit this error to 1e-9 of a display bin.
    if (axes3.some(i => (window.hi[i]-window.lo[i])/size[i] < Number.EPSILON*1e9))
        throw Error('Window too narrow for binary64 display coordinates. Widen it or request fewer bins.');
    const query: VolumeRequest = { field: raw.field, size, window };
    if ('ray' in raw) {
        if (!record(raw.ray) || Object.keys(raw.ray).length !== 2) throw Error('Invalid volume ray.');
        const start = vector(raw.ray.start), end = vector(raw.ray.end);
        const length = Math.hypot(...triple(i => end[i] - start[i]));
        if (!(length > 0 && Number.isFinite(length))) throw Error('Invalid volume ray length.');
        query.ray = { start, end };
    }
    return query;
}

export function viewBox(domain: Box3, window: Box3): Box3 {
    function at(a: Triple) {
        return triple(i => a[i] === 1 ? domain.hi[i]
            : domain.lo[i] + a[i] * (domain.hi[i] - domain.lo[i]));
    }
    return box({ lo: at(window.lo), hi: at(window.hi) });
}

export function hasNativeVolume(audit: PlotfileAudit) {
    const native = audit.candidateNativeGrid;
    return audit.dimension === 3 && audit.geometry === 'cartesian'
        && audit.completion.state === 'complete'
        && audit.candidateSourceIdentity?.version === 'arch-plot-identity-1'
        && native?.version === 'arch-native-cartesian-1' && native.measureUnit === 'cm^3'
        && native.measureNormalization === 'full_volume' && audit.coordinates.units === 'cm';
}

export function volumeFields(audit: PlotfileAudit) {
    return audit.fields.filter(f => f.declaration?.version === 'arch-field-1'
        && f.declaration.basis === 'scalar' && f.declaration.meaning && f.declaration.unit
        && /^[A-Za-z0-9_]{1,64}$/.test(f.name));
}

export function validateVolume(result: unknown, values: Float64Array, request: VolumeRequest,
                               audit: PlotfileAudit): VolumeResult {
    const query = copyVolumeRequest(request);
    if (!hasNativeVolume(audit) || !volumeFields(audit).some(f => f.name === query.field)
        || !record(result) || result.version !== 'arch-volume-1'
        || JSON.stringify(copyVolumeRequest(result.query)) !== JSON.stringify(query)
        || result.nativeCells !== audit.cells || audit.cells > volumeCellCap || audit.blocks > volumeBlockCap
        || typeof result.highestLevel !== 'number' || !Number.isInteger(result.highestLevel)
        || result.highestLevel < 0 || result.highestLevel > 30)
        throw Error('Volume response does not match this formal native selection.');
    const domain = box(result.domain), view = viewBox(domain, query.window);
    const extrema = result.extrema;
    if (!Array.isArray(extrema) || extrema.length !== 2 || !extrema.every(Number.isFinite)
        || extrema[1] < extrema[0]) throw Error('Invalid native volume extrema.');
    const info: VolumeInfo = { version: 'arch-volume-1', query, domain, nativeCells: audit.cells,
        highestLevel: result.highestLevel, extrema: [extrema[0], extrema[1]] };
    if (query.ray) {
        const col = result.column, { start, end } = query.ray;
        if (!record(col) || values.length || typeof col.cells !== 'number' || !Number.isInteger(col.cells)
            || col.cells < 1 || col.cells > audit.cells || typeof col.integral !== 'number'
            || !Number.isFinite(col.integral) || typeof col.length !== 'number' || !Number.isFinite(col.length)
            || col.length <= 0 || axes3.some(i => start[i] < view.lo[i] || end[i] < view.lo[i]
                || start[i] > view.hi[i] || end[i] > view.hi[i])
            || Math.abs(col.length - Math.hypot(...triple(i => end[i] - start[i])))
                > 16 * Number.EPSILON * col.length) throw Error('Inconsistent native chord evidence.');
        info.column = { length: col.length, integral: col.integral, cells: col.cells };
    } else if (result.column !== undefined || values.length !== product(query.size)
        || !values.every(Number.isFinite)) throw Error('Incomplete volume field.');
    return { info, values };
}

// Framing is identical on the worker pipe and the HTTP route. Only selected
// bin means travel as little-endian FP64. Legacy JSON limits remain separate.
export function encodeVolume(header: unknown, values: Float64Array) {
    const meta = new TextEncoder().encode(JSON.stringify(header));
    if (meta.byteLength > headerCap || values.length > 64 ** 3)
        throw Error('Volume response exceeds the bounded binary channel.');
    const data = new Uint8Array(4 + meta.byteLength + values.byteLength);
    const view = new DataView(data.buffer);
    view.setUint32(0, meta.length);
    data.set(meta, 4);
    for (let i = 0; i < values.length; i++) view.setFloat64(4 + meta.length + i * 8, values[i], true);
    return data;
}

export function decodeVolume(bytes: Uint8Array) {
    if (bytes.length < 4 || bytes.length > volumePacketCap) throw Error('Invalid volume response size.');
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
    const n = view.getUint32(0), size = bytes.length - 4 - n;
    if (n > headerCap || size < 0 || size % 8 || size > 8 * 64 ** 3)
        throw Error('Invalid volume header or payload size.');
    const header: unknown = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes.subarray(4, 4+n)));
    if (!record(header)) throw Error('Missing volume response header.');
    const values = new Float64Array(size / 8);
    for (let i = 0; i < values.length; i++) values[i] = view.getFloat64(4+n+i*8, true);
    return { header, values };
}

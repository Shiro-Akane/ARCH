/** Volume-weighted display and a separate piecewise-constant line integral.
 * No spatial interpolation is applied to the stored scalar. The coverage
 * proof in nativeLeafGrid is required for both operations.
 */
import { axes3, copyVolumeRequest, product, triple, viewBox } from '../src/host/plotfileVolume.ts';
import type { Box3, Chord, Column, Triple, VolumeRequest, VolumeResult } from '../src/host/plotfileVolume.ts';
import { nativeAxisContains } from '../src/host/plotfilePoint.ts';
import { validateLeafGrid } from './nativeLeafGrid.ts';
import type { LeafGrid } from './nativeLeafGrid.ts';

const maxOverlaps = 4_194_304;
const maxIntervals = 65536;

function accumulate(sum: Float64Array, carry: Float64Array, i: number, x: number) {
    const s = sum[i], t = s + x;
    carry[i] += Math.abs(s) >= Math.abs(x) ? (s-t)+x : (x-t)+s;
    sum[i] = t;
}

function meanField(grid: LeafGrid, field: Float64Array, query: VolumeRequest) {
    const { size, window } = query, count = product(size);
    const values = new Float64Array(count), weights = new Float64Array(count);
    const scale = new Float64Array(count);
    const dv = new Float64Array(count), dw = new Float64Array(count);
    const { shape, roots, level, logical } = grid;
    const per = product(shape), stride = [1, shape[0], shape[0] * shape[1]];
    const first: Triple = [0,0,0], last: Triple = [0,0,0], lo: Triple = [0,0,0], hi: Triple = [0,0,0];
    const span = triple(a => window.hi[a]-window.lo[a]);
    const overlap = (a: number, b: number) => Math.min(b+1,hi[a])-Math.max(b,lo[a]);
    let work = 0;
    for (let b=0; b<level.length; b++) {
        // A physical cell's translated lower and upper coordinates can lose
        // bits in subtraction. Use its verified logical fractions for bins.
        const cells = triple(a => roots[a] * 2 ** level[b] * shape[a]);
        for (let j=0; j<per; j++) {
            let visits = 1;
            for (const a of axes3) {
                const k = logical[a][b]*shape[a] + Math.floor(j/stride[a])%shape[a];
                lo[a] = (k/cells[a]-window.lo[a]) / span[a] * size[a];
                hi[a] = ((k+1)/cells[a]-window.lo[a]) / span[a] * size[a];
                first[a] = Math.max(0,Math.floor(lo[a]));
                last[a] = Math.min(size[a],Math.ceil(hi[a]));
                if (last[a] <= first[a]) { visits = 0; break; }
                visits *= last[a]-first[a];
            }
            if (visits === 0) continue;
            work += visits;
            if (work > maxOverlaps) throw Error('Too many volume overlaps. Reduce resolution or narrow the window.');
            const value = field[b*per+j];
            for (let z=first[2]; z<last[2]; z++) for (let y=first[1]; y<last[1]; y++) {
                const area = overlap(2,z)*overlap(1,y);
                for (let x=first[0]; x<last[0]; x++) {
                    const weight = area * overlap(0,x), i = (z*size[1]+y)*size[0]+x;
                    accumulate(weights,dw,i,weight);
                    // Keep the scale local. A large scalar elsewhere must
                    // never turn an entirely unrelated cold bin into zero.
                    const magnitude = Math.abs(value);
                    if (magnitude > scale[i]) {
                        const ratio = scale[i]/magnitude;
                        values[i] *= ratio;
                        dv[i] *= ratio;
                        scale[i] = magnitude;
                    }
                    if (value) accumulate(values,dv,i,(value/scale[i])*weight);
                }
            }
        }
    }
    for (let i=0; i<count; i++) {
        const weight = weights[i] + dw[i];
        if (Math.abs(weight-1) > 256*Number.EPSILON*Math.max(...size))
            throw Error('A display bin lacks complete native coverage.');
        values[i] = scale[i]*((values[i]+dv[i])/weight);
        if (!Number.isFinite(values[i])) throw Error('Unrepresentable volume mean.');
    }
    return values;
}

function lineIntegral(grid: LeafGrid, field: Float64Array, view: Box3, ray: Chord): Column {
    const { start, end } = ray;
    if (axes3.some(a => start[a] < view.lo[a] || start[a] > view.hi[a]
        || end[a] < view.lo[a] || end[a] > view.hi[a]))
        throw Error('Clip the chord to the requested physical volume.');
    const intervals: { enter: number; leave: number; id: number }[] = [];
    const d = triple(a => end[a] - start[a]), length = Math.hypot(...d);
    for (let id=0; id<field.length; id++) {
        let enter = 0, leave = 1;
        for (const a of axes3) {
            const low = grid.lower[a][id], high = grid.upper[a][id];
            if (d[a] === 0) {
                if (!nativeAxisContains(start[a],low,high,grid.domain.hi[a])) { leave = 0; break; }
            } else {
                const l = (low-start[a])/d[a], h = (high-start[a])/d[a];
                enter = Math.max(enter, Math.min(l,h));
                leave = Math.min(leave, Math.max(l,h));
            }
            if (enter >= leave) break;
        }
        if (enter < leave) {
            if (intervals.length >= maxIntervals) throw Error('Native chord exceeds the interval budget.');
            intervals.push({ enter, leave, id });
        }
    }
    intervals.sort((a,b) => a.enter - b.enter || a.leave - b.leave);
    const sum = new Float64Array(1), carry = new Float64Array(1);
    let scale = 0;
    for (const { id } of intervals) scale = Math.max(scale,Math.abs(field[id]));
    if (scale === 0) scale = 1;
    let previous = 0;
    for (const { enter, leave, id } of intervals) {
        // Only a shared end face may be reconciled. Never discard a short
        // positive interval or use a tolerance proportional to the whole grid.
        const bound = 32 * Number.EPSILON * Math.max(Math.abs(enter), Math.abs(previous));
        if (Math.abs(enter-previous) > bound || leave <= previous)
            throw Error('Native chord has a gap, overlap or unresolved face. Try another ray.');
        accumulate(sum, carry, 0, (leave-previous)*(field[id]/scale));
        previous = leave;
    }
    const integral = (scale*(sum[0]+carry[0]))*length;
    if (previous !== 1 || !Number.isFinite(integral))
        throw Error('Native chord is incomplete or its integral exceeds binary64.');
    return { cells: intervals.length, length, integral };
}

export function sampleLeaves(grid: LeafGrid, readField: () => Float64Array,
                             request: VolumeRequest): VolumeResult {
    const query = copyVolumeRequest(request), highestLevel = validateLeafGrid(grid);
    const view = viewBox(grid.domain, query.window);
    const field = readField();
    if (!(field instanceof Float64Array) || field.length !== grid.measure.length) throw Error('Scalar and grid shapes differ.');
    let min = Infinity, max = -Infinity;
    for (const v of field) {
        if (!Number.isFinite(v)) throw Error('Nonfinite native scalar. Use the exact point or slice reader.');
        min = Math.min(min,v);
        max = Math.max(max,v);
    }
    const info: VolumeResult['info'] = { version: 'arch-volume-1', query, domain: grid.domain,
        nativeCells: field.length, extrema: [min,max], highestLevel };
    if (query.ray) {
        info.column = lineIntegral(grid,field,view,query.ray);
        return { info, values: new Float64Array() };
    }
    return { info, values: meanField(grid,field,query) };
}

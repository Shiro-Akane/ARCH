/** A native 3D Cartesian leaf partition. Geometry is validated independently
 * of file order before any value can contribute to a display or a chord.
 */
import { axes3, product, triple, volumeBlockCap, volumeCellCap } from '../src/host/plotfileVolume.ts';
import type { Box3, Triple } from '../src/host/plotfileVolume.ts';

export type XYZ<T> = [T, T, T];
type Planes = XYZ<Float64Array>;

export interface LeafGrid {
    domain: Box3;
    roots: Triple;
    shape: Triple; // nx, ny, nz within a block
    level: Int32Array;
    logical: XYZ<Uint32Array>;
    lower: Planes;
    upper: Planes;
    centres: Planes;
    measure: Float64Array;
}

function positive(n: number) { return Number.isSafeInteger(n) && n > 0; }

export function checkVolumeSize(blocks: number, shape: Triple) {
    if (!positive(blocks) || blocks > volumeBlockCap || !shape.every(positive)
        || blocks * product(shape) > volumeCellCap)
        throw Error('3D inspection supports up to 8192 leaf blocks and 524288 cells. Use point or slice reads.');
    return blocks * product(shape);
}

function partition(grid: LeafGrid) {
    const { roots, logical, level } = grid;
    if (!(level instanceof Int32Array) || logical.some(p => !(p instanceof Uint32Array)))
        throw Error('Expected signed 32-bit levels and unsigned logical indices.');
    if (!roots.every(positive) || product(roots) > level.length
        || logical.some(v => v.length !== level.length))
        throw Error('Invalid root grid or logical coordinate count.');
    const leaves = new Set<string>();
    let highest = 0;
    const key = (b: number, l: number) => {
        const d = 2 ** (level[b] - l);
        return [l, ...logical.map(p => Math.floor(p[b] / d))].join('/');
    };
    for (let b = 0; b < level.length; b++) {
        const l = level[b];
        if (!Number.isInteger(l) || l < 0 || l > 30
            || axes3.some(a => logical[a][b] < 0 || logical[a][b] >= roots[a] * 2 ** l))
            throw Error('Invalid refinement level or logical leaf coordinate.');
        if (leaves.has(key(b,l))) throw Error('Duplicate native leaf.');
        leaves.add(key(b,l));
        highest = Math.max(highest,l);
    }
    // After excluding equal and ancestor keys, dyadic leaves are disjoint.
    // Count finest-level blocks exactly even when some roots are unrefined.
    let covered = 0n;
    for (let b = 0; b < level.length; b++) {
        for (let l = 0; l < level[b]; l++)
            if (leaves.has(key(b,l))) throw Error('Native leaf and ancestor overlap.');
        covered += 8n ** BigInt(highest - level[b]);
    }
    if (covered !== BigInt(product(roots)) * 8n ** BigInt(highest))
        throw Error('Incomplete native leaf coverage.');
    return highest;
}

export function validateLeafGrid(grid: LeafGrid) {
    const { level, shape, lower, upper, centres, domain, measure, roots, logical } = grid;
    const cells = checkVolumeSize(level.length, shape), per = product(shape);
    if ([measure, ...lower, ...upper, ...centres].some(v => !(v instanceof Float64Array) || v.length !== cells))
        throw Error('Inconsistent native geometry lengths.');
    const highest = partition(grid);
    const stride = [1, shape[0], shape[0] * shape[1]];
    const extent = triple(a => domain.hi[a] - domain.lo[a]);
    if (extent.some(v => !Number.isFinite(v) || v <= 0)) throw Error('Invalid configured Cartesian span.');
    const tol = triple(a => 32 * Number.EPSILON
        * Math.max(Math.abs(domain.lo[a]), Math.abs(domain.hi[a]), extent[a]));
    for (let b = 0; b < level.length; b++) {
        const h = triple(a => extent[a] / (roots[a] * 2 ** level[b] * shape[a]));
        const nominal = product(h);
        if (!Number.isFinite(nominal) || nominal <= 0 || h.some((v,a) => v <= 16 * tol[a]))
            throw Error('The native geometry cannot be resolved in binary64.');
        for (let j = 0; j < per; j++) {
            const p = b * per + j;
            let volume = 1;
            for (const a of axes3) {
                const index = logical[a][b] * shape[a] + Math.floor(j / stride[a]) % shape[a];
                const lo = lower[a][p], hi = upper[a][p], x = centres[a][p];
                if (!(lo < x && x < hi)
                    || Math.abs(domain.lo[a] + index*h[a] - lo) > tol[a]
                    || Math.abs(domain.lo[a] + (index+1)*h[a] - hi) > tol[a]
                    || Math.abs(lo + .5*(hi-lo) - x) > tol[a])
                    throw Error('Native faces or centres disagree with the Cartesian leaf layout.');
                volume *= hi-lo;
            }
            // GridMetrics can use the stored spacing rather than subtracting
            // translated faces. Their errors propagate once per axis.
            const relative = 2 * (tol[0]/h[0] + tol[1]/h[1] + tol[2]/h[2]);
            if (!(measure[p] > 0) || !Number.isFinite(measure[p]) || !Number.isFinite(volume)
                || Math.abs(measure[p]-nominal) > 64 * Number.EPSILON * nominal
                || Math.abs(measure[p]-volume) > 2 * relative * nominal)
                throw Error('Native cell volume disagrees with its Cartesian bounds.');
        }
    }
    return highest;
}

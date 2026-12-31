/** Decode only the geometry and one scalar of an already pinned, formal
 * publication. The configured domain comes from verified source evidence.
 */
import { copyVolumeRequest, triple } from '../src/host/plotfileVolume.ts';
import type { Triple, VolumeRequest } from '../src/host/plotfileVolume.ts';
import { checkVolumeSize } from './nativeLeafGrid.ts';
import type { XYZ } from './nativeLeafGrid.ts';
import { sampleLeaves } from './nativeVolume.ts';

type Config = Map<string, { type: string; value: string }>;
type Reader = (group: 'Grid' | 'NativeGrid' | 'Data', name: string) => unknown;

export function readNativeVolume(shape: number[], cfg: Config, read: Reader, selection: VolumeRequest) {
    const request = copyVolumeRequest(selection);
    if (shape.length !== 4) throw Error('Native volume fields require [block, z, y, x] data.');
    const perBlock: Triple = [shape[3], shape[2], shape[1]];
    const cells = checkVolumeSize(shape[0], perBlock);
    const integer = (key: string) => {
        const r = cfg.get(key);
        if (r?.type !== 'i') throw Error('Missing Cartesian root count.');
        return Number(r.value);
    };
    const coordinate = (key: string) => {
        const r = cfg.get(key);
        if (r?.type !== 'd') throw Error('Missing physical extent.');
        return Buffer.from(r.value,'hex').readDoubleBE();
    };
    const fp64 = (kind: Parameters<Reader>[0], key: string) => {
        const v = read(kind,key);
        if (!(v instanceof Float64Array) || v.length !== cells) throw Error('Expected native FP64 plane ' + key);
        return v;
    };
    const level = read('Grid','level');
    if (!(level instanceof Int32Array) || level.length !== shape[0]) throw Error('Expected signed 32-bit levels.');
    const logicalIndex = (axis: number) => {
        const v = read('NativeGrid','logical_x'+axis);
        if (!(v instanceof Uint32Array) || v.length !== shape[0]) throw Error('Expected unsigned 32-bit logical indices.');
        return v;
    };
    const planes = <T>(get: (n: number) => T): XYZ<T> => [get(1),get(2),get(3)];
    const domain = {
        lo: triple(a => coordinate('grid.x'+(a+1)+'_min')),
        hi: triple(a => coordinate('grid.x'+(a+1)+'_max')),
    };
    return sampleLeaves({
        domain, shape: perBlock, roots: triple(a => integer('grid.nblockx'+(a+1))),
        level, logical: planes(logicalIndex),
        lower: planes(a => fp64('NativeGrid','x'+a+'_lower')),
        upper: planes(a => fp64('NativeGrid','x'+a+'_upper')),
        centres: planes(a => fp64('Grid','xyz'[a-1])),
        measure: fp64('NativeGrid','cell_measure'),
    }, () => fp64('Data',request.field), request);
}

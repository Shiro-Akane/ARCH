import test from 'node:test';
import assert from 'node:assert/strict';
import type { RealPreviewData, RealPreviewResult } from '../src/host/previewContracts.ts';
import { realInitSlice, realSampleCoordinates } from '../src/data/RealInitPreviewProvider.ts';
import { displayVolume, initialCamera, pickInitSample, probeDepth, retainInitSample, traceInitRay, volumeEligible, volumeGeometry, volumeView } from '../src/data/initVolume.ts';
import { createRaycaster, shadeRay } from '../src/components/Preview/volumeRaycaster.ts';

function fixture(nx = 4, ny = 3, nz = 2, lengths = [8, 3, 4]) {
    const values = Array.from({length: nx*ny*nz}, (_, i) => i);
    return {
        kind: 'volume', dimension: 3,
        sampling: { kind: 'uniform', shape: [nz,ny,nx], count: values.length, position: 'bin-center',
            order: 'x1-fastest', valueLocation: 'init-sample' },
        coordinates: { geometry: 'cartesian', representation: 'spatial-samples',
            metadata: { axes: ['X','Y','Z'].map(displayName => ({ displayName })) } },
        axes: [nx,ny,nz].map((n,i) => ({ name: 'x'+(i+1), unit: 'cm',
            values: Array.from({length:n}, (_,j) => (j+0.5)*lengths[i]/n) })),
        fields: [{ key: 'DENS', displayName: 'Density', unit: 'g/cm^3', values, min: 0, max: values.length-1 }],
    } as RealPreviewData;
}
const front = { ...initialCamera, yaw: 0, pitch: 0 };
const near = (a: number, b: number) => assert.ok(Math.abs(a-b) < 1e-12, a+' vs '+b);

test('flat selection survives a field refresh only on the original project, case and physical grid', () => {
    const snapshot = (data: RealPreviewData) => ({ identity: { projectId:'project-a', caseId:'Sedov' }, core:{data} }) as RealPreviewResult;
    const original = snapshot(fixture()), updated = structuredClone(original);
    updated.identity.configRevision = 'updated';
    updated.core.data!.fields[0].values[18] += 1;
    assert.equal(retainInitSample(original,updated,18),18);
    assert.equal(retainInitSample(original,snapshot(fixture(3,4,2)),18),null);
    assert.equal(retainInitSample(original,snapshot(fixture(4,3,2,[8,3,5])),18),null);
    const other = snapshot(fixture());
    other.core.data!.coordinates!.geometry = 'spherical';
    assert.equal(retainInitSample(original,other,18),null);
    for (const key of ['projectId','caseId'] as const) {
        const different = snapshot(fixture());
        different.identity[key] = 'other';
        assert.equal(retainInitSample(original,different,18),null);
    }
});

test('a threshold uses the same binary32 rounding as the shader uniform and texture', () => {
    const field = { ...fixture().fields[0], values:[7,9], min:7, max:9 };
    const ray = [{index:0,start:0,end:1},{index:1,start:1,end:2}];
    const display = displayVolume(field,false,[0,10]);
    assert.ok(display.texture[0] < 0.7);
    assert.equal(pickInitSample(ray,field,display,'threshold',0.7,0)?.index,0);
    assert.equal(pickInitSample(ray,field,display,'threshold',0.71,0)?.index,1);
});

test('a parallel ray on the clipped high face belongs to the last visible bin', () => {
    const g = volumeGeometry(fixture(4,4,4,[1,1,1]));
    const top = { ...front, pitch:Math.PI/2, clipAxis:0 };
    const samples = (clip: number) => traceInitRay(g,volumeView(g,{...top,clip},1.5),0.5,0.5).map(s=>s.index);
    assert.deepEqual(samples(0.49),[]);
    assert.deepEqual(samples(0.5),[57,41,25,9]);
    assert.deepEqual(samples(0.51),[58,42,26,10]);
    assert.deepEqual(samples(1),[58,42,26,10]);
    const fifty = volumeGeometry(fixture(50,3,2));
    assert.equal(volumeView(fifty,{...top,clip:0.14},1).lastVisible[0],6);
});

test('edge and corner crossings never pick a neighbour touching only at the shared face', () => {
    for (const n of [4,11,32]) {
        const data = fixture(n,n,n,[1,1,1]), geometry = volumeGeometry(data);
        const diagonal = { ...front, yaw:Math.PI/4 };
        const segments = traceInitRay(geometry,volumeView(geometry,diagonal,1.5),0.5,0.5);
        assert.deepEqual(segments.map(s=>s.index), Array.from({length:n},(_,i)=>Math.floor(n/2)*n*n+i*n+n-1-i));
        const corner = traceInitRay(geometry,volumeView(geometry,{...diagonal,pitch:Math.atan(1/Math.SQRT2)},1.5),0.5,0.5);
        assert.deepEqual(corner.map(s=>s.index),Array.from({length:n},(_,i)=>(n-1-i)*n*n+i*n+n-1-i));
        near(corner.at(-1)!.end,Math.sqrt(3));
        for (const list of [segments,corner]) list.forEach((s,i)=>{
            assert.ok(s.end > s.start);
            assert.equal(s.start,i ? list[i-1].end : 0);
        });
        if (n === 4) {
            const field = data.fields[0];
            field.max = field.values[45] = 1e5;
            assert.equal(pickInitSample(segments,field,displayVolume(field,false),'maximum',0,0)?.index,44);
        }
    }
});

test('resolved short segments survive at all physical scales', () => {
    for (const size of [1e-15,1,1e15]) {
        const geometry = volumeGeometry(fixture(4,4,4,[size,size,size]));
        const view = volumeView(geometry,{...front,yaw:Math.PI/4+1e-12},1.5);
        const ray = traceInitRay(geometry,view,0.5,0.5);
        assert.equal(ray.length,6);
        assert.ok(ray.every(s=>s.end>s.start));
        near(ray.at(-1)!.end/size,1/Math.abs(view.direction[0]));
    }
});

test('R1 accepts only declared Cartesian scalar samples and bounds malformed volumes', () => {
    const data = fixture();
    assert.ok(volumeEligible(data, 'DENS'));
    for (const key of ['VELX','VELZ','UNKNOWN']) assert.equal(volumeEligible(data,key),false);
    assert.equal(volumeEligible({...data,dimension:2},'DENS'),false);
    for (const geometry of ['cylindrical','spherical'])
        assert.equal(volumeEligible({...data,coordinates:{...data.coordinates!,geometry}}, 'DENS'), false);
    assert.equal(volumeEligible({...data,coordinates:{...data.coordinates!,representation:'uniform-state'}}, 'DENS'), false);
    assert.throws(() => volumeGeometry(fixture(65,2,2)), /limits/);
    assert.throws(() => volumeGeometry(fixture(64,32,17)), /limits/);
    assert.deepEqual(volumeGeometry(fixture(64,32,16)).size,[64,32,16]);
    data.axes[1].values[1] += 0.1;
    assert.throws(() => volumeGeometry(data), /uniformly/);
});

test('right, up and depth map into x1-fastest samples on a non-cubic physical box', () => {
    const geometry = volumeGeometry(fixture());
    const view = volumeView(geometry, front, 1.5);
    assert.deepEqual(geometry.span,[1,0.375,0.5]);
    assert.deepEqual(geometry.spacing,[2,1,2]);
    near(view.width/view.height,1.5);
    const ray = traceInitRay(geometry, view, 0.5+0.125/view.width, 0.5-0.125/view.height);
    assert.deepEqual(ray.map(s => s.index), [14,18,22]);
    near(ray.at(-1)!.end, 3);
    assert.deepEqual(traceInitRay(geometry,view,0,0),[]);
    const fromRight = volumeView(geometry, {...front,yaw:Math.PI/2},1.5);
    assert.deepEqual(traceInitRay(geometry,fromRight,0.5,0.3).map(s=>s.index),[19,18,17,16]);
    const top = volumeView(geometry,{...front,pitch:Math.PI/2},1.5);
    assert.deepEqual(traceInitRay(geometry,top,0.5,0.5).map(s=>s.index),[18,6]);
    const clipped = volumeView(geometry,{...front,clipAxis:1,clip:0.45},1.5);
    near(traceInitRay(geometry,clipped,0.5,0.5).at(-1)!.end,1.35);
});

test('manual depth preserves endpoints and sub-bin positions on the clipped chord', () => {
    const data = fixture(), field = data.fields[0];
    const geometry = volumeGeometry(data);
    const view = volumeView(geometry,{...front,clipAxis:1,clip:0.5},1.5);
    const ray = traceInitRay(geometry,view,0.5,0.3);
    const length = ray.at(-1)!.end;
    assert.equal(length,1.5);
    const display = displayVolume(field,false);
    for (const depth of [0,0.03,0.7,1]) {
        const bin = pickInitSample(ray,field,display,'manual',0,depth)!;
        assert.equal(probeDepth(bin,length,'manual',depth),depth);
    }
    const last = ray.at(-1)!;
    assert.equal(probeDepth(last,length,'maximum',0),1.25/1.5);
    assert.equal(probeDepth(last,length,'threshold',1),1.25/1.5);
});

test('raw maximum survives fixed-scale saturation and float texture ties on all three slices', () => {
    const data = fixture(), field = data.fields[0];
    field.values[18] = 30 + Number.EPSILON * 32;
    field.values[14] = 30;
    field.max = field.values[18];
    const before = structuredClone(data), display = displayVolume(field, false, [1,29]);
    const geometry = volumeGeometry(data);
    const ray = traceInitRay(geometry,volumeView(geometry,front,1.5),0.5,0.3);
    assert.equal(display.texture[18],display.texture[14]);
    assert.equal(display.above,2);
    assert.equal(display.below,1);
    const best = pickInitSample(ray,field,display,'maximum',0,0)!;
    assert.equal(best.index,18);
    assert.equal(pickInitSample(ray,field,display,'threshold',1,0)?.index,14);
    assert.equal(pickInitSample(ray,field,display,'manual',1,1)?.index,22);
    const result = {core:{data}} as RealPreviewResult;
    const selected = realSampleCoordinates(result,best.index);
    for (const coord of selected) {
        const slice = realInitSlice(result,'DENS',coord.axis,coord.index);
        assert.equal(slice.values[slice.globalIndices!.indexOf(best.index)],field.values[18]);
    }
    assert.deepEqual(data,before);
});

test('constant opacity is invariant under changes in sample spacing and matches oblique chord length', () => {
    for (const n of [4,11,32]) {
        const g = volumeGeometry(fixture(n,n,n,[2,2,2]));
        const view = volumeView(g,{...front, yaw:Math.PI/4},1.5);
        const segments = traceInitRay(g,view,0.5,0.5);
        near(segments[segments.length-1].end,2*Math.SQRT2);
        const shade = shadeRay(segments, new Float32Array(n**3).fill(1), g.scale,
            {mode:'opacity', threshold:0, opacity:.02});
        near(shade[3], 1-Math.pow(0.98,32*Math.SQRT2));
    }
});

test('CPU display uses the same cutoff, masks, palette and front to back order as the shader', () => {
    const tex = new Float32Array([1,.25,-1]);
    const ray = [0,1,2].map(index => ({index,start:index,end:index+1}));
    const maximum = { mode:'maximum' as const, threshold:.25, opacity:.25 };
    const peak = shadeRay(ray,tex,32,maximum);
    assert.equal(peak[3],1);
    const bright = [1,.55,.22], dim = [.08125,.455,.55875];
    for (let i=0; i<3; i++) near(peak[i],bright[i]);
    assert.deepEqual(shadeRay(ray.slice(2),tex,32,maximum),[0,0,0,0]);
    const opacity = {...maximum,mode:'opacity' as const};
    const a = .25, b = .25*.25, total = a+(1-a)*b;
    const first = shadeRay(ray,tex,32,opacity);
    const last = shadeRay(ray,new Float32Array([.25,1,-1]),32,opacity);
    near(first[3],total);
    near(last[3],total);
    for (let i=0; i<3; i++) {
        near(first[i]*total,a*bright[i]+(1-a)*b*dim[i]);
        near(last[i]*total,b*dim[i]+(1-b)*a*bright[i]);
    }
    const excluded = shadeRay(ray,tex,32,{...opacity,threshold:.251});
    near(excluded[3],a);
});

test('the central chord through a sampled ball spans its diameter', () => {
    const data = fixture(31,32,31,[2,2,2]), g = volumeGeometry(data);
    const ray = traceInitRay(g,volumeView(g,front,1.5),0.5,0.5);
    let chord = 0;
    for (const s of ray) {
        const p = realSampleCoordinates({core:{data}} as RealPreviewResult,s.index);
        if (Math.hypot(...p.map(c=>c.value-1)) < 0.5) chord += s.end-s.start;
    }
    near(chord,1);
});

test('invalid log ranges, masked samples, constant fields and missing WebGL2 fail visibly', () => {
    const f = fixture().fields[0];
    assert.equal(displayVolume(f,true).texture[0],-1);
    assert.equal(displayVolume(f,true).masked,1);
    assert.throws(() => displayVolume(f,true,[0,1]),/positive/);
    assert.throws(() => displayVolume(f,false,[1,1]),/increasing/);
    f.values.fill(0); f.max = 0;
    assert.ok(displayVolume(f,false).texture.every(v=>v===1));
    assert.throws(() => displayVolume(f,true),/positive/);
    assert.throws(() => createRaycaster({getContext:()=>null} as unknown as HTMLCanvasElement),/WebGL2/);
});

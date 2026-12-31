import { test } from 'node:test';
import assert from 'node:assert/strict';
import { sampleLeaves } from '../host/nativeVolume.ts';
import { checkVolumeSize } from '../host/nativeLeafGrid.ts';
import type { LeafGrid, XYZ } from '../host/nativeLeafGrid.ts';
import { copyVolumeRequest, decodeVolume, encodeVolume, fullBox, product, triple, viewBox } from '../src/host/plotfileVolume.ts';
import type { Triple, VolumeRequest } from '../src/host/plotfileVolume.ts';

const unit: VolumeRequest = {field:'DENS',size:[8,3,2],window:fullBox()};
const near = (a:number,b:number,eps=2e-13) => assert.ok(Math.abs(a-b)<=eps*Math.max(1,Math.abs(b)),a+' vs '+b);

function mesh(refined=true) {
    const domain = {lo:[-3,1,-9] as Triple, hi:[5,7,-5] as Triple};
    const shape:Triple=[4,3,2], roots:Triple=[2,1,1];
    const entries = refined ? [[0,1,0,0],...Array.from({length:8},(_,j)=>{
        const k=(3*j+5)%8;
        return [1,k%2,(k>>1)%2,k>>2];
    })] : [[0,1,0,0],[0,0,0,0]];
    const n=product(shape)*entries.length, measure=new Float64Array(n);
    const make=<T>(fn:(i:number)=>T):XYZ<T> => [fn(0),fn(1),fn(2)];
    const grid:LeafGrid={domain,shape,roots,measure,
        level:Int32Array.from(entries.map(e=>e[0])),
        logical:make(a=>Uint32Array.from(entries.map(e=>e[a+1]))),
        centres:make(()=>new Float64Array(n)),lower:make(()=>new Float64Array(n)),upper:make(()=>new Float64Array(n))};
    for (let i=0;i<n;i++){
        const b=Math.floor(i/24),j=i%24;
        const dx=[1,2,2].map(v=>v/(2**entries[b][0]));
        const index=[j%4,Math.floor(j/4)%3,Math.floor(j/12)];
        measure[i]=dx[0]*dx[1]*dx[2];
        for(const a of [0,1,2]){
            const x=domain.lo[a]+(entries[b][a+1]*shape[a]+index[a])*dx[a];
            grid.lower[a][i]=x;
            grid.upper[a][i]=x+dx[a];
            grid.centres[a][i]=x+dx[a]/2;
        }
    }
    return grid;
}
function sample(g:LeafGrid, value:(x:number,y:number,z:number)=>number, q=unit) {
    return sampleLeaves(g,()=>Float64Array.from(g.measure,(_,i)=>
        value(g.centres[0][i],g.centres[1][i],g.centres[2][i])),q);
}

test('shuffled anisotropic leaves tile a translated domain with x fastest and no double counting',()=>{
    const ramp=(x:number,y:number,z:number)=>x+10*y+100*z;
    const q={...unit,size:[17,13,9] as Triple,window:{lo:[.125,0,.1] as Triple,hi:[.875,.6,1] as Triple}};
    for(const g of [mesh(false),mesh()]){
        const {values,info}=sample(g,ramp);
        assert.equal(info.nativeCells,g.measure.length);
        for(let i=0;i<values.length;i++){
            const x=-2.5+i%8, y=2+2*(Math.floor(i/8)%3), z=-8+2*Math.floor(i/24);
            near(values[i],ramp(x,y,z));
        }
        const result=sample(g,()=>-4.125,q);
        assert.equal(result.values.length,17*13*9);
        result.values.forEach(v=>near(v,-4.125));
        assert.deepEqual(viewBox(g.domain,q.window).lo,[-2,1,-8.6]);
    }
    const g=mesh(), step=(x:number)=>x<1?9:2;
    const v=sample(g,step,{...unit,size:[3,5,7]}).values;
    v.forEach((x,i)=>near(x,[9,5.5,2][i%3]));
});

test('native columns integrate clipped physical lengths, including exact ties and parallel faces',()=>{
    const g=mesh();
    function column(start:Triple,end:Triple,fn:(x:number,y:number,z:number)=>number=()=>5) {
        return sample(g,fn,{...unit,ray:{start,end}}).info.column!;
    }
    const diagonal=column(g.domain.lo,g.domain.hi);
    near(diagonal.length,Math.sqrt(116));
    near(diagonal.integral,5*Math.sqrt(116));
    near(column([5,4,-7],[-3,4,-7]).integral,40);
    near(column([1,7,-9],[1,7,-5],x=>x>=1?3:8).integral,12);
    near(column([-3,1,-9],[3,1,-9],x=>x<1?-1:3).integral,2);
    // The small positive segment after x=1 must not be rounded away.
    const stop=1+2**-40;
    near(column([0,2,-8],[stop,2,-8],x=>x>=1?1:0).integral,2**-40,1.e-15);
    const sphere=(x:number,y:number,z:number)=>Math.hypot(x+1,y-4.5,z+6.5)<1?7:0;
    near(column([-3,4.5,-6.5],[1,4.5,-6.5],sphere).integral,14);
    assert.throws(()=>column([-4,4,-5],[1,4,-5]),/Clip/);
});

test('geometry rejection precedes scalar loading, including holes, duplicates, ancestors and volume errors',()=>{
    for(const change of [
        (g:LeafGrid)=>{g.logical[0][0]=0;},
        (g:LeafGrid)=>{g.roots[0]=3;},
        (g:LeafGrid)=>{for(const p of g.logical)p[2]=p[1];},
        (g:LeafGrid)=>{g.upper[0][1]=NaN;},
        (g:LeafGrid)=>{g.lower[1][2]+=.25;},
        (g:LeafGrid)=>{g.centres[2][3]+=1.;},
        (g:LeafGrid)=>{g.measure[4]*=2;},
        (g:LeafGrid)=>{g.level[3]=31;},
    ]){
        const g=mesh();change(g);
        let read=false;
        assert.throws(()=>sampleLeaves(g,()=>{read=true;return g.measure;},unit));
        assert.equal(read,false);
    }
    assert.throws(()=>sample(mesh(),()=>Infinity),/Nonfinite/);
    assert.throws(()=>checkVolumeSize(1,[64,64,256]),/524288/);
    assert.throws(()=>checkVolumeSize(8193,[1,1,1]),/8192/);
});

test('binary channel preserves signed zero, rejects oversized or truncated data and request mutation',()=>{
    const raw={...unit,size:triple(()=>32)},copy=copyVolumeRequest(raw);
    raw.size[1]=512;
    assert.equal(copy.size[1],32);
    for(const invalid of [raw,{...unit,extra:true},{...unit,field:'../bad'},
        {...unit,window:{lo:[0,0,0],hi:[1,1,1.1]}},{...unit,ray:{start:[0,0,0],end:[0,0,0]}}])
        assert.throws(()=>copyVolumeRequest(invalid));
    const values=new Float64Array(32**3);
    values[0]=-0;
    values[1]=1+Number.EPSILON;
    const bytes=encodeVolume({field:'DENS'},values);
    assert.ok(bytes.length>65536);
    assert.deepEqual(decodeVolume(bytes).values,values);
    assert.throws(()=>decodeVolume(bytes.subarray(1)));
    assert.throws(()=>decodeVolume(bytes.subarray(0,bytes.length-1)));
    assert.throws(()=>encodeVolume({huge:'x'.repeat(65536)},values));
    assert.throws(()=>encodeVolume({},new Float64Array(64**3+1)));
});


test('reject ambiguous windows and face gaps, preserve cold bins away from a large peak',()=>{
    const edge=1/3, ulp=2**-54;
    assert.throws(()=>copyVolumeRequest({...unit,window:{lo:[0,edge-ulp,0],hi:[1,edge+ulp,1]}}),/narrow/);
    const g=mesh(false), extreme=(x:number)=>x<1?1e-250:1e250;
    assert.equal(sample(g,extreme).values[0],1e-250);
    const chord=sample(g,extreme,{...unit,ray:{start:[-2,1,-8],end:[-2,7,-8]}}).info.column!;
    assert.ok(Math.abs(chord.integral/6e-250-1)<1e-14);
    const shifted=mesh(false);
    for(const v of [shifted.centres[0],shifted.lower[0],shifted.upper[0]])
        for(let i=0;i<v.length;i++) v[i]+=1e12;
    shifted.domain.lo[0]+=1e12;
    shifted.domain.hi[0]+=1e12;
    shifted.upper[0][3]-=.001;
    assert.throws(()=>sample(shifted,()=>1,{...unit,ray:{start:[1e12-3,2,-8],end:[1e12+5,2,-8]}}),/incomplete/);
    const corrupt=mesh();
    corrupt.logical[1]=new Float64Array(corrupt.logical[1]) as unknown as Uint32Array;
    assert.throws(()=>sample(corrupt,()=>0),/logical indices/);
});

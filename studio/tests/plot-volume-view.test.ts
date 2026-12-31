import {test} from 'node:test';
import assert from 'node:assert/strict';
import {initialCamera, traceInitRay, volumeGeometry, volumeView, worldRay} from '../src/data/initVolume.ts';
import {comparisonIssue, frameKey, makeFrame, onSegment, selectFrame, sliceBasis} from '../src/data/plotVolume.ts';
import type {InitReference} from '../src/data/plotVolume.ts';
import type {AuditResponse} from '../src/host/plotfileAudit.ts';
import {fullBox} from '../src/host/plotfileVolume.ts';
import type {VolumeRequest, VolumeResult} from '../src/host/plotfileVolume.ts';

// These helpers receive an accepted response. File and worker validation
// have their own tests. Shape, domain, time and ordering are asymmetric.
function fixture() {
    const source = { projectId:'p',relativePath:'out/a.h5',audit:{
        file:{sha256:'a'.repeat(64)},time:4.2,
        fields:[{name:'PRES',unit:'erg/cm^3',declaration:{version:'arch-field-1',
            basis:'scalar',meaning:'pressure',unit:'erg/cm^3'}}],
        candidateSourceIdentity:{caseId:'Sedov',binarySha256:'B',rawConfigSha256:'C',runId:'U'},
    }} as unknown as AuditResponse;
    const query:VolumeRequest={field:'PRES',size:[6,4,2],window:fullBox()};
    const result:VolumeResult={info:{version:'arch-volume-1',query,nativeCells:48,highestLevel:0,
        domain:{lo:[-7,-2,3],hi:[5,2,9]},extrema:[0,47]},values:Float64Array.from({length:48},(_,i)=>i)};
    return makeFrame(source,result,0);
}

test('physical rays, clipped endpoints and three x-fastest slices agree in world space',()=>{
    const frame=fixture(), grid=frame.grid, geometry=volumeGeometry(grid);
    assert.deepEqual(grid.sampling.shape,[2,4,6]);
    assert.deepEqual(geometry.spacing,[2,1,3]);
    for(const axis of [0,1,2]) {
        const slice=sliceBasis(frame.selection.size,axis,37);
        assert.deepEqual(slice.position,[1,2,1]);
        assert.equal(slice.index(slice.position[slice.horizontal],slice.position[slice.vertical]),37);
        assert.equal(slice.move(0,3),39);
    }
    const view=volumeView(geometry,{...initialCamera,yaw:0,pitch:0,clipAxis:1,clip:.75},1.5);
    const path=worldRay(view,geometry,frame.bounds,.5,.5)!;
    assert.deepEqual(path,{start:[-1,-2,6],end:[-1,1,6]});
    assert.deepEqual(onSegment(path,.75),[-1,.25,6]);
    assert.equal(worldRay(view,geometry,frame.bounds,-2,0),undefined);
    for (let i=0;i<33;i++) {
        const v=volumeView(geometry,{...initialCamera,yaw:i*.25,pitch:i*.08-1.26},1.5);
        const chord=worldRay(v,geometry,frame.bounds,.5,.5)!;
        const segments=traceInitRay(geometry,v,.5,.5);
        const length=Math.hypot(...chord.start.map((x,a)=>chord.end[a]-x));
        assert.ok(Math.abs(segments.at(-1)!.end-length)<2e-13);
    }
});

test('centre each axis on load and follow a bin only on the same physical grid and run',()=>{
    const first=fixture();
    const {selected}=selectFrame(first);
    assert.deepEqual(sliceBasis(first.selection.size,2,selected).position,[3,2,1]);
    const prior={frame:first,selected:13};
    const next=fixture();
    next.source.relativePath='out/b.h5';
    next.source.audit.file.sha256='b'.repeat(64);
    assert.equal(selectFrame(next,prior).selected,13);
    next.source.projectId='q';
    assert.equal(selectFrame(next,prior).selected,selected);
    next.source.projectId='p';
    next.source.audit.candidateSourceIdentity!.runId='V';
    assert.equal(selectFrame(next,prior).selected,selected);
    next.source.audit.candidateSourceIdentity!.runId='U';
    next.bounds.hi[2]+=1;
    assert.equal(selectFrame(next,prior).selected,selected);
    next.bounds.hi[2]-=1;
    next.selection.size=[3,4,4];
    assert.deepEqual(sliceBasis(next.selection.size,2,selectFrame(next,prior).selected).position,[1,2,2]);
});

test('identical path alone cannot match a plot, run, sequence, field, window or Init pin',()=>{
    const frame=fixture();
    const {source,selection}=frame;
    const pin={identity:{projectId:'p',caseId:'Sedov',binarySha256:'B',configRevision:'C'},
        data:{axes:frame.grid.axes},field:frame.field} as InitReference;
    assert.equal(comparisonIssue(frame,pin),undefined);
    const key=frameKey(source,selection,0);
    assert.notEqual(key,frameKey(source,selection,1));
    assert.notEqual(key,frameKey(source,{...selection,size:[2,2,2]},0));
    assert.notEqual(key,frameKey(source,{...selection,field:'DENS'},0));
    assert.notEqual(key,frameKey(source,{...selection,window:{lo:[0,.1,0],hi:[1,1,1]}},0));
    for(const path of ['caseId','binarySha256','configRevision','projectId'] as const)
        assert.ok(comparisonIssue(frame,{...pin,identity:{...pin.identity,[path]:'different'}}));
    source.audit.candidateSourceIdentity!.runId='another';
    assert.notEqual(key,frameKey(source,selection,0));
    source.audit.candidateSourceIdentity!.runId='U';
    source.audit.file.sha256='b'.repeat(64);
    assert.notEqual(key,frameKey(source,selection,0));
    assert.ok(comparisonIssue(frame,{...pin,field:{...pin.field,unit:'K'}}));
});

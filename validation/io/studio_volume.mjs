/** A compact Cartesian 3D check for the managed Studio Run harness.
 * The first of two roots splits into eight. Independent point and raw
 * slice requests give a direct quadrature for a line crossing the level
 * transition. The display grid does not enter that reference.
 */
import assert from 'node:assert/strict';
import {readPlotfileBytes} from '../../studio/src/host/plotfileReader.ts';
import {validatePlotfileAudit, validatePlotfilePoint} from '../../studio/src/host/plotfileAudit.ts';
import {decodeVolume, fullBox, validateVolume, volumePacketCap} from '../../studio/src/host/plotfileVolume.ts';

export function sedovScene(original) {
    const settings = {
        nblockx1:2, nblockx2:1, nblockx3:1, max_blocks:48, x1_max:2, lrefinemax:1,
        refine_var:'PRES', tmax:0.00002, max_steps:16, plt_dt:0.00001, deposit_radius:0.13
    };
    for (const [key,value] of Object.entries(settings)) {
        const pattern = new RegExp('^'+key+'[ \\t]*=.*$','gm');
        assert.equal(original.match(pattern)?.length,1,key);
        original = original.replace(pattern,key+' = '+value);
    }
    return original;
}

export async function checkScene(source, request, post) {
    const {projectId,relativePath,audit} = source;
    assert.equal(audit.blocks,9);
    assert.deepEqual(audit.cellShape,[16,16,16]);
    const select = {projectId,relativePath,expectedFileSha256:audit.file.sha256};
    const base = {field:'DENS',size:[32,32,32],window:fullBox()};
    async function query(volume) {
        const response = await post('/api/plotfile/audit-volume',{...select,volume});
        assert.equal(response.status,200);
        assert.equal(response.headers.get('content-type'),'application/octet-stream');
        const {header,values} = decodeVolume(await readPlotfileBytes(response,volumePacketCap));
        const returned = validatePlotfileAudit(header,projectId,relativePath).audit;
        assert.equal(returned.file.sha256,audit.file.sha256);
        return validateVolume(header.info,values,volume,returned);
    }
    const density = await query(base);
    assert.equal(density.values.length,32**3);
    const mean = density.values.reduce((a,b)=>a+b,0)/density.values.length;
    // The shock is inside the domain for this short run.
    assert(Math.abs(mean-1)<1e-11);
    const field='PRES';
    const ray={start:[0,0.51,0.51],end:[2,0.51,0.51]};
    const column = (await query({...base,field,ray})).info.column;
    assert.equal(column.length,2);
    assert.equal(column.cells,48);
    let sum=0;
    const blocks=new Set();
    for (const [x,level] of [[0.25,1],[0.75,1],[1.5,0]]) {
        const pointQuery={field,point:[x,0.51,0.51]};
        const result=await request('/api/plotfile/audit-point',{...select,pointQuery});
        const {payload}=validatePlotfilePoint(result,projectId,relativePath,pointQuery,audit.file.sha256).audit;
        assert.equal(payload.nativeCells.level,level);
        blocks.add(payload.block);
        const slice={field,block:payload.block,start:[payload.start[0],payload.start[1],0],count:[1,1,16]};
        const row=await request('/api/plotfile/audit-slice',{...select,slice});
        const data=validatePlotfileAudit(row,projectId,relativePath,slice,audit.file.sha256).audit.payload;
        assert.equal(data.values[payload.start[2]],payload.values[0]);
        const dx=1/(16*2**level);
        for (const p of data.values) {
            assert(Number.isFinite(p) && p>0);
            sum+=p*dx;
        }
    }
    assert.equal(blocks.size,3);
    // Exact dyadic widths, positive summands. Bound roundoff in the
    // independent 48-term sum and the compensated native evaluation.
    assert(Math.abs(sum-column.integral)<=64*Number.EPSILON*sum);
    console.log('Verified Sedov',audit.time,'mean density',mean,'pressure column',column.integral);
}

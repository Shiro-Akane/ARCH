/** Run with Node 24 and Studio dependencies after switch.py. Supply the
 * completed switch_devices.py output as the second root to audit CUDA.
 */
import assert from 'node:assert/strict';
import {readdir} from 'node:fs/promises';
import {join, resolve} from 'node:path';
import {inspectPlotfileMetadata, readPlotfileFieldSlice} from '../../studio/host/plotfileMetadata.ts';
import {validatePlotfileAudit} from '../../studio/src/host/plotfileAudit.ts';
import {recordedHydro, sourceEvidenceValid} from '../../studio/src/host/plotfileSourceIdentity.ts';
import {PROTOCOL_VERSION} from '../../studio/src/host/contracts.ts';

const root = resolve(process.argv[2]);
async function auditLane(base, lane, backend, sr) {
    const dir = join(base,lane,'output','model_switch');
    const files = (await readdir(dir)).filter(name=>name.endsWith('.h5') && name.includes('_plt_')).sort();
    assert.equal(files.length,3);
    for (const [i,relativePath] of files.entries()) {
        const path = join(dir,relativePath);
        const metadata = await inspectPlotfileMetadata(path);
        const reply = {protocolVersion:PROTOCOL_VERSION,projectId:'switch',relativePath,metadata};
        const audit = validatePlotfileAudit(reply,'switch',relativePath).audit;
        assert.equal(audit.completion.state,'complete');
        assert.equal(audit.scientificIdentity.case,'BurnGradient');
        assert.equal(audit.time,i*5e-11);
        assert.equal(audit.renderEligible,true);
        const id=audit.candidateSourceIdentity;
        assert.equal(id.resolvedBackend,backend);
        assert.equal(id.hydroModel,sr?'srhd':'newtonian');
        assert.equal(recordedHydro(id),(sr?'SRHD':'Newtonian')+' · '+backend.toUpperCase());
        assert(!sourceEvidenceValid({...id, hydroModel:'unknown'}));
        assert(!sourceEvidenceValid({...id, hydroModel:'srhd', effectiveConfigVersion:'arch-effective-configuration-1'}));
        assert(!sourceEvidenceValid({...id, resolvedBackend:[backend]}));
        const fields = new Map(metadata.fields.map(f=>[f.name,f]));
        for (const [name,unit] of [['QHEAT','erg/cm^2/s'],['KAPPA','erg/cm/s/K']]) {
            assert.equal(fields.has(name),sr);
            if (sr) assert.equal(fields.get(name).unit,unit);
        }
        const field = sr ? 'QHEAT' : 'TEMP';
        const values = [];
        for (let block=0;block<metadata.blocks;++block) {
            const request = {field,block,start:[0],count:metadata.cellShape};
            const result = await readPlotfileFieldSlice(path,request);
            const checked = validatePlotfileAudit({...reply,result},'switch',relativePath,request,metadata.file.sha256);
            values.push(...checked.audit.payload.values);
        }
        assert.equal(values.length,metadata.cells);
        assert(values.every(Number.isFinite));
        if (sr && i===0) assert(values.every(v=>v===0));
        else if (sr) assert(Math.max(...values)>0 && Math.min(...values)<0);
        else assert(Math.min(...values)>0);
        console.log(lane,i,metadata.blocks,field,Math.min(...values),Math.max(...values));
    }
}

for (const lane of ['newtonian','srhd','newtonian-again'])
    await auditLane(root,lane,'cpu',lane==='srhd');
if (process.argv[3]) {
    const device = resolve(process.argv[3]);
    for (const lane of ['cuda','sr-device','sr-device-only','newtonian-again'])
        await auditLane(device,lane,'cuda',lane.startsWith('sr-'));
}
for (const [name,reason] of [
    ['unknown-backend',/Invalid formal source evidence/],
    ['wrong-backend',/Contradictory formal runtime identity/],
    ['unit',/declaration for QHEAT/],
    ['basis',/declaration for KAPPA/],
    ['averaging',/declaration for QHEAT/],
    ['missing',/Missing local dataset: KAPPA/],
    ['inactive',/Unexpected heat field/],
]) {
    await assert.rejects(inspectPlotfileMetadata(join(root,'invalid-plots',name+'.h5')),reason);
    console.log('rejected',name);
}

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { inspectPlotfileMetadata } from '../host/plotfileMetadata.ts';
import { PROTOCOL_VERSION } from '../src/host/contracts.ts';
import { requestPlotfileAudit } from '../src/host/plotfileAudit.ts';
import { requestVolume } from '../src/host/requestVolume.ts';
import { fullBox } from '../src/host/plotfileVolume.ts';

const file = new URL('./fixtures/sod-1d.h5',import.meta.url).pathname;
const read = (signal: AbortSignal) => requestPlotfileAudit('session','result.h5',signal);
const problem = (code='BUSY',status=409) => Response.json({error:{code,message:'Host '+code}},{status});

test('one reader can be closing after an abort. Retry only Busy, with identical body and deadline', async t => {
    const metadata = await inspectPlotfileMetadata(file);
    const requests: RequestInit[] = [];
    t.mock.method(globalThis,'fetch',async (url:string, init:RequestInit) => {
        requests.push(init);
        if (requests.length <= 2) return problem();
        if (url.endsWith('/audit-volume')) return problem('WORKER_FAILED',422);
        return Response.json({protocolVersion:PROTOCOL_VERSION,projectId:'session',relativePath:'result.h5',metadata});
    });
    const selection = await read(new AbortController().signal);
    assert.equal(selection.audit.file.sha256,metadata.file.sha256);
    assert.equal(requests.length,3);
    for (const request of requests) {
        assert.equal(request.body,requests[0].body);
        assert.equal(request.signal,requests[0].signal);
    }
    requests.length=0;
    await assert.rejects(requestVolume(selection,{field:'DENS',size:[4,4,4],window:fullBox()},
        new AbortController().signal),/Host WORKER_FAILED/);
    assert.equal(requests.length,3);
});

test('conflicts, persistent load, and cancellation do not start unbounded reads', async t => {
    let code = 'changed-externally', calls = 0;
    const cancel = new AbortController();
    t.mock.method(globalThis,'fetch', async () => {
        if (++calls > 6) throw Error('Exceeded bounded reader retries');
        return problem(code);
    });
    await assert.rejects(read(cancel.signal),/Host changed-externally/);
    assert.equal(calls,1);
    calls=0; code='BUSY';
    await assert.rejects(read(cancel.signal),/Host BUSY/);
    assert.equal(calls,4);
    calls=0;
    const pending=read(cancel.signal);
    setTimeout(()=>cancel.abort(),5);
    await assert.rejects(pending,{name:'AbortError'});
    assert.equal(calls,1);
});

/** All renderer Plotfile requests are read-only. After a browser abort the
 * Host may still be reaping its isolated worker. Only the explicit Busy
 * response permits retry. The saved body and the wall budget never change.
 */
import {hostEndpoint,hostHeaders} from './desktop.ts';
import {record} from './previewValidation.ts';

type Operation = 'metadata' | 'slice' | 'overview' | 'point' | 'volume';
const busyWaitMs = [25, 75, 200];

function waitForReader(ms: number, signal: AbortSignal) {
    return new Promise<void>((resolve, reject) => {
        signal.throwIfAborted();
        const cancel = () => {
            clearTimeout(timer);
            reject(signal.reason);
        };
        const timer = setTimeout(() => {
            signal.removeEventListener('abort', cancel);
            resolve();
        }, ms);
        signal.addEventListener('abort', cancel, {once:true});
    });
}

export async function readPlotfileBytes(response: Response, limit: number) {
    const reader=response.body?.getReader();
    if (!reader) throw Error('Empty Plotfile response.');
    const chunks: Uint8Array[]=[];
    let bytes=0;
    try {
        while (true) {
            const {value,done}=await reader.read();
            if (done) break;
            bytes+=value.length;
            if (bytes>limit) {
                await reader.cancel();
                throw Error('Plotfile response exceeds budget.');
            }
            chunks.push(value);
        }
    } finally {
        reader.releaseLock();
    }
    const data=new Uint8Array(bytes);
    let offset=0;
    for (const chunk of chunks) {
        data.set(chunk,offset);
        offset+=chunk.length;
    }
    return data;
}

export async function postPlotfile(operation: Operation, query: unknown, cancel: AbortSignal) {
    const body=JSON.stringify(query);
    const signal=AbortSignal.any([cancel,AbortSignal.timeout(16000)]);
    for (let attempt=0; ; attempt++) {
        signal.throwIfAborted();
        const response=await fetch(hostEndpoint+'/api/plotfile/audit-'+operation, {
            method:'POST', headers:{...hostHeaders,'Content-Type':'application/json'},
            credentials:'omit', redirect:'error', signal, body,
        });
        if (response.ok) return response;
        if (!response.headers.get('content-type')?.includes('application/json'))
            throw Error('Invalid Plotfile response type.');
        const bytes=await readPlotfileBytes(response,65536);
        const value: unknown=JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(bytes));
        const error=record(value) && record(value.error) ? value.error : undefined;
        if (response.status!==409 || error?.code!=='BUSY' || attempt>=busyWaitMs.length)
            throw Error(typeof error?.message==='string' ? error.message : 'Plotfile read failed ('+response.status+').');
        await waitForReader(busyWaitMs[attempt],signal);
    }
}

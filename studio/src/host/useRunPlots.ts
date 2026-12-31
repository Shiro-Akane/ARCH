/** Poll only the selected private Run. A notice is a candidate, never a
 * displayed frame. A closed file and its native geometry are checked first.
 */
import { useEffect, useRef, useState } from 'react';
import { buildRequest } from './BuildAdapter';
import { matchPublication, readPlotHistory, skipped } from './plotHistory';
import type { PlotHistory, Receipt } from './plotHistory';
import { requestPlotfileAudit, requestPlotfileOverview } from './plotfileAudit';
import type { AuditResponse } from './plotfileAudit';
import { hasNativeVolume, volumeFields } from './plotfileVolume';

export interface RunOwner {
    projectId: string;
    runId: string;
    caseId: string;
    configSha: string;
    finished: boolean;
}
export type PublishedPlot = { source: AuditResponse; receipt: Receipt; recovered: boolean };

function errorText(error: unknown) {
    return error instanceof Error ? error.message : 'Plotfile request failed.';
}

export function useRunPlots(owner: RunOwner, paused: boolean, reload: number) {
    const { projectId, runId, caseId, configSha, finished } = owner;
    const [history, setHistory] = useState<PlotHistory>();
    const [error, setError] = useState('');
    useEffect(() => {
        if (paused) return;
        const request = new AbortController();
        let timer: ReturnType<typeof setTimeout>;
        let retries = 0;
        async function poll() {
            let delay = 1800;
            try {
                const value = await buildRequest('/api/run/'+runId+'/plots', undefined, undefined, request.signal);
                if (request.signal.aborted) return;
                const h = readPlotHistory(value, projectId, runId);
                if (h.caseId !== caseId || h.config !== configSha)
                    throw Error('Run history and saved input have different identities.');
                // Keep a stable selection while polling an unchanged, possibly
                // long-running step. Never restart a large read on a timer.
                setHistory(old => JSON.stringify(old) === JSON.stringify(h) ? old : h);
                setError('');
                if (h.catchingUp) { retries = 0; delay = 150; }
                else if (finished && (!h.partial || ++retries > 3)) return;
            } catch (err) {
                if (request.signal.aborted) return;
                setError(errorText(err));
                if (finished && ++retries > 3) return;
                delay = 3500;
            }
            timer = setTimeout(() => void poll(), delay);
        }
        void poll();
        return () => { request.abort(); clearTimeout(timer); };
    }, [projectId, runId, caseId, configSha, finished, paused, reload]);
    return {history, error};
}

function validateGeometry(a: AuditResponse['audit']) {
    if (a.dimension === 3) {
        if (!hasNativeVolume(a) || !volumeFields(a).length)
            throw Error('3D tracking needs a native Cartesian grid in cm and at least one stored scalar.');
    } else if (!a.candidateNativeGrid || (a.geometry !== 'cartesian'
        && !(a.dimension === 2 && a.candidateNativeGrid.chart === 'cylindrical-rz-pwc'))) {
        throw Error('Open this geometry in Plotfile audit. Run tracking supports Cartesian grids and native axisymmetric r–z overviews.');
    }
}

export function useVerifiedPlot(projectId: string, history: PlotHistory | undefined,
                                wanted: Receipt | undefined, field: string, retry: number,
                                paused: boolean, cancelled: boolean, recovered: boolean) {
    const [plot, setPlot] = useState<PublishedPlot>();
    const [fields, setFields] = useState<string[]>([]);
    const [checking, setChecking] = useState<{request: AbortController; index: number}>();
    const [failure, setFailure] = useState<{identity: string; message: string}>();
    const [gap, setGap] = useState('');
    const [volumeBusy, setVolumeBusy] = useState(false);
    const active = useRef<AbortController | undefined>(undefined);
    const requested = useRef('');
    const displayed = useRef('');
    const scope = JSON.stringify([projectId,history?.runId,history?.binary,history?.config,
        history?.caseId,field,retry]);
    const identity = JSON.stringify([scope,wanted,recovered]);
    const manual = paused ? identity : '';

    // Explicit navigation and cancellation interrupt pending reads. During
    // follow, keep one read alive and coalesce new notices into the latest
    // wanted frame. Otherwise a 2 s read could never survive a 1.8 s poll.
    useEffect(() => () => {
        active.current?.abort();
        active.current = undefined;
        requested.current = '';
    }, [scope,manual,cancelled]);
    useEffect(() => {
        if (!wanted || !history || cancelled || active.current || volumeBusy
            || identity === requested.current || identity === displayed.current) return;
        requested.current = identity;
        const request = new AbortController();
        const { signal } = request;
        active.current = request;
        const read = async (h: PlotHistory, frame: Receipt) => {
            if (signal.aborted) return;
            setChecking({request,index:frame.index});
            setFailure(undefined);
            if (!frame.sha256)
                throw Error('Plotfile #'+frame.index+' exceeds the 64 MiB display limit. Choose an earlier frame or reduce plt_variables for the next run.');
            const path = frame.relativePath;
            let source = await requestPlotfileAudit(projectId, path, signal);
            if (signal.aborted) return;
            matchPublication(source, h, frame);
            validateGeometry(source.audit);
            const available = source.audit.dimension === 3 ? [] : source.audit.fields.map(f => f.name);
            if (source.audit.dimension < 3) {
                const name = field || (available.includes('DENS') ? 'DENS' : available[0]);
                if (!name || !available.includes(name)) {
                    setFields(available);
                    throw Error('The selected scalar is missing in #'+frame.index+'. Select another field or check plt_variables.');
                }
                const query = {field:name, width:32, height:source.audit.dimension === 1 ? 1 : 24};
                source = await requestPlotfileOverview(projectId, path, signal, query, frame.sha256);
                if (signal.aborted) return;
                matchPublication(source, h, frame);
            }
            setFields(available);
            setGap(skipped(h, plot?.receipt.index, frame.index));
            displayed.current = identity;
            // Volume and metadata requests share a single isolated reader.
            // Queue the next audit until the child has released that reader.
            setVolumeBusy(source.audit.dimension === 3);
            setPlot({source, receipt:frame, recovered});
        };
        // Let cleanup cancel a replaced selection before allocating a reader.
        queueMicrotask(() => {
            void read(history,wanted).catch(err => {
                if (!signal.aborted) setFailure({identity,message:errorText(err)});
            }).finally(() => {
                if (active.current === request) active.current = undefined;
                setChecking(job => job?.request === request ? undefined : job);
            });
        });
    }, [projectId,identity,history,wanted,field,manual,cancelled,recovered,checking,volumeBusy,plot]);
    const status = checking && !cancelled ? 'Checking publication #'+checking.index+'…' : '';
    const error = cancelled ? 'Frame read cancelled.' : failure?.identity === identity ? failure.message : '';
    return {plot, fields, status, error, gap, busy:!!status, volumeBusy, setVolumeBusy};
}

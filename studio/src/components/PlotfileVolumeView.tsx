/** A single publication-pinned display. Metadata, exact cells and scalar
 * columns use separate bounded requests. Camera and scale live above the
 * frame change; the last good frame identifies its own file even on failure.
 */
import { useCallback, useEffect, useRef, useState } from 'react';
import { comparisonIssue, frameKey, makeFrame, onSegment, selectFrame } from '../data/plotVolume';
import type { FrameSelection, PlotFrame } from '../data/plotVolume';
import { requestPlotfilePoint } from '../host/plotfileAudit';
import type { AuditResponse } from '../host/plotfileAudit';
import { axes3, copyVolumeRequest, fullBox, hasNativeVolume, triple, volumeFields } from '../host/plotfileVolume';
import type { Chord, Column, Triple, VolumeRequest } from '../host/plotfileVolume';
import { requestVolume } from '../host/requestVolume';
import { useVolumeReference } from '../state/useVolumeReference';
import { ScalarVolume } from './Preview/InitVolume';
import { PlotVolumeSlice } from './PlotVolumeSlice';
import './PlotfileVolumeView.css';

type Props = { source: AuditResponse; disabled: boolean; index?: number; follow?: boolean; onBusy?: (busy:boolean) => void };
type Probe = { frame: PlotFrame; point: Triple; raw: AuditResponse; ray?: Chord; column?: Column };

function Evidence({ result }: { result: Probe }) {
    const { raw, point, column, ray, frame } = result;
    const data = raw.audit.payload!;
    const native = data.nativeCells!;
    return <div className="plt-native-result">
        <strong>Last inspected native cell · {data.field} = {data.values[0]} {data.unit}</strong>
        <p>[{point.join(', ')}] cm · level {native.level} · block {data.block} · stored index {data.linearIndices[0]}</p>
        <p>Recorded volume {native.cellMeasure[0]} cm³ · {frame.source.relativePath}</p>
        {ray && column && <>
            <p>Ray [{ray.start.join(', ')}] → [{ray.end.join(', ')}] cm</p>
            <p>∫ {data.field} dℓ = {column.integral} ({data.unit}) cm · {column.cells} cells · {column.length} cm</p>
        </>}
    </div>;
}

function Controls({source,disabled,apply}: Props & { apply: (selection: VolumeRequest) => void }) {
    const fields = volumeFields(source.audit);
    const [key,setKey] = useState('');
    const [size,setSize] = useState(32);
    const [window,setWindow] = useState(fullBox);
    const field = key || fields[0]?.name || '';
    const update = (side:'lo'|'hi', axis:number, value:number) =>
        setWindow({ ...window, [side]: triple(i => i === axis ? value : window[side][i]) });
    if (!hasNativeVolume(source.audit)) return <p>3D display requires a completed Cartesian publication with a native grid in cm.</p>;
    return <>
        <div className="ic-volume-tools">
            <label>Scalar <select value={field} onChange={e=>setKey(e.target.value)}>
                {!fields.some(f=>f.name===field) && <option value={field}>{field || 'No scalar'} · unavailable</option>}
                {fields.map(f=><option key={f.name} value={f.name}>{f.name} · {f.unit}</option>)}
            </select></label>
            <label>Bins per axis <select value={size} onChange={e=>setSize(+e.target.value)}>
                {[16,32,48,64].map(n=><option key={n}>{n}</option>)}
            </select></label>
            <button disabled={disabled || !fields.some(f=>f.name===field)}
                onClick={()=>apply({field, size:[size,size,size], window})}>Read 3D volume</button>
        </div>
        <details><summary>Window · fraction of domain</summary>
            {axes3.map(a=><div key={a} className="ic-volume-tools">
                {(['lo','hi'] as const).map(side=><label key={side}>{'XYZ'[a]} {side}
                    <input type="number" min="0" max="1" step="0.01"
                        value={Number.isFinite(window[side][a]) ? window[side][a] : ''}
                        onChange={e=>update(side,a,e.target.valueAsNumber)}/></label>)}
            </div>)}
            <button onClick={()=>setWindow(fullBox())}>Full domain</button>
        </details>
        <p>Missing a field? Add the scalar to plt_variables for the next run.
            Available here · {fields.map(f=>f.name).join(', ') || 'none'}</p>
    </>;
}

// Only a completed read replaces the frame. Feedback belongs to the request
// source, so a file change cannot inherit a busy indicator or an error.
type ReadState = { source: AuditResponse; busy: boolean; message: string };

function useVolumeRead(source: AuditResponse, onBusy: Props['onBusy']) {
    const [feedback,setFeedback] = useState<ReadState>();
    const active = useRef<AbortController | null>(null);
    const stop = useCallback(() => {
        if (!active.current) return;
        active.current.abort();
        active.current = null;
        onBusy?.(false);
    }, [onBusy]);
    useEffect(() => stop, [source,stop]);

    const read = useCallback(async (label: string, job: (signal: AbortSignal) => Promise<() => void>) => {
        active.current?.abort();
        const token = new AbortController();
        active.current = token;
        onBusy?.(true);
        setFeedback({source,busy:true,message:label});
        let message = '';
        try {
            const publish = await job(token.signal);
            if (!token.signal.aborted) publish();
        } catch (error) {
            message = error instanceof Error ? error.message : 'Volume read failed.';
        } finally {
            if (active.current === token) {
                active.current = null;
                onBusy?.(false);
                setFeedback({source,busy:false,message});
            }
        }
    }, [onBusy,source]);
    const cancel = () => {
        stop();
        setFeedback({source,busy:false,message:'Read cancelled.'});
    };
    return {read,cancel,busy:feedback?.source === source && feedback.busy,
        message:feedback?.source === source ? feedback.message : ''};
}

export function PlotfileVolumeView({ source, disabled, follow, index, onBusy }: Props) {
    const [display,setDisplay] = useState<FrameSelection>();
    const { frame, selected = 0 } = display ?? {};
    const [axis,setAxis] = useState(2);
    const [probe,setProbe] = useState<Probe>();
    const [compare,setCompare] = useState(false);
    const [view,setView] = useState<'slice'|'rays'>('rays');
    const {read,cancel,busy,message} = useVolumeRead(source,onBusy);
    const retained = useRef<VolumeRequest | null>(null);
    const {pin} = useVolumeReference();

    const load = useCallback((selection: VolumeRequest) => {
        void read('Checking native leaves and averaging the selected field…',async signal => {
            const query = copyVolumeRequest(selection);
            const result = await requestVolume(source,query,signal);
            const next = makeFrame(source,result,index);
            return () => {
                retained.current = query;
                setDisplay(previous => selectFrame(next,previous));
                setProbe(undefined);
            };
        });
    }, [read,source,index]);

    useEffect(() => {
        if (!follow || !hasNativeVolume(source.audit)) return;
        const field = volumeFields(source.audit)[0]?.name;
        if (!field) return;
        // A superseded mount must not occupy the sole Host reader.
        let current = true;
        queueMicrotask(() => {
            if (current) load(retained.current ?? {field,size:[32,32,32],window:fullBox()});
        });
        return () => { current = false; };
    }, [source,follow,load]);

    function inspect(current: PlotFrame, point:Triple, ray?: Chord) {
        void read('Checking the stored point and selected path…',async signal => {
            const { projectId, relativePath, audit } = current.source;
            const raw = await requestPlotfilePoint(projectId,relativePath,signal,
                {field:current.field.key,point},audit.file.sha256);
            if (!raw.audit.payload?.nativeCells) throw Error('The selected cell lacks native geometry.');
            const found: Probe = { frame:current, point, raw };
            if (ray && !signal.aborted) {
                found.ray = ray;
                found.column = (await requestVolume(current.source,{...current.selection,ray},signal)).info.column;
            }
            return () => setProbe(found);
        });
    }

    const issue = frame && comparisonIssue(frame,pin);
    const current = frame && frameKey(source,frame.selection,index) === frameKey(frame.source,frame.selection,frame.index);
    const select = (n:number, normal?:number) => {
        if (frame) setDisplay({ frame, selected: n });
        if (normal !== undefined) { setAxis(normal); setView('slice'); }
    };
    return <section className="plt-volume" aria-label="Plotfile ray casting">
        <h3>3D leaf inspection</h3>
        <Controls source={source} disabled={disabled || busy} apply={load}/>
        {busy && <button onClick={cancel}>Cancel volume read</button>}
        <p role="status">{message}</p>
        {frame && <>
            <strong>{current ? 'Displayed' : 'Previous frame'} · {frame.field.key} · t = {frame.source.audit.time} s
                {frame.index !== undefined && ' · #'+frame.index}</strong>
            <p>{frame.source.relativePath} · {frame.source.audit.candidateSourceIdentity?.runId}</p>
            <p>SHA-256 {frame.source.audit.file.sha256}</p>
            <p>{frame.selection.size.join(' × ')} bins · [{frame.bounds.lo.join(', ')}] → [{frame.bounds.hi.join(', ')}] cm</p>
            <p>{frame.source.audit.cells} native cells · finest level {frame.highest} · full-file range
                {' '}{frame.extrema[0]} to {frame.extrema[1]} {frame.field.unit}</p>
            <div className="ic-volume-tools">
                <button aria-pressed={view==='rays'} onClick={()=>setView('rays')}>Ray casting</button>
                <button aria-pressed={view==='slice'} onClick={()=>setView('slice')}>Slice</button>
                {issue ? <span>{issue}</span> : <label><input type="checkbox" checked={compare}
                    onChange={e=>setCompare(e.target.checked)}/>Compare with Init at t = 0 s</label>}
            </div>
            <div hidden={view!=='rays'}>
                <ScalarVolume key={frame.field.key} data={frame.grid} field={frame.field} current={!!current}
                    selected={selected} onSelect={select} plot={{
                        bounds:frame.bounds, time:frame.source.audit.time, busy:busy || disabled,
                        reference:compare && !issue ? pin : undefined,
                        onProbe:(chord,depth)=>inspect(frame,onSegment(chord,depth),chord)
                    }}/>
            </div>
            {view==='slice' && <PlotVolumeSlice frame={frame} selected={selected} axis={axis}
                select={select} inspect={point=>inspect(frame,point)} disabled={busy || disabled}/>}
            {probe?.frame === frame && <Evidence result={probe}/>}
        </>}
    </section>;
}

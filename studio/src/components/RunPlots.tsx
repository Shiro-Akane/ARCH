/** A per-Run inspector. The dialog owns all readers. Closing it has no
 * process-control side effects, including during a large native leaf read.
 */
import { useEffect, useRef, useState } from 'react';
import { recordedHydro } from '../host/plotfileSourceIdentity';
import { createPortal } from 'react-dom';
import { FindPublication } from './FindPublication';
import { holdPlot, plotChoices } from '../host/plotHistory';
import type { PlotSelection } from '../host/plotHistory';
import { useRunPlots, useVerifiedPlot } from '../host/useRunPlots';
import type { RunOwner } from '../host/useRunPlots';
import { requestPlotfileAudit, requestPlotfilePoint, storedCellIndices } from '../host/plotfileAudit';
import type { AuditResponse } from '../host/plotfileAudit';
import { PlotfileNativeInspector } from './PlotfileNativeInspector';
import { PlotfileOverviewView } from './PlotfileOverviewView';
import { PlotfileVolumeView } from './PlotfileVolumeView';
import './ProjectPlotfileAudit.css';
import './RunPlots.css';

function Plane({ source, disabled, onBusy }: { source: AuditResponse; disabled: boolean; onBusy: (busy: boolean) => void }) {
    const { projectId, relativePath, audit } = source;
    const { field } = audit.overview!;
    const [cell, setCell] = useState<AuditResponse>();
    const [message, setMessage] = useState('');
    const active = useRef<AbortController | null>(null);
    useEffect(() => () => active.current?.abort(), []);
    async function inspect(at: number | number[]) {
        active.current?.abort();
        const job = new AbortController();
        active.current = job;
        onBusy(true);
        const sha = audit.file.sha256;
        setMessage('Checking the stored cell…');
        try {
            let sample: AuditResponse;
            if (typeof at === 'number') {
                const block = Math.floor(at/audit.cellShape.reduce((x,y) => x*y,1));
                const ijk = storedCellIndices(audit,block,at);
                const start = ijk.slice(0,audit.dimension).reverse();
                const query = { field, block, start, count:audit.cellShape.map(() => 1) };
                sample = await requestPlotfileAudit(projectId,relativePath,job.signal,query,sha);
            } else {
                sample = await requestPlotfilePoint(projectId,relativePath,job.signal,{field,point:at},sha);
            }
            if (job.signal.aborted) return;
            if (!sample.audit.payload?.nativeCells) throw Error('No native cell at the selected position.');
            setCell(sample);
            setMessage('');
        } catch (err) {
            if (!job.signal.aborted) setMessage(err instanceof Error ? err.message : 'Cell read failed.');
        } finally {
            if (active.current === job) { active.current = null; onBusy(false); }
        }
    }
    return <>
        <PlotfileOverviewView samples={source} disabled={disabled}
            onInspect={index => void inspect(index)} onPoint={point => void inspect(point)}/>
        {message && <p role="status">{message}</p>}
        {cell && <PlotfileNativeInspector samples={cell} row={0}/>}
    </>;
}

function Viewer({owner, close}: {owner:RunOwner; close:()=>void}) {
    const dialog = useRef<HTMLDialogElement>(null);
    const [reload, setReload] = useState(0);
    const [field, setField] = useState('');
    const [paused, setPaused] = useState<PlotSelection | null>(null);
    const [cancelled, setCancelled] = useState(false);
    const [finding, setFinding] = useState(false);
    function select(choice: PlotSelection | null, cancel = false) {
        setCancelled(cancel);
        setPaused(choice);
    }
    const {history:h, error} = useRunPlots(owner,finding||!!paused,reload);
    const latest = h?.frames.at(-1);
    const frames = plotChoices(h?.frames ?? [],paused);
    const wanted = paused?.receipt ?? latest;
    const display = useVerifiedPlot(owner.projectId,h,wanted,field,reload,!!paused,cancelled,!!paused?.recovered);
    const shown = display.plot;
    const overview = shown?.source.audit.overview;
    const options = display.fields;
    useEffect(() => {
        const element = dialog.current!;
        element.showModal();
        return () => element.close();
    }, []);
    function pause(cancel = false) {
        if (wanted) select(holdPlot(shown,wanted,!!paused?.recovered),cancel);
    }
    const selected = field || overview?.field || options[0] || '';
    return <dialog className="run-plots project-plotfile-audit" ref={dialog}
                   onCancel={close} aria-label="Run Plotfiles">
        <header>
            <div><strong>{owner.caseId}</strong>
                <span>{h?.mode==='restart'?'Restart':'Run'} · {owner.runId}</span></div>
            <button type="button" onClick={close} autoFocus>Close</button>
        </header>
        {finding && h ? <FindPublication history={h} projectId={owner.projectId}
            close={()=>setFinding(false)} choose={frame=>{
                select({receipt:frame,recovered:!h.frames.some(x=>x.index===frame.index)});
                setFinding(false);
                setReload(n=>n+1);
            }}/> : <div className="run-plot-choices">
            <label>Publication <select value={wanted?.index ?? ''} disabled={!wanted}
                onChange={event=>{
                    const receipt=frames.find(x=>x.index===+event.target.value);
                    if(receipt) select({receipt,recovered:!h?.frames.some(x=>x.index===receipt.index)});
                }}>
                {!wanted && <option value="">Waiting for a file</option>}
                {frames.map(x=><option value={x.index} key={x.index}>
                    #{x.index} · {x.time} s{x.sha256 ? '' : ' · over 64 MiB'}
                </option>)}
            </select></label>
            <button onClick={()=>paused===null ? pause() : select(null)} disabled={!wanted && paused===null}>
                {paused===null?'Pause tracking':'Follow latest'}</button>
            <button onClick={()=>{setCancelled(false);setReload(n=>n+1);}} disabled={display.busy}>Refresh</button>
            {h && <button disabled={display.busy||display.volumeBusy} onClick={()=>setFinding(true)}>
                Rescan outputs</button>}
            {display.busy && <button onClick={()=>pause(true)}>Cancel read</button>}
            {options.length>0 && <label>Field <select value={selected} onChange={e=>{setCancelled(false);setField(e.target.value);}}>
                {!options.includes(selected) && <option value={selected}>{selected} · missing</option>}
                {options.map(key=><option key={key}>{key}</option>)}
            </select></label>}
        </div>}
        <p className="run-plot-status" role="status">
            {finding ? 'Scanning' : paused!==null ? 'Paused' : owner.finished ? 'Run ended' : 'Following publications'}
            {latest && ' · Latest notice #'+latest.index}
            {h?.catchingUp && ' · Catching up with the Run log'}
            {h?.partial && ' · Waiting for a complete record'}
            {h?.omitted ? ' · '+h.omitted+' older entries outside the history window' : ''}
            {h?.rejected ? ' · '+h.rejected+' invalid notices ignored' : ''}
            {display.gap && ' · '+display.gap}
            {display.status && ' · '+display.status}
        </p>
        {(error || display.error) && <p role="alert">{error || display.error}
            {shown && ' The previous view remains available below.'}</p>}
        {h && !latest && !shown && <p>No publication notice for this Run yet. For periodic Plotfiles, set
            {' '}<code>plt_dt</code> in seconds or <code>plt_dstep</code> in steps to a positive value.
            Older executables without Run notices can be inspected in Plotfile audit.</p>}
        {shown && <section aria-label="Verified publication">
            <div className="run-plot-title">
                <strong>{shown.source.audit.dimension===3 ? 'Verified file' : 'Displayed'} #{shown.receipt.index}</strong>
                <span>t = {shown.receipt.time} s</span>
                <span>{shown.source.audit.dimension}D · {shown.source.audit.geometry}</span>
                <span>{recordedHydro(shown.source.audit.candidateSourceIdentity)}</span>
                <span>{shown.source.audit.blocks} blocks</span>
            </div>
            {shown.recovered && <p>Recovered from the embedded Run identity. The file digest was
                measured during this scan. No original notice was available in this window.</p>}
            <details><summary>{shown.source.relativePath}</summary>
                <p>Core run {shown.receipt.plotRun}</p>
                <p>File SHA-256 <code>{shown.receipt.sha256}</code></p>
                <p>Input SHA-256 <code>{owner.configSha}</code></p>
                <p>Effective configuration SHA-256 <code>{shown.receipt.effective}</code></p>
                <p>Executable SHA-256 <code>{shown.source.audit.candidateSourceIdentity?.binarySha256}</code></p>
            </details>
            {overview
                ? <Plane key={shown.receipt.sha256+'/'+overview.field} source={shown.source} disabled={display.busy||finding} onBusy={display.setVolumeBusy}/>
                : <PlotfileVolumeView source={shown.source} disabled={display.busy||finding} onBusy={display.setVolumeBusy} follow index={shown.receipt.index}/>}
        </section>}
    </dialog>;
}

export function RunPlots(owner: RunOwner) {
    const [open, setOpen] = useState(false);
    return <>
        <button type="button" onClick={()=>setOpen(true)} aria-haspopup="dialog">View Plotfiles</button>
        {open && createPortal(<Viewer key={JSON.stringify([owner.projectId,owner.runId,owner.caseId,owner.configSha])}
            owner={owner} close={()=>setOpen(false)}/>, document.body)}
    </>;
}

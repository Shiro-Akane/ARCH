/** Optional recovery for a missed console event. A scanned name alone is
 * never eligible for display. Re-read the selected file before returning it.
 */
import { useEffect, useRef, useState } from 'react';
import { buildRequest } from '../host/BuildAdapter';
import { readCandidates, recoverPublication } from '../host/plotHistory';
import type { PlotHistory, Receipt } from '../host/plotHistory';
import { requestPlotfileAudit } from '../host/plotfileAudit';

type Props = {
    projectId: string;
    history: PlotHistory;
    choose: (frame: Receipt) => void;
    close: () => void;
};

export function FindPublication({projectId,history,choose,close}: Props) {
    const [error, setError] = useState('');
    const [result,setResult] = useState<ReturnType<typeof readCandidates>>();
    const [file,setFile] = useState('');
    const [pending,setPending] = useState(false);
    const current = useRef<AbortController | null>(null);
    useEffect(()=>{
        const job = new AbortController();
        current.current = job;
        void buildRequest('/api/run/'+history.runId+'/plot-candidates',undefined,undefined,job.signal)
            .then(value=>{
                if (job.signal.aborted) return;
                const listing = readCandidates(value,projectId,history);
                setResult(listing);
                setFile(listing.candidates[0] ?? '');
            }).catch(err=>{ if (!job.signal.aborted) setError(String(err)); });
        return ()=>current.current?.abort();
    },[projectId,history]);

    async function recover() {
        if (pending || !file || !result?.candidates.includes(file)) return;
        const job = new AbortController();
        current.current = job;
        setPending(true);
        setError('');
        try {
            const source = await requestPlotfileAudit(projectId,file,job.signal);
            if (job.signal.aborted) return;
            if (source.relativePath !== file) throw Error('The selected file changed.');
            choose(recoverPublication(source,history));
        } catch (err) {
            if (!job.signal.aborted) setError(String(err));
        } finally {
            if (!job.signal.aborted) setPending(false);
        }
    }
    return <section aria-label="Recover a publication">
        <p>Unverified names in the reserved output folders. Select a file to check its embedded Run ID,
            sequence and input hashes. Modification time cannot establish ownership.</p>
        <div className="run-plot-choices">
            {result && !result.candidates.length && <span>No candidate found.</span>}
            {result && result.candidates.length>0 && <label>Candidate
                <select disabled={pending} value={file} onChange={e=>setFile(e.target.value)}>
                    {result.candidates.map(path=><option key={path} value={path}>{path}</option>)}
                </select></label>}
            <button disabled={pending||!file} onClick={()=>void recover()}>
                {pending?'Checking…':'Verify file'}</button>
            <button onClick={close}>Cancel scan</button>
        </div>
        {result?.truncated && <p>Scan limited to 2,048 entries and 128 files. Other files can be inspected in Plotfile audit.</p>}
        {error && <p role="alert">{error}</p>}
    </section>;
}

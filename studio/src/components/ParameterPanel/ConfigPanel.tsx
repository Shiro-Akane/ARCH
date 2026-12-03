/**
 * Compose configuration controls, source diagnostics and editor focus. Working-copy edits remain separate from Save, Build and confirmed Run.
 */
import { forbiddenParameters } from '../../data/parameterLayout';
import { desktop } from '../../host/desktop';
import { StandardCatalog } from './StandardCatalog';
import { caseParameterMatches, physicalUnit } from './parameterPresentation';
import { parameterUnit, catalogOptions } from '../../data/parameterCatalog';
import { sameBuildScope } from '../../host/configurationContracts';
import { currentInspection } from '../ConfigurationBridge';
import { pairingSuspicion, previewMetadataMatches } from '../../data/configurationIdentity';
import { useCoreParameters } from '../../state/coreParameters';
import type { WorkingCopy } from '../../data/RealInitPreviewProvider';
import { serializePar } from '../../data/ParDocument';
import { useHost } from '../../host/hostContext';
import { ConfigAdapter, ConfigRequestError } from '../../host/ConfigAdapter';
import { associateConfig, diskStatus } from '../../host/configLifecycle';
import type { ConfigLifecycleState, ConfigReadResponse } from '../../host/contracts';
import { EditHistory, historyShortcut } from '../../state/editHistory';
import type { ParameterDetails } from '../Inspector/ParameterInspector';
import { useEffect, useMemo, useRef, useState } from 'react';
import { createLatestRequest, selectedFile } from '../../data/latestRequest';
import { enumControls } from './controlContract';
import { ConfigControl } from './ConfigControl';
import { PairedFields } from './PairedFields';
import { BlockNavigator } from './BlockNavigator';
import { blockSummary, observedDimension, advancedKey, matchesParameter, friendlyLabels } from './panelPresentation';
import type { CoreGroup } from '../../data/parSchema';
import { parSchema } from '../../data/parSchema';
import { effectiveEntries } from '../../data/ParDocument';
import { isRetiredParameter, removeForbiddenParameter, removeRetiredParameter, loadPar, editPar, parStatus, parErrors, revertPar, exportDraft } from '../../state/parState';
import type { ParState } from '../../state/parState';
export function ConfigPanel({ onEdit, onInspect, active, onWorkingCopy }: {
    active: boolean;
    onWorkingCopy?: (copy: WorkingCopy | null) => void;
    onEdit: () => void;
    onInspect: (p: ParameterDetails | null) => void;
}) {
    const core = useCoreParameters();
    const registerEdit = core.registerEdit;
    const registerFocus = core.registerFocus;
    const host = useHost();
    const api = useRef(new ConfigAdapter());
    const [lifecycle, setLifecycle] = useState<ConfigLifecycleState>({ diskState: 'unknown' });
    const [pending, setPending] = useState<'project' | 'reload' | 'browser' | null>(null);
    const [busy, setBusy] = useState(false);
    const [conflict, setConflict] = useState(false);
    const [remotePath,setRemotePath] = useState<string|null>(null);
    const [saveAsOpen, setSaveAsOpen] = useState(false);
    const [destination, setDestination] = useState('');
    const history = useRef(new EditHistory<ParState>());
    const [selectedKey, setSelectedKey] = useState<string | null>(null);
    const [state, setState] = useState<ParState | null>(null);
    const [message, setMessage] = useState('');
    const [query, setQuery] = useState('');
    const [customQuery, setCustomQuery] = useState('');
    const [block, setBlock] = useState<CoreGroup>('Grid');
    const latest = useRef(createLatestRequest());
    const fileInput = useRef<HTMLInputElement>(null);
    useEffect(() => { if (!message)
        return; const timer = setTimeout(() => setMessage(''), 6000); return () => clearTimeout(timer); }, [message]);
    const schema = useMemo(() => {
        if (!host.connected || core.schema?.projectId !== host.snapshot?.session.projectId || !sameBuildScope(core.schema, core.configurationScope))
            return;
        const s = core.schema?.core;
        if (!s)
            return;
        return [...s.parameters, ...s.auxiliaryParameters, ...(s.caseDeclarations.find(c => c.caseId === core.model)?.parameters ?? [])];
    }, [core.schema, host.snapshot?.session.projectId, host.connected, core.configurationScope, core.model]);
    const retiredKeys = schema ? core.schema?.core.retiredKeys : undefined;
    let workingText = state?.document.raw ?? '';
    try {
        if (state)
            workingText = serializePar(state.document, state.changes, state.removedKeys);
    }
    catch { /* Invalid edits remain visible; actions are blocked. */ }
    const inspection = host.connected ? currentInspection(core, workingText) : undefined;
    const errors = state ? parErrors(state, schema, retiredKeys) : {};
    for (const d of inspection?.diagnostics ?? [])
        if (d.severity === 'error')
            errors[d.parameterKey ?? 'Configuration'] = d.message;
    const invalid = Object.keys(errors).length > 0 || !schema || !inspection || inspection.status !== 'ok';
    const hostPath = lifecycle.association && host.snapshot?.session.projectId === lifecycle.association.projectId ? host.snapshot.session.projectRoot + '/' + lifecycle.association.relativePath : undefined;
    useEffect(() => { if (!state) {
        onWorkingCopy?.(null);
        return;
    } onWorkingCopy?.({ text: workingText, filename: state.filename, valid: !invalid, dirty: workingText !== state.document.raw, hostPath }); }, [state, workingText, invalid, hostPath, onWorkingCopy]);
    const coreParameters = previewMetadataMatches(core.snapshot?.result, core.buildScope, core.model) && core.buildScope?.projectId === host.snapshot?.session.projectId ? core.snapshot?.result.core.parameterMetadata?.parameters ?? [] : [];
    const currentPreview = core.snapshot?.text === workingText && previewMetadataMatches(core.snapshot.result, core.buildScope, core.model) ? core.snapshot.result.core : undefined;
    function customUnit(key: string) {
        const axis = currentPreview?.graphicalBindings?.items.find(b => b.parameterKey === key)?.axis;
        const unit = (axis ? currentPreview?.data?.axes.find(a => a.name === axis)?.unit : undefined) ?? currentPreview?.parameterMetadata?.parameters.find(p => p.key === key)?.unit;
        return unit;
    }
    const entries = state ? [...effectiveEntries(state.document).filter(e => !state.removedKeys?.includes(e.key)), ...Object.keys(state.changes).filter(key => !state.document.entries.some(e => e.key === key)).map(key => ({ key, value: state.changes[key], line: 0, start: 0, end: 0 }))] : [];
    const [overwrite, setOverwrite] = useState<{
        text: string;
        model: string;
        path: string;
        projectId: string;
    } | null>(null);
    const warning = pairingSuspicion(core.model, state?.filename ?? '');
    const values = state ? Object.fromEntries(entries.map(e => [e.key, state.changes[e.key] ?? e.value])) : {};
    const dimension = observedDimension(values);
    useEffect(() => { if (!active)
        return; const handler = (e: KeyboardEvent) => { if (e.defaultPrevented || !state || busy)
        return; const action = historyShortcut(e.key, e.ctrlKey, e.metaKey, e.shiftKey); if (action) {
        e.preventDefault();
        setState(history.current[action](state));
        onEdit();
    } }; window.addEventListener('keydown', handler); return () => window.removeEventListener('keydown', handler); }, [active, state, onEdit, busy]);
    useEffect(() => {
        const currentEntries = state ? [...effectiveEntries(state.document).filter(e => !state.removedKeys?.includes(e.key)), ...Object.keys(state.changes).filter(key => !state.document.entries.some(e => e.key === key)).map(key => ({ key, value: state.changes[key], line: 0 }))] : [];
        const currentMeta = previewMetadataMatches(core.snapshot?.result, core.buildScope, core.model) ? core.snapshot?.result.core.parameterMetadata?.parameters ?? [] : [];
        const entry = state && (currentEntries.find(e => e.key === selectedKey) ?? (selectedKey && (currentMeta.some(m => m.key === selectedKey) || schema?.some(m => m.key === selectedKey)) ? { key: selectedKey, value: '', line: 0 } : undefined));
        const standard = schema?.find(m => m.key === entry?.key) || schema?.find(m => m.key === selectedKey);
        const meta = entry ? parSchema[entry.key] : undefined;
        onInspect(entry && state ? { key: entry.key, label: standard ? entry.key : friendlyLabels[entry.key] ?? entry.key, value: state.changes[entry.key] ?? (entry.line === 0 ? '' : entry.value), raw: entry.value, saved: lifecycle.association ? effectiveEntries(state.document).filter(e => !state.removedKeys?.includes(e.key)).find(e => e.key === entry.key)?.value : undefined, workingSource: Object.hasOwn(state.changes, entry.key) || entry.line > 0 ? 'explicit' : 'missing', line: entry.line, type: standard?.type ?? meta?.type ?? 'untyped text', options: standard ? catalogOptions(standard) : enumControls[entry.key] ?? meta?.options, range: meta?.range, error: parErrors(state, schema, retiredKeys)[entry.key] ?? inspection?.diagnostics.find(d => d.severity === 'error' && d.parameterKey === (standard?.aliasOf ?? entry.key))?.message, unit: standard ? parameterUnit(standard, inspection?.parameters.find(p => p.key === (standard.aliasOf ?? standard.key)), inspection?.coordinates) : core.snapshot?.text === workingText && previewMetadataMatches(core.snapshot.result, core.buildScope, core.model) ? core.snapshot.result.core.data?.axes.find(a => a.name === core.snapshot?.result.core.graphicalBindings?.items.find(b => b.parameterKey === entry.key)?.axis)?.unit ?? undefined : undefined, schemaDefault: standard?.allowedDefault?.value, parsed: inspection?.parameters.find(p => p.key === (standard?.aliasOf ?? entry.key)), evidence: standard ? 'ARCH --config-schema' : meta?.evidence } : null);
    }, [state, selectedKey, onInspect, core.snapshot, core.model, core.buildScope, schema, retiredKeys, inspection, lifecycle.association, workingText]);
    useEffect(() => { registerEdit((key, value) => { if (!state || busy || isRetiredParameter(key, retiredKeys))
        return; const next = editPar(state, key, value, retiredKeys); history.current.record(state, next); setState(next); setSelectedKey(key); onEdit(); }); return () => { registerEdit(null); }; }, [registerEdit, state, busy, onEdit, retiredKeys]);
    const inserted = state ? Object.keys(state.changes).filter(key => !effectiveEntries(state.document).filter(e => !state.removedKeys?.includes(e.key)).some(e => e.key === key)) : [];
    const missing = state ? coreParameters.filter(m => !isRetiredParameter(m.key, retiredKeys) && !schema?.some(p => p.key === m.key) && !entries.some(e => e.key === m.key)) : [];
    useEffect(() => { registerFocus(setSelectedKey); return () => registerFocus(null); }, [registerFocus]);
    const associated = !!lifecycle.association;
    const writable = host.connected && host.snapshot?.host.capabilities.writeConfig === true;
    const canSave = writable && associated && host.snapshot?.session.projectId === lifecycle.association?.projectId && host.snapshot?.session.parameterFile?.relativePath === lifecycle.association?.relativePath;
    const disk = ['changed-externally', 'missing', 'read-error'].includes(lifecycle.diskState) ? lifecycle.diskState : host.snapshot ? diskStatus(lifecycle, host.snapshot) : 'unknown';
    function loaded(read: ConfigReadResponse, replace: boolean) { const next = associateConfig(read); history.current.reset(); setSelectedKey(null); setState(next.state); setLifecycle(next.lifecycle); setConflict(false); if (replace)
        onEdit(); }
    function failed(error: unknown) { setMessage(error instanceof Error ? error.message : 'Configuration operation failed; Working Copy kept.'); if (error instanceof ConfigRequestError) {
        if (error.info.code === 'changed-externally') {
            setConflict(true);
            setLifecycle(v => ({ ...v, diskState: 'changed-externally' }));
        }
        if (error.info.code === 'not-found')
            setLifecycle(v => ({ ...v, diskState: 'missing' }));
    } }
    async function openProject() { if (busy || !host.connected)
        return; setBusy(true); try {
        loaded(await api.current.read(), true);
        setMessage('Project configuration loaded');
    }
    catch (error) {
        failed(error);
    }
    finally {
        setBusy(false);
    } }
    async function save(confirmed = false) { if (!state || !canSave || busy)
        return false; const a = lifecycle.association!; if (warning && !confirmed) {
        setOverwrite({ text: workingText, model: core.model, path: a.relativePath, projectId: a.projectId });
        return false;
    } if (confirmed && (!overwrite || overwrite.text !== workingText || overwrite.model !== core.model || overwrite.path !== a.relativePath || overwrite.projectId !== a.projectId)) {
        setOverwrite(null);
        setMessage('Configuration changed; confirm the current overwrite target again.');
        return false;
    } setOverwrite(null); setBusy(true); try {
        const a = lifecycle.association!;
        const result = await api.current.save({ projectId: a.projectId, relativePath: a.relativePath, expectedFingerprint: lifecycle.savedFingerprint!, text: exportDraft(state).text });
        loaded(result, false);
        host.update(result.project);
        setMessage(invalid ? 'Draft saved; configuration issues remain.' : 'Configuration saved to disk');
        return true;
    }
    catch (error) {
        failed(error);
        return false;
    }
    finally {
        setBusy(false);
    } }
    async function openDesktop(remote?: string) {
        if (busy || (!remote && !desktop?.openPath) || !host.connected || !host.snapshot)
            return;
        const projectId = host.snapshot.session.projectId;
        setBusy(true);
        try {
            const relativePath = remote ?? await desktop?.openPath?.();
            if (!relativePath)
                return;
            const result = await api.current.open({ projectId, relativePath });
            setRemotePath(null);
            loaded(result, true);
            host.update(result.project);
            setMessage('Project configuration loaded');
        }
        catch (error) {
            failed(error);
        }
        finally {
            setBusy(false);
        }
    }
    function executeReplace(action: 'project' | 'reload' | 'browser') { setPending(null); if (action === 'browser') {
        if (desktop?.sshSite) setRemotePath(host.snapshot?.session.parameterFile?.relativePath ?? '');
        else if (desktop?.openPath && host.connected)
            void openDesktop();
        else
            fileInput.current?.click();
    }
    else
        void openProject(); }
    function requestReplace(action: 'project' | 'reload' | 'browser') { if (state && parStatus(state, schema, retiredKeys) !== 'saved')
        setPending(action);
    else
        executeReplace(action); }
    function downloadCopy() { if (!state)
        return; const result = exportDraft(state); const url = URL.createObjectURL(new Blob([result.text], { type: 'text/plain;charset=utf-8' })); const link = document.createElement('a'); link.href = url; link.download = result.filename; link.click(); setTimeout(() => URL.revokeObjectURL(url), 60000); setMessage('Download copy requested'); }
    async function beginSaveAs() { if (!state)
        return; const name = state.filename.replace(/\.par$/i, '') + '_copy.par'; if (desktop?.savePath) {
        try {
            const chosen = await desktop.savePath(name);
            if (chosen)
                await saveAs(chosen);
        }
        catch (error) {
            failed(error);
        }
        return;
    } setDestination(name); setSaveAsOpen(true); }
    async function saveAs(selected = destination) { if (!state || !writable || !host.snapshot || busy)
        return; setBusy(true); try {
        const path = selected.endsWith('.par') ? selected : selected + '.par';
        const result = await api.current.saveAs({ projectId: host.snapshot.session.projectId, destinationRelativePath: path, text: exportDraft(state).text });
        loaded(result, false);
        host.update(result.project);
        setSaveAsOpen(false);
        setMessage('Saved as new current project configuration');
        if (pending)
            executeReplace(pending);
    }
    catch (error) {
        failed(error);
    }
    finally {
        setBusy(false);
    } }
    const desktopLoaded = useRef<string | null>(null);
    const desktopProject = host.snapshot?.session.projectId;
    const desktopConfig = host.snapshot?.session.parameterFile?.relativePath;
    useEffect(() => { if (!desktop || !host.connected || !desktopProject || !desktopConfig || desktopLoaded.current === desktopProject)
        return; let alive = true; void api.current.read().then(read => { if (!alive)
        return; desktopLoaded.current = desktopProject; const next = associateConfig(read); history.current.reset(); setState(next.state); setLifecycle(next.lifecycle); setMessage('Project configuration loaded'); }).catch(error => { if (alive)
        setMessage(error instanceof Error ? error.message : 'Project configuration unavailable'); }); return () => { alive = false; }; }, [host.connected, desktopProject, desktopConfig]);
    useEffect(() => { desktop?.setDirty(Boolean(state && workingText !== state.document.raw)); }, [state, workingText]);
    function renderEntry(entry: ReturnType<typeof effectiveEntries>[number]) {
        if (!state || isRetiredParameter(entry.key, retiredKeys))
            return null;
        return <label className="parameter-field" key={entry.key} onFocus={() => setSelectedKey(entry.key)} onClick={() => setSelectedKey(entry.key)}><span title={`Raw key: ${entry.key}; Source line: ${entry.line}; Type: ${parSchema[entry.key]?.type ?? 'untyped text'}; Contract: ${enumControls[entry.key] ? 'src/driver/dispatch/PolicyDescriptor.h; Allowed values: ' + enumControls[entry.key].join(', ') : parSchema[entry.key]?.evidence ?? 'No metadata'}${parSchema[entry.key]?.options ? '; Allowed values: ' + parSchema[entry.key].options?.join(', ') : ''}${parSchema[entry.key]?.range ? '; Range: ' + parSchema[entry.key].range?.join(' to ') : ''}${state.document.entries.filter(e => e.key === entry.key).length > 1 ? '; last occurrence is effective' : ''}`}>{friendlyLabels[entry.key] ?? (entry.key || '(empty key)')}</span><ConfigControl name={entry.key || 'Empty key'} value={state.changes[entry.key] ?? entry.value} meta={schema?.find(p => p.key === entry.key) ? { ...parSchema[entry.key], group: parSchema[entry.key]?.group ?? 'Runtime', type: schema.find(p => p.key === entry.key)!.type === 'string' ? 'text' : schema.find(p => p.key === entry.key)!.type as 'int' | 'float' | 'bool' | 'expression', evidence: 'ARCH --config-schema' } : parSchema[entry.key]} error={errors[entry.key]} onChange={value => { const next = editPar(state, entry.key, value, retiredKeys); history.current.record(state, next); setState(next); onEdit(); }}/>{!schema?.some(p => p.key === entry.key) && physicalUnit(customUnit(entry.key)) && <small className="parameter-unit">{physicalUnit(customUnit(entry.key))}</small>}{errors[entry.key] && <small className="validation-error">{errors[entry.key]}</small>}<details className="parameter-help"><summary aria-label={'Parameter help for ' + entry.key}>Help</summary><p>Raw key: {entry.key} · Source line: {entry.line} · Type: {parSchema[entry.key]?.type ?? 'untyped text'}</p><p>Explicit Working Copy · Unit: {customUnit(entry.key) ?? 'Unit not provided · unknown'}</p>{currentPreview?.parameterMetadata?.parameters.filter(p => p.key === entry.key).map(p => <div key={p.key}><p>{p.description}</p><p>Model-read default: {p.defaultValue === null ? 'Unavailable' : String(p.defaultValue)} · Model effective value: {p.effectiveValue === null ? 'Unavailable' : String(p.effectiveValue)}</p><p>Preview source: {p.valueSource}{p.sourceReason ? ' · ' + p.sourceReason : ''}</p></div>)}</details></label>;
    }
    const customEntries = entries.filter(entry => !isRetiredParameter(entry.key, retiredKeys) && !(schema ? schema.some(p => p.key === entry.key) : parSchema[entry.key]));
    function renderCaseParameters(search: string) {
        if (!state)
            return null;
        const custom = customEntries.filter(entry => caseParameterMatches(entry.key, values[entry.key], currentPreview?.parameterMetadata?.parameters.find(p => p.key === entry.key)?.description, search));
        const missingParameters = missing.filter(parameter => caseParameterMatches(parameter.key, state.changes[parameter.key] ?? '', parameter.description, search));
        if (!custom.length && !missingParameters.length)
            return null;
        return <div className="case-extra">
      {!!missingParameters.length && <><h4 className="case-extra-heading">Additional Core parameters</h4>{missingParameters.map(parameter => <div className="parameter-field" data-case-key={parameter.key} key={parameter.key} onFocus={() => setSelectedKey(parameter.key)}><span>{parameter.key}</span><input aria-label={parameter.key} value={state.changes[parameter.key] ?? ''} onChange={event => core.edit(parameter.key, event.target.value)}/>{physicalUnit(customUnit(parameter.key)) && <small className="parameter-unit">{physicalUnit(customUnit(parameter.key))}</small>}{errors[parameter.key] && <small className="validation-error">{errors[parameter.key]}</small>}<details className="parameter-help"><summary aria-label={'Parameter help for ' + parameter.key}>Help</summary><p>{inserted.includes(parameter.key) ? 'Explicit Working Copy' : 'Missing from Working Copy · not written'}</p><p>Unit: {customUnit(parameter.key) ?? 'Unit not provided · unknown'}</p><p>{parameter.description}</p></details></div>)}</>}
      {!!custom.length && <><h4 className="case-extra-heading">Custom file parameters</h4>{custom.map(renderEntry)}</>}
    </div>;
    }
    return <aside className="parameter-panel panel" aria-label="Real configuration" onKeyDown={e => { const action = historyShortcut(e.key, e.ctrlKey, e.metaKey, e.shiftKey); if (action && state && !busy) {
        e.preventDefault();
        e.stopPropagation();
        setState(history.current[action](state));
        onEdit();
    } }} onPointerDownCapture={e => { if (state && e.target instanceof HTMLInputElement && (e.target.type === 'range' || e.target.dataset.numeric === 'true'))
        history.current.begin(state); }} onPointerUp={() => { if (state)
        history.current.end(); }} onPointerCancel={() => { if (state)
        history.current.end(); }}>
    <div className="panel-heading"><h2>Parameters</h2><span title="Local working copy. Browser mode exports a new file; original is not overwritten.">REAL CONFIG</span></div>
    <div className="parameter-scroll"><fieldset disabled={busy} className="config-lifecycle-fieldset">
      <section className="config-file"><h3>Config file</h3><p className="config-filename" title={state?.filename}>{state?.filename ?? 'No configuration loaded'}</p><button type="button" data-open-config title="Choose a .par parameter file; model selection is separate." onClick={() => requestReplace('browser')}>Open Parameter File (.par)…</button><button disabled={!host.connected} title="Load the .par file associated with the connected project." onClick={() => requestReplace('project')}>Load Project Parameter File</button><input ref={fileInput} hidden type="file" accept=".par" aria-label="Config file picker" onChange={async (e) => {
            const file = selectedFile(e.target.files);
            e.target.value = '';
            if (!file)
                return;
            setMessage('Opening…');
            setBusy(true);
            await latest.current(async () => {
                if (file.size > 1024 * 1024)
                    throw new Error('Config size limit: 1 MiB.');
                const raw = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(await file.arrayBuffer());
                return loadPar(file.name, raw);
            }, next => { history.current.reset(); setSelectedKey(null); setState(next); setLifecycle({ diskState: 'unknown' }); setConflict(false); onEdit(); setMessage('Config loaded'); }, error => setMessage(error instanceof Error ? error.message : 'Could not read config.'));
            setBusy(false);
        }}/></section>
      <div className="config-notification" role="status">{message}</div>
      <p role="status">{inspection ? core.inspectionMessage : (host.connected ? 'Configuration inspection pending or unavailable' : 'Configuration inspection unavailable · Host disconnected') + (!schema ? ' · Core parameter classification pending' : '')}</p>
      {warning && <p className="pairing-warning">{warning}</p>}
      {remotePath!==null && <form onSubmit={e=>{e.preventDefault();void openDesktop(remotePath);}}>
        <label>Remote project-relative parameter file<input value={remotePath} onChange={e=>setRemotePath(e.target.value)} required /></label>
        <button disabled={busy||!host.connected}>Open file</button><button type="button" onClick={()=>setRemotePath(null)}>Cancel</button>
      </form>}
      {overwrite && <div role="dialog" aria-label="Confirm parameter overwrite" className="config-conflict"><p>Current Model: {core.model}</p><p>Overwrite target: {hostPath}</p><p>Preview confirmation does not authorize overwriting this file.</p><button onClick={() => { setOverwrite(null); beginSaveAs(); }}>Save As…</button><button disabled={!state} onClick={async () => { if (await save(true) && pending)
        executeReplace(pending); }}>Overwrite {state?.filename}</button><button onClick={() => setOverwrite(null)}>Cancel overwrite</button></div>}
      {associated && <p aria-label="Disk status">Disk: {disk}</p>}
      {associated && <p className="section-note">Local Host: {lifecycle.association?.relativePath}</p>}
      {associated && <button disabled={!host.connected} onClick={() => requestReplace('reload')}>Reload disk version</button>}
      {conflict && <div role="alert" className="config-conflict"><p>This configuration file changed on disk. Your unsaved Working Copy has been kept.</p><button onClick={() => requestReplace('reload')}>Reload disk version</button><button onClick={beginSaveAs}>Save Working Copy As…</button><button onClick={() => setConflict(false)}>Cancel</button></div>}
      {pending && <div role="dialog" aria-label="Unsaved changes" className="config-conflict"><p>You have unsaved changes. Your Working Copy will be replaced only after your choice.</p><button disabled={!canSave || !state} onClick={async () => { if (await save())
        executeReplace(pending); }}>Save and continue</button>{writable ? <button onClick={beginSaveAs}>Save As…</button> : <button disabled={!state} onClick={downloadCopy}>Download Copy…</button>}<button onClick={() => executeReplace(pending)}>{pending === 'reload' ? 'Discard and Reload' : 'Discard and Open'}</button><button onClick={() => setPending(null)}>Cancel replacement</button></div>}
      {saveAsOpen && <div role="dialog" aria-label="Save Working Copy As" className="config-conflict"><label>Project-relative destination<input aria-label="Project-relative destination" value={destination} onChange={e => setDestination(e.target.value)}/></label><button disabled={!writable || !state} onClick={() => void saveAs()}>Save new file</button><button onClick={() => setSaveAsOpen(false)}>Cancel Save As</button></div>}
      {state && <><p className={`config-state ${Object.keys(errors).length ? 'invalid' : parStatus(state, schema, retiredKeys)}`} aria-label="Config status">{Object.keys(errors).length ? 'invalid' : parStatus(state, schema, retiredKeys)}{Object.keys(errors).length > 0 ? ` · ${Object.keys(errors).length} issues` : ''}</p>{Object.keys(errors).length > 0 && <details className="config-issues"><summary>View issues</summary><ul>{Object.entries(errors).map(([key, error]) => <li key={key}>{key}: {error}</li>)}</ul></details>}
      {schema && core.schema ? <StandardCatalog key={state.filename + core.model} schema={{ ...core.schema.core, parameters: schema }} values={values} inspection={inspection} pathChecks={inspection ? core.inspection?.response.pathChecks : undefined} errors={errors} caseParameterCount={customEntries.length + missing.length} caseParameters={renderCaseParameters} onRemove={key => { const next = removeForbiddenParameter(state, key, forbiddenParameters(inspection)); history.current.record(state, next); setState(next); setSelectedKey(null); onEdit(); }} onSelect={setSelectedKey} onEdit={(key, value) => core.edit(key, value)}/> : <><BlockNavigator selected={block} onSelect={next => { setBlock(next); setQuery(''); }} summary={group => blockSummary(group, Object.fromEntries(entries.map(e => [e.key, state.changes[e.key] ?? e.value])))}/>
      {([block]).map(group => <section className="parameter-group core-group" key={group}><h3>{group}</h3><div className="group-content"><input className="parameter-search" aria-label="Search current block" placeholder="Search this block…" value={query} onChange={e => setQuery(e.target.value)}/>{group === 'Grid' && <p>Dimension: {dimension ? `${dimension}D` : 'not determined from explicit values'}</p>}
      <PairedFields entries={entries.filter(entry => parSchema[entry.key]?.group === group && matchesParameter(entry.key, values[entry.key], query) && (query.trim() || !advancedKey(entry.key, group, dimension)))} renderEntry={renderEntry}/>
      {!query.trim() && entries.some(entry => parSchema[entry.key]?.group === group && advancedKey(entry.key, group, dimension)) && <details className="advanced-parameters"><summary>Advanced ({entries.filter(entry => parSchema[entry.key]?.group === group && advancedKey(entry.key, group, dimension)).length})</summary><PairedFields entries={entries.filter(entry => parSchema[entry.key]?.group === group && advancedKey(entry.key, group, dimension))} renderEntry={renderEntry}/></details>}
      </div></section>)}
      </>}
      {entries.some(e => isRetiredParameter(e.key, retiredKeys)) && <section aria-label="Retired parameters" className="parameter-group"><h3>Retired parameters · migration required</h3><p>Original text is preserved. Retired keys are not Custom parameters or aliases. Remove explicitly, then Save when ready; Undo restores the entire edit.</p>{entries.filter(e => isRetiredParameter(e.key, retiredKeys)).map(e => <div key={e.key}><code>{e.key} = {e.value}</code><p role="alert">{inspection?.diagnostics.find(d => d.code === 'RETIRED_PARAMETER' && d.parameterKey === e.key)?.message ?? 'Retired key reserved by current Core contract; awaiting matching Core diagnostic.'}</p><button onClick={() => { const next = removeRetiredParameter(state, e.key, retiredKeys); history.current.record(state, next); setState(next); setSelectedKey(null); onEdit(); }}>Remove retired parameter {e.key}</button></div>)}</section>}
      {!schema && <section className="custom-search"><h3>Parameters · pending Core classification</h3><input className="parameter-search" aria-label="Search unclassified parameters" placeholder="Search unclassified parameters…" value={customQuery} onChange={event => setCustomQuery(event.target.value)}/><details className="parameter-group custom-group" open={!!customQuery.trim()}><summary>Unclassified parameters ({customEntries.length + missing.length})</summary><div className="group-content">{renderCaseParameters(customQuery)}</div></details></section>}
      <div className="config-actions"><button disabled={!canSave} onClick={() => void save()}>Save</button><button disabled={!writable} onClick={beginSaveAs}>Save Working Copy As…</button><button disabled={parStatus(state, schema, retiredKeys) === 'saved'} onClick={() => { history.current.reset(); setState(revertPar(state)); setMessage('Config reverted'); onEdit(); }}>Revert</button>
      <button disabled={!state} onClick={() => {
                const result = exportDraft(state);
                const url = URL.createObjectURL(new Blob([result.text], { type: 'text/plain;charset=utf-8' }));
                const link = document.createElement('a');
                link.href = url;
                link.download = result.filename;
                link.click();
                setTimeout(() => URL.revokeObjectURL(url), 60000);
                setMessage('Save As requested');
            }} title={invalid ? 'Save an invalid draft; validation issues remain.' : 'Exports a new file; original is not overwritten.'}>Download Copy…</button></div>
      <details className="raw-source"><summary>Raw .par · loaded source (read-only)</summary><p>{state.document.rawLines.length} raw lines preserved unchanged.</p><p>Original loaded file; edits remain in the GUI working copy. Source line numbers are shown below.</p><pre tabIndex={0}>{state.document.raw.split(/\r\n|\n|\r/).map((line, i) => `${i + 1}  ${line}`).join('\n')}</pre></details>
      </>}
    </fieldset></div>
  </aside>;
}

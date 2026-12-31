/** Shared orthographic display for Init point samples and Plotfile bin means. */
import { useMemo, useRef, useState } from 'react';
import type { Box3, Chord } from '../../host/plotfileVolume';
import type { InitReference } from '../../data/plotVolume';
import { displayVolume, initialCamera, pickInitSample, probeDepth, traceInitRay, volumeGeometry, volumeView, worldRay } from '../../data/initVolume';
import type { Camera, PickMode, RaySegment, Vec3,
    VolumeDisplay, VolumeField, VolumeGeometry, VolumeGrid, VolumeStyle, VolumeView } from '../../data/initVolume';
import { SoftwareCanvas, VolumeCanvas } from './VolumeCanvas';
import './InitVolume.css';

const width = 720, height = 480;
const names = ['X', 'Y', 'Z'];
const pretty = (x: number) => Number(x.toPrecision(5)).toString();
const issue = (e: unknown) => e instanceof Error ? e.message : 'Volume display unavailable.';

interface VolumeProps {
    data: VolumeGrid;
    field: VolumeField;
    current: boolean;
    plot?: {
        bounds: Box3;
        time: number;
        reference?: InitReference;
        busy: boolean;
        onProbe: (ray: Chord, fraction: number) => void;
    };
    selected: number | null;
    onSelect: (index: number, axis?: number) => void;
}

type Prepared = { geometry: VolumeGeometry; display: VolumeDisplay };
function prepareVolume(data: VolumeGrid, field: VolumeField, log: boolean,
                       fixed?: [number, number], reference?: InitReference) {
    try {
        if (field.values.length !== data.sampling.count) throw new Error('The field and sample counts differ.');
        let range = fixed;
        if (reference && !range) {
            const lower = (f: VolumeField) => !log ? f.min :
                f.values.reduce((m,v) => v > 0 ? Math.min(m,v) : m, Infinity);
            const lo = Math.min(lower(field),lower(reference.field));
            const hi = Math.max(field.max,reference.field.max);
            if (hi > lo) range = [lo,hi];
        }
        const init = reference ? {
            geometry: volumeGeometry(reference.data), display: displayVolume(reference.field,log,range)
        } : undefined;
        return { geometry: volumeGeometry(data), display: displayVolume(field, log, range), init };
    } catch (e) { return { error: issue(e) }; }
}

function Frame({ view, point }: { view: VolumeView; point?: [number, number] }) {
    const project = (p: Vec3, axis: Vec3) => p.reduce((sum, x, i) => sum + x * axis[i], 0);
    const corners = Array.from({ length: 8 }, (_, mask) => {
        const point = view.lower.map((v, i) => mask & (1 << i) ? view.upper[i] : v) as Vec3;
        return [(0.5 + project(point, view.right)/view.width) * width, (0.5 - project(point, view.up)/view.height) * height];
    });
    return <svg viewBox="0 0 720 480" aria-hidden="true">
        {corners.map(([x,y], i) => [1,2,4].map(bit => i & bit ? null :
            <line key={i+'-'+bit} x1={x} y1={y} x2={corners[i+bit][0]} y2={corners[i+bit][1]} stroke="#b4e5ff" opacity=".36"/>))}
        <g transform="translate(58 423)">{names.map((name,i) =>
            <g key={name} style={{color:['#ffaf7b','#72e5c2','#96baff'][i]}}>
                <line x2={view.right[i]*32} y2={-view.up[i]*32} stroke="currentColor" strokeWidth="2"/>
                <text x={view.right[i]*43} y={-view.up[i]*43+5} textAnchor="middle" fill="currentColor">{name}</text>
            </g>)}</g>
        {point && <g transform={`translate(${point[0]*width} ${point[1]*height})`} stroke="white" fill="none">
            <circle r="8" stroke="#00121f" strokeWidth="4"/><circle r="8" strokeWidth="2"/>
            <path d="M-14 0h8M6 0h8M0 -14v8M0 6v8"/>
        </g>}
    </svg>;
}

type ProfileProps = Pick<VolumeProps, 'field' | 'plot' | 'onSelect' | 'selected'> & {
    display: VolumeDisplay;
    ray: RaySegment[];
    chosen?: RaySegment;
    path?: Chord;
    mode: PickMode;
    depth: number;
};

function RayProfile({ ray, field, display, chosen, onSelect, selected, path, plot, mode, depth }: ProfileProps) {
    const length = ray.at(-1)!.end;
    const fraction = chosen ? probeDepth(chosen, length, mode, depth) : 0;
    return <div aria-live="polite">
        <svg viewBox="0 0 600 44" preserveAspectRatio="none" role="img"
            aria-label="Display intensity along the ray from near to far">
            {ray.map(s => {
                const x = s.start / length * 600;
                const width = (s.end - s.start) / length * 600;
                const height = Math.max(1, display.texture[s.index] * 39);
                return <rect key={s.index} x={x} width={width} y={42 - height} height={height}
                    fill={chosen === s ? '#ffb574' : '#52bcca'}/>;
            })}
            {chosen && <line x1={fraction * 600} x2={fraction * 600} y2="44" stroke="white" strokeWidth="1.5"/>}
        </svg>
        <p>Near → far · {pretty(length)} cm · {ray.length} bins
            {chosen && <> · bin {pretty(chosen.start)}–{pretty(chosen.end)} cm · depth {pretty(fraction * length)} cm</>}</p>
        {chosen ? <div className="ic-volume-tools">
            <strong>#{chosen.index} · {field.values[chosen.index].toString()} {field.unit}</strong>
            {plot && path && <button disabled={plot.busy} onClick={() => plot.onProbe(path, fraction)}>
                Inspect raw point and column</button>}
            {names.map((name, i) => <button key={name} onClick={() => onSelect(chosen.index, i)}>Slice {name}</button>)}
            {selected !== chosen.index && <span>Inspector selection differs.</span>}
        </div> : <p>No sample reaches the threshold on this ray.</p>}
    </div>;
}

function InteractiveVolume({ data, field, geometry, display, selected, onSelect, onError, plot, init, software }:
    VolumeProps & Prepared & { init?: Prepared; software: boolean; onError: (message: string) => void }) {
    const [camera, setCamera] = useState<Camera>(initialCamera);
    const [style, setStyle] = useState<VolumeStyle>({ mode: 'maximum', threshold: 0, opacity: 0.18 });
    const [mode, setMode] = useState<PickMode>('maximum');
    const [depth, setDepth] = useState(0.5);
    const [pick, setPick] = useState<{ data: VolumeGrid; camera: Camera; point: [number, number] }>();
    const view = useMemo(() => volumeView(geometry, camera, width/height), [geometry, camera]);
    const scene = useMemo(() => ({ view, geometry, display, style }), [view, geometry, display, style]);
    const reference = useMemo(() => init && ({
        ...init, style, view: volumeView(init.geometry, camera, width/height),
    }), [init, camera, style]);
    const Canvas = software ? SoftwareCanvas : VolumeCanvas;
    const drag = useRef<{ x: number; y: number; camera: Camera; moved: boolean } | null>(null);
    const point = pick?.data === data && pick.camera === camera ? pick.point : undefined;
    const ray = point ? traceInitRay(geometry, view, ...point) : [];
    const chosen = pickInitSample(ray, field, display, mode, style.threshold, depth);
    const path = point && plot ? worldRay(view,geometry,plot.bounds,...point) : undefined;
    const select = (nextMode: PickMode, nextThreshold: number, nextDepth: number, nextRay = ray) => {
        const hit = pickInitSample(nextRay, field, display, nextMode, nextThreshold, nextDepth);
        if (hit) onSelect(hit.index);
    };
    const selectRay = (point: [number, number]) => {
        setPick({ data, camera, point });
        select(mode, style.threshold, depth, traceInitRay(geometry, view, ...point));
    };
    const change = (next: Partial<Camera>) => setCamera({ ...camera, ...next });
    const rotate = (base: Camera, x: number, y: number) => change({
        yaw: base.yaw + x, pitch: Math.max(-Math.PI/2, Math.min(Math.PI/2, base.pitch + y)),
    });
    return <>
        <div className="ic-volume-tools">
            <label>Projection <select value={style.mode}
                onChange={e => setStyle({ ...style, mode: e.target.value === 'maximum' ? 'maximum' : 'opacity' })}>
                <option value="maximum">Maximum intensity</option><option value="opacity">Opacity</option></select></label>
            {style.mode === 'opacity' && <label title="Opacity at the top of the scale over 1/32 of the longest side">Opacity
                <input type="range" min="1" max="99" value={Math.round(style.opacity*100)}
                    onChange={e => setStyle({ ...style, opacity: +e.target.value/100 })}/>{Math.round(style.opacity*100)}%</label>}
            <label title="Fraction of the display scale">Threshold
                <input type="range" min="0" max="100" value={Math.round(style.threshold*100)}
                    onChange={e => {
                        const threshold = +e.target.value / 100;
                        setStyle({ ...style, threshold });
                        select(mode, threshold, depth);
                    }}/>
                {Math.round(style.threshold*100)}%</label>
        </div>
        <div className={init ? 'ic-volume-pair' : undefined}>
        {reference && <div className="ic-volume-stage ic-volume-pinned">
            <Canvas scene={reference} onError={onError}/>
            <Frame view={view} point={point}/>
            <span>INIT · t = 0 s · POINT SAMPLES</span>
        </div>}
        <div className="ic-volume-stage" tabIndex={0} role="group" aria-label="Drag to rotate. Arrow keys rotate, Enter selects the central ray."
            onPointerDown={e => {
                if (!e.isPrimary || e.button !== 0) return;
                e.currentTarget.setPointerCapture(e.pointerId);
                drag.current = { x: e.clientX, y: e.clientY, camera, moved: false };
            }}
            onPointerMove={e => {
                const start = drag.current;
                if (!start || !e.currentTarget.hasPointerCapture(e.pointerId)) return;
                const x = e.clientX-start.x, y = e.clientY-start.y;
                if (Math.hypot(x,y) > 3) start.moved = true;
                if (start.moved) rotate(start.camera, x*0.01, y*0.01);
            }}
            onPointerUp={e => {
                if (!drag.current || !e.currentTarget.hasPointerCapture(e.pointerId)) return;
                const rect = e.currentTarget.getBoundingClientRect();
                if (!drag.current.moved) selectRay([(e.clientX-rect.left)/rect.width, (e.clientY-rect.top)/rect.height]);
                drag.current = null;
            }}
            onLostPointerCapture={() => { drag.current = null; }}
            onKeyDown={e => {
                if (e.key === 'Enter') selectRay([0.5, 0.5]);
                else if (e.key === 'ArrowLeft' || e.key === 'ArrowRight') rotate(camera, e.key === 'ArrowRight' ? 0.1 : -0.1, 0);
                else if (e.key === 'ArrowUp' || e.key === 'ArrowDown') rotate(camera, 0, e.key === 'ArrowDown' ? 0.1 : -0.1);
                else return;
                e.preventDefault();
            }}>
            <Canvas scene={scene} onError={onError}/><Frame view={view} point={point}/>
            <span>{plot ? 'PLOT · t = '+plot.time+' s · MEANS' : 'ORTHOGRAPHIC'} · {field.key}</span>
        </div>
        </div>
        <div className="ic-volume-scale">{display.lower === display.upper ?
            <><span>Uniform value</span><i style={{ background: '#ff8c38' }}/></> :
            <><span>{pretty(display.lower)}</span><i/></>}<span>{pretty(display.upper)} {field.unit}</span></div>
        <div className="ic-volume-tools">
            <label>Zoom <input type="range" min="50" max="300" value={Math.round(camera.zoom*100)}
                onChange={e => change({ zoom: +e.target.value/100 })}/>{camera.zoom.toFixed(2)}×</label>
            <label>Clip <select value={camera.clipAxis} onChange={e => change({ clipAxis: +e.target.value })}>
                {names.map((n,i) => <option key={n} value={i}>{n}</option>)}</select></label>
            <label>Keep <input type="range" min="1" max="100" value={Math.round(camera.clip*100)}
                onChange={e => change({ clip: +e.target.value/100 })}/>{Math.round(camera.clip*100)}%</label>
            <button onClick={() => setCamera({ ...initialCamera })}>Reset view</button>
        </div>
        <div className="ic-volume-probe">
            <div className="ic-volume-tools"><label>Pick <select value={mode} onChange={e => {
                const next = e.target.value as PickMode;
                setMode(next);
                select(next, style.threshold, depth);
            }}><option value="maximum">{plot ? 'Maximum bin mean' : 'Raw maximum'}</option><option value="threshold">First at threshold</option>
                <option value="manual">Manual depth</option></select></label>
                {mode === 'manual' && <label>Depth <input type="range" min="0" max="1000" value={Math.round(depth*1000)}
                    onChange={e => {
                        const next = +e.target.value / 1000;
                        setDepth(next);
                        select(mode, style.threshold, next);
                    }}/>
                    {(depth*100).toFixed(1)}%</label>}
                <button onClick={() => selectRay([0.5,0.5])}>Centre ray</button>
            </div>
            {!point ? <p>Drag to rotate. Click a ray to inspect its samples. Arrow keys rotate and Enter selects the centre.</p> :
                !ray.length ? <p>The ray missed the clipped volume.</p> :
                <RayProfile ray={ray} field={field} display={display} chosen={chosen} onSelect={onSelect}
                    selected={selected} path={path} plot={plot} mode={mode} depth={depth}/>}
        </div>
    </>;
}

export function InitVolume(props: Omit<VolumeProps,'plot'>) {
    return <ScalarVolume {...props}/>;
}

export function ScalarVolume(props: VolumeProps) {
    const { field, data, plot } = props;
    const [log, setLog] = useState(false);
    const [limits, setLimits] = useState<[string, string] | null>(null);
    const [failure, setFailure] = useState('');
    const [software, setSoftware] = useState(false);
    function selectRenderer(cpu: boolean) {
        setSoftware(cpu);
        setFailure('');
    }
    const prepared = useMemo(() => {
        const bound = (value: string) => value.length ? Number(value) : NaN;
        return prepareVolume(data, field, log, limits ? [bound(limits[0]), bound(limits[1])] : undefined, plot?.reference);
    }, [data, field, log, limits, plot?.reference]);
    const { geometry, display } = prepared;
    return <section className="ic-volume" aria-label={plot ? 'Plotfile scalar volume' : 'Initial scalar volume'}>
        <header><strong>{field.displayName}</strong>
            <span>{props.current ? 'CURRENT' : 'PREVIOUS'} · {plot ? 'LEAF VOLUME MEANS' : 'INIT SAMPLES'}</span></header>
        <div className="ic-volume-tools">
            <label>Scale <select value={log ? 'log' : 'linear'} onChange={e => setLog(e.target.value === 'log')}>
                <option value="linear">Linear</option><option value="log">Log</option></select></label>
            <label><input type="checkbox" checked={!!limits} onChange={e =>
                setLimits(e.target.checked ? [String(display?.lower ?? field.min), String(display?.upper ?? field.max)] : null)}/>Fixed range</label>
            {limits && ['Low','High'].map((name, i) => <label key={name}>{name}
                <input type="number" step="any" value={limits[i]} onChange={e =>
                    setLimits(i === 0 ? [e.target.value, limits[1]] : [limits[0], e.target.value])}/></label>)}
        </div>
        {failure || prepared.error ? <div role="alert">{failure || prepared.error}
                {' '}{plot ? 'Bin slices and native point reads remain available.' : 'Slices and raw samples remain available.'}
            {failure && !software && <button onClick={() => selectRenderer(true)}>Render on CPU</button>}
            {failure && <button onClick={() => selectRenderer(false)}>Retry WebGL2</button>}</div> :
            geometry && display && <>
                {software && <div className="ic-volume-tools">
                    <span>CPU display · 288 × 192 · independent of the solver backend</span>
                    <button onClick={() => selectRenderer(false)}>Retry WebGL2</button>
                </div>}
                <InteractiveVolume {...props} software={software} init={prepared.init} geometry={geometry} display={display} onError={setFailure}/>
                <p>{geometry.size.join(' × ')} · spacing {geometry.spacing.map(pretty).join(' × ')} cm
                    {' '}· clipped low {display.below}, high {display.above} · masked {display.masked}</p>
                {plot ? <p>Each bin averages native scalar values by overlap volume. A peak may be diluted.
                    Inspect the stored cell at the selected depth and the integral over the full clipped ray independently.
                    {prepared.init && ' Both panels use the same orientation, clipping and scale.'}</p> :
                <p>Uniform Init point samples. Features smaller than the spacing can be missed.
                    Adjust Nx, Ny and Nz to resample. Initial AMR is shown separately on slices.</p>}
            </>}
    </section>;
}

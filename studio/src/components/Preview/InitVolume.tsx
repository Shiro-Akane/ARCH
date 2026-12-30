/** Interactive orthographic view of one accepted Cartesian Init response. */
import { useEffect, useMemo, useRef, useState } from 'react';
import type { RealPreviewData } from '../../host/previewContracts';
import { displayVolume, initialCamera, pickInitSample, traceInitRay, volumeGeometry, volumeView } from '../../data/initVolume';
import type { Camera, PickMode, Vec3, VolumeDisplay, VolumeField, VolumeGeometry, VolumeStyle, VolumeView } from '../../data/initVolume';
import type { createRaycaster } from './volumeRaycaster';
import './InitVolume.css';

const width = 720, height = 480;
const names = ['X', 'Y', 'Z'];
const pretty = (x: number) => Number(x.toPrecision(5)).toString();
const issue = (e: unknown) => e instanceof Error ? e.message : 'Volume display unavailable.';

interface VolumeProps {
    data: RealPreviewData;
    field: VolumeField;
    current: boolean;
    selected: number | null;
    onSelect: (index: number, axis?: number) => void;
}

function prepareVolume(data: RealPreviewData, field: VolumeField, log: boolean, fixed?: [number, number]) {
    try {
        if (field.values.length !== data.sampling.count) throw new Error('The field and sample counts differ.');
        return { geometry: volumeGeometry(data), display: displayVolume(field, log, fixed) };
    } catch (e) { return { error: issue(e) }; }
}

interface Scene {
    view: VolumeView;
    geometry: VolumeGeometry;
    display: VolumeDisplay;
    style: VolumeStyle;
}

/** Retain one texture while the camera moves. The slice view never depends on this context. */
function VolumeCanvas({ scene, onError }: { scene: Scene; onError: (message: string) => void }) {
    const canvas = useRef<HTMLCanvasElement>(null);
    const renderer = useRef<ReturnType<typeof createRaycaster> | null>(null);
    const latest = useRef(scene);
    useEffect(() => {
        latest.current = scene;
        try { renderer.current?.render(scene.geometry, scene.display.texture, scene.view, scene.style); }
        catch (e) { onError(issue(e)); }
    }, [scene, onError]);
    useEffect(() => {
        const element = canvas.current!;
        let closed = false;
        const lost = () => onError('The WebGL2 context was lost.');
        element.addEventListener('webglcontextlost', lost);
        void import('./volumeRaycaster').then(({ createRaycaster }) => {
            if (closed) return;
            const { geometry, display, view, style } = latest.current;
            renderer.current = createRaycaster(element);
            renderer.current.render(geometry, display.texture, view, style);
        }).catch(e => { if (!closed) onError(issue(e)); });
        return () => {
            closed = true;
            element.removeEventListener('webglcontextlost', lost);
            renderer.current?.dispose();
            renderer.current = null;
        };
    }, [onError]);
    return <canvas ref={canvas} width={width} height={height} aria-label="Orthographic Init volume" />;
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

function InteractiveVolume({ data, field, geometry, display, selected, onSelect, onError }:
    VolumeProps & { geometry: VolumeGeometry; display: VolumeDisplay; onError: (message: string) => void }) {
    const [camera, setCamera] = useState<Camera>(initialCamera);
    const [style, setStyle] = useState<VolumeStyle>({ mode: 'maximum', threshold: 0, opacity: 0.18 });
    const [mode, setMode] = useState<PickMode>('maximum');
    const [depth, setDepth] = useState(0.5);
    const [pick, setPick] = useState<{ data: RealPreviewData; camera: Camera; point: [number, number] }>();
    const view = useMemo(() => volumeView(geometry, camera, width/height), [geometry, camera]);
    const scene = useMemo(() => ({ view, geometry, display, style }), [view, geometry, display, style]);
    const drag = useRef<{ x: number; y: number; camera: Camera; moved: boolean } | null>(null);
    const point = pick?.data === data && pick.camera === camera ? pick.point : undefined;
    const ray = point ? traceInitRay(geometry, view, ...point) : [];
    const chosen = pickInitSample(ray, field, display, mode, style.threshold, depth);
    const length = ray.at(-1)?.end ?? 0;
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
                    onChange={e => { const threshold = +e.target.value/100; setStyle({ ...style, threshold }); select(mode, threshold, depth); }}/>
                {Math.round(style.threshold*100)}%</label>
        </div>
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
            <VolumeCanvas scene={scene} onError={onError}/><Frame view={view} point={point}/>
            <span>ORTHOGRAPHIC · {field.key}</span>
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
                setMode(next); select(next, style.threshold, depth);
            }}><option value="maximum">Raw maximum</option><option value="threshold">First at threshold</option>
                <option value="manual">Manual depth</option></select></label>
                {mode === 'manual' && <label>Depth <input type="range" min="0" max="1000" value={Math.round(depth*1000)}
                    onChange={e => { const d = +e.target.value/1000; setDepth(d); select(mode, style.threshold, d); }}/>
                    {(depth*100).toFixed(1)}%</label>}
                <button onClick={() => selectRay([0.5,0.5])}>Centre ray</button>
            </div>
            {!point ? <p>Drag to rotate. Click a ray to inspect its samples. Arrow keys rotate and Enter selects the centre.</p> :
                !ray.length ? <p>The ray missed the clipped volume.</p> :
                <div aria-live="polite">
                    <svg viewBox="0 0 600 44" preserveAspectRatio="none" role="img" aria-label="Display intensity along the ray from near to far">
                        {ray.map(s => {
                            const x = s.start/length*600, w = (s.end-s.start)/length*600, h = Math.max(1,display.texture[s.index]*39);
                            return <rect key={s.index} x={x} width={w} y={42-h} height={h} fill={chosen === s ? '#ffb574' : '#52bcca'}/>;
                        })}
                        {chosen && <line x1={(chosen.start+chosen.end)*300/length} x2={(chosen.start+chosen.end)*300/length} y2="44" stroke="white" strokeWidth="1.5"/>}
                    </svg>
                    <p>Near → far · {pretty(length)} cm · {ray.length} bins {chosen && <>· depth {pretty(chosen.start)}–{pretty(chosen.end)} cm</>}</p>
                    {chosen ? <div className="ic-volume-tools">
                        <strong>#{chosen.index} · {field.values[chosen.index].toString()} {field.unit}</strong>
                        {names.map((name, i) => <button key={name} onClick={() => onSelect(chosen.index, i)}>Slice {name}</button>)}
                        {selected !== chosen.index && <span>Inspector selection differs.</span>}
                    </div> : <p>No sample reaches the threshold on this ray.</p>}
                </div>}
        </div>
    </>;
}

export function InitVolume(props: VolumeProps) {
    const { field, data } = props;
    const [log, setLog] = useState(false);
    const [limits, setLimits] = useState<[string, string] | null>(null);
    const [failure, setFailure] = useState('');
    const prepared = useMemo(() => prepareVolume(data, field, log, limits ?
        [limits[0].length ? Number(limits[0]) : NaN, limits[1].length ? Number(limits[1]) : NaN] : undefined), [data, field, log, limits]);
    const { geometry, display } = prepared;
    return <section className="ic-volume" aria-label="Initial scalar volume">
        <header><strong>{field.displayName}</strong><span>{props.current ? 'CURRENT' : 'PREVIOUS'} · INIT SAMPLES</span></header>
        <div className="ic-volume-tools">
            <label>Scale <select value={log ? 'log' : 'linear'} onChange={e => setLog(e.target.value === 'log')}>
                <option value="linear">Linear</option><option value="log">Log</option></select></label>
            <label><input type="checkbox" checked={!!limits} onChange={e =>
                setLimits(e.target.checked ? [String(display?.lower ?? field.min), String(display?.upper ?? field.max)] : null)}/>Fixed range</label>
            {limits && ['Low','High'].map((name, i) => <label key={name}>{name}
                <input type="number" step="any" value={limits[i]} onChange={e =>
                    setLimits(i === 0 ? [e.target.value, limits[1]] : [limits[0], e.target.value])}/></label>)}
        </div>
        {failure || prepared.error ? <div role="alert">{failure || prepared.error} Slices and raw samples remain available.
            {failure && <button onClick={() => setFailure('')}>Retry volume</button>}</div> :
            geometry && display && <>
                <InteractiveVolume {...props} geometry={geometry} display={display} onError={setFailure}/>
                <p>{geometry.size.join(' × ')} · spacing {geometry.spacing.map(pretty).join(' × ')} cm · clipped low {display.below}, high {display.above} · masked {display.masked}</p>
                <p>Uniform Init point samples. Features smaller than the spacing can be missed. Adjust Nx, Ny and Nz to resample. Initial AMR is shown separately on slices.</p>
            </>}
    </section>;
}

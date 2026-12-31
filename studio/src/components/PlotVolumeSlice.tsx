/** A 2D fallback that deliberately reads display means. A separate host
 * request at the chosen bin centre locates the stored leaf.
 */
import { useEffect, useRef } from 'react';
import { sliceBasis } from '../data/plotVolume';
import type { PlotFrame } from '../data/plotVolume';
import { axes3, triple } from '../host/plotfileVolume';
import type { Triple } from '../host/plotfileVolume';

interface Props {
    frame: PlotFrame;
    axis: number;
    selected: number;
    disabled: boolean;
    select: (index: number, axis: number) => void;
    inspect: (point: Triple) => void;
}

export function PlotVolumeSlice({frame,axis,selected,select,inspect,disabled}: Props) {
    const { selection, grid, field, bounds } = frame;
    const { width, height, horizontal, vertical, position, index, move } =
        sliceBasis(selection.size,axis,selected);
    const element = useRef<HTMLCanvasElement>(null);
    const span = (a:number) => bounds.hi[a]-bounds.lo[a];
    const point = triple(a => grid.axes[a].values[position[a]]);
    useEffect(() => {
        const ctx = element.current?.getContext('2d');
        if (!ctx) return;
        const scale = Math.max(Math.abs(field.min),Math.abs(field.max)) || 1;
        const lo=field.min/scale, hi=field.max/scale;
        for (let y=0;y<height;y++) for (let x=0;x<width;x++) {
            const z = field.values[index(x,y)]/scale;
            const t = hi > lo ? (z-lo)/(hi-lo) : 1;
            ctx.fillStyle = 'hsl('+(208-181*t)+' 76% '+(16+50*t)+'%)';
            ctx.fillRect(x,height-1-y,1,1);
        }
    });
    return <div className="plt-means">
        <div style={{aspectRatio:String(span(horizontal)/span(vertical)), width:Math.min(100,100*span(horizontal)/span(vertical))+'%'}}>
            <canvas ref={element} width={width} height={height}
                aria-label="Linear slice through the displayed bin means"
                onClick={event => {
                    const r = event.currentTarget.getBoundingClientRect();
                    const bin=(v:number,n:number) => Math.min(n-1,Math.max(0,Math.floor(v*n)));
                    select(index(bin((event.clientX-r.left)/r.width,width),
                        bin((r.bottom-event.clientY)/r.height,height)),axis);
                }}/>
            <i style={{left:((position[horizontal]+.5)*100/width)+'%',top:((height-position[vertical]-.5)*100/height)+'%'}}/>
        </div>
        <div>
            <strong>{'XYZ'[horizontal]} → · {'XYZ'[vertical]} ↑ · Linear bin means</strong>
            <p>Blue {field.min.toPrecision(5)} · amber {field.max.toPrecision(5)} {field.unit}</p>
            <label>Normal <select value={axis} onChange={e => select(selected,+e.target.value)}>
                {axes3.map(a=><option key={a} value={a}>{'XYZ'[a]}</option>)}
            </select></label>
            {axes3.map(a=><label key={a}>{'XYZ'[a]} <input type="range" min="0" max={selection.size[a]-1}
                value={position[a]} onChange={e=>select(move(a,+e.target.value),axis)}/>{position[a]}</label>)}
            <p>Bin #{selected} · {field.values[selected]} {field.unit}</p>
            <p>Centre [{point.map(x=>x.toPrecision(7)).join(', ')}] cm</p>
            <button disabled={disabled} onClick={()=>inspect(point)}>Read native point at bin centre</button>
        </div>
    </div>;
}

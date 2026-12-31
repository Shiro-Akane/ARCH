/**
 * Map stored native-cell bounds to a display viewport and exact cell selection.
 * Zoom/pan affect the spatial view only; a one-dimensional ordinate remains a
 * field value. Boundary ties choose the first stored row and gaps create no cell.
 */
import type {NativePlotCells,RawPlotNumber} from '../host/plotfileAudit.ts';

export type PlotView={x:[number,number];y:[number,number]};

// Reserve the left margin for a vertical title and signed scientific ticks.
// The same rectangle must drive both cell placement and pointer inversion.
export const plotFrame = {
  svgWidth: 900, svgHeight: 370,
  left: 116, top: 20, width: 736, height: 290,
} as const;

export function pointerFractions(
  point: {clientX: number; clientY: number},
  bounds: {left: number; top: number; width: number; height: number},
) {
  const x = (point.clientX - bounds.left) / bounds.width * plotFrame.svgWidth;
  const y = (point.clientY - bounds.top) / bounds.height * plotFrame.svgHeight;
  return {
    x: (x - plotFrame.left) / plotFrame.width,
    y: 1 - (y - plotFrame.top) / plotFrame.height,
  };
}

export function finitePlotRange(values:RawPlotNumber[]):[number,number]|null {
 const finite=values.filter((v):v is number=>typeof v==='number'&&Number.isFinite(v));
 if(!finite.length)return null;
 const lo=Math.min(...finite),hi=Math.max(...finite);
 if(lo!==hi)return Number.isFinite(hi-lo)?[lo,hi]:null;
 // A constant field gets 5% display headroom (half a unit at zero). This only
 // prevents a degenerate viewport; raw values and explicit query bounds stay exact.
 const pad=Math.abs(lo)*.05||.5;
 return Number.isFinite(lo-pad)&&Number.isFinite(hi+pad)?[lo-pad,hi+pad]:null;
}
export function linePlotRange(values:RawPlotNumber[]):[number,number]|null {
 const range=finitePlotRange(values);if(!range)return null;
 const pad=(range[1]-range[0])*.05;
 const padded:[number,number]=[range[0]-pad,range[1]+pad];
 return validRange(padded)?padded:range;
}
export function nativePlotDomain(native:NativePlotCells,dimension:number,values:RawPlotNumber[]):PlotView|null {
 if(dimension!==1&&dimension!==2)return null;
 const x:[number,number]=[Math.min(...native.lower.x1),Math.max(...native.upper.x1)];
 const y=dimension===2?[Math.min(...native.lower.x2),Math.max(...native.upper.x2)] as [number,number]:linePlotRange(values);
 return y&&validRange(x)&&validRange(y)?{x,y}:null;
}
function validRange(r:[number,number]){
 return r.every(Number.isFinite)&&r[1]>r[0]&&Number.isFinite(r[1]-r[0]);
}
/** Fractions use x rightward and y upward, shared by drawing and picking. */
export function plotFraction(value:number,range:[number,number]){return (value-range[0])/(range[1]-range[0]);}
export function plotValue(fraction:number,range:[number,number]){return range[0]+fraction*(range[1]-range[0]);}
export function zoomPlotView(view:PlotView,factor:number,x=.5,y=.5):PlotView {
 if(!Number.isFinite(factor)||factor<=0)return view;
 const scale=(r:[number,number],f:number):[number,number]=>{
  const anchor=plotValue(f,r);return [anchor+(r[0]-anchor)*factor,anchor+(r[1]-anchor)*factor];
 };
 const result={x:scale(view.x,x),y:scale(view.y,y)};
 return validRange(result.x)&&validRange(result.y)?result:view;
}
export function panPlotView(view:PlotView,dx:number,dy:number):PlotView {
 const move=(r:[number,number],f:number):[number,number]=>{
  const shift=f*(r[1]-r[0]);return [r[0]-shift,r[1]-shift];
 };
 const result={x:move(view.x,dx),y:move(view.y,dy)};
 return validRange(result.x)&&validRange(result.y)?result:view;
}
/** Boundary ties choose the first stored row; gaps never invent a cell. */
export function pickNativePlotCell(native:NativePlotCells,dimension:number,x:number,y:number):number|null {
 if(!Number.isFinite(x)||!Number.isFinite(y))return null;
 const index=native.lower.x1.findIndex((lo,i)=>x>=lo&&x<=native.upper.x1[i]&&
  (dimension===1||y>=native.lower.x2[i]&&y<=native.upper.x2[i]));
 return index<0?null:index;
}

/** Plotfile navigation changes spatial axes only; the 1D ordinate is a field value. */
export function zoomNativeSpatialView(view:PlotView,dimension:number,factor:number,x=.5,y=.5):PlotView {
 const next=zoomPlotView(view,factor,x,y);
 return dimension===1?{x:next.x,y:view.y}:next;
}
export function panNativeSpatialView(view:PlotView,dimension:number,dx:number,dy:number):PlotView {
 const next=panPlotView(view,dx,dimension===1?0:dy);
 return dimension===1?{x:next.x,y:view.y}:next;
}

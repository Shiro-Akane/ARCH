/** Axes for native cells and display means. The data owner supplies labels and units. */
import {plotFrame as frame, plotValue, type PlotView} from '../data/nativePlotView';

interface AxisProps {
  view: PlotView;
  horizontal: string;
  vertical: string;
}

export function PlotfileAxes({view, horizontal, vertical}: AxisProps) {
  const midX = frame.left + frame.width / 2;
  const midY = frame.top + frame.height / 2;
  return <g fill="#d5e2eb" pointerEvents="none">
    {[0, .25, .5, .75, 1].map(f => <g key={f} fontSize="11">
      <text x={frame.left + f * frame.width} y={335} textAnchor="middle">
        {plotValue(f, view.x).toPrecision(4)}
      </text>
      <text x={frame.left - 8} y={frame.top + (1 - f) * frame.height + 4} textAnchor="end">
        {plotValue(f, view.y).toPrecision(4)}
      </text>
    </g>)}
    <text x={midX} y={363} textAnchor="middle">{horizontal}</text>
    <text x={16} y={midY} transform={`rotate(-90 16 ${midY})`} textAnchor="middle">{vertical}</text>
  </g>;
}

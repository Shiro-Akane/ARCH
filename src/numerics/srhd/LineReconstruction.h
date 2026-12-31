/** Shared admissibility reduction for MUSCL traces and AMR child averages.
 * Each invocation owns its cell's two trace slots. Neighbors are read at
 * the gathered stage, so no synchronization is required between cells.
 */
#pragma once

#include "numerics/srhd/Line.h"

namespace arch::srhd {

enum class Slope { Original, Limited, Constant };

template<class Matter>
ARCH_HEAVY_INLINE Traces reconstruct(const Line& line, int i, double fraction,
                                      const Matter& matter, Slope& status)
{
    status=Slope::Original;
    const auto& m = line.cells[i].center;
    const auto constant = [&] {
        if (line.mix.cells) line.mix.lower[i] = line.mix.upper[i] = line.mix.cells[i];
        if (line.heat.cells) {
            auto& h=line.heat.cells[i];
            h.lower=h.upper=h.Q;
            h.left=h.right=h.point.speeds;
        }
        return Traces{m,m};
    };
    const bool faces = fraction == 0.5;
    if (faces && !line.options.linear) return constant();
    const auto distances = line.stencil(i);
    const double dQ = line.heat.cells ? distances.increment(line.heat.cells[i-1].Q,
        line.heat.cells[i].Q,line.heat.cells[i+1].Q) : 0;
    const auto delta = distances.increment(line.cells[i-1].center.u,m.u,line.cells[i+1].center.u);
    const auto dx = line.mix.cells ? distances.slope(line.mix.cells[i-1],line.mix.cells[i],line.mix.cells[i+1])
                         : Fractions{};
    // Both traces must be admissible at the same scale. Face slopes are
    // primitive, child averages use the conserved parent and D*X.
    for (int reduction=0; reduction<12; ++reduction) {
        Traces values;
        auto side = [&](double factor,FaceState& out) {
            if (!faces) out.u = m.u + factor*delta;
            if (!faces && !(out.u.D>0)) return false;
            Fractions x;
            if (line.mix.cells) {
                x = displaced(line.mix.cells[i],dx,faces ? factor : factor*m.u.D/out.u.D);
                if (!x.valid()) return false;
                (factor < 0 ? line.mix.lower : line.mix.upper)[i] = x;
            }
            const double Q = line.heat.cells ? line.heat.cells[i].Q + factor*dQ : 0;
            auto recovered = faces
                ? matter.face(distances.extrapolate(line.cells[i-1].center.v,m.v,
                                                       line.cells[i+1].center.v,factor),x)
                : matter.try_recover(out.u,x,Q);
            if (!recovered || !matter.within_limits(recovered.point)) return false;
            out.v = recovered.point;
            if (line.heat.cells) {
                auto& h=line.heat.cells[i];
                (factor < 0 ? h.lower : h.upper)=Q;
                if (faces) {
                    HeatPoint point;
                    if (!point.prepare(out.v,Q,matter.coefficients(out.v,x),matter.relaxation))
                        return false;
                    (factor < 0 ? h.left : h.right)=point.speeds;
                    out.u=heat_conserved(out.v,Q);
                }
            } else if (faces) out.u = conserved(out.v);
            return true;
        };
        if (side(-fraction,values.lower) && side(fraction,values.upper)) {
            if (reduction) status=Slope::Limited;
            return values;
        }
        fraction *= 0.5;
    }
    status=Slope::Constant;
    return constant();
}

} // namespace arch::srhd

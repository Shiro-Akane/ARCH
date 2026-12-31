/** The indicator samples recovered physical fields. Restriction averages
 * conserved densities, while X and ENUC are specific to baryon mass.
 */
#pragma once

#include "numerics/srhd/Line.h"

namespace arch::srhd {

ARCH_INLINE double sample(const Line& line, int i, amr::indicator::Selection selection)
{
    using enum amr::indicator::Field;
    const auto& v=line.cells[i].center.v;
    switch (selection.field) {
    case Density: return v.rho;
    case Pressure: return v.pressure;
    case Temperature: return v.temperature;
    case VelocityX: return v.vx;
    case VelocityY: return v.vy;
    case VelocityZ: return v.vz;
    case Energy: return line.cells[i].center.u.tau;
    case NuclearEnergyRate: return line.cells[i].enuc;
    case Species:
        if (line.mix.cells && selection.species>=0 && selection.species<Fractions::count)
            return line.mix.cells[i].x[selection.species];
        break;
    default: break;
    }
    return std::numeric_limits<double>::quiet_NaN();
}

ARCH_INLINE double indication(const Line& line, int i, amr::indicator::Selection selection)
{
    const double a=sample(line,i-1,selection), b=sample(line,i,selection), d=sample(line,i+1,selection);
    if (!math::isfinite(a) || !math::isfinite(b) || !math::isfinite(d))
        return std::numeric_limits<double>::quiet_NaN();
    return line.stencil(i).indicator(a,b,d);
}

ARCH_INLINE int level_flag(double error, int level, int minimum, int maximum,
                            double refine, double derefine)
{
    return level<minimum ? 1 :
        amr::indicator::refinement_flag(error,level,minimum,maximum,refine,derefine);
}

struct Restricted {
    SrConserved u;
    double enuc;
    double Q;
};

ARCH_INLINE Restricted average_pair(const Line& line, int i, Fractions& x)
{
    const auto& a=line.cells[i];
    const auto& b=line.cells[i+1];
    const auto u=restrict_pair(a.center.u,b.center.u);
    if (line.mix.cells)
        x=merge_fractions(line.mix.cells[i],line.mix.cells[i+1],a.center.u.D,b.center.u.D);
    const double Q=line.heat.cells ? 0.5*(line.heat.cells[i].Q+line.heat.cells[i+1].Q) : 0;
    return {u,(a.center.u.D*a.enuc + b.center.u.D*b.enuc)/(2*u.D),Q};
}

} // namespace arch::srhd

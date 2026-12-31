/** Cell-local stage changes. The caller owns the start and destination
 * slots and validates the returned state before committing the trial.
 */
#pragma once

#include "numerics/srhd/LineFlux.h"
#include "numerics/srhd/HeatMixture.h"

namespace arch::srhd {

struct HeatChange {
    double Q, speed, courant;
};

ARCH_INLINE HeatChange thermal_change(const Line& line, int i, double start,
                                       double dt, double weight)
{
    const auto& h=line.heat.cells[i];
    const auto& l=line.heat.faces[i-1];
    const auto& r=line.heat.faces[i];
    const double dx=line.cells[i].dx;
    const double speed=std::fmax(std::fmax(l.speed,r.speed),signal(h.point.speeds));
    const double courant=dt*h.point.frequency(speed,dx);
    constexpr double margin=64*std::numeric_limits<double>::epsilon();
    if (!(courant<=line.options.diffusion_cfl*(1+margin)))
        return {std::numeric_limits<double>::quiet_NaN(),speed,courant};
    ReactionDerivative change{};
    if (line.mix.cells) {
        const auto rate=composition_rate(line.heat.mass[i-1],line.heat.mass[i],
            face_composition(line,i-1,false),face_composition(line,i-1,true),
            face_composition(line,i,false),face_composition(line,i,true),
            line.mix.cells[i],dx,line.cells[i].center.u.D);
        change=composition_change(h.coefficients,h.point.rho,rate);
    }
    return {heat_update(start,h.Q,h.point,l,r,change,dx,dt,weight),speed,courant};
}

ARCH_INLINE SrConserved advance_cell(const Line& line, int i, SrConserved start, double dt,
                                      double weight)
{
    return rk_update(start,line.cells[i].center.u,line.faces[i-1],line.faces[i],
                     dt/line.cells[i].dx,weight);
}

ARCH_INLINE Fractions advance_composition(const Line& line, int i, const Fractions& start,
                                          double D, double dt, double weight)
{
    return partial_update(start,line.mix.cells[i],line.mix.flux[i-1],line.mix.flux[i],
                          line.faces[i-1].D,line.faces[i].D,line.cells[i].center.u.D,
                          D,dt/line.cells[i].dx,weight);
}

} // namespace arch::srhd

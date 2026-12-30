/**
 * @file HeatFlux.h
 * @brief One longitudinal heat interface and the sources built from it.
 */
#pragma once

#include "numerics/srhd/Composition.h"
#include "numerics/srhd/HeatRate.h"
#include "numerics/srhd/HeatTensor.h"

namespace arch::srhd {

struct HeatFace {
    SrConserved central;
    HeatGradient average;
    double viscosity, speed;

    ARCH_INLINE Hlle solve(const FaceState& a, const FaceState& b, double qa, double qb,
                            Waves l, Waves r, SrConserved& transport)
    {
        const auto fl = heat_flux(a.u,a.v,qa), fr = heat_flux(b.u,b.v,qb);
        speed = std::fmax(signal(l),signal(r));
        const Hlle fan{-speed,speed};
        transport = fan.solve(a.u,b.u,fl,fr);
        central = fl+0.5*(fr-fl);
        average = {qa+0.5*(qb-qa),0.5*(a.v.temperature+b.v.temperature),
                   0.5*(std::atanh(a.v.vx/c)+std::atanh(b.v.vx/c))};
        viscosity = 0.5*speed*(qb-qa);
        return fan;
    }
};

ARCH_INLINE double heat_update(double start, double current, const HeatPoint& point,
                               const HeatFace& left, const HeatFace& right,
                               ReactionDerivative change, double dx, double dt, double weight)
{
    const auto& a = left.average;
    const auto& b = right.average;
    const HeatGradient gradient{(b.Q-a.Q)/dx,(b.temperature-a.temperature)/dx,
                                (b.rapidity-a.rapidity)/dx};
    const auto rate = point.rate(current,(1/dx)*(left.central-right.central),change,gradient);
    return start+weight*((current-start)+dt*(rate+(right.viscosity-left.viscosity)/dx));
}

// One species partial flux on the physical (central) part of the face.
// Remove the local mass flux before differencing to preserve uniform X.
struct PartialFace {
    double left, right;
    ARCH_INLINE double relative(const Fractions& x, const Fractions& y,
                                const Fractions& center, int k) const
    {
        return left*(x.x[k]-center.x[k])+right*(y.x[k]-center.x[k]);
    }
};

ARCH_INLINE Fractions composition_rate(PartialFace lower, PartialFace upper,
                                       const Fractions& a, const Fractions& b,
                                       const Fractions& c0, const Fractions& d,
                                       const Fractions& center, double dx, double D)
{
    Fractions rate;
    for (int k=0; k<Fractions::count; ++k)
        rate.x[k]=(lower.relative(a,b,center,k)-upper.relative(c0,d,center,k))/(dx*D);
    return rate;
}

} // namespace arch::srhd

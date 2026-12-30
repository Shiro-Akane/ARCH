/**
 * @file Reconstruction.h
 * @brief Physical-distance slopes for the two faces or two child averages
 * of a Cartesian cell. The limiter sees derivatives, including at 2:1 faces.
 */
#pragma once

#include "amr/refinement/RefinementIndicatorMath.h"
#include "core/policy/PolicyIds.h"
#include "numerics/reconstruction/Limiters.h"
#include "numerics/srhd/Composition.h"

namespace arch::srhd {

struct Stencil {
    double left, width, right;
    dispatch::LimiterId limiter;

    // Full-cell increment. An extrapolated face must lie between the two
    // centers even if one neighbor is only half as wide as this cell.
    ARCH_INLINE double increment(double l, double m, double r) const
    {
        const double a = m-l, b = r-m;
        if (a == 0 || b == 0 || (a < 0) != (b < 0)) return 0;
        const double dl = a*(2*width/(left+width)), dr = b*(2*width/(right+width));
        // All four limiter functions obey phi(x) = x phi(1/x).
        const double small = std::fmin(std::abs(dl), std::abs(dr));
        const double large = std::fmax(std::abs(dl), std::abs(dr));
        if (large == 0) return 0;
        const double ratio = small/large;
        double phi = 0;
        switch (limiter) {
        case dispatch::LimiterId::MinMod:   phi = MinMod::calc(ratio); break;
        case dispatch::LimiterId::Mc:       phi = McLimiter::calc(ratio); break;
        case dispatch::LimiterId::SuperBee: phi = SuperBee::calc(ratio); break;
        case dispatch::LimiterId::VanLeer:  phi = VanLeer::calc(ratio); break;
        }
        const double cap = 2*std::fmin(std::abs(a),std::abs(b));
        return std::copysign(std::fmin(cap,phi*large),a);
    }

    ARCH_INLINE SrConserved increment(SrConserved l, SrConserved m, SrConserved r) const
    {
        return {increment(l.D,m.D,r.D), increment(l.sx,m.sx,r.sx),
                increment(l.sy,m.sy,r.sy), increment(l.sz,m.sz,r.sz),
                increment(l.tau,m.tau,r.tau)};
    }

    // Project the increment onto the composition simplex, not the state.
    // Child D*X = (D +/- dD) X +/- D dX conserves each species separately.
    ARCH_INLINE Fractions slope(const Fractions& l, const Fractions& m, const Fractions& r) const
    {
        Fractions delta;
        math::CompensatedSum sum;
        for (int k=0; k<Fractions::count; ++k) {
            delta.x[k] = increment(l.x[k],m.x[k],r.x[k]);
            sum.add(delta.x[k]);
        }
        for (int k=0; k<Fractions::count; ++k) delta.x[k] -= m.x[k]*sum.value();
        return delta;
    }

    // Reconstruct thermodynamic pressure and the three physical velocities
    // independently of density. Limiting S and tau separately at a face can
    // amplify tiny pressure disturbances in an advected density contact.
    ARCH_INLINE SrPrimitive extrapolate(const SrPrimitive& l, const SrPrimitive& m,
                                        const SrPrimitive& r, double factor) const
    {
        SrPrimitive a{};
        a.rho = m.rho + factor*increment(l.rho,m.rho,r.rho);
        a.vx = m.vx + factor*increment(l.vx,m.vx,r.vx);
        a.vy = m.vy + factor*increment(l.vy,m.vy,r.vy);
        a.vz = m.vz + factor*increment(l.vz,m.vz,r.vz);
        a.pressure = m.pressure + factor*increment(l.pressure,m.pressure,r.pressure);
        return a;
    }

    ARCH_INLINE double indicator(double a, double b, double d) const
    {
        // Evaluate the three-point indicator at equal center distances.
        const double h = std::fmin(left+width,right+width);
        return amr::indicator::loehner_error(
            left <= right ? a : b+(a-b)*(h/(left+width)), b,
            right <= left ? d : b+(d-b)*(h/(right+width)));
    }
};

ARCH_INLINE SrConserved restrict_pair(SrConserved a, SrConserved b)
{
    return 0.5*a + 0.5*b;
}

} // namespace arch::srhd

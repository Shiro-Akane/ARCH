/**
 * @file Composition.h
 * @brief A point composition for the qualified alpha network. Persistent
 * storage remains the species-major X planes borrowed from the backend.
 */
#pragma once

#include "core/CompensatedSum.h"
#include "numerics/srhd/Hyperbolic.h"
#include "numerics/srhd/StateAccess.h"

namespace arch::srhd {

struct Fractions {
    static constexpr int count = 13;
    double x[count]{};

    ARCH_INLINE bool valid() const
    {
        math::CompensatedSum total;
        for (double value : x) {
            if (!(value >= 0 && value <= 1)) return false;
            total.add(value);
        }
        return std::abs(total.value()-1) <= 1.e-12;
    }

    ARCH_INLINE static Fractions load(Read input, int i)
    {
        Fractions result;
        for (int k = 0; k < count; ++k) result.x[k] = input.fraction(k,i);
        return result;
    }

    ARCH_INLINE void store(Write output, int i) const
    {
        for (int k = 0; k < count; ++k) output.set_fraction(k,i,x[k]);
    }
};

ARCH_INLINE Fractions displaced(const Fractions& m, const Fractions& slope, double scale)
{
    Fractions result;
    for (int k=0; k<Fractions::count; ++k) result.x[k] = m.x[k]+scale*slope.x[k];
    return result;
}

// HLLE applied to each D*X with the same two signals as mass. The difference
// form makes a uniform composition an exact fixed point even when D varies.
ARCH_INLINE Fractions partial_flux(const FaceState& a, const FaceState& b,
                                   const Fractions& l, const Fractions& r,
                                   Hlle fan, double mass_flux)
{
    const double right = fan.left >= 0 ? 0 : fan.right <= 0 ? mass_flux
        : (fan.left/(fan.right-fan.left))*((fan.right-b.v.vx)*b.u.D);
    Fractions flux;
    for (int k=0; k<Fractions::count; ++k)
        flux.x[k] = l.x[k]*mass_flux + right*(r.x[k]-l.x[k]);
    return flux;
}

ARCH_INLINE Fractions partial_update(const Fractions& x0, const Fractions& x,
                                     const Fractions& left, const Fractions& right,
                                     double mass_left, double mass_right,
                                     double current_d, double next_d, double dt_dx, double weight)
{
    Fractions result;
    for (int k=0; k<Fractions::count; ++k) {
        const double fl = left.x[k] - mass_left*x0.x[k];
        const double fr = right.x[k] - mass_right*x0.x[k];
        result.x[k] = x0.x[k] + weight*(current_d*(x.x[k]-x0.x[k]) + dt_dx*(fl-fr))/next_d;
    }
    return result;
}

ARCH_INLINE Fractions merge_fractions(const Fractions& a, const Fractions& b, double da, double db)
{
    Fractions result;
    for (int k=0; k<Fractions::count; ++k)
        result.x[k] = (da*a.x[k]+db*b.x[k])/(da+db);
    return result;
}

} // namespace arch::srhd

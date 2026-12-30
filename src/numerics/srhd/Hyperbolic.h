/** The same local finite-volume operations are used for every memory space. */
#pragma once

#include "numerics/srhd/State.h"

namespace arch::srhd {

struct FaceState {
    SrConserved u;
    SrPrimitive v;
};

ARCH_INLINE FaceState reflect(FaceState a)
{
    a.u.sx = -a.u.sx;
    a.v.vx = -a.v.vx;
    return a;
}

ARCH_INLINE double signal(Waves w)
{
    return std::fmax(std::abs(w.left), std::abs(w.right));
}

ARCH_INLINE SrConserved hlle(const FaceState& l, const FaceState& r)
{
    return bounds(waves(l.v), waves(r.v)).solve(l.u, r.u, flux(l.u, l.v), flux(r.u, r.v));
}

// Use an increment about the step opening state for both SSPRK2 stages.
template<class Value>
ARCH_INLINE Value rk_update(Value start, Value current, Value left, Value right,
                            double dt_dx, double weight)
{
    return start + weight*((current-start) + dt_dx*(left-right));
}

} // namespace arch::srhd

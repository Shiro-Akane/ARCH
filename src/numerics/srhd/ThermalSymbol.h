/**
 * @file ThermalSymbol.h
 * @brief Frozen longitudinal signal bounds for the particle-frame heat law.
 *
 * Use Q = q/c in pressure units. The rest-frame principal symbol includes
 * the heat inertia in both stress-energy and acceleration. See the CPU
 * acceptance record for the matrix pencil, sign test and qualifications.
 */
#pragma once

#include "numerics/srhd/State.h"

namespace arch::srhd {

struct ThermalSymbol {
    // Thermodynamic and transport derivatives normalized to enthalpy density.
    double C, J, U, H, q;

    // det(r M + N)/C, where r is minus the rest speed in units of c.
    ARCH_INLINE double polynomial(double r) const
    {
        const double a3 = 2*q*(1+(H-U)/C);
        const double a2 = -J+(2*H*U-U*U-H)/C;
        return ((((1-H)*r+a3)*r+a2)*r-2*H*q/C)*r+H*(J/C);
    }

    // At the two nonzero source roots factor out -H/C^2 analytically.
    // Substituting directly would lose the sign for small conductivities.
    ARCH_INLINE bool separated(double r) const
    {
        const double d = C*r*r-U;
        return d*(d-2*q*r) > 0;
    }

    ARCH_INLINE double exterior(double inside, double outside) const
    {
        for (int i=0; i<36; ++i) {
            const double mid = inside+0.5*(outside-inside);
            if (polynomial(mid)>0) outside = mid;
            else inside = mid;
        }
        return outside;
    }

    ARCH_INLINE bool bounds(double beta, Waves& result) const
    {
        if (!(C>0 && J>0 && H>0 && H<1 && 2*std::abs(q)<1 && std::abs(beta)<1)
            || !math::isfinite(C) || !math::isfinite(J) || !math::isfinite(U)) return false;
        const double a = q*(1-U/C);
        const double delta = std::sqrt(a*a+J+U*U/C);
        const double l = -a-delta, r = -a+delta;
        if (!(l > -1 && l < 0 && r > 0 && r < 1 && separated(l) && separated(r)
              && polynomial(-1)>0 && polynomial(1)>0)) return false;
        const double low = exterior(l,-1), high = exterior(r,1);
        result = {c*((beta-high)/(1-beta*high)),c*((beta-low)/(1-beta*low))};
        return result.left >= -c && result.right <= c && result.left < result.right;
    }
};

} // namespace arch::srhd

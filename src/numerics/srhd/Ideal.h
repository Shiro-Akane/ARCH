/**
 * @file Ideal.h
 * @brief Gamma-law local primitive recovery with a bracketed enthalpy solve.
 */
#pragma once

#include "numerics/srhd/State.h"

namespace arch::srhd {

struct Ideal {
    double gamma, cv;

    ARCH_INLINE bool valid() const
    {
        return gamma > 1 && gamma <= 2 && cv > 0 && math::isfinite(cv);
    }

    ARCH_INLINE Recovery primitive(double rho, double vx, double vy, double vz, double p) const
    {
        if (!valid() || !(rho > 0 && p > 0)) return {};
        const double b2 = beta2(vx, vy, vz);
        if (!(b2 < 1)) return {{}, Failure::superluminal};
        const double e = (p/rho)/(gamma-1);
        const SrPrimitive v{rho, vx, vy, vz, p, e/cv, e,
                            (gamma*(p/rho))/(c2+gamma*e), 1/std::sqrt(1-b2), e};
        if (!admissible(v)) return {};
        return {v, Failure::none};
    }

    ARCH_HEAVY_INLINE Recovery recover(SrConserved u) const
    {
        if (!valid() || !finite(u) || !(u.D > 0)) return {};
        const double rx = (u.sx/u.D)/c, ry = (u.sy/u.D)/c, rz = (u.sz/u.D)/c;
        const double r2 = rx*rx + ry*ry + rz*rz;
        const double h0 = std::sqrt(1+r2), y = (u.tau/u.D)/c2;
        const double excess = y - r2/(1+h0);
        if (!(excess > 0) || !math::isfinite(excess))
            return {{}, Failure::outside_domain};

        // t = h/c^2 - 1. Subtract the cold boundary analytically from
        // sqrt((1+t)^2+r^2)-1 to retain the low-speed thermal increment.
        double lo = 0, hi = gamma*y;
        double t = std::fmin(hi, gamma*h0*excess);
        constexpr double eps = std::numeric_limits<double>::epsilon();
        for (int it = 1; it <= 80; ++it) {
            const double h = 1+t, H = std::sqrt(h*h + r2), inv_w = h/H;
            // At gamma=2 and large transverse momentum, the two terms
            // in the direct residual almost cancel even far from the root.
            // Rationalize H-H0 and collect positive terms instead.
            const double dh = t*((2+t)/(H+h0));
            const double slope = (gamma + (2-gamma)*h + (gamma-1)*inv_w*dh)
                               / (gamma*(H+h0));
            const double f = t*slope - excess;
            if (std::abs(f) <= 16*eps*excess) {
                const double rho = u.D*inv_w;
                // Recover in cm/s directly. A very weak transverse tail may
                // be representable in CGS but underflow if divided by c first.
                auto out = primitive(rho, (u.sx/u.D)/H, (u.sy/u.D)/H, (u.sz/u.D)/H,
                                     rho*((gamma-1)/gamma)*t*c2);
                out.iterations = it;
                if (!out) return out;
                auto& v = out.point;
                const double inertia = v.W*v.W*(v.rho+(v.rho*v.energy+v.pressure)/c2);
                if (std::abs(v.vx) < std::numeric_limits<double>::min()) v.vx = u.sx/inertia;
                if (std::abs(v.vy) < std::numeric_limits<double>::min()) v.vy = u.sy/inertia;
                if (std::abs(v.vz) < std::numeric_limits<double>::min()) v.vz = u.sz/inertia;
                out.residual = perfect_fluid_residual(u,v);
                if (!(out.residual <= 2.0e-9)) out.failure = Failure::residual;
                return out;
            }
            if (f > 0) hi = t;
            else lo = t;
            const double df = (1 + (2-gamma)*t + (gamma-1)*t*inv_w*inv_w)/(gamma*H);
            const double trial = t - f/df;
            t = trial > lo && trial < hi ? trial : 0.5*(lo+hi);
        }
        return {{}, Failure::iteration, 80, std::numeric_limits<double>::infinity()};
    }
};

} // namespace arch::srhd

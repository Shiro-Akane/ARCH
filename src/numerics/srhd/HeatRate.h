/**
 * @file HeatRate.h
 * @brief Local time coupling for longitudinal heat, including acceleration.
 * Inputs are physical derivatives, before artificial interface viscosity.
 */
#pragma once

#include "numerics/srhd/ThermalSymbol.h"

namespace arch::srhd {

struct HeatMaterial {
    double cv, dp_drho, dp_dt, conductivity;
    double de_dy{}, dp_dy{};    // proper specific energy and pressure, fixed Ye
};

struct ReactionDerivative {
    double energy{}, pressure{}; // composition contributions per unit volume
};

struct HeatGradient {
    double Q{}, temperature{}, rapidity{};
};

struct HeatPoint {
    ThermalSymbol symbol;
    double beta, w, inv_w, enthalpy_excess;
    double rho, temperature, reciprocal_lorentz, relaxation;
    double b, d, det, denominator;
    Waves speeds;

    ARCH_INLINE bool prepare(const SrPrimitive& v, double Q, const HeatMaterial& m, double seconds)
    {
        if (v.vy!=0 || v.vz!=0 || !admissible(v) || !(seconds>0)) return false;
        rho = v.rho;
        temperature = v.temperature;
        beta = v.vx/c;
        w = rho*(c2+v.energy)+v.pressure;
        inv_w = 1/w;
        reciprocal_lorentz = 1/v.W;
        relaxation = seconds;
        const double C=rho*m.cv*temperature*inv_w;
        const double U=m.dp_dt*temperature*inv_w;
        const double H=(m.conductivity/seconds)*(temperature/c2)*inv_w;
        const double J=rho*m.dp_drho*inv_w;
        const double q=Q*inv_w;
        symbol = {C,J,U,H,q};
        if (!symbol.bounds(beta,speeds)) return false;
        // Schur complement of the two temperature/rapidity equations.
        b = beta*U+2*q;
        d = 1+2*beta*q-J*beta*beta;
        det = C*d-b*beta*U;
        constexpr double margin = 128*std::numeric_limits<double>::epsilon();
        if (!(det > margin*C)) return false;
        denominator = 1+H*(beta*(b-beta*d)+beta*beta*U-C)/det;
        enthalpy_excess = v.energy+(v.pressure-temperature*m.dp_dt)/rho;
        return denominator>margin && math::isfinite(denominator) && math::isfinite(enthalpy_excess);
    }

    ARCH_INLINE double decay() const
    {
        return reciprocal_lorentz/(relaxation*denominator);
    }

    ARCH_INLINE double frequency(double speed, double dx) const
    {
        return speed/dx+decay();
    }

    ARCH_INLINE double time_limit(double dx, double speed, double cfl, double diffusion_cfl) const
    {
        // Reserve 5% for evolution within the step. Both stages still
        // enforce the original bound using the actual local face speeds.
        return std::fmin(cfl*dx/speed,0.95*diffusion_cfl/frequency(speed,dx));
    }

    // Linear changes at fixed Q give delta(log T) and delta(rapidity).
    // Remove D*c^2 analytically from the first equation. In the second it
    // is multiplied by beta and is required even in the low-speed limit.
    ARCH_INLINE double feedback(SrConserved du, ReactionDerivative dx) const
    {
        const double dm = du.sx*c;
        const double r1 = (du.tau + ((c2*beta*beta/(1+reciprocal_lorentz)
                          - enthalpy_excess*reciprocal_lorentz)*du.D - beta*dm)
                          - dx.energy)*inv_w;
        const double r2 = (dm-beta*(du.tau+c2*du.D+dx.pressure))*inv_w
                        - beta*symbol.J*reciprocal_lorentz*(du.D/rho);
        const double theta = (d*r1-b*r2)/det;
        const double eta = (symbol.C*r2-beta*symbol.U*r1)/det;
        return -symbol.H*w*(beta*theta+eta)/denominator;
    }

    ARCH_INLINE double rate(double Q, SrConserved du, ReactionDerivative dx,
                            HeatGradient derivative) const
    {
        const double spatial = beta*derivative.Q + symbol.H*w*
            (derivative.temperature/temperature+beta*derivative.rapidity);
        return feedback(du,dx) - c*spatial/denominator - Q*decay();
    }
};

// Reuse the heat state validated during recovery for the same stage.
// Lower and upper traces are filled later by reconstruction.
struct HeatSample {
    HeatPoint point;
    HeatMaterial coefficients;
    double Q{}, lower{}, upper{};
    Waves left{}, right{};
};

} // namespace arch::srhd

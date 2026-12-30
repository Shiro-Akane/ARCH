/**
 * @file HeatTensor.h
 * @brief Longitudinal heat in the particle frame. Q is the signed proper
 * energy flux divided by c, so Q and pressure have the same CGS units.
 */
#pragma once

#include "numerics/srhd/Ideal.h"

namespace arch::srhd {

// T = w u u + p g + Q (u l + l u), l = W (beta, 1).
ARCH_INLINE SrConserved heat_conserved(const SrPrimitive& v, double Q)
{
    auto u = conserved(v);
    const double beta = v.vx/c;
    u.sx += (Q/c)*v.W*v.W*(1+beta*beta);
    u.tau += 2*Q*v.W*v.W*beta;
    return u;
}

ARCH_INLINE SrConserved heat_flux(SrConserved u, const SrPrimitive& v, double Q)
{
    auto f = flux(u,v);
    f.sx += Q*(v.vx/c);
    f.tau += c*Q;
    return f;
}

ARCH_INLINE double heat_residual(SrConserved u, const SrPrimitive& v, double Q)
{
    if (Q == 0) return perfect_fluid_residual(u,v);
    const auto total = heat_conserved(v,Q);
    if (!finite(total) || v.vy != 0 || v.vz != 0 || u.sy != 0 || u.sz != 0)
        return std::numeric_limits<double>::infinity();
    // Oppositely directed material and heat contributions can sum to zero.
    // Compare at the component amplitudes, without a rest-energy floor.
    const auto matter = conserved(v);
    const auto defect = [](double initial, double returned, double part) {
        if (initial == returned) return 0.;
        const double scale = std::fmax(std::abs(initial),std::abs(part)+std::abs(returned-part));
        return std::abs(initial-returned)/scale;
    };
    return std::fmax(difference(u.D,total.D),std::fmax(defect(u.sx,total.sx,matter.sx),
                                                      defect(u.tau,total.tau,matter.tau)));
}

// M = c S, E = D c^2 + tau. Eliminate velocity by beta = (M-Q)/(E+p)
// and rest-frame energy density by epsilon = E - beta*(M+Q).
ARCH_HEAVY_INLINE Recovery recover_ideal_heat(const Ideal& gas, SrConserved u, double Q)
{
    if (u.sy != 0 || u.sz != 0 || !math::isfinite(Q)) return {};
    if (Q == 0) return gas.recover(u);
    if (!gas.valid() || !finite(u) || !(u.D > 0)) return {};
    const double a = ((u.sx-Q/c)/u.D)/c, b = ((u.sx+Q/c)/u.D)/c;
    const double y = (u.tau/u.D)/c2, h0 = 1+y, gm = gas.gamma-1;
    if (!(h0 > std::abs(a)) || !math::isfinite(h0))
        return {{},Failure::outside_domain};
    double lo=0, hi=h0, z=0;
    for (int it=1; it<=80; ++it) {
        const double H=h0+z, beta=a/H, s=beta*beta, alpha=std::sqrt(1-s);
        const double value = gm*(y+(s/(1+alpha)-beta*b));
        const double f=value-z;
        // Pressure can be much smaller than E. Two neighboring H values
        // may straddle the root while f still exceeds a pressure ULP.
        // In that case project once and verify all conserved components.
        const bool resolved = (hi-lo)<=2*std::numeric_limits<double>::epsilon()*H;
        if (value>0 && (std::abs(f)<=16*std::numeric_limits<double>::epsilon()*value
                        || H==h0+value || resolved)) {
            auto out = gas.primitive(u.D*alpha,((u.sx-Q/c)/u.D)/H,0,0,value*u.D*c2);
            out.iterations=it;
            if (!out) return out;
            out.residual = heat_residual(u,out.point,Q);
            if (!(out.residual<=2.e-9)) out.failure = Failure::residual;
            return out;
        }
        if (!math::isfinite(f) || (z==0 && !(f>0))) return {{},Failure::outside_domain,it};
        if (f<0) hi=z;
        else lo=z;
        const double df=gm*((beta*b-s/alpha)/H)-1;
        const double proposal=z-f/df;
        z = proposal>lo && proposal<hi ? proposal : 0.5*(lo+hi);
    }
    return {{},Failure::iteration,80,std::numeric_limits<double>::infinity()};
}

} // namespace arch::srhd

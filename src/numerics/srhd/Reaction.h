/**
 * @file Reaction.h
 * @brief Closed aprox13 reactions at fixed lab-frame baryon density,
 * momentum and total energy. Temperature is an algebraic unknown.
 *
 * A Newton correction uses the existing screened molar Jacobian at fixed
 * rho,T. This is a preconditioner only. Every nonlinear residual recomputes
 * the moving EOS, time dilation and screening at the actual endpoint.
 */
#pragma once

#include "numerics/srhd/ReactionData.h"
#include "physics/network/aprox13/NetAprox13.h"
#include "numerics/srhd/Stellar.h"

namespace arch::srhd {

ARCH_HEAVY_INLINE void reaction_rates(const SrPrimitive& v, const Fractions& x,
                                      double* rate, double* jacobian)
{
    double molar[reactions], derivative[reactions];
    for (int k=0; k<reactions; ++k) molar[k] = x.x[k]/NetAprox13::aion(k);
    // This alpha-chain network does not consume the electron chemical potential.
    NetAprox13::molar_rhs_jacobian_frozen_screening(
        molar,v.rho,0,v.temperature,derivative,jacobian);
    for (int k=0; k<reactions; ++k) {
        const double factor = NetAprox13::aion(k)/v.W;
        rate[k] = factor*derivative[k];
        for (int j=0; j<reactions; ++j)
            jacobian[k*reactions+j] *= factor/NetAprox13::aion(j);
    }
}

struct Endpoint {
    Fractions x;
    SrPrimitive v;
    double residual, Q;
};

template<class Closure>
ARCH_HEAVY_INLINE bool backward_euler(const Closure& eos, SrConserved u,
                                      const Fractions& initial, double dt, const BurnConfigView& cfg,
                                      BurnWorkspace& work, Endpoint& end, int& iterations,
                                      double initial_Q = 0)
{
    const auto& controls = cfg.odeconfig;
    end.x = initial;
    end.Q = initial_Q;
    const auto recovered = eos.recover(u,end.x,initial_Q);
    if (!recovered || recovered.point.temperature < cfg.smallt) return false;
    end.v = recovered.point;
    for (int it=0; it<=controls.max_newton_iter; ++it) {
        double rates[reactions];
        reaction_rates(end.v,end.x,rates,work.jacobian);
        end.residual = 0;
        for (int k=0; k<reactions; ++k) {
            const double rhs = dt*rates[k] - (end.x.x[k]-initial.x[k]);
            const double scale = controls.atol+controls.rtol*std::fmax(initial.x[k],end.x.x[k]);
            if (!math::isfinite(rhs) || !(scale > 0)) return false;
            end.residual = std::fmax(end.residual,std::abs(rhs)/scale);
            work.correction[k] = rhs;
            for (int j=0; j<reactions; ++j)
                work.system.data[k][j] = (k==j ? 1. : 0.)-dt*work.jacobian[k*reactions+j];
        }
        if (end.residual == 0 || (it > 0 && end.residual <= 1.e-3)) return true;
        if (it==controls.max_newton_iter) return false;
        ++iterations;
        if (!DenseLUSolver::solve<reactions,reactions>(work.system,work.correction)) return false;
        double scale = 1;
        bool admissible = false;
        for (int halve=0; halve<24; ++halve) {
            Fractions candidate;
            for (int k=0; k<reactions; ++k)
                candidate.x[k] = end.x.x[k]+scale*work.correction[k];
            if (candidate.valid()) {
                double Q = initial_Q;
                const auto trial = [&] {
                    if constexpr (requires { eos.trial(u,initial,candidate,initial_Q,Q); })
                        return eos.trial(u,initial,candidate,initial_Q,Q);
                    else return eos.recover(u,candidate);
                }();
                if (trial && trial.point.temperature >= cfg.smallt) {
                    end.Q = Q;
                    end.x = candidate;
                    end.v = trial.point;
                    admissible = true;
                    break;
                }
            }
            scale *= 0.5;
        }
        if (!admissible) return false;
    }
    return false;
}

ARCH_INLINE double step_error(const Endpoint& full, const Endpoint& halves,
                               const OdeConfigView& controls)
{
    const auto error = [&](double a, double b) {
        return std::abs(a-b)/(controls.atol+controls.rtol*std::fmax(std::abs(a),std::abs(b)));
    };
    double value = error(full.v.temperature,halves.v.temperature);
    if (full.Q != halves.Q) {
        const double w = halves.v.rho*(c2+halves.v.energy)+halves.v.pressure;
        value = std::fmax(value,error(full.Q/w,halves.Q/w));
    }
    for (int k=0; k<reactions; ++k)
        value = std::fmax(value,error(full.x.x[k],halves.x.x[k]));
    return value;
}

// A failed call returns the opening composition, with no accepted increment.
// The caller owns workspace and publication of the new X and ENUC diagnostic.
template<class Closure>
ARCH_HEAVY_INLINE ReactionResult react(const Closure& eos, SrConserved u,
                                       const Fractions& initial, double interval,
                                       const BurnConfigView& cfg, BurnWorkspace& work, double initial_Q = 0)
{
    ReactionResult result;
    result.composition = initial;
    result.Q = initial_Q;
    if (!(interval >= 0) || !math::isfinite(interval)) return result;
    const auto start = eos.recover(u,initial,initial_Q);
    if (!start) {
        result.status = BurnOdeStatus::EosFailure;
        return result;
    }
    if (!cfg.use_burn || start.point.temperature < cfg.nuclearTempMin
        || start.point.rho < cfg.nuclearDensMin || interval == 0) {
        result.status = BurnOdeStatus::ActivationSkipped;
        return result;
    }
    if (cfg.use_nse || cfg.use_shock_burn_limiter) return result;
    const auto& ctrl = cfg.odeconfig;
    double elapsed = 0, dt = interval*std::fmin(1.,ctrl.initial_dt_frac);
    Fractions x = initial;
    double minimum_thermal = start.point.thermal;
    double proper = 0, Q = initial_Q;
    while (elapsed < interval) {
        if (result.attempted >= ctrl.max_substeps) {
            result.status = BurnOdeStatus::MaxSubsteps;
            return result;
        }
        dt = std::fmin(dt,interval-elapsed);
        if (!(elapsed+dt > elapsed) || !(0.5*dt > 0)) return result;
        ++result.attempted;
        Endpoint full{}, middle{}, end{};
        const bool ok = backward_euler(eos,u,x,dt,cfg,work,full,result.iterations,Q)
            && backward_euler(eos,u,x,0.5*dt,cfg,work,middle,result.iterations,Q)
            && backward_euler(eos,u,middle.x,0.5*dt,cfg,work,end,result.iterations,middle.Q);
        const double error = ok ? step_error(full,end,ctrl) : std::numeric_limits<double>::infinity();
        if (ok && error <= 1) {
            ++result.accepted;
            // Match the two accepted backward-Euler source evaluations.
            // This is the integrated weight used by the discrete reaction.
            proper += 0.5*dt*(1/middle.v.W+1/end.v.W);
            Q = end.Q;
            x = end.x;
            minimum_thermal = std::fmin(minimum_thermal,std::fmin(middle.v.thermal,end.v.thermal));
            result.residual = std::fmax(result.residual,std::fmax(middle.residual,end.residual));
            elapsed = dt==interval-elapsed ? interval : elapsed+dt;
        } else {
            ++result.rejected;
        }
        const double factor = error > 0 ? ctrl.dt_safe_factor/std::sqrt(error) : ctrl.dt_fac_max;
        dt *= std::fmax(ctrl.dt_fac_min,std::fmin(ctrl.dt_fac_max,factor));
    }
    result.Q = Q;
    result.composition = x;
    result.proper_time = proper;
    result.release = nuclear_release(initial,x);
    if (cfg.enucDtFactor > 0 && result.release != 0)
        result.dt_limit = std::fmin(result.dt_limit,interval*cfg.enucDtFactor*
            (minimum_thermal/std::abs(result.release)));
    result.status = BurnOdeStatus::OdeSuccess;
    return result;
}

} // namespace arch::srhd

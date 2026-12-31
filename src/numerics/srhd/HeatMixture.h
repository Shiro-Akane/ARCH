/**
 * @file HeatMixture.h
 * @brief Material derivatives at fixed charge per baryon. The Eulerian
 * composition increment is independent of the heat-flux increment.
 */
#pragma once

#include "numerics/diffusion/MaterialCoefficients.h"
#include "numerics/srhd/HeatRate.h"
#include "numerics/srhd/Stellar.h"
#include "physics/network/aprox13/Isotopes.h"
#include "physics/network/timmes_common/NuclearConstants.h"

namespace arch::srhd {

ARCH_INLINE HeatMaterial ideal_heat(const SrPrimitive& v, double cv,
                                    const DiffFlux::DiffusionConfigView& config)
{
    eos_state_t state{};
    state.T = v.temperature;
    state.rho = v.rho;
    state.cv = cv;
    const auto co = DiffFlux::evaluate_diffusion_coefficients(state,config,0,nullptr,nullptr);
    return {cv,v.pressure/v.rho,v.pressure/v.temperature,
            co.valid ? v.rho*cv*co.alpha_therm : 0.};
}

template<class Table>
ARCH_HEAVY_INLINE HeatMaterial stellar_heat(const Stellar<Table>& eos, const SrPrimitive& v,
                                            const Fractions& x, const DiffFlux::DiffusionConfigView& config)
{
    Thermodynamics a;
    if (!eos.evaluate(v.rho,v.temperature,x,a)) return {};
    eos_state_t state{};
    state.T = v.temperature;
    state.rho = v.rho;
    state.Xi = x.x;
    eos.table.evaluate_state(state);
    double charge[Fractions::count], inverse[Fractions::count];
    for (int k=0; k<Fractions::count; ++k) {
        charge[k] = timmes::Aprox13Isotopes::zion(k);
        inverse[k] = 1./timmes::Aprox13Isotopes::aion(k);
    }
    const auto co = DiffFlux::evaluate_diffusion_coefficients(
        state,config,Fractions::count,charge,inverse);
    if (!co.valid || !(co.alpha_therm>0)) return {};
    // The ions contribute rho R T y and the Coulomb pressure is rho e_C/3.
    // Electron and radiation terms have no y derivative at fixed Ye.
    const double rt = Table::avo*Table::kerg*v.temperature;
    return {a.cv,a.dp_drho,a.dp_dt,v.rho*a.cv*co.alpha_therm,a.de_dy,
            v.rho*(rt+(a.de_dy-1.5*rt)/3)};
}

ARCH_INLINE ReactionDerivative composition_change(const HeatMaterial& m, double rho,
                                                  const Fractions& change)
{
    math::CompensatedSum y, binding;
    for (int k=0; k<Fractions::count; ++k) {
        const double molar = change.x[k]/timmes::Aprox13Isotopes::aion(k);
        y.add(molar);
        binding.add_product(molar,timmes::Aprox13Isotopes::binding_energy(k));
    }
    return {rho*(m.de_dy*y.value()-timmes::constants::enuc_conv*binding.value()),
            m.dp_dy*y.value()};
}

// The reaction subflow holds D,S,tau fixed. Composition can still change
// temperature and rapidity. Include that impulse in the heat law, once per
// BE trial. Spatial derivatives and relaxation belong to the RK subflow.
template<class Table>
struct ReactingHeat {
    Stellar<Table> eos;
    DiffFlux::DiffusionConfigView config;
    double seconds;

    ARCH_HEAVY_INLINE Recovery recover(SrConserved u, const Fractions& x, double Q) const
    {
        return eos.recover(u,x,Q);
    }

    ARCH_HEAVY_INLINE Recovery trial(SrConserved u, const Fractions& opening, const Fractions& x,
                                    double initial, double& Q) const
    {
        Fractions change;
        for (int k=0; k<Fractions::count; ++k) change.x[k]=x.x[k]-opening.x[k];
        Q = initial;
        for (int i=0; i<16; ++i) {
            const auto result = eos.recover(u,x,Q);
            if (!result) return result;
            const auto& v=result.point;
            const auto matter=stellar_heat(eos,v,x,config);
            HeatPoint point;
            if (!point.prepare(v,Q,matter,seconds)) return {{},Failure::transport};
            const double updated = initial+point.feedback({},composition_change(matter,v.rho,change));
            const double scale = std::abs(initial)+std::abs(Q)+point.symbol.H*point.w;
            if (std::abs(updated-Q)<=128*std::numeric_limits<double>::epsilon()*scale) return result;
            Q=updated;
        }
        return {{},Failure::iteration,16};
    }
};

} // namespace arch::srhd

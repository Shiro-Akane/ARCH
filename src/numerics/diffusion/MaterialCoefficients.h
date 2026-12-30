/** Material transport coefficients shared by the Newtonian and SR closures. */
#pragma once

#include "numerics/diffusion/DiffusionTypes.h"
#include "physics/diffusionCoe/diffusion_math.hpp"
#include "physics/eos/eos_state.h"

namespace DiffFlux
{
    ARCH_INLINE DiffusionCoefficients evaluate_diffusion_coefficients(
        const eos_state_t& state, const DiffusionConfigView& config,
        int species_count, const double* charge, const double* inverse_mass)
    {
        DiffusionCoefficients coefficients{};
        if (!(state.rho > 0.0) || !arch::math::isfinite(state.rho)
            || !(state.T > 0.0) || !arch::math::isfinite(state.T)
            || (config.use_thermal_diffusion && (!(state.cv > 0.0) || !arch::math::isfinite(state.cv)))
            || !arch::math::isfinite(config.nu_visc) || config.nu_visc < 0.0
            || !arch::math::isfinite(config.alpha_therm) || config.alpha_therm < 0.0
            || !arch::math::isfinite(config.D_spec) || config.D_spec < 0.0) {
            coefficients.valid = false;
            return coefficients;
        }
        const bool stellar = species_count > 0 && state.xne > 0.0;
        if (config.nu_visc > 0.0 || config.alpha_therm > 0.0) {
            if (stellar) {
                coefficients.valid = false;
                return coefficients;
            }
            coefficients.nu_visc = config.nu_visc;
            coefficients.alpha_therm = config.alpha_therm;
            coefficients.D_spec = config.D_spec;
            return coefficients;
        }

        if (stellar) {
            const double conductivity =
                ConductivityMath::compute_stellar_conductivity(
                    state.T, state.rho, state.pele, state.xne, state.eta,
                    state.Xi, species_count, charge, inverse_mass);
            const double cv_value = state.cv;
            if (!(cv_value > 0.0) || !arch::math::isfinite(cv_value)) {
                coefficients.valid = false;
                return coefficients;
            }
            coefficients.alpha_therm =
                (conductivity / state.rho) / cv_value;
            coefficients.valid = arch::math::isfinite(coefficients.alpha_therm)
                && coefficients.alpha_therm >= 0.0;
        } else {
            coefficients.nu_visc = config.nu_visc;
            coefficients.alpha_therm = config.alpha_therm;
            coefficients.D_spec = config.D_spec;
        }
        return coefficients;
    }

    template <typename EosType, typename SpeciesAccessor>
    ARCH_INLINE DiffusionCoefficients evaluate_diffusion_coefficients_from_eos(
        const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config, double rho, double temperature,
        const double* composition, double* charge, double* inverse_mass)
    {
        eos_state_t state{};
        state.rho = rho;
        state.T = temperature;
        state.Xi = composition;
        eos.evaluate_state(state);

        const bool needs_arrays = species.size() > 0 && state.xne > 0.0
            && !(config.nu_visc > 0.0 || config.alpha_therm > 0.0);
        if (needs_arrays) {
            for (int species_index = 0;
                 species_index < species.size(); ++species_index) {
                charge[species_index] = species.get_Z(species_index);
                inverse_mass[species_index] = 1.0 / species.get_A(species_index);
            }
        }
        return evaluate_diffusion_coefficients(
            state, config, species.size(), charge, inverse_mass);
    }
} // namespace DiffFlux

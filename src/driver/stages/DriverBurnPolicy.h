/**
 * @file DriverBurnPolicy.h
 * @brief Shared single-cell burn preparation, energy handoff and limiter semantics.
 *
 * CPU iteration and CUDA launch/storage are consumers, not alternative physics.
 * Preparation and checked commit surround the selected ODE integration; this
 * header deliberately imports neither runtime parsing nor a host Grid.
 * Workflow:
 * 1. Receive the current stage time, state and physical policies.
 * 2. Apply a configured split physical stage.
 * 3. Publish accepted changes to the scheduler ledger.
 */
#pragma once

#include "core/MathClassification.h"
#include <algorithm>
#include <cmath>

#include "driver/schedule/ReductionSpec.h"
#include "data/GlobalDefs.h"
#include "data/FluidState.h"
#include "numerics/state/StateAdmissibility.h"

namespace DriverBurn
{
inline constexpr double INACTIVE_LIMITER_CANDIDATE = 1.0e99;
inline constexpr int BURN_LIMITER_COMPONENT = 3;

ARCH_INLINE double combine_burn_minimum(double minimum, double candidate)
{
    const auto spec = arch::reduction::minimum_spec(
        INACTIVE_LIMITER_CANDIDATE);
    auto state = arch::reduction::begin_reduction(spec);
    arch::reduction::combine_candidate(
        spec, state, {minimum, {}, true});
    amr::CellLogicalKey candidate_key{};
    candidate_key.component = 1;
    arch::reduction::combine_candidate(
        spec, state, {candidate, candidate_key, true});
    return arch::reduction::finalize_reduction(spec, state).value;
}

enum class BurnCellDisposition : unsigned char
{
    BurnDisabled,
    Ready,
    BelowDensity,
    BelowTemperature,
    InvalidComposition,
    SolverFailed,
    ShockSuppressed
};

inline constexpr double SHOCK_BURN_PRESSURE_JUMP_THRESHOLD = 1.0 / 3.0;

struct ShockAxisStencilSample
{
    double velocity_minus = 0.0;
    double velocity_center = 0.0;
    double velocity_plus = 0.0;
    double pressure_minus = 0.0;
    double pressure_plus = 0.0;
    double area_minus = 0.0;
    double area_plus = 0.0;
    bool valid = false;
};

ARCH_HOST_DEVICE ARCH_INLINE double normal_velocity_component(
    const FluidVector& fluid, int axis)
{
    const double moment = axis == 0 ? fluid.mom_u
        : axis == 1 ? fluid.mom_v : fluid.mom_w;
    return moment / fluid.rho;
}

/** Detect a compressive numerical shock transition zone:
 * 1. Finite-volume velocity compression: sum_d [A_{d,+}*(v_{d,c}+v_{d,+})/2 - A_{d,-}*(v_{d,c}+v_{d,-})/2] < 0
 * 2. Multidimensional relative pressure jump: max_d |P_{d,+} - P_{d,-}| / min(P_{d,+}, P_{d,-}) > 1/3
 */
ARCH_HOST_DEVICE ARCH_INLINE bool is_shock_burning_suppressed(
    int dim, double cell_volume, const ShockAxisStencilSample* axes)
{
    if (dim < 1 || dim > 3 || !arch::math::isfinite(cell_volume)
        || !(cell_volume > 0.0) || axes == nullptr) {
        return false;
    }
    double volume_divergence = 0.0;
    double max_pressure_jump = 0.0;
    for (int axis = 0; axis < dim; ++axis) {
        const auto& s = axes[axis];
        if (!s.valid
            || !arch::math::isfinite(s.velocity_minus)
            || !arch::math::isfinite(s.velocity_center)
            || !arch::math::isfinite(s.velocity_plus)
            || !arch::math::isfinite(s.pressure_minus) || !(s.pressure_minus > 0.0)
            || !arch::math::isfinite(s.pressure_plus) || !(s.pressure_plus > 0.0)
            || !arch::math::isfinite(s.area_minus) || !(s.area_minus >= 0.0)
            || !arch::math::isfinite(s.area_plus) || !(s.area_plus >= 0.0)) {
            return false;
        }
        const double flux_plus = s.area_plus * 0.5 * (s.velocity_center + s.velocity_plus);
        const double flux_minus = s.area_minus * 0.5 * (s.velocity_center + s.velocity_minus);
        volume_divergence += (flux_plus - flux_minus);
        const double p_min = s.pressure_minus < s.pressure_plus
            ? s.pressure_minus : s.pressure_plus;
        const double jump = std::abs(s.pressure_plus - s.pressure_minus) / p_min;
        if (jump > max_pressure_jump) max_pressure_jump = jump;
    }
    return arch::math::isfinite(volume_divergence)
        && arch::math::isfinite(max_pressure_jump)
        && volume_divergence < 0.0
        && max_pressure_jump > SHOCK_BURN_PRESSURE_JUMP_THRESHOLD;
}

template <typename LoadFluid, typename LoadSpecies, typename EosPolicy, typename FaceAreaFn>
ARCH_HOST_DEVICE ARCH_INLINE bool evaluate_cell_shock_suppression(
    int dim, int n_spec, int center_index, const int* axis_strides,
    double cell_volume, LoadFluid&& load_fluid, LoadSpecies&& load_species,
    double* species_scratch, const EosPolicy& eos, FaceAreaFn&& face_area)
{
    const auto& trial_eos = arch::state::candidate_eos(eos);
    if constexpr (!requires {
        trial_eos.get_pressure(FluidVector{}, static_cast<const double*>(nullptr));
    }) {
        (void)dim;
        (void)n_spec;
        (void)center_index;
        (void)axis_strides;
        (void)cell_volume;
        (void)load_fluid;
        (void)load_species;
        (void)species_scratch;
        (void)face_area;
        return false;
    } else {
        const FluidVector center = load_fluid(center_index);
        if (arch::state::recover(center).status != arch::state::Status::valid)
            return false;
        ShockAxisStencilSample axes[3]{};
        for (int axis = 0; axis < dim; ++axis) {
            const int stride = axis_strides[axis];
            const int minus_index = center_index - stride;
            const int plus_index = center_index + stride;
            const FluidVector fluid_minus = load_fluid(minus_index);
            const FluidVector fluid_plus = load_fluid(plus_index);
            if (arch::state::recover(fluid_minus).status != arch::state::Status::valid
                || arch::state::recover(fluid_plus).status != arch::state::Status::valid) {
                return false;
            }
            const double* xi_minus = nullptr;
            if (n_spec > 0) {
                load_species(minus_index, species_scratch);
                if (arch::state::validate_composition(species_scratch, n_spec, 1)
                    != arch::state::Status::valid) {
                    return false;
                }
                xi_minus = species_scratch;
            }
            const double p_minus = trial_eos.get_pressure(fluid_minus, xi_minus);
            const double* xi_plus = nullptr;
            if (n_spec > 0) {
                load_species(plus_index, species_scratch);
                if (arch::state::validate_composition(species_scratch, n_spec, 1)
                    != arch::state::Status::valid) {
                    return false;
                }
                xi_plus = species_scratch;
            }
            const double p_plus = trial_eos.get_pressure(fluid_plus, xi_plus);
            ShockAxisStencilSample sample{};
            sample.velocity_minus = normal_velocity_component(fluid_minus, axis);
            sample.velocity_center = normal_velocity_component(center, axis);
            sample.velocity_plus = normal_velocity_component(fluid_plus, axis);
            sample.pressure_minus = p_minus;
            sample.pressure_plus = p_plus;
            sample.area_minus = face_area(axis, false);
            sample.area_plus = face_area(axis, true);
            sample.valid = true;
            axes[axis] = sample;
        }
        return is_shock_burning_suppressed(dim, cell_volume, axes);
    }
}

struct BurnCellPreparation
{
    BurnCellDisposition disposition = BurnCellDisposition::InvalidComposition;
    double kinetic_energy = 0.0;
    double internal_energy = 0.0;
    double composition_sum = 0.0;
    double composition_min = 0.0;
    double composition_max = 0.0;
};

struct BurnEnergyHandoff
{
    double new_internal_energy = 0.0;
    double total_energy = 0.0;
    double enuc_rate = 0.0;
    double limiter_candidate = INACTIVE_LIMITER_CANDIDATE;
    bool valid = false;
};

template <typename EosPolicy>
ARCH_INLINE double recover_burn_temperature(
    double rho, double internal_energy, const double* composition,
    const EosPolicy& eos)
{
    return eos.get_temperature(rho, internal_energy, composition);
}

template <typename EosPolicy>
ARCH_INLINE double recover_burn_internal_energy(
    double rho, double temperature, const double* composition,
    const EosPolicy& eos)
{
    return eos.get_eint_from_T(rho, temperature, composition);
}

ARCH_INLINE BurnCellDisposition check_burn_density(
    const FluidVector& fluid, const BurnConfigView& burn_cfg)
{
    if (arch::state::recover(fluid).status != arch::state::Status::valid)
        return BurnCellDisposition::SolverFailed;
    return fluid.rho < burn_cfg.nuclearDensMin
        ? BurnCellDisposition::BelowDensity
        : BurnCellDisposition::Ready;
}

/** Prepare one post-density-gate, already-packed ODE state. */
template <typename EosPolicy>
ARCH_INLINE BurnCellPreparation prepare_burn_cell(
    const FluidVector& fluid, double* ode_state, int n_spec,
    const EosPolicy& eos, const BurnConfigView& burn_cfg)
{
    BurnCellPreparation prepared{};
    const double rho = fluid.rho;

    double composition_sum = 0.0;
    double composition_min = ode_state[0];
    double composition_max = ode_state[0];
    bool composition_is_finite = true;
    bool composition_has_negative = false;
    for (int k = 0; k < n_spec; ++k)
    {
        const double xk = ode_state[k];
        composition_is_finite = composition_is_finite && arch::math::isfinite(xk);
        composition_has_negative = composition_has_negative
            || xk < -64.0 * std::numeric_limits<double>::epsilon();
        composition_sum += xk;
        composition_min = std::min(composition_min, xk);
        composition_max = std::max(composition_max, xk);
    }
    prepared.composition_sum = composition_sum;
    prepared.composition_min = composition_min;
    prepared.composition_max = composition_max;

    // Retained preparation gate: sum(X) may differ from unity by at most 1e-6
    // before normalization. The -64*epsilon check above admits only the existing
    // tiny negative roundoff band. Neither value is a final mass/charge/energy
    // conservation tolerance or permission to fill missing configuration keys.
    const bool composition_is_valid = composition_is_finite
        && !composition_has_negative && arch::math::isfinite(composition_sum)
        && composition_sum > 0.0
        && std::abs(composition_sum - 1.0) <= 1.0e-6;
    if (!composition_is_valid)
    {
        prepared.disposition = BurnCellDisposition::InvalidComposition;
        return prepared;
    }

    const auto kinematics = arch::state::recover(fluid);
    if (kinematics.status != arch::state::Status::valid) {
        prepared.disposition = BurnCellDisposition::SolverFailed;
        return prepared;
    }
    prepared.kinetic_energy = kinematics.kinetic;
    prepared.internal_energy = kinematics.internal;
    const double temperature = recover_burn_temperature(
        rho, prepared.internal_energy, ode_state, eos);
    if (!arch::math::isfinite(temperature) || !(temperature > 0.0)) {
        prepared.disposition = BurnCellDisposition::SolverFailed;
        return prepared;
    }
    if (temperature < burn_cfg.nuclearTempMin)
    {
        prepared.disposition = BurnCellDisposition::BelowTemperature;
        return prepared;
    }
    ode_state[n_spec] = temperature;
    prepared.disposition = BurnCellDisposition::Ready;
    return prepared;
}

/** Commit the accepted source integral while checking the final EOS state.
 * Never infer a small heat release by subtracting two large EOS energies.
 */
template <typename EosPolicy>
ARCH_INLINE BurnEnergyHandoff compute_burn_energy_handoff(
    const FluidVector& fluid, const double* ode_state, int n_spec,
    double old_internal_energy, double kinetic_energy, double burn_dt,
    const EosPolicy& eos, const BurnConfigView& burn_cfg, double energy_change)
{
    BurnEnergyHandoff handoff{};
    const double solved_internal_energy = recover_burn_internal_energy(
        fluid.rho, ode_state[n_spec], ode_state, eos);
    const double new_internal_energy = old_internal_energy + energy_change;
    handoff.new_internal_energy = new_internal_energy;
    handoff.total_energy = fluid.rho * new_internal_energy + kinetic_energy;
    handoff.valid = arch::math::isfinite(solved_internal_energy) && solved_internal_energy > 0.0
        && arch::math::isfinite(fluid.rho) && fluid.rho > 0.0
        && arch::math::isfinite(energy_change) && arch::math::isfinite(new_internal_energy)
        && new_internal_energy > 0.0 && arch::math::isfinite(handoff.total_energy);
    if (!handoff.valid) return handoff;
    if (burn_dt > 0.0)
        handoff.enuc_rate = energy_change / burn_dt;

    if (burn_cfg.enucDtFactor > 0.0 && burn_dt > 0.0 && energy_change != 0.0) {
        // Compare the fractional change against the symmetric positive lower
        // internal-energy bound so strong exothermic releases cannot saturate.
        const double reference_internal_energy = (old_internal_energy > 0.0)
            ? std::min(old_internal_energy, new_internal_energy)
            : new_internal_energy;
        const double fractional_change = std::abs(energy_change) / reference_internal_energy;
        if (fractional_change > 0.0) {
            const double candidate = (burn_cfg.enucDtFactor / fractional_change) * burn_dt;
            handoff.limiter_candidate = candidate < INACTIVE_LIMITER_CANDIDATE ? candidate : INACTIVE_LIMITER_CANDIDATE;
        }
    }
    handoff.valid = arch::math::isfinite(handoff.enuc_rate)
        && arch::math::isfinite(handoff.limiter_candidate) && handoff.limiter_candidate >= 0.0;
    return handoff;
}

ARCH_INLINE void commit_burn_energy(
    FluidVector& fluid, const BurnEnergyHandoff& handoff)
{
    fluid.eng = handoff.total_energy;
}
} // namespace DriverBurn

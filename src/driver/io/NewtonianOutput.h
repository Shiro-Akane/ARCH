/**
 * @file NewtonianOutput.h
 * @brief Bind one selected EOS to the Newtonian output and validation callbacks.
 *
 * DriverIO borrows the EOS and the two run records for the complete run.
 * The serializer does not instantiate an EOS, solver or backend policy.
 */
#pragma once

#include <cmath>
#include <limits>

#include "driver/io/DriverIO.h"
#include "numerics/state/NewtonianState.h"
#include "numerics/state/StateAdmissibility.h"

namespace arch::driver {

template<class EosPolicy>
DriverIO make_newtonian_output(state::NewtonianState, DriverRuntime& runtime,
                               SimulationController& ctrl,
                               const io::CheckpointProvenance& provenance,
                               const io::PlotSourceIdentity& identity, EosPolicy& eos)
{
    const auto p_func = [](const FluidVector& U, const double* Xi, const void* context) -> double {
        return static_cast<const EosPolicy*>(context)->get_pressure(U, Xi);
    };
    const auto t_func = [](const FluidVector& U, const double* Xi, const void* context) -> double {
        return static_cast<const EosPolicy*>(context)->get_temperature(
            U.rho, arch::state::recover(U).internal, Xi);
    };
    const auto gamma1_func = [](const FluidVector& U, const double* Xi, const void* context) -> double {
        if (U.rho <= 0.0) return std::numeric_limits<double>::quiet_NaN();
        const EosPolicy* active_eos = static_cast<const EosPolicy*>(context);
        const double pressure = active_eos->get_pressure(U, Xi);
        const double sound_speed = active_eos->get_sound_speed(U, pressure, Xi);
        if (!std::isfinite(pressure) || pressure <= 0.0 || !std::isfinite(sound_speed) || sound_speed <= 0.0) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return U.rho * sound_speed * sound_speed / pressure;
    };
    return DriverIO(runtime, ctrl, provenance, identity, p_func, t_func, gamma1_func, &eos);
}

} // namespace arch::driver

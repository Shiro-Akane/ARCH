/**
 * @file DispatchHydro.cpp
 * @brief Unified Host Hydro/EOS/Flux policy dispatcher for Euler, SSPRK2 and SSPRK3.
 *
 * Workflow:
 * 1. Resolve the selected Host Hydro integrator callback (Euler, SSPRK2, SSPRK3).
 * 2. Dispatch EOS, erase the BurnerPolicy via BurnerHandle<EosPolicy> and bind Gravity.
 * 3. Instantiate the EOS x Flux x run_simulation matrix once across all time integrators.
 */

#include <stdexcept>
#include <string_view>
#include <type_traits>

#include "driver/dispatch/bindings/DispatchImpl.h"
#include "io/chk/CheckpointCompatibility.h"
#include "numerics/burnsolver/BurnDispatch.h"
#include "numerics/burnsolver/BurnerHandle.h"
#include "numerics/integrator/HostHydroIntegrator.h"
#include "physics/eos/eosdispatch.h"
#include "physics/gravity/GravityDispatch.h"

namespace {

DispatchImpl::HostIntegratorBinding resolve_host_integrator(
    arch::dispatch::TimeIntegratorId integrator_id)
{
    using arch::dispatch::TimeIntegratorId;
    switch (integrator_id) {
    case TimeIntegratorId::Euler:
        return {&SolverEuler::solve<BCHandler>, "Euler (1st Order)", "Euler/RK1"};
    case TimeIntegratorId::Rk2:
        return {&SolverRK2::solve<BCHandler>, "SSPRK2", "SSPRK2"};
    case TimeIntegratorId::Rk3:
        return {&SolverRK3::solve<BCHandler>, "SSPRK3", "SSPRK3"};
    }
    throw std::logic_error("resolved time integrator has no Host Hydro binding");
}

} // namespace

void DispatchHydro(
    amr::AMRControl& amr_ctrl,
    const arch::config::RuntimeConfiguration& runtime,
    const RunState& run_state,
    const arch::dispatch::ExecutionPreflight& preflight,
    arch::dispatch::StartupOrder& startup_order,
    const arch::boundary::UserBoundarySelection& boundary_selection)
{
    const auto& plan = preflight.plan;
    const auto& requirements = preflight.requirements;
    const auto& config = runtime.config();
    const auto& specs = runtime.species();
    const auto integrator = resolve_host_integrator(plan.time_integrator);

    EOSDispatcher::dispatch_eos(
        plan.eos, config, specs,
        [&](auto&& eos, std::string_view loaded_table_sha256) {
            io::require_loaded_eos_table_compatible(
                run_state.verified_eos_table_sha256, loaded_table_sha256);
            const auto checkpoint_provenance = io::make_checkpoint_provenance(
                config, specs, plan.eos, requirements.burn,
                arch::dispatch::canonical_policy_name<
                    arch::dispatch::NetworkPolicies>(plan.network),
                requirements.use_nse, loaded_table_sha256,
                boundary_selection.callbacks);
            // Erase the burner policy after EOS resolution. Flux dispatch then sees
            // one BurnerHandle<EosPolicy> type instead of every ODE/network/linear-
            // solver combination, which bounds template-instantiation memory.
            using EosType = std::remove_cvref_t<decltype(eos)>;
            auto burn_handle = BurnDispatcher::make_host_handle<EosType>(
                config, plan, preflight.backend);

            auto grav_handle = Physical::Gravity::make_gravity(
                config, requirements.gravity, &boundary_selection);
            std::cout << "[Dispatch] Strategy: " << integrator.strategy_banner
                      << " + " << config.numerics.solver_name << " + "
                      << config.numerics.reconstruction << " ("
                      << config.numerics.limiter << ")" << std::endl;

            DispatchImpl::launch_resolved_hydro_run(
                integrator, amr_ctrl, eos, grav_handle.get(), burn_handle,
                runtime, run_state, checkpoint_provenance, preflight,
                startup_order, boundary_selection.callbacks);
        });
}

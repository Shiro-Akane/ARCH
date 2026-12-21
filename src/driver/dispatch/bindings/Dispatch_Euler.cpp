/**
 * @file Dispatch_Euler.cpp
 * @brief Dispatcher component for the Forward Euler time integrator.
 *
 * Workflow:
 * 1. Acts as a standalone translation unit specifically for the Euler scheme.
 * 2. Resolves EOS, Gravity, then erases the BurnerPolicy via BurnerHandle<EosPolicy>.
 * 3. Only Euler instantiations are in this TU; RK2/RK3 are in separate TUs.
 *
 * BurnerHandle erases the burner policy before flux dispatch. This prevents the
 * ODE/network/linear-solver matrix from multiplying every flux instantiation.
 */

#include <string_view>

#include "driver/dispatch/bindings/DispatchImpl.h"

// Integrator isolated in this translation unit.
#include "numerics/integrator/TimeIntegratorEuler.h"  // Isolate Euler instantiations in this unit.

// Runtime physics dispatch.
#include "numerics/burnsolver/BurnDispatch.h" // Provides the host burn factory.
#include "numerics/burnsolver/BurnerHandle.h"
#include "io/chk/CheckpointCompatibility.h"
#include "physics/eos/eosdispatch.h"
#include "physics/gravity/GravityDispatch.h"

void Dispatch_Euler(
    amr::AMRControl &amr_ctrl, const arch::config::RuntimeConfiguration &runtime,
    const RunState &run_state,
    const arch::dispatch::ExecutionPreflight& preflight,
    arch::dispatch::StartupOrder& startup_order,
    const arch::boundary::UserBoundarySelection& boundary_selection)
{
    const auto& plan = preflight.plan;
    const auto& requirements = preflight.requirements;
    const auto& config = runtime.config();
    const auto& specs = runtime.species();
    EOSDispatcher::dispatch_eos(
        plan.eos, config, specs,
        [&](auto &&eos, std::string_view loaded_table_sha256) {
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
        // solver combination, which controls template-instantiation memory.
        using EosType = std::remove_cvref_t<decltype(eos)>;
        auto burn_handle = BurnDispatcher::make_host_handle<EosType>(
            config, plan, preflight.backend);

        auto grav_handle = Physical::Gravity::make_gravity(
            config, requirements.gravity, &boundary_selection);
        std::cout << "[Dispatch] Strategy: Euler/RK1 + "
                  << config.numerics.solver_name << " + "
                  << config.numerics.reconstruction
                  << " (" << config.numerics.limiter << ")" << std::endl;

        DispatchImpl::launch_resolved_run<SolverEuler>(
            amr_ctrl, eos, grav_handle.get(), burn_handle, runtime,
            run_state, checkpoint_provenance, preflight, startup_order,
            boundary_selection.callbacks);
    });
}

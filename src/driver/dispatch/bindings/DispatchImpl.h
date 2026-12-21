/**
 * @file DispatchImpl.h
 * @brief Bind registered numerical policies to a typed simulation driver.
 *
 * Each integrator translation unit supplies its selected time integrator.
 * Registry visitors bind reconstruction and flux types to that driver while
 * erased EOS, gravity and burn interfaces retain their own shared authorities.
 * Workflow:
 * 1. Read resolved names and selected execution backend.
 * 2. Instantiate the matching compile-time hydro and physics policies.
 * 3. Hand one fully bound solver to the Driver runtime.
 */

#pragma once

#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

// Core runtime types.
#include "core/config/RuntimeParams.h"
#include "data/FluidState.h"
#include "grid/Grid.h"
#include "numerics/curvilinear/GridMetrics.h"

// Flux and reconstruction policies.
#include "numerics/flux/FluxHLL.h"
#include "numerics/flux/FluxHLLC.h"
#include "numerics/flux/FluxRoe.h"
#include "numerics/flux/FluxSW.h"
#include "numerics/flux/FluxVL.h"
#include "numerics/reconstruction/Limiters.h"
#include "numerics/reconstruction/Reconstruction.h"

// DispatchHydro.cpp resolves the runtime time-integrator function pointer and
// instantiates the EOS x Flux policy matrix once rather than once per RK order.

// Driver and erased policy interfaces.
#include "numerics/burnsolver/BurnerHandle.h"
#include "numerics/integrator/HydroSolverImpl.h"
#include "physics/gravity/IGravityPolicy.h"
#include "driver/Driver.h"
#include "driver/dispatch/capability/BackendCapabilities.h"
#include "driver/dispatch/PolicyDescriptor.h"

namespace DispatchImpl {

template <class Binding>
struct CpuLimiterType;

template <> struct CpuLimiterType<arch::dispatch::CpuMinModBinding> { using type = MinMod; };
template <> struct CpuLimiterType<arch::dispatch::CpuMcBinding> { using type = McLimiter; };
template <> struct CpuLimiterType<arch::dispatch::CpuSuperBeeBinding> { using type = SuperBee; };
template <> struct CpuLimiterType<arch::dispatch::CpuVanLeerLimiterBinding> { using type = VanLeer; };

template <class Binding>
struct CpuReconstructionType;

template <> struct CpuReconstructionType<arch::dispatch::CpuPcmBinding> { using type = PCMReconstruction; };
template <> struct CpuReconstructionType<arch::dispatch::CpuPpmBinding> { using type = PPMReconstruction; };

template <class Binding, class Reconstruction>
struct CpuFluxType;

template <class Reconstruction>
struct CpuFluxType<arch::dispatch::CpuVlBinding, Reconstruction> { using type = FluxVL<Reconstruction>; };
template <class Reconstruction>
struct CpuFluxType<arch::dispatch::CpuSwBinding, Reconstruction> { using type = FluxSW<Reconstruction>; };
template <class Reconstruction>
struct CpuFluxType<arch::dispatch::CpuRoeBinding, Reconstruction> { using type = FluxRoe<Reconstruction>; };
template <class Reconstruction>
struct CpuFluxType<arch::dispatch::CpuHllBinding, Reconstruction> { using type = FluxHLL<Reconstruction>; };
template <class Reconstruction>
struct CpuFluxType<arch::dispatch::CpuHllcBinding, Reconstruction> { using type = FluxHLLC<Reconstruction>; };

template <class Function>
bool visit_hydro_cpu_route(
    const arch::dispatch::ResolvedExecutionPlan& plan, Function&& function)
{
    using namespace arch::dispatch;
    bool invoked = false;
    const bool flux_found = visit_policy<FluxPolicies>(plan.flux, [&]<class FluxRegistration> {
        using FluxBinding = typename PolicyRegistration<FluxRegistration>::CpuBinding;
        const bool reconstruction_found = visit_policy<ReconstructionPolicies>(
            plan.reconstruction, [&]<class ReconstructionRegistration> {
                using ReconstructionBinding =
                    typename PolicyRegistration<ReconstructionRegistration>::CpuBinding;
                if constexpr (std::is_same_v<ReconstructionBinding, CpuMusclBinding>) {
                    visit_policy<LimiterPolicies>(plan.limiter, [&]<class LimiterRegistration> {
                        using LimiterBinding =
                            typename PolicyRegistration<LimiterRegistration>::CpuBinding;
                        using Limiter = typename CpuLimiterType<LimiterBinding>::type;
                        using Reconstruction = MusclReconstruction<Limiter>;
                        using Flux = typename CpuFluxType<FluxBinding, Reconstruction>::type;
                        function.template operator()<Flux, Reconstruction>();
                        invoked = true;
                    });
                } else {
                    using Reconstruction =
                        typename CpuReconstructionType<ReconstructionBinding>::type;
                    using Flux = typename CpuFluxType<FluxBinding, Reconstruction>::type;
                    function.template operator()<Flux, Reconstruction>();
                    invoked = true;
                }
            });
        invoked = invoked && reconstruction_found;
    });
    return flux_found && invoked;
}

struct HostIntegratorBinding
{
    arch::driver::IntegratorSolve solve = nullptr;
    std::string_view solver_label;
    std::string_view strategy_banner;
};

// Execute a fully assembled route with a resolved integrator entry point.
template <typename FluxSchemePolicy, typename EosPolicy>
void launch_selected_run(
    const HostIntegratorBinding& integrator,
    amr::AMRControl& amr_ctrl, const EosPolicy& eos,
    const Physical::Gravity::IGravityPolicy* gravity,
    const BurnerHandle<EosPolicy>& burn,
    const arch::config::RuntimeConfiguration& runtime,
    const RunState& run_state,
    const arch::dispatch::ExecutionPreflight& preflight,
    arch::dispatch::StartupOrder& startup_order,
    const io::CheckpointProvenance& checkpoint_provenance,
    const arch::boundary::ResolvedUserBoundaries& user_boundaries = {})
{
    // Bind the selected shared EOS and flux policies; Runtime owns the checked Grid.
    Numerics::HydroSolverImpl<EosPolicy, FluxSchemePolicy> hydro_solver(eos);

    std::string integrator_name =
        std::string(integrator.solver_label) + " + " + FluxSchemePolicy::name();

    // Pass the integrator entry point and the same context to the shared driver.
    run_simulation<EosPolicy>(amr_ctrl, eos, gravity, burn, &hydro_solver,
                              integrator.solve,
                              integrator_name, runtime, run_state,
                              checkpoint_provenance, preflight, startup_order,
                              user_boundaries);
}

// Execute a fully assembled route with its required resolved context.
template <typename TimeIntegrator, typename FluxSchemePolicy, typename EosPolicy>
void launch_run(amr::AMRControl &amr_ctrl, const EosPolicy &eos,
                const Physical::Gravity::IGravityPolicy* gravity,
                const BurnerHandle<EosPolicy> &burn,
                const arch::config::RuntimeConfiguration &runtime,
                const RunState &run_state,
                const arch::dispatch::ExecutionPreflight& preflight,
                arch::dispatch::StartupOrder& startup_order,
                const io::CheckpointProvenance& checkpoint_provenance,
                const arch::boundary::ResolvedUserBoundaries& user_boundaries = {})
{
    const std::string solver_label = TimeIntegrator::name();
    const HostIntegratorBinding integrator{
        &TimeIntegrator::template solve<BCHandler>, solver_label, solver_label};
    launch_selected_run<FluxSchemePolicy>(
        integrator, amr_ctrl, eos, gravity, burn, runtime, run_state,
        preflight, startup_order, checkpoint_provenance, user_boundaries);
}

template <typename EosPolicy>
void launch_resolved_hydro_run(
    const HostIntegratorBinding& integrator,
    amr::AMRControl& amr_ctrl, const EosPolicy& eos,
    const Physical::Gravity::IGravityPolicy* gravity,
    const BurnerHandle<EosPolicy>& burn, const arch::config::RuntimeConfiguration& runtime,
    const RunState& run_state,
    const io::CheckpointProvenance& checkpoint_provenance,
    const arch::dispatch::ExecutionPreflight& preflight,
    arch::dispatch::StartupOrder& startup_order,
    const arch::boundary::ResolvedUserBoundaries& user_boundaries = {})
{
    const bool launched = visit_hydro_cpu_route(
        preflight.plan, [&]<typename Flux, typename Reconstruction>() {
            (void)sizeof(Reconstruction);
            launch_selected_run<Flux>(
                integrator, amr_ctrl, eos, gravity, burn, runtime, run_state,
                preflight, startup_order, checkpoint_provenance,
                user_boundaries);
        });
    if (!launched)
        throw std::logic_error("resolved Hydro route has no CPU binding");
}

template <typename TimeIntegrator, typename EosPolicy>
void launch_resolved_run(
    amr::AMRControl& amr_ctrl, const EosPolicy& eos,
    const Physical::Gravity::IGravityPolicy* gravity,
    const BurnerHandle<EosPolicy>& burn, const arch::config::RuntimeConfiguration& runtime,
    const RunState& run_state,
    const io::CheckpointProvenance& checkpoint_provenance,
    const arch::dispatch::ExecutionPreflight& preflight,
    arch::dispatch::StartupOrder& startup_order,
    const arch::boundary::ResolvedUserBoundaries& user_boundaries = {})
{
    const std::string solver_label = TimeIntegrator::name();
    const HostIntegratorBinding integrator{
        &TimeIntegrator::template solve<BCHandler>, solver_label, solver_label};
    launch_resolved_hydro_run(
        integrator, amr_ctrl, eos, gravity, burn, runtime, run_state,
        checkpoint_provenance, preflight, startup_order, user_boundaries);
}

} // namespace DispatchImpl

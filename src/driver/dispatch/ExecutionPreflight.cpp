/**
 * @file ExecutionPreflight.cpp
 * @brief Resolve the same prepared execution request for Run checks and Dispatch.
 */
#include "driver/dispatch/ExecutionPreflight.h"

#include "core/config/ConfigValidation.h"
#include "core/policy/HydroCase.h"
#include "interface/ProblemGenerator.h"
#include "physics/boundary/UserBoundary.h"
#include "physics/eos/eosdispatch.h"

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

#ifndef ARCH_CUDA_BUILD_ENABLED
#define ARCH_CUDA_BUILD_ENABLED 0
#endif

namespace arch::dispatch {
boundary::ResolvedUserBoundaries ResolveEvolutionBoundaries(
    const ProblemGenerator& problem, const SimConfig& config)
{
    arch::config::ValidateHydroModel(config.physics.hydro_model);
    if (config.physics.hydro_model == HydroModelId::Srhd) {
        if (!ascii_iequals(config.physics.gravity.type, "none"))
            throw std::invalid_argument("Case '" + problem.RegisteredName() +
                "' cannot use Newtonian gravity with SRHD. Select gravity_type=none "
                "only for a gravity-free case. Self-gravitating cases require hydro_model=newtonian.");
        const auto& diff = config.physics.diffusion;
        if (diff.use_diffusion) {
            if (diff.use_viscous_diffusion || diff.use_species_diffusion || !diff.use_thermal_diffusion)
                throw std::invalid_argument("SRHD supports longitudinal heat conduction only. Set "
                    "use_thermal_diff=true, use_species_diff=false and use_viscous_diff=false, "
                    "or keep hydro_model=newtonian for species or viscous transport.");
            if (!(diff.sr_heat_relaxation_time>0) || !std::isfinite(diff.sr_heat_relaxation_time))
                throw std::invalid_argument("Set sr_heat_relaxation_time to a positive proper time in seconds for SRHD conduction.");
            if (!config.physics.burn.use_burn && !(diff.alpha_therm>0))
                throw std::invalid_argument("SRHD ideal-gas conduction requires alpha_therm > 0 in cm^2/s.");
        }
        const auto& burn = config.physics.burn;
        const auto profile = hydro_case(problem.RegisteredName());
        if (!supports_srhd(profile))
            throw std::invalid_argument("Case '" + problem.RegisteredName()
                + "' has no SRHD initial-state contract. Select SrWave, BurnGradient, BurnOneZone or a compatible Newtonian build.");
        if ((profile == HydroCase::Burn) != burn.use_burn)
            throw std::invalid_argument("Use SrWave without burning, or BurnOneZone or BurnGradient with burning.");
        if (burn.use_burn && (burn.use_nse || burn.use_shock_burn_limiter))
            throw std::invalid_argument("SRHD aprox13 requires use_nse=false and use_shock_burn_limiter=false. "
                                        "NSE projection and shock suppression have no relativistic closure.");
        if (config.numerics.hll_roe_wave_speed)
            throw std::invalid_argument("SRHD requires hll_wave_speed=davis for relativistic HLLE signal bounds.");
        if (!burn.use_burn && !(config.physics.gamma > 1 && config.physics.gamma <= 2))
            throw std::invalid_argument("SRHD requires 1 < gamma <= 2 for its ideal gas.");
        if (config.amr.refine_on_vorticity || config.amr.refine_on_div_v
            || config.amr.refine_on_entropy || config.amr.refine_on_jeans)
            throw std::invalid_argument("SRHD cannot refine on VORT, DIVV, ENTR or JENS. Review refine_var.");
        if (config.io.vars.vort || config.io.vars.divv || config.io.vars.entr || config.io.vars.jens)
            throw std::invalid_argument("SRHD cannot publish VORT, DIVV, ENTR or JENS. Review plt_variables.");
        const auto left = parse_boundary(config.grid.x1l_boundary_type);
        const auto right = parse_boundary(config.grid.x1r_boundary_type);
        if ((left.value == BoundaryFeature::Periodic) != (right.value == BoundaryFeature::Periodic))
            throw std::invalid_argument("SRHD periodic boundaries must be selected on both x1 faces.");
    }
    auto callbacks = boundary::ResolveCaseBoundaries(
        problem.RegisteredName(), problem.SourceFile(), config);
    if (callbacks.physical || callbacks.gravity)
        callbacks.identity += ";case-sha=" + problem.SourceSha256();
    return callbacks;
}

void ReportNseSelection(const SimConfig& effective, const ResolvedExecutionPlan& plan)
{
    const auto& burn = effective.physics.burn;
    if (!burn.nse_auto || !burn.use_burn) return;
    std::cout << "[Dispatch] use_nse=auto resolved to "
              << (burn.use_nse ? "enabled" : "disabled")
              << " (" << network_nse_reason(plan.network) << ")"
              << "; thresholds T>" << burn.nseTempThreshold
              << " K, rho>" << burn.nseDensThreshold
              << " g/cm^3." << std::endl;
}

ExecutionPreflight ResolveExecutionPreflight(
    SimConfig& effective, const SpeciesManager& specs, StartupOrder& startup_order)
{
    arch::config::ValidateHydroModel(effective.physics.hydro_model);
    const auto requested_backend = parse_compute_backend(
        effective.execution.compute_backend);
    if (!requested_backend.ok)
        throw std::runtime_error(std::string(requested_backend.error));

    std::optional<TabularSourceInfo> tabular_source;
    const auto parsed_plan = resolve_execution_plan(
        effective, [&] {
            tabular_source = inspect_tabular_source(EOSDispatcher::table_path(effective, "Tabular"));
            return tabular_source->rank;
        }, specs.count());
    if (!parsed_plan.ok)
        throw std::runtime_error(std::string(parsed_plan.error));
    const bool needs_composition_gamma =
        flux_requires_composition_gamma(parsed_plan.value.flux);
    const bool provides_composition_gamma =
        eos_provides_composition_gamma(parsed_plan.value.eos);
    const bool needs_electron_chemical_potential =
        effective.physics.burn.use_burn
        && network_requires_electron_chemical_potential(parsed_plan.value.network);
    const bool provides_electron_chemical_potential =
        eos_provides_electron_chemical_potential(parsed_plan.value.eos);
    if (tabular_source) {
        EOSDispatcher::validate_coupling(
            effective, *tabular_source,
            needs_composition_gamma && !provides_composition_gamma,
            needs_electron_chemical_potential && !provides_electron_chemical_potential);
    }
    if (needs_composition_gamma && !provides_composition_gamma) {
        throw std::invalid_argument(
            "Steger-Warming requires a composition-only gamma; select HLL, HLLC, Roe or VL for "
            + std::string(canonical_policy_name<EosPolicies>(parsed_plan.value.eos))
            + " EOS.");
    }
    if (needs_electron_chemical_potential && !provides_electron_chemical_potential) {
        throw std::invalid_argument(
            "Reaction network '"
            + std::string(canonical_policy_name<NetworkPolicies>(parsed_plan.value.network))
            + "' requires a physical electron chemical-potential diagnostic eta not provided by '"
            + std::string(canonical_policy_name<EosPolicies>(parsed_plan.value.eos))
            + "' EOS.");
    }
    resolve_nse_request(effective.physics.burn, parsed_plan.value.network);
    if (effective.physics.burn.use_burn && effective.physics.burn.use_nse
        && !network_supports_nse(parsed_plan.value.network)) {
        throw std::invalid_argument(
            "use_nse=true requires an NSE-capable network: "
            + std::string(network_nse_reason(parsed_plan.value.network))
            + ". Select use_nse=auto or false to retain ordinary ODE burning.");
    }
    const auto cpu_candidate = materialize_execution_plan(
        parsed_plan.value, ComputeBackend::Cpu, specs.count());
    const auto cuda_candidate = materialize_execution_plan(
        parsed_plan.value, ComputeBackend::Cuda, specs.count());
    if (!cpu_candidate.ok || !cuda_candidate.ok)
        throw std::logic_error("failed to materialize backend execution plans");
    startup_order.record(StartupEvent::Parsed);
    const auto resolved_requirements =
        resolve_execution_requirements(effective, specs.count());
    if (!resolved_requirements.ok)
        throw std::runtime_error(std::string(resolved_requirements.error));
    const ExecutionRequirements& requirements = resolved_requirements.value;
    startup_order.record(StartupEvent::RequirementsBuilt);

    const RuntimeProbeResult probe = probe_runtime_native({
        requested_backend.value,
        static_cast<bool>(ARCH_CUDA_BUILD_ENABLED)
            && (parsed_plan.value.hydro_model != HydroModelId::Srhd || srhd_cuda_available()),
        effective.execution.cuda_device,
        cuda_candidate.value.linear_solver == LinearSolverId::CuDss
            && policy_cuda_supported<LinearSolverPolicies>(LinearSolverId::CuDss)});
    startup_order.record(StartupEvent::Probed);
    const CapabilityResult support = query_support(
        cpu_candidate.value, cuda_candidate.value, requirements, probe);
    startup_order.record(StartupEvent::SupportQueried);
    const BackendResolution backend = resolve_backend(
        requested_backend.value, support, probe,
        StartupPhase::BeforeConstruction);
    startup_order.record(StartupEvent::Resolved);
    const ResolvedExecutionPlan plan =
        backend.resolved_backend == ComputeBackend::Cpu
            ? cpu_candidate.value : cuda_candidate.value;
    return {plan, requirements, backend};
}
} // namespace arch::dispatch

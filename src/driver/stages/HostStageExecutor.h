/**
 * @file HostStageExecutor.h
 * @brief Host block-traversal and OpenMP batch adapters for split physical stages.
 *
 * Keeps host OpenMP team sizing, thread-local inverse EOS scopes and patch
 * marshaling out of high-level stage orchestration in DriverStages.h while
 * exposing batch-aligned inputs and outputs matching the backend seam.
 */

#pragma once

#include <cstddef>
#include <iostream>
#include <span>
#include <vector>

#include "amr/AMRControl.h"
#include "core/ArchPortability.h"
#if ARCH_USE_OPENMP
#include <omp.h>
#endif
#include "data/StateDiagnostics.h"
#include "driver/DriverUtils.h"
#include "driver/runtime/DriverRuntime.h"
#include "driver/schedule/StageScheduler.h"
#include "driver/stages/DriverBurn.h"
#include "numerics/burnsolver/BurnerHandle.h"
#include "numerics/diffusion/DiffusionAMRStages.h"
#include "numerics/integrator/IHydroSolver.h"
#include "physics/gravity/IGravityPolicy.h"

namespace arch::driver::host {

using IntegratorSolve = void (*)(
    amr::AMRControl&, double, BCHandler&, const scheduler::StageBinding&,
    const Physical::Gravity::IGravityPolicy*, const Numerics::IHydroSolver*,
    const NumericsConfig&);

/** Compute per-block forward-Euler diffusion stability limits on the Host hierarchy. */
template <class EosPolicy>
std::vector<double> compute_diffusion_dt_batch(
    const amr::AMRControl& amr_ctrl, const EosPolicy& eos, const SimConfig& config)
{
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    std::vector<double> block_dt;
    block_dt.reserve(active_blocks.size());
    for (const int block_id : active_blocks) {
        const amr::Block& block = amr_ctrl.pool->GetBlock(block_id);
        block_dt.push_back(DiffFlux::adaptive_dt_diff(
            block.fluid_state, eos, block.grid, config, 1.0));
    }
    return block_dt;
}

/** Populate deterministic Hydro CFL reduction candidates across active Host blocks. */
template <class EosPolicy>
void compute_hydro_dt_candidates(
    const amr::AMRControl& amr_ctrl, const EosPolicy& eos, double cfl,
    std::vector<reduction::ReductionCandidate>& candidates)
{
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    candidates.clear();
    candidates.reserve(active_blocks.size());
    const auto candidate_for = [&](std::size_t index, bool parallel_rows) {
        const amr::Block& b = amr_ctrl.pool->GetBlock(active_blocks[index]);
        const auto scan = [&] {
            return adaptive_dt(b.fluid_state, eos, b.grid, cfl, parallel_rows);
        };
        const double dt_b = [&] {
            if constexpr (requires { typename EosPolicy::HostHydroScope; }) {
                // The block scan owns immutable input and one EOS. Inner row teams
                // retain their independent uncached fallback; outer block workers
                // can reuse repeated states within the block.
                typename EosPolicy::HostHydroScope inverse_workspace(eos);
                return scan();
            } else {
                return scan();
            }
        }();
        return reduction::ReductionCandidate{
            dt_b,
            DriverReduction::make_block_reduction_key(
                b.level, b.morton_code, b.logical_x1, b.logical_x2, b.logical_x3,
                DriverReduction::BlockReductionComponent::Hydro),
            true};
    };

    bool parallel_blocks = false;
#if ARCH_USE_OPENMP
    parallel_blocks = omp_get_max_threads() > 1
        && active_blocks.size() >= static_cast<std::size_t>(omp_get_max_threads());
#endif
    if (parallel_blocks) {
        // Preserve the same ordered block reduction; only independent block scans
        // move to workers. Small 1D patches otherwise launch an OpenMP team with
        // one useful row for every block and step.
        state::HostFailure failure;
        candidates.resize(active_blocks.size());
#if ARCH_USE_OPENMP
#pragma omp parallel for schedule(dynamic)
#endif
        for (std::size_t index = 0; index < active_blocks.size(); ++index) {
            try {
                candidates[index] = candidate_for(index, false);
            } catch (...) {
                failure.capture_current();
            }
        }
        failure.rethrow();
    } else {
        for (std::size_t index = 0; index < active_blocks.size(); ++index)
            candidates.push_back(candidate_for(index, true));
    }
}

/** Merge completed Host block repair receipts for one state slot. */
inline state::RepairBudget collect_host_stage_repairs(
    const amr::AMRControl& control, std::span<const amr::BlockHandle> handles,
    int species_count, state::StateSlot slot)
{
    const auto& active = control.tree->GetActiveBlocks();
    state::RepairBudget report(species_count);
    for (std::size_t index = 0; index < active.size(); ++index) {
        const auto& block = control.pool->GetBlock(active[index]);
        const auto& output = slot == state::StateSlot::Current ? block.fluid_state
            : slot == state::StateSlot::Next ? block.state_next : block.state_scratch;
        auto block_report = output.stage_repairs;
        block_report.block_uid = handles[index].uid.value;
        report.combine(block_report);
    }
    return report;
}

/** Execute one Host RKL diffusion half-step on single-block or composite AMR hierarchies. */
template <class EosPolicy>
void execute_diffusion_stage(
    amr::AMRControl& amr_ctrl, BCHandler& bc_handler, const EosPolicy& eos,
    const SimConfig& config, scheduler::RklMethod method, double diffusion_dt,
    double dt_diff_fe, const scheduler::StageBinding& stage_binding,
    bool& reported_composite_diffusion)
{
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    const auto order = Numerics::Diffusion::order_for(method);
    if (active_blocks.size() > 1) {
        if (!reported_composite_diffusion) {
            std::cout << "[Diffusion] multi-block AMR uses composite "
                      << (order == DiffFunction::RKLOrder::First ? "RKL1" : "RKL2")
                      << " STS with stage ghost synchronization and reflux."
                      << std::endl;
            reported_composite_diffusion = true;
        }
        Numerics::Diffusion::advance_amr_rkl(
            amr_ctrl, diffusion_dt, dt_diff_fe, bc_handler, eos, config, method,
            stage_binding);
    } else {
        auto& block = amr_ctrl.pool->GetBlock(active_blocks.front());
        Numerics::Diffusion::advance_single_rkl(
            block, eos, block.grid, config, diffusion_dt, dt_diff_fe, bc_handler,
            method, stage_binding);
    }
}

/** Execute one Host burn batch across active patches and return per-block dt advice. */
template <class EosPolicy>
std::vector<double> execute_burn_batch(
    amr::AMRControl& amr_ctrl, const EosPolicy& eos,
    const BurnerHandle<EosPolicy>& burn, const SimConfig& config, double burn_dt)
{
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    std::vector<double> dt_burn_by_block(active_blocks.size(), 1e99);
    std::vector<DriverBurn::HostBurnPatch> patches(active_blocks.size());
    for (std::size_t i = 0; i < active_blocks.size(); ++i) {
        amr::Block& b = amr_ctrl.pool->GetBlock(active_blocks[i]);
        patches[i] = {&b.fluid_state, &b.grid};
    }
    DriverBurn::execute_host_burn_batch(
        patches, burn_dt, eos, burn, config, dt_burn_by_block);
    return dt_burn_by_block;
}

/** Execute one Host Hydro macro-step through the bound integrator entry point. */
inline void execute_hydro_stage(
    DriverRuntime& runtime, scheduler::StageExecutionContext& stage_context,
    double dt, IntegratorSolve integrator_solve,
    const Physical::Gravity::IGravityPolicy* gravity,
    const Numerics::IHydroSolver* hydro)
{
    runtime.ensure_fluid_ghosts();
    const scheduler::StageBinding stage_binding(stage_context, runtime.handles());
    integrator_solve(
        runtime.control(), dt, runtime.boundaries(), stage_binding, gravity, hydro,
        runtime.configuration().numerics);
}

} // namespace arch::driver::host

/**
 * @file DriverMacroStep.h
 * @brief Execute the existing symmetric split with one actual endpoint owner.
 *
 * Workflow:
 * 1. Borrow the actual Runtime StageBinding and the already-bound diagnostics.
 * 2. Preflight the actual side/source before any B/2-D/2-H-D/2-B/2 field or
 *    receipt write. Actual source journals retain the backend's own frame
 *    authentication.
 * 3. Execute the same two half-steps and full Hydro step through their original
 *    callables and CPU measurement intervals; no time tableau is introduced.
 * 4. Complete real Current ghosts/EOS at Hydro(t_n+dt), check exact ledger and
 *    BC identity, then publish both boundary budgets and repair/source receipts.
 * 5. On rejection the original Runtime/boundary owners unwind the failed
 *    attempt; no completed I/O is reused by a later attempt.
 */
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "driver/io/DriverIO.h"
#include "driver/runtime/DriverRuntime.h"
#include "driver/schedule/DriverControl.h"
#include "driver/stages/DriverStages.h"

namespace arch::driver {

inline constexpr std::uint64_t kMaxBurnMacroRollbackAttempts = 16;

inline bool burn_macro_exceeded_limit(double burn_advice, double actual_dt) noexcept
{
    if (!std::isfinite(burn_advice) || !std::isfinite(actual_dt) || !(actual_dt > 0.0))
        return false;
    const double tol = 64.0 * std::numeric_limits<double>::epsilon() * actual_dt;
    return burn_advice + tol < actual_dt;
}

/** Propose, align and execute the complete macro step, optionally rolling back
 * and retrying with a shrunken step if burn_macro_rollback is enabled and the
 * accepted burn energy release exceeds enucDtFactor.
 */
template<class Attempt>
double execute_driver_macro_attempts(DriverRuntime& runtime,SimulationController& controller,
    double& burn_advice,double accepted_dt_cap,Attempt&& execute,
    DriverStageWorkspace* workspace = nullptr,
    scheduler::HydroStagePreparation* hydro_preparation = nullptr)
{
    const auto& config=runtime.configuration();
    if(!config.physics.burn.use_burn || !config.physics.burn.burn_macro_rollback) {
        const double proposal=controller.calculate_next_dt(accepted_dt_cap,burn_advice);
        burn_advice=1e99;
        const double actual_dt=controller.sync_dt(proposal);
        (void)execute(actual_dt,1u);
        return actual_dt;
    }

    // calculate_next_dt updates the growth limiter before the proposal has
    // passed even its minimum-step check. Publish proposal history only on success.
    struct ProposalHistory {
        double& previous_dt;
        double& advice;
        double saved_dt, saved_advice;
        bool accepted = false;
        ~ProposalHistory() noexcept {
            if (!accepted) {
                previous_dt = saved_dt;
                advice = saved_advice;
            }
        }
    } history{controller.dt_old, burn_advice, controller.dt_old, burn_advice};
    double current_proposal=controller.calculate_next_dt(accepted_dt_cap,burn_advice);
    const std::size_t saved_schedule_size=
        workspace ? workspace->cuda_diffusion_schedule.size() : 0;
    const std::uint64_t saved_cache_generation=
        workspace ? workspace->cuda_diffusion_cache_generation : 0;
    const auto side=runtime.backend()
        ? state::ExecutionSide::Device : state::ExecutionSide::Host;
    const bool use_source_journal=hydro_preparation
        && hydro_preparation->supports_macro_step_journal(side);
    DriverRuntime::MacroStepSavepoint savepoint(runtime);

    for(std::uint64_t attempt=1;attempt<=kMaxBurnMacroRollbackAttempts;++attempt) {
        burn_advice=1e99;
        const double actual_dt=controller.sync_dt(current_proposal);
        if(use_source_journal)hydro_preparation->begin_macro_step();
        savepoint.begin_attempt();
        std::exception_ptr failure;
        try {
            if (execute(actual_dt, attempt)) {
                if (use_source_journal) hydro_preparation->commit_macro_step();
                savepoint.commit();
                controller.dt_old = current_proposal;
                history.accepted = true;
                return actual_dt;
            }
        } catch (...) {
            failure = std::current_exception();
        }

        // A numerical rejection and an exception use the same single restore.
        // Only a rejected, fully restored state may enter the next attempt.
        if (workspace) {
            workspace->cuda_diffusion_schedule.resize(saved_schedule_size);
            workspace->cuda_diffusion_cache_generation = saved_cache_generation;
        }
        try {
            if (use_source_journal) hydro_preparation->rollback_macro_step_for_retry();
            else if (hydro_preparation) hydro_preparation->invalidate();
            savepoint.rollback_for_retry();
        } catch (...) {
            // Preserve the producer's original type and message. A failed
            // restore is terminal for this run, even when the producer threw.
            if (failure) {
                try { throw; }
                catch (const std::exception& e) {
                    std::fprintf(stderr, "Additional macro-step restore failure: %s\n", e.what());
                } catch (...) {
                    std::fputs("Additional unknown macro-step restore failure\n", stderr);
                }
            }
            if (use_source_journal && hydro_preparation->macro_step_journal_active())
                hydro_preparation->discard_macro_step();
            if (failure) std::rethrow_exception(failure);
            throw;
        }
        if (failure) std::rethrow_exception(failure);

        const double dt_min=config.numerics.dt_min;
        const double min_tol=64.0*std::numeric_limits<double>::epsilon()*dt_min;
        if(attempt>=kMaxBurnMacroRollbackAttempts || current_proposal<=dt_min+min_tol)
            throw std::runtime_error("dt too small. Simulation aborted.");
        const double shrunk=std::min(0.9*burn_advice,0.9*actual_dt);
        const double next_proposal=std::max(dt_min,shrunk);
        if(!std::isfinite(next_proposal)
            || !(controller.t_current+next_proposal>controller.t_current))
            throw std::runtime_error("dt too small. Simulation aborted.");
        const double next_actual_dt=controller.sync_dt(next_proposal);
        if(!(next_actual_dt+64.0*std::numeric_limits<double>::epsilon()*actual_dt<actual_dt))
            throw std::runtime_error("dt too small. Simulation aborted.");
        current_proposal=next_proposal;
        controller.dt_old=current_proposal;
    }
    throw std::runtime_error("dt too small. Simulation aborted.");
}

/** Execute the unique Driver five-segment sequence.
 * burn(half,dt/2,token), diffusion(dt/2), hydro(dt) call the existing owners.
 * measure(CpuStage,callable) preserves the existing nonoverlapping CPU timers.
 * The final Current check uses the actual field side and source journal.
 * Injected callables in engineering tests exercise rollback only; they do not
 * replace a scientific qualification of the actual Burn/Diffusion/source math.
 */
template<class BurnExecutor,class DiffusionExecutor,class HydroExecutor,class Measure>
bool execute_driver_macro_step(DriverRuntime& runtime,StageExecutionContext& context,
    const Numerics::IHydroSolver* hydro,bool has_burn,BurnExecutor&& burn,
    DiffusionExecutor&& diffusion,HydroExecutor&& advance_hydro,Measure&& measure,
    const double* burn_advice = nullptr)
{
    const bool has_diff=runtime.configuration().physics.diffusion.use_diffusion;
    const bool rollback_enabled=has_burn
        && runtime.configuration().physics.burn.burn_macro_rollback
        && burn_advice != nullptr;
    (void)hydro;
    std::array<std::optional<backend::DiffusionActivityReceipt>,2> activity_halves;
    // Scalars are owned by this original macro attempt; any exception/retry
    // destroys them. This guard clears only the unconsumed diagnostic scratch.
    struct ClearActivityHalf {
        DriverRuntime& runtime;
        ~ClearActivityHalf() { runtime.clear_diffusion_activity_half(); }
    } clear_activity_half{runtime};
    runtime.clear_diffusion_activity_half();
    const double start=context.step_start_time,dt=context.step_dt,half_dt=.5*dt;
    auto& boundaries=runtime.boundaries();
    // Original symmetric split: B(dt/2), D(dt/2), H(dt), D(dt/2), B(dt/2).
    if(has_burn)measure(CpuStage::BurnFirst,[&] {
        (void)scheduler::execute_burn_first_lane(context,runtime.handles(),
            [&](state::CompletionToken token) {return burn(BurnHalf::First,half_dt,token);});
    });
    if(rollback_enabled && burn_macro_exceeded_limit(*burn_advice,dt))return false;
    if(has_diff)measure(CpuStage::Diffusion,[&] {
        context.boundary_start_time=start;context.boundary_step_dt=half_dt;
        boundaries.configure_stage(start,boundary::BoundaryPurpose::Diffusion);
        diffusion(half_dt);
        activity_halves[0]=runtime.take_diffusion_activity_half();
    });
    measure(CpuStage::Hydro,[&] {advance_hydro(dt);});
    if(has_diff)measure(CpuStage::Diffusion,[&] {
        context.boundary_start_time=start+half_dt;context.boundary_step_dt=half_dt;
        boundaries.configure_stage(start+half_dt,boundary::BoundaryPurpose::Diffusion);
        diffusion(half_dt);
        activity_halves[1]=runtime.take_diffusion_activity_half();
    });
    if(has_burn)measure(CpuStage::BurnSecond,[&] {
        // Burn has no spatial boundary channel. Its existing fixed-density
        // closure borrows Hydro ghosts at the original macro endpoint.
        context.configure_boundary_context(start+dt,boundary::BoundaryPurpose::Hydro);
        (void)scheduler::execute_burn_second_lane(context,runtime.handles(),
            [&](state::CompletionToken token) {return burn(BurnHalf::Second,half_dt,token);});
    });
    if(rollback_enabled && burn_macro_exceeded_limit(*burn_advice,dt))return false;
    // Finish potentially-throwing scalar checks before publication.
    const auto activity=runtime.prepare_diffusion_activity_promotion(activity_halves);
    runtime.promote_diffusion_activity(activity);
    return true;
}
} // namespace arch::driver

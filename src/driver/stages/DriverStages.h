/** @file DriverStages.h
 * @brief Bind split physical stages to the shared runtime and selected EOS.
 * Scratch lists retain capacity; topology and field versions belong to DriverRuntime.
 * Workflow:
 * 1. Receive a resolved configuration, stage request and current state identity.
 * 2. Bind hydro, diffusion, burn and gravity stage services to one scheduler.
 * 3. Hand completed state and diagnostics to the next scheduled stage.
 */
#pragma once
#include <bit>
#include <cmath>
#include <optional>
#include "core/ArchPortability.h"
#include "driver/DriverUtils.h"
#include "driver/dispatch/capability/BackendCapabilities.h"
#include "driver/dispatch/capability/ResolvedExecutionPlan.h"
#include "driver/io/DriverIO.h"
#include "driver/runtime/DriverRuntime.h"
#include "driver/schedule/DriverControl.h"
#include "driver/stages/DriverBurn.h"
#include "driver/stages/HostStageExecutor.h"

#include "amr/AMRControl.h"
#include "numerics/burnsolver/BurnerHandle.h"
#include "numerics/diffusion/DiffusionAMRStages.h"
#include "numerics/diffusion/DiffFunction.h"
#include "numerics/integrator/IHydroSolver.h"
#include "physics/boundary/PhysicalBoundaryHandler.h"
#include "physics/gravity/IGravityPolicy.h"

struct IdealGas;
class HelmEos;
struct Tabular3DEOSHostView;
struct Tabular4DEOSHostView;

namespace arch::driver {
using state::StateSlot;
using scheduler::StageExecutionContext;
struct DriverStageWorkspace {
    bool reported_composite_diffusion = false;
    std::uint64_t cuda_diffusion_cache_generation = 0;
    std::vector<CudaDiffusionScheduleRecord> cuda_diffusion_schedule;
    std::vector<reduction::ReductionCandidate> hydro_dt_candidates, diffusion_dt_candidates;
    std::vector<backend::BackendStateAccess> hydro_currents, microphysics_currents;
    /** Build resident current-state leases for a microphysics batch. */
    std::span<const backend::BackendStateAccess> current_accesses(DriverRuntime& runtime) {
        microphysics_currents.clear();
        microphysics_currents.reserve(runtime.handles().size());
        for (std::size_t i = 0; i < runtime.handles().size(); ++i)
            microphysics_currents.push_back(runtime.backend_access(i, StateSlot::Current));
        return microphysics_currents;
    }
};
struct TimestepCandidates {
    double hydro = 1e99, diffusion_forward_euler = 1e99, diffusion_sts = 1e99;
};
/** Reduce forward-Euler diffusion stability limits over active blocks under an explicit boundary context. */
template<class EosPolicy>
double evaluate_diffusion_forward_euler_dt(DriverRuntime& runtime,
    DriverStageWorkspace& workspace, const EosPolicy& eos,
    double eval_time)
{
    auto& amr_ctrl = runtime.control();
    const auto& config = runtime.configuration();
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    auto* compute_backend = runtime.backend();
    // Face transport depends on the neighbouring rho/T/composition.
    // Reuse backend-local exchange with explicit Diffusion purpose; CUDA does not materialize Host fields.
    runtime.ensure_fluid_ghosts(StateSlot::Current, eval_time,
                                arch::boundary::BoundaryPurpose::Diffusion);
    workspace.diffusion_dt_candidates.clear();
    workspace.diffusion_dt_candidates.reserve(active_blocks.size());
    const auto block_diffusion_dt = compute_backend
        ? compute_backend->compute_diffusion_dt_batch(workspace.current_accesses(runtime))
        : host::compute_diffusion_dt_batch(amr_ctrl, eos, config);
    if (block_diffusion_dt.size() != active_blocks.size())
        throw std::logic_error("Diffusion batch lost a required block result");
    for (std::size_t index = 0; index < active_blocks.size(); ++index) {
        const amr::Block& block = amr_ctrl.pool->GetBlock(active_blocks[index]);
        workspace.diffusion_dt_candidates.push_back({
            block_diffusion_dt[index],
            DriverReduction::make_block_reduction_key(
                block.level, block.morton_code, block.logical_x1,
                block.logical_x2, block.logical_x3,
                DriverReduction::BlockReductionComponent::Diffusion),
            true});
    }
    return DriverReduction::reduce_block_minimum(
        1e99, workspace.diffusion_dt_candidates);
}
/** Reduce Hydro and diffusion stability limits over active blocks. */
template<class EosPolicy>
TimestepCandidates calculate_timestep_candidates(DriverRuntime& runtime,
    DriverStageWorkspace& workspace, const EosPolicy& eos,
    std::optional<scheduler::RklMethod> method,
    std::optional<double> stage_time = std::nullopt)
{
    auto& amr_ctrl = runtime.control();
    const auto& config = runtime.configuration();
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    const auto& stage_handles = runtime.handles();
    auto* compute_backend = runtime.backend();
    const double cfl = config.numerics.cfl;
    if (stage_handles.size() != active_blocks.size())
        throw std::logic_error(
            "active topology and scheduler handles disagree");
    if (compute_backend) {
        workspace.hydro_dt_candidates.clear();
        workspace.hydro_dt_candidates.reserve(active_blocks.size());
        auto& currents = workspace.hydro_currents;
        currents.clear();
        currents.reserve(active_blocks.size());
        for (std::size_t index = 0; index < active_blocks.size(); ++index)
            currents.push_back(runtime.backend_access(index, StateSlot::Current));
        const auto block_dt = compute_backend->compute_hydro_dt_batch(currents, cfl);
        if (block_dt.size() != currents.size())
            throw std::logic_error("Hydro batch lost a required block result");
        for (std::size_t index = 0; index < active_blocks.size(); ++index) {
            const amr::Block& b = amr_ctrl.pool->GetBlock(
                active_blocks[index]);
            workspace.hydro_dt_candidates.push_back({
                block_dt[index],
                DriverReduction::make_block_reduction_key(
                    b.level, b.morton_code, b.logical_x1, b.logical_x2,
                    b.logical_x3,
                    DriverReduction::BlockReductionComponent::Hydro),
                true});
        }
    } else {
        host::compute_hydro_dt_candidates(
            amr_ctrl, eos, cfl, workspace.hydro_dt_candidates);
    }
    double dt_hydro = DriverReduction::reduce_block_minimum(
        1e99, workspace.hydro_dt_candidates);

    // The diffusion operator reports a forward-Euler stability step.  STS
    // removes that O(dx^2) restriction from the macro step, except when
    // the configured RKL stage cap is genuinely exhausted.
    double dt_diff_fe = 1e99;
    double dt_diff_sts_limit = 1e99;
    if (method) {
        auto& bc_handler = runtime.boundaries();
        const auto previous_stage = bc_handler.snapshot_stage_context();
        const double eval_time = stage_time.value_or(previous_stage.time());
        dt_diff_fe = evaluate_diffusion_forward_euler_dt(
            runtime, workspace, eos, eval_time);
        if (!compute_backend && bc_handler.has_user()
            && (std::bit_cast<std::uint64_t>(eval_time) != std::bit_cast<std::uint64_t>(previous_stage.time())
                || previous_stage.purpose() != arch::boundary::BoundaryPurpose::Diffusion)) {
            runtime.ensure_fluid_ghosts(
                StateSlot::Current, previous_stage.time(), previous_stage.purpose());
        }
        const auto rkl_order = Numerics::Diffusion::order_for(*method);
        const int usable_stages = DiffFunction::usable_max_stages(
            rkl_order, config.physics.diffusion.max_stages);
        dt_diff_sts_limit = DiffFunction::stable_step(
            rkl_order, dt_diff_fe, config.physics.diffusion.diff_cfl, usable_stages);
    }

    return {dt_hydro, dt_diff_fe, dt_diff_sts_limit};
}
/** Reduce completed block receipts and attach the first physical location. */
inline state::RepairBudget collect_stage_repairs(
    DriverRuntime& runtime, StateSlot slot, const state::RepairBudget* device_report = nullptr)
{
    auto& control = runtime.control();
    const auto& active = control.tree->GetActiveBlocks();
    const auto& handles = runtime.handles();
    state::RepairBudget report = device_report
        ? *device_report
        : host::collect_host_stage_repairs(
            control, handles, runtime.species().count(), slot);
    if (report.has_events())
        for (std::size_t index = 0; index < handles.size(); ++index) {
            if (handles[index].uid.value != report.block_uid) continue;
            const auto& grid = control.pool->GetBlock(active[index]).grid;
            const auto point = grid.GetPhysicalCoordsFromLinearIndex(
                report.first_trigger_cell());
            report.position[0] = point.x;
            report.position[1] = point.y;
            report.position[2] = point.z;
            break;
        }
    return report;
}

/** Advance one diffusion half-step through the selected CPU/CUDA route.
 */
template<class EosPolicy>
void advance_diffusion(DriverRuntime& runtime, DriverStageWorkspace& workspace,
    StageExecutionContext& stage_context, const EosPolicy& eos,
    std::optional<scheduler::RklMethod> method, std::uint64_t macro_step,
    double diffusion_dt, double dt_diff_fe)
{
    auto& amr_ctrl = runtime.control();
    auto& bc_handler = runtime.boundaries();
    const auto& config = runtime.configuration();
    const auto& stage_handles = runtime.handles();
    auto* compute_backend = runtime.backend();
    if (!method || diffusion_dt <= 0.0) return;

    const auto order = Numerics::Diffusion::order_for(*method);
    const int stages = DiffFunction::compute_stages(order, diffusion_dt, dt_diff_fe,
        config.physics.diffusion.diff_cfl, config.physics.diffusion.max_stages);
    const auto repair_weights = DiffFunction::repair_weights(order, stages);
    state::RepairBudget pending(runtime.species().count());
    stage_context.rkl_acceptance = [&](const scheduler::RklStageDescriptor& descriptor) {
        state::RepairBudget device_report(runtime.species().count());
        if (compute_backend) {
            device_report = compute_backend->stage_repairs;
            device_report.combine(compute_backend->reflux_repairs);
        }
        auto report = collect_stage_repairs(runtime, descriptor.output_slot,
            compute_backend ? &device_report : nullptr);
        report.stage = 0; // The checkpoint's non-Hydro receipt category.
        report.time = stage_context.step_start_time;
        pending.combine(report, repair_weights.at(static_cast<std::size_t>(descriptor.stage - 1)));
    };
    struct ClearRklAcceptance {
        scheduler::StageExecutionContext& context;
        ~ClearRklAcceptance() { context.rkl_acceptance = {}; }
    } clear_rkl_acceptance{stage_context};

    /** Record the same completed stage through its actual receipt owner.
     * Workflow: validate an active macro lease and accumulate both backend
     * halves tentatively; standalone stages retain the original accepted
     * budget. Observe activity only after real final boundary/acceptance work.
     */
    const auto record_completed_diffusion = [&] {
        auto& accepted=runtime.repair_budget();
        accepted.combine(pending);
        if(runtime.diffusion_activity_enabled())runtime.observe_completed_diffusion_activity(
            scheduler::make_rkl_plan(*method, stages));
    };

    if (compute_backend) {
        runtime.ensure_fluid_ghosts(StateSlot::Current);
        const auto copy_one = [&](StateSlot destination) {
            const auto before = compute_backend->counters();
            (void)arch::scheduler::copy_slot(
                stage_context, stage_handles, StateSlot::Current,
                destination, [&] {
                    compute_backend->copy_state_slot_batch(
                        workspace.current_accesses(runtime), destination);
                });
            runtime.trace_backend_operation(
                arch::backend::BackendOperation::DiffusionCopy,
                destination, before);
        };
        copy_one(StateSlot::Scratch);
        copy_one(StateSlot::Next);

        int negative_gamma_stages = 0;
        for (int stage = 1; stage <= stages; ++stage) {
            const auto coefficients = DiffFunction::get_rkl_coeffs(
                order, stage, stages);
            if (!std::isfinite(coefficients.gamma))
                throw std::runtime_error(
                    "CUDA RKL schedule produced non-finite gamma");
            if (coefficients.gamma < 0.0)
                ++negative_gamma_stages;
        }
        const bool second_order = order == DiffFunction::RKLOrder::Second;
        workspace.cuda_diffusion_schedule.push_back({
            macro_step,
            ++workspace.cuda_diffusion_cache_generation,
            second_order ? 2 : 1, stages, negative_gamma_stages, second_order,
            diffusion_dt, dt_diff_fe});
        const auto before = compute_backend->counters();
        const auto executor = [&] (
            const arch::scheduler::RklPlan& plan,
            const arch::scheduler::RklStageDescriptor& descriptor,
            arch::state::CompletionToken token) {
            (void)compute_backend->clear_amr_flux_register(token);
            return compute_backend->execute_diffusion_stage_batch(
                workspace.current_accesses(runtime), plan,
                descriptor, diffusion_dt, dt_diff_fe, token);
        };
        const auto reflux = [&] (
            const arch::scheduler::RklPlan&,
            const arch::scheduler::RklStageDescriptor& descriptor,
            arch::state::CompletionToken token) {
            return compute_backend->execute_amr_reflux(
                descriptor.output_slot, diffusion_dt, token);
        };
        const auto boundary = [&] (
            StateSlot slot, arch::state::StateVersion version,
            arch::state::CompletionToken token) {
            return runtime.execute_device_boundary(slot, version, token);
        };
        const auto rotation = [&] (arch::state::SlotRotation value) {
            for (std::size_t index = 0;
                 index < stage_handles.size(); ++index) {
                compute_backend->rotate_slots(
                    runtime.backend_access(index, StateSlot::Current), value);
            }
        };
        (void)scheduler::execute_rkl_lane(
            stage_context, stage_handles, *method, stages, executor,
            reflux, boundary, rotation);
        runtime.trace_backend_operation(
            arch::backend::BackendOperation::DiffusionStage,
            StateSlot::Current, before);
    } else {
        const scheduler::StageBinding stage_binding(stage_context, stage_handles);
        host::execute_diffusion_stage(
            amr_ctrl, bc_handler, eos, config, *method, diffusion_dt,
            dt_diff_fe, stage_binding, workspace.reported_composite_diffusion);
    }
    record_completed_diffusion();
}
enum class BurnHalf { First, Second };
/** Advance one burn half-step and reduce accepted burn timestep advice. */
template<class EosPolicy>
state::CompletionToken execute_burn_half(DriverRuntime& runtime,
    DriverStageWorkspace& workspace, const EosPolicy& eos,
    const BurnerHandle<EosPolicy>& burn, BurnHalf half, double burn_dt,
    double& dt_burn_global, state::CompletionToken token)
{
    auto& amr_ctrl = runtime.control();
    const auto& config = runtime.configuration();
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    const auto& stage_handles = runtime.handles();
    auto* compute_backend = runtime.backend();
    if (config.physics.burn.use_burn && config.physics.burn.use_shock_burn_limiter) {
        runtime.ensure_fluid_ghosts(StateSlot::Current);
    }
    const auto component = half == BurnHalf::First
        ? DriverReduction::BlockReductionComponent::BurnFirstHalf
        : DriverReduction::BlockReductionComponent::BurnSecondHalf;
    std::vector<arch::reduction::ReductionCandidate> burn_dt_candidates;
    burn_dt_candidates.reserve(active_blocks.size() + 1);
    burn_dt_candidates.push_back({
        dt_burn_global,
        DriverReduction::make_accumulator_reduction_key(component),
        true});
    if (compute_backend) {
        const auto before = compute_backend->counters();
        const auto burn_results = compute_backend->execute_burn_batch(
            workspace.current_accesses(runtime), burn_dt, token);
        if (burn_results.size() != stage_handles.size())
            throw std::logic_error("Burn batch lost a required block result");
        for (std::size_t index = 0;
             index < stage_handles.size(); ++index) {
            const auto& result = burn_results[index];
            if (!arch::state::is_complete(result.completion)
                || result.completion.value != token.value
                || result.status != 0 || result.failed_cells != 0) {
                throw std::runtime_error(half == BurnHalf::First ? "CUDA first burn failed" : "CUDA second burn failed");
            }
            const amr::Block& block = amr_ctrl.pool->GetBlock(
                active_blocks[index]);
            burn_dt_candidates.push_back({
                result.dt_recommended,
                DriverReduction::make_block_reduction_key(
                    block.level, block.morton_code,
                    block.logical_x1, block.logical_x2,
                    block.logical_x3,
                    component),
                true});
        }
        dt_burn_global = DriverReduction::reduce_block_minimum(
            DriverBurn::INACTIVE_LIMITER_CANDIDATE,
            burn_dt_candidates);
        runtime.trace_backend_operation(
            arch::backend::BackendOperation::Burn,
            StateSlot::Current, before);
        return token;
    }
    const auto dt_burn_by_block = host::execute_burn_batch(
        amr_ctrl, eos, burn, config, burn_dt);
    for (std::size_t i = 0; i < dt_burn_by_block.size(); ++i) {
        const amr::Block& block = amr_ctrl.pool->GetBlock(active_blocks[i]);
        burn_dt_candidates.push_back({
            dt_burn_by_block[i],
            DriverReduction::make_block_reduction_key(
                block.level, block.morton_code, block.logical_x1,
                block.logical_x2, block.logical_x3,
                component),
            true});
    }
    dt_burn_global = DriverReduction::reduce_block_minimum(
        DriverBurn::INACTIVE_LIMITER_CANDIDATE, burn_dt_candidates);
    return token;
}
using IntegratorSolve = host::IntegratorSolve;
/** Advance Hydro with per-stage gravity preparation and state repair accounting.
 */
inline void advance_hydro(DriverRuntime& runtime, DriverStageWorkspace& workspace,
    StageExecutionContext& stage_context, const dispatch::ResolvedExecutionPlan* resolved_plan,
    double dt, IntegratorSolve integrator_solve,
    const Physical::Gravity::IGravityPolicy* gravity, const Numerics::IHydroSolver* hydro)
{
    if(!resolved_plan||!hydro||(!runtime.backend()&&!integrator_solve))
        throw std::logic_error("Hydro requires its selected plan and executable solver");
    if(!std::isfinite(dt)||dt<=0.||dt!=stage_context.step_dt)
        throw std::logic_error("Hydro step size must be finite, positive and equal frozen context.step_dt");
    if(stage_context.hydro_acceptance)
        throw std::logic_error("Hydro acceptance already has another owner");
    const auto& stage_handles = runtime.handles();
    auto* compute_backend = runtime.backend();
    state::RepairBudget pending(runtime.species().count());
    stage_context.hydro_acceptance = [&](const scheduler::StageDescriptor& descriptor) {
        // Only the explicitly begun transaction composes atomic source receipts.
        // Production retains invalidate-before-collection, including collection failures.
        if(stage_context.hydro_preparation) {
            if (stage_context.hydro_preparation->macro_step_journal_active())
                stage_context.hydro_preparation->accept(descriptor);
            else
                stage_context.hydro_preparation->invalidate();
        }
        auto stage = collect_stage_repairs(runtime, descriptor.output_slot,
            compute_backend ? &compute_backend->stage_repairs : nullptr);
        if (stage.has_events()) {
            stage.stage=descriptor.stage; stage.time=stage_context.step_start_time;
        }
        pending.combine(stage, descriptor.repair_weight);
    };
    struct RestoreAcceptance {
        scheduler::StageExecutionContext& context;
        std::function<void(const scheduler::StageDescriptor&)> previous;
        ~RestoreAcceptance() noexcept { context.hydro_acceptance.swap(previous); }
    } restore{stage_context,{}};
    if (compute_backend) {
        const auto method = scheduler::resolve_hydro_method(
            resolved_plan->time_integrator);
        runtime.ensure_fluid_ghosts(StateSlot::Current);
        auto& currents = workspace.hydro_currents;
        currents.clear();
        currents.reserve(stage_handles.size());
        for (std::size_t index = 0; index < stage_handles.size(); ++index)
            currents.push_back(runtime.backend_access(index, StateSlot::Current));
        const auto before = compute_backend->counters();
        const auto executor = [&] (
            const arch::scheduler::StageDescriptor& descriptor,
            arch::state::CompletionToken token) {
            if (descriptor.stage == 1)
                (void)compute_backend->clear_amr_flux_register(token);
            return compute_backend->execute_hydro_stage_batch(
                currents, descriptor, dt, token);
        };
        const auto boundary = [&] (
            StateSlot slot, arch::state::StateVersion version,
            arch::state::CompletionToken token) {
            return runtime.execute_device_boundary(slot, version, token);
        };
        const auto rotation = [&] (arch::state::SlotRotation value) {
            for (std::size_t index = 0;
                 index < stage_handles.size(); ++index) {
                compute_backend->rotate_slots(
                    runtime.backend_access(index, StateSlot::Current), value);
            }
        };
        const auto reflux = [&] (const arch::scheduler::HydroPlan&,
                                StateSlot slot,
                                arch::state::CompletionToken token) {
            return compute_backend->execute_amr_reflux(
                slot, dt, token);
        };
        (void)arch::scheduler::execute_hydro_lane(
            stage_context, stage_handles, method, executor, boundary,
            rotation, reflux);
        runtime.trace_backend_operation(
            arch::backend::BackendOperation::HydroStage,
            StateSlot::Current, before);
    } else {
        host::execute_hydro_stage(
            runtime, stage_context, dt, integrator_solve, gravity, hydro);
    }

    auto& accepted=runtime.repair_budget();
    accepted.combine(pending);
    auto reflux = collect_stage_repairs(runtime, StateSlot::Current,
        compute_backend ? &compute_backend->reflux_repairs : nullptr);
    reflux.stage = 0;
    reflux.time = stage_context.step_start_time;
    accepted.combine(reflux);
}
/** Instantiate and bind the selected backend after configuration validation. */
void start_compute_backend(DriverRuntime& runtime, const IdealGas& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution, dispatch::StartupOrder& order);
void start_compute_backend(DriverRuntime& runtime, const HelmEos& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution, dispatch::StartupOrder& order);
void start_compute_backend(DriverRuntime& runtime, const Tabular3DEOSHostView& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution, dispatch::StartupOrder& order);
void start_compute_backend(DriverRuntime& runtime, const Tabular4DEOSHostView& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution, dispatch::StartupOrder& order);
} // namespace arch::driver

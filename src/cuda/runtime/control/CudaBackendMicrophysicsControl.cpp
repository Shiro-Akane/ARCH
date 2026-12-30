/**
 * @file CudaBackendMicrophysicsControl.cpp
 * @brief Bind shared burn and RKL schedules to CUDA runtime execution.
 *
 * Resolve the active slots/EOS, validate stage descriptors and dispatch typed
 * launches on the backend stream. This layer owns completion/status checks and
 * summary downloads; shared burn/diffusion policies own numerical updates.
 */

#include "cuda/runtime/control/CudaBackendInternal.h"
#include "cuda/runtime/burn/CudaBackendBurn.h"
#include "driver/stages/DriverBurnPolicy.h"
#include "core/CompensatedSum.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace arch::cuda {
namespace {


bool same_rkl_descriptor(
    const scheduler::RklStageDescriptor& left,
    const scheduler::RklStageDescriptor& right) noexcept
{
    return left.stage == right.stage
        && left.state_n_slot == right.state_n_slot
        && left.previous_slot == right.previous_slot
        && left.older_slot == right.older_slot
        && left.output_slot == right.output_slot
        && left.reflux_before_publish == right.reflux_before_publish
        && left.refresh_ghost_after == right.refresh_ghost_after;
}

} // namespace

double CudaBackend::compute_diffusion_dt(
    backend::BackendStateAccess current)
{
    return compute_diffusion_dt_batch({&current, 1}).front();
}

std::vector<double> CudaBackend::compute_diffusion_dt_batch(
    std::span<const backend::BackendStateAccess> currents)
{
    validate_hydro_batch_accesses(currents);
    std::vector<double> dt(currents.size());
    if (currents.empty()) return dt;
    impl_->select_device();
    auto& scratch = impl_->diffusion_batch;
    scratch.ensure_capacity(currents.size());
    std::vector<DeviceDiffusionBatchBlock> bindings;
    bindings.reserve(currents.size());
    impl_->diffusion_bindings.reserve(currents.size());
    for (std::size_t index = 0; index < currents.size(); ++index) {
        auto& block = impl_->require_block(currents[index]);
        const CudaBackendDiffusionWorkspace workspace{
            block.face_flux.view(), block.diffusion_dt_candidates.get(),
            scratch.dt->get() + index, scratch.status->get() + index,
            impl_->species_workspace};
        DeviceDiffusionBatchBlock binding{};
        binding.input = block.require_access(currents[index]);
        binding.grid = block.grid;
        binding.workspace = workspace;
        binding.bounds = {impl_->launch.density_floor, impl_->launch.minimum_internal_energy,
            impl_->launch.maximum_internal_energy};
        bindings.push_back(binding);
    }
    CudaQuiescenceGuard work_guard{*impl_};
    enqueue_cuda_metadata_upload(impl_->diffusion_bindings.get(), bindings.data(),
        bindings.size() * sizeof(DeviceDiffusionBatchBlock), impl_->stream.get(),
        impl_->runtime_counters, "upload diffusion dt bindings");
    CudaBackendLaunchResult result{};
    visit_eos(impl_->eos, [&](const auto& eos) {
        result = launch_cuda_backend_diffusion_dt_batch(bindings, impl_->diffusion_bindings.get(),
            eos, impl_->species_view, impl_->launch.diffusion, impl_->stream.get());
    });
    check_cuda(result.error, "launch diffusion dt batch");
    check_cuda(cudaMemcpyAsync(
                   scratch.host_status.data(), scratch.status->get(), currents.size() * sizeof(int),
                   cudaMemcpyDeviceToHost, impl_->stream.get()),
               "download diffusion batch status");
    check_cuda(cudaMemcpyAsync(
                   dt.data(), scratch.dt->get(), dt.size() * sizeof(double),
                   cudaMemcpyDeviceToHost, impl_->stream.get()),
               "download diffusion batch dt");
    quiesce();
    work_guard.completed = true;
    impl_->runtime_counters.kernel_count += result.kernels_launched;
    impl_->runtime_counters.bytes_d2h += currents.size() * (sizeof(int) + sizeof(double));
    for (std::size_t index = 0; index < currents.size(); ++index)
        if (scratch.host_status[index] != 0)
            throw std::runtime_error("diffusion dt candidate failed: block="
                + std::to_string(currents[index].block.uid.value));
    return dt;
}

/** Optional read-only endpoint reduction; Runtime owns retained-seed validity.
 * Resolve every actual Current/seed lease and full grid before any launch.
 * Only compact per-patch summaries return to Host; diagnostics never add a
 * stage, field copy, EOS query or publication to the normal diffusion route.
 */
backend::DiffusionActivityReceipt CudaBackend::reduce_diffusion_energy_activity_batch(
    std::span<const backend::BackendStateAccess> currents, state::StateSlot retained_seed)
{
    if (retained_seed != state::StateSlot::Next && retained_seed != state::StateSlot::Scratch)
        throw std::invalid_argument("Diffusion activity needs a distinct retained seed slot");
    std::vector<DeviceDiffusionActivityBlock> bindings;
    std::vector<const CudaBlockRuntime*> owners;
    bindings.reserve(currents.size()); owners.reserve(currents.size());
    for (const auto current : currents) {
        if (current.slot != state::StateSlot::Current)
            throw std::invalid_argument("Diffusion activity requires actual Current leases");
        auto& block = impl_->require_block(current);
        const auto endpoint = block.require_access(current);
        auto seed_access = current; seed_access.slot = retained_seed;
        const auto seed = block.require_access(seed_access);
        if (!valid_hydro_view(endpoint) || !valid_hydro_view(seed)
            || endpoint.total_size != block.grid.total_size || seed.total_size != endpoint.total_size
            || seed.n_species != endpoint.n_species || endpoint.eng == seed.eng)
            throw std::invalid_argument("Diffusion activity endpoint/seed resident shape mismatch");
        DeviceDiffusionActivityBlock binding{endpoint.eng, seed.eng, block.grid};
        if (!valid_diffusion_activity_binding(binding))
            throw std::invalid_argument("Diffusion activity requires finite actual geometry/layout/volumes");
        bindings.push_back(binding); owners.push_back(&block);
    }
    std::sort(owners.begin(), owners.end(), std::less<>{});
    if (std::adjacent_find(owners.begin(), owners.end()) != owners.end())
        throw std::invalid_argument("Duplicate Diffusion activity Current owner");
    backend::DiffusionActivityReceipt receipt{};
    if (currents.empty()) return receipt;
    std::vector<DeviceDiffusionActivityResult> summaries(currents.size());
    impl_->select_device();
    impl_->checked_quiesce("quiesce before diffusion activity scratch reuse");
    impl_->diffusion_activity_bindings.reserve(bindings.size());
    impl_->diffusion_activity_results.reserve(summaries.size());
    CudaQuiescenceGuard work_guard{*impl_};
    enqueue_cuda_metadata_upload(impl_->diffusion_activity_bindings.get(), bindings.data(),
        bindings.size() * sizeof(DeviceDiffusionActivityBlock), impl_->stream.get(),
        impl_->runtime_counters, "upload diffusion activity bindings");
    const auto launched = launch_cuda_backend_diffusion_activity_batch(bindings,
        impl_->diffusion_activity_bindings.get(), impl_->diffusion_activity_results.get(), impl_->stream.get());
    impl_->runtime_counters.kernel_count += launched.kernels_launched;
    check_cuda(launched.error, "reduce resident diffusion endpoint activity");
    check_cuda(cudaMemcpyAsync(summaries.data(), impl_->diffusion_activity_results.get(),
        summaries.size() * sizeof(DeviceDiffusionActivityResult), cudaMemcpyDeviceToHost, impl_->stream.get()),
        "download compact diffusion activity receipts");
    impl_->runtime_counters.bytes_d2h += summaries.size() * sizeof(DeviceDiffusionActivityResult);
    quiesce(); work_guard.completed = true;
    arch::math::CompensatedSum signed_change, absolute_change;
    for (std::size_t n = 0; n < summaries.size(); ++n) {
        const auto& summary = summaries[n];
        if (summary.failed || !std::isfinite(summary.signed_energy_change)
            || !std::isfinite(summary.absolute_energy_change) || summary.absolute_energy_change < 0.0
            || summary.cells != static_cast<std::uint64_t>(bindings[n].grid.active_cell_count())
            || summary.cells > std::numeric_limits<std::uint64_t>::max() - receipt.cells)
            throw std::runtime_error("Diffusion activity endpoint/geometry/reduction is nonfinite or incomplete");
        signed_change.add(summary.signed_energy_change);
        absolute_change.add(summary.absolute_energy_change);
        receipt.cells += summary.cells;
    }
    receipt.signed_energy_change = signed_change.value();
    receipt.absolute_energy_change = absolute_change.value();
    if (!std::isfinite(receipt.signed_energy_change) || !std::isfinite(receipt.absolute_energy_change))
        throw std::runtime_error("Diffusion activity batch reduction overflow");
    return receipt;
}

void CudaBackend::copy_state_slot(
    backend::BackendStateAccess source,
    backend::BackendStateAccess destination)
{
    if (source.block != destination.block || source.storage != destination.storage)
        throw std::invalid_argument("state copy crosses CUDA blocks");
    auto& block = impl_->require_block(source);
    const DeviceStateView from = block.require_access(source);
    const DeviceStateView to = block.require_access(destination);
    if (source.slot == destination.slot)
        throw std::invalid_argument("state copy aliases one logical slot");
    CudaQuiescenceGuard work_guard{*impl_};
    check_cuda(copy_cuda_backend_state_slot(from, to, impl_->stream.get()),
               "copy state slot");
    quiesce();
    work_guard.completed = true;
}

void CudaBackend::copy_state_slot_batch(
    std::span<const backend::BackendStateAccess> sources, state::StateSlot destination)
{
    validate_hydro_batch_accesses(sources);
    if (destination != state::StateSlot::Next && destination != state::StateSlot::Scratch)
        throw std::invalid_argument("Batch Current copy needs a distinct destination");
    // Bind and validate ALL views before the first write, including late entries.
    std::vector<DeviceStateCopyBlock> bindings;
    bindings.reserve(sources.size());
    for (const auto source : sources) {
        auto& block = impl_->require_block(source);
        bindings.push_back({block.require_access(source),
            block.require_access({source.block, source.storage, destination})});
    }
    if (bindings.empty()) return;
    impl_->select_device();
    impl_->state_copy_bindings.reserve(bindings.size());
    CudaQuiescenceGuard work_guard{*impl_};
    enqueue_cuda_metadata_upload(impl_->state_copy_bindings.get(), bindings.data(),
        bindings.size() * sizeof(DeviceStateCopyBlock), impl_->stream.get(),
        impl_->runtime_counters, "upload state copy bindings");
    const auto result = copy_cuda_backend_state_slot_batch(
        bindings, impl_->state_copy_bindings.get(), impl_->stream.get());
    check_cuda(result.error, "copy state slot batch");
    quiesce();
    work_guard.completed = true;
    impl_->runtime_counters.kernel_count += result.kernels_launched;
}

void CudaBackend::save_macro_step_state(
    std::span<const backend::BackendStateAccess> currents)
{
    validate_hydro_batch_accesses(currents);
    if (currents.empty()) return;
    impl_->select_device();
    auto& bindings = impl_->host_state_copy_bindings;
    bindings.clear();
    bindings.reserve(3 * currents.size());
    for (const auto current : currents) {
        auto& block = impl_->require_block(current);
        static_cast<void>(block.require_access(current));
        if (!block.macro_backup) {
            auto backup = std::make_unique<std::array<DeviceStateStorage, 3>>();
            for (std::size_t slot_idx = 0; slot_idx < 3; ++slot_idx) {
                (*backup)[slot_idx].allocate(
                    block.grid.total_size, block.state_storage[0].species_count);
            }
            block.macro_backup = std::move(backup);
        }
        block.saved_macro_slots = block.slots;
        block.macro_backup_ready = false;
        for (std::size_t slot_idx = 0; slot_idx < 3; ++slot_idx) {
            bindings.push_back({block.slots[slot_idx], (*block.macro_backup)[slot_idx].view()});
        }
    }
    impl_->state_copy_bindings.reserve(bindings.size());
    CudaQuiescenceGuard work_guard{*impl_};
    enqueue_cuda_metadata_upload(impl_->state_copy_bindings.get(), bindings.data(),
        bindings.size() * sizeof(DeviceStateCopyBlock), impl_->stream.get(),
        impl_->runtime_counters, "upload macro savepoint bindings");
    const auto result = copy_cuda_backend_state_slot_batch(
        bindings, impl_->state_copy_bindings.get(), impl_->stream.get());
    check_cuda(result.error, "save macro-step state batch");
    quiesce();
    work_guard.completed = true;
    impl_->runtime_counters.kernel_count += result.kernels_launched;
    for (const auto current : currents) {
        impl_->require_block(current).macro_backup_ready = true;
    }
}

void CudaBackend::restore_macro_step_state(
    std::span<const backend::BackendStateAccess> currents)
{
    invalidate_gravity();
    validate_hydro_batch_accesses(currents);
    if (currents.empty()) return;
    for (const auto current : currents) {
        const auto& block = impl_->require_block(current);
        static_cast<void>(block.require_access(current));
        if (!block.macro_backup || !block.macro_backup_ready)
            throw std::logic_error("CUDA macro-step backup is unavailable");
    }
    impl_->select_device();
    auto& bindings = impl_->host_state_copy_bindings;
    bindings.clear();
    bindings.reserve(3 * currents.size());
    for (const auto current : currents) {
        auto& block = impl_->require_block(current);
        block.slots = block.saved_macro_slots;
        const auto capture = block.boundary_flux_observer.view();
        for (std::size_t slot_idx = 0; slot_idx < 3; ++slot_idx) {
            block.state_storage[slot_idx].capture = capture;
            block.slots[slot_idx].capture = capture;
            // Reject stale control pointers. Runtime invalidates their context
            // stamps and prepares the requested time before the next use.
            block.slots[slot_idx].diffusion_boundary = {};
            bindings.push_back({(*block.macro_backup)[slot_idx].view(), block.slots[slot_idx]});
        }
    }
    impl_->state_copy_bindings.reserve(bindings.size());
    CudaQuiescenceGuard work_guard{*impl_};
    enqueue_cuda_metadata_upload(impl_->state_copy_bindings.get(), bindings.data(),
        bindings.size() * sizeof(DeviceStateCopyBlock), impl_->stream.get(),
        impl_->runtime_counters, "upload macro restore bindings");
    const auto result = copy_cuda_backend_state_slot_batch(
        bindings, impl_->state_copy_bindings.get(), impl_->stream.get());
    check_cuda(result.error, "restore macro-step state batch");
    quiesce();
    work_guard.completed = true;
    impl_->runtime_counters.kernel_count += result.kernels_launched;
    stage_repairs.reset(impl_->species_view.count);
    reflux_repairs.reset(impl_->species_view.count);
}

state::CompletionToken CudaBackend::execute_diffusion_stage(
    backend::BackendStateAccess current, const scheduler::RklPlan& plan,
    const scheduler::RklStageDescriptor& descriptor,
    double dt, double dt_fe, state::CompletionToken expected)
{
    return execute_diffusion_stage_batch({&current, 1}, plan, descriptor, dt, dt_fe, expected);
}

state::CompletionToken CudaBackend::execute_diffusion_stage_batch(
    std::span<const backend::BackendStateAccess> currents, const scheduler::RklPlan& plan,
    const scheduler::RklStageDescriptor& descriptor,
    double dt, double dt_fe, state::CompletionToken expected)
{
    validate_hydro_batch_accesses(currents);
    const bool frozen_rkl1 = impl_->launch.plan.diffusion_integrator
        == dispatch::DiffusionIntegratorId::Rkl1;
    const bool frozen_rkl2 = impl_->launch.plan.diffusion_integrator
        == dispatch::DiffusionIntegratorId::Rkl2;
    if (!complete_token(expected)
        || !impl_->launch.diffusion.use_diffusion
        || (!frozen_rkl1 && !frozen_rkl2)
        || plan.second_order != frozen_rkl2
        || descriptor.stage <= 0
        || descriptor.stage > static_cast<int>(plan.stages.size())
        || !same_rkl_descriptor(
            descriptor, plan.stages[descriptor.stage - 1])
        || !(dt > 0.0) || !(dt_fe > 0.0))
        throw std::invalid_argument("invalid diffusion stage contract");
    if (currents.empty()) return expected;
    impl_->select_device();
    auto& scratch = impl_->diffusion_batch;
    scratch.ensure_capacity(currents.size());
    const int species_count = impl_->species_view.count;
    const int repair_stride = state::RepairView::fixed_size + 2 * species_count;
    scratch.ensure_repairs(currents.size(), species_count);
    stage_repairs.reset(species_count);
    // A descriptor may omit reflux; never let an earlier stage's receipt
    // become part of this stage's acceptance/accounting callback.
    reflux_repairs.reset(species_count);
    std::vector<DeviceDiffusionBatchBlock> bindings;
    bindings.reserve(currents.size());
    impl_->diffusion_bindings.reserve(currents.size());
    for (std::size_t index = 0; index < currents.size(); ++index) {
        const auto current = currents[index];
        auto& block = impl_->require_block(current);
        const DeviceStateView state_n =
            block.slots[slot_index(descriptor.state_n_slot)];
        const DeviceStateView previous =
            block.slots[slot_index(descriptor.previous_slot)];
        const DeviceStateView older =
            block.slots[slot_index(descriptor.older_slot)];
        const DeviceStateView output =
            block.slots[slot_index(descriptor.output_slot)];
        const CudaBackendDiffusionWorkspace workspace{
            block.face_flux.view(), block.diffusion_dt_candidates.get(),
            block.diffusion_dt_result.get(), scratch.status->get() + index,
            impl_->species_workspace};
        DeviceDiffusionBatchBlock binding{};
        binding.state_n = state_n;
        binding.previous = previous;
        binding.older = older;
        binding.output = output;
        binding.input = descriptor.stage == 1 ? state_n : previous;
        binding.delta = descriptor.stage == 1 && plan.second_order
            ? block.diffusion_initial_delta.view() : block.diffusion_delta.view();
        binding.initial_delta = plan.second_order
            ? block.diffusion_initial_delta.view() : block.diffusion_delta.view();
        binding.grid = block.grid;
        binding.workspace = workspace;
        binding.bounds = {impl_->launch.density_floor, impl_->launch.minimum_internal_energy,
            impl_->launch.maximum_internal_energy};
        binding.routes = make_cuda_amr_route_views(impl_->active_amr_flux.get(), current.block);
        binding.repairs = {scratch.repairs->get() + index * repair_stride, species_count};
        bindings.push_back(binding);
    }
    CudaQuiescenceGuard work_guard{*impl_};
    check_cuda(cudaMemsetAsync(scratch.repairs->get(), 0,
        scratch.host_repairs.size() * sizeof(double), impl_->stream.get()),
        "reset diffusion stage repair receipts");
    enqueue_cuda_metadata_upload(impl_->diffusion_bindings.get(), bindings.data(),
        bindings.size() * sizeof(DeviceDiffusionBatchBlock), impl_->stream.get(),
        impl_->runtime_counters, "upload diffusion stage bindings");
    CudaBackendLaunchResult operation{};
    visit_eos(impl_->eos, [&](const auto& eos) {
        operation = launch_cuda_backend_diffusion_stage_batch(plan, descriptor,
            bindings, impl_->diffusion_bindings.get(), eos, impl_->species_view,
            impl_->launch.diffusion, dt, impl_->stream.get());
    });
    check_cuda(operation.error, "launch diffusion operator");
    check_cuda(cudaMemcpyAsync(
                   scratch.host_status.data(), scratch.status->get(), currents.size() * sizeof(int),
                   cudaMemcpyDeviceToHost, impl_->stream.get()),
               "download diffusion stage status");
    check_cuda(cudaMemcpyAsync(scratch.host_repairs.data(), scratch.repairs->get(),
        scratch.host_repairs.size() * sizeof(double), cudaMemcpyDeviceToHost, impl_->stream.get()),
        "download diffusion stage repair receipts");
    quiesce();
    work_guard.completed = true;
    impl_->runtime_counters.kernel_count +=
        operation.kernels_launched;
    impl_->runtime_counters.bytes_d2h += currents.size() * sizeof(int);
    for (std::size_t index = 0; index < currents.size(); ++index)
        if (scratch.host_status[index] != 0)
            throw std::runtime_error("diffusion stage failed: block="
                + std::to_string(currents[index].block.uid.value));
    for (std::size_t index = 0; index < currents.size(); ++index) {
        state::RepairBudget report(species_count);
        std::copy_n(scratch.host_repairs.data() + index * repair_stride,
            repair_stride, report.values.data());
        report.block_uid = currents[index].block.uid.value;
        stage_repairs.combine(report);
    }
    impl_->runtime_counters.bytes_d2h += scratch.host_repairs.size() * sizeof(double);
    return expected;
}

backend::BurnExecutionResult CudaBackend::execute_burn(
    backend::BackendStateAccess current, double dt,
    state::CompletionToken expected)
{
    return execute_burn_batch({&current, 1}, dt, expected).front();
}

std::vector<backend::BurnExecutionResult> CudaBackend::execute_burn_batch(
    std::span<const backend::BackendStateAccess> currents, double dt,
    state::CompletionToken expected)
{
    validate_hydro_batch_accesses(currents);
    if (!complete_token(expected)
        || !(dt > 0.0))
        throw std::invalid_argument("invalid burn contract");
    std::vector<backend::BurnExecutionResult> results(currents.size());
    std::vector<DeviceBurnSummary> summaries(currents.size());
    if (currents.empty()) return results;
    impl_->select_device();
    auto& scratch = impl_->burn_batch_summaries;
    scratch.reserve(currents.size());
    std::vector<DeviceBurnBatchBlock> bindings;
    const bool dense_batch = impl_->launch.burn.use_burn
        && impl_->launch.plan.linear_solver != dispatch::LinearSolverId::CuDss;
    if (dense_batch) {
        bindings.reserve(currents.size());
        impl_->burn_bindings.reserve(currents.size());
    }
    std::uint64_t batch_kernels = 0;
    CudaQuiescenceGuard summary_guard{*impl_};
    for (std::size_t index = 0; index < currents.size(); ++index) {
        auto& block = impl_->require_block(currents[index]);
        if (!impl_->launch.burn.use_burn) {
            check_cuda(cudaMemsetAsync(
                           block.slots[slot_index(state::StateSlot::Current)].enuc_rate,
                           0,
                           static_cast<std::size_t>(block.grid.total_size)
                               * sizeof(double),
                           impl_->stream.get()),
                       "clear disabled burn diagnostic");
            results[index] = {DriverBurn::INACTIVE_LIMITER_CANDIDATE, 0, 0, expected};
            continue;
        }
        DeviceStateView selected =
            block.slots[slot_index(state::StateSlot::Current)];
        check_cuda(cudaMemsetAsync(
                       selected.enuc_rate, 0,
                       static_cast<std::size_t>(block.grid.total_size)
                           * sizeof(double),
                       impl_->stream.get()),
                   "clear burn diagnostic");
        std::uint64_t burn_kernels = 0;
        if (impl_->launch.plan.linear_solver == dispatch::LinearSolverId::CuDss) {
#if ARCH_HAS_CUDSS_PROVIDER
            if (!impl_->sparse_burn_owner) {
                visit_eos(impl_->eos, [&](const auto& eos) {
                    impl_->sparse_burn_owner = make_cuda_sparse_burn_owner(
                        impl_->launch.plan, eos, block.grid.active_cell_count(), impl_->stream.get());
                });
                if (!impl_->sparse_burn_owner)
                    throw std::runtime_error("CUDA sparse burn factory returned no owner");
                const auto initial = impl_->sparse_burn_owner->construction_counters();
                impl_->runtime_counters.kernel_count += initial.kernels;
                impl_->runtime_counters.bytes_d2h += initial.bytes_d2h;
                impl_->runtime_counters.bytes_h2d += initial.bytes_h2d;
                impl_->runtime_counters.stream_sync_count += initial.synchronizations;
                impl_->immutable_owner_constructions += initial.immutable_owner_constructions;
            }
            const auto counters = impl_->sparse_burn_owner->execute(
                selected, block.grid, dt, impl_->launch.burn,
                block.burn_candidates.get(), block.burn_statuses.get(), scratch.get() + index,
                {impl_->launch.density_floor, impl_->launch.minimum_internal_energy,
                 impl_->launch.maximum_internal_energy});
            burn_kernels = counters.kernels;
            impl_->runtime_counters.bytes_d2h += counters.bytes_d2h;
            impl_->runtime_counters.bytes_h2d += counters.bytes_h2d;
            impl_->runtime_counters.stream_sync_count += counters.synchronizations;
#else
            throw std::runtime_error("CUDA sparse burn production route is unavailable in this build");
#endif
        } else {
            bindings.push_back({selected, block.grid, block.burn_workspace_storage.get(),
                block.burn_candidates.get(), block.burn_statuses.get(), scratch.get() + index,
                {impl_->launch.density_floor, impl_->launch.minimum_internal_energy,
                 impl_->launch.maximum_internal_energy}});
        }
        batch_kernels += burn_kernels;
    }
    if (dense_batch) {
        enqueue_cuda_metadata_upload(impl_->burn_bindings.get(), bindings.data(),
            bindings.size() * sizeof(DeviceBurnBatchBlock), impl_->stream.get(),
            impl_->runtime_counters, "upload burn batch bindings");
        const bool had_network_owner = static_cast<bool>(impl_->dense_network_owner);
        cudaError_t launch_error = cudaErrorInvalidValue;
        const auto& first = bindings.front();
        visit_eos(impl_->eos, [&](const auto& eos) {
            launch_error = launch_cuda_burn_route(
                impl_->launch.plan, first.state, first.grid,
                first.workspace_storage, first.candidates, first.statuses, first.summary, dt, eos,
                CudaBurnArguments{impl_->launch.burn, &impl_->dense_network_owner,
                    bindings, impl_->burn_bindings.get()}, impl_->stream.get());
        });
        if (!had_network_owner && impl_->dense_network_owner) {
            impl_->runtime_counters.bytes_h2d += impl_->dense_network_owner->bytes();
            impl_->runtime_counters.stream_sync_count += impl_->dense_network_owner->synchronization_count();
            ++impl_->immutable_owner_constructions;
        }
        check_cuda(launch_error, "launch burn route");
        const std::uint64_t kernels_per_wave =
            (impl_->launch.burn.use_burn && impl_->launch.burn.use_shock_burn_limiter) ? 3 : 2;
        batch_kernels += kernels_per_wave
            * ((bindings.size() + BURN_BATCH_WAVE_LIMIT - 1) / BURN_BATCH_WAVE_LIMIT);
    }
    if (impl_->launch.burn.use_burn) {
        check_cuda(cudaMemcpyAsync(
                       summaries.data(), scratch.get(), summaries.size() * sizeof(DeviceBurnSummary),
                       cudaMemcpyDeviceToHost, impl_->stream.get()),
                   "download burn summary");
        impl_->runtime_counters.bytes_d2h += summaries.size() * sizeof(DeviceBurnSummary);
    }
    quiesce();
    summary_guard.completed = true;
    impl_->runtime_counters.kernel_count += batch_kernels;
    if (impl_->launch.burn.use_burn)
        for (std::size_t index = 0; index < summaries.size(); ++index) {
            const auto& summary = summaries[index];
            results[index] = {summary.limiter, summary.failed_cells, summary.status, expected};
        }
    return results;
}


} // namespace arch::cuda

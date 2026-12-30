/**
 * @file FakeBackend.h
 * @brief Device-side contract double shared by Host driver tests.
 */
#pragma once

#include "driver/runtime/ComputeBackend.h"

#include <stdexcept>
#include <vector>

namespace {
class FakeBackend : public arch::backend::ComputeBackend {
public:
    arch::state::ExecutionSide side() const noexcept override
    {
        return arch::state::ExecutionSide::Device;
    }
    amr::BlockHandle block_handle() const noexcept override
    {
        return block;
    }
    arch::backend::StorageGeneration storage_generation() const noexcept override
    {
        return storage;
    }
    bool contains(
        arch::backend::BackendStateAccess access) const noexcept override
    {
        return (access.block == block && access.storage == storage)
            || (access.block == second_block
                && access.storage == second_storage);
    }
    double compute_hydro_dt(arch::backend::BackendStateAccess access, double) override
    {
        ++hydro_dt_calls;
        return access.block == block ? 1.0 : 2.0;
    }
    arch::state::CompletionToken execute_hydro_stage(
        arch::backend::BackendStateAccess,
        const arch::scheduler::StageDescriptor&, double,
        arch::state::CompletionToken token) override
    {
        ++hydro_stage_calls;
        if (hydro_stage_calls == fail_hydro_stage)
            throw std::runtime_error("injected Hydro EOS failure");
        if (incomplete_hydro_stage)
            return {token.value, arch::state::CompletionState::Pending};
        if (wrong_hydro_token) ++token.value;
        return token;
    }
    arch::state::CompletionToken execute_physical_boundary(
        arch::backend::BackendStateAccess, arch::state::StateVersion,
        arch::state::CompletionToken token) override { return token; }
    void rotate_slots(arch::backend::BackendStateAccess,
                      arch::state::SlotRotation) override {}
    double compute_diffusion_dt(arch::backend::BackendStateAccess access) override
    {
        ++microphysics_calls;
        return access.block == block ? 1.0 : 2.0;
    }

    arch::state::CompletionToken execute_same_level_exchange(
        std::span<const arch::backend::BackendStateAccess> accesses,
        const amr::SameLevelExchangePlan&, arch::state::StateSlot slot,
        arch::state::StateVersion source_version,
        arch::state::CompletionToken expected) override
    {
        if (!arch::state::is_valid(source_version)
            || !arch::state::is_complete(expected))
            throw std::invalid_argument("invalid fake exchange contract");
        for (const auto& access : accesses) {
            if (!contains(access) || access.slot != slot)
                throw std::invalid_argument("stale fake exchange access");
        }
        ++counters_value.kernel_count;
        return expected;
    }
    void copy_state_slot(arch::backend::BackendStateAccess,
                         arch::backend::BackendStateAccess) override { ++microphysics_calls; }
    arch::state::CompletionToken execute_diffusion_stage(
        arch::backend::BackendStateAccess, const arch::scheduler::RklPlan&,
        const arch::scheduler::RklStageDescriptor&, double, double,
        arch::state::CompletionToken token) override {
        ++microphysics_calls;
        if (incomplete_microphysics) token.state = arch::state::CompletionState::Pending;
        return token;
    }
    arch::backend::BurnExecutionResult execute_burn(
        arch::backend::BackendStateAccess, double dt,
        arch::state::CompletionToken token) override
    {
        ++microphysics_calls;
        if (incomplete_microphysics) token.state = arch::state::CompletionState::Pending;
        return {dt, 0, 0, token};
    }
    void enqueue_materialize_host_current(
        arch::backend::BackendStateAccess, arch::state::StateRegion region,
        arch::backend::HostStateTransferView) override
    {
        record(region, false);
    }
    void enqueue_upload_slot(
        arch::backend::BackendStateAccess, arch::state::StateRegion region,
        arch::backend::HostStateTransferView) override
    {
        record(region, true);
    }
    void quiesce() override
    {
        calls.push_back(30);
        if (fail_quiesce) throw std::runtime_error("injected quiesce failure");
        ++counters_value.stream_sync_count;
    }
    arch::backend::BackendCounters counters() const noexcept override
    {
        ++getter_count;
        auto result = counters_value;
        result.getter_count = getter_count;
        return result;
    }
    void append_trace(arch::backend::BackendTraceRecord record) override
    {
        if (fail_trace) throw std::runtime_error("injected trace failure");
        trace.push_back(record);
    }
    std::span<const arch::backend::BackendTraceRecord>
    trace_snapshot() const noexcept override
    {
        ++getter_count;
        return trace;
    }

    void record(arch::state::StateRegion region, bool upload)
    {
        calls.push_back((upload ? 10 : 20)
                        + static_cast<int>(region));
        ++enqueue_count;
        if (fail_enqueue == enqueue_count)
            throw std::runtime_error("injected enqueue failure");
        if (upload)
            counters_value.bytes_h2d += 64;
        else
            counters_value.bytes_d2h += 64;
    }

    amr::BlockHandle block{{7}, {3}};
    arch::backend::StorageGeneration storage{9};
    amr::BlockHandle second_block{{8}, {3}};
    arch::backend::StorageGeneration second_storage{10};
    std::vector<int> calls;
    int enqueue_count = 0;
    int hydro_dt_calls = 0;
    int microphysics_calls = 0;
    bool incomplete_microphysics = false;
    int hydro_stage_calls = 0;
    int fail_hydro_stage = 0;
    bool incomplete_hydro_stage = false;
    bool wrong_hydro_token = false;
    int fail_enqueue = 0;
    bool fail_quiesce = false;
    bool fail_trace = false;
    mutable std::uint64_t getter_count = 0;
    arch::backend::BackendCounters counters_value{};
    std::vector<arch::backend::BackendTraceRecord> trace;
};
} // namespace

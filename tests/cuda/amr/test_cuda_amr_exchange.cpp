/**
 * @file test_cuda_amr_exchange.cpp
 * @brief Compare CUDA coarse-fine exchange with the CPU transfer path.
 *
 * The host test drives production GPU exchange across dimensions and
 * geometries, then checks the resulting fluid and species fields. The
 * singular-coordinate ghost comparison uses the same Host donor plan.
 */
#include "amr/AMRControl.h"
#include "amr/exchange/BoundaryPlan.h"
#include "amr/exchange/CoarseFineCellPlan.h"
#include "amr/exchange/GhostExchange.h"
#include "cuda/runtime/CudaBackend.h"
#include "cuda/runtime/amr/CudaBackendExchange.h"
#include "driver/runtime/DriverRuntime.h"
#include "driver/schedule/DriverControl.h"
#include "physics/boundary/PhysicalBoundaryHandler.h"
#include "physics/boundary/UserBoundary.h"
#include "physics/eos/IdealGas.h"
#include "../../fixtures/amr/sector_boundary.h"
#include "physics/species/Species.h"

#include <cuda_runtime_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

void require(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

arch::boundary::BoundaryPlan make_boundary_plan(int dimension)
{
    using namespace arch::boundary;
    BoundaryPlanInput input{};
    input.dimension = dimension;
    input.active_extent = {
        amr::BLOCK_NX,
        dimension >= 2 ? amr::BLOCK_NY : 1,
        dimension == 3 ? amr::BLOCK_NZ : 1};
    input.ghost_depth = amr::MAX_NG;
    input.faces.fill(BoundaryType::Inactive);
    for (int axis = 0; axis < dimension; ++axis) {
        input.faces[face_index(
            static_cast<BoundaryAxis>(axis), BoundarySide::Lower)] =
            BoundaryType::Outflow;
        input.faces[face_index(
            static_cast<BoundaryAxis>(axis), BoundarySide::Upper)] =
            BoundaryType::Outflow;
    }
    return arch::boundary::make_boundary_plan(input);
}

arch::cuda::CudaLaunchConfig make_launch_config()
{
    SimConfig config{};
    config.physics.burn.use_burn = false;
    config.physics.diffusion.use_diffusion = false;
    const arch::dispatch::ResolvedExecutionPlan plan{
        arch::dispatch::FluxId::Hllc,
        arch::dispatch::ReconstructionId::Ppm,
        arch::dispatch::LimiterId::MinMod,
        arch::dispatch::TimeIntegratorId::Euler,
        arch::dispatch::EosId::Ideal,
        arch::dispatch::NetworkId::None,
        arch::dispatch::OdeSolverId::None,
        arch::dispatch::LinearSolverId::None,
        arch::dispatch::DiffusionIntegratorId::None};
    return arch::cuda::make_cuda_launch_config(plan, config);
}

arch::backend::HostStateTransferView transfer_view(FluidState& state)
{
    return {
        state.rho.data(), state.mom_u.data(), state.mom_v.data(),
        state.mom_w.data(), state.eng.data(), state.enuc_rate.data(),
        state.mass_fractions.empty() ? nullptr : state.mass_fractions.data(),
        state.rho.size(),
        static_cast<std::size_t>(state.GetNumSpecies()), state.rho.size()};
}

FluidState& state_for(amr::Block& block, arch::state::StateSlot slot)
{
    using arch::state::StateSlot;
    if (slot == StateSlot::Current) return block.fluid_state;
    if (slot == StateSlot::Next) return block.state_next;
    return block.state_scratch;
}

void fill_block(amr::Block& block)
{
    const int total = block.grid.GetTotalSize();
    const double block_seed = 1000.0 * block.level
        + 100.0 * block.logical_x1 + 10.0 * block.logical_x2
        + block.logical_x3;
    for (int index = 0; index < total; ++index) {
        const double value = block_seed + 0.001 * index;
        block.fluid_state.rho[index] = 1.0 + 0.01 * value;
        block.fluid_state.mom_u[index] = 2.0 + 0.02 * value;
        block.fluid_state.mom_v[index] = 3.0 + 0.03 * value;
        block.fluid_state.mom_w[index] = 4.0 + 0.04 * value;
        block.fluid_state.eng[index] = 10.0 + 0.05 * value;
        block.fluid_state.enuc_rate[index] = -2.0 + 0.006 * value;
        block.fluid_state.X(0, index) = 0.2 + 1.0e-5 * value;
        block.fluid_state.X(1, index) = 0.7 - block.fluid_state.X(0, index);
        block.fluid_state.X(2, index) = 0.3;
        block.fluid_state.X(3, index) = 0.0;
    }
    block.state_next = block.fluid_state;
    block.state_scratch = block.fluid_state;
    for (int index = 0; index < total; ++index) {
        block.state_next.rho[index] += 1.0;
        block.state_next.mom_u[index] += 2.0;
        block.state_next.mom_v[index] += 3.0;
        block.state_next.mom_w[index] += 4.0;
        block.state_next.eng[index] += 5.0;
        block.state_next.enuc_rate[index] += 6.0;
        block.state_scratch.rho[index] += 11.0;
        block.state_scratch.mom_u[index] += 12.0;
        block.state_scratch.mom_v[index] += 13.0;
        block.state_scratch.mom_w[index] += 14.0;
        block.state_scratch.eng[index] += 15.0;
        block.state_scratch.enuc_rate[index] += 16.0;
    }
}

struct LeafGrid {
    std::vector<int> level;
    std::vector<std::uint32_t> x;
    std::vector<std::uint32_t> y;
    std::vector<std::uint32_t> z;
};

LeafGrid mixed_corner_grid(int dimension)
{
    LeafGrid result;
    const int children = 1 << dimension;
    result.level.reserve(static_cast<std::size_t>(children * 2 - 1));
    result.x.reserve(result.level.capacity());
    result.y.reserve(result.level.capacity());
    result.z.reserve(result.level.capacity());

    // Refine the lower corner root.  Its children meet coarse neighbours on
    // the positive X/Y/Z faces, so one compact hierarchy covers every active
    // direction and both coarse-to-fine and fine-to-coarse routes.
    for (int child = 0; child < children; ++child) {
        result.level.push_back(1);
        result.x.push_back(static_cast<std::uint32_t>(child & 1));
        result.y.push_back(static_cast<std::uint32_t>(
            dimension >= 2 ? (child >> 1) & 1 : 0));
        result.z.push_back(static_cast<std::uint32_t>(
            dimension == 3 ? (child >> 2) & 1 : 0));
    }
    for (int root = 1; root < children; ++root) {
        result.level.push_back(0);
        result.x.push_back(static_cast<std::uint32_t>(root & 1));
        result.y.push_back(static_cast<std::uint32_t>(
            dimension >= 2 ? (root >> 1) & 1 : 0));
        result.z.push_back(static_cast<std::uint32_t>(
            dimension == 3 ? (root >> 2) & 1 : 0));
    }
    return result;
}

bool close(double left, double right)
{
    const double scale = std::max({1.0, std::abs(left), std::abs(right)});
    return std::abs(left - right) <= 2.0e-13 * scale;
}

void compare_field(const std::vector<double>& expected,
                   const std::vector<double>& actual,
                   std::string_view field, int dimension,
                   arch::state::StateSlot slot, std::size_t block)
{
    require(expected.size() == actual.size(), "AMR exchange field shape drifted");
    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (!close(expected[index], actual[index])) {
            throw std::runtime_error(
                "CUDA AMR exchange mismatch dim=" + std::to_string(dimension)
                + " slot=" + std::to_string(static_cast<int>(slot))
                + " block=" + std::to_string(block)
                + " field=" + std::string(field)
                + " cell=" + std::to_string(index)
                + " expected=" + std::to_string(expected[index])
                + " actual=" + std::to_string(actual[index]));
        }
    }
}

void compare_state(const FluidState& expected, const FluidState& actual,
                   int dimension, arch::state::StateSlot slot,
                   std::size_t block)
{
    compare_field(expected.rho, actual.rho, "rho", dimension, slot, block);
    compare_field(expected.mom_u, actual.mom_u, "mom_u", dimension, slot, block);
    compare_field(expected.mom_v, actual.mom_v, "mom_v", dimension, slot, block);
    compare_field(expected.mom_w, actual.mom_w, "mom_w", dimension, slot, block);
    compare_field(expected.eng, actual.eng, "eng", dimension, slot, block);
    compare_field(expected.enuc_rate, actual.enuc_rate, "enuc", dimension, slot, block);
    compare_field(expected.mass_fractions, actual.mass_fractions, "X",
                  dimension, slot, block);
    for (const double fraction : actual.mass_fractions)
        require(std::isfinite(fraction) && fraction >= 0.0 && fraction <= 1.0,
                "CUDA AMR exchange produced a negative/invalid species");
}

void run_dimension(int dimension, const std::string& geometry)
{
    SimConfig config{};
    config.grid.dim = dimension;
    config.grid.geometry = geometry;
    if (geometry != "cartesian") {
        // An annulus/wedge keeps all ghost volumes positive and away from
        // coordinate singularities. Existing manufactured metric tests cover
        // the poles/origin separately; this fixture targets transfer weights.
        config.grid.x1_min = 1.0;
        config.grid.x1_max = 2.0;
        config.grid.x2_min = 0.4;
        config.grid.x2_max = 0.8;
        config.grid.x3_min = 0.1;
        config.grid.x3_max = 0.5;
    }
    config.grid.nblockx1 = 2;
    config.grid.nblockx2 = dimension >= 2 ? 2 : 0;
    config.grid.nblockx3 = dimension == 3 ? 2 : 0;
    config.grid.amr_max_blocks = 64;
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 1;

    amr::AMRControl control(64, dimension);
    const LeafGrid leaves = mixed_corner_grid(dimension);
    control.tree->LoadLeafGrid(
        config, 4, leaves.level, leaves.x, leaves.y, leaves.z);
    const auto& active = control.tree->GetActiveBlocks();
    require(active.size() == leaves.level.size(),
            "mixed-corner hierarchy leaf count drifted");

    std::vector<amr::BlockHandle> handles;
    std::vector<arch::backend::StorageGeneration> storage;
    handles.reserve(active.size());
    storage.reserve(active.size());
    arch::backend::StorageGenerationIssuer storage_issuer{1000};
    for (std::size_t index = 0; index < active.size(); ++index) {
        handles.push_back({{1000 + index}, {31}});
        storage.push_back(storage_issuer.issue());
        fill_block(control.pool->GetBlock(active[index]));
    }
    control.BindActiveHandles(handles);
    const auto plan = control.ghost_exchange.BuildCoarseFinePlan(
        control.pool, control.tree, dimension, handles);
    require(!plan.operations.empty(),
            "mixed-corner hierarchy produced no coarse-fine exchange");

    const auto boundary = make_boundary_plan(dimension);
    SpeciesManager species;
    species.add_species("light", 1.0, 1.0, 1.4, 1.0);
    species.add_species("heavy", 4.0, 2.0, 1.4, 1.0);
    species.add_species("trace", 12.0, 6.0, 1.4, 1.0);
    species.add_species("zero", 16.0, 8.0, 1.4, 1.0);
    IdealGas eos(1.4, species);
    std::vector<arch::backend::BackendTopologyBinding> bindings;
    bindings.reserve(active.size());
    for (std::size_t index = 0; index < active.size(); ++index) {
        bindings.push_back({
            &control.pool->GetBlock(active[index]), handles[index],
            storage[index], &boundary, arch::boundary::HydroBoundaryView{}});
    }
    auto backend = arch::cuda::make_cuda_backend(
        bindings, 0, make_launch_config(), species, eos);

    const std::array slots{
        arch::state::StateSlot::Current,
        arch::state::StateSlot::Next,
        arch::state::StateSlot::Scratch};
    for (const auto slot : slots) {
        std::vector<arch::backend::BackendStateAccess> accesses;
        accesses.reserve(active.size());
        for (std::size_t index = 0; index < active.size(); ++index) {
            auto& state = state_for(control.pool->GetBlock(active[index]), slot);
            const arch::backend::BackendStateAccess access{
                handles[index], storage[index], slot};
            accesses.push_back(access);
            backend->enqueue_upload_slot(
                access, arch::state::StateRegion::Interior,
                transfer_view(state));
            backend->enqueue_upload_slot(
                access, arch::state::StateRegion::Ghost,
                transfer_view(state));
        }
        const arch::state::CompletionToken completed{
            1, arch::state::CompletionState::Complete};
        const auto before_exchange = backend->counters();
        require(backend->execute_coarse_fine_exchange(
                    accesses, plan, slot, {1}, completed) == completed,
                "CUDA AMR exchange completion token drifted");
        const auto after_exchange = backend->counters();
        const auto compiled = amr::compile_coarse_fine_cell_plan(plan, species.count());
        const auto metadata_bytes = accesses.size() * sizeof(arch::cuda::DeviceExchangeBlock)
            + compiled.transfers.size() * sizeof(arch::cuda::DeviceCoarseFineTransfer);
        require(after_exchange.bytes_h2d - before_exchange.bytes_h2d == metadata_bytes,
                "CUDA coarse-fine metadata uploads are missing from transfer counters");
        require(after_exchange.bytes_d2h - before_exchange.bytes_d2h == sizeof(int)
                    && after_exchange.kernel_count - before_exchange.kernel_count == 2,
                "CUDA coarse-fine exchange must download only its status and launch two kernels");

        const arch::state::SlotRotation expose_slot{
            slot,
            slot == arch::state::StateSlot::Next
                ? arch::state::StateSlot::Current
                : arch::state::StateSlot::Next,
            slot == arch::state::StateSlot::Scratch
                ? arch::state::StateSlot::Current
                : arch::state::StateSlot::Scratch};
        if (slot != arch::state::StateSlot::Current) {
            for (std::size_t index = 0; index < active.size(); ++index) {
                const arch::backend::BackendStateAccess current{
                    handles[index], storage[index],
                    arch::state::StateSlot::Current};
                backend->rotate_slots(current, expose_slot);
            }
        }

        std::vector<FluidState> actual(active.size());
        for (std::size_t index = 0; index < active.size(); ++index) {
            actual[index] = state_for(
                control.pool->GetBlock(active[index]), slot);
            const arch::backend::BackendStateAccess current{
                handles[index], storage[index],
                arch::state::StateSlot::Current};
            backend->enqueue_materialize_host_current(
                current, arch::state::StateRegion::Interior,
                transfer_view(actual[index]));
            backend->enqueue_materialize_host_current(
                current, arch::state::StateRegion::Ghost,
                transfer_view(actual[index]));
        }
        backend->quiesce();
        if (slot != arch::state::StateSlot::Current) {
            for (std::size_t index = 0; index < active.size(); ++index) {
                const arch::backend::BackendStateAccess current{
                    handles[index], storage[index],
                    arch::state::StateSlot::Current};
                backend->rotate_slots(current, expose_slot);
            }
        }

        FluidState amr::Block::* member = &amr::Block::fluid_state;
        if (slot == arch::state::StateSlot::Next)
            member = &amr::Block::state_next;
        else if (slot == arch::state::StateSlot::Scratch)
            member = &amr::Block::state_scratch;
        control.ghost_exchange.ExecuteCoarseFinePlan(
            plan, control.pool, control.tree, dimension, member, handles);
        for (std::size_t index = 0; index < active.size(); ++index) {
            compare_state(
                state_for(control.pool->GetBlock(active[index]), slot),
                actual[index], dimension, slot, index);
        }

        if (slot == arch::state::StateSlot::Current) {
            // Exercise the public backend boundary, not only the kernel:
            // device status download, quiesce, exception propagation, and
            // whole-plan rejection must leave every destination unchanged.
            auto rejection_snapshot = actual;
            bool poisoned_coarse = false;
            for (std::size_t index = 0; index < active.size(); ++index) {
                auto& state = rejection_snapshot[index];
                // Different block constants make a mistaken partial scatter
                // observable even when earlier exchanges were idempotent.
                std::fill(state.mom_u.begin(), state.mom_u.end(),
                          -12345.0 - static_cast<double>(index));
                if (!poisoned_coarse
                    && control.pool->GetBlock(active[index]).level == 0) {
                    std::fill(state.rho.begin(), state.rho.end(), 0.0);
                    poisoned_coarse = true;
                }
                backend->enqueue_upload_slot(
                    accesses[index], arch::state::StateRegion::Interior,
                    transfer_view(state));
                backend->enqueue_upload_slot(
                    accesses[index], arch::state::StateRegion::Ghost,
                    transfer_view(state));
            }
            require(poisoned_coarse, "invalid-density test has no coarse source");
            bool rejected = false;
            try {
                static_cast<void>(backend->execute_coarse_fine_exchange(
                    accesses, plan, slot, {1}, completed));
            } catch (const std::runtime_error& error) {
                rejected = std::string_view(error.what())
                    == amr::prolongation_math::invalid_prolongation_density_message();
            }
            require(rejected,
                    "CUDA backend did not propagate shared invalid-density error");

            auto after_rejection = rejection_snapshot;
            for (std::size_t index = 0; index < active.size(); ++index) {
                backend->enqueue_materialize_host_current(
                    accesses[index], arch::state::StateRegion::Interior,
                    transfer_view(after_rejection[index]));
                backend->enqueue_materialize_host_current(
                    accesses[index], arch::state::StateRegion::Ghost,
                    transfer_view(after_rejection[index]));
            }
            backend->quiesce();
            for (std::size_t index = 0; index < active.size(); ++index) {
                const auto& before = rejection_snapshot[index];
                const auto& after = after_rejection[index];
                require(before.rho == after.rho && before.mom_u == after.mom_u
                            && before.mom_v == after.mom_v && before.mom_w == after.mom_w
                            && before.eng == after.eng && before.enuc_rate == after.enuc_rate
                            && before.mass_fractions == after.mass_fractions,
                        "CUDA backend partially scattered a rejected AMR plan");
                // Restore Current before exercising the other slot routes.
                backend->enqueue_upload_slot(
                    accesses[index], arch::state::StateRegion::Interior,
                    transfer_view(actual[index]));
                backend->enqueue_upload_slot(
                    accesses[index], arch::state::StateRegion::Ghost,
                    transfer_view(actual[index]));
            }
            // Upload views refer to local vectors; complete before destroying
            // their storage or continuing into another slot's transaction.
            backend->quiesce();
            std::cout << "CUDA_AMR_REJECTION_PASS dimension=" << dimension << '\n';
        }
    }

    std::cout << "CUDA_AMR_EXCHANGE_PASS dimension=" << dimension
              << " geometry=" << geometry
              << " blocks=" << active.size()
              << " operations=" << plan.operations.size() << '\n';
}

/** Compare the production device seam with the shared Host ghost oracle. */
void run_coordinate_seam(int dimension, const std::string& geometry)
{
    SimConfig config{};
    config.grid.dim = dimension;
    config.grid.geometry = geometry;
    config.grid.x1_min = 0.;
    config.grid.x1_max = 1.;
    config.grid.x2_min = 0.;
    config.grid.x2_max = dimension == 2 ? 2. * std::acos(-1.) : std::acos(-1.);
    config.grid.x3_min = 0.;
    config.grid.x3_max = 2. * std::acos(-1.);
    config.grid.nblockx1 = 1;
    config.grid.nblockx2 = dimension == 2 ? 2 : 1;
    config.grid.nblockx3 = dimension == 3 ? 2 : 0;
    config.grid.amr_max_blocks = 16;
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 0;

    amr::AMRControl control(16, dimension);
    const std::vector<int> level{0, 0};
    const std::vector<std::uint32_t> x{0, 0};
    const std::vector<std::uint32_t> y{0, static_cast<std::uint32_t>(dimension == 2)};
    const std::vector<std::uint32_t> z{0, static_cast<std::uint32_t>(dimension == 3)};
    control.tree->LoadLeafGrid(config, 2, level, x, y, z);
    const auto& active = control.tree->GetActiveBlocks();
    require(active.size() == 2, "coordinate seam fixture lost a leaf");
    const auto plan = amr::make_coordinate_seam_plan(
        control.pool, active, dimension);
    require(!plan.transfers.empty(),
            "coordinate seam fixture did not reach a singular face");
    bool crossed_block = false;
    for (const auto& transfer : plan.transfers)
        crossed_block |= transfer.source_id != transfer.destination_id;
    require(crossed_block,
            "coordinate seam fixture did not cross the azimuth blocks");

    SpeciesManager species;
    species.add_species("light", 1.0, 1.0, 1.4, 1.0);
    species.add_species("heavy", 4.0, 2.0, 1.4, 1.0);
    IdealGas eos(1.4, species);
    const auto boundary = make_boundary_plan(dimension);
    std::vector<amr::BlockHandle> handles;
    std::vector<arch::backend::StorageGeneration> storage;
    std::vector<arch::backend::BackendTopologyBinding> bindings;
    arch::backend::StorageGenerationIssuer issuer{3000};
    for (std::size_t index = 0; index < active.size(); ++index) {
        auto& block = control.pool->GetBlock(active[index]);
        auto& state = block.fluid_state;
        for (int cell = 0; cell < block.grid.GetTotalSize(); ++cell) {
            const double value = 0.001 * cell + 0.1 * index;
            state.rho[cell] = 1. + value;
            state.mom_u[cell] = 0.2 + value;
            state.mom_v[cell] = 0.3 + value;
            state.mom_w[cell] = 0.4 + value;
            state.eng[cell] = 30. + value;
            state.enuc_rate[cell] = 0.5 + value;
            state.X(0, cell) = 0.25;
            state.X(1, cell) = 0.75;
        }
        handles.push_back({{3000 + index}, {43}});
        storage.push_back(issuer.issue());
        bindings.push_back({&block, handles.back(), storage.back(), &boundary});
    }
    auto backend = arch::cuda::make_cuda_backend(
        bindings, 0, make_launch_config(), species, eos);
    std::vector<arch::backend::BackendStateAccess> accesses;
    for (std::size_t index = 0; index < active.size(); ++index) {
        const arch::backend::BackendStateAccess access{
            handles[index], storage[index], arch::state::StateSlot::Current};
        accesses.push_back(access);
        auto& state = control.pool->GetBlock(active[index]).fluid_state;
        backend->enqueue_upload_slot(access, arch::state::StateRegion::Interior,
                                     transfer_view(state));
        backend->enqueue_upload_slot(access, arch::state::StateRegion::Ghost,
                                     transfer_view(state));
    }
    const arch::state::CompletionToken completed{
        1, arch::state::CompletionState::Complete};
    const auto before = backend->counters();
    require(backend->execute_coordinate_seam_exchange(
                accesses, active, plan, arch::state::StateSlot::Current,
                {1}, completed) == completed,
            "CUDA coordinate seam completion token drifted");
    const auto after = backend->counters();
    require(after.bytes_d2h - before.bytes_d2h == sizeof(int)
                && after.kernel_count - before.kernel_count == 1,
            "CUDA coordinate seam must download one status and launch one kernel");

    std::vector<FluidState> actual(active.size());
    for (std::size_t index = 0; index < active.size(); ++index) {
        actual[index] = control.pool->GetBlock(active[index]).fluid_state;
        backend->enqueue_materialize_host_current(
            accesses[index], arch::state::StateRegion::Interior,
            transfer_view(actual[index]));
        backend->enqueue_materialize_host_current(
            accesses[index], arch::state::StateRegion::Ghost,
            transfer_view(actual[index]));
    }
    backend->quiesce();
    amr::execute_coordinate_seam_plan(
        plan, control.pool, &amr::Block::fluid_state);
    for (std::size_t index = 0; index < active.size(); ++index)
        compare_state(control.pool->GetBlock(active[index]).fluid_state,
                      actual[index], dimension,
                      arch::state::StateSlot::Current, index);
    std::cout << "CUDA_COORDINATE_SEAM_PASS dimension=" << dimension
              << " geometry=" << geometry
              << " ghosts=" << plan.transfers.size() << '\n';
}

void run_full_pipeline_corner_parity(int dimension)
{
    SimConfig config{};
    config.grid.dim = dimension;
    config.grid.geometry = "cartesian";
    config.grid.nblockx1 = 2;
    config.grid.nblockx2 = 2;
    config.grid.nblockx3 = dimension == 3 ? 2 : 0;
    config.grid.x1l_boundary_type = config.grid.x1r_boundary_type = "periodic";
    config.grid.x2l_boundary_type = config.grid.x2r_boundary_type = "periodic";
    config.grid.x3l_boundary_type = config.grid.x3r_boundary_type = "periodic";
    config.grid.amr_max_blocks = 64;
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 1;

    amr::AMRControl control(64, dimension);
    const LeafGrid leaves = mixed_corner_grid(dimension);
    control.tree->LoadLeafGrid(
        config, 4, leaves.level, leaves.x, leaves.y, leaves.z);
    const auto& active = control.tree->GetActiveBlocks();

    std::vector<amr::BlockHandle> handles;
    std::vector<arch::backend::StorageGeneration> storage;
    arch::backend::StorageGenerationIssuer storage_issuer{3000};
    for (std::size_t index = 0; index < active.size(); ++index) {
        handles.push_back({{3000 + index}, {41}});
        storage.push_back(storage_issuer.issue());
        auto& block = control.pool->GetBlock(active[index]);
        fill_block(block);
        // Poison all ghost halos (including 2D corners, 3D edges, and 3D corners)
        // with distinct negative sentinels before running the full pipeline.
        const auto& g = block.grid;
        for (int k = 0; k < g.GetTotalZ(); ++k) {
            for (int j = 0; j < g.GetTotalY(); ++j) {
                for (int i = 0; i < g.GetTotalX(); ++i) {
                    if (i >= g.Is() && i < g.Ie()
                        && j >= g.Js() && j < g.Je()
                        && k >= g.Ks() && k < g.Ke()) {
                        continue;
                    }
                    const int c = g.GetIndex(i, j, k);
                    block.fluid_state.rho[c] = -77.0 - static_cast<double>(index);
                    block.fluid_state.mom_u[c] = -88.0 - static_cast<double>(index);
                    block.fluid_state.mom_v[c] = -99.0 - static_cast<double>(index);
                    block.fluid_state.mom_w[c] = -111.0 - static_cast<double>(index);
                    block.fluid_state.eng[c] = -222.0 - static_cast<double>(index);
                }
            }
        }
    }
    control.BindActiveHandles(handles);

    const auto boundary = make_boundary_plan(dimension);
    SpeciesManager species;
    species.add_species("light", 1.0, 1.0, 1.4, 1.0);
    species.add_species("heavy", 4.0, 2.0, 1.4, 1.0);
    species.add_species("trace", 12.0, 6.0, 1.4, 1.0);
    species.add_species("zero", 16.0, 8.0, 1.4, 1.0);
    IdealGas eos(1.4, species);

    std::vector<arch::backend::BackendTopologyBinding> bindings;
    std::vector<arch::backend::BackendStateAccess> accesses;
    bindings.reserve(active.size());
    accesses.reserve(active.size());
    for (std::size_t index = 0; index < active.size(); ++index) {
        auto& block = control.pool->GetBlock(active[index]);
        bindings.push_back({
            &block, handles[index], storage[index], &boundary,
            arch::boundary::HydroBoundaryView{}});
        accesses.push_back({
            handles[index], storage[index], arch::state::StateSlot::Current});
    }
    auto backend = arch::cuda::make_cuda_backend(
        bindings, 0, make_launch_config(), species, eos);
    for (std::size_t index = 0; index < active.size(); ++index) {
        auto& state = control.pool->GetBlock(active[index]).fluid_state;
        backend->enqueue_upload_slot(
            accesses[index], arch::state::StateRegion::Interior, transfer_view(state));
        backend->enqueue_upload_slot(
            accesses[index], arch::state::StateRegion::Ghost, transfer_view(state));
    }

    const auto& plans = control.ghost_exchange.GetPlans(
        control.pool, control.tree, dimension, handles);
    require(plans.same_level_corners.size() == plans.same_level.size(),
            "2D/3D mixed-level exchange did not populate same_level_corners");

    const arch::state::CompletionToken token{1, arch::state::CompletionState::Complete};
    for (std::size_t group = 0; group < plans.same_level.size(); ++group) {
        std::vector<arch::backend::BackendStateAccess> level_accesses;
        for (const auto idx : plans.level_indices[group])
            level_accesses.push_back(accesses[idx]);
        require(backend->execute_same_level_exchange(
                    level_accesses, plans.same_level[group],
                    arch::state::StateSlot::Current, {1}, token) == token,
                "CUDA same_level phase failed");
    }
    require(backend->execute_coarse_fine_exchange(
                accesses, plans.coarse_fine,
                arch::state::StateSlot::Current, {1}, token) == token,
            "CUDA coarse_fine phase failed");
    for (std::size_t group = 0; group < plans.same_level_corners.size(); ++group) {
        std::vector<arch::backend::BackendStateAccess> level_accesses;
        for (const auto idx : plans.level_indices[group])
            level_accesses.push_back(accesses[idx]);
        require(backend->execute_same_level_exchange(
                    level_accesses, plans.same_level_corners[group],
                    arch::state::StateSlot::Current, {1}, token) == token,
                "CUDA same_level_corners phase failed");
    }

    std::vector<FluidState> actual(active.size());
    for (std::size_t index = 0; index < active.size(); ++index) {
        actual[index] = control.pool->GetBlock(active[index]).fluid_state;
        backend->enqueue_materialize_host_current(
            accesses[index], arch::state::StateRegion::Interior, transfer_view(actual[index]));
        backend->enqueue_materialize_host_current(
            accesses[index], arch::state::StateRegion::Ghost, transfer_view(actual[index]));
    }
    backend->quiesce();

    control.ghost_exchange.ExecuteExchange(
        control.pool, control.tree, dimension, &amr::Block::fluid_state, handles);

    for (std::size_t index = 0; index < active.size(); ++index) {
        const auto& block = control.pool->GetBlock(active[index]);
        const auto& g = block.grid;
        for (int k = 0; k < g.GetTotalZ(); ++k) {
            for (int j = 0; j < g.GetTotalY(); ++j) {
                for (int i = 0; i < g.GetTotalX(); ++i) {
                    const int c = g.GetIndex(i, j, k);
                    require(block.fluid_state.rho[c] > 0.0,
                            "periodic mixed-corner halo retained poisoned sentinel");
                }
            }
        }
        compare_state(block.fluid_state, actual[index], dimension,
                      arch::state::StateSlot::Current, index);
    }
}

void run_sector_corners(amr::test::Sector sector)
{
    const auto config = amr::test::sector_config(sector);
    const int dim = config.grid.dim;
    amr::AMRControl control(12, dim);
    amr::test::seed_sector(control, config);
    SpeciesManager species;
    species.add_species("light", 1., 1., 1.4, 1.);
    species.add_species("heavy", 4., 2., 1.4, 1.);
    IdealGas eos(1.4,species);
    RunState start{};
    start.repairs.reset(2);
    SimulationController clock(config, start);
    BCHandler bc(config);
    bc.bind(eos, species);
    arch::driver::DriverRuntime runtime(control, bc, config, species, clock);
    runtime.initialize_topology();
    const auto bindings = runtime.prepare_backend_bindings();
    runtime.install_backend(arch::cuda::make_cuda_backend(bindings, 0, make_launch_config(), species, eos));
    runtime.upload_initial_state();
    auto context = runtime.stage_context();
    arch::scheduler::publish_completed_interior(context,runtime.handles(),arch::state::StateSlot::Current);
    const auto before = runtime.backend()->counters().kernel_count;
    runtime.materialize_current_for_host();
    require(runtime.backend()->counters().kernel_count > before, "sector test skipped GPU exchange");
    amr::test::check_sector_corner(control, sector);
    std::cout << "CUDA_SECTOR_CORNER_PASS dim=" << dim << " sector=" << static_cast<int>(sector) << '\n';
}

void run_wall_corner_and_curvilinear_seam_runtime_parity()
{
    // 1. 2D & 3D coarse-fine x physical outer wall (Reflecting, Outflow, and User
    // in both Hydro and Diffusion purposes) Host vs CUDA DriverRuntime parity.
    for (const int dim : {2, 3}) {
        for (const std::string wall_type : {"reflecting", "outflow", "user"}) {
            SimConfig cfg{};
            cfg.grid.dim = dim;
            cfg.grid.geometry = "cartesian";
            cfg.grid.nblockx1 = 2;
            cfg.grid.nblockx2 = 1;
            cfg.grid.nblockx3 = dim == 3 ? 1 : 0;
            cfg.grid.x1_min = 0.0; cfg.grid.x1_max = 2.0;
            cfg.grid.x2_min = 0.0; cfg.grid.x2_max = 1.0;
            cfg.grid.x3_min = 0.0; cfg.grid.x3_max = 1.0;
            cfg.grid.amr_max_blocks = 32;
            cfg.grid.x1l_boundary_type = cfg.grid.x1r_boundary_type = "outflow";
            cfg.grid.x2l_boundary_type = "outflow";
            cfg.grid.x2r_boundary_type = wall_type;
            cfg.grid.x3l_boundary_type = "outflow";
            cfg.grid.x3r_boundary_type = dim == 3 ? wall_type : "periodic";
            cfg.amr.lrefinemin = 0;
            cfg.amr.lrefinemax = 1;
            cfg.numerics.sml_rho = 1.0e-24;
            cfg.numerics.min_eint = 1.0e-14;
            cfg.numerics.max_eint = 1.0e10;
            cfg.physics.diffusion.use_diffusion = true;
            cfg.physics.diffusion.use_viscous_diffusion = true;
            cfg.physics.diffusion.use_thermal_diffusion = true;
            cfg.physics.diffusion.nu_visc = 0.05;
            cfg.physics.diffusion.alpha_therm = 0.02;
            cfg.physics.diffusion.integrator = "RKL2";

            SpeciesManager species;
            species.add_species("light", 1.0, 1.0, 1.4, 1.0);
            species.add_species("heavy", 4.0, 2.0, 1.4, 1.0);
            IdealGas eos(1.4, species);

            arch::boundary::ResolvedUserBoundaries callbacks;
            if (wall_type == "user") {
                callbacks.identity = "cuda-coarse-fine-wall-corner-user-bc";
                callbacks.physical =
                    [](const arch::boundary::PhysicalBoundaryContext& ctx) {
                        arch::boundary::PhysicalBoundaryData out;
                        if (ctx.purpose == arch::boundary::BoundaryPurpose::Hydro) {
                            auto wall = ctx.interior;
                            if (ctx.axis == arch::boundary::BoundaryAxis::X2)
                                wall.v = -ctx.interior.v;
                            if (ctx.axis == arch::boundary::BoundaryAxis::X3)
                                wall.w = -ctx.interior.w;
                            out.hydro = std::move(wall);
                        } else if (ctx.purpose == arch::boundary::BoundaryPurpose::Diffusion) {
                            out.temperature = {arch::boundary::ScalarBoundaryKind::Value, 400.0};
                            out.velocity[0] = {arch::boundary::ScalarBoundaryKind::NormalGradient, 0.0};
                            out.velocity[1] = {arch::boundary::ScalarBoundaryKind::Value, 0.0};
                        }
                        return out;
                    };
            }

            const auto init_control = [&](amr::AMRControl& ctrl) {
                std::vector<int> lv;
                std::vector<std::uint32_t> lx, ly, lz;
                const int cz_max = dim == 3 ? 2 : 1;
                for (int ck = 0; ck < cz_max; ++ck)
                    for (int cj = 0; cj < 2; ++cj)
                        for (int ci = 0; ci < 2; ++ci) {
                            lv.push_back(1);
                            lx.push_back(static_cast<std::uint32_t>(ci));
                            ly.push_back(static_cast<std::uint32_t>(cj));
                            lz.push_back(static_cast<std::uint32_t>(ck));
                        }
                lv.push_back(0);
                lx.push_back(1); ly.push_back(0); lz.push_back(0);
                ctrl.tree->LoadLeafGrid(cfg, 2, lv, lx, ly, lz);
                ctrl.flux_register.EnsureSpecies(2);
                for (const int id : ctrl.tree->GetActiveBlocks()) {
                    auto& b = ctrl.pool->GetBlock(id);
                    const auto& g = b.grid;
                    const double ux = (b.level == 0) ? 2.0 : 1.0;
                    const double x0 = (b.level == 0) ? 0.25 : 0.75;
                    b.fluid_state.stage_repairs.reset(2);
                    std::fill(b.fluid_state.rho.begin(), b.fluid_state.rho.end(), -333.0);
                    for (int k = g.Ks(); k < g.Ke(); ++k)
                        for (int j = g.Js(); j < g.Je(); ++j)
                            for (int i = g.Is(); i < g.Ie(); ++i) {
                                const int c = g.GetIndex(i, j, k);
                                b.fluid_state.set(c, {1.0, ux, 0.0, 0.0, 10.0 + 0.5 * ux * ux});
                                b.fluid_state.enuc_rate[c] = 0.0;
                                b.fluid_state.X(0, c) = x0;
                                b.fluid_state.X(1, c) = 1.0 - x0;
                            }
                }
            };

            amr::AMRControl host_ctrl(32, dim), cuda_ctrl(32, dim);
            init_control(host_ctrl);
            init_control(cuda_ctrl);

            RunState hs{}, cs{};
            hs.repairs.reset(2); cs.repairs.reset(2);
            hs.time = cs.time = 0.5;
            SimulationController h_sc(cfg, hs), c_sc(cfg, cs);
            BCHandler h_bc(cfg, callbacks), c_bc(cfg, callbacks);
            h_bc.bind(eos, species);
            c_bc.bind(eos, species);

            arch::driver::DriverRuntime h_rt(host_ctrl, h_bc, cfg, species, h_sc, callbacks);
            arch::driver::DriverRuntime c_rt(cuda_ctrl, c_bc, cfg, species, c_sc, callbacks);
            h_rt.initialize_topology();
            c_rt.initialize_topology();

            auto base_launch = make_launch_config();
            base_launch.plan.diffusion_integrator = arch::dispatch::DiffusionIntegratorId::Rkl2;
            const auto launch = arch::cuda::make_cuda_launch_config(base_launch.plan, cfg);
            const auto bindings = c_rt.prepare_backend_bindings();
            c_rt.install_backend(
                arch::cuda::make_cuda_backend(bindings, 0, launch, species, eos));
            c_rt.upload_initial_state();

            for (const auto purpose : {arch::boundary::BoundaryPurpose::Hydro,
                                       arch::boundary::BoundaryPurpose::Diffusion}) {
                // Poison both Host and Device ghosts and publish a new Device interior
                // version so ensure_fluid_ghosts MUST execute the real GPU pipeline!
                const auto& c_act = cuda_ctrl.tree->GetActiveBlocks();
                for (std::size_t idx = 0; idx < c_act.size(); ++idx) {
                    auto& b = cuda_ctrl.pool->GetBlock(c_act[idx]);
                    const auto& g = b.grid;
                    for (int k = 0; k < g.GetTotalZ(); ++k)
                        for (int j = 0; j < g.GetTotalY(); ++j)
                            for (int i = 0; i < g.GetTotalX(); ++i) {
                                if (i >= g.Is() && i < g.Ie()
                                    && j >= g.Js() && j < g.Je()
                                    && k >= g.Ks() && k < g.Ke()) continue;
                                const int c = g.GetIndex(i, j, k);
                                b.fluid_state.rho[c] = -888.0;
                                b.fluid_state.mom_u[c] = -888.0;
                            }
                    c_rt.backend()->enqueue_upload_slot(
                        c_rt.backend_access(idx, arch::state::StateSlot::Current),
                        arch::state::StateRegion::Ghost, transfer_view(b.fluid_state));
                }
                c_rt.backend()->quiesce();
                auto dev_ctx = c_rt.stage_context();
                const auto witness = dev_ctx.clock.next_publication();
                for (const auto h : c_rt.handles()) {
                    dev_ctx.ledger.publish_interior(
                        {h, arch::state::StateSlot::Current},
                        arch::state::ExecutionSide::Device,
                        witness.version, witness.completion);
                }

                const auto before_kernels = c_rt.backend()->counters().kernel_count;
                h_rt.ensure_fluid_ghosts(arch::state::StateSlot::Current, 0.5, purpose);
                c_rt.ensure_fluid_ghosts(arch::state::StateSlot::Current, 0.5, purpose);
                require(c_rt.backend()->counters().kernel_count > before_kernels,
                        "CUDA wall-corner test did not launch device boundary/exchange kernels");
                c_bc.configure_stage(0.5, purpose);
                c_rt.materialize_current_for_host();

                const auto& h_act = host_ctrl.tree->GetActiveBlocks();
                for (std::size_t idx = 0; idx < h_act.size(); ++idx) {
                    compare_state(host_ctrl.pool->GetBlock(h_act[idx]).fluid_state,
                                  cuda_ctrl.pool->GetBlock(c_act[idx]).fluid_state,
                                  dim, arch::state::StateSlot::Current, idx);
                }
            }
        }
    }

    // 2. Cylindrical 2D (r, z) rigid-body rotation u_phi = Omega * r across r = 0
    // with axial coarse-fine interface: Host vs CUDA DriverRuntime parity.
    {
        SimConfig cfg{};
        cfg.grid.dim = 2;
        cfg.grid.geometry = "cylindrical";
        cfg.grid.nblockx1 = 1;
        cfg.grid.nblockx2 = 2;
        cfg.grid.nblockx3 = 0;
        cfg.grid.x1_min = 0.0; cfg.grid.x1_max = 2.0;
        cfg.grid.x2_min = 0.0; cfg.grid.x2_max = 2.0;
        cfg.grid.amr_max_blocks = 16;
        cfg.grid.x1l_boundary_type = "reflecting";
        cfg.grid.x1r_boundary_type = "outflow";
        cfg.grid.x2l_boundary_type = "outflow";
        cfg.grid.x2r_boundary_type = "outflow";
        cfg.amr.lrefinemin = 0;
        cfg.amr.lrefinemax = 1;
        cfg.numerics.sml_rho = 1.0e-24;
        cfg.numerics.min_eint = 1.0e-14;
        cfg.numerics.max_eint = 1.0e10;

        SpeciesManager species;
        species.add_species("light", 1.0, 1.0, 1.4, 1.0);
        species.add_species("heavy", 4.0, 2.0, 1.4, 1.0);
        IdealGas eos(1.4, species);

        const auto init_cyl = [&](amr::AMRControl& ctrl) {
            ctrl.tree->LoadLeafGrid(
                cfg, 2, {1, 1, 1, 1, 0}, {0, 1, 0, 1, 0},
                {0, 0, 1, 1, 1}, {0, 0, 0, 0, 0});
            ctrl.flux_register.EnsureSpecies(2);
            for (const int id : ctrl.tree->GetActiveBlocks()) {
                auto& b = ctrl.pool->GetBlock(id);
                const auto& g = b.grid;
                b.fluid_state.stage_repairs.reset(2);
                std::fill(b.fluid_state.rho.begin(), b.fluid_state.rho.end(), -444.0);
                for (int j = g.Js(); j < g.Je(); ++j)
                    for (int i = g.Is(); i < g.Ie(); ++i) {
                        const double r = g.GetCellCenterX(i);
                        const int c = g.GetIndex(i, j, 0);
                        b.fluid_state.set(c, {2.0, -0.4 * r, 0.8, 3.0 * r, 30.0});
                        b.fluid_state.enuc_rate[c] = 0.25;
                        b.fluid_state.X(0, c) = 0.6;
                        b.fluid_state.X(1, c) = 0.4;
                    }
            }
        };

        amr::AMRControl host_ctrl(16, 2), cuda_ctrl(16, 2);
        init_cyl(host_ctrl);
        init_cyl(cuda_ctrl);

        RunState hs{}, cs{};
        hs.repairs.reset(2); cs.repairs.reset(2);
        SimulationController h_sc(cfg, hs), c_sc(cfg, cs);
        BCHandler h_bc(cfg), c_bc(cfg);
        h_bc.bind(eos, species);
        c_bc.bind(eos, species);

        arch::driver::DriverRuntime h_rt(host_ctrl, h_bc, cfg, species, h_sc);
        arch::driver::DriverRuntime c_rt(cuda_ctrl, c_bc, cfg, species, c_sc);
        h_rt.initialize_topology();
        c_rt.initialize_topology();
        const auto bindings = c_rt.prepare_backend_bindings();
        c_rt.install_backend(
            arch::cuda::make_cuda_backend(bindings, 0, make_launch_config(), species, eos));
        c_rt.upload_initial_state();

        const auto& c_act = cuda_ctrl.tree->GetActiveBlocks();
        for (std::size_t idx = 0; idx < c_act.size(); ++idx) {
            auto& b = cuda_ctrl.pool->GetBlock(c_act[idx]);
            const auto& g = b.grid;
            for (int j = 0; j < g.GetTotalY(); ++j)
                for (int i = 0; i < g.GetTotalX(); ++i) {
                    if (i >= g.Is() && i < g.Ie() && j >= g.Js() && j < g.Je()) continue;
                    const int c = g.GetIndex(i, j, 0);
                    b.fluid_state.rho[c] = -999.0;
                    b.fluid_state.mom_w[c] = -999.0;
                }
            c_rt.backend()->enqueue_upload_slot(
                c_rt.backend_access(idx, arch::state::StateSlot::Current),
                arch::state::StateRegion::Ghost, transfer_view(b.fluid_state));
        }
        c_rt.backend()->quiesce();
        auto dev_ctx = c_rt.stage_context();
        const auto witness = dev_ctx.clock.next_publication();
        for (const auto h : c_rt.handles()) {
            dev_ctx.ledger.publish_interior(
                {h, arch::state::StateSlot::Current},
                arch::state::ExecutionSide::Device,
                witness.version, witness.completion);
        }

        const auto before_kernels = c_rt.backend()->counters().kernel_count;
        h_rt.ensure_fluid_ghosts(arch::state::StateSlot::Current, 0.0,
                                 arch::boundary::BoundaryPurpose::Hydro);
        c_rt.ensure_fluid_ghosts(arch::state::StateSlot::Current, 0.0,
                                 arch::boundary::BoundaryPurpose::Hydro);
        require(c_rt.backend()->counters().kernel_count > before_kernels,
                "CUDA cylindrical seam test did not launch device kernels");
        c_rt.materialize_current_for_host();

        const auto& h_act = host_ctrl.tree->GetActiveBlocks();
        for (std::size_t idx = 0; idx < h_act.size(); ++idx) {
            compare_state(host_ctrl.pool->GetBlock(h_act[idx]).fluid_state,
                          cuda_ctrl.pool->GetBlock(c_act[idx]).fluid_state,
                          2, arch::state::StateSlot::Current, idx);
        }
    }
}

} // namespace

int main()
{
    int device_count = 0;
    const cudaError_t probe = cudaGetDeviceCount(&device_count);
    if (probe == cudaErrorNoDevice || probe == cudaErrorInsufficientDriver
        || (probe == cudaSuccess && device_count == 0)) {
        std::cout << "SKIP: CUDA runtime device unavailable\n";
        static_cast<void>(cudaGetLastError());
        return 77;
    }
    try {
        if (probe != cudaSuccess)
            throw std::runtime_error(cudaGetErrorString(probe));
        for (const std::string geometry : {"cartesian", "cylindrical", "spherical"})
            for (int dimension = 1; dimension <= 3; ++dimension)
                run_dimension(dimension, geometry);
        // The matrix above checks retired cylindrical two-dimensional topology rejection.
        run_coordinate_seam(3, "cylindrical");
        run_coordinate_seam(3, "spherical");
        run_full_pipeline_corner_parity(2);
        run_full_pipeline_corner_parity(3);
        run_wall_corner_and_curvilinear_seam_runtime_parity();
        for (const auto sector : amr::test::sectors) run_sector_corners(sector);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}

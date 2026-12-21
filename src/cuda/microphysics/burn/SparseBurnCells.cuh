/**
 * @file SparseBurnCells.cuh
 * @brief Device packing and commit around the shared sparse ODE executor.
 * DriverBurn remains the sole source of activation/composition/energy physics.
 * Workflow:
 * 1. Receive active burning cells and their device EOS/network views.
 * 2. Batch shared stiff-network or ODE work in device memory.
 * 3. Return accepted chemistry and failure reports to the backend.
 */
#pragma once

#include "cuda/microphysics/burn/SparseOdeBatch.cuh"
#include "cuda/common/CudaCommon.cuh"
#include "cuda/hydro/GridGeometryAdapter.cuh"
#include "driver/stages/DriverBurnPolicy.h"

namespace arch::cuda {
struct SparseBurnCellRecord
{
    FluidVector fluid{};
    DriverBurn::BurnCellPreparation prepared{};
    DriverBurn::BurnCellDisposition disposition = DriverBurn::BurnCellDisposition::BurnDisabled;
};

namespace sparse_burn_detail {
template <class Network, template <class, class, class> class Solver, class Eos>
__global__ void prepare_sparse_shock_mask_kernel(
    SparseOdeBatchView<Network, Solver> batch,
    DeviceStateView state, DeviceGridView grid, int first, int count,
    Eos eos, int* statuses)
{
    const int lane = blockIdx.x * blockDim.x + threadIdx.x;
    if (lane >= count) return;
    const int linear = first + lane;
    const int nx = grid.ie - grid.is;
    const int ny = grid.je - grid.js;
    const int i = grid.is + linear % nx;
    const int j = grid.js + (linear / nx) % ny;
    const int k = grid.ks + linear / (nx * ny);
    const int center_index = grid.index(i, j, k);
    const auto geometry = make_grid_geometry_view(grid);
    const double volume = GridMetrics::CellVolume(geometry, i, j, k);
    const int strides[3]{1, grid.stride_y, grid.stride_z};
    double* species_scratch = batch.states + static_cast<std::size_t>(lane) * Network::ODE_NEQ;
    const bool suppressed = DriverBurn::evaluate_cell_shock_suppression(
        grid.dim, Network::NUM_SPECIES, center_index, strides, volume,
        [&](int idx) { return state.load(idx); },
        [&](int idx, double* out) {
            for (int s = 0; s < Network::NUM_SPECIES; ++s)
                out[s] = state.species(s, idx);
        },
        species_scratch, eos,
        [&](int axis, bool upper) {
            return GridMetrics::FaceArea(geometry, axis, i, j, k, upper);
        });
    statuses[linear] = suppressed ? 1 : 0;
}

template <class Network, template <class, class, class> class Solver, class Eos>
__global__ void prepare_cells(
    SparseOdeBatchView<Network, Solver> batch, SparseBurnCellRecord* records,
    DeviceStateView state, DeviceGridView grid, int first, int count,
    double burn_dt, Eos eos, BurnConfigView config, arch::state::Bounds bounds,
    const int* shock_mask = nullptr)
{
    (void)bounds;
    const int lane = blockIdx.x * blockDim.x + threadIdx.x;
    if (lane >= count) return;
    int* const eos_status = batch.eos_statuses == nullptr ? nullptr : batch.eos_statuses + lane;
    if (eos_status != nullptr) *eos_status = 0;
    const auto checked_eos = bind_device_eos_status(eos, eos_status);
    const int cell = grid.active_cell(first + lane);
    auto& record = records[lane];
    record.fluid = state.load(cell);
    record.prepared = {};
    record.disposition = DriverBurn::BurnCellDisposition::BurnDisabled;
    double* packed = batch.states + static_cast<std::size_t>(lane) * Network::ODE_NEQ;
    for (int species = 0; species < Network::NUM_SPECIES; ++species)
        packed[species] = state.species(species, cell);
    // Reused lanes must not retain a preceding cell's signed loss integral.
    for (int index = Network::NUM_SPECIES; index < Network::ODE_NEQ; ++index)
        packed[index] = 0.0;
    batch.densities[lane] = record.fluid.rho;
    batch.intervals[lane] = 0.0; // Inactive/invalid cells make no ODE progress.
    if (!config.use_burn) return;

    record.disposition = DriverBurn::check_burn_density(record.fluid, config);
    if (record.disposition != DriverBurn::BurnCellDisposition::Ready) return;
    record.prepared = DriverBurn::prepare_burn_cell(
        record.fluid, packed, Network::NUM_SPECIES, checked_eos, config);
    record.disposition = record.prepared.disposition;
    if (eos_status != nullptr && *eos_status != 0)
        record.disposition = DriverBurn::BurnCellDisposition::SolverFailed;
    if (record.disposition == DriverBurn::BurnCellDisposition::Ready) {
        if (shock_mask != nullptr && shock_mask[first + lane] != 0) {
            record.disposition = DriverBurn::BurnCellDisposition::ShockSuppressed;
        } else {
            batch.intervals[lane] = burn_dt;
        }
    }
}

template <class Network, template <class, class, class> class Solver, class Eos>
__global__ void commit_cells(
    SparseOdeBatchView<Network, Solver> batch, SparseBurnCellRecord* records,
    DeviceStateView state, DeviceGridView grid, int first, int count,
    double burn_dt, Eos eos, BurnConfigView config,
    reduction::ReductionCandidate* candidates, int* statuses, arch::state::Bounds bounds)
{
    const int lane = blockIdx.x * blockDim.x + threadIdx.x;
    if (lane >= count) return;
    const int linear = first + lane;
    const int cell = grid.active_cell(linear);
    auto& record = records[lane];
    int* const eos_status = batch.eos_statuses == nullptr ? nullptr : batch.eos_statuses + lane;
    const auto checked_eos = bind_device_eos_status(eos, eos_status);
    const double* packed = batch.states + static_cast<std::size_t>(lane) * Network::ODE_NEQ;
    double limiter = DriverBurn::INACTIVE_LIMITER_CANDIDATE;
    if (eos_status != nullptr && *eos_status != 0)
        record.disposition = DriverBurn::BurnCellDisposition::SolverFailed;
    if (record.disposition == DriverBurn::BurnCellDisposition::Ready) {
        if (!batch.contexts[lane].report.success()) {
            record.disposition = DriverBurn::BurnCellDisposition::SolverFailed;
        } else {
            const auto handoff = DriverBurn::compute_burn_energy_handoff(
                record.fluid, packed, Network::NUM_SPECIES,
                record.prepared.internal_energy, record.prepared.kinetic_energy,
                burn_dt, checked_eos, config, batch.contexts[lane].report.energy_change);
            if (!handoff.valid || (eos_status != nullptr && *eos_status != 0)) {
                batch.contexts[lane].report.status = BurnOdeStatus::EosFailure;
                batch.contexts[lane].phase = SparseOdePolicy<Network, Solver>::Phase::Complete;
                record.disposition = DriverBurn::BurnCellDisposition::SolverFailed;
            } else {
                DriverBurn::commit_burn_energy(record.fluid, handoff);
                if (arch::state::validate(record.fluid, packed, Network::NUM_SPECIES, 1,
                        bounds.density, bounds.internal_min, bounds.internal_max) != arch::state::Status::valid) {
                    record.disposition = DriverBurn::BurnCellDisposition::SolverFailed;
                } else {
                state.store(cell, record.fluid);
                for (int species = 0; species < Network::NUM_SPECIES; ++species)
                    state.set_species(species, cell, packed[species]);
                state.enuc_rate[cell] = handoff.enuc_rate;
                limiter = handoff.limiter_candidate;
                }
            }
        }
    }
    const int nx = grid.ie - grid.is, ny = grid.je - grid.js;
    amr::CellLogicalKey key{};
    key.logical_i = grid.is + linear % nx;
    key.logical_j = grid.js + (linear / nx) % ny;
    key.logical_k = grid.ks + linear / (nx * ny);
    key.component = DriverBurn::BURN_LIMITER_COMPONENT;
    candidates[linear] = {limiter, key, true};
    statuses[linear] = static_cast<int>(record.disposition);
}
} // namespace sparse_burn_detail

/** Execute one block using the same bounded pool for successive cell chunks.
 * The caller retains the existing block-generation and reducer authority. Only
 * the backend-specific gather/scatter and host-API scheduling differ here.
 */
template <class Network, template <class, class, class> class Solver, class Eos>
void execute_sparse_burn_cells(
    SparseOdeBatchExecutor<Network, Solver>& executor, SparseBurnCellRecord* records,
    DeviceStateView state, DeviceGridView grid, double burn_dt, Eos eos,
    BurnConfigView config, reduction::ReductionCandidate* candidates, int* statuses, arch::state::Bounds bounds = {})
{
    if (state.n_species != Network::NUM_SPECIES || records == nullptr
        || candidates == nullptr || statuses == nullptr)
        throw std::invalid_argument("Sparse burn cell route has invalid buffers or species extent");
    const auto batch = executor.view();
    if constexpr (requires(Eos view) { view.device_error_status; }) {
        if (batch.eos_statuses == nullptr)
            throw std::invalid_argument("Sparse table EOS requires a persistent device failure latch");
    }
    const auto stream = executor.stream();
    const int total = grid.active_cell_count();
    const bool use_shock_mask = config.use_burn && config.use_shock_burn_limiter;
    if (use_shock_mask) {
        for (int first = 0; first < total;) {
            const int count = std::min(batch.capacity, total - first);
            const int threads = executor.launch_threads();
            const int blocks = (count + threads - 1) / threads;
            sparse_burn_detail::prepare_sparse_shock_mask_kernel<Network, Solver>
                <<<blocks, threads, 0, stream>>>(batch, state, grid, first, count, eos, statuses);
            sparse_burn_detail::checked(cudaGetLastError(), "Sparse burn shock-mask launch");
            first += count;
        }
    }
    for (int first = 0; first < total;) {
        const int count = std::min(batch.capacity, total - first);
        const int threads = executor.launch_threads();
        const int blocks = (count + threads - 1) / threads;
        sparse_burn_detail::prepare_cells<Network, Solver>
            <<<blocks, threads, 0, stream>>>(batch, records, state, grid, first, count,
                burn_dt, eos, config, bounds, use_shock_mask ? statuses : nullptr);
        sparse_burn_detail::checked(cudaGetLastError(), "Sparse burn prepare launch");
        executor.execute(count, eos, config);
        sparse_burn_detail::commit_cells<Network, Solver>
            <<<blocks, threads, 0, stream>>>(batch, records, state, grid, first, count,
                burn_dt, eos, config, candidates, statuses, bounds);
        sparse_burn_detail::checked(cudaGetLastError(), "Sparse burn commit launch");
        first += count; // The tail advances to total without exceeding INT_MAX.
    }
}
} // namespace arch::cuda

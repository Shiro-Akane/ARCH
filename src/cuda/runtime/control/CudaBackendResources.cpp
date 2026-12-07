/**
 * @file CudaBackendResources.cpp
 * @brief CUDA stream, allocation, block-runtime and owner lifetime control.
 *
 * Construction binds device views to owned buffers and uploads immutable plans
 * on the backend stream. Upload guards and explicit quiescence keep host staging
 * and device destinations alive through completion, including exception paths.
 * Numerical values come from the shared geometry, EOS and policy authorities.
 * Workflow for immutable boundary payloads:
 * 1. Resolve actual block/grid ownership and compile the original logical plan.
 * 2. Upload member-owned transfer arrays once for this storage generation.
 * 3. Fence construction/publication before exposing or retiring these views.
 */

#include "cuda/runtime/control/CudaBackendInternal.h"

#include <algorithm>
#include <atomic>
#include <string>

#include "amr/exchange/BoundaryPlan.h"
#include "amr/storage/Block.h"
#include "cuda/common/GridMetricsCache.h"
#include "cuda/hydro/GridGeometryAdapter.cuh"
#include "cuda/microphysics/common.h"
#include "numerics/curvilinear/GridMetrics.h"
#include "physics/species/Species.h"

namespace arch::cuda {
namespace {

// Declare after all constructor-local upload buffers. Destruction fences
// asynchronous work before those buffers (or the device destinations) retire.
struct ConstructionUploadGuard {
    int device;
    cudaStream_t stream;
    bool complete = false;
    ~ConstructionUploadGuard() {
        if (!complete) set_device_and_quiesce_or_terminate(device, stream);
    }
    void finish(const char* operation) {
        check_cuda(cudaStreamSynchronize(stream), operation);
        complete = true;
    }
};

void validate_host_state_shape(
    const FluidState& state, int total, int species_count)
{
    const std::size_t size = static_cast<std::size_t>(total);
    if (state.block_total_size_ != total
        || state.GetNumSpecies() != species_count
        || state.rho.size() != size || state.mom_u.size() != size
        || state.mom_v.size() != size || state.mom_w.size() != size
        || state.eng.size() != size || state.enuc_rate.size() != size
        || state.mass_fractions.size()
            != size * static_cast<std::size_t>(species_count)) {
        throw std::invalid_argument("Host FluidState layout is inconsistent");
    }
}


DeviceLayoutGeneration issue_device_layout_generation()
{
    static std::atomic<std::uint64_t> next{1};
    const std::uint64_t value = next.fetch_add(1, std::memory_order_relaxed);
    if (value == 0 || value == std::numeric_limits<std::uint64_t>::max())
        throw std::overflow_error("CUDA layout generation exhausted");
    return {value};
}

// Region transfer geometry is a disjoint cuboid decomposition of the logical
// block (including ghosts, excluding allocation row padding). The Interior cuboid is exactly [is,ie)x[js,je)x[ks,ke); its
// Ghost complement is emitted as six pairwise-disjoint boxes:
//   lower/upper z over the full x/y extent,
//   lower/upper y over the ACTIVE z slab and the full x extent,
//   lower/upper x over the ACTIVE y/z slab.
// Every cell of the block belongs to exactly one emitted box, so a region
// transfer touches each owned cell once and never writes a cell owned by the
// other region: Ghost never writes active interior cells, and Interior never
// writes ghost cells. Boxes with an empty extent (zero ghost margin,
// degenerate interior extent, or an inactive ny/nz dimension whose slabs
// collapse) are skipped instead of copied as empty rectangles.
template <class Function>
void for_each_region_cuboid(
    const DeviceGridView& grid, state::StateRegion region,
    Function&& function)
{
    if (region != state::StateRegion::Interior
        && region != state::StateRegion::Ghost)
        throw std::invalid_argument("invalid state region");
    // Emitted in cell space (origin plus counts); the copy path converts the
    // x extent to bytes and the y/z extents to rows/planes.
    const auto emit =
        [&](int i, int j, int k, int cells_x, int cells_y, int cells_z) {
            if (cells_x > 0 && cells_y > 0 && cells_z > 0)
                function(i, j, k, cells_x, cells_y, cells_z);
        };
    const int active_x = grid.ie - grid.is;
    const int active_y = grid.je - grid.js;
    const int active_z = grid.ke - grid.ks;
    if (region == state::StateRegion::Interior) {
        emit(grid.is, grid.js, grid.ks, active_x, active_y, active_z);
        return;
    }
    emit(0, 0, 0, grid.total_x, grid.total_y, grid.ks);
    emit(0, 0, grid.ke, grid.total_x, grid.total_y, grid.total_z - grid.ke);
    emit(0, 0, grid.ks, grid.total_x, grid.js, active_z);
    emit(0, grid.je, grid.ks, grid.total_x, grid.total_y - grid.je, active_z);
    emit(0, grid.js, grid.ks, grid.is, active_y, active_z);
    emit(grid.ie, grid.js, grid.ks, grid.total_x - grid.ie, active_y, active_z);
}

struct BurnWorkspaceBindingVisitor {
    bool device_network = false;

    template <class Registration>
    void operator()()
    {
        using Binding = typename dispatch::PolicyRegistration<
            Registration>::CudaBinding;
        if constexpr (!std::is_same_v<Binding, dispatch::AbsentBinding>
                      && !std::is_same_v<
                          Binding, dispatch::CudaNoNetworkBinding>) {
            device_network = true;
        }
    }
};

} // namespace

std::size_t slot_index(state::StateSlot slot)
{
    const auto value = static_cast<std::uint8_t>(slot);
    if (value > static_cast<std::uint8_t>(state::StateSlot::Scratch))
        throw std::invalid_argument("invalid state slot");
    return value;
}

std::size_t burn_workspace_bytes(
    const dispatch::ResolvedExecutionPlan& plan, std::size_t active_cells,
    int species_count)
{
    if (plan.network == dispatch::NetworkId::None
        && plan.ode_solver == dispatch::OdeSolverId::None
        && plan.linear_solver == dispatch::LinearSolverId::None)
        return 0;
    if (plan.linear_solver == dispatch::LinearSolverId::CuDss) {
#if ARCH_HAS_CUDSS_PROVIDER
        return 0; // Backend-global bounded sparse pool, never per-block dense data.
#else
        throw std::invalid_argument("CUDA sparse burn production provider is unavailable");
#endif
    }
    if (plan.linear_solver != dispatch::LinearSolverId::DenseLu)
        throw std::invalid_argument(
            "CUDA burn requires its registered DenseLU route");
    BurnWorkspaceBindingVisitor visitor;
    const bool found = dispatch::visit_policy<dispatch::NetworkPolicies>(
        plan.network, visitor);
    const std::size_t bytes_per_cell = compact_burn_workspace_bytes_per_cell(
        dispatch::network_ode_equations(plan.network, species_count));
    if (!found || !visitor.device_network || bytes_per_cell == 0)
        throw std::invalid_argument(
            "CUDA burn network has no device workspace binding");
    const std::size_t workspace_count =
        plan.ode_solver == dispatch::OdeSolverId::BeNr ? 1 : active_cells;
    if (workspace_count > std::numeric_limits<std::size_t>::max()
                              / bytes_per_cell)
        throw std::overflow_error("CUDA burn workspace extent overflow");
    return workspace_count * bytes_per_cell;
}

StreamOwner::~StreamOwner()
{
    if (stream_ != nullptr) {
        set_device_and_quiesce_or_terminate(device_ordinal_, stream_);
        require_cuda_success_or_terminate(cudaStreamDestroy(stream_));
    }
}

void StreamOwner::create(int device_ordinal)
{
    if (stream_ != nullptr)
        throw std::logic_error("CUDA stream already exists");
    check_cuda(cudaSetDevice(device_ordinal), "cudaSetDevice");
    cudaStream_t created = nullptr;
    const cudaError_t status = cudaStreamCreate(&created);
    if (status != cudaSuccess) {
        if (created != nullptr)
            require_cuda_success_or_terminate(cudaStreamDestroy(created));
        throw_cuda(status, "cudaStreamCreate");
    }
    stream_ = created;
    device_ordinal_ = device_ordinal;
}

EventOwner::~EventOwner()
{
    release();
}

EventOwner::EventOwner(EventOwner&& other) noexcept
    : event_(std::exchange(other.event_, nullptr)),
      device_ordinal_(std::exchange(other.device_ordinal_, -1))
{
}

EventOwner& EventOwner::operator=(EventOwner&& other) noexcept
{
    if (this != &other) {
        release();
        event_ = std::exchange(other.event_, nullptr);
        device_ordinal_ = std::exchange(other.device_ordinal_, -1);
    }
    return *this;
}

void EventOwner::create(int device_ordinal)
{
    if (event_ != nullptr)
        throw std::logic_error("CUDA retirement event already exists");
    check_cuda(cudaSetDevice(device_ordinal),
               "select CUDA retirement event device");
    device_ordinal_ = device_ordinal;
    const cudaError_t status = cudaEventCreateWithFlags(
        &event_, cudaEventDisableTiming);
    if (status != cudaSuccess) {
        if (event_ != nullptr) {
            require_cuda_success_or_terminate(cudaEventDestroy(event_));
            event_ = nullptr;
        }
        device_ordinal_ = -1;
        throw_cuda(status, "create CUDA retirement event");
    }
}

void EventOwner::record(cudaStream_t stream)
{
    if (event_ == nullptr)
        throw std::logic_error("CUDA retirement event is unavailable");
    check_cuda(cudaSetDevice(device_ordinal_),
               "select CUDA retirement event device");
    check_cuda(cudaEventRecord(event_, stream),
               "record CUDA retirement event");
}

bool EventOwner::ready() const
{
    if (event_ == nullptr)
        throw std::logic_error("CUDA retirement event is unavailable");
    check_cuda(cudaSetDevice(device_ordinal_),
               "select CUDA retirement event device");
    const cudaError_t status = cudaEventQuery(event_);
    if (status == cudaSuccess) return true;
    if (status == cudaErrorNotReady) return false;
    throw_cuda(status, "query CUDA retirement event");
}

void EventOwner::release() noexcept
{
    if (event_ != nullptr) {
        require_cuda_success_or_terminate(cudaSetDevice(device_ordinal_));
        require_cuda_success_or_terminate(cudaEventDestroy(event_));
    }
    event_ = nullptr;
    device_ordinal_ = -1;
}

void DeviceStateStorage::allocate(int total, int count)
{
    if (total <= 0 || count < 0
        || (count > 0 && total > std::numeric_limits<int>::max() / count))
        throw std::invalid_argument("invalid device state shape");
    total_size = total;
    species_count = count;
    rho.allocate(total);
    mom_u.allocate(total);
    mom_v.allocate(total);
    mom_w.allocate(total);
    eng.allocate(total);
    enuc_rate.allocate(total);
    if (count > 0) {
        species.allocate(static_cast<std::size_t>(total)
                         * static_cast<std::size_t>(count));
    }
}

DeviceStateView DeviceStateStorage::view() const noexcept
{
    DeviceStateView result{rho.get(), mom_u.get(), mom_v.get(), mom_w.get(),
        eng.get(), enuc_rate.get(), species.get(), total_size, species_count};
    result.capture = capture;
    return result;
}

void DeviceAmrFluxSurfaceStorage::allocate(int cells, int species)
{
    const std::size_t scalars = amr_flux_surface_scalar_count(cells, species);
    if (scalars == 0)
        throw std::invalid_argument("invalid compact AMR flux surface");
    values.allocate(scalars);
    cell_count = cells;
    species_count = species;
}

DeviceAmrFluxSurfaceView DeviceAmrFluxSurfaceStorage::view() const noexcept
{
    return make_amr_flux_surface_view(
        values.get(), cell_count, species_count);
}

void enqueue_cuda_metadata_upload(void* destination, const void* source,
    std::size_t bytes, cudaStream_t stream, backend::BackendCounters& counters,
    const char* operation)
{
    check_cuda(cudaMemcpyAsync(destination, source, bytes,
        cudaMemcpyHostToDevice, stream), operation);
    counters.bytes_h2d += bytes;
}

CudaBlockRuntime::CudaBlockRuntime(
    const amr::Block& block, amr::BlockHandle requested_handle,
    backend::StorageGeneration requested_generation,
    int expected_species_count, int device_ordinal,
    const boundary::BoundaryPlan& logical_boundary, std::optional<boundary::HydroBoundaryView> hydro_boundary,
    const CudaLaunchConfig& launch, cudaStream_t stream,
    backend::BackendCounters& counters)
    : handle(requested_handle), generation(requested_generation)
{
    if (device_ordinal < 0)
        throw std::invalid_argument("negative CUDA block device ordinal");
    // Native wall/source quadrature cannot infer authority from zero flags.
    // Reject an omitted frame before allocating numerical state/scratch; an
    // explicitly prepared empty frame is the legitimate open-face case.
    if(block.grid.dim==2 && block.grid.geometry=="cylindrical" && !hydro_boundary)
        throw std::invalid_argument("Native Cyl2 CUDA topology requires prepared physical wall metadata");
    check_cuda(cudaSetDevice(device_ordinal),
               "select CUDA block construction device");
    try {
        if (!amr::is_valid(handle) || !backend::is_valid(generation))
            throw std::invalid_argument("invalid backend identity");
        if (GridMetrics::geometry_kind(block.grid) == GridMetrics::Geometry::Unsupported)
            throw std::invalid_argument(
                "CUDA requires a known grid geometry");
        const int total = block.grid.GetTotalSize();
        const int count = block.fluid_state.GetNumSpecies();
        if (count != expected_species_count || count < 0)
            throw std::invalid_argument("CUDA species registry mismatch");
        validate_host_state_shape(block.fluid_state, total, count);
        validate_host_state_shape(block.state_next, total, count);
        validate_host_state_shape(block.state_scratch, total, count);

        for (auto& storage : state_storage) storage.allocate(total, count);
        for (std::size_t slot = 0; slot < slots.size(); ++slot)
            slots[slot] = state_storage[slot].view();
        // Ownership packets and rollback snapshots copy complete resident slots,
        // including row padding and inactive Next/Scratch storage. Region uploads
        // initialize only logical Current cells, so define the allocation bytes
        // once here. This does not publish residency or a numerical stage.
        for (auto& storage : state_storage) {
            for (auto* field : {&storage.rho, &storage.mom_u, &storage.mom_v,
                               &storage.mom_w, &storage.eng, &storage.enuc_rate,
                               &storage.species}) {
                if (field->size() != 0)
                    check_cuda(cudaMemsetAsync(field->get(), 0,
                        field->size() * sizeof(double), stream),
                        "initialize CUDA resident slot storage");
            }
        }
        for (auto& slot : slots) slot.hydro_boundary=hydro_boundary.value_or(arch::boundary::HydroBoundaryView{});
        face_flux.allocate(total, count);
        hydro_delta.allocate(total, count);
        diffusion_delta.allocate(total, count);
        diffusion_initial_delta.allocate(total, count);

        const bool cache_initial_operator =
            launch.diffusion.use_diffusion
            && launch.plan.diffusion_integrator
                == dispatch::DiffusionIntegratorId::Rkl2;
        for (int face = 0; face < 2 * block.grid.dim; ++face) {
            const auto& neighbours = block.face_neighbors[face];
            if (neighbours.level_diff == 1) {
                amr_flux_register[face].allocate(
                    amr::flux_plan_detail::face_cell_count(
                        block.grid.dim,
                        static_cast<amr::AmrAxis>(face / 2)),
                    count);
            }
            if (cache_initial_operator && neighbours.count > 0
                && neighbours.level_diff != 0) {
                amr_initial_flux[face].allocate(
                    amr::flux_plan_detail::face_cell_count(
                        block.grid.dim,
                        static_cast<amr::AmrAxis>(face / 2)),
                    count);
            }
        }

        grid = make_device_grid_view(block.grid);
        if (!valid_hydro_grid(grid))
            throw std::invalid_argument("invalid CUDA grid layout");
        const int active = grid.active_cell_count();
        if (active <= 0)
            throw std::invalid_argument("CUDA block has no active cells");
        cfl_candidates.allocate(active);
        // Cylindrical/rphi hydro balances its radial pressure before area
        // products. Lend the existing stage thermodynamics also for IdealGas
        // on those charts, matching Host; Cartesian Ideal keeps its lean path.
        // The two existing arrays cost 2*sizeof(double) per stored cell and
        // follow this block's normal allocation/regrid/retirement lifetime.
        const bool radial_pressure_balance = block.grid.geometry == "cylindrical"
            || (block.grid.geometry == "spherical" && block.grid.dim == 2);
        if (launch.plan.eos != dispatch::EosId::Ideal || radial_pressure_balance) {
            mean_pressure.allocate(total);
            mean_sound_speed.allocate(total);
        }
        cfl_status.allocate(1);
        diffusion_dt_candidates.allocate(active);
        diffusion_dt_result.allocate(1);
        diffusion_status.allocate(1);
        if (launch.burn.use_burn) {
            const auto workspace_bytes = burn_workspace_bytes(
                launch.plan, static_cast<std::size_t>(active), count);
            if (workspace_bytes != 0) burn_workspace_storage.allocate(workspace_bytes);
            burn_candidates.allocate(active);
            burn_statuses.allocate(active);
            burn_summary.allocate(1);
        }

        cell_volume.allocate(total);
        for (int axis = 0; axis < 3; ++axis) {
            face_area_lower[axis].allocate(total);
            face_area_upper[axis].allocate(total);
        }
        GridMetricsCacheView metric_cache{};
        metric_cache.capacity = static_cast<std::size_t>(total);
        metric_cache.cell_volume = cell_volume.get();
        grid.cell_volume = cell_volume.get();
        for (int axis = 0; axis < 3; ++axis) {
            metric_cache.face_area_lower[axis] = face_area_lower[axis].get();
            metric_cache.face_area_upper[axis] = face_area_upper[axis].get();
            grid.face_area_lower[axis] = face_area_lower[axis].get();
            grid.face_area_upper[axis] = face_area_upper[axis].get();
        }
        check_cuda(launch_cuda_grid_metrics_cache(grid, metric_cache, stream),
                   "initialize device grid metrics");
        ++counters.kernel_count;

        boundary = compile_boundary_plan(logical_boundary, grid);
        boundary_transfers.allocate(boundary.transfers.size());
        enqueue_cuda_metadata_upload(
                       boundary_transfers.get(), boundary.transfers.data(),
                       boundary.transfers.size()
                           * sizeof(DeviceBoundaryTransfer),
                       stream, counters,
                   "upload boundary transfers");
        // All asynchronous inputs/destinations are member-owned. The enclosing
        // store construction/publication fences the batch; no local Host metric
        // buffers require a normal-path fence for each individual block.
    } catch (...) {
        // Member destruction starts immediately after a constructor rethrow.
        set_device_and_quiesce_or_terminate(device_ordinal, stream);
        throw;
    }
}

DeviceStateView CudaBlockRuntime::require_access(
    backend::BackendStateAccess access) const
{
    if (access.block != handle || access.storage != generation)
        throw std::invalid_argument("stale CUDA backend access");
    return slots[slot_index(access.slot)];
}

// Copies exactly one region of the block between host staging and the device
// buffers. Every field plane and every species plane is transferred box by
// box over the disjoint cuboids emitted above, so the two regions partition
// the padding-free block cells with no double copy. Copies are enqueued on
// the caller's stream and only recorded here; the caller's completion fence
// (stream synchronize through checked_quiesce or the owning guard) must
// retire them before staged host memory is reused or released.
std::uint64_t CudaBlockRuntime::copy_host_device_region(
    DeviceStateView device, const backend::HostStateTransferView& host,
    state::StateRegion region, cudaMemcpyKind direction,
    cudaStream_t stream)
{
    backend::validate_host_state_transfer_view(host);
    if (host.cell_count != static_cast<std::size_t>(grid.total_size)
        || host.species_count != static_cast<std::size_t>(device.n_species))
        throw std::invalid_argument("Host/device transfer shape mismatch");
    std::uint64_t copied = 0;
    const std::array<double*, 6> device_fields{
        device.rho, device.mom_u, device.mom_v, device.mom_w,
        device.eng, device.enuc_rate};
    const std::array<double*, 6> host_fields{
        host.rho, host.mom_u, host.mom_v, host.mom_w,
        host.eng, host.enuc_rate};
    // Padded layout of every field/species plane, derived from the block
    // strides: nx = stride_y cells per row, ny = stride_z / stride_y rows per
    // plane, nz = total_size / stride_z planes per field. stride_y may exceed
    // total_x, so host and device rows both use the stride_y pitch. The plane
    // pitch is stride_z, which a 3D copy derives from pitch * ysize, so ysize
    // carries the full row count of a plane rather than the copied height.
    const std::size_t pitch =
        static_cast<std::size_t>(grid.stride_y) * sizeof(double);
    // Layout documentation only: cudaPitchedPtr.xsize is the full logical row
    // width in bytes (== pitch here), never the cell count nx.
    [[maybe_unused]] const int nx = grid.stride_y;
    const int ny = grid.stride_z / grid.stride_y;
    // Derived for layout documentation; no copy parameter consumes the count.
    [[maybe_unused]] const int nz = grid.total_size / grid.stride_z;
    for_each_region_cuboid(
        grid, region,
        [&](int i, int j, int k, int cells_x, int cells_y, int cells_z) {
            const std::size_t bytes =
                static_cast<std::size_t>(cells_x) * sizeof(double);
            // Padded linear offset of the box origin. The depth-1 1D/2D copies
            // add it to the base pointer exactly once; the depth>1 path instead
            // keeps the untouched base pointer and reports the same origin
            // through srcPos/dstPos (x in bytes, y and z in rows/planes), so no
            // box origin is ever applied twice.
            const std::size_t offset =
                static_cast<std::size_t>(grid.index(i, j, k));
            const auto enqueue = [&](void* destination_base,
                                     const void* source_base) {
                if (cells_z > 1) {
                    // Full field/species-plane base pointers with only the box
                    // origin as srcPos/dstPos; the runtime derives the plane
                    // pitch as pitch * ysize == stride_z * sizeof(double).
                    cudaMemcpy3DParms parameters{};
                    parameters.srcPtr = make_cudaPitchedPtr(
                        const_cast<void*>(source_base), pitch, pitch, ny);
                    parameters.dstPtr = make_cudaPitchedPtr(
                        destination_base, pitch, pitch, ny);
                    parameters.extent = make_cudaExtent(
                        bytes, static_cast<std::size_t>(cells_y),
                        static_cast<std::size_t>(cells_z));
                    const cudaPos origin = make_cudaPos(
                        static_cast<std::size_t>(i) * sizeof(double),
                        static_cast<std::size_t>(j),
                        static_cast<std::size_t>(k));
                    parameters.srcPos = origin;
                    parameters.dstPos = origin;
                    parameters.kind = direction;
                    check_cuda(cudaMemcpy3DAsync(&parameters, stream),
                        "enqueue state cuboid transfer");
                } else if (cells_y > 1) {
                    check_cuda(cudaMemcpy2DAsync(
                        static_cast<double*>(destination_base) + offset,
                        pitch,
                        static_cast<const double*>(source_base) + offset,
                        pitch, bytes,
                        static_cast<std::size_t>(cells_y), direction, stream),
                        "enqueue state rectangle transfer");
                } else {
                    check_cuda(cudaMemcpyAsync(
                        static_cast<double*>(destination_base) + offset,
                        static_cast<const double*>(source_base) + offset,
                        bytes, direction, stream),
                        "enqueue state transfer");
                }
                copied += bytes * static_cast<std::size_t>(cells_y)
                    * static_cast<std::size_t>(cells_z);
            };
            for (std::size_t field = 0;
                 field < device_fields.size(); ++field) {
                // Base pointers only; the box origin is applied by `enqueue`.
                void* destination_base = direction == cudaMemcpyHostToDevice
                    ? static_cast<void*>(device_fields[field])
                    : static_cast<void*>(host_fields[field]);
                const void* source_base = direction == cudaMemcpyHostToDevice
                    ? static_cast<const void*>(host_fields[field])
                    : static_cast<const void*>(device_fields[field]);
                enqueue(destination_base, source_base);
            }
            for (int species = 0; species < device.n_species; ++species) {
                // Species-plane bases (device plane size, host stride) with the
                // same untouched-base rule as the conserved fields.
                double* device_base = device.mass_fractions
                    + static_cast<std::size_t>(species) * device.total_size;
                double* host_base = host.species
                    + static_cast<std::size_t>(species) * host.species_stride;
                void* destination_base = direction == cudaMemcpyHostToDevice
                    ? static_cast<void*>(device_base)
                    : static_cast<void*>(host_base);
                const void* source_base = direction == cudaMemcpyHostToDevice
                    ? static_cast<const void*>(host_base)
                    : static_cast<const void*>(device_base);
                enqueue(destination_base, source_base);
            }
        });
    return copied;
}

const CudaAmrFluxRouteStorage* CudaAmrFluxPlanRuntime::find_route(
    amr::BlockHandle source, int direction) const noexcept
{
    const auto found = route_index.find({source, direction});
    return found == route_index.end() ? nullptr
                                      : routes[found->second].get();
}

std::array<CudaAmrFluxDirectionRouteView, 3> make_cuda_amr_route_views(
    const CudaAmrFluxPlanRuntime* plan, amr::BlockHandle source)
{
    std::array<CudaAmrFluxDirectionRouteView, 3> result{};
    if (plan == nullptr) return result;
    for (int direction = 0; direction < plan->dimension; ++direction) {
        const auto* route = plan->find_route(source, direction);
        if (route == nullptr) continue;
        unsigned int source_faces = route->capture_face_mask;
        for (const auto& target : route->compiled.targets) {
            if (target.source_face < 0 || target.source_face >= 6)
                throw std::invalid_argument(
                    "CUDA AMR source face is invalid");
            source_faces |= 1U << target.source_face;
        }
        result[direction] = {
            plan->device_blocks.get(),
            static_cast<int>(plan->host_blocks.size()),
            route->compiled.source_block, direction,
            route->targets.get(),
            static_cast<int>(route->compiled.targets.size()),
            route->terms.get(),
            static_cast<int>(route->compiled.terms.size()),
            source_faces,
            plan->distributed ? amr::flux_plan_detail::face_cell_count(
                plan->dimension, static_cast<amr::AmrAxis>(direction)) : 0,
            plan->distributed};
    }
    return result;
}

std::unique_ptr<CudaAmrFluxPlanRuntime> make_cuda_amr_flux_plan_runtime(
    const amr::AmrFluxTopologyPlan& topology,
    const amr::RefluxPlan& reflux,
    std::span<const DeviceStoreEntry> entries,
    const std::map<DeviceArenaSlot, std::unique_ptr<CudaBlockRuntime>>&
        resources,
    int expected_species_count, bool cache_initial_operator,
    cudaStream_t stream, backend::BackendCounters& counters)
{
    amr::validate_amr_flux_topology_plan(topology);
    amr::validate_amr_plan(reflux);
    if (stream == nullptr || entries.empty()
        || entries.size() != resources.size()
        || topology.active_endpoints.size() != entries.size()
        || topology.species_count != expected_species_count
        || reflux.dimension != topology.dimension
        || reflux.scope.from_epoch != topology.epoch
        || reflux.scope.to_epoch != topology.epoch)
        throw std::invalid_argument("invalid CUDA AMR flux plan inputs");

    std::map<amr::BlockHandle, CudaBlockRuntime*> runtimes_by_handle;
    for (const auto& entry : entries) {
        const auto found = resources.find(entry.arena);
        if (found == resources.end() || found->second == nullptr
            || found->second->handle != entry.record.handle
            || !runtimes_by_handle.emplace(
                entry.record.handle, found->second.get()).second)
            throw std::invalid_argument(
                "CUDA AMR flux resource namespace drifted");
    }

    auto result = std::make_unique<CudaAmrFluxPlanRuntime>();
    result->epoch = topology.epoch;
    result->topology_fingerprint = topology.fingerprint;
    result->reflux_fingerprint = reflux.fingerprint;
    result->dimension = topology.dimension;
    result->species_count = topology.species_count;
    result->distributed = topology.partition_size > 1;
    if (result->distributed && cache_initial_operator)
        throw std::invalid_argument("distributed CUDA flux capture requires Hydro without RKL caching");
    result->runtime_blocks.reserve(topology.active_endpoints.size());
    result->host_blocks.reserve(topology.active_endpoints.size());
    std::vector<amr::AmrFluxEndpointBinding> bindings;
    bindings.reserve(topology.active_endpoints.size());
    for (std::size_t index = 0;
         index < topology.active_endpoints.size(); ++index) {
        const auto& endpoint = topology.active_endpoints[index];
        const auto found = runtimes_by_handle.find(endpoint.handle);
        if (found == runtimes_by_handle.end())
            throw std::invalid_argument(
                "CUDA AMR flux endpoint is not staged");
        CudaBlockRuntime& runtime = *found->second;
        if (runtime.grid.dim != topology.dimension
            || runtime.face_flux.species_count != topology.species_count)
            throw std::invalid_argument("CUDA AMR flux layout drifted");
        DeviceAmrFluxBlockView block{};
        block.state = runtime.slots[slot_index(state::StateSlot::Current)];
        block.stage_flux = runtime.face_flux.view();
        block.grid = runtime.grid;
        for (int face = 0; face < 6; ++face) {
            block.registers[face] = runtime.amr_flux_register[face].view();
            block.initial_flux[face] = runtime.amr_initial_flux[face].view();
        }
        result->runtime_blocks.push_back(&runtime);
        result->host_blocks.push_back(block);
        bindings.push_back({
            endpoint, static_cast<int>(index), topology.species_count,
            amr::AmrFluxGridLayout{
                runtime.grid.dim, runtime.grid.total_size,
                runtime.grid.stride_y, runtime.grid.stride_z,
                runtime.grid.is, runtime.grid.ie,
                runtime.grid.js, runtime.grid.je,
                runtime.grid.ks, runtime.grid.ke}});
    }

    result->compiled_reflux = amr::compile_amr_reflux_plan(
        reflux, bindings, topology.species_count);
    amr::AmrCompiledFluxTopologyPlan compiled;
    if (!result->distributed) {
        compiled = amr::compile_amr_flux_topology_plan(topology, bindings);
        result->surface_requirements =
            amr::build_amr_flux_surface_requirements(compiled, cache_initial_operator);
    } else {
        const auto indexed = amr::flux_execution_detail::index_bindings(
            bindings, topology.dimension, topology.species_count);
        std::map<std::pair<int, int>, amr::AmrFluxSurfaceRequirement> surfaces;
        const auto need = [&](int block, int face, amr::AmrFluxSurfaceRole role) {
            auto& req = surfaces[{block, face}];
            req.block = block; req.face = face;
            req.cell_count = amr::flux_plan_detail::face_cell_count(
                topology.dimension, static_cast<amr::AmrAxis>(face / 2));
            req.species_count = topology.species_count;
            req.roles |= static_cast<std::uint8_t>(role);
        };
        for (const auto& logical : topology.routes) {
            const auto& source = amr::flux_execution_detail::require_binding(indexed, logical.source);
            if (topology.owners.at(logical.source) != topology.partition_rank
                || result->runtime_blocks[source.runtime_index]->grid.geometry
                    != static_cast<int>(GridMetrics::Geometry::Cartesian))
                throw std::invalid_argument("distributed CUDA flux source must be local Cartesian");
            amr::AmrCompiledFluxRegistrationRoute route;
            route.source_block = source.runtime_index;
            route.source_direction = amr::axis_value(logical.key.axis);
            route.species_count = topology.species_count;
            route.logical_fingerprint = logical.plan.fingerprint;
            for (const auto& op : logical.plan.operations) {
                if (op.source != logical.source || op.axis != logical.key.axis)
                    throw std::invalid_argument("CUDA flux capture source route drifted");
                const int face = amr::flux_execution_detail::checked_source_face(
                    source.grid, op.source_box, op.axis);
                need(source.runtime_index, face, amr::AmrFluxSurfaceRole::InitialOperatorCache);
            }
            compiled.routes.push_back(std::move(route));
        }
        for (const auto& target : result->compiled_reflux.targets)
            for (int n = 0; n < target.contribution_count; ++n)
                need(target.block,
                    result->compiled_reflux.contributions[target.first_contribution + n].register_face,
                    amr::AmrFluxSurfaceRole::Register);
        for (const auto& [key, requirement] : surfaces) {
            (void)key;
            auto& runtime = *result->runtime_blocks[requirement.block];
            if ((requirement.roles & static_cast<std::uint8_t>(
                    amr::AmrFluxSurfaceRole::InitialOperatorCache))
                && !valid_amr_flux_surface(runtime.amr_initial_flux[requirement.face].view()))
                runtime.amr_initial_flux[requirement.face].allocate(
                    requirement.cell_count, requirement.species_count);
            result->host_blocks[requirement.block].initial_flux[requirement.face] =
                runtime.amr_initial_flux[requirement.face].view();
            result->surface_requirements.push_back(requirement);
        }
    }
    for (const auto& requirement : result->surface_requirements) {
        if (requirement.block < 0
            || requirement.block
                >= static_cast<int>(result->host_blocks.size()))
            throw std::invalid_argument(
                "CUDA AMR surface block is outside staged namespace");
        const auto& block = result->host_blocks[
            static_cast<std::size_t>(requirement.block)];
        const bool needs_register =
            (requirement.roles
             & static_cast<std::uint8_t>(
                 amr::AmrFluxSurfaceRole::Register)) != 0;
        const bool needs_initial =
            (requirement.roles
             & static_cast<std::uint8_t>(
                 amr::AmrFluxSurfaceRole::InitialOperatorCache)) != 0;
        if ((needs_register
                && (!valid_amr_flux_surface(
                        block.registers[requirement.face])
                    || block.registers[requirement.face].cell_count
                        != requirement.cell_count))
            || (needs_initial
                && (!valid_amr_flux_surface(
                        block.initial_flux[requirement.face])
                    || block.initial_flux[requirement.face].cell_count
                        != requirement.cell_count)))
            throw std::invalid_argument(
                "CUDA AMR compact surface allocation is missing");
    }

    result->device_blocks.allocate(result->host_blocks.size());

    result->routes.reserve(compiled.routes.size());
    for (std::size_t index = 0; index < compiled.routes.size(); ++index) {
        const auto& lowered = compiled.routes[index];
        if (!result->distributed && (lowered.targets.empty() || lowered.terms.empty()))
            throw std::invalid_argument("CUDA AMR flux route is empty");
        auto route = std::make_unique<CudaAmrFluxRouteStorage>();
        route->source = topology.routes[index].source.handle;
        route->direction = topology.routes[index].key.axis
            == amr::AmrAxis::X ? 0
            : (topology.routes[index].key.axis == amr::AmrAxis::Y ? 1 : 2);
        route->compiled = lowered;
        if (result->distributed) {
            const auto& grid = bindings[lowered.source_block].grid;
            for (const auto& op : topology.routes[index].plan.operations) {
                const int face = amr::flux_execution_detail::checked_source_face(
                    grid, op.source_box, op.axis);
                const int cell = amr::flux_execution_detail::checked_surface_cell(
                    grid, op.source_box, op.axis);
                const int field = op.field == amr::AmrField::Species ? 5 + op.component
                    : static_cast<int>(op.field);
                if ((op.field != amr::AmrField::Species && (field < 0 || field >= 5))
                    || (op.field == amr::AmrField::Species
                        && (op.component < 0 || op.component >= topology.species_count)))
                    throw std::invalid_argument("invalid CUDA flux capture field");
                const int cells = amr::flux_plan_detail::face_cell_count(topology.dimension, op.axis);
                route->capture_offsets.push_back({face, field * cells + cell});
                route->capture_face_mask |= 1U << face;
            }
        } else {
            route->targets.allocate(lowered.targets.size());
            route->terms.allocate(lowered.terms.size());
        }
        if (!result->route_index.emplace(
                std::pair{route->source, route->direction},
                result->routes.size()).second)
            throw std::invalid_argument("duplicate CUDA AMR flux route");
        result->routes.push_back(std::move(route));
    }

    if (!result->compiled_reflux.targets.empty()) {
        if (result->compiled_reflux.contributions.empty())
            throw std::invalid_argument("CUDA AMR reflux has no contributions");
        result->reflux_targets.allocate(
            result->compiled_reflux.targets.size());
        result->reflux_contributions.allocate(
            result->compiled_reflux.contributions.size());
    }

    // Construct and validate every owner before enqueuing any upload. In
    // particular no loop-local route can unwind while CUDA still writes it.
    int device = -1;
    check_cuda(cudaGetDevice(&device), "get AMR flux construction device");
    ConstructionUploadGuard uploads{device, stream};
    enqueue_cuda_metadata_upload(
                   result->device_blocks.get(), result->host_blocks.data(),
                   result->host_blocks.size() * sizeof(DeviceAmrFluxBlockView),
                   stream, counters,
               "upload CUDA AMR flux block views");
    for (const auto& route : result->routes) {
        if (result->distributed) continue;
        enqueue_cuda_metadata_upload(
                       route->targets.get(), route->compiled.targets.data(),
                       route->compiled.targets.size()
                           * sizeof(amr::AmrFluxRegistrationTarget),
                       stream, counters,
                   "upload CUDA AMR flux targets");
        enqueue_cuda_metadata_upload(
                       route->terms.get(), route->compiled.terms.data(),
                       route->compiled.terms.size()
                           * sizeof(amr::AmrFluxRegistrationTerm),
                       stream, counters,
                   "upload CUDA AMR flux terms");
    }
    if (!result->compiled_reflux.targets.empty()) {
        enqueue_cuda_metadata_upload(
                       result->reflux_targets.get(),
                       result->compiled_reflux.targets.data(),
                       result->compiled_reflux.targets.size()
                           * sizeof(amr::AmrRefluxTarget),
                       stream, counters,
                   "upload CUDA AMR reflux targets");
        enqueue_cuda_metadata_upload(
                       result->reflux_contributions.get(),
                       result->compiled_reflux.contributions.data(),
                       result->compiled_reflux.contributions.size()
                           * sizeof(amr::AmrRefluxContribution),
                       stream, counters,
                   "upload CUDA AMR reflux contributions");
    }
    uploads.finish("complete AMR flux metadata uploads");
    ++counters.stream_sync_count;
    return result;
}

std::vector<DeviceStoreEntry> CudaBackend::Impl::make_initial_entries(
    std::span<const backend::BackendTopologyBinding> bindings)
{
    std::vector<DeviceStoreEntry> result;
    result.reserve(bindings.size());
    for (std::size_t index = 0; index < bindings.size(); ++index) {
        const auto& binding = bindings[index];
        if (binding.block == nullptr || binding.physical_boundary == nullptr)
            throw std::invalid_argument("null CUDA block binding");
        result.push_back({
            {binding.handle, binding.storage,
             issue_device_layout_generation()},
            DeviceArenaSlot{index + 1}});
    }
    return result;
}

CudaBackend::Impl::Impl(
    std::span<const backend::BackendTopologyBinding> bindings, int device,
    const CudaLaunchConfig& launch_config,
    const SpeciesManager& species)
    : device_ordinal(device), launch(launch_config),
      species_count(species.count()),
      initial_entries(make_initial_entries(bindings)),
      store(std::span<const DeviceStoreEntry>(initial_entries))
{
    if (device_ordinal < 0)
        throw std::invalid_argument("negative CUDA device ordinal");
    stream.create(device_ordinal);
    try {
        for (std::size_t index = 0; index < bindings.size(); ++index) {
            const auto& binding = bindings[index];
            const auto& entry = initial_entries[index];
            auto [slot, inserted] =
                active_resources.try_emplace(entry.arena);
            if (!inserted)
                throw std::logic_error("duplicate initial CUDA arena");
            slot->second = std::make_unique<CudaBlockRuntime>(
                *binding.block, entry.record.handle, entry.record.storage,
                species_count, device_ordinal,
                *binding.physical_boundary, binding.hydro_boundary, launch, stream.get(), runtime_counters);
        }
        initialize_species_workspace();
        checked_quiesce(
            "synchronize immutable block construction uploads");
    } catch (...) {
        // A failed constructor skips ~Impl; quiesce before member cleanup.
        set_device_and_quiesce_or_terminate(
            device_ordinal, stream.get());
        throw;
    }
}

CudaBackend::Impl::~Impl() noexcept
{
    // Member resources are destroyed after this body.
    quiesce_or_terminate();
}

/** Allocate the sole bounded species arena for the actual resident consumers.
 * Workflow: use local scratch for small compositions; otherwise allocate five
 * arrays per lane under the existing memory and useful-work caps. Ordered
 * kernels share this stream-owned arena.
 */
void CudaBackend::Impl::initialize_species_workspace()
{
    if (species_count <= kLocalSpeciesScratchCapacity) return;
    cudaDeviceProp properties{};
    check_cuda(cudaGetDeviceProperties(&properties, device_ordinal),
               "query species workspace device properties");
    std::size_t available = 0;
    std::size_t total = 0;
    check_cuda(cudaMemGetInfo(&available, &total),
               "query species workspace memory budget");
    // Transport state dominates resident memory. Scratch gets at most 1/64
    // of memory left after the initial block allocation; the grid-stride
    // kernel can reuse one physical warp when memory is tight. Device SM
    // thread capacity and actual work in the largest block cap the allocation
    // when memory is plentiful. Blocks execute serially on the owner stream;
    // neither the number of blocks nor all hardware threads require scratch.
    constexpr std::size_t scratch_budget_divisor = 64;
    constexpr int scratch_arrays = 5;
    const std::size_t species = static_cast<std::size_t>(species_count);
    if (species > std::numeric_limits<std::size_t>::max()
            / (scratch_arrays * sizeof(double))
        || properties.warpSize <= 0 || properties.multiProcessorCount <= 0
        || properties.maxThreadsPerMultiProcessor <= 0)
        throw std::invalid_argument("invalid CUDA species workspace extent/device");
    const std::size_t bytes_per_lane = species * scratch_arrays * sizeof(double);
    const std::size_t warp = static_cast<std::size_t>(properties.warpSize);
    const std::size_t device_lanes = static_cast<std::size_t>(properties.multiProcessorCount)
        * properties.maxThreadsPerMultiProcessor;
    std::size_t useful_lanes = 0;
    for (const auto& [arena, runtime] : active_resources) {
        if (!runtime)
            throw std::logic_error("species workspace has a missing block runtime");
        const auto& grid = runtime->grid;
        const std::array<int, 3> extent{
            grid.ie - grid.is, grid.je - grid.js, grid.ke - grid.ks};
        for (int direction = 0; direction < grid.dim; ++direction) {
            std::size_t faces = 1;
            for (int axis = 0; axis < 3; ++axis) {
                if (extent[axis] <= 0)
                    throw std::logic_error("species workspace has an empty block layout");
                const std::size_t width = static_cast<std::size_t>(extent[axis])
                    + (axis == direction ? 1U : 0U);
                if (faces > std::numeric_limits<std::size_t>::max() / width)
                    throw std::overflow_error("species workspace face count overflow");
                faces *= width;
            }
            useful_lanes = std::max(useful_lanes, faces);
        }
    }
    if (useful_lanes == 0
        || useful_lanes > std::numeric_limits<std::size_t>::max() - (warp - 1))
        throw std::logic_error("invalid useful species workspace lane count");
    // Face kernels are the largest scratch consumer; cell kernels fit within
    // this same bound. Round up here (work coverage), then down below (budget).
    const std::size_t useful_lane_cap = ((useful_lanes + warp - 1) / warp) * warp;
    const std::size_t budget_lanes = (available / scratch_budget_divisor) / bytes_per_lane;
    const std::size_t lane_cap = std::min({device_lanes, useful_lane_cap,
        static_cast<std::size_t>(std::numeric_limits<int>::max())});
    const std::size_t lanes = (std::min(budget_lanes, lane_cap) / warp) * warp;
    if (lanes == 0)
        throw std::runtime_error(
            "CUDA species workspace budget cannot hold one device warp; "
            "reduce resident blocks/species or release device memory");
    // `lanes` was bounded by budget/bytes_per_lane, so these products fit.
    species_workspace_storage.allocate(lanes * species * scratch_arrays);
    species_workspace = {species_workspace_storage.get(), species_workspace_storage.size(),
                         static_cast<int>(lanes), species_count, scratch_arrays};
    if (!valid_species_workspace(species_workspace, species_count, scratch_arrays))
        throw std::logic_error("constructed invalid CUDA species workspace");
}

void CudaBackend::Impl::select_device() const
{
    check_cuda(cudaSetDevice(device_ordinal),
               "select CUDA backend device");
}

void CudaBackend::Impl::checked_quiesce(const char* operation)
{
    select_device();
    check_cuda(cudaStreamSynchronize(stream.get()), operation);
    ++runtime_counters.stream_sync_count;
}

void CudaBackend::Impl::quiesce_or_terminate() noexcept
{
    set_device_and_quiesce_or_terminate(device_ordinal, stream.get());
    ++runtime_counters.stream_sync_count;
}

CudaBlockRuntime& CudaBackend::Impl::require_block(
    backend::BackendStateAccess access)
{
    const auto& entry = store.record(access);
    const auto found = active_resources.find(entry.arena);
    if (found == active_resources.end())
        throw std::logic_error("active CUDA arena resource is missing");
    return *found->second;
}

const CudaBlockRuntime& CudaBackend::Impl::require_block(
    backend::BackendStateAccess access) const
{
    const auto& entry = store.record(access);
    const auto found = active_resources.find(entry.arena);
    if (found == active_resources.end())
        throw std::logic_error("active CUDA arena resource is missing");
    return *found->second;
}

CudaBlockRuntime* CudaBackend::Impl::find_block(amr::BlockHandle handle) noexcept
{
    for (auto& entry : active_resources) {
        if (entry.second && entry.second->handle == handle)
            return entry.second.get();
    }
    return nullptr;
}

CudaBlockRuntime& CudaBackend::Impl::first_block() noexcept
{
    const auto arena = store.active_entries().front().arena;
    const auto found = active_resources.find(arena);
    if (found == active_resources.end()) std::terminate();
    return *found->second;
}

const CudaBlockRuntime& CudaBackend::Impl::first_block() const noexcept
{
    const auto arena = store.active_entries().front().arena;
    const auto found = active_resources.find(arena);
    if (found == active_resources.end()) std::terminate();
    return *found->second;
}

} // namespace arch::cuda

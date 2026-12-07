/**
 * @file CudaBackendInternal.h
 * @brief Private resource layout shared by CUDA host-control units.
 *
 * The implementation owns the stream, block stores, immutable EOS/network data
 * and reusable workspaces. Functional control units define its methods; typed
 * kernel launch interfaces remain separate from this ownership declaration.
 */

#pragma once

#include "physics/boundary/BoundaryDiagnostics.h"
#include "physics/boundary/BoundaryFlux.h"
#include "cuda/runtime/CudaBackend.h"
#include "cuda/runtime/diffusion/CudaBackendDiffusion.h"
#include "cuda/runtime/hydro/CudaBackendHydro.h"
#include "cuda/runtime/amr/CudaBackendExchange.h"
#include "cuda/runtime/amr/CudaBackendAmrFlux.h"
#include "amr/flux/AmrFluxExecutionPlan.h"
#include "cuda/runtime/CudaBackendTypes.h"
#include "cuda/runtime/burn/sparse/CudaBackendBurnSparse.h"
#include "cuda/runtime/burn/CudaBackendBurn.h"
#include "cuda/runtime/DeviceBlockStore.h"

#include "cuda/hydro/boundary/BoundaryPlan.h"
#include "cuda/common/DeviceAllocation.h"
#include "cuda/microphysics/eos/helm_eos_loader.h"
#include "cuda/microphysics/network/device_network_owner.h"
#include "physics/eos/IdealGas.h"
#include "physics/eos/HelmEos.h"
#include "physics/eos/tabular/Tabular3DEOS.h"
#include "physics/eos/tabular/Tabular4DEOS.h"

#include <cuda_runtime.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace arch::cuda {

std::size_t slot_index(state::StateSlot slot);

inline bool complete_token(state::CompletionToken token) noexcept
{
    return state::is_complete(token);
}

std::size_t burn_workspace_bytes(
    const dispatch::ResolvedExecutionPlan& plan, std::size_t active_cells,
    int species_count);

template <class Function>
decltype(auto) visit_eos(
    std::variant<std::monostate, IdealGasView, HelmEosView,
                 Tabular3DEOSView, Tabular4DEOSView>& eos,
    Function&& function)
{
    return std::visit(
        [&]<class Eos>(Eos& value) -> decltype(auto) {
            if constexpr (std::is_same_v<Eos, std::monostate>)
                throw std::logic_error("CUDA EOS owner is unavailable");
            else
                return function(value);
        },
        eos);
}


class StreamOwner {
public:
    StreamOwner() = default;
    ~StreamOwner();
    StreamOwner(const StreamOwner&) = delete;
    StreamOwner& operator=(const StreamOwner&) = delete;

    void create(int device_ordinal);
    cudaStream_t get() const noexcept { return stream_; }

private:
    cudaStream_t stream_ = nullptr;
    int device_ordinal_ = -1;
};

class EventOwner {
public:
    EventOwner() = default;
    ~EventOwner();
    EventOwner(const EventOwner&) = delete;
    EventOwner& operator=(const EventOwner&) = delete;
    EventOwner(EventOwner&& other) noexcept;
    EventOwner& operator=(EventOwner&& other) noexcept;

    void create(int device_ordinal);
    void record(cudaStream_t stream);
    bool ready() const;

private:
    void release() noexcept;

    cudaEvent_t event_ = nullptr;
    int device_ordinal_ = -1;
};

struct DeviceStateStorage {
    DeviceAllocation<double> rho;
    DeviceAllocation<double> mom_u;
    DeviceAllocation<double> mom_v;
    DeviceAllocation<double> mom_w;
    DeviceAllocation<double> eng;
    DeviceAllocation<double> enuc_rate;
    DeviceAllocation<double> species;
    int total_size = 0;
    int species_count = 0;
    // Baked into every derived view so configure refreshes slot bindings.
    arch::boundary::BoundaryFluxCaptureView capture{};

    void allocate(int total, int count);
    DeviceStateView view() const noexcept;
};

struct DeviceAmrFluxSurfaceStorage {
    DeviceAllocation<double> values;
    int cell_count = 0;
    int species_count = 0;

    void allocate(int cells, int species);
    DeviceAmrFluxSurfaceView view() const noexcept;
};

// Account explicit backend metadata at the actual enqueue site. Field-region
// transfers and native sparse-provider traffic retain their existing owners.
void enqueue_cuda_metadata_upload(void* destination, const void* source,
    std::size_t bytes, cudaStream_t stream, backend::BackendCounters& counters,
    const char* operation);

struct CudaBlockRuntime {
    amr::BlockHandle handle;
    backend::StorageGeneration generation;
    std::array<DeviceStateStorage, 3> state_storage;
    std::array<DeviceStateView, 3> slots{};
    /**
     * @brief Lazily owned physical-surface observer, shared by all stage slots.
     *
     * One allocation set per block: the three slot views observe the same
     * planes, so the cached initial F(Y0) stage stays a single shared leaf.
     * Ordinary runs never configure it and keep null pointers.
     */
    struct BoundaryFluxObserverStorage {
        std::array<ReusableDeviceAllocation<double>, 6> stage, initial;
        std::array<bool, 6> owned{};
        std::array<std::size_t, 6> active_elements{}; // Shape, independent of grow-only capacity.
        double weight = 1., initial_weight = 0.;
        bool save_initial = false;

        arch::boundary::BoundaryFluxCaptureView view() const noexcept
        {
            arch::boundary::BoundaryFluxCaptureView result;
            for (int face = 0; face < 6; ++face) {
                result.stage[face] = owned[face] ? stage[face].get() : nullptr;
                result.initial[face] = owned[face] ? initial[face].get() : nullptr;
            }
            result.weight = weight;
            result.initial_weight = initial_weight;
            result.save_initial = save_initial;
            return result;
        }
    };
    BoundaryFluxObserverStorage boundary_flux_observer;
    std::array<std::array<ReusableDeviceAllocation<boundary::ScalarBoundaryCondition>, 6>, 3> user_boundary_controls;
    ReusableDeviceAllocation<int> user_boundary_indices;
    ReusableDeviceAllocation<double> user_boundary_values;
    DeviceStateStorage face_flux;
    DeviceStateStorage hydro_delta;
    DeviceStateStorage diffusion_delta;
    DeviceStateStorage diffusion_initial_delta;
    std::array<DeviceAmrFluxSurfaceStorage, 6> amr_flux_register;
    std::array<DeviceAmrFluxSurfaceStorage, 6> amr_initial_flux;
    DeviceAllocation<double> cfl_candidates;
    // EOS-derived scratch has no checkpoint/state identity beyond one stage.
    DeviceAllocation<double> mean_pressure, mean_sound_speed;
    // Refinement indicators still own a separate per-block EOS latch.
    DeviceAllocation<int> cfl_status;
    DeviceAllocation<double> diffusion_dt_candidates;
    DeviceAllocation<double> diffusion_dt_result;
    DeviceAllocation<int> diffusion_status;
    DeviceAllocation<std::byte> burn_workspace_storage;
    DeviceAllocation<reduction::ReductionCandidate> burn_candidates;
    DeviceAllocation<int> burn_statuses;
    DeviceAllocation<DeviceBurnSummary> burn_summary;
    DeviceAllocation<double> cell_volume;
    std::array<DeviceAllocation<double>, 3> face_area_lower;
    std::array<DeviceAllocation<double>, 3> face_area_upper;
    Physical::Gravity::GravityPatchView self_gravity{};
    std::uint64_t gravity_generation=0;
    DeviceGridView grid{};
    DeviceCompiledBoundaryPlan boundary;
    DeviceAllocation<DeviceBoundaryTransfer> boundary_transfers;

    CudaBlockRuntime(
        const amr::Block& block, amr::BlockHandle requested_handle,
        backend::StorageGeneration requested_generation,
        int expected_species_count, int device_ordinal,
        const boundary::BoundaryPlan& logical_boundary, std::optional<boundary::HydroBoundaryView> hydro_boundary,
        const CudaLaunchConfig& launch, cudaStream_t stream,
        backend::BackendCounters& counters);

    DeviceStateView require_access(
        backend::BackendStateAccess access) const;

    std::uint64_t copy_host_device_region(
        DeviceStateView device, const backend::HostStateTransferView& host,
        state::StateRegion region, cudaMemcpyKind direction,
        cudaStream_t stream);
};

struct CudaAmrFluxRouteStorage {
    amr::BlockHandle source{};
    int direction = -1;
    amr::AmrCompiledFluxRegistrationRoute compiled{};
    DeviceAllocation<amr::AmrFluxRegistrationTarget> targets;
    DeviceAllocation<amr::AmrFluxRegistrationTerm> terms;
    // Source face and scalar offset in the existing compact surface.
    std::vector<std::array<int, 2>> capture_offsets;
    unsigned int capture_face_mask = 0;
};

struct CudaAmrFluxPlanRuntime {
    amr::TopologyEpoch epoch{};
    std::uint64_t topology_fingerprint = 0;
    std::uint64_t reflux_fingerprint = 0;
    int dimension = 0;
    int species_count = 0;
    bool distributed = false;
    std::optional<state::CompletionToken> captured_stage;
    bool register_upload_ready = false;
    std::vector<CudaBlockRuntime*> runtime_blocks;
    std::vector<DeviceAmrFluxBlockView> host_blocks;
    DeviceAllocation<DeviceAmrFluxBlockView> device_blocks;
    std::vector<std::unique_ptr<CudaAmrFluxRouteStorage>> routes;
    std::map<std::pair<amr::BlockHandle, int>, std::size_t> route_index;
    amr::AmrCompiledRefluxPlan compiled_reflux{};
    DeviceAllocation<int> reflux_status;
    DeviceAllocation<amr::AmrRefluxTarget> reflux_targets;
    DeviceAllocation<amr::AmrRefluxContribution> reflux_contributions;
    std::vector<amr::AmrFluxSurfaceRequirement> surface_requirements;

    const CudaAmrFluxRouteStorage* find_route(
        amr::BlockHandle source, int direction) const noexcept;
};

std::unique_ptr<CudaAmrFluxPlanRuntime> make_cuda_amr_flux_plan_runtime(
    const amr::AmrFluxTopologyPlan& topology,
    const amr::RefluxPlan& reflux,
    std::span<const DeviceStoreEntry> entries,
    const std::map<DeviceArenaSlot, std::unique_ptr<CudaBlockRuntime>>&
        resources,
    int expected_species_count, bool cache_initial_operator,
    cudaStream_t stream, backend::BackendCounters& counters);

std::array<CudaAmrFluxDirectionRouteView, 3> make_cuda_amr_route_views(
    const CudaAmrFluxPlanRuntime* plan, amr::BlockHandle source);

/** Private field backup for the original Runtime macro transaction.
 * Physical allocations stay in the active store. Copies cover all three
 * logical slots, including ghosts/padding, before the first stage can rotate.
 */
struct CudaHydroAttempt {
    struct Block {
        backend::BackendStateAccess access;
        CudaBlockRuntime* owner = nullptr;
        std::array<DeviceStateView,3> original_slots;
        std::array<DeviceStateStorage,3> saved;
    };
    std::vector<std::unique_ptr<Block>> blocks;
    CudaAmrFluxPlanRuntime* flux = nullptr;
    state::RepairBudget stage_repairs, reflux_repairs;
    explicit CudaHydroAttempt(int species)
        : stage_repairs(species), reflux_repairs(species) {}
};

struct CudaBackend::Impl {
    struct RetiredCudaResources {
        DeviceRetirementFence fence{};
        EventOwner event;
        std::map<DeviceArenaSlot, std::unique_ptr<CudaBlockRuntime>> resources;
        std::unique_ptr<CudaAmrFluxPlanRuntime> amr_flux;
    };

    std::weak_ptr<Physical::Gravity::GravityExecution> gravity_execution;
    int device_ordinal;
    CudaLaunchConfig launch;
    StreamOwner stream;
    std::unique_ptr<DeviceSpeciesOwner> species_owner;
    std::unique_ptr<HelmEosDeviceOwner> helm_owner;
    std::unique_ptr<Tabular3DEOSDeviceOwner> tabular3_owner;
    std::unique_ptr<Tabular4DEOSDeviceOwner> tabular4_owner;
    SpeciesPODView species_view{};
    // All transport launches on this backend are ordered on `stream`. One
    // bounded scratch allocation is therefore shared across every block/stage.
    DeviceAllocation<double> species_workspace_storage;
    SpeciesWorkspaceView species_workspace{};
    // Compact per-block results, reused only after the previous batch drained.
    // Capacity follows the largest requested batch (no field-sized staging).
    struct HydroBatchScratch {
        std::unique_ptr<DeviceAllocation<double>> dt;
        std::unique_ptr<DeviceAllocation<int>> status;
        std::vector<int> host_status;

        std::unique_ptr<DeviceAllocation<double>> repairs;
        std::vector<double> host_repairs;
        void ensure_repairs(std::size_t count, int species) {
            const auto size = count * (state::RepairView::fixed_size + 2 * species);
            host_repairs.resize(size);
            if (!repairs || repairs->size() < size) {
                auto next = std::make_unique<DeviceAllocation<double>>();
                next->allocate(size); repairs.swap(next);
            }
        }
        void ensure_capacity(std::size_t count)
        {
            host_status.resize(count);
            if (count == 0 || (dt && dt->size() >= count)) return;
            auto next_dt = std::make_unique<DeviceAllocation<double>>();
            auto next_status = std::make_unique<DeviceAllocation<int>>();
            next_dt->allocate(count);
            next_status->allocate(count);
            dt.swap(next_dt);
            status.swap(next_status);
        }
    } hydro_batch;
    HydroBatchScratch diffusion_batch;
    HydroBatchScratch reflux_batch;
    ReusableDeviceAllocation<DeviceDiffusionBatchBlock> diffusion_bindings;
    ReusableDeviceAllocation<DeviceStateCopyBlock> state_copy_bindings;
    // Optional endpoint diagnostic only: compact bindings/results, no field
    // storage. Calls quiesce the owner stream before growth/reuse/destruction.
    ReusableDeviceAllocation<DeviceDiffusionActivityBlock> diffusion_activity_bindings;
    ReusableDeviceAllocation<DeviceDiffusionActivityResult> diffusion_activity_results;
    ReusableDeviceAllocation<DeviceBurnSummary> burn_batch_summaries;
    ReusableDeviceAllocation<DeviceBurnBatchBlock> burn_bindings;
    ReusableDeviceAllocation<DeviceHydroBatchBlock> hydro_bindings;
    ReusableDeviceAllocation<DeviceHydroDtBatchBlock> hydro_dt_bindings;
    ReusableDeviceAllocation<DeviceBoundaryBatchBlock> boundary_bindings;
    struct ExchangeScratch {
        ReusableDeviceAllocation<DeviceExchangeBlock> blocks;
        struct Phase {
            ReusableDeviceAllocation<DeviceExchangeOperation> operations;
            ReusableDeviceAllocation<double> values;
        };
        std::array<Phase, 3> phases;
        ReusableDeviceAllocation<DeviceCoarseFineTransfer> transfers;
        ReusableDeviceAllocation<DeviceCoordinateSeamTransfer> seam_transfers;
        ReusableDeviceAllocation<double> coarse_values;
        ReusableDeviceAllocation<int> status;
    } exchange_scratch;
    // Indicators retain capacity across regrids, not field values. The ordered
    // evaluator completes before any buffer is grown or reused.
    struct RefinementScratch {
        std::unique_ptr<DeviceAllocation<std::byte>> selection, bindings;
        std::unique_ptr<DeviceAllocation<double>> arena, summary;
    } refinement_scratch;
    std::variant<std::monostate, IdealGasView, HelmEosView,
                 Tabular3DEOSView, Tabular4DEOSView> eos;
    // One bounded sparse ODE/factor pool serves all blocks on the ordered stream;
    // AMR topology changes must not allocate a separate solver pool per block.
    std::unique_ptr<CudaSparseBurnOwner> sparse_burn_owner;
    std::unique_ptr<DeviceNetworkOwner> dense_network_owner;
    backend::BackendCounters runtime_counters{};
    std::vector<backend::BackendTraceRecord> runtime_trace;
    int species_count = 0;
    std::uint64_t immutable_owner_constructions = 0;
    std::uint64_t next_retirement_fence = 1;
    std::size_t staged_resource_count = 0;
    std::vector<DeviceStoreEntry> initial_entries;
    DeviceBlockStoreLifecycle store;
    std::map<DeviceArenaSlot, std::unique_ptr<CudaBlockRuntime>>
        active_resources;
    std::unique_ptr<CudaAmrFluxPlanRuntime> active_amr_flux;
    std::unique_ptr<CudaHydroAttempt> hydro_attempt;
    std::list<RetiredCudaResources> retired_resources;

    static std::vector<DeviceStoreEntry> make_initial_entries(
        std::span<const backend::BackendTopologyBinding> bindings);

    Impl(std::span<const backend::BackendTopologyBinding> bindings, int device,
         const CudaLaunchConfig& launch_config,
         const SpeciesManager& species);
    ~Impl() noexcept;

    void select_device() const;
    void initialize_species_workspace();
    void checked_quiesce(const char* operation);
    void quiesce_or_terminate() noexcept;
    CudaBlockRuntime& require_block(backend::BackendStateAccess access);
    const CudaBlockRuntime& require_block(
        backend::BackendStateAccess access) const;
    // Observer configuration names live blocks by handle, not by arena slot.
    CudaBlockRuntime* find_block(amr::BlockHandle handle) noexcept;
    using BlockResolver = std::function<
        CudaBlockRuntime&(backend::BackendStateAccess)>;
    // Existing boundary bodies share the same authenticated storage resolver.
    state::CompletionToken execute_physical_boundary_batch(
        std::span<const backend::BackendStateAccess>, state::StateVersion,
        state::CompletionToken, const BlockResolver&);
    backend::BoundaryCells read_boundary_cells(backend::BackendStateAccess,
        std::span<const int>, state::StateRegion, const BlockResolver&);
    void write_boundary_cells(backend::BackendStateAccess, std::span<const int>,
        const backend::BoundaryCells&, const boundary::DiffusionBoundaryStorage&,
        const BlockResolver&);
    // One lowering/execution path serves active slots and the unpublished
    // regrid namespace; only the validated storage resolver differs.
    void execute_coarse_fine_cells(std::span<const backend::BackendStateAccess>,
        const amr::CoarseFineCellPlan&, state::StateSlot, const BlockResolver&,
        bool gather_only, std::span<double> outgoing);
    void exchange_packet(std::span<const backend::BackendStateAccess>,
        std::span<const amr::ExchangePacketSlice>, std::span<std::uint64_t> outgoing,
        std::span<const std::uint64_t> incoming, bool gather, const BlockResolver&);

    void execute_same_level_exchange(
        std::span<const backend::BackendStateAccess>,
        const amr::SameLevelExchangePlan&, state::StateSlot,
        const BlockResolver&);
    void execute_coarse_fine_exchange(
        std::span<const backend::BackendStateAccess>,
        const amr::CoarseFineTransferPlan&, state::StateSlot,
        const BlockResolver&);
    void execute_coordinate_seam_exchange(
        std::span<const backend::BackendStateAccess>,
        std::span<const int>, const amr::CoordinateSeamPlan&,
        state::StateSlot, const BlockResolver&);
    // The same accepted-state observer serves committed Current storage and the
    // authenticated unpublished regrid namespace; only the resolver differs.
    std::vector<double> evaluate_jeans_resolution(
        std::span<const backend::BackendStateAccess>, const BlockResolver&);
    CudaBlockRuntime& first_block() noexcept;
    const CudaBlockRuntime& first_block() const noexcept;

    void initialize_eos(const IdealGas& host, const SpeciesManager& species);
    void initialize_eos(const HelmEos& host, const SpeciesManager&);
    void initialize_eos(
        const Tabular3DEOSHostView& host, const SpeciesManager&);
    void initialize_eos(
        const Tabular4DEOSHostView& host, const SpeciesManager&);
    void finish_eos_upload(const char* operation);
};

// Declare after asynchronous Host-copy sources/destinations and device owners.
// It proves completion before those objects unwind on a recoverable failure.
struct CudaQuiescenceGuard {
    CudaBackend::Impl& owner;
    bool completed = false;
    ~CudaQuiescenceGuard() { if (!completed) owner.quiesce_or_terminate(); }
};

struct CudaBackend::StoreTransaction::Impl {
    static constexpr std::uint8_t kInteriorUploaded = 1U;
    static constexpr std::uint8_t kGhostUploaded = 2U;
    static constexpr std::uint8_t kCompleteCurrent =
        kInteriorUploaded | kGhostUploaded;

    std::shared_ptr<CudaBackend::Impl> owner;
    DeviceBlockStoreLifecycle::Candidate candidate;
    std::map<DeviceArenaSlot, std::unique_ptr<CudaBlockRuntime>> resources;
    std::map<DeviceArenaSlot, std::uint8_t> uploaded_current;
    std::unique_ptr<CudaAmrFluxPlanRuntime> amr_flux;
    bool upload_failed = false;
    bool consumed = false;
    DeviceRetirementFence publication_fence{};
    std::optional<std::list<CudaBackend::Impl::RetiredCudaResources>::iterator> prepared_retirement;

    void release_prepared_retirement_noexcept() noexcept {
        if(prepared_retirement)owner->retired_resources.erase(*prepared_retirement);
        prepared_retirement.reset();
    }

    Impl(std::shared_ptr<CudaBackend::Impl> requested_owner,
         DeviceBlockStoreLifecycle::Candidate requested_candidate,
         std::map<DeviceArenaSlot, std::unique_ptr<CudaBlockRuntime>>
             requested_resources,
         std::map<DeviceArenaSlot, std::uint8_t> requested_uploaded_current)
        noexcept;

    bool current_upload_complete() const noexcept;
};

// Resolve only this authenticated unpublished store; active storage is never a fallback.
CudaBlockRuntime& resolve_staged_block(CudaBackend::StoreTransaction::Impl&,
    backend::BackendStateAccess);

} // namespace arch::cuda

/**
 * @file AMRControl.h
 * @brief Binds Host AMR storage, hierarchy, exchange, and reflux services.
 *
 * Active block handles connect the logical hierarchy to execution storage.
 * This controller publishes those bindings and caches the corresponding flux
 * plans; scalar transfer and reflux mathematics live in the shared AMR leaves.
 */

#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <span>

#include "amr/flux/AmrFluxPlan.h"
#include "amr/topology/AmrTree.h"
#include "core/MpiCollective.h"
#include "amr/flux/FluxRegister.h"
#include "amr/exchange/GhostExchange.h"
#include "amr/storage/MemoryPool.h"

#include "numerics/curvilinear/GridMetrics.h"

namespace amr {

/**
 * @brief Central controller for AMR, packing the MemoryPool, AmrTree,
 *        GhostExchange, and FluxRegister into a single manageable struct.
 */
struct AMRControl {
    std::shared_ptr<MemoryPool> pool;
    std::shared_ptr<AmrTree> tree;
    GhostExchange ghost_exchange;
    FluxRegister flux_register;

    void BindActiveHandles(std::span<const BlockHandle> handles)
    {
        if (handles.empty())
            throw std::invalid_argument(
                "AMR active-handle binding cannot be empty");
        PublishActiveHandlesNoexcept(handles);
    }

    /**
     * Publish a handle span which has already been validated and whose owner
     * outlives this controller.  Dynamic topology transactions use this only
     * in their no-throw publication tail.
     */
    void PublishActiveHandlesNoexcept(
        std::span<const BlockHandle> handles) noexcept
    {
        active_handles_ = handles;
        std::atomic_store_explicit(
            &reflux_topology_plan_, std::shared_ptr<const CachedRefluxPlan>{},
            std::memory_order_release);
        std::atomic_store_explicit(
            &flux_topology_plan_,
            std::shared_ptr<const AmrFluxTopologyPlan>{},
            std::memory_order_release);
    }

    std::span<const BlockHandle> ActiveHandles() const
    {
        if (active_handles_.empty())
            throw std::logic_error("AMR active handles are not bound");
        return active_handles_;
    }

    /** Borrow the exact currently published immutable flux plan without creating
     * or replacing it. A stage retains this lease to avoid dangling route views
     * and compares the live cache owner before consuming its frozen topology.
     */
    std::shared_ptr<const AmrFluxTopologyPlan> FluxTopologyPlanLease() const noexcept
    {
        return std::atomic_load_explicit(&flux_topology_plan_,std::memory_order_acquire);
    }

    const AmrFluxTopologyPlan& RequireFluxTopologyPlan(int species_count,
        int source_block = -1)
    {
        const auto handles = ActiveHandles();
        const int dimension = tree->GetRootGridDim();
        auto cached = std::atomic_load_explicit(
            &flux_topology_plan_, std::memory_order_acquire);
        if (cached && cached->species_count == species_count
            && cached->dimension == dimension
            && cached->epoch == handles.front().epoch
            && matches_amr_flux_geometry(*cached,*pool,tree->GetActiveBlocks(),source_block))
            return *cached;

        std::lock_guard lock(flux_plan_mutex_);
        cached = std::atomic_load_explicit(
            &flux_topology_plan_, std::memory_order_acquire);
        if (!cached || cached->species_count != species_count
            || cached->dimension != dimension
            || cached->epoch != handles.front().epoch
            || !matches_amr_flux_geometry(*cached,*pool,tree->GetActiveBlocks(),source_block)) {
            cached = std::make_shared<const AmrFluxTopologyPlan>(build_amr_flux_topology_plan(
                *pool, tree->GetActiveBlocks(), handles, dimension, species_count,
                &tree->GetRootGrid(), tree->PartitionRank(), tree->PartitionSize()));
            std::atomic_store_explicit(
                &reflux_topology_plan_,
                std::shared_ptr<const CachedRefluxPlan>{},
                std::memory_order_release);
            std::atomic_store_explicit(
                &flux_topology_plan_, cached, std::memory_order_release);
        }
        return *cached;
    }

    const RefluxPlan& RequireRefluxTopologyPlan(int species_count)
    {
        const auto& topology = RequireFluxTopologyPlan(species_count,-1);
        auto cached = std::atomic_load_explicit(
            &reflux_topology_plan_, std::memory_order_acquire);
        if (cached && cached->topology_fingerprint == topology.fingerprint)
            return cached->plan;
        std::lock_guard lock(flux_plan_mutex_);
        cached = std::atomic_load_explicit(
            &reflux_topology_plan_, std::memory_order_acquire);
        if (!cached || cached->topology_fingerprint != topology.fingerprint) {
            cached = std::make_shared<const CachedRefluxPlan>(
                CachedRefluxPlan{topology.fingerprint,
                    build_amr_reflux_topology_plan(*pool, topology)});
            std::atomic_store_explicit(
                &reflux_topology_plan_, cached, std::memory_order_release);
        }
        return cached->plan;
    }

    /** Complete local Hydro work on the initializing thread before a collective.
     * Call only from a consistently bound distributed Host lane, after OMP joins.
     */
    void CompleteDistributedHydroPhase(std::exception_ptr failure) const {
#if ARCH_MPI_ENABLED
        const auto [rank, size] = arch::mpi::require_world();
        arch::mpi::prepare([&] {
            if (!tree || size < 2 || tree->PartitionRank() != rank || tree->PartitionSize() != size)
                throw std::invalid_argument("distributed Hydro communicator/topology mismatch");
            if (failure)
                std::rethrow_exception(failure);
        });
#else
        (void)failure;
        throw std::logic_error("distributed Hydro requires ARCH_ENABLE_MPI=ON");
#endif
    }

    /** Run existing local patch work, then register all face values together.
     * Allocation/gather/solver rejection is agreed before any rank enters the
     * registration exchange. Failed captures are discarded without receipts.
     */
    template <class LocalSolve>
    void ExecuteDistributedHydroStage(std::uint64_t stage, double weight, LocalSolve&& solve) {
#if ARCH_MPI_ENABLED
        const auto [rank, size] = arch::mpi::require_world();
        std::shared_ptr<const AmrFluxTopologyPlan> topology;
        std::optional<FluxRegister::HostStageCapture> capture;
        arch::mpi::prepare([&] {
            if (!tree || size < 2 || tree->PartitionRank() != rank ||
                tree->PartitionSize() != size || !amr_plan_detail::is_finite_binary64(weight) ||
                weight <= 0.)
                throw std::invalid_argument("invalid distributed Hydro stage binding");
            (void)RequireFluxTopologyPlan(flux_register.GetNumSpecies());
            topology = FluxTopologyPlanLease();
            capture.emplace(flux_register, *topology, weight);
        });
        arch::mpi::prepare([&] {
            std::forward<LocalSolve>(solve)();
            if (FluxTopologyPlanLease() != topology)
                throw std::invalid_argument("Host Hydro topology changed during stage");
            (void)capture->complete_values();
        });
        flux_register.ApplyDistributedRegistrationStage(*pool, *tree, ActiveHandles(), *topology,
                                                        capture->complete_values(), stage, weight);
#else
        (void)stage;
        (void)weight;
        (void)solve;
        throw std::logic_error("distributed Hydro requires ARCH_ENABLE_MPI=ON");
#endif
    }

    /** Explicit collective boundary; every rank calls after all stage registrations. */
    void ApplyDistributedReflux(double dt, FluidState Block::* state_ptr,
                                std::uint64_t completed_stages) {
        flux_register.ExecuteDistributedReflux(pool, *tree, active_handles_, dt, state_ptr,
                                               completed_stages);
    }

    void ApplyReflux(double dt, FluidState Block::* state_ptr = &Block::fluid_state) {
        const auto& active_blocks = tree->GetActiveBlocks();
        const auto& plan = RequireRefluxTopologyPlan(
            flux_register.GetNumSpecies());
        const auto& topology=RequireFluxTopologyPlan(
            flux_register.GetNumSpecies(),-1);
        // Fixed-grid MPI still uses this legacy empty local operation. Mixed-level
        // contributions must enter through the explicit all-rank boundary above.
        if (tree->PartitionSize() > 1 && !topology.routes.empty())
            throw std::invalid_argument("MPI reflux requires the collective stage boundary");
        flux_register.ValidateTopologyIdentity(topology.fingerprint);
        flux_register.ExecuteRefluxPlan(
            plan, pool, active_blocks, ActiveHandles(), state_ptr, dt);
    }

    AMRControl(int max_blocks, int dim) {
        pool = std::make_shared<MemoryPool>(max_blocks, dim);
        tree = std::make_shared<AmrTree>(pool);
        flux_register.Resize(max_blocks, dim);
    }

private:
    std::span<const BlockHandle> active_handles_{};
    std::shared_ptr<const AmrFluxTopologyPlan> flux_topology_plan_;
    struct CachedRefluxPlan {
        std::uint64_t topology_fingerprint;
        RefluxPlan plan;
    };
    std::shared_ptr<const CachedRefluxPlan> reflux_topology_plan_;
    std::mutex flux_plan_mutex_;
};

} // namespace amr

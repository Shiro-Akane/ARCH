/** @file SelfGravity.h
 * Backend-independent domain-field owner. Prepare is serial; patch consumers only read a fully
 * published field. No solve is hidden in patch callbacks or output routines.
 * Workflow:
 * 1. Receive active density with mesh and generation identity.
 * 2. Declare the backend-independent self-gravity domain-field owner.
 * 3. Publish a checked potential/acceleration field for the requested stage.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "amr/flux/AmrFluxPlan.h"
#include "numerics/curvilinear/GridGeometryView.h"
#include "grid/ScalarFieldView.h"
#include "numerics/elliptic/CompositePoisson.h"
#include "physics/boundary/BoundaryTypes.h"
#include "physics/boundary/UserBoundary.h"
#include "physics/gravity/GravitySolveTypes.h"
#include "physics/gravity/IGravityPolicy.h"
#include "physics/gravity/self/GravityBoundaryDiagnostics.h"

namespace arch::driver { class GravityStage; }
namespace amr { struct EllipticMeshBinding; }
namespace arch::state { struct CompletionToken; }
namespace arch::multigrid { struct SolveReport; }
namespace Physical::Gravity {
struct GravitySolveRequest;
struct GravitySolveIdentity;
class GravityExecution;
struct GravityPatchView;

class SelfGravity final : public IGravityPolicy {
public:
    explicit SelfGravity(GravityConfig config,
                         const arch::boundary::UserBoundarySelection* user_boundaries = nullptr);
    ~SelfGravity();
    /** Bind using the actual stage or restart time. */
    void bind(amr::EllipticMeshBinding binding, double time = 0.) const;
    arch::state::CompletionToken prepare(const GravitySolveRequest&) const;
    void invalidate() const noexcept;
    void clear_solver_initial_guess() const noexcept;
    bool is_bound() const noexcept { return work_ != nullptr; }
    void save_macro_step_state(amr::TopologyEpoch active_epoch) const;
    void rollback_macro_step_for_retry() const;
    void prepare_macro_step_commit() const;
    void commit_macro_step_state() const noexcept;
    /** Count completed rollback restorations of a rebuilt boundary operator. */
    std::uint64_t reverted_boundary_rebuilds() const noexcept { return reverted_boundary_rebuilds_; }
    void abort_macro_step_noexcept() const noexcept;
    void set_execution(std::shared_ptr<GravityExecution>) const;
    GravityPatchView patch_view(std::size_t block) const;
    std::size_t cell_count() const;
    double timestep(double cfl) const;
    const std::vector<double>& potential() const;
    const std::array<std::vector<double>,3>& acceleration() const;
    const arch::multigrid::SolveReport& report() const;
    double density_mean() const;
    // Wall time bounded by completion fences; no asynchronous launch timing.
    struct Timings { double source_boundary=0., poisson=0., force=0.; };
    /** Read the already fence-completed measurements of the published field. */
    const Timings& timings() const;
    /** Enable an internal Host receipt before preparation; ordinary runs do not track consumers. */
    void begin_host_stage_consumption(double step_dt) const;
    /** Require the exact published input and every real patch force/work consumer. */
    void require_host_stage_consumption(const GravitySolveIdentity&) const;
    /** Retire a Host receipt without publishing diagnostics or retaining borrowed state. */
    void end_host_stage_consumption() const noexcept;
    /** Sample field energy and physical-face pairs for independent accounting. */
    GravityBoundarySnapshot boundary_snapshot() const;
    void add_sources_on_patch(std::vector<FluidVector>&, const FluidState&,
        const Grid&, double, void* = nullptr) const override;
    void add_flux_work_on_patch(std::vector<FluidVector>&, const std::vector<FluidVector>&,
        const FluidState&, const Grid&, double, int) const override;
private:
    struct Workspace;
    Workspace& workspace() const;
    /** Resolve the explicit per-side policy for the requested stage time. */
    arch::elliptic::CompositeBoundary current_boundary(const Workspace&,double) const;
    /** Rebuild the topology-bound operator after a side structure change. */
    void rebuild_boundary(arch::elliptic::CompositeBoundary) const;
    GravityConfig config_;
    mutable std::unique_ptr<Workspace> work_;
    mutable std::shared_ptr<GravityExecution> execution_;
    // Internal transaction observer only. It never changes force/work kernels,
    // field publication or the Poisson tolerance.
    mutable bool host_consumption_requested_ = false;
    mutable double host_consumption_dt_ = 0.;
    mutable std::uint64_t high_water_generation_ = 0;
    mutable std::uint64_t reverted_boundary_rebuilds_ = 0;
    mutable bool macro_savepoint_active_ = false;
    mutable bool macro_had_bound_epoch_ = false;
    mutable amr::TopologyEpoch macro_saved_epoch_{};
    mutable double macro_saved_boundary_time_ = 0.;
    mutable std::unique_ptr<Workspace> macro_pre_rebuild_work_;
    // Immutable callback selection captured at construction and kept live for
    // every run; the referenced config/species outlive the simulation scope.
    arch::boundary::GravityBoundaryFunction user_callback_;
    const SimConfig* user_config_=nullptr;
    const SpeciesManager* user_species_=nullptr;
};
}

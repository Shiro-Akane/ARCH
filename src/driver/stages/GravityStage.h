/** @file GravityStage.h
 * Domain solve lifecycle and explicit output/CFL preparation for the Driver.
 * Workflow:
 * 1. Receive a resolved configuration, stage request and current state identity.
 * 2. Declare gravity stage preparation, invalidation, plotting and timestep hooks.
 * 3. Hand completed state and diagnostics to the next scheduled stage.
 */

#pragma once

#include <array>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "driver/schedule/StageScheduler.h"
#include "io/IO.h"
#include "physics/gravity/GravitySolveTypes.h"
#include "physics/gravity/GravitySourceTypes.h"
#include "physics/gravity/self/GravityBoundaryDiagnostics.h"

namespace Physical::Gravity { class IGravityPolicy; class SelfGravity; }
namespace arch::driver {
class DriverRuntime;
class GravityStage final : public scheduler::HydroStagePreparation {
public:
    GravityStage(DriverRuntime&, const Physical::Gravity::IGravityPolicy*);
    ~GravityStage() override = default;
    state::CompletionToken prepare(const scheduler::HydroStagePreparationRequest&) override;
    void prepare_current(double time, bool reset_solver_history);
    void invalidate() const override;
    double timestep() const;
    std::vector<io::PlotScalarField> plot_fields() const;
    bool active() const { return gravity_!=nullptr; }
    /** Journal capability is independent of the physical field qualification gate. */
    bool supports_macro_step_journal(state::ExecutionSide) const noexcept override;
    bool macro_step_journal_active() const noexcept override { return journal_active_; }
    /** Freeze accepted observer state before any macro-step fluid producer runs. */
    void begin_macro_step() override;
    /** Accept only the exact prepared descriptor and genuinely consumed field. */
    void accept(const scheduler::StageDescriptor&) override;
    /** Publish/discard preallocated records; neither operation performs file I/O. */
    void commit_macro_step() noexcept override;
    void discard_macro_step() noexcept override;
    void rollback_macro_step_for_retry() override;
    /** Flush an already accepted macro-step; an I/O failure remains an explicit run failure. */
    void flush_committed_diagnostics();
private:
    state::CompletionToken solve(state::StateSlot, const state::StateResidencyLedger&, double, int);
    DriverRuntime& runtime_;
    const Physical::Gravity::SelfGravity* gravity_;
    amr::TopologyEpoch epoch_{};
    std::uint64_t generation_=0;
    std::ofstream diagnostics_,boundary_diagnostics_;
    std::optional<Physical::Gravity::GravityBoundarySnapshot> boundary_snapshot_;
    double boundary_exchange_=0.;
    struct DiagnosticRow { std::string solve,boundary; };
    struct PreparedFrame {
        scheduler::HydroMethod method;
        scheduler::StageDescriptor descriptor;
        Physical::Gravity::GravitySolveIdentity source;
        double input_time=0.,step_dt=0.;
    };
    // At most three supported RK stages; rows are formatted before patch work.
    // Storage/publication leases remain monotonic even after a failed attempt.
    bool journal_active_=false;
    amr::TopologyEpoch journal_saved_epoch_{};
    std::optional<PreparedFrame> prepared_;
    std::optional<scheduler::HydroMethod> journal_method_;
    double journal_start_=0.,journal_dt_=0.;
    std::array<DiagnosticRow,3> pending_rows_,committed_rows_;
    std::size_t pending_count_=0,committed_count_=0;
    std::size_t expected_count_=0;
    std::optional<Physical::Gravity::GravityBoundarySnapshot> pending_boundary_snapshot_;
    double pending_boundary_exchange_=0.;
};
}

/**
 * @file Step.h
 * @brief Host storage for a synchronous, leaf-only finite volume update.
 *
 * Each stage gathers the current role in physical order. One halo on either
 * side of each block comes from the adjacent leaf with its true cell width.
 * The tree and its Morton order remain authoritative for publication.
 */
#pragma once

#include <memory>
#include <vector>
#include "driver/srhd/Executor.h"
#include "driver/srhd/HeatPool.h"

namespace arch::srhd {

class Step final : public Executor {
    using Slot = FluidState amr::Block::*;
    static Slot field(Role role)
    {
        return role==Role::Accepted ? &amr::Block::fluid_state :
               role==Role::Trial ? &amr::Block::state_scratch : &amr::Block::state_next;
    }
    Layout layout_;
    std::vector<Cell> cells_;
    std::vector<Traces> edges_;
    std::vector<SrConserved> faces_;
    // Empty for an ideal fluid. There is one linear workspace per serial
    // executor, never a matrix per grid point.
    struct Mixture {
        BurnWorkspace work;
        std::vector<Fractions> cells, lower, upper, flux;
    };
    std::unique_ptr<Mixture> mix_;
    std::unique_ptr<HeatPool> heat_;
    double heat_stage(const Line&, int i, double start, double dt, double weight);
    Line view();
    double estimate(amr::AMRControl&, double cfl) override;
    void begin(amr::AMRControl&) override {}
    void burn(amr::AMRControl&,double dt,bool first,const Inspection&) override;

    void gather(amr::AMRControl&, Slot);
    Traces traces(const Line&, int i, double fraction);
    void stage(amr::AMRControl&, Stage, double dt, const Inspection&) override;
    void tag(amr::AMRControl&);
    void prolong(const amr::Block& parent, int index, amr::Block& child);
    void restrict_parent(const amr::Block** children, amr::Block& parent);
    bool regrid(amr::AMRControl&, Role, const Observer&, const Inspection&) override;
    void commit() noexcept override;

public:
    Step(const SimConfig&, const Material&, SrState, int capacity=0);
    void import_state(amr::AMRControl&) override { gathered_ = nullptr; }
    void export_state(amr::AMRControl&) override {}
    double accepted_heat(int id, int k) const override;
    void restore_heat(int id, int k, double Q) override;
    void report() const override {}
};

} // namespace arch::srhd

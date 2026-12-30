/**
 * @file Step.h
 * @brief Host storage for a synchronous, leaf-only finite volume update.
 *
 * Each stage gathers the current role in physical order. One halo on either
 * side of each block comes from the adjacent leaf with its true cell width.
 * The tree and its Morton order remain authoritative for publication.
 */
#pragma once

#include <functional>
#include <limits>
#include <memory>
#include <vector>
#include "amr/AMRControl.h"
#include "driver/srhd/Host.h"
#include "driver/srhd/HeatPool.h"
#include "numerics/srhd/Reconstruction.h"

namespace arch::srhd {

struct Statistics {
    long long faces{}, interfaces{}, limited{}, constant{}, regrids{}, refined{}, coarsened{};
    long long reaction_calls{}, skipped{}, substeps{}, rejected_substeps{}, iterations{};
    double dt_burn{1.e99}, peak_release{}, max_residual{};
    long long heat_stages{}, heat_points{}, heat_interfaces{};
    double min_conductivity{std::numeric_limits<double>::infinity()}, conductivity{};
    double max_face_flux{}, max_heat_flux{}, max_heat_speed{}, max_relaxation_cfl{};
};

enum class Checkpoint { Reaction, Interface, Heat, Migration, Activated };
using Inspection = std::function<void(Checkpoint)>;

class Step {
    static constexpr int n = amr::BLOCK_NX;
    using Slot = FluidState amr::Block::*;
    using Observer = amr::AmrTree::PreApplyRegridObserver;
    struct Cell {
        FaceState center;
        double dx, enuc;
    };
    struct Traces { FaceState lower, upper; };

    const SimConfig& cfg_;
    const Material& material_;
    SrState model_;
    dispatch::BoundaryFeature left_, right_;
    dispatch::LimiterId limiter_;
    bool linear_;
    double root_dx_;
    std::vector<amr::Block*> order_;
    std::vector<int> offset_;
    std::vector<Cell> cells_;
    std::vector<Traces> edges_;
    std::vector<SrConserved> faces_;
    Statistics accepted_, trial_;
    // Empty for an ideal fluid. There is one linear workspace per serial
    // executor, never a matrix per grid point.
    struct Mixture {
        BurnWorkspace work;
        std::vector<Fractions> cells, lower, upper, flux;
    };
    std::unique_ptr<Mixture> mix_;
    std::unique_ptr<HeatPool> heat_;
    void prepare_heat(int i, double Q, const Fractions& x);
    Hlle heat_face(int f, int count, const FaceState& a, const FaceState& b);
    double heat_stage(int i, int count, double start, double dt, double weight);
    const Fractions& face_x(int f, int count, bool right) const;
    void burn(amr::AMRControl&,double dt,bool first,const Inspection&);

    void gather(amr::AMRControl&, Slot);
    Stencil stencil(int i) const;
    Traces traces(int i, double fraction);
    void stage(amr::AMRControl&, Slot, Slot, double dt, double weight, const Inspection& inspect);
    void tag(amr::AMRControl&);
    void prolong(const amr::Block& parent, int index, amr::Block& child);
    void restrict_parent(const amr::Block** children, amr::Block& parent);
    bool regrid(amr::AMRControl&, Slot, const Observer&, const Inspection&);
    void rotate() noexcept;

public:
    Step(const SimConfig&, const Material&, SrState, int capacity=0);
    double accepted_heat(int id, int k) const;
    void restore_heat(int id, int k, double Q);
    double courant(amr::AMRControl&, double cfl);
    bool initial_pass(amr::AMRControl&, const Observer& observer = {}, const Inspection& inspect = {});
    void advance(amr::AMRControl&, double dt, bool adapt, const Inspection& inspect = {});
    const Statistics& statistics() const { return accepted_; }
};

} // namespace arch::srhd

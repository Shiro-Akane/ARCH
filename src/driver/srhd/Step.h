/**
 * @file Step.h
 * @brief Host orchestration of the conservative 1D stage on borrowed planes.
 *
 * Only interiors are persistent. Read fresh views after every rotation.
 * Scratch and candidate slots can be discarded without touching Current.
 */
#pragma once

#include <array>
#include <cmath>
#include <stdexcept>
#include "amr/AMRControl.h"
#include "driver/srhd/Host.h"
#include "numerics/srhd/Hyperbolic.h"

namespace arch::srhd {

class Step {
    static constexpr int n = amr::BLOCK_NX;
    const Material& material_;
    SrState model_;
    dispatch::BoundaryFeature left_, right_;
    std::array<FaceState,n+2> cells_;
    std::array<SrConserved,n+1> faces_;

    void gather(Read input, const Grid& grid)
    {
        for (int i = 0; i < n; ++i) {
            auto& cell = cells_[i+1];
            cell.u = input.load(grid.GetIndex(grid.Is()+i));
            cell.v = material_.recover(cell.u);
        }
        using enum dispatch::BoundaryFeature;
        cells_[0] = left_ == Periodic ? cells_[n] : left_ == Reflecting ? reflect(cells_[1]) : cells_[1];
        cells_[n+1] = right_ == Periodic ? cells_[1] : right_ == Reflecting ? reflect(cells_[n]) : cells_[n];
    }

    void stage(amr::Block& block, const FluidState& current, FluidState& destination,
               double dt_dx, double weight)
    {
        const auto& g = block.grid;
        const auto start = model_.read(block.fluid_state, g.GetTotalSize());
        const auto input = model_.read(current, g.GetTotalSize());
        const auto output = model_.write(destination, g.GetTotalSize());
        gather(input, g);
        for (int f = 0; f <= n; ++f) faces_[f] = hlle(cells_[f], cells_[f+1]);
        for (int i = 0; i < n; ++i) {
            const int index = g.GetIndex(g.Is()+i);
            const auto candidate = rk_update(start.load(index), input.load(index), faces_[i],
                                             faces_[i+1], dt_dx, weight);
            (void)material_.recover(candidate);
            output.store(index, candidate);
            output.set_enuc(index, start.enuc(index));
        }
    }

public:
    Step(const SimConfig& cfg, const Material& material, SrState model)
        : material_(material), model_(model),
          left_(dispatch::parse_boundary(cfg.grid.x1l_boundary_type).value),
          right_(dispatch::parse_boundary(cfg.grid.x1r_boundary_type).value) {}

    double courant(amr::AMRControl& mesh, double cfl)
    {
        const auto& block = mesh.pool->GetBlock(mesh.tree->GetActiveBlocks().at(0));
        const auto& g = block.grid;
        gather(model_.read(block.fluid_state, g.GetTotalSize()), g);
        double speed = 0;
        for (const auto& cell : cells_) speed = std::max(speed, signal(waves(cell.v)));
        return cfl*((g.x1_max-g.x1_min)/n)/speed;
    }

    void advance(amr::AMRControl& mesh, double dt)
    {
        auto& block = mesh.pool->GetBlock(mesh.tree->GetActiveBlocks().at(0));
        const double dt_dx = dt/((block.grid.x1_max-block.grid.x1_min)/n);
        stage(block, block.fluid_state, block.state_next, dt_dx, 1.0);
        stage(block, block.state_next, block.state_scratch, dt_dx, 0.5);
        std::swap(block.fluid_state, block.state_scratch);
    }
};

} // namespace arch::srhd

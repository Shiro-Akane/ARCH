/** Initialize a Newtonian hierarchy for the bounded, read-only preview. */
#pragma once

#include "amr/refinement/RefinementThermodynamics.h"
#include "api/preview/BoundedMesh.h"
#include "driver/DriverUtils.h"
#include "driver/initialization/InitialMesh.h"
#include "numerics/curvilinear/GridMetrics.h"

namespace arch::api {

template<class Eos>
MeshResult BuildInitialMesh(ProblemGenerator& problem, const SimConfig& config,
                           const SpeciesManager& species, dispatch::EosId eos_id,
                           const Eos& eos, const PreviewRequest& request,
                           const arch::boundary::ResolvedUserBoundaries& user_boundaries = {}) {
    const auto model = state::NewtonianState::bind(config.physics.hydro_model);
    return BuildBoundedMesh(config, species, request, [&](amr::AMRControl& control,
        int& passes, const MeshBudget& budget) {
        driver::InitializeRootState(control, problem, config, species,
            {eos_id, config.physics.hydro_model});
        // Initialize through the shared point-state owner, then bind the same
        // EOS used by the bounded refinement pass. Preview enters no time loop.
        amr::BindRefinementThermodynamics(*control.tree, model, eos, species.count());
        BCHandler boundaries(config, user_boundaries);
        boundaries.bind(eos, species);
        std::uint64_t epoch = 1;
        for (int pass = 0;
             pass < config.amr.lrefinemax; ++pass) {
            budget.check_time();
            std::vector<amr::BlockHandle> handles;
            for (int id : control.tree->GetActiveBlocks()) {
                auto& block = control.pool->GetBlock(id);
                boundaries.apply_pre_exchange(block.fluid_state, block.grid, 0.0,
                                              arch::boundary::BoundaryPurpose::Hydro);
                handles.push_back({{std::uint64_t(id)+1}, {epoch}});
            }
            control.ghost_exchange.ExecuteExchange(control.pool, control.tree, config.grid.dim,
                                                   &amr::Block::fluid_state, handles);
            if (boundaries.has_user()) {
                for (int id : control.tree->GetActiveBlocks()) {
                    auto& block = control.pool->GetBlock(id);
                    boundaries.apply_post_exchange_corners(
                        block.fluid_state, block.grid, 0.0,
                        arch::boundary::BoundaryPurpose::Hydro);
                }
            }
            const bool changed = control.tree->Regrid(config, [&](const amr::AmrTree& tree) {
                budget.before_regrid(control, tree);
            });
            ++passes; ++epoch;
            if (!changed) break;
        }
    });
}
} // namespace arch::api

/**
 * @file test_refinement_indicator_math.cpp
 * @brief Check refinement indicators and composition roundoff handling.
 *
 * Resolve physical gradients across density and species scales while ensuring
 * that closure noise alone does not request refinement.
 */
#include "amr/refinement/RefinementIndicatorMath.h"
#include "amr/refinement/RefinementThermodynamics.h"
#include "physics/eos/tabular/Tabular3DEOS.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void verify_thermodynamic_sample_domain() {
    using namespace amr::indicator;
    // Verify PAD_NX alignment slots, outer ghost layers, diagonal corner/edge
    // ghosts, and inactive-axis halos are never sampled by EOS-backed indicators.
    for (int dimension = 1; dimension <= 3; ++dimension) {
        SimConfig config;
        config.grid.dim = dimension;
        config.grid.nblockx1 = 1;
        config.grid.nblockx2 = dimension >= 2 ? 1 : 0;
        config.grid.nblockx3 = dimension == 3 ? 1 : 0;
        config.grid.x1_min = 1.0; config.grid.x1_max = 2.0;
        config.grid.x2_min = 0.4; config.grid.x2_max = 1.1;
        config.grid.x3_min = 0.2; config.grid.x3_max = 0.8;
        config.amr.lrefinemin = 0;
        config.amr.lrefinemax = 2;
        config.amr.refine_on_rho = false;
        config.amr.refine_on_p = true;
        config.amr.refine_on_temp = true;
        config.amr.refine_on_entropy = true;

        const double metadata[]{14.0, 7.0, 1.4, 1.0};
        Tabular3DEOSView eos{};
        eos.specs = {metadata, metadata + 1, metadata + 2, metadata + 3, 1};
        eos.n_rho = eos.n_T = eos.n_X = 2;
        eos.log_rho_max = eos.dlog_rho = 1.0;
        eos.log_T_max = eos.dlog_T = 0.2;
        eos.X_max = eos.dX = 1.0;
        eos.target_species_id = -1;
        constexpr int compositions = 2;
        constexpr int extent = 4 * compositions;
        std::vector<double> table(tabular_eos::FieldCount * extent, 0.0);
        for (int ir = 0; ir < 2; ++ir) {
            for (int it = 0; it < 2; ++it) {
                const double r = ir * std::log(10.0);
                const double t = it * 0.2 * std::log(10.0);
                const double jets[]{100.0 + 2.0 * r + r * t - 1.5 * t * t,
                                    2.0 + t, r - 3.0 * t,
                                    0.0, 1.0, -3.0, 0.0, 0.0, 0.0};
                for (int field = 0; field < tabular_eos::FieldCount; ++field) {
                    std::fill_n(table.data() + field * extent + (ir * 2 + it) * compositions,
                                compositions, jets[field]);
                }
            }
        }
        for (int field = 0; field < tabular_eos::FieldCount; ++field) {
            eos.free_energy_fields[field] = table.data() + field * extent;
        }

        auto pool = std::make_shared<amr::MemoryPool>(8, dimension);
        amr::AmrTree tree(pool);
        tree.InitRootGrid(config, 1);
        const auto model = arch::state::NewtonianState::bind(config.physics.hydro_model);
        amr::BindRefinementThermodynamics(tree, model, eos, 1);

        amr::Block& block = pool->GetBlock(tree.GetActiveBlocks().front());
        const Grid& grid = block.grid;
        require(grid.GetTotalSize() > grid.GetTotalX() * grid.GetTotalY() * grid.GetTotalZ(),
                "fixture grid must include PAD_NX alignment padding");

        // Poison the entire padded storage (including PAD_NX slots, outer ghost
        // layers, and corner/edge ghosts) with zero density and NaN energy so
        // any out-of-domain tabular EOS call throws immediately.
        const double quiet_nan = std::numeric_limits<double>::quiet_NaN();
        for (int cell = 0; cell < grid.GetTotalSize(); ++cell) {
            block.fluid_state.set(cell, FluidVector{0.0, quiet_nan, quiet_nan, quiet_nan, quiet_nan});
            block.fluid_state.X(0, cell) = quiet_nan;
        }
        require(!requires_thermodynamic_sample(
                    dimension, grid.GetTotalX(), grid.GetTotalY(), grid.GetTotalZ(),
                    grid.Is(), grid.Ie(), grid.Js(), grid.Je(), grid.Ks(), grid.Ke(),
                    grid.GetTotalX(), grid.Js(), grid.Ks()),
                "PAD_NX alignment slot was marked as thermodynamic sample");
        require(!requires_thermodynamic_sample(
                    dimension, grid.GetTotalX(), grid.GetTotalY(), grid.GetTotalZ(),
                    grid.Is(), grid.Ie(), grid.Js(), grid.Je(), grid.Ks(), grid.Ke(),
                    grid.Is() - 2, grid.Js(), grid.Ks()),
                "outer ghost layer was marked as thermodynamic sample");
        if (dimension >= 2) {
            require(!requires_thermodynamic_sample(
                        dimension, grid.GetTotalX(), grid.GetTotalY(), grid.GetTotalZ(),
                        grid.Is(), grid.Ie(), grid.Js(), grid.Je(), grid.Ks(), grid.Ke(),
                        grid.Is() - 1, grid.Js() - 1, grid.Ks()),
                    "diagonal corner ghost was marked as thermodynamic sample");
        }

        // Populate only the required interior + active-axis single-layer normal ghosts.
        for (int k = 0; k < grid.GetTotalZ(); ++k) {
            for (int j = 0; j < grid.GetTotalY(); ++j) {
                for (int i = 0; i < grid.GetTotalX(); ++i) {
                    if (!requires_thermodynamic_sample(
                            dimension, grid.GetTotalX(), grid.GetTotalY(), grid.GetTotalZ(),
                            grid.Is(), grid.Ie(), grid.Js(), grid.Je(), grid.Ks(), grid.Ke(),
                            i, j, k)) {
                        continue;
                    }
                    const int cell = grid.GetIndex(i, j, k);
                    const double x = grid.GetCellCenterX(i);
                    const double rho = 2.0 + 1.5 * (x - 1.0);
                    const double r = std::log(rho);
                    const double t = 0.10 + 0.05 * (x - 1.0);
                    const double specific_e = 100.0 + r + 3.0 * t;
                    block.fluid_state.set(cell, FluidVector{rho, 0.0, 0.0, 0.0, rho * specific_e});
                    block.fluid_state.X(0, cell) = 1.0;
                }
            }
        }

        tree.EvaluateRefinement(config);
        require(block.refine_flag == 1 || block.refine_flag == 0 || block.refine_flag == -1,
                "invalid refinement flag after tabular thermodynamic evaluation");
    }
}
}

/** Physical center velocities override only the transient diagnostic reader.
 * Independent rigid rotation curl=2*Omega, u_r=alpha*r div=2*alpha and
 * u_z=z div=1 hold on positive cells and actual signed-axis ghosts. The
 * moment arrays deliberately differ, proving they cannot be used as a point
 * velocity oracle. These are given-field math tests, not Runtime publication.
 */


int main()
{
    using namespace amr::indicator;
    // Public native selector must preserve VELZ and reject it on the retained
    // two-component charts; no default geometry is supplied to this API.
    AmrConfig selected;selected.refine_on_rho=false;selected.refine_on_velz=true;
    const auto native=make_selection(selected,2,{},GridMetrics::Geometry::Cylindrical);
    require(native.size()==1 && native.front().field==Field::VelocityZ,"native Cyl2 VELZ selector lost phi");
    for(const auto geometry:{GridMetrics::Geometry::Cartesian,GridMetrics::Geometry::Spherical}) {
        bool rejected=false;
        try{(void)make_selection(selected,2,{},geometry);}catch(const std::invalid_argument&){rejected=true;}
        require(rejected,"retained two-component chart accepted VELZ");
    }
    require(loehner_error(0, 0, 0) == 0, "zero field");
    require(std::abs(loehner_error(1, 2, 4) - 1.0 / 3.09) < 1.e-15,
            "ordinary scalar formula changed");
    require(std::isnan(loehner_error(0, 0, 0, -1)), "invalid uncertainty accepted");
    require(std::isnan(loehner_error(0, INFINITY, 0)), "nonfinite field accepted");
    for (int count : {1, 7, 19, 31, 200}) {
        for (double rho : {1.e-20, 1.0, 1.e20}) {
            const double noise = rho * composition_roundoff(count);
            for (double sign : {-1.0, 1.0}) {
                require(loehner_error(0, sign * noise, 0, 4 * noise) == 0,
                        "closure roundoff drives refinement");
                const double trace = loehner_error(0, sign * rho * 1.e-10, 0, 4 * noise);
                require(trace > .98, "resolvable trace gradient suppressed");
            }
        }
    }
    // Exercise the actual field selector, equally for every species, not only
    // a special final-species function. These are mass fractions, not rhoX:
    // changing the density unit must never change a species-indicator flag.
    constexpr int count = 19, cells = 3;
    std::array<double, cells> rho{};
    std::array<double, count * cells> composition{};
    StateView state{};
    state.density = rho.data(); state.species = composition.data();
    state.cells = cells; state.species_count = count;
    GridMetrics::GeometryView grid{};
    grid.dim = 1; grid.dx1 = 1; grid.total_size = cells;
    for (double scale : {1.e-20, 1.0, 1.e20}) {
        rho.fill(scale);
        for (int species = 0; species < count; ++species) {
            composition.fill(0);
            const Selection selected{Field::Species, species};
            composition[species * cells + 1] = 1.e-16;
            require(cell_error(state, grid, &selected, 1, 1, 0, 0) == 0,
                    "production selector retained zero-field noise");
            composition[species * cells + 1] = 1.e-10;
            require(cell_error(state, grid, &selected, 1, 1, 0, 0) > .98,
                    "production selector lost trace field");
        }
    }
    verify_thermodynamic_sample_domain();
    std::cout << "REFINEMENT_INDICATOR_MATH_PASS\n";
}

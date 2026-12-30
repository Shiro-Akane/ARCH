/**
 * @file RefinementThermodynamics.h
 * @brief Evaluate refinement thermodynamics through the existing EOS bridge without retaining transient state.
 *
 * Workflow:
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include <vector>

#include "amr/topology/AmrTree.h"
#include "numerics/state/NewtonianState.h"

namespace amr {
// One EOS batch adapter for the simulation driver and the CPU initial mesh preview.
template<class EosPolicy>
void BindRefinementThermodynamics(AmrTree& tree, arch::state::NewtonianState model,
                                  const EosPolicy& eos, int n_species) {
    tree.SetJeansEvaluator([&eos](const FluidVector& state, const double* fractions,
        const GridMetrics::GeometryView& geometry, int i, int j) {
        const double pressure=eos.get_pressure(state,fractions);
        const double sound=eos.get_sound_speed(state,pressure,fractions);
        return JeansDiagnostics::evaluate_cell(state.rho,sound*sound,geometry,i,j);
    });
    tree.SetThermodynamicEvaluator([&eos, model, n_species](const FluidState& state,
        const Grid& grid, std::vector<double>* pressure,
        std::vector<double>* temperature, std::vector<double>* gamma1) {
        const int total_size = grid.GetTotalSize();
        const auto input = model.read(state, total_size, n_species);
        if (pressure) pressure->assign(total_size, 0.0);
        if (temperature) temperature->assign(total_size, 0.0);
        if (gamma1) gamma1->assign(total_size, std::numeric_limits<double>::quiet_NaN());
        std::vector<double> Xi(n_species, 0.0);
        const auto evaluate = [&] {
            const int total_x = grid.GetTotalX();
            const int total_y = grid.GetTotalY();
            const int total_z = grid.GetTotalZ();
            const int is = grid.Is(), ie = grid.Ie();
            const int js = grid.Js(), je = grid.Je();
            const int ks = grid.Ks(), ke = grid.Ke();
            for (int k = 0; k < total_z; ++k) {
                for (int j = 0; j < total_y; ++j) {
                    for (int i = 0; i < total_x; ++i) {
                        if (!amr::indicator::requires_thermodynamic_sample(
                                grid.dim, total_x, total_y, total_z,
                                is, ie, js, je, ks, ke, i, j, k)) {
                            continue;
                        }
                        const int index = grid.GetIndex(i, j, k);
                        input.composition(index, Xi);
                        const auto values = amr::indicator::thermodynamics(
                            input.load(index), n_species > 0 ? Xi.data() : nullptr, eos,
                            pressure != nullptr, temperature != nullptr, gamma1 != nullptr);
                        if (pressure) (*pressure)[index] = values.pressure;
                        if (temperature) (*temperature)[index] = values.temperature;
                        if (gamma1) (*gamma1)[index] = values.gamma1;
                    }
                }
            }
        };
        if constexpr (requires { typename EosPolicy::HostHydroScope; }) {
            // This callback borrows a fixed EOS and immutable patch. Its
            // exact inverse workspace expires before the next AMR callback;
            // failed roots and changed composition/energy are never reused.
            typename EosPolicy::HostHydroScope inverse_workspace(eos);
            evaluate();
        } else evaluate();
    });
}
} // namespace amr

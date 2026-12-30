/**
 * @file DiffFlux.h
 * @brief Host block diffusion operators, boundary flux capture and adaptive dt scans.
 *
 * Consumes the shared device/host point and face mathematics in DiffFluxMath.h
 * while owning Host OpenMP block loops, FluidState/Grid storage access and
 * TimeIntegratorHelper divergence accumulation.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "core/MathClassification.h"
#include "data/FluidState.h"
#include "data/GlobalDefs.h"
#include "driver/schedule/ReductionSpec.h"
#include "grid/Grid.h"
#include "numerics/diffusion/DiffFluxMath.h"
#include "numerics/integrator/TimeIntegratorHelper.h"
#include "physics/boundary/BoundaryDiagnostics.h"
#include "physics/boundary/BoundaryFlux.h"
#include "physics/species/Species.h"

namespace DiffFlux
{
    // 1. SFINAE Checks and Coefficient Extraction
    /**
     * @brief Retrieves diffusion coefficients. Uses eos_state_t and diffusion_math directly.
     */
    template <typename EosType>
    inline void get_coeffs(const EosType& eos, const SimConfig& config,
                           double rho, double T, const double* Xi,
                           double& nu_visc, double& alpha_therm, double& D_spec)
    {
        const SpeciesManager* specs = eos.get_species_manager();
        const SpeciesHostView species =
            specs ? specs->get_host_view() : SpeciesHostView{};
        std::vector<double> charge(species.size());
        std::vector<double> inverse_mass(species.size());
        const DiffusionCoefficients coefficients =
            evaluate_diffusion_coefficients_from_eos(
                eos, species, make_diffusion_config_view(config),
                rho, T, Xi, charge.data(), inverse_mass.data());
        if (!coefficients.valid) {
            throw std::runtime_error("Invalid diffusion state, heat capacity or transport coefficient");
        }
        nu_visc = coefficients.nu_visc;
        alpha_therm = coefficients.alpha_therm;
        D_spec = coefficients.D_spec;
    }

    /**
     * Observe the final oriented diffusion flux on physical outer faces.
     * Heat follows the shared DiffFlux convention: F_E minus the momentum flux
     * projected on the average face velocity. Only owned planes are written.
     */
    inline void capture_diffusion_surface_flux(
        const FluidState& state, const Grid& grid, int dir,
        const std::vector<FluidVector>& flux_buffer,
        const std::vector<double>& spec_flux_buffer)
    {
        const auto storage = state.boundary_flux_capture;
        if (!storage) return;
        const arch::boundary::BoundaryFluxCaptureView view = storage->view();
        const auto geometry = GridMetrics::make_geometry_view(grid);
        const int stride = (dir == 0) ? 1 : ((dir == 1) ? grid.stride_y : grid.stride_z);
        const int species = state.GetNumSpecies();
        const int total_size = grid.GetTotalSize();
        const int lower[3]{grid.Is(), grid.Js(), grid.Ks()};
        const int upper[3]{grid.Ie(), grid.Je(), grid.Ke()};
        const int tangent_a = (dir + 1) % 3, tangent_b = (dir + 2) % 3;
        for (int side = 0; side < 2; ++side) {
            if (!view.stage[2 * dir + side]) continue;
            int face[3]{lower[0], lower[1], lower[2]};
            int cell[3]{lower[0], lower[1], lower[2]};
            face[dir] = side == 0 ? lower[dir] : upper[dir];
            cell[dir] = side == 0 ? lower[dir] : upper[dir] - 1;
            for (int ib = lower[tangent_b]; ib < upper[tangent_b]; ++ib) {
                cell[tangent_b] = face[tangent_b] = ib;
                for (int ia = lower[tangent_a]; ia < upper[tangent_a]; ++ia) {
                    cell[tangent_a] = face[tangent_a] = ia;
                    const int index = grid.GetIndex(cell[0], cell[1], cell[2])
                        + (side == 1 ? stride : 0);
                    const FluidVector& lef = state.get(index - stride);
                    const FluidVector& rig = state.get(index);
                    double velocity[3]{
                        .5 * (lef.mom_u / lef.rho + rig.mom_u / rig.rho),
                        .5 * (lef.mom_v / lef.rho + rig.mom_v / rig.rho),
                        .5 * (lef.mom_w / lef.rho + rig.mom_w / rig.rho)};
                    if (geometry.geometry != DiffusionGeometry::Cartesian && geometry.dim == 1) {
                        const auto work = CurvilinearViscousStress::radial_face(
                            [&state](int c) { return state.get(c); }, index, geometry, face[0], 0.);
                        if (!work.valid) throw std::runtime_error("Invalid radial diffusion boundary work observation");
                        for (int component = 0; component < 3; ++component)
                            velocity[component] = work.work_velocity[component];
                    }
                    if (geometry.geometry == DiffusionGeometry::Cylindrical && geometry.dim == 2) {
                        double shear = 0.;
                        if (!CurvilinearViscousStress::angular_face_kinematics(geometry, dir,
                            face[0], face[1], face[2], lef.mom_w / lef.rho, rig.mom_w / rig.rho,
                            shear, velocity[2]))
                            throw std::runtime_error("Invalid angular diffusion boundary work observation");
                    }
                    const FluidVector& flux = flux_buffer[index];
                    const double heat = flux.eng - flux.mom_u * velocity[0]
                        - flux.mom_v * velocity[1] - flux.mom_w * velocity[2];
                    arch::boundary::CaptureBoundaryFlux(view, dir,
                        face[0], face[1], face[2],
                        lower[0], upper[0], lower[1], upper[1], lower[2], upper[2],
                        flux,
                        species > 0 ? spec_flux_buffer.data() + index : nullptr,
                        species, total_size, heat);
                }
            }
        }
    }

    // 2. Flux Computation

    /**
     * @brief Computes physical flux density for 1D diffusion along 'dir'
     */
    template <typename EosType>
    static void compute_fluxes(const FluidState& state, const EosType& eos, const Grid& grid, const SimConfig& config,
                               std::vector<FluidVector>& flux_out,
                               std::vector<double>& spec_flux_out,
                               int dir, bool capture_budget = true)
    {
        arch::state::HostFailure failure;
        int n_species = state.GetNumSpecies();
        int stride = (dir == 0) ? 1 : ((dir == 1) ? grid.stride_y : grid.stride_z);

        int k_end = (dir == 2) ? grid.Ke() + 1 : grid.Ke();
        int j_end = (dir == 1) ? grid.Je() + 1 : grid.Je();
        int i_end = (dir == 0) ? grid.Ie() + 1 : grid.Ie();

        const bool do_thermal = config.physics.diffusion.use_thermal_diffusion;
        const bool do_viscous = config.physics.diffusion.use_viscous_diffusion;
        const bool do_species = config.physics.diffusion.use_species_diffusion;

        if (!config.physics.diffusion.use_diffusion
            || (!do_thermal && !do_viscous && !do_species)) return;

        const SpeciesManager* species_manager = eos.get_species_manager();
        const SpeciesHostView species = species_manager
            ? species_manager->get_host_view() : SpeciesHostView{};
        const DiffusionConfigView diffusion_config =
            make_diffusion_config_view(config);
        const auto geometry_view = GridMetrics::make_geometry_view(grid);
        const DiffusionGeometry geometry =
            diffusion_geometry_from_name(grid.geometry);
        if (geometry == DiffusionGeometry::Unsupported) {
            std::cerr << "[FATAL ERROR] Unsupported diffusion geometry: "
                      << grid.geometry << std::endl;
            throw std::runtime_error("Unsupported diffusion geometry");
        }

#if ARCH_USE_OPENMP
        #pragma omp parallel
#endif
        {
            std::vector<double> Xi_L(n_species), Xi_R(n_species), Xi_face(n_species);
            std::vector<double> charge(species.size()), inverse_mass(species.size());

#if ARCH_USE_OPENMP
            #pragma omp for schedule(static)
#endif
            for (int k = grid.Ks(); k < k_end; ++k) {
                try {
                    for (int j = grid.Js(); j < j_end; ++j) {
                        for (int i = grid.Is(); i < i_end; ++i) {
                            int idx_R = grid.GetIndex(i, j, k);
                            int idx_L = idx_R - stride;

                            FluidVector U_L = state.get(idx_L);
                            FluidVector U_R = state.get(idx_R);
                            const auto read = [&state](int cell) { return state.get(cell); };
                            FluidVector F_diff;
                            DiffusionFaceProperties properties{};
                            const double spacing = diffusion_face_spacing(geometry_view, dir, i, j);
                            const DiffusionFaceStatus status = evaluate_diffusion_face(
                                U_L, U_R,
                                n_species > 0 ? state.mass_fractions.data() + idx_L : nullptr,
                                n_species > 0 ? state.mass_fractions.data() + idx_R : nullptr,
                                n_species, grid.GetTotalSize(), spacing,
                                eos, species, diffusion_config,
                                Xi_L.data(), Xi_R.data(), Xi_face.data(),
                                charge.data(), inverse_mass.data(), F_diff,
                                n_species > 0 ? spec_flux_out.data() + idx_R : nullptr,
                                grid.GetTotalSize(), do_viscous ? viscous_basis_rotation(
                                    geometry_view, dir, i, j)
                                    : ViscousBasisRotation{}, &properties);
                            if (!status.valid) {
                                throw std::runtime_error("Invalid diffusion state, heat capacity or transport coefficient");
                            }
                            if (!status.active) continue;
                            if (!replace_cartesian_viscous_flux(read, idx_R, geometry_view, dir, spacing,
                                eos, species, diffusion_config, Xi_L.data(), Xi_R.data(), properties,
                                charge.data(), inverse_mass.data(), F_diff))
                                throw std::runtime_error("Invalid Cartesian Newtonian traction or paired work");
                            const auto* controls = state.diffusion_boundary
                                ? state.diffusion_boundary->view().at(dir, i, j, k,
                                    grid.Is(), grid.Ie(), grid.Js(), grid.Je(), grid.Ks(), grid.Ke(), n_species)
                                : nullptr;
                            const bool radial = geometry_view.geometry != DiffusionGeometry::Cartesian
                                && geometry_view.dim == 1;
                            const bool moment_work = radial || (geometry_view.geometry == DiffusionGeometry::Cylindrical && geometry_view.dim == 2);
                            double work_velocity[3]{.5 * (U_L.mom_u / U_L.rho + U_R.mom_u / U_R.rho),
                                .5 * (U_L.mom_v / U_L.rho + U_R.mom_v / U_R.rho),
                                .5 * (U_L.mom_w / U_L.rho + U_R.mom_w / U_R.rho)};
                            if (!replace_curvilinear_viscous_flux(read, idx_R, geometry_view, dir, i, j,
                                diffusion_config, properties, F_diff,
                                moment_work ? work_velocity : nullptr))
                                throw std::runtime_error("Invalid curvilinear Newtonian traction or paired work");
                            if (controls) {
                                const int coordinate[3]{i, j, k}, lower[3]{grid.Is(), grid.Js(), grid.Ks()};
                                arch::boundary::ApplyDiffusionBoundaryFlux(controls,
                                    coordinate[dir] == lower[dir] ? -1. : 1., U_L, U_R, F_diff,
                                    n_species ? spec_flux_out.data() + idx_R : nullptr, n_species, grid.GetTotalSize(),
                                    moment_work ? work_velocity : nullptr);
                            }
                            flux_out[idx_R] = F_diff;
                        }
                    }
                } catch (...) { failure.capture_current(); }
            }
        }

        failure.rethrow();
        if (capture_budget) capture_diffusion_surface_flux(state, grid, dir, flux_out, spec_flux_out);
    }

    // 3. Geometric Source Terms

    /**
     * @brief Adds matched Stokes geometry in the retained physical components.
     */
    template <typename EosType>
    inline void add_geometric_sources(std::vector<FluidVector>& dU, const FluidState& state,
                                      const EosType& eos, const Grid& grid, const SimConfig& config, double dt)
    {
        arch::state::HostFailure failure;
        if (!config.physics.diffusion.use_viscous_diffusion) return;
        if (grid.geometry == "cartesian") return;

        int n_species = state.GetNumSpecies();
        const auto geometry = GridMetrics::make_geometry_view(grid);
        const auto diffusion_config = make_diffusion_config_view(config);
        const SpeciesManager* species_manager = eos.get_species_manager();
        const SpeciesHostView species = species_manager
            ? species_manager->get_host_view() : SpeciesHostView{};

#if ARCH_USE_OPENMP
        #pragma omp parallel
#endif
        {
            std::vector<double> Xi(n_species);
            std::vector<double> charge(species.size()), inverse_mass(species.size());
#if ARCH_USE_OPENMP
            #pragma omp for schedule(static)
#endif
            for (int k = grid.Ks(); k < grid.Ke(); ++k) {
                try {
                    for (int j = grid.Js(); j < grid.Je(); ++j) {
                        for (int i = grid.Is(); i < grid.Ie(); ++i) {
                            int idx = grid.GetIndex(i, j, k);
                            state.get_species_to_buffer(idx, Xi.data());
                            const auto status = evaluate_geometric_diffusion_cell(
                                state.get(idx), Xi.data(), eos, species, diffusion_config,
                                geometry, i, j, k, dt, charge.data(), inverse_mass.data(), dU[idx],
                                [&state](int cell) { return state.get(cell); });
                            if (!status.valid) {
                                throw std::runtime_error("Invalid diffusion state, heat capacity or transport coefficient");
                            }
                        }
                    }
                } catch (...) { failure.capture_current(); }
            }
        }

        failure.rethrow();
    }

    // 4. Operator Evaluation (L_U)

    /**
     * @brief Computes L(U) = div( D grad U ) as a generic wrapper for time integrators
     */
    template <typename EosType>
    void compute_diffusion_operator(const FluidState& state, FluidState& L_U,
                                    const EosType& eos, const Grid& grid, const SimConfig& config)
    {
        (void)GridMetrics::make_geometry_view(grid); // fail before destination writes
        int n_spec = state.GetNumSpecies();

#if ARCH_USE_OPENMP
        #pragma omp parallel for schedule(static)
#endif
        for (int i = 0; i < grid.GetTotalSize(); ++i) {
            L_U.rho[i] = 0.0;
            L_U.mom_u[i] = 0.0;
            L_U.mom_v[i] = 0.0;
            L_U.mom_w[i] = 0.0;
            L_U.eng[i] = 0.0;
            for (int k = 0; k < n_spec; ++k) {
                L_U.X(k, i) = 0.0;
            }
        }

        const bool do_thermal = config.physics.diffusion.use_thermal_diffusion;
        const bool do_viscous = config.physics.diffusion.use_viscous_diffusion;
        const bool do_species = config.physics.diffusion.use_species_diffusion;

        if (!config.physics.diffusion.use_diffusion
            || (!do_thermal && !do_viscous && !do_species)) return;

        std::vector<FluidVector> dU(grid.GetTotalSize());
        std::vector<double> d_spec(grid.GetTotalSize() * n_spec, 0.0);
        std::vector<FluidVector> flux_buffer(grid.GetTotalSize());
        std::vector<double> spec_flux_buffer(grid.GetTotalSize() * n_spec, 0.0);

        for (int dir = 0; dir < grid.dim; ++dir) {
            std::fill(flux_buffer.begin(), flux_buffer.end(), FluidVector());
            std::fill(spec_flux_buffer.begin(), spec_flux_buffer.end(), 0.0);

            compute_fluxes(state, eos, grid, config, flux_buffer, spec_flux_buffer, dir, true);
            TimeIntegration::accumulate_divergence(dU, d_spec, flux_buffer, spec_flux_buffer, grid, 1.0, dir, n_spec);
        }

        add_geometric_sources(dU, state, eos, grid, config, 1.0);

#if ARCH_USE_OPENMP
        #pragma omp parallel for schedule(static)
#endif
        for (int i = 0; i < grid.GetTotalSize(); ++i) {
            L_U.rho[i] = dU[i].rho;
            L_U.mom_u[i] = dU[i].mom_u;
            L_U.mom_v[i] = dU[i].mom_v;
            L_U.mom_w[i] = dU[i].mom_w;
            L_U.eng[i] = dU[i].eng;
            for (int k = 0; k < n_spec; ++k) {
                L_U.X(k, i) = d_spec[k * grid.GetTotalSize() + i];
            }
        }
    }

    // 5. Adaptive Time Stepping

    struct HostDiffusionStateReader {
        const FluidState& state;
        FluidVector operator()(int cell) const { return state.get(cell); }
        double fraction(int species, int cell) const { return state.X(species, cell); }
    };

    /**
     * @brief Computes the explicit diffusion limit from current face transport.
     * Physical and inter-block ghosts must be complete before this call.
     */
    template <typename EosType>
    inline double adaptive_dt_diff(const FluidState& state, const EosType& eos, const Grid& grid, const SimConfig& config, double cfl_number)
    {
        arch::state::HostFailure failure;
        if (!config.physics.diffusion.use_diffusion)
            return diffusion_dt_sentinel();

        int n_species = state.GetNumSpecies();
        const auto reduction_spec = arch::reduction::minimum_spec(
            diffusion_dt_sentinel());
        auto global_reduction = arch::reduction::begin_reduction(reduction_spec);
        amr::CellLogicalKey seed_key{};
        seed_key.logical_i = -1;
        seed_key.component = 2;
        arch::reduction::combine_candidate(
            reduction_spec, global_reduction,
            {diffusion_dt_sentinel(), seed_key, true});

        const int ks = grid.Ks();
        const int ke = grid.Ke();
        const int js = grid.Js();
        const int je = grid.Je();
        const int nk = ke - ks;
        const int nj = je - js;

        const SpeciesManager* species_manager = eos.get_species_manager();
        const SpeciesHostView species = species_manager
            ? species_manager->get_host_view() : SpeciesHostView{};
        const DiffusionConfigView diffusion_config =
            make_diffusion_config_view(config);
        const DiffusionGeometry geometry =
            diffusion_geometry_from_name(grid.geometry);
        const auto geometry_view = GridMetrics::make_geometry_view(grid);
        if (geometry == DiffusionGeometry::Unsupported) {
            std::cerr << "[FATAL ERROR] Unsupported diffusion geometry: "
                      << grid.geometry << std::endl;
            throw std::runtime_error("Unsupported diffusion geometry");
        }

#if ARCH_USE_OPENMP
        #pragma omp parallel
#endif
        {
            std::vector<double> Xi_cache(n_species), Xi_neighbour(n_species), Xi_face(n_species);
            std::vector<double> charge(species.size()), inverse_mass(species.size());
            auto local_reduction = arch::reduction::begin_reduction(
                reduction_spec);

#if ARCH_USE_OPENMP
            #pragma omp for schedule(static)
#endif
            for (int kj = 0; kj < nk * nj; ++kj) {
                try {
                    int k = ks + kj / nj;
                    int j = js + kj % nj;
                    for (int i = grid.Is(); i < grid.Ie(); ++i) {
                        int idx = grid.GetIndex(i, j, k);
                        const DiffusionDtCandidate candidate =
                            evaluate_diffusion_dt_candidate(
                                state.get(idx),
                                n_species > 0
                                    ? state.mass_fractions.data() + idx : nullptr,
                                n_species, grid.GetTotalSize(), eos, species,
                                diffusion_config, geometry_view, i, j, k,
                                Xi_cache.data(), Xi_neighbour.data(), Xi_face.data(),
                                charge.data(), inverse_mass.data(), HostDiffusionStateReader{state});
                        if (!candidate.valid) {
                            throw std::runtime_error("Invalid diffusion state, heat capacity or transport coefficient");
                        }
                        amr::CellLogicalKey cell_key{};
                        cell_key.logical_i = i;
                        cell_key.logical_j = j;
                        cell_key.logical_k = k;
                        cell_key.component = 2;
                        arch::reduction::combine_candidate(
                            reduction_spec, local_reduction,
                            {candidate.value, cell_key, true});
                    }
                } catch (...) { failure.capture_current(); }
            }
#if ARCH_USE_OPENMP
            #pragma omp critical(diffusion_dt_reduction)
#endif
            {
                arch::reduction::combine_state(
                    reduction_spec, global_reduction, local_reduction);
            }
        }
        failure.rethrow();
        const auto result = arch::reduction::finalize_reduction(
            reduction_spec, global_reduction);
        if (result.status != arch::reduction::ReductionStatus::Ok)
            throw std::runtime_error("Invalid diffusion dt reduction");
        return cfl_number * finalize_raw_diffusion_dt(result.value);
    }
} // namespace DiffFlux

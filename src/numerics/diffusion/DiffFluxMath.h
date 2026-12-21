/**
 * @file DiffFluxMath.h
 * @brief Device- and Host-callable point/face diffusion and RKL recurrence mathematics.
 *
 * Isolates pure pointwise/face transport, viscous traction, stability-candidate
 * and RKL polynomial stage formulas from Host OpenMP block traversals, Grid/FluidState
 * containers and TimeIntegratorHelper.h so CUDA kernels never import Host operators.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

#include "core/MathClassification.h"
#include "data/GlobalDefs.h"
#include "driver/schedule/ReductionSpec.h"
#include "driver/schedule/StageScheduler.h"
#include "numerics/curvilinear/CurvilinearViscousStress.h"
#include "numerics/diffusion/DiffFunction.h"
#include "numerics/diffusion/DiffusionTypes.h"
#include "numerics/diffusion/NewtonianViscousStress.h"
#include "numerics/state/StateAdmissibility.h"
#include "physics/diffusionCoe/diffusion_math.hpp"
#include "physics/eos/eos_state.h"

namespace DiffFlux
{
    using DiffusionGeometry = GridMetrics::Geometry;

    inline DiffusionGeometry diffusion_geometry_from_name(const std::string& geometry)
    {
        return GridMetrics::geometry_from_name(geometry);
    }

    ARCH_INLINE constexpr double diffusion_dt_sentinel()
    {
        return std::numeric_limits<double>::max();
    }

    ARCH_INLINE bool diffusion_routes_enabled(const DiffusionConfigView& config)
    {
        return config.use_diffusion
            && (config.use_thermal_diffusion
                || config.use_viscous_diffusion
                || config.use_species_diffusion);
    }

    ARCH_INLINE bool diffusion_face_is_active(double rho_left, double rho_right)
    {
        return arch::math::isfinite(rho_left) && rho_left > 0.0
            && arch::math::isfinite(rho_right) && rho_right > 0.0;
    }

    ARCH_INLINE double diffusion_face_spacing(
        DiffusionGeometry geometry, int dim, int direction,
        double dx1, double dx2, double dx3, double radius, double theta)
    {
        return GridMetrics::PhysicalSpacing(
            geometry, dim, direction, dx1, dx2, dx3, radius, theta);
    }

    /** Ordinary right-indexed face spacing from the common metric owner. */
    ARCH_INLINE double diffusion_face_spacing(
        const GridMetrics::GeometryView& grid, int direction, int i, int j)
    {
        return GridMetrics::CellPairDistance(grid, direction, i, j);
    }

    ARCH_INLINE DiffusionCoefficients evaluate_diffusion_coefficients(
        const eos_state_t& state, const DiffusionConfigView& config,
        int species_count, const double* charge, const double* inverse_mass)
    {
        DiffusionCoefficients coefficients{};
        if (!(state.rho > 0.0) || !arch::math::isfinite(state.rho)
            || !(state.T > 0.0) || !arch::math::isfinite(state.T)
            || (config.use_thermal_diffusion && (!(state.cv > 0.0) || !arch::math::isfinite(state.cv)))
            || !arch::math::isfinite(config.nu_visc) || config.nu_visc < 0.0
            || !arch::math::isfinite(config.alpha_therm) || config.alpha_therm < 0.0
            || !arch::math::isfinite(config.D_spec) || config.D_spec < 0.0) {
            coefficients.valid = false;
            return coefficients;
        }
        const bool stellar = species_count > 0 && state.xne > 0.0;
        if (config.nu_visc > 0.0 || config.alpha_therm > 0.0) {
            if (stellar) {
                coefficients.valid = false;
                return coefficients;
            }
            coefficients.nu_visc = config.nu_visc;
            coefficients.alpha_therm = config.alpha_therm;
            coefficients.D_spec = config.D_spec;
            return coefficients;
        }

        if (stellar) {
            const double conductivity =
                ConductivityMath::compute_stellar_conductivity(
                    state.T, state.rho, state.pele, state.xne, state.eta,
                    state.Xi, species_count, charge, inverse_mass);
            const double cv_value = state.cv;
            if (!(cv_value > 0.0) || !arch::math::isfinite(cv_value)) {
                coefficients.valid = false;
                return coefficients;
            }
            coefficients.alpha_therm =
                (conductivity / state.rho) / cv_value;
            coefficients.valid = arch::math::isfinite(coefficients.alpha_therm)
                && coefficients.alpha_therm >= 0.0;
        } else {
            coefficients.nu_visc = config.nu_visc;
            coefficients.alpha_therm = config.alpha_therm;
            coefficients.D_spec = config.D_spec;
        }
        return coefficients;
    }

    template <typename EosType, typename SpeciesAccessor>
    ARCH_INLINE DiffusionCoefficients evaluate_diffusion_coefficients_from_eos(
        const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config, double rho, double temperature,
        const double* composition, double* charge, double* inverse_mass)
    {
        eos_state_t state{};
        state.rho = rho;
        state.T = temperature;
        state.Xi = composition;
        eos.evaluate_state(state);

        const bool needs_arrays = species.size() > 0 && state.xne > 0.0
            && !(config.nu_visc > 0.0 || config.alpha_therm > 0.0);
        if (needs_arrays) {
            for (int species_index = 0;
                 species_index < species.size(); ++species_index) {
                charge[species_index] = species.get_Z(species_index);
                inverse_mass[species_index] = 1.0 / species.get_A(species_index);
            }
        }
        return evaluate_diffusion_coefficients(
            state, config, species.size(), charge, inverse_mass);
    }

    // Rotation of the orthonormal basis per unit physical distance. Applying
    // it to velocity components supplies the connection in D_d v = d_d v + C_d v.
    // The same C_d acts on momentum flux in the vector-divergence source.
    struct ViscousBasisRotation {
        double x = 0.0, y = 0.0, z = 0.0;

        ARCH_INLINE double infinity_norm() const
        {
            return std::max(std::abs(x) + std::abs(y),
                std::max(std::abs(x) + std::abs(z), std::abs(y) + std::abs(z)));
        }

        ARCH_INLINE FluidVector apply(const FluidVector& vector) const
        {
            return {0.0, y * vector.mom_w - z * vector.mom_v,
                    z * vector.mom_u - x * vector.mom_w,
                    x * vector.mom_v - y * vector.mom_u, 0.0};
        }
    };

    ARCH_INLINE ViscousBasisRotation viscous_basis_rotation(
        const GridMetrics::GeometryView& grid, int direction, int i, int j)
    {
        if (grid.geometry == DiffusionGeometry::Cartesian || direction == 0)
            return {};
        const double inverse_radius = 1.0 / grid.GetCellCenterX(i);
        if (grid.dim == 2 && grid.geometry == DiffusionGeometry::Spherical)
            return {0.0, 0.0, inverse_radius}; // spherical polar (r,phi)
        if (grid.geometry == DiffusionGeometry::Cylindrical)
            return direction == 2 ? ViscousBasisRotation{0.0, -inverse_radius, 0.0}
                                  : ViscousBasisRotation{}; // (r,z,phi)
        if (direction == 1) return {0.0, 0.0, inverse_radius};
        const double theta = grid.GetCellCenterY(j);
        return {inverse_radius * std::cos(theta) / std::sin(theta), -inverse_radius, 0.0};
    }

    ARCH_INLINE FluidVector viscous_velocity(const FluidVector& state)
    {
        return {0.0, state.mom_u / state.rho, state.mom_v / state.rho,
                state.mom_w / state.rho, 0.0};
    }

    ARCH_INLINE void assemble_diffusion_face_flux(
        const FluidVector& left, const FluidVector& right,
        double temperature_left, double temperature_right,
        double face_density, const double* species_left,
        const double* species_right, int species_count, double spacing,
        double heat_capacity, const DiffusionCoefficients& coefficients,
        const DiffusionConfigView& config, FluidVector& flux,
        double* species_flux, int species_flux_stride,
        ViscousBasisRotation rotation = {})
    {
        const double temperature_gradient =
            (temperature_right - temperature_left) / spacing;
        const double thermal_flux = config.use_thermal_diffusion
            ? (-coefficients.alpha_therm * face_density
               * heat_capacity * temperature_gradient)
            : 0.0;

        flux.rho = 0.0;
        const double velocity_face_x =
            0.5 * (left.mom_u / left.rho + right.mom_u / right.rho);
        const double velocity_face_y =
            0.5 * (left.mom_v / left.rho + right.mom_v / right.rho);
        const double velocity_face_z =
            0.5 * (left.mom_w / left.rho + right.mom_w / right.rho);

        if (config.use_viscous_diffusion) {
            const FluidVector connection = rotation.apply(
                {0.0, velocity_face_x, velocity_face_y, velocity_face_z, 0.0});
            const double velocity_gradient_x =
                (right.mom_u / right.rho - left.mom_u / left.rho) / spacing + connection.mom_u;
            const double velocity_gradient_y =
                (right.mom_v / right.rho - left.mom_v / left.rho) / spacing + connection.mom_v;
            const double velocity_gradient_z =
                (right.mom_w / right.rho - left.mom_w / left.rho) / spacing + connection.mom_w;
            flux.mom_u = -coefficients.nu_visc * face_density * velocity_gradient_x;
            flux.mom_v = -coefficients.nu_visc * face_density * velocity_gradient_y;
            flux.mom_w = -coefficients.nu_visc * face_density * velocity_gradient_z;
        }
        flux.eng = thermal_flux
            + (flux.mom_u * velocity_face_x
               + flux.mom_v * velocity_face_y
               + flux.mom_w * velocity_face_z);

        if (config.use_species_diffusion) {
            for (int species = 0; species < species_count; ++species) {
                const double composition_gradient =
                    (species_right[species] - species_left[species]) / spacing;
                species_flux[species * species_flux_stride] =
                    -face_density * coefficients.D_spec * composition_gradient;
            }
        }
    }

    // Internal mathematical data: not part of the backend launch/layout ABI.
    struct DiffusionFaceProperties {
        double density = 0.0;
        double temperature_left = 0.0;
        double temperature_right = 0.0;
        double heat_capacity = 0.0;
        DiffusionCoefficients coefficients{};
    };

    template <typename EosType, typename SpeciesAccessor>
    ARCH_INLINE DiffusionFaceProperties evaluate_diffusion_face_properties(
        const FluidVector& left, const FluidVector& right,
        const double* species_left, const double* species_right, int species_count,
        const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config, double* species_face,
        double* charge, double* inverse_mass)
    {
        DiffusionFaceProperties face{};
        const double internal_left = arch::state::recover(left).internal;
        const double internal_right = arch::state::recover(right).internal;

        face.temperature_left =
            eos.get_temperature(left.rho, internal_left, species_left);
        face.temperature_right =
            eos.get_temperature(right.rho, internal_right, species_right);
        face.density = 0.5 * (left.rho + right.rho);
        const double face_temperature =
            0.5 * (face.temperature_left + face.temperature_right);
        for (int index = 0; index < species_count; ++index)
            species_face[index] = 0.5 * (species_left[index] + species_right[index]);

        face.coefficients =
            evaluate_diffusion_coefficients_from_eos(
                eos, species, config, face.density, face_temperature,
                species_face, charge, inverse_mass);
        if (face.coefficients.valid && config.use_thermal_diffusion) {
            face.heat_capacity = eos.get_cv(face.density, face_temperature, species_face);
            face.coefficients.valid = face.heat_capacity > 0.0 && arch::math::isfinite(face.heat_capacity);
        }
        face.coefficients.valid = face.coefficients.valid
            && face.temperature_left > 0.0 && arch::math::isfinite(face.temperature_left)
            && face.temperature_right > 0.0 && arch::math::isfinite(face.temperature_right);
        if (face.coefficients.valid && config.use_viscous_diffusion) {
            // The original face law must not erase a configured positive nu
            // when rho*nu is unrepresentable, in any computational geometry.
            double mu = 0.;
            face.coefficients.valid = NewtonianViscousStress::dynamic_viscosity(
                face.density, face.coefficients.nu_visc, mu);
        }
        return face;
    }

    template <typename EosType, typename SpeciesAccessor>
    ARCH_INLINE DiffusionFaceStatus evaluate_diffusion_face(
        const FluidVector& left, const FluidVector& right,
        const double* species_left_source, const double* species_right_source,
        int species_count, int species_source_stride, double spacing,
        const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config,
        double* species_left, double* species_right, double* species_face,
        double* charge, double* inverse_mass,
        FluidVector& flux, double* species_flux, int species_flux_stride,
        ViscousBasisRotation rotation = {},
        DiffusionFaceProperties* properties = nullptr)
    {
        if (!diffusion_face_is_active(left.rho, right.rho)
            || !(spacing > 0.0) || !arch::math::isfinite(spacing)) return {false, false};
        for (int index = 0; index < species_count; ++index) {
            species_left[index] = species_left_source[index * species_source_stride];
            species_right[index] = species_right_source[index * species_source_stride];
        }
        const auto face = evaluate_diffusion_face_properties(left, right,
            species_left, species_right, species_count, eos, species, config,
            species_face, charge, inverse_mass);
        if (!face.coefficients.valid) return {true, false};
        if (properties) *properties = face;
        assemble_diffusion_face_flux(
            left, right, face.temperature_left, face.temperature_right, face.density,
            species_left, species_right, species_count, spacing,
            face.heat_capacity, face.coefficients, config, flux,
            species_flux, species_flux_stride, rotation);
        return {true, true};
    }

    /** Gather only the transverse centred columns used by a Cartesian face. */
    template<class StateReader>
    ARCH_INLINE bool cartesian_transverse_gradient(const StateReader& read,
        const GridMetrics::GeometryView& grid, int cell, int direction,
        NewtonianViscousStress::VelocityGradient& output)
    {
        if (grid.geometry != DiffusionGeometry::Cartesian ||
            grid.dim < 1 || grid.dim > 3 || direction < 0 || direction >= grid.dim ||
            grid.ng < 1 || grid.stride_y <= 0 || grid.stride_z <= 0 || grid.total_size <= 0 ||
            cell < 0 || cell >= grid.total_size) return false;
        const int extents[3]{grid.stride_y, grid.stride_z / grid.stride_y,
            grid.total_size / grid.stride_z};
        const int coordinate[3]{cell % grid.stride_y,
            (cell % grid.stride_z) / grid.stride_y, cell / grid.stride_z};
        const int strides[3]{1, grid.stride_y, grid.stride_z};
        const double spacing[3]{grid.dx1, grid.dx2, grid.dx3};
        NewtonianViscousStress::VelocityGradient candidate{};
        for (int axis = 0; axis < grid.dim; ++axis) if (axis != direction) {
            if (coordinate[axis] <= 0 || coordinate[axis] >= extents[axis] - 1 ||
                !arch::math::isfinite(spacing[axis]) || !(spacing[axis] > 0.)) return false;
            const auto left = read(cell - strides[axis]), right = read(cell + strides[axis]);
            if (!diffusion_face_is_active(left.rho, right.rho)) return false;
            const double a[3]{left.mom_u / left.rho, left.mom_v / left.rho, left.mom_w / left.rho};
            const double b[3]{right.mom_u / right.rho, right.mom_v / right.rho, right.mom_w / right.rho};
            for (int component = 0; component < 3; ++component) {
                if (!arch::math::isfinite(a[component]) || !arch::math::isfinite(b[component])) return false;
                const double value = .5 * ((b[component] - a[component]) / spacing[axis]);
                if (!arch::math::isfinite(value)) return false;
                candidate[3 * component + axis] = value;
            }
        }
        output = candidate;
        return true;
    }

    /** Replace Cartesian viscosity and pair energy with the identical traction. */
    template<class EosType, class SpeciesAccessor, class StateReader>
    ARCH_INLINE bool replace_cartesian_viscous_flux(const StateReader& read,
        int right_cell, const GridMetrics::GeometryView& grid, int direction,
        double spacing, const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config, const double* composition_left,
        const double* composition_right, const DiffusionFaceProperties& face,
        double* charge, double* inverse_mass, FluidVector& flux)
    {
        if (grid.geometry != DiffusionGeometry::Cartesian || !config.use_viscous_diffusion) return true;
        if (config.nu_visc == 0.) return true;
        if (direction < 0 || direction >= grid.dim) return false;
        const int stride = direction == 0 ? 1 : direction == 1 ? grid.stride_y : grid.stride_z;
        if (right_cell < stride || right_cell >= grid.total_size) return false;
        const auto left = read(right_cell - stride), right = read(right_cell);
        if (!diffusion_face_is_active(left.rho, right.rho)) return false;
        const auto lc = evaluate_diffusion_coefficients_from_eos(eos, species, config,
            left.rho, face.temperature_left, composition_left, charge, inverse_mass);
        const auto rc = evaluate_diffusion_coefficients_from_eos(eos, species, config,
            right.rho, face.temperature_right, composition_right, charge, inverse_mass);
        if (!lc.valid || !rc.valid) return false;
        double mu_left = 0., mu_right = 0.;
        if (!NewtonianViscousStress::dynamic_viscosity(left.rho, lc.nu_visc, mu_left) ||
            !NewtonianViscousStress::dynamic_viscosity(right.rho, rc.nu_visc, mu_right)) return false;
        NewtonianViscousStress::VelocityGradient gl{}, gr{};
        if ((mu_left != 0. || mu_right != 0.) &&
            (!cartesian_transverse_gradient(read, grid, right_cell - stride, direction, gl) ||
             !cartesian_transverse_gradient(read, grid, right_cell, direction, gr))) return false;
        const NewtonianViscousStress::Vector ul{left.mom_u / left.rho, left.mom_v / left.rho, left.mom_w / left.rho};
        const NewtonianViscousStress::Vector ur{right.mom_u / right.rho, right.mom_v / right.rho, right.mom_w / right.rho};
        NewtonianViscousStress::Vector traction{};
        if (!NewtonianViscousStress::cartesian_paired_traction(direction, spacing,
            ul, ur, gl, gr, mu_left, mu_right, traction)) return false;
        const double thermal_flux = config.use_thermal_diffusion
            ? (-face.coefficients.alpha_therm * face.density * face.heat_capacity
                * ((face.temperature_right - face.temperature_left) / spacing)) : 0.;
        const NewtonianViscousStress::Vector velocity{.5 * (ul[0] + ur[0]), .5 * (ul[1] + ur[1]), .5 * (ul[2] + ur[2])};
        const NewtonianViscousStress::Vector momentum{-traction[0], -traction[1], -traction[2]};
        double work = 0.;
        if (!NewtonianViscousStress::power(velocity, momentum, work)) return false;
        FluidVector candidate = flux;
        candidate.mom_u = momentum[0];
        candidate.mom_v = momentum[1];
        candidate.mom_w = momentum[2];
        candidate.eng = thermal_flux + work;
        if (!arch::math::isfinite(candidate.eng)) return false;
        flux = candidate;
        return true;
    }

    /** Assemble curved stress and paired work through one common face owner. */
    template<class StateReader>
    ARCH_INLINE bool replace_curvilinear_viscous_flux(const StateReader& read,
        int right_cell, const GridMetrics::GeometryView& grid, int direction,
        int i, int j, const DiffusionConfigView& config,
        const DiffusionFaceProperties& face, FluidVector& flux,
        double* physical_work_velocity)
    {
        if (grid.geometry == DiffusionGeometry::Cartesian ||
            (!config.use_viscous_diffusion && !physical_work_velocity)) return true;
        const double nu = config.use_viscous_diffusion ? face.coefficients.nu_visc : 0.;
        if (grid.dim == 1 || nu != 0.) {
            const int stride = direction == 0 ? 1 : direction == 1 ? grid.stride_y : grid.stride_z;
            const auto left = read(right_cell - stride), right = read(right_cell);
            double mu_left = 0., mu_right = 0.;
            if (!NewtonianViscousStress::dynamic_viscosity(left.rho, nu, mu_left) ||
                !NewtonianViscousStress::dynamic_viscosity(right.rho, nu, mu_right)) return false;
            NewtonianViscousStress::Vector traction{}, velocity{};
            if (grid.dim == 1) {
                const auto radial = CurvilinearViscousStress::radial_face(read, right_cell, grid, i, nu);
                if (!radial.valid || !NewtonianViscousStress::traction(radial.stress, 0, traction)) return false;
                velocity = radial.work_velocity;
            } else if (!CurvilinearViscousStress::face_traction(read, right_cell, grid, direction, i, j,
                mu_left, mu_right, traction, velocity)) return false;
            const NewtonianViscousStress::Vector momentum{-traction[0], -traction[1], -traction[2]};
            double power = 0.;
            if (!NewtonianViscousStress::power(velocity, momentum, power)) return false;
            const double spacing = diffusion_face_spacing(grid, direction, i, j);
            const double heat = config.use_thermal_diffusion
                ? -face.coefficients.alpha_therm * face.density * face.heat_capacity
                    * ((face.temperature_right - face.temperature_left) / spacing) : 0.;
            FluidVector candidate = flux;
            candidate.mom_u = momentum[0];
            candidate.mom_v = momentum[1];
            candidate.mom_w = momentum[2];
            candidate.eng = heat + power;
            if (!arch::math::isfinite(candidate.eng)) return false;
            flux = candidate;
            if (physical_work_velocity)
                for (int component = 0; component < 3; ++component)
                    physical_work_velocity[component] = velocity[component];
        }

        return true;
    }

    /** Add half an absolute velocity-matrix row bound for one Cartesian face. */
    ARCH_INLINE bool cartesian_viscous_row_bound(double mu_left, double mu_right,
        double rho, const GridMetrics::GeometryView& grid, int direction, double* rows)
    {
        if (!rows || grid.geometry != DiffusionGeometry::Cartesian || grid.dim < 1 || grid.dim > 3 ||
            direction < 0 || direction >= grid.dim || !arch::math::isfinite(rho) || !(rho > 0.) ||
            !arch::math::isfinite(mu_left) || mu_left < 0. || !arch::math::isfinite(mu_right) || mu_right < 0.)
            return false;
        const double h[3]{grid.dx1, grid.dx2, grid.dx3};
        for (int k = 0; k < grid.dim; ++k) if (!arch::math::isfinite(h[k]) || !(h[k] > 0.)) return false;
        double mu_face = 0.;
        if (!NewtonianViscousStress::nonnegative_coefficient_mean(mu_left, mu_right, mu_face)) return false;
        const double capacity = mu_face / rho;
        if (!arch::math::isfinite(capacity) || (mu_face > 0. && capacity == 0.)) return false;
        double candidate[3]{rows[0], rows[1], rows[2]};
        for (int i = 0; i < 3; ++i) {
            candidate[i] += capacity * (i == direction ? 4. / 3. : 1.) / h[direction] / h[direction];
            if (i == direction) {
                for (int k = 0; k < grid.dim; ++k) if (k != direction)
                    candidate[i] += capacity / (3. * h[direction]) / h[k];
            } else if (i < grid.dim)
                candidate[i] += capacity / (2. * h[direction]) / h[i];
            if (!arch::math::isfinite(candidate[i]) || candidate[i] < 0.) return false;
        }
        for (int i = 0; i < 3; ++i) rows[i] = candidate[i];
        return true;
    }

    ARCH_INLINE double raw_forward_euler_candidate(
        double maximum_coefficient, const double* spacing, int dimension)
    {
        if (!(maximum_coefficient > 0.0))
            return diffusion_dt_sentinel();
        double inverse_dt = 0.0;
        for (int direction = 0; direction < dimension; ++direction)
            inverse_dt += 2.0 * maximum_coefficient
                / (spacing[direction] * spacing[direction]);
        return (inverse_dt > 0.0 ? 1.0 / inverse_dt : diffusion_dt_sentinel());
    }

    // Cell-source part of a frozen-coefficient vector-operator row bound.
    ARCH_INLINE double viscous_source_stability_rate(
        double viscosity, const GridMetrics::GeometryView& grid, int i, int j)
    {
        if (!(viscosity > 0.) || grid.geometry == DiffusionGeometry::Cartesian) return 0.;
        const double radius = grid.GetCellCenterX(i);
        const double inverse_radius = GridMetrics::InverseRadiusVolumeAverage(grid, i);
        if (grid.dim == 1) {
            const double angular_dimensions = grid.geometry == DiffusionGeometry::Spherical ? 2.0 : 1.0;
            return viscosity * angular_dimensions * inverse_radius / radius;
        }
        double rate = 0.0;
        for (int direction = 1; direction < grid.dim; ++direction) {
            const double spacing = GridMetrics::PhysicalSpacing(grid, direction, i, j);
            const double connection = viscous_basis_rotation(grid, direction, i, j).infinity_norm();
            rate += viscosity * radius * inverse_radius
                * (connection / spacing + connection * connection);
        }
        return rate;
    }

    ARCH_INLINE double finalize_raw_diffusion_dt(double minimum)
    {
        return 1.0 * minimum;
    }

    ARCH_INLINE double combine_diffusion_minimum(
        double minimum, double candidate)
    {
        const auto spec = arch::reduction::minimum_spec(
            diffusion_dt_sentinel());
        auto state = arch::reduction::begin_reduction(spec);
        arch::reduction::combine_candidate(
            spec, state, {minimum, {}, true});
        amr::CellLogicalKey candidate_key{};
        candidate_key.component = 1;
        arch::reduction::combine_candidate(
            spec, state, {candidate, candidate_key, true});
        return arch::reduction::finalize_reduction(spec, state).value;
    }

    template <typename EosType, typename SpeciesAccessor, typename StateReader>
    ARCH_INLINE DiffusionDtCandidate evaluate_diffusion_dt_candidate(
        const FluidVector& value, const double* species_source,
        int species_count, int species_source_stride,
        const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config,
        const GridMetrics::GeometryView& grid, int i, int j, int k, double* composition,
        double* neighbour_composition, double* face_composition,
        double* charge, double* inverse_mass, const StateReader& read_state)
    {
        if (grid.geometry == DiffusionGeometry::Unsupported)
            return {diffusion_dt_sentinel(), false};
        if (!(value.rho > 0.0) || !arch::math::isfinite(value.rho)) return {diffusion_dt_sentinel(), false};
        const int cell = grid.GetIndex(i, j, k);
        for (int index = 0; index < species_count; ++index)
            composition[index] = species_source[index * species_source_stride];
        const double internal = arch::state::recover(value).internal;
        const double temperature =
            eos.get_temperature(value.rho, internal, composition);
        const DiffusionCoefficients coefficients =
            evaluate_diffusion_coefficients_from_eos(
                eos, species, config, value.rho, temperature,
                composition, charge, inverse_mass);
        if (!coefficients.valid) return {diffusion_dt_sentinel(), false};

        const double cell_cv = config.use_thermal_diffusion
            ? eos.get_cv(value.rho, temperature, composition) : 1.;
        if (!(cell_cv > 0.0) || !arch::math::isfinite(cell_cv)) return {diffusion_dt_sentinel(), false};
        const double volume = GridMetrics::CellVolume(grid, i, j, k);
        double maximum = 0., inverse_dt = 0.;
        double cartesian_rows[3]{}, curved_rows[3]{};
        const bool curved_viscous = grid.geometry != DiffusionGeometry::Cartesian
            && config.use_viscous_diffusion;
        for (int direction = 0; direction < grid.dim; ++direction) {
            const double cell_spacing = GridMetrics::PhysicalSpacing(grid, direction, i, j);
            if (!(cell_spacing > 0.0) || !(volume > 0.0))
                return {diffusion_dt_sentinel(), false};
            const int stride = direction == 0 ? 1 : direction == 1 ? grid.stride_y : grid.stride_z;
            const double connection = config.use_viscous_diffusion
                ? viscous_basis_rotation(grid, direction, i, j).infinity_norm() : 0.;
            for (int side = 0; side < 2; ++side) {
                const double spacing = cell_spacing;
                const int neighbour = cell + (side ? stride : -stride);
                const auto adjacent = read_state(neighbour);
                if (!diffusion_face_is_active(value.rho, adjacent.rho)) return {diffusion_dt_sentinel(), false};
                for (int sp = 0; sp < species_count; ++sp)
                    neighbour_composition[sp] = read_state.fraction(sp, neighbour);
                const auto face = side
                    ? evaluate_diffusion_face_properties(value, adjacent, composition,
                        neighbour_composition, species_count, eos, species, config,
                        face_composition, charge, inverse_mass)
                    : evaluate_diffusion_face_properties(adjacent, value, neighbour_composition,
                        composition, species_count, eos, species, config,
                        face_composition, charge, inverse_mass);
                if (!face.coefficients.valid) return {diffusion_dt_sentinel(), false};
                if (grid.geometry == DiffusionGeometry::Cartesian && config.use_viscous_diffusion
                    && config.nu_visc != 0.) {
                    const double adjacent_temperature = side ? face.temperature_right : face.temperature_left;
                    const auto adjacent_coefficients = evaluate_diffusion_coefficients_from_eos(
                        eos, species, config, adjacent.rho, adjacent_temperature, neighbour_composition, charge, inverse_mass);
                    double mu_cell = 0., mu_adjacent = 0.;
                    if (!adjacent_coefficients.valid ||
                        !NewtonianViscousStress::dynamic_viscosity(value.rho, coefficients.nu_visc, mu_cell) ||
                        !NewtonianViscousStress::dynamic_viscosity(adjacent.rho, adjacent_coefficients.nu_visc, mu_adjacent) ||
                        !cartesian_viscous_row_bound(mu_cell, mu_adjacent,
                            value.rho, grid, direction, cartesian_rows)) return {diffusion_dt_sentinel(), false};
                }
                const double density_ratio = face.density / value.rho;
                const double viscosity = config.use_viscous_diffusion
                    ? face.coefficients.nu_visc * density_ratio : 0.;
                double transport = viscosity;
                if (config.use_species_diffusion)
                    transport = std::max(transport, face.coefficients.D_spec * density_ratio);
                if (config.use_thermal_diffusion)
                    transport = std::max(transport, face.coefficients.alpha_therm * density_ratio
                        * face.heat_capacity / cell_cv);
                maximum = std::max(maximum, transport);
                const double area_per_volume = GridMetrics::FaceArea(grid, direction, i, j, k, side != 0) / volume;
                inverse_dt += area_per_volume * (transport / spacing + viscosity * connection);
                if (curved_viscous && viscosity > 0. && grid.dim == 1) {
                    NewtonianViscousStress::Vector rows{curved_rows[0], curved_rows[1], curved_rows[2]};
                    double mu = 0.;
                    if (!NewtonianViscousStress::dynamic_viscosity(face.density, face.coefficients.nu_visc, mu) ||
                        !CurvilinearViscousStress::radial_row_sums(grid, i, side != 0, value.rho, mu, rows))
                        return {diffusion_dt_sentinel(), false};
                    for (int component = 0; component < 3; ++component) curved_rows[component] = rows[component];
                } else if (curved_viscous && viscosity > 0.) {
                    double mu_center = 0., mu_adjacent = 0.;
                    if (!NewtonianViscousStress::dynamic_viscosity(value.rho, face.coefficients.nu_visc, mu_center) ||
                        !NewtonianViscousStress::dynamic_viscosity(adjacent.rho, face.coefficients.nu_visc, mu_adjacent))
                        return {diffusion_dt_sentinel(), false};
                    NewtonianViscousStress::Vector rows{curved_rows[0], curved_rows[1], curved_rows[2]};
                    if (!CurvilinearViscousStress::face_row_sums(grid, i, j, k, direction, side != 0, value.rho,
                        side ? mu_center : mu_adjacent, side ? mu_adjacent : mu_center, rows))
                        return {diffusion_dt_sentinel(), false};
                    for (int component = 0; component < 3; ++component) curved_rows[component] = rows[component];
                }
            }
        }
        const double viscosity = config.use_viscous_diffusion ? coefficients.nu_visc : 0.0;
        const double source_rate = viscous_source_stability_rate(viscosity, grid, i, j);
        if (!(maximum > 0.) && !(source_rate > 0.)) return {};
        inverse_dt += source_rate;
        if (curved_viscous && viscosity > 0. && grid.dim > 1) {
            NewtonianViscousStress::Tensor sums{};
            if (!CurvilinearViscousStress::stress_row_sums(grid, i, j, -1, sums)) return {diffusion_dt_sentinel(), false};
            const double factor = viscosity / grid.GetCellCenterX(i);
            const auto frame = CurvilinearViscousStress::frame(grid);
            if (frame == NewtonianViscousStress::Frame::CylindricalRZPhi) {
                curved_rows[0] += factor * sums[8];
                if (grid.dim != 2) curved_rows[2] += factor * sums[2];
            } else if (frame == NewtonianViscousStress::Frame::CylindricalRPhiZ) {
                curved_rows[0] += factor * sums[4];
                curved_rows[1] += factor * sums[1];
            } else {
                const double theta = grid.SourceTheta(j), cot = grid.dim == 3 ? std::abs(std::cos(theta) / std::sin(theta)) : 0.;
                curved_rows[0] += factor * (sums[4] + sums[8]);
                curved_rows[1] += factor * (sums[1] + cot * sums[8]);
                curved_rows[2] += factor * (sums[2] + cot * sums[5]);
            }
        }
        if (curved_viscous) for (double row : curved_rows) {
            if (!arch::math::isfinite(row) || row < 0.) return {diffusion_dt_sentinel(), false};
            inverse_dt = std::max(inverse_dt, row);
        }
        if (grid.geometry == DiffusionGeometry::Cartesian && config.use_viscous_diffusion)
            for (int component = 0; component < 3; ++component)
                inverse_dt = std::max(inverse_dt, cartesian_rows[component]);
        if (!arch::math::isfinite(inverse_dt) || !(inverse_dt > 0.))
            return {diffusion_dt_sentinel(), false};
        return {1. / inverse_dt, true};
    }

    /** Shared EOS/coefficient/source leaf; backends supply only memory views. */
    template <typename EosType, typename SpeciesAccessor, typename StateReader>
    ARCH_INLINE DiffusionFaceStatus evaluate_geometric_diffusion_cell(
        const FluidVector& U, const double* composition,
        const EosType& eos, const SpeciesAccessor& species,
        const DiffusionConfigView& config,
        const GridMetrics::GeometryView& grid, int i, int j, int k, double dt,
        double* charge, double* inverse_mass, FluidVector& delta,
        const StateReader& read_state)
    {
        DiffusionFaceStatus status{};
        if (!config.use_viscous_diffusion
            || grid.geometry == DiffusionGeometry::Cartesian) return status;
        const double rho = U.rho;
        if (!(rho > 0.0) || !arch::math::isfinite(rho)) { status.valid = false; return status; }
        const double r = grid.GetCellCenterX(i);
        if (r == 0.0) return status;
        status.active = true;
        const double e_int = arch::state::recover(U).internal;
        const double temperature = eos.get_temperature(rho, e_int, composition);
        const auto coefficients = evaluate_diffusion_coefficients_from_eos(
            eos, species, config, rho, temperature, composition, charge, inverse_mass);
        status.valid = coefficients.valid;
        if (!status.valid) return status;
        double dynamic_viscosity = 0.;
        if (!NewtonianViscousStress::dynamic_viscosity(rho, coefficients.nu_visc, dynamic_viscosity)) {
            status.valid = false;
            return status;
        }
        if (dynamic_viscosity == 0.) return status;
        NewtonianViscousStress::Tensor tau{};
        NewtonianViscousStress::Vector source{};
        if (grid.dim == 1) {
            if (!CurvilinearViscousStress::radial_connection_source(read_state, grid.GetIndex(i, j, k),
                grid, i, coefficients.nu_visc, source)) { status.valid = false; return status; }
        } else if (!CurvilinearViscousStress::cell_stress(read_state, grid.GetIndex(i, j, k),
            grid, i, j, dynamic_viscosity, tau) ||
            !CurvilinearViscousStress::connection_source(tau, grid, i, j, source)) {
            status.valid = false;
            return status;
        }
        delta.mom_u += dt * source[0];
        delta.mom_v += dt * source[1];
        delta.mom_w += dt * source[2];
        return status;
    }
} // namespace DiffFlux

namespace Numerics::Diffusion
{
namespace detail
{

// First-stage expression leaves retain their original arithmetic. Recursive
// Host and device consumers use the shared centered scalar authority below.
#define ARCH_DIFFUSION_FIRST_RKL_COMPONENT(                                \
    state_n, coefficient, increment)                                       \
    ((state_n) + (coefficient) * (increment))

#define ARCH_DIFFUSION_FIRST_RKL_SPECIES_EXPRESSION(                       \
    rho_n, species_n, coefficient, species_increment)                      \
    ((rho_n) * (species_n) + (coefficient) * (species_increment))

ARCH_INLINE bool finite_rkl_arithmetic_controls(
    const DiffFunction::RKLCoeffs& coefficients, double dt,
    double first_coefficient, bool recursive, bool second_order,
    bool increments_are_scaled)
{
    if (!recursive) return arch::math::isfinite(first_coefficient);
    return arch::math::isfinite(coefficients.mu) && arch::math::isfinite(coefficients.nu)
        && arch::math::isfinite(coefficients.tilde_mu)
        && (!second_order || arch::math::isfinite(coefficients.gamma))
        && (increments_are_scaled || arch::math::isfinite(dt));
}

ARCH_INLINE bool exact_stationary_rkl_value(
    double seed, double previous, double older,
    double increment_previous, double increment_initial,
    bool recursive, bool second_order, bool controls_valid)
{
    if (!controls_valid || !arch::math::isfinite(seed) || increment_previous != 0.0)
        return false;
    if (!recursive) return true;
    return previous == seed && older == seed
        && (!second_order || increment_initial == 0.0);
}

ARCH_INLINE FluidVector preserve_stationary_rkl_hydro(
    FluidVector candidate, FluidVector seed, FluidVector previous,
    FluidVector older, FluidVector increment_previous,
    FluidVector increment_initial, bool recursive, bool second_order,
    bool controls_valid)
{
    if (exact_stationary_rkl_value(seed.rho, previous.rho, older.rho,
            increment_previous.rho, increment_initial.rho, recursive, second_order,
            controls_valid))
        candidate.rho = seed.rho;
    if (exact_stationary_rkl_value(seed.mom_u, previous.mom_u, older.mom_u,
            increment_previous.mom_u, increment_initial.mom_u, recursive, second_order,
            controls_valid))
        candidate.mom_u = seed.mom_u;
    if (exact_stationary_rkl_value(seed.mom_v, previous.mom_v, older.mom_v,
            increment_previous.mom_v, increment_initial.mom_v, recursive, second_order,
            controls_valid))
        candidate.mom_v = seed.mom_v;
    if (exact_stationary_rkl_value(seed.mom_w, previous.mom_w, older.mom_w,
            increment_previous.mom_w, increment_initial.mom_w, recursive, second_order,
            controls_valid))
        candidate.mom_w = seed.mom_w;
    if (exact_stationary_rkl_value(seed.eng, previous.eng, older.eng,
            increment_previous.eng, increment_initial.eng, recursive, second_order,
            controls_valid))
        candidate.eng = seed.eng;
    return candidate;
}

ARCH_INLINE bool exact_stationary_rkl_fraction(
    double output_rho,
    double seed_rho, double seed_fraction,
    double previous_rho, double previous_fraction,
    double older_rho, double older_fraction,
    double increment_previous, double increment_initial,
    bool recursive, bool second_order, bool controls_valid)
{
    return controls_valid && arch::math::isfinite(seed_rho) && seed_rho > 0.0
        && output_rho == seed_rho
        && (!recursive || (previous_rho == seed_rho && older_rho == seed_rho))
        && exact_stationary_rkl_value(seed_fraction, previous_fraction,
            older_fraction, increment_previous, increment_initial,
            recursive, second_order, controls_valid);
}

ARCH_INLINE void apply_first_rkl_stage_cell(
    const FluidVector& state_n, const double* species_n,
    const FluidVector& increment, const double* species_increment,
    int species_count, int species_stride, double coefficient,
    FluidVector& destination, double* destination_species)
{
    const FluidVector seed = state_n;
    const FluidVector source_increment = increment;
    const bool controls_valid = finite_rkl_arithmetic_controls(
        DiffFunction::RKLCoeffs{}, 0.0, coefficient, false, false, true);
    destination = {
        ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
            state_n.rho, coefficient, increment.rho),
        ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
            state_n.mom_u, coefficient, increment.mom_u),
        ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
            state_n.mom_v, coefficient, increment.mom_v),
        ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
            state_n.mom_w, coefficient, increment.mom_w),
        ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
            state_n.eng, coefficient, increment.eng)};
    destination = preserve_stationary_rkl_hydro(destination, seed, seed, seed,
        source_increment, FluidVector{}, false, false, controls_valid);
    for (int species = 0; species < species_count; ++species) {
        const int offset = species * species_stride;
        const double seed_fraction = species_n[offset];
        const double species_rhs = species_increment[offset];
        const double rhoX = ARCH_DIFFUSION_FIRST_RKL_SPECIES_EXPRESSION(
            seed.rho, seed_fraction, coefficient, species_rhs);
        destination_species[offset] = exact_stationary_rkl_fraction(destination.rho,
            seed.rho, seed_fraction, seed.rho, seed_fraction,
            seed.rho, seed_fraction, species_rhs, 0.0, false, false, controls_valid)
            ? seed_fraction : rhoX / destination.rho;
    }
}

template <bool IncrementsAreScaled>
ARCH_INLINE double evaluate_recursive_rkl_component(
    double state_n, double state_previous, double state_older,
    double increment_previous, double increment_initial,
    const DiffFunction::RKLCoeffs& coefficients, bool second_order,
    double dt)
{
    const bool controls_valid = finite_rkl_arithmetic_controls(
        coefficients, dt, 0.0, true, second_order, IncrementsAreScaled);
    if (!controls_valid || !arch::math::isfinite(state_previous)
        || !arch::math::isfinite(state_older) || !arch::math::isfinite(increment_previous)
        || (second_order && (!arch::math::isfinite(state_n)
                             || !arch::math::isfinite(increment_initial))))
        return arch::state::invalid();
    const double seed = second_order ? state_n : state_previous;
    if (exact_stationary_rkl_value(seed, state_previous, state_older,
            increment_previous, increment_initial, true, second_order, controls_valid))
        return seed;
    const double difference_previous = second_order ? state_previous - seed : 0.0;
    const double difference_older = state_older - seed;
    double centered = second_order
        ? seed + coefficients.mu * difference_previous
               + coefficients.nu * difference_older
        : seed + coefficients.nu * difference_older;
    if constexpr (IncrementsAreScaled) {
        centered = centered + coefficients.tilde_mu * increment_previous;
        if (second_order) centered = centered + coefficients.gamma * increment_initial;
    } else if (second_order) {
        centered = centered + dt * (coefficients.tilde_mu * increment_previous
                                    + coefficients.gamma * increment_initial);
    } else {
        centered = centered + coefficients.tilde_mu * dt * increment_previous;
    }
    if (arch::math::isfinite(difference_previous) && arch::math::isfinite(difference_older)
        && arch::math::isfinite(centered)) return centered;

    double affine = coefficients.mu * state_previous + coefficients.nu * state_older;
    if (second_order)
        affine = affine + (1.0 - coefficients.mu - coefficients.nu) * state_n;
    if constexpr (IncrementsAreScaled) {
        affine = affine + coefficients.tilde_mu * increment_previous;
        if (second_order) affine = affine + coefficients.gamma * increment_initial;
    } else if (second_order) {
        affine = affine + dt * (coefficients.tilde_mu * increment_previous
                                + coefficients.gamma * increment_initial);
    } else {
        affine = affine + coefficients.tilde_mu * dt * increment_previous;
    }
    return arch::math::isfinite(affine) ? affine : arch::state::invalid();
}

template <bool IncrementsAreScaled>
ARCH_INLINE FluidVector evaluate_recursive_rkl_hydro_cell(
    FluidVector state_n, FluidVector state_previous,
    FluidVector state_older, FluidVector increment_previous,
    FluidVector increment_initial,
    const DiffFunction::RKLCoeffs& coefficients, bool second_order,
    double dt)
{
    return {
        evaluate_recursive_rkl_component<IncrementsAreScaled>(
            state_n.rho, state_previous.rho, state_older.rho,
            increment_previous.rho, increment_initial.rho,
            coefficients, second_order, dt),
        evaluate_recursive_rkl_component<IncrementsAreScaled>(
            state_n.mom_u, state_previous.mom_u, state_older.mom_u,
            increment_previous.mom_u, increment_initial.mom_u,
            coefficients, second_order, dt),
        evaluate_recursive_rkl_component<IncrementsAreScaled>(
            state_n.mom_v, state_previous.mom_v, state_older.mom_v,
            increment_previous.mom_v, increment_initial.mom_v,
            coefficients, second_order, dt),
        evaluate_recursive_rkl_component<IncrementsAreScaled>(
            state_n.mom_w, state_previous.mom_w, state_older.mom_w,
            increment_previous.mom_w, increment_initial.mom_w,
            coefficients, second_order, dt),
        evaluate_recursive_rkl_component<IncrementsAreScaled>(
            state_n.eng, state_previous.eng, state_older.eng,
            increment_previous.eng, increment_initial.eng,
            coefficients, second_order, dt)};
}

template <bool IncrementsAreScaled>
ARCH_INLINE double evaluate_recursive_rkl_species_cell(
    double rho_n, double species_n, double rho_previous,
    double species_previous, double rho_older, double species_older,
    double increment_previous, double increment_initial,
    const DiffFunction::RKLCoeffs& coefficients, bool second_order,
    double dt)
{
    if (!arch::math::isfinite(rho_previous) || !arch::math::isfinite(species_previous)
        || !arch::math::isfinite(rho_older) || !arch::math::isfinite(species_older)
        || (second_order && (!arch::math::isfinite(rho_n) || !arch::math::isfinite(species_n))))
        return arch::state::invalid();
    const double previous = rho_previous * species_previous;
    const double older = rho_older * species_older;
    const double seed = second_order ? rho_n * species_n : 0.0;
    return evaluate_recursive_rkl_component<IncrementsAreScaled>(
        seed, previous, older, increment_previous, increment_initial,
        coefficients, second_order, dt);
}

template <bool IncrementsAreScaled>
ARCH_INLINE void apply_recursive_rkl_stage_cell_impl(
    FluidVector state_n, const double* species_n,
    FluidVector state_previous, const double* species_previous,
    FluidVector state_older, const double* species_older,
    FluidVector increment_previous,
    const double* species_increment_previous,
    FluidVector increment_initial,
    const double* species_increment_initial,
    int species_count, int species_stride,
    const DiffFunction::RKLCoeffs& coefficients, bool second_order,
    double dt,
    FluidVector& destination, double* destination_species)
{
    const bool controls_valid = finite_rkl_arithmetic_controls(
        coefficients, dt, 0.0, true, second_order, IncrementsAreScaled);
    destination = evaluate_recursive_rkl_hydro_cell<IncrementsAreScaled>(
        state_n, state_previous, state_older, increment_previous,
        increment_initial, coefficients, second_order, dt);
    for (int species = 0; species < species_count; ++species) {
        const int offset = species * species_stride;
        const double previous_fraction = species_previous[offset];
        const double seed_fraction = second_order ? species_n[offset] : previous_fraction;
        const double older_fraction = species_older[offset];
        const double species_rhs = species_increment_previous[offset];
        const double initial_rhs = second_order && species_increment_initial != nullptr
            ? species_increment_initial[offset] : 0.0;
        const double rhoX =
            evaluate_recursive_rkl_species_cell<IncrementsAreScaled>(
                state_n.rho, seed_fraction, state_previous.rho,
                previous_fraction, state_older.rho, older_fraction,
                species_rhs, initial_rhs, coefficients, second_order, dt);
        destination_species[offset] = exact_stationary_rkl_fraction(destination.rho,
            second_order ? state_n.rho : state_previous.rho, seed_fraction,
            state_previous.rho, previous_fraction, state_older.rho, older_fraction,
            species_rhs, initial_rhs, true, second_order, controls_valid)
            ? seed_fraction : rhoX / destination.rho;
    }
}

ARCH_INLINE void apply_recursive_rkl_stage_cell(
    const FluidVector& state_n, const double* species_n,
    const FluidVector& state_previous, const double* species_previous,
    const FluidVector& state_older, const double* species_older,
    const FluidVector& increment_previous,
    const double* species_increment_previous,
    const FluidVector& increment_initial,
    const double* species_increment_initial,
    int species_count, int species_stride,
    const DiffFunction::RKLCoeffs& coefficients, bool second_order,
    double dt, bool increments_are_scaled,
    FluidVector& destination, double* destination_species)
{
    if (increments_are_scaled) {
        apply_recursive_rkl_stage_cell_impl<true>(
            state_n, species_n, state_previous, species_previous,
            state_older, species_older, increment_previous,
            species_increment_previous, increment_initial,
            species_increment_initial, species_count, species_stride,
            coefficients, second_order, dt, destination,
            destination_species);
    } else {
        apply_recursive_rkl_stage_cell_impl<false>(
            state_n, species_n, state_previous, species_previous,
            state_older, species_older, increment_previous,
            species_increment_previous, increment_initial,
            species_increment_initial, species_count, species_stride,
            coefficients, second_order, dt, destination,
            destination_species);
    }
}

inline DiffFunction::RKLOrder order_for(arch::scheduler::RklMethod method)
{
    using arch::scheduler::RklMethod;
    if (method == RklMethod::RKL1)
        return DiffFunction::RKLOrder::First;
    if (method == RklMethod::RKL2)
        return DiffFunction::RKLOrder::Second;
    throw std::invalid_argument("unknown shared RKL method");
}

} // namespace detail

using detail::order_for;

} // namespace Numerics::Diffusion

/**
 * @file FluidState.h
 * @brief Shared cell values and host-owned block state arrays.
 *
 * FluidVector supplies the small conserved value type used by numerical leaves.
 * FluidState owns dynamic structure-of-arrays storage sized for a block's active
 * dimensions; CUDA owners expose separate borrowed views of device storage.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

#include "amr/topology/AmrDefines.h"
#include "core/ArchPortability.h"
#include "data/StateDiagnostics.h"
// The shared slots retain these attachments without defining boundary policy.
// Consumers that inspect the face records include their boundary owner directly.
namespace arch::boundary {
struct DiffusionBoundaryStorage;
struct BoundaryFluxCaptureStorage;
}

/**
 * @brief Represents the conserved variables at a single point.
 */
struct FluidVector
{
    double rho;
    double mom_u;
    double mom_v;
    double mom_w;
    double eng;

    ARCH_INLINE FluidVector() : rho(0), mom_u(0), mom_v(0), mom_w(0), eng(0) {}
    ARCH_INLINE FluidVector(double r, double mx, double my, double mz, double e) : rho(r), mom_u(mx), mom_v(my), mom_w(mz), eng(e) {}

    ARCH_INLINE FluidVector operator+(const FluidVector &other) const
    {
        return {rho + other.rho, mom_u + other.mom_u, mom_v + other.mom_v, mom_w + other.mom_w, eng + other.eng};
    }

    ARCH_INLINE FluidVector operator-(const FluidVector &other) const
    {
        return {rho - other.rho, mom_u - other.mom_u, mom_v - other.mom_v, mom_w - other.mom_w, eng - other.eng};
    }

    ARCH_INLINE FluidVector operator*(double s) const
    {
        return {rho * s, mom_u * s, mom_v * s, mom_w * s, eng * s};
    }

    ARCH_INLINE FluidVector operator/(double s) const
    {
        return {rho / s, mom_u / s, mom_v / s, mom_w / s, eng / s};
    }
};

ARCH_INLINE FluidVector operator*(double s, const FluidVector &v)
{
    return v * s;
}

/**
 * @struct FluidState
 * @brief Local block container for fluid variables using Structure-of-Arrays (SoA) layout.
 * Each vector owns host storage for the same block-local cell extent.
 */
struct FluidState
{
    // Face-only callback data, regenerated for every stage and after regrid.
    std::shared_ptr<const arch::boundary::DiffusionBoundaryStorage> diffusion_boundary;
    // Optional physical-surface observer; one block record is shared by the
    // three stage slots and never evolves conserved state.
    std::shared_ptr<arch::boundary::BoundaryFluxCaptureStorage> boundary_flux_capture;
    arch::state::RepairBudget stage_repairs; // Ephemeral; consumed before slot publication.
    // Host arrays use the active-dimension block extent.
    std::vector<double> rho;
    std::vector<double> mom_u;
    std::vector<double> mom_v;
    std::vector<double> mom_w;
    std::vector<double> eng;
    // Specific nuclear energy source rate (erg g^-1 s^-1); diagnostic only.
    std::vector<double> enuc_rate;

    // Species mass fractions use a contiguous species-major array sized once per
    // block. Backend adapters must preserve this layout or provide an equivalent
    // device view without changing the numerical indexing contract.
    std::vector<double> mass_fractions;
    int n_species_ = 0;

    int block_total_size_ = 0;

    FluidState() = default;

    // Shared species-major offsets use int, including k * cell_count + i.
    // Reject negative extents and products outside that index range before
    // allocation; widening the allocation alone would leave those offsets unsafe.
    static std::size_t CheckedSpeciesSize(int species, int cells)
    {
        if (species < 0 || cells < 0)
            throw std::invalid_argument("FluidState species/cell counts must be nonnegative");
        if (cells > 0 && species > std::numeric_limits<int>::max() / cells)
            throw std::length_error("FluidState species storage exceeds the int index range");
        return static_cast<std::size_t>(species) * static_cast<std::size_t>(cells);
    }

    // Allocate all fields for the requested block-local cell count.
    void Preallocate(int size)
    {
        const auto species_cells = CheckedSpeciesSize(n_species_, size);
        block_total_size_ = size;
        rho.assign(size, 0.0);
        mom_u.assign(size, 0.0);
        mom_v.assign(size, 0.0);
        mom_w.assign(size, 0.0);
        eng.assign(size, 0.0);
        enuc_rate.assign(size, 0.0);
        mass_fractions.assign(species_cells, 0.0);
    }

    // Reset to zero and clear transient stage attachments without reallocating arrays.
    void Reset()
    {
        diffusion_boundary.reset();
        boundary_flux_capture.reset();
        stage_repairs.reset(n_species_);
        std::fill(rho.begin(), rho.end(), 0.0);
        std::fill(mom_u.begin(), mom_u.end(), 0.0);
        std::fill(mom_v.begin(), mom_v.end(), 0.0);
        std::fill(mom_w.begin(), mom_w.end(), 0.0);
        std::fill(eng.begin(), eng.end(), 0.0);
        std::fill(enuc_rate.begin(), enuc_rate.end(), 0.0);
        std::fill(mass_fractions.begin(), mass_fractions.end(), 0.0);
    }

    // Explicit initialization for species
    void InitSpecies(int n_species)
    {
        const auto count = CheckedSpeciesSize(n_species, block_total_size_);
        mass_fractions.assign(count, 0.0);
        n_species_ = n_species;
        if (stage_repairs.species() != n_species) stage_repairs.reset(n_species);
    }

    int GetNumSpecies() const
    {
        return n_species_;
    }

    double &X(int k, int i)
    {
        return mass_fractions[k * block_total_size_ + i];
    }

    double X(int k, int i) const
    {
        return mass_fractions[k * block_total_size_ + i];
    }

    void get_species_to_buffer(int i, double *buffer) const
    {
        for (int k = 0; k < n_species_; ++k)
        {
            buffer[k] = mass_fractions[k * block_total_size_ + i];
        }
    }

    void set_species_from_buffer(int i, const double *buffer)
    {
        for (int k = 0; k < n_species_; ++k)
        {
            mass_fractions[k * block_total_size_ + i] = buffer[k];
        }
    }

    FluidVector get(int i) const
    {
        return FluidVector(rho[i], mom_u[i], mom_v[i], mom_w[i], eng[i]);
    }

    void set(int i, const FluidVector &val)
    {
        rho[i] = val.rho;
        mom_u[i] = val.mom_u;
        mom_v[i] = val.mom_v;
        mom_w[i] = val.mom_w;
        eng[i] = val.eng;
    }

    void add(int i, const FluidVector &val)
    {
        rho[i] += val.rho;
        mom_u[i] += val.mom_u;
        mom_v[i] += val.mom_v;
        mom_w[i] += val.mom_w;
        eng[i] += val.eng;
    }
};

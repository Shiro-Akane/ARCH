/**
 * @file NewtonianState.h
 * @brief Bind Newtonian physics to an existing, already resident Host slot.
 *
 * Borrow for one block operation only. Slot rotation, regrid, rollback and
 * transfer completion remain the responsibility of the storage owner.
 */
#pragma once

#include <span>
#include <stdexcept>

#include "core/policy/HydroModel.h"
#include "data/FluidState.h"

namespace arch::state {

class NewtonianRead {
    friend class NewtonianState;
    friend class NewtonianWrite;
    const FluidState& slot_;
    explicit NewtonianRead(const FluidState& slot) : slot_(slot) {}

public:
    FluidVector load(int cell) const { return slot_.get(cell); }
    // Native representative velocities use stored momenta, independent of
    // thermal recovery or the physical basis used for a diagnostic.
    double native_u(int cell) const { return slot_.mom_u[cell] / slot_.rho[cell]; }
    double native_v(int cell) const { return slot_.mom_v[cell] / slot_.rho[cell]; }
    double native_w(int cell) const { return slot_.mom_w[cell] / slot_.rho[cell]; }
    int species_count() const { return slot_.GetNumSpecies(); }
    double fraction(int species, int cell) const { return slot_.X(species, cell); }
    double enuc(int cell) const { return slot_.enuc_rate[cell]; }

    void composition(int cell, std::span<double> destination) const
    {
        if (destination.size() != static_cast<std::size_t>(species_count()))
            throw std::invalid_argument("Composition output must contain one value per registered species.");
        slot_.get_species_to_buffer(cell, destination.data());
    }
};

class NewtonianWrite {
    friend class NewtonianState;
    FluidState& slot_;
    explicit NewtonianWrite(FluidState& slot) : slot_(slot) {}

public:
    NewtonianRead read() const { return NewtonianRead(slot_); }
    void store(int cell, const FluidVector& value) const { slot_.set(cell, value); }
    void set_fraction(int species, int cell, double value) const { slot_.X(species, cell) = value; }
    void set_enuc(int cell, double value) const { slot_.enuc_rate[cell] = value; }

    void set_composition(int cell, std::span<const double> source) const
    {
        if (source.size() != static_cast<std::size_t>(slot_.GetNumSpecies()))
            throw std::invalid_argument("Composition input must contain one value per registered species.");
        slot_.set_species_from_buffer(cell, source.data());
    }
};

/** A batch must select the equations before interpreting any storage.
 * Availability of a different executable model never qualifies it here.
 */
class NewtonianState {
    NewtonianState() = default;

    static void require_layout(const FluidState& slot, int cells, int species)
    {
        const auto fractions = FluidState::CheckedSpeciesSize(species, cells);
        const auto count = static_cast<std::size_t>(cells);
        if (cells == 0 || slot.block_total_size_ != cells || slot.GetNumSpecies() != species
            || slot.rho.size() != count || slot.mom_u.size() != count
            || slot.mom_v.size() != count || slot.mom_w.size() != count
            || slot.eng.size() != count || slot.enuc_rate.size() != count
            || slot.mass_fractions.size() != fractions)
            throw std::invalid_argument(
                "Newtonian state layout does not match the grid and registered species. "
                "Check all five conserved fields, ENUC and the species-major mass fractions.");
    }

public:
    static NewtonianState bind(dispatch::HydroModelId requested)
    {
        if (requested != dispatch::HydroModelId::Newtonian)
            throw std::invalid_argument(
                "Newtonian state access requires hydro_model=newtonian. "
                "Use the state implementation for the selected equations.");
        return NewtonianState{};
    }

    static NewtonianState bind(dispatch::HydroModelId requested, dispatch::HydroModelId planned)
    {
        if (requested != planned)
            throw std::invalid_argument(
                "The configured hydro_model differs from the execution plan. "
                "Resolve the plan again before accessing state.");
        return bind(requested);
    }

    NewtonianRead read(const FluidState& slot, int cells, int species) const
    {
        require_layout(slot, cells, species);
        return NewtonianRead(slot);
    }

    NewtonianRead read(const FluidState&&, int, int) const = delete;

    NewtonianWrite write(FluidState& slot, int cells, int species) const
    {
        require_layout(slot, cells, species);
        return NewtonianWrite(slot);
    }
};

} // namespace arch::state

/**
 * @file NewtonianDeviceState.cuh
 * @brief Borrow the seven numerical planes of a validated CUDA slot.
 *
 * Resolve the block handle, generation and slot before construction. The
 * view has no ownership of storage, stream events or boundary attachments.
 */
#pragma once

#include <stdexcept>
#include <type_traits>

#include "cuda/common/CudaCommon.cuh"
#include "numerics/state/NewtonianState.h"

namespace arch::cuda {

template<bool Writable>
class NewtonianDeviceView {
    using Slot = std::conditional_t<Writable, DeviceStateView, const DeviceStateView>;
    using Scalar = std::conditional_t<Writable, double, const double>;
    Scalar *rho_, *mx_, *my_, *mz_, *energy_, *enuc_, *fractions_;
    int cells_, species_;

public:
    NewtonianDeviceView(state::NewtonianState, Slot& slot, int cells, int species)
        : rho_(slot.rho), mx_(slot.mom_u), my_(slot.mom_v), mz_(slot.mom_w),
          energy_(slot.eng), enuc_(slot.enuc_rate), fractions_(slot.mass_fractions),
          cells_(cells), species_(species)
    {
        if (!valid_hydro_view(slot) || slot.total_size != cells || slot.n_species != species)
            throw std::invalid_argument(
                "Newtonian CUDA slot does not match the grid and registered species.");
    }

    ARCH_DEVICE ARCH_FORCE_INLINE int species_count() const { return species_; }

    ARCH_DEVICE ARCH_FORCE_INLINE FluidVector load(int cell) const
    {
        return {rho_[cell], mx_[cell], my_[cell], mz_[cell], energy_[cell]};
    }

    ARCH_DEVICE ARCH_FORCE_INLINE double enuc(int cell) const { return enuc_[cell]; }

    ARCH_DEVICE ARCH_FORCE_INLINE double fraction(int species, int cell) const
    {
        return fractions_[species * cells_ + cell];
    }

    ARCH_DEVICE ARCH_FORCE_INLINE void store(int cell, const FluidVector& value) const requires Writable
    {
        rho_[cell] = value.rho;
        mx_[cell] = value.mom_u;
        my_[cell] = value.mom_v;
        mz_[cell] = value.mom_w;
        energy_[cell] = value.eng;
    }

    ARCH_DEVICE ARCH_FORCE_INLINE void set_enuc(int cell, double value) const requires Writable
    {
        enuc_[cell] = value;
    }

    ARCH_DEVICE ARCH_FORCE_INLINE void set_fraction(int species, int cell, double value) const requires Writable
    {
        fractions_[species * cells_ + cell] = value;
    }
};

using NewtonianDeviceRead = NewtonianDeviceView<false>;
using NewtonianDeviceWrite = NewtonianDeviceView<true>;
static_assert(std::is_trivially_copyable_v<NewtonianDeviceRead>);
static_assert(std::is_trivially_copyable_v<NewtonianDeviceWrite>);

} // namespace arch::cuda

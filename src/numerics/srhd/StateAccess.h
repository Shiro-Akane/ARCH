/**
 * @file StateAccess.h
 * @brief Bind one model and borrow its current numerical planes.
 */
#pragma once

#include <cstddef>
#include <type_traits>

#include "core/policy/HydroModel.h"
#include "numerics/srhd/State.h"

struct FluidState;

namespace arch::srhd {

template<class Scalar>
class SrView {
    friend class SrState;
    Scalar *d_, *x_, *y_, *z_, *tau_, *enuc_, *fractions_;
    int stride_, species_;

    SrView(Scalar* d, Scalar* x, Scalar* y, Scalar* z, Scalar* tau, Scalar* enuc,
           Scalar* fractions, int cells, int species)
        : d_(d), x_(x), y_(y), z_(z), tau_(tau), enuc_(enuc),
          fractions_(fractions), stride_(cells), species_(species) {}

public:
    ARCH_INLINE SrConserved load(int i) const
    {
        return {d_[i], x_[i], y_[i], z_[i], tau_[i]};
    }
    ARCH_INLINE double fraction(int k, int i) const { return fractions_[k*stride_+i]; }
    ARCH_INLINE double enuc(int i) const { return enuc_[i]; }
    ARCH_INLINE int species_count() const { return species_; }

    ARCH_INLINE void store(int i, SrConserved u) const requires (!std::is_const_v<Scalar>)
    {
        d_[i] = u.D;
        x_[i] = u.sx;
        y_[i] = u.sy;
        z_[i] = u.sz;
        tau_[i] = u.tau;
    }
    ARCH_INLINE void set_fraction(int k, int i, double x) const requires (!std::is_const_v<Scalar>)
    {
        fractions_[k*stride_+i] = x;
    }
    ARCH_INLINE void set_enuc(int i, double value) const requires (!std::is_const_v<Scalar>)
    {
        enuc_[i] = value;
    }
};

using Read = SrView<const double>;
using Write = SrView<double>;
static_assert(std::is_trivially_copyable_v<Read> && std::is_trivially_copyable_v<Write>);

class SrState {
    int species_;
    explicit SrState(int species) : species_(species) {}

public:
    static SrState bind(dispatch::HydroModelId configured, dispatch::HydroModelId planned, int species);
    int species_count() const noexcept { return species_; }
    Read read(const FluidState& slot, int cells) const;
    Read read(const FluidState&&, int) const = delete;
    Write write(FluidState& slot, int cells) const;

    // One packed slab of active cell interiors. The owner passes the exact
    // count for D,S,tau,ENUC,X, excluding any separately versioned heat plane.
    template<class T> SrView<T> packed(T* base, std::size_t values, int cells) const;
};

} // namespace arch::srhd

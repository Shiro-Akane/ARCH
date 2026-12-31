/** Value-only SRHD data. The table and all evolving fields belong to the backend. */
#pragma once

#include "numerics/diffusion/DiffusionTypes.h"
#include "numerics/srhd/Ideal.h"

namespace arch::srhd {

struct Parameters {
    Ideal gas{};
    DiffFlux::DiffusionConfigView transport{};
    double relaxation{}, minimum_density{}, minimum_energy{}, maximum_energy{};

    ARCH_INLINE bool conducting() const { return transport.use_diffusion; }
    ARCH_INLINE bool within_limits(const SrPrimitive& v) const
    {
        return v.rho >= minimum_density && v.thermal >= minimum_energy && v.thermal <= maximum_energy;
    }
};

} // namespace arch::srhd

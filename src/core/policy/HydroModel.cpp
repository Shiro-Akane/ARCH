/** The executable model set has one owner, independent of public header layout. */
#include "core/policy/HydroModel.h"

namespace arch::dispatch {
bool hydro_model_available(HydroModelId id) noexcept
{
    switch (id) {
    case HydroModelId::Newtonian: return ARCH_REGISTER_NEWTONIAN;
    case HydroModelId::Srhd: return ARCH_REGISTER_SRHD;
    default: return false;
    }
}

bool srhd_cuda_available() noexcept
{
#if ARCH_REGISTER_SRHD_CUDA
    return true;
#else
    return false;
#endif
}
} // namespace arch::dispatch

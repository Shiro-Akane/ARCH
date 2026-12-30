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
} // namespace arch::dispatch

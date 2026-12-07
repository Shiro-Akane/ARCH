/** @file DiffDispatch.h
 * @brief Map the resolved diffusion policy to the shared RKL stage engine.
 */
#pragma once

#include <optional>
#include <stdexcept>

#include "driver/dispatch/capability/ResolvedExecutionPlan.h"
#include "driver/schedule/StageScheduler.h"

namespace Numerics::Diffusion {

inline std::optional<arch::scheduler::RklMethod> resolve_rkl_method(
    bool enabled, arch::dispatch::DiffusionIntegratorId selected)
{
    using namespace arch::dispatch;
    using arch::scheduler::RklMethod;
    if (!enabled) {
        if (selected != DiffusionIntegratorId::None)
            throw std::logic_error("disabled diffusion received an active plan");
        return std::nullopt;
    }
    switch (selected) {
    case DiffusionIntegratorId::Rkl1: return RklMethod::RKL1;
    case DiffusionIntegratorId::Rkl2: return RklMethod::RKL2;
    case DiffusionIntegratorId::None:
        throw std::logic_error("enabled diffusion received an inactive plan");
    }
    throw std::logic_error("enabled diffusion received an invalid resolved route");
}

} // namespace Numerics::Diffusion

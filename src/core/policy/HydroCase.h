/** Case eligibility at the preflight boundary. Static registration remains
 * the authority for the cases actually available in the selected executable.
 */
#pragma once

#include "core/policy/HydroModel.h"

#include <string>
#include <string_view>

namespace arch::dispatch {

enum class HydroCase { Unlisted, Newtonian, Wave, Burn };

HydroCase hydro_case(std::string_view id) noexcept;

struct HydroCaseAdvice {
    std::string code;
    std::string message;
    std::string model_message;  // Optional replacement for a generic missing-model hint.
};

HydroCaseAdvice check_hydro_case(const std::string& id, HydroModelId model, bool registered);

constexpr bool supports_srhd(HydroCase profile) noexcept
{
    return profile == HydroCase::Wave || profile == HydroCase::Burn;
}

} // namespace arch::dispatch

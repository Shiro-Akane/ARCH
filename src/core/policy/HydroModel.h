/**
 * @file HydroModel.h
 * @brief Identify the equations independently of material, flux and execution backend.
 */
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace arch::dispatch {

enum class HydroModelId : std::uint8_t { Newtonian, Srhd, Unknown = 255 };

inline constexpr std::array hydro_model_ids{HydroModelId::Newtonian, HydroModelId::Srhd};

constexpr std::string_view canonical_hydro_model_name(HydroModelId id) noexcept
{
    switch (id) {
    case HydroModelId::Newtonian: return "newtonian";
    case HydroModelId::Srhd: return "srhd";
    default: return {};
    }
}

// Recognizing a requested model does not establish an executable route.
constexpr bool hydro_model_available(HydroModelId id) noexcept
{
    return id == HydroModelId::Newtonian;
}

constexpr std::string_view hydro_model_error_code(HydroModelId id) noexcept
{
    if (hydro_model_available(id)) return {};
    return id == HydroModelId::Srhd ? "HYDRO_MODEL_NOT_IMPLEMENTED" : "UNKNOWN_HYDRO_MODEL";
}

constexpr std::string_view hydro_model_error_message(HydroModelId id) noexcept
{
    if (hydro_model_available(id)) return {};
    return id == HydroModelId::Srhd
        ? "This release does not implement hydro_model=srhd. Use hydro_model=newtonian only for Newtonian calculations."
        : "Unknown hydro_model. Recognized values are newtonian and srhd. Only newtonian is available in this release.";
}

} // namespace arch::dispatch

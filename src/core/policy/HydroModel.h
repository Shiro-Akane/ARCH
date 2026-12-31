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
bool hydro_model_available(HydroModelId id) noexcept;
bool srhd_cuda_available() noexcept;

// Diagnostics are used at startup. Keep their text out of device and case headers.
std::string_view hydro_model_error_code(HydroModelId id) noexcept;
std::string_view hydro_model_error_message(HydroModelId id) noexcept;

} // namespace arch::dispatch

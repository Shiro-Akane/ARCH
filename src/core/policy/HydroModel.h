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

inline std::string_view hydro_model_error_code(HydroModelId id) noexcept
{
    if (hydro_model_available(id)) return {};
    return canonical_hydro_model_name(id).empty()
        ? "UNKNOWN_HYDRO_MODEL" : "HYDRO_MODEL_NOT_COMPILED";
}

inline std::string_view hydro_model_error_message(HydroModelId id) noexcept
{
    if (hydro_model_available(id)) return {};
    if (id == HydroModelId::Srhd)
        return "This binary was built without SRHD. Reconfigure from the source root with "
               "cmake -S . -B build -DARCH_HYDRO_MODELS=BOTH and run cmake --build build --target ARCH. "
               "For SRHD alone use -DARCH_HYDRO_MODELS=SRHD. Add -DARCH_ENABLE_CUDA=OFF for CPU only.";
    if (id == HydroModelId::Newtonian)
        return "This binary was built without Newtonian hydrodynamics. An omitted hydro_model "
               "requests newtonian. Reconfigure with cmake -S . -B build -DARCH_HYDRO_MODELS=BOTH "
               "and run cmake --build build --target ARCH. For Newtonian alone use -DARCH_HYDRO_MODELS=NEWTONIAN.";
    return "Unknown hydro_model. Recognized values are newtonian and srhd.";
}

} // namespace arch::dispatch

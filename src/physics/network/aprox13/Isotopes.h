/**
 * Species order, mass numbers, charges and binding energies (MeV per
 * nucleus) from Frank Timmes's public_aprox13.f90, distributed at
 * https://cococubed.com/code_pages/burn.shtml.
 *
 * EOS and transport need the same isotope data as the reaction network.
 * Keep rate assembly, screening and Jacobians in the reaction owner.
 */
#pragma once
#include <array>
#include <cstddef>
#include "core/ArchPortability.h"

namespace timmes {

struct Aprox13Isotopes {
    static constexpr int NUM_SPECIES = 13;
    inline static constexpr std::array<const char*, NUM_SPECIES> SPECIES_NAMES{
        "he4", "c12", "o16", "ne20", "mg24", "si28", "s32", "ar36",
        "ca40", "ti44", "cr48", "fe52", "ni56"
    };
    inline static constexpr std::array<double, NUM_SPECIES> AION{
        4.0, 12.0, 16.0, 20.0, 24.0, 28.0, 32.0, 36.0, 40.0, 44.0, 48.0, 52.0, 56.0
    };
    inline static constexpr std::array<double, NUM_SPECIES> ZION{
        2.0, 6.0, 8.0, 10.0, 12.0, 14.0, 16.0, 18.0, 20.0, 22.0, 24.0, 26.0, 28.0
    };
    inline static constexpr std::array<double, NUM_SPECIES> BION{
        28.29603, 92.16294, 127.62093, 160.64788, 198.25790, 236.53790,
        271.78250, 306.72020, 342.05680, 375.47720, 411.46900, 447.70800, 484.00300
    };
    inline static constexpr auto BINDING_E = BION;

    // Device-safe scalar accessors.  Namespace-scope std::array storage is
    // host-only under NVCC when the index is dynamic, while these aprox13
    // alpha-chain values have an exact closed form.
    ARCH_HOST_DEVICE static constexpr double aion(int i)
    {
        return i == 0 ? 4.0 : 4.0 * (i + 2);
    }
    ARCH_HOST_DEVICE static constexpr double zion(int i)
    {
        return i == 0 ? 2.0 : 2.0 * (i + 2);
    }

    template <std::size_t I = 0>
    ARCH_HOST_DEVICE static constexpr double binding_energy(int i)
    {
        if constexpr (I < NUM_SPECIES) {
            return i == static_cast<int>(I) ? BINDING_E[I]
                                             : binding_energy<I + 1>(i);
        }
        return 0.0;
    }
};

} // namespace timmes

/**
 * @file NuclearMass.h
 * @brief One mass convention for the aprox13 alpha chain and Helmholtz EOS.
 *
 * rho counts baryons with fixed mass 1/N_A grams, using the network N_A.
 * The Helmholtz table subtracts net electron rest mass; the network MION
 * contains bare nuclei. Add the constant electron term once. Pair energy
 * remains in the thermal EOS. Never add the diagnostic release to tau.
 */
#pragma once

#include "numerics/srhd/Composition.h"
#include "physics/network/aprox13/Isotopes.h"
#include "physics/network/timmes_common/NuclearConstants.h"

namespace arch::srhd {

static_assert(timmes::Aprox13Isotopes::NUM_SPECIES == Fractions::count);
static_assert([] {
    for (int i=0; i<Fractions::count; ++i)
        if (timmes::Aprox13Isotopes::AION[i] != 2*timmes::Aprox13Isotopes::ZION[i]) return false;
    return true;
}());

inline constexpr double electron_mass = 9.1093837139e-28; // CODATA 2022, g
inline constexpr double reference_offset = c2*(0.5*timmes::constants::avo*
    (timmes::constants::mn+timmes::constants::mp+electron_mass)-1);

ARCH_INLINE double nuclear_offset(const Fractions& composition)
{
    math::CompensatedSum binding;
    for (int k=0; k<Fractions::count; ++k)
        binding.add_product(composition.x[k],timmes::Aprox13Isotopes::binding_energy(k)/timmes::Aprox13Isotopes::aion(k));
    return reference_offset - timmes::constants::enuc_conv*binding.value();
}

ARCH_INLINE double nuclear_release(const Fractions& before, const Fractions& after)
{
    math::CompensatedSum binding;
    for (int k=0; k<Fractions::count; ++k)
        binding.add_product(after.x[k]-before.x[k],timmes::Aprox13Isotopes::binding_energy(k)/timmes::Aprox13Isotopes::aion(k));
    return timmes::constants::enuc_conv*binding.value();
}

} // namespace arch::srhd

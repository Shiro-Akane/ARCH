/**
 * @file MaterialPoint.h
 * @brief Local rest-frame inputs borrowed for one material evaluation.
 *
 * The caller supplies CGS values and the already selected EOS, including its
 * table and energy convention. The fractions are X, never conserved masses.
 */
#pragma once

#include <span>
#include <string_view>

namespace arch::state {
template<class Eos>
struct MaterialPoint {
    static constexpr std::string_view units = "cgs";
    double rho_b;       // g/cm^3
    double temperature; // K
    std::span<const double> fractions;
    const Eos& eos;
};
} // namespace arch::state

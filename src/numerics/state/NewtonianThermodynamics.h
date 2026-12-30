/**
 * @file NewtonianThermodynamics.h
 * @brief Recover a local material sample from a Newtonian cell.
 */
#pragma once

#include "data/MaterialPoint.h"
#include "numerics/state/NewtonianState.h"
#include "numerics/state/StateAdmissibility.h"

namespace arch::state {

template<class Eos>
struct NewtonianPoint {
    Kinematics motion;
    MaterialPoint<Eos> material;
};

/** Preserve the original recovery and EOS evaluation order. The material
 * view borrows both the caller's contiguous composition and the selected EOS.
 */
template<class Eos>
NewtonianPoint<Eos> recover_point(NewtonianState, const FluidVector& conserved,
                                  std::span<const double> fractions, const Eos& eos)
{
    const auto motion = recover(conserved);
    if (motion.status != Status::valid)
        throw std::runtime_error("Newtonian state has no resolvable thermal energy.");
    const double temperature = eos.get_temperature(conserved.rho, motion.internal, fractions.data());
    return {motion, {conserved.rho, temperature, fractions, eos}};
}

} // namespace arch::state

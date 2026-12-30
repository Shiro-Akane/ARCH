/**
 * @file Host.h
 * @brief SRHD Host ownership and initialization. The mathematical leaves
 * take values or borrowed planes, never an AMR block or an owning EOS.
 */
#pragma once

#include <functional>
#include <string_view>

#include "data/UserTypes.h"
#include "numerics/srhd/Ideal.h"
#include "numerics/srhd/StateAccess.h"
#include "physics/eos/IdealGas.h"

namespace amr { struct AMRControl; }
struct SimConfig;
struct ProblemInitializationContext;

namespace arch::srhd {

struct Material {
    Ideal gas;
    double minimum_density, minimum_energy, maximum_energy;
    Material(const SimConfig& config, const SpeciesManager& species);
    SrPrimitive initial(const PrimitiveData& data, double x) const;
    bool within_limits(const SrPrimitive& point) const
    {
        return point.rho >= minimum_density && point.energy >= minimum_energy
            && point.energy <= maximum_energy;
    }
    Recovery try_recover(SrConserved u) const;
    SrPrimitive recover(SrConserved u) const;
};

void populate(amr::AMRControl& control, const SimConfig& config, const SpeciesManager& species,
              ProblemInitializationContext context,
              const std::function<void(const PointCoords&, PrimitiveData&)>& init);

} // namespace arch::srhd

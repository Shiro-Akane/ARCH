/**
 * @file Host.h
 * @brief SRHD Host ownership and initialization. The mathematical leaves
 * take values or borrowed planes, never an AMR block or an owning EOS.
 */
#pragma once

#include <functional>
#include <type_traits>
#include "numerics/srhd/ReactionData.h"

#include "data/UserTypes.h"
#include "numerics/srhd/Ideal.h"
#include "numerics/srhd/StateAccess.h"
#include "physics/eos/IdealGas.h"

namespace amr { struct AMRControl; }
struct HelmEosHostView;
struct ProblemInitializationContext;

namespace arch::srhd {

struct Material {
    Ideal gas{};
    const HelmEosHostView* helm;
    double minimum_density, minimum_energy, maximum_energy;
    Material(const SimConfig&, const SpeciesManager&, const HelmEosHostView* table = nullptr);

    template<class Eos>
    static const HelmEosHostView* borrow_helm(const Eos& eos)
    {
        if constexpr (std::is_convertible_v<const Eos*,const HelmEosHostView*>) return &eos;
        else return nullptr;
    }

    Fractions composition(const PrimitiveData& data) const;
    SrPrimitive initial(const PrimitiveData& data, double x, const Fractions& fractions) const;
    bool within_limits(const SrPrimitive& point) const
    {
        return point.rho >= minimum_density && point.thermal >= minimum_energy
            && point.thermal <= maximum_energy;
    }
    Recovery face(const SrPrimitive& trial,const Fractions& fractions) const;
    Recovery try_recover(SrConserved u, const Fractions& fractions = {}) const;
    SrPrimitive recover(SrConserved u, const Fractions& fractions = {}) const;
    ReactionResult reaction(SrConserved u, const Fractions& x, double dt,
                            const BurnConfigView&, BurnWorkspace&) const;
};

void populate(amr::AMRControl& control, const SimConfig& config, const SpeciesManager& species,
              ProblemInitializationContext context,
              const std::function<void(const PointCoords&, PrimitiveData&)>& init);

} // namespace arch::srhd

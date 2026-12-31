/**
 * @file Host.h
 * @brief SRHD Host ownership and initialization. The mathematical leaves
 * take values or borrowed planes, never an AMR block or an owning EOS.
 */
#pragma once

#include <functional>
#include <type_traits>
#include "numerics/srhd/ReactionData.h"
#include "numerics/srhd/HeatRate.h"
#include "numerics/srhd/Parameters.h"

#include "data/UserTypes.h"
#include "numerics/srhd/StateAccess.h"
#include "physics/eos/IdealGas.h"

namespace amr { struct AMRControl; }
struct HelmEosHostView;
struct ProblemInitializationContext;

namespace arch::srhd {

struct Material : Parameters {
    const HelmEosHostView* helm;
    Material(const SimConfig&, const SpeciesManager&, const HelmEosHostView* table = nullptr);

    template<class Eos>
    static const HelmEosHostView* borrow_helm(const Eos& eos)
    {
        if constexpr (std::is_convertible_v<const Eos*,const HelmEosHostView*>) return &eos;
        else return nullptr;
    }

    Fractions composition(const PrimitiveData& data) const;
    SrPrimitive initial(const PrimitiveData& data, double x, const Fractions& fractions) const;
    Recovery face(const SrPrimitive& trial,const Fractions& fractions) const;
    HeatMaterial coefficients(const SrPrimitive&, const Fractions&) const;
    Recovery try_recover(SrConserved u, const Fractions& fractions = {}, double Q = 0) const;
    SrPrimitive recover(SrConserved u, const Fractions& fractions = {}, double Q = 0,
                        HeatSample* sample = nullptr) const;
    ReactionResult reaction(SrConserved u, const Fractions& x, double dt,
                            const BurnConfigView&, BurnWorkspace&, double Q = 0) const;
};

void populate(amr::AMRControl& control, const SimConfig& config, const SpeciesManager& species,
              ProblemInitializationContext context,
              const std::function<void(const PointCoords&, PrimitiveData&)>& init);

} // namespace arch::srhd

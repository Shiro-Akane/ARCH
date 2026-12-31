/** One closure for both executors. Table is a read-only view in local address space.
 * The owner instantiates the table-dependent functions in its implementation file.
 */
#pragma once

#include "numerics/srhd/Parameters.h"
#include "numerics/srhd/HeatMixture.h"

namespace arch::srhd {

template<class Table>
struct Medium : Parameters {
    const Table* helm{};

    ARCH_HEAVY_INLINE Recovery face(const SrPrimitive& v, const Fractions& x) const
    {
        if (helm) return Stellar<Table>{*helm}.from_pressure(v,x);
        return gas.primitive(v.rho,v.vx,v.vy,v.vz,v.pressure);
    }

    ARCH_HEAVY_INLINE HeatMaterial coefficients(const SrPrimitive& v, const Fractions& x) const
    {
        return helm ? stellar_heat(Stellar<Table>{*helm},v,x,transport)
                    : ideal_heat(v,gas.cv,transport);
    }

    ARCH_HEAVY_INLINE Recovery try_recover(SrConserved u, const Fractions& x, double Q,
                                           HeatSample* sample = nullptr) const
    {
        if (!conducting() && Q!=0) return {{},Failure::transport};
        auto result = helm ? Stellar<Table>{*helm}.recover(u,x,Q)
                           : conducting() ? recover_ideal_heat(gas,u,Q) : gas.recover(u);
        if (result && conducting()) {
            const auto material = coefficients(result.point,x);
            HeatPoint heat;
            if (!heat.prepare(result.point,Q,material,relaxation)) {
                result.failure = Failure::transport;
            } else if (sample) {
                sample->point = heat;
                sample->coefficients = material;
                sample->Q = Q;
            }
        }
        if (result && !within_limits(result.point)) result.failure = Failure::limits;
        return result;
    }
};

} // namespace arch::srhd

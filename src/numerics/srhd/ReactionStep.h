/** Implicit reaction and its diagnostic. Energy is part of the conserved
 * tensor, so the binding release must never be added to tau a second time.
 */
#pragma once

#include "numerics/srhd/Medium.h"
#include "numerics/srhd/Reaction.h"

namespace arch::srhd {

template<class Table>
ARCH_HEAVY_INLINE ReactionResult half_reaction(const Medium<Table>& m, SrConserved u,
    const Fractions& x,double seconds,const BurnConfigView& cfg,BurnWorkspace& work,double Q)
{
    if (!m.helm) return {};
    const Stellar<Table> eos{*m.helm};
    if (m.conducting())
        return react(ReactingHeat<Table>{eos,m.transport,m.relaxation},u,x,seconds,cfg,work,Q);
    return react(eos,u,x,seconds,cfg,work);
}

} // namespace arch::srhd

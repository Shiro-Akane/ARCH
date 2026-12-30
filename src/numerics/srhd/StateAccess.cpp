/** Bind the existing Host pool. Numerical views have no ownership of slots. */
#include "numerics/srhd/StateAccess.h"

#include <stdexcept>
#include "data/FluidState.h"

namespace arch::srhd {

SrState SrState::bind(dispatch::HydroModelId configured, dispatch::HydroModelId planned, int species)
{
    if (configured != dispatch::HydroModelId::Srhd || configured != planned || species < 0)
        throw std::invalid_argument("SRHD needs a matching configuration, execution plan and species count.");
    return SrState(species);
}

Read SrState::read(const FluidState& a, int cells) const
{
    const auto count = FluidState::CheckedSpeciesSize(species_, cells);
    const auto n = static_cast<std::size_t>(cells);
    if (cells == 0 || a.block_total_size_ != cells || a.GetNumSpecies() != species_
        || a.rho.size() != n || a.mom_u.size() != n || a.mom_v.size() != n
        || a.mom_w.size() != n || a.eng.size() != n || a.enuc_rate.size() != n
        || a.mass_fractions.size() != count)
        throw std::invalid_argument("SRHD requires D, all three S components, tau, ENUC and species-major X for this grid.");
    return {a.rho.data(), a.mom_u.data(), a.mom_v.data(), a.mom_w.data(), a.eng.data(),
            a.enuc_rate.data(), a.mass_fractions.data(), cells, species_};
}

Write SrState::write(FluidState& a, int cells) const
{
    (void)read(a, cells);
    return {a.rho.data(), a.mom_u.data(), a.mom_v.data(), a.mom_w.data(), a.eng.data(),
            a.enuc_rate.data(), a.mass_fractions.data(), cells, species_};
}

} // namespace arch::srhd

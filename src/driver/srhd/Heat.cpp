/**
 * @file Heat.cpp
 * @brief Bind material, role-indexed heat storage and the shared flux law.
 */
#include "driver/srhd/Step.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "numerics/srhd/LineUpdate.h"

namespace arch::srhd {

double Step::accepted_heat(int id, int k) const
{
    if (!heat_ || k<0 || k>=n) throw std::logic_error("Invalid SRHD heat read.");
    return heat_->blocks.at(id).at(&amr::Block::fluid_state,k);
}

void Step::restore_heat(int id, int k, double Q)
{
    gathered_ = nullptr;
    if (!heat_ || k<0 || k>=n || !std::isfinite(Q))
        throw std::invalid_argument("Invalid SRHD heat value or index.");
    heat_->blocks.at(id).at(&amr::Block::fluid_state,k)=Q;
}

double Step::heat_stage(const Line& line, int i, double start, double dt, double weight)
{
    const auto& h=heat_->cells[i];
    const auto [value,speed,courant]=thermal_change(line,i,start,dt,weight);
    if (!std::isfinite(value*c))
        throw std::domain_error("SRHD heat step exceeds diff_cfl or has non-finite flux. Reduce dt_max or the fluid CFL.");
    ++trial_.heat_points;
    trial_.min_conductivity=std::min(trial_.min_conductivity,h.coefficients.conductivity);
    trial_.conductivity=std::max(trial_.conductivity,h.coefficients.conductivity);
    trial_.max_heat_flux=std::max(trial_.max_heat_flux,std::abs(value*c));
    trial_.max_heat_speed=std::max(trial_.max_heat_speed,speed);
    trial_.max_relaxation_cfl=std::max(trial_.max_relaxation_cfl,courant);
    return value;
}

} // namespace arch::srhd

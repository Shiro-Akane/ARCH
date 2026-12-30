/**
 * @file Heat.cpp
 * @brief Bind material, role-indexed heat storage and the shared flux law.
 */
#include "driver/srhd/Step.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "numerics/srhd/HeatMixture.h"

namespace arch::srhd {

double Step::accepted_heat(int id, int k) const
{
    if (!heat_ || k<0 || k>=n) throw std::logic_error("Invalid SRHD heat read.");
    return heat_->blocks.at(id).at(&amr::Block::fluid_state,k);
}

void Step::restore_heat(int id, int k, double Q)
{
    if (!heat_ || k<0 || k>=n || !std::isfinite(Q))
        throw std::invalid_argument("Invalid SRHD heat value or index.");
    heat_->blocks.at(id).at(&amr::Block::fluid_state,k)=Q;
}

void Step::prepare_heat(int i, double Q, const Fractions& x)
{
    auto& h=heat_->cells[i];
    const auto& v=cells_[i].center.v;
    h.Q=Q;
    h.coefficients=material_.coefficients(v,x);
    if (!h.point.prepare(v,Q,h.coefficients,material_.relaxation))
        throw std::domain_error("Invalid SRHD heat state. Check the conductivity and sr_heat_relaxation_time.");
}

const Fractions& Step::face_x(int f, int count, bool right) const
{
    if (f==count && right_==dispatch::BoundaryFeature::Periodic) f=0;
    if (right) return f<count ? mix_->lower[f+1] : mix_->upper[count];
    if (f>0) return mix_->upper[f];
    return left_==dispatch::BoundaryFeature::Periodic ? mix_->upper[count] : mix_->lower[1];
}

Hlle Step::heat_face(int f, int count, const FaceState& a, const FaceState& b)
{
    using enum dispatch::BoundaryFeature;
    const auto& h=heat_->cells;
    const auto& l=h[f>0 ? f : count];
    const auto& r=h[f<count ? f+1 : count];
    const bool edge=f==0 && left_!=Periodic;
    const double Ql=edge ? (left_==Reflecting ? -r.lower : r.lower) : l.upper;
    const double Qr=f<count ? r.lower : right_==Reflecting ? -l.upper : l.upper;
    // A reflected state reverses the two signals and preserves their
    // maximum absolute speed. Only that magnitude enters this HLL solve.
    const auto fan=heat_->faces[f].solve(a,b,Ql,Qr,edge ? r.left : l.right,
                                         f<count ? r.left : l.right,faces_[f]);
    // Track the explicit cQ term of the centered energy flux separately
    // from advection of heat momentum and HLL numerical dissipation.
    const double face_flux = c*heat_->faces[f].average.Q;
    if (!std::isfinite(face_flux)) throw std::domain_error("Non-finite SRHD face heat flux.");
    trial_.max_face_flux=std::max(trial_.max_face_flux,std::abs(face_flux));
    if (mix_) heat_->mass[f]={0.5*a.u.D*a.v.vx,0.5*b.u.D*b.v.vx};
    if (cells_[f].dx!=cells_[f+1].dx) ++trial_.heat_interfaces;
    return fan;
}

double Step::heat_stage(int i, int count, double start, double dt, double weight)
{
    const auto& h=heat_->cells[i];
    const auto& l=heat_->faces[i-1];
    const auto& r=heat_->faces[i];
    const double dx=cells_[i].dx;
    const double speed=std::max({l.speed,r.speed,signal(h.point.speeds)});
    const double courant=dt*h.point.frequency(speed,dx);
    constexpr double margin=64*std::numeric_limits<double>::epsilon();
    if (!(courant<=cfg_.physics.diffusion.diff_cfl*(1+margin)))
        throw std::domain_error("SRHD heat step exceeds diff_cfl. Reduce dt_max or the fluid CFL.");
    ReactionDerivative change{};
    if (mix_) {
        const auto& x=mix_->cells[i];
        const auto& xa=face_x(i-1,count,false);
        const auto& xb=face_x(i-1,count,true);
        const auto& xc=face_x(i,count,false);
        const auto& xd=face_x(i,count,true);
        const auto rate=composition_rate(heat_->mass[i-1],heat_->mass[i],xa,xb,xc,xd,
                                         x,dx,cells_[i].center.u.D);
        change=composition_change(h.coefficients,h.point.rho,rate);
    }
    const double value=heat_update(start,h.Q,h.point,l,r,change,dx,dt,weight);
    if (!std::isfinite(value*c)) throw std::domain_error("Non-finite SRHD heat flux. Reduce dt_max.");
    ++trial_.heat_points;
    trial_.min_conductivity=std::min(trial_.min_conductivity,h.coefficients.conductivity);
    trial_.conductivity=std::max(trial_.conductivity,h.coefficients.conductivity);
    trial_.max_heat_flux=std::max(trial_.max_heat_flux,std::abs(value*c));
    trial_.max_heat_speed=std::max(trial_.max_heat_speed,speed);
    trial_.max_relaxation_cfl=std::max(trial_.max_relaxation_cfl,courant);
    return value;
}

} // namespace arch::srhd

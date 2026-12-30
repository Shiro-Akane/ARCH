/** Host scheduling of stages. No provisional state aliases accepted storage. */
#include "driver/srhd/Step.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace arch::srhd {

Step::Step(const SimConfig& cfg, const Material& material, SrState model, int capacity)
    : cfg_(cfg), material_(material), model_(model),
      left_(dispatch::parse_boundary(cfg.grid.x1l_boundary_type).value),
      right_(dispatch::parse_boundary(cfg.grid.x1r_boundary_type).value),
      limiter_(dispatch::parse_limiter_id(cfg.numerics.limiter).value),
      linear_(dispatch::parse_reconstruction_id(cfg.numerics.reconstruction).value
              == dispatch::ReconstructionId::Muscl),
      root_dx_((cfg.grid.x1_max-cfg.grid.x1_min)/cfg.grid.nblockx1/n)
{
    if (material_.helm) mix_ = std::make_unique<Mixture>();
    if (material_.conducting()) {
        if (capacity<=0) throw std::invalid_argument("SRHD heat requires the active host pool capacity.");
        heat_ = std::make_unique<HeatPool>(static_cast<std::size_t>(capacity));
    }
    if (cfg.grid.dim != 1 || !(root_dx_ > 0) || !std::isfinite(root_dx_))
        throw std::invalid_argument("Invalid SRHD line geometry.");
    if (cfg.amr.lrefinemax && cfg.amr.regrid_interval < 1)
        throw std::invalid_argument("Set regrid_interval to a positive step count for SRHD AMR.");
    if (linear_ && !dispatch::parse_limiter_id(cfg.numerics.limiter).ok)
        throw std::invalid_argument("Select an available MUSCL limiter for SRHD.");
}

void Step::gather(amr::AMRControl& mesh, Slot slot)
{
    const auto& ids = mesh.tree->GetActiveBlocks();
    order_.clear();
    for (int id : ids) order_.push_back(&mesh.pool->GetBlock(id));
    auto coordinate = [&](const amr::Block* b) {
        return std::uint64_t(b->logical_x1) << (cfg_.amr.lrefinemax-b->level);
    };
    std::sort(order_.begin(),order_.end(),[&](auto a, auto b) { return coordinate(a)<coordinate(b); });
    offset_.resize(ids.size());
    const int count = static_cast<int>(ids.size())*n;
    cells_.resize(count+2);
    if (heat_) {
        heat_->cells.resize(count+2);
        heat_->faces.resize(count+1);
        if (mix_) heat_->mass.resize(count+1);
    }
    if (mix_) {
        mix_->cells.resize(count+2);
        mix_->lower.resize(count+1);
        mix_->upper.resize(count+1);
        mix_->flux.resize(count+1);
    }
    std::uint64_t expected = 0;
    int j = 1;
    for (const auto* block : order_) {
        if (coordinate(block) != expected)
            throw std::logic_error("SRHD leaf partition has a gap or overlap.");
        expected += std::uint64_t{1} << (cfg_.amr.lrefinemax-block->level);
        offset_.at(block->active_index) = j;
        const auto& g = block->grid;
        const auto input = model_.read(block->*slot, g.GetTotalSize());
        const double dx = std::ldexp(root_dx_,-block->level);
        for (int k = g.Is(); k < g.Ie(); ++k, ++j) {
            const int idx = g.GetIndex(k);
            const auto u = input.load(idx);
            if (mix_) mix_->cells[j] = Fractions::load(input,idx);
            const double Q = heat_ ? heat_->blocks.at(block->id).at(slot,k-g.Is()) : 0;
            const auto v = mix_ ? material_.recover(u,mix_->cells[j],Q) : material_.recover(u,{},Q);
            cells_[j] = {{u,v},dx,input.enuc(idx)};
            if (heat_) prepare_heat(j,Q,mix_ ? mix_->cells[j] : Fractions{});
        }
    }
    if (expected != (std::uint64_t(cfg_.grid.nblockx1) << cfg_.amr.lrefinemax))
        throw std::logic_error("SRHD leaf partition does not span the configured domain.");
    using enum dispatch::BoundaryFeature;
    if (mix_) {
        mix_->cells[0] = mix_->cells[left_ == Periodic ? count : 1];
        mix_->cells[count+1] = mix_->cells[right_ == Periodic ? 1 : count];
    }
    if (heat_) {
        auto& points = heat_->cells;
        points[0].Q = (left_ == Reflecting ? -1 : 1)*points[left_ == Periodic ? count : 1].Q;
        points[count+1].Q = (right_ == Reflecting ? -1 : 1)*points[right_ == Periodic ? 1 : count].Q;
    }
    cells_[0] = cells_[left_ == Periodic ? count : 1];
    cells_[count+1] = cells_[right_ == Periodic ? 1 : count];
    if (left_ == Reflecting) cells_[0].center = reflect(cells_[0].center);
    if (right_ == Reflecting) cells_[count+1].center = reflect(cells_[count+1].center);
}

Stencil Step::stencil(int i) const
{
    return {cells_[i-1].dx,cells_[i].dx,cells_[i+1].dx,limiter_};
}

Step::Traces Step::traces(int i, double fraction)
{
    const auto& m = cells_[i].center;
    const auto constant = [&] {
        if (mix_) mix_->lower[i] = mix_->upper[i] = mix_->cells[i];
        if (heat_) {
            auto& h=heat_->cells[i];
            h.lower=h.upper=h.Q;
            h.left=h.right=h.point.speeds;
        }
        return Traces{m,m};
    };
    const bool faces = fraction == 0.5;
    if (faces && !linear_) return constant();
    const auto distances = stencil(i);
    const double dQ = heat_ ? distances.increment(heat_->cells[i-1].Q,
        heat_->cells[i].Q,heat_->cells[i+1].Q) : 0;
    const auto delta = distances.increment(cells_[i-1].center.u,m.u,cells_[i+1].center.u);
    const auto dx = mix_ ? distances.slope(mix_->cells[i-1],mix_->cells[i],mix_->cells[i+1])
                         : Fractions{};
    // Both traces must be admissible at the same scale. Face slopes are
    // primitive, child averages use the conserved parent and D*X.
    for (int reduction=0; reduction<12; ++reduction) {
        Traces values;
        auto side = [&](double factor,FaceState& out) {
            if (!faces) out.u = m.u + factor*delta;
            if (!faces && !(out.u.D>0)) return false;
            Fractions x;
            if (mix_) {
                x = displaced(mix_->cells[i],dx,faces ? factor : factor*m.u.D/out.u.D);
                if (!x.valid()) return false;
                (factor < 0 ? mix_->lower : mix_->upper)[i] = x;
            }
            const double Q = heat_ ? heat_->cells[i].Q + factor*dQ : 0;
            auto recovered = faces
                ? material_.face(distances.extrapolate(cells_[i-1].center.v,m.v,
                                                       cells_[i+1].center.v,factor),x)
                : material_.try_recover(out.u,x,Q);
            if (!recovered || !material_.within_limits(recovered.point)) return false;
            out.v = recovered.point;
            if (heat_) {
                auto& h=heat_->cells[i];
                (factor < 0 ? h.lower : h.upper)=Q;
                if (faces) {
                    HeatPoint point;
                    if (!point.prepare(out.v,Q,material_.coefficients(out.v,x),material_.relaxation))
                        return false;
                    (factor < 0 ? h.left : h.right)=point.speeds;
                    out.u=heat_conserved(out.v,Q);
                }
            } else if (faces) out.u = conserved(out.v);
            return true;
        };
        if (side(-fraction,values.lower) && side(fraction,values.upper)) {
            if (reduction) ++trial_.limited;
            return values;
        }
        fraction *= 0.5;
    }
    ++trial_.constant;
    return constant();
}

double Step::courant(amr::AMRControl& mesh, double cfl)
{
    gather(mesh,&amr::Block::fluid_state);
    double dt = std::numeric_limits<double>::infinity();
    // A fine cell also sees the wave speeds of its neighbors. The next
    // reaction and reconstructed RK states can raise the face speed again.
    double fastest = 0;
    if (heat_)
        for (std::size_t i=1; i+1<cells_.size(); ++i)
            fastest=std::max(fastest,signal(heat_->cells[i].point.speeds));
    for (std::size_t i=1; i+1<cells_.size(); ++i) {
        const auto& cell=cells_[i];
        if (heat_) {
            const auto& h=heat_->cells[i].point;
            dt=std::min(dt,h.time_limit(cell.dx,fastest,cfl,cfg_.physics.diffusion.diff_cfl));
        } else dt = std::min(dt,cfl*cell.dx/signal(waves(cell.center.v)));
    }
    return dt;
}

void Step::stage(amr::AMRControl& mesh, Slot current, Slot destination, double dt,
                 double weight, const Inspection& inspect)
{
    gather(mesh,current);
    const int count = static_cast<int>(cells_.size())-2;
    edges_.resize(count+1);
    faces_.resize(count+1);
    for (int i = 1; i <= count; ++i) edges_[i] = traces(i,0.5);
    using enum dispatch::BoundaryFeature;
    for (int f = 0; f <= count; ++f) {
        if (f == count && right_ == Periodic) {
            faces_[f] = faces_[0];
            if (mix_) mix_->flux[f] = mix_->flux[0];
            if (heat_) {
                heat_->faces[f]=heat_->faces[0];
                if (mix_) heat_->mass[f]=heat_->mass[0];
            }
            continue;
        }
        const auto a = f > 0 ? edges_[f].upper : left_ == Periodic ? edges_[count].upper
                       : left_ == Reflecting ? reflect(edges_[1].lower) : edges_[1].lower;
        const auto b = f < count ? edges_[f+1].lower : right_ == Reflecting
                       ? reflect(edges_[count].upper) : edges_[count].upper;
        // Synchronous 1D reflux: the coarse face uses exactly the fine face's
        // flux, before division by each leaf width. No second rounding of a
        // coarse prediction, and no flux register survives a stage or retry.
        const auto fan = heat_ ? heat_face(f,count,a,b) : bounds(waves(a.v),waves(b.v));
        if (!heat_) faces_[f] = fan.solve(a.u,b.u,flux(a.u,a.v),flux(b.u,b.v));
        if (mix_) mix_->flux[f] = partial_flux(a,b,face_x(f,count,false),face_x(f,count,true),fan,faces_[f].D);
        ++trial_.faces;
        if (cells_[f].dx != cells_[f+1].dx) {
            ++trial_.interfaces;
            if (inspect) inspect(Checkpoint::Interface);
        }
    }
    int j = 1;
    for (auto* block : order_) {
        const auto& g = block->grid;
        const auto start = model_.read(mix_ ? block->state_scratch : block->fluid_state,g.GetTotalSize());
        const auto output = model_.write(block->*destination,g.GetTotalSize());
        for (int k = g.Is(); k < g.Ie(); ++k, ++j) {
            const int idx = g.GetIndex(k);
            const auto candidate = rk_update(start.load(idx),cells_[j].center.u,faces_[j-1],
                                             faces_[j],dt/cells_[j].dx,weight);
            double Q = 0;
            if (heat_) {
                auto& q = heat_->blocks.at(block->id);
                const auto initial = mix_ ? &amr::Block::state_scratch : &amr::Block::fluid_state;
                Q = heat_stage(j,count,q.at(initial,k-g.Is()),dt,weight);
                q.at(destination,k-g.Is())=Q;
            }
            if (mix_) {
                const auto x = partial_update(Fractions::load(start,idx),mix_->cells[j],
                    mix_->flux[j-1],mix_->flux[j],faces_[j-1].D,faces_[j].D,
                    cells_[j].center.u.D,candidate.D,dt/cells_[j].dx,weight);
                if (!x.valid())
                    throw std::domain_error("SRHD conservative update produced invalid D*X. Reduce cfl.");
                (void)material_.recover(candidate,x,Q);
                x.store(output,idx);
            } else (void)material_.recover(candidate,{},Q);
            output.store(idx,candidate);
            output.set_enuc(idx,start.enuc(idx));
        }
    }
    if (heat_) {
        ++trial_.heat_stages;
        if (inspect) inspect(Checkpoint::Heat);
    }
}

void Step::rotate() noexcept
{
    static_assert(std::is_nothrow_swappable_v<FluidState>);
    for (auto* block : order_) {
        std::swap(block->fluid_state,block->state_scratch);
        if (heat_) heat_->blocks[block->id].rotate();
    }
}

void Step::advance(amr::AMRControl& mesh, double dt, bool adapt, const Inspection& inspect)
{
    if (!(dt>0) || !std::isfinite(dt))
        throw std::invalid_argument("An SRHD step requires a positive finite time interval.");
    trial_ = accepted_;
    trial_.dt_burn = 1.e99;
    if (mix_) burn(mesh,dt,true,inspect);
    stage(mesh,mix_ ? &amr::Block::state_scratch : &amr::Block::fluid_state,
          &amr::Block::state_next,dt,1.0,inspect);
    stage(mesh,&amr::Block::state_next,&amr::Block::state_scratch,dt,0.5,inspect);
    if (mix_) burn(mesh,dt,false,inspect);
    if (!adapt || !regrid(mesh,&amr::Block::state_scratch,{},inspect)) rotate();
    accepted_ = trial_;
}

} // namespace arch::srhd

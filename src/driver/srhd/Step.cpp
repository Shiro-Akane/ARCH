/** Host scheduling of stages. No provisional state aliases accepted storage. */
#include "driver/srhd/Step.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace arch::srhd {

Step::Step(const SimConfig& cfg, const Material& material, SrState model)
    : cfg_(cfg), material_(material), model_(model),
      left_(dispatch::parse_boundary(cfg.grid.x1l_boundary_type).value),
      right_(dispatch::parse_boundary(cfg.grid.x1r_boundary_type).value),
      limiter_(dispatch::parse_limiter_id(cfg.numerics.limiter).value),
      linear_(dispatch::parse_reconstruction_id(cfg.numerics.reconstruction).value
              == dispatch::ReconstructionId::Muscl),
      root_dx_((cfg.grid.x1_max-cfg.grid.x1_min)/cfg.grid.nblockx1/n)
{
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
            cells_[j] = {{u, material_.recover(u)}, dx, input.enuc(idx)};
        }
    }
    if (expected != (std::uint64_t(cfg_.grid.nblockx1) << cfg_.amr.lrefinemax))
        throw std::logic_error("SRHD leaf partition does not span the configured domain.");
    using enum dispatch::BoundaryFeature;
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
    if (fraction == 0.5) {
        if (!linear_) return {m,m};
        const auto distances = stencil(i);
        auto face = [&](double factor) {
            const auto p = distances.extrapolate(
                cells_[i-1].center.v,m.v,cells_[i+1].center.v,factor);
            return material_.gas.primitive(p.rho,p.vx,p.vy,p.vz,p.pressure);
        };
        for (int reduction = 0; reduction < 12; ++reduction) {
            const auto a = face(-fraction), b = face(fraction);
            if (a && b && material_.within_limits(a.point) && material_.within_limits(b.point)) {
                if (reduction) ++trial_.limited;
                return {{conserved(a.point),a.point},{conserved(b.point),b.point}};
            }
            fraction *= 0.5;
        }
        ++trial_.constant;
        return {m,m};
    }
    auto delta = fraction*stencil(i).increment(cells_[i-1].center.u,m.u,cells_[i+1].center.u);
    // One scaling for both children and all fields preserves the parent mean.
    for (int reduction = 0; reduction < 12; ++reduction) {
        const auto low = m.u-delta, high = m.u+delta;
        const auto a = material_.try_recover(low), b = material_.try_recover(high);
        if (a && b) {
            if (reduction) ++trial_.limited;
            return {{low,a.point},{high,b.point}};
        }
        delta = 0.5*delta;
    }
    ++trial_.constant;
    return {m,m};
}

double Step::courant(amr::AMRControl& mesh, double cfl)
{
    gather(mesh,&amr::Block::fluid_state);
    double dt = std::numeric_limits<double>::infinity();
    for (const auto& cell : cells_)
        dt = std::min(dt,cfl*cell.dx/signal(waves(cell.center.v)));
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
            continue;
        }
        const auto a = f > 0 ? edges_[f].upper : left_ == Periodic ? edges_[count].upper
                       : left_ == Reflecting ? reflect(edges_[1].lower) : edges_[1].lower;
        const auto b = f < count ? edges_[f+1].lower : right_ == Reflecting
                       ? reflect(edges_[count].upper) : edges_[count].upper;
        // Synchronous 1D reflux: the coarse face uses exactly the fine face's
        // flux, before division by each leaf width. No second rounding of a
        // coarse prediction, and no flux register survives a stage or retry.
        faces_[f] = hlle(a,b);
        ++trial_.faces;
        if (cells_[f].dx != cells_[f+1].dx) {
            ++trial_.interfaces;
            if (inspect) inspect(Checkpoint::Interface);
        }
    }
    int j = 1;
    for (auto* block : order_) {
        const auto& g = block->grid;
        const auto start = model_.read(block->fluid_state,g.GetTotalSize());
        const auto output = model_.write(block->*destination,g.GetTotalSize());
        for (int k = g.Is(); k < g.Ie(); ++k, ++j) {
            const int idx = g.GetIndex(k);
            const auto candidate = rk_update(start.load(idx),cells_[j].center.u,faces_[j-1],
                                             faces_[j],dt/cells_[j].dx,weight);
            (void)material_.recover(candidate);
            output.store(idx,candidate);
            output.set_enuc(idx,start.enuc(idx));
        }
    }
}

void Step::rotate() noexcept
{
    static_assert(std::is_nothrow_swappable_v<FluidState>);
    for (auto* block : order_) std::swap(block->fluid_state,block->state_scratch);
}

void Step::advance(amr::AMRControl& mesh, double dt, bool adapt, const Inspection& inspect)
{
    trial_ = accepted_;
    stage(mesh,&amr::Block::fluid_state,&amr::Block::state_next,dt,1.0,inspect);
    stage(mesh,&amr::Block::state_next,&amr::Block::state_scratch,dt,0.5,inspect);
    if (!adapt || !regrid(mesh,&amr::Block::state_scratch,{},inspect)) rotate();
    accepted_ = trial_;
}

} // namespace arch::srhd

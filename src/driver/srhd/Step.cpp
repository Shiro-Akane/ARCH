/** Host scheduling of stages. No provisional state aliases accepted storage. */
#include "driver/srhd/Step.h"
#include "numerics/srhd/LineReconstruction.h"
#include "numerics/srhd/LineUpdate.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace arch::srhd {

Step::Step(const SimConfig& cfg, const Material& material, SrState model, int capacity)
    : Executor(cfg,material,model)
{
    if (material_.helm) mix_ = std::make_unique<Mixture>();
    if (material_.conducting()) {
        if (capacity<=0) throw std::invalid_argument("SRHD heat requires the active host pool capacity.");
        heat_ = std::make_unique<HeatPool>(static_cast<std::size_t>(capacity));
    }
}

void Step::gather(amr::AMRControl& mesh, Slot slot)
{
    layout_.gather(mesh,cfg_);
    const int count=static_cast<int>(layout_.blocks.size())*n;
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
    int j=1;
    for (const auto* block : layout_.blocks) {
        const auto& g = block->grid;
        const auto input = model_.read(block->*slot, g.GetTotalSize());
        const double dx = std::ldexp(root_dx_,-block->level);
        for (int k = g.Is(); k < g.Ie(); ++k, ++j) {
            const int idx = g.GetIndex(k);
            const auto u = input.load(idx);
            if (mix_) mix_->cells[j] = Fractions::load(input,idx);
            const double Q = heat_ ? heat_->blocks.at(block->id).at(slot,k-g.Is()) : 0;
            auto* sample = heat_ ? &heat_->cells[j] : nullptr;
            const auto v = mix_ ? material_.recover(u,mix_->cells[j],Q,sample)
                                : material_.recover(u,{},Q,sample);
            cells_[j] = {{u,v},dx,input.enuc(idx)};
        }
    }
    auto line=view();
    line.fill_ghost(false);
    line.fill_ghost(true);
}

Line Step::view()
{
    Line line{options_,
              static_cast<int>(cells_.size())-2,cells_.data(),edges_.data(),faces_.data(),{},{}};
    if (mix_) line.mix={mix_->cells.data(),mix_->lower.data(),mix_->upper.data(),mix_->flux.data()};
    if (heat_) line.heat={heat_->cells.data(),heat_->faces.data(),mix_ ? heat_->mass.data() : nullptr};
    return line;
}

Traces Step::traces(const Line& line, int i, double fraction)
{
    Slope slope;
    auto values=reconstruct(line,i,fraction,material_,slope);
    if (slope==Slope::Limited) ++trial_.limited;
    if (slope==Slope::Constant) ++trial_.constant;
    return values;
}

double Step::estimate(amr::AMRControl& mesh, double cfl)
{
    gather(mesh,&amr::Block::fluid_state);
    double dt = std::numeric_limits<double>::infinity();
    // A fine cell also sees the wave speeds of its neighbors. The next
    // reaction and reconstructed RK states can raise the face speed again.
    double fastest = 0;
    if (heat_)
        for (std::size_t i=1; i+1<cells_.size(); ++i)
            fastest=std::max(fastest,signal(heat_->cells[i].point.speeds));
    const auto line=view();
    for (int i=1; i<=line.count; ++i) dt=std::min(dt,line.time_limit(i,cfl,fastest));
    return dt;
}

void Step::stage(amr::AMRControl& mesh, Stage lane, double dt, const Inspection& inspect)
{
    const auto [current, target, weight, gathered] = lane;
    const auto destination=field(target);
    if (!gathered) gather(mesh,field(current));
    const int count = static_cast<int>(cells_.size())-2;
    edges_.resize(count+1);
    faces_.resize(count+1);
    const auto line=view();
    for (int i=1; i<=count; ++i) edges_[i]=traces(line,i,0.5);
    for (int f=0; f<interface_count(line); ++f) {
        const double flow=solve_face(line,f);
        ++trial_.faces;
        if (heat_) {
            if (!std::isfinite(flow)) throw std::domain_error("Non-finite SRHD face heat flux.");
            trial_.max_face_flux=std::max(trial_.max_face_flux,std::abs(flow));
        }
        if (cells_[f].dx!=cells_[f+1].dx) {
            ++trial_.interfaces;
            if (heat_) ++trial_.heat_interfaces;
            if (inspect) inspect(Checkpoint::Interface);
        }
    }
    int j = 1;
    for (auto* block : layout_.blocks) {
        const auto& g = block->grid;
        const auto start = model_.read(mix_ ? block->state_scratch : block->fluid_state,g.GetTotalSize());
        const auto output = model_.write(block->*destination,g.GetTotalSize());
        for (int k = g.Is(); k < g.Ie(); ++k, ++j) {
            const int idx = g.GetIndex(k);
            const auto candidate=advance_cell(line,j,start.load(idx),dt,weight);
            double Q = 0;
            if (heat_) {
                auto& q = heat_->blocks.at(block->id);
                const auto initial = mix_ ? &amr::Block::state_scratch : &amr::Block::fluid_state;
                Q = heat_stage(line,j,q.at(initial,k-g.Is()),dt,weight);
                q.at(destination,k-g.Is())=Q;
            }
            if (mix_) {
                const auto x=advance_composition(line,j,Fractions::load(start,idx),candidate.D,dt,weight);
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

void Step::commit() noexcept
{
    static_assert(std::is_nothrow_swappable_v<FluidState>);
    for (auto* block : layout_.blocks) {
        std::swap(block->fluid_state,block->state_scratch);
        if (heat_) heat_->blocks[block->id].rotate();
    }
}

} // namespace arch::srhd

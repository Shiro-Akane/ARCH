/** SRHD adaptation using the same hierarchy transaction as Newtonian AMR. */
#include "driver/srhd/Step.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace arch::srhd {

void Step::tag(amr::AMRControl& mesh)
{
    const auto& cfg = cfg_.amr;
    const auto fields = amr::indicator::make_selection(cfg,1,mesh.tree->RefinementSpecies(),
        GridMetrics::geometry_kind(mesh.tree->GetRootGrid()),true);
    auto sample = [&](amr::indicator::Selection selection, const Cell& c) {
        using enum amr::indicator::Field;
        const auto& v = c.center.v;
        switch (selection.field) {
        case Density: return v.rho;
        case Pressure: return v.pressure;
        case Temperature: return v.temperature;
        case VelocityX: return v.vx;
        case VelocityY: return v.vy;
        case VelocityZ: return v.vz;
        case Energy: return c.center.u.tau;
        case NuclearEnergyRate: return c.enuc;
        case Species:
            if (!mix_ || selection.species < 0 || selection.species >= Fractions::count)
                throw std::invalid_argument("Invalid SRHD refinement species.");
            return mix_->cells[&c-cells_.data()].x[selection.species];
        default: throw std::invalid_argument("Unsupported SRHD refinement field. Review refine_var.");
        }
    };
    int i = 1;
    for (auto* block : order_) {
        double error = 0;
        for (int k = 0; k < n; ++k, ++i) {
            const auto distances = stencil(i);
            for (const auto field : fields) {
                const double local = distances.indicator(sample(field,cells_[i-1]),
                    sample(field,cells_[i]),sample(field,cells_[i+1]));
                if (!std::isfinite(local))
                    throw std::domain_error("Non-finite SRHD refinement indicator.");
                error = std::max(error,local);
            }
        }
        block->refine_flag = block->level < cfg.lrefinemin ? 1
            : amr::indicator::refinement_flag(error,block->level,cfg.lrefinemin,cfg.lrefinemax,
                                             cfg.refine_threshold,cfg.derefine_threshold);
    }
}

void Step::prolong(const amr::Block& parent, int index, amr::Block& child)
{
    static_assert(n%2 == 0);
    const auto& g = child.grid;
    const auto output = model_.write(child.fluid_state,g.GetTotalSize());
    const int from = offset_.at(parent.active_index) + index*(n/2);
    for (int pair = 0; pair < n/2; ++pair) {
        const int i = from+pair;
        const auto values = traces(i,0.25);
        const int a = g.GetIndex(g.Is()+2*pair);
        const int b = g.GetIndex(g.Is()+2*pair+1);
        output.store(a,values.lower.u);
        output.store(b,values.upper.u);
        if (heat_) {
            restore_heat(child.id,2*pair,heat_->cells[i].lower);
            restore_heat(child.id,2*pair+1,heat_->cells[i].upper);
        }
        if (mix_) {
            mix_->lower[i].store(output,a);
            mix_->upper[i].store(output,b);
        }
        output.set_enuc(a,cells_[i].enuc);
        output.set_enuc(b,cells_[i].enuc);
    }
    if (index == 0) ++trial_.refined;
}

void Step::restrict_parent(const amr::Block** children, amr::Block& parent)
{
    const auto& g = parent.grid;
    const auto output = model_.write(parent.fluid_state,g.GetTotalSize());
    for (int k = 0; k < n; ++k) {
        const int i = offset_.at(children[2*k/n]->active_index) + (2*k)%n;
        const auto& a = cells_[i];
        const auto& b = cells_[i+1];
        const int j = g.GetIndex(g.Is()+k);
        const auto u = restrict_pair(a.center.u,b.center.u);
        const double Q = heat_ ? 0.5*(heat_->cells[i].Q+heat_->cells[i+1].Q) : 0;
        if (mix_) {
            const auto x = merge_fractions(mix_->cells[i],mix_->cells[i+1],a.center.u.D,b.center.u.D);
            (void)material_.recover(u,x,Q);
            x.store(output,j);
        } else (void)material_.recover(u,{},Q);
        if (heat_) restore_heat(parent.id,k,Q);
        output.store(j,u);
        output.set_enuc(j, (a.center.u.D*a.enuc + b.center.u.D*b.enuc)/(2*u.D));
    }
    ++trial_.coarsened;
}

bool Step::regrid(amr::AMRControl& mesh, Slot slot, const Observer& observer, const Inspection& inspect)
{
    gather(mesh,slot);
    auto tx = mesh.tree->PrepareRegrid(cfg_,observer,{},[&] { tag(mesh); });
    if (!tx.topology_changed()) {
        tx.PublishNoChangeNoexcept();
        return false;
    }
    mesh.tree->BuildLocalMigrationPlans(tx);
    tx.ExecuteHostMigration(
        [&](const amr::Block& parent,int index,amr::Block& child) { prolong(parent,index,child); },
        [&](const amr::Block** children,amr::Block& parent) { restrict_parent(children,parent); });
    if (inspect) inspect(Checkpoint::Migration);
    tx.ActivateForFinalization();
    if (inspect) inspect(Checkpoint::Activated);
    // order_ still points to the old pool slots. Rotate only that set:
    // newly allocated leaves already hold their migrated accepted interiors.
    if (slot == &amr::Block::state_scratch) rotate();
    tx.PublishNoexcept();
    tx.ReleaseRetiredNoexcept();
    ++trial_.regrids;
    return true;
}

bool Step::initial_pass(amr::AMRControl& mesh, const Observer& observer, const Inspection& inspect)
{
    trial_ = accepted_;
    const bool changed = regrid(mesh,&amr::Block::fluid_state,observer,inspect);
    accepted_ = trial_;
    return changed;
}

} // namespace arch::srhd

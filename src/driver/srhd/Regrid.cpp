/** SRHD adaptation using the same hierarchy transaction as Newtonian AMR. */
#include "driver/srhd/Step.h"
#include "numerics/srhd/LineTransfer.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace arch::srhd {

void Step::tag(amr::AMRControl& mesh)
{
    const auto& cfg = cfg_.amr;
    const auto fields = amr::indicator::make_selection(cfg,1,mesh.tree->RefinementSpecies(),
        GridMetrics::geometry_kind(mesh.tree->GetRootGrid()),true);
    const auto line=view();
    int i = 1;
    for (auto* block : layout_.blocks) {
        double error = 0;
        for (int k = 0; k < n; ++k, ++i) {
            for (const auto field : fields) {
                const double local=indication(line,i,field);
                if (!std::isfinite(local))
                    throw std::domain_error("Invalid SRHD refinement indicator. Review refine_var and the field values.");
                error = std::max(error,local);
            }
        }
        block->refine_flag=level_flag(error,block->level,cfg.lrefinemin,cfg.lrefinemax,
                                      cfg.refine_threshold,cfg.derefine_threshold);
    }
}

void Step::prolong(const amr::Block& parent, int index, amr::Block& child)
{
    static_assert(n%2 == 0);
    const auto& g = child.grid;
    const auto output = model_.write(child.fluid_state,g.GetTotalSize());
    const int from = layout_.offset.at(parent.active_index) + index*(n/2);
    const auto line=view();
    for (int pair = 0; pair < n/2; ++pair) {
        const int i = from+pair;
        const auto values = traces(line,i,0.25);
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
    const auto line=view();
    for (int k = 0; k < n; ++k) {
        const int i = layout_.offset.at(children[2*k/n]->active_index) + (2*k)%n;
        const int j=g.GetIndex(g.Is()+k);
        Fractions x;
        const auto [u,enuc,Q]=average_pair(line,i,x);
        (void)material_.recover(u,x,Q);
        if (!std::isfinite(enuc)) throw std::domain_error("Non-finite ENUC after SRHD restriction.");
        if (mix_) x.store(output,j);
        if (heat_) restore_heat(parent.id,k,Q);
        output.store(j,u);
        output.set_enuc(j,enuc);
    }
    ++trial_.coarsened;
}

bool Step::regrid(amr::AMRControl& mesh, Role slot, const Observer& observer, const Inspection& inspect)
{
    gather(mesh,field(slot));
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
    // layout_.blocks still points to the old pool slots. Rotate only that set:
    // newly allocated leaves already hold their migrated accepted interiors.
    if (slot == Role::Trial) commit();
    tx.PublishNoexcept();
    tx.ReleaseRetiredNoexcept();
    ++trial_.regrids;
    return true;
}

} // namespace arch::srhd

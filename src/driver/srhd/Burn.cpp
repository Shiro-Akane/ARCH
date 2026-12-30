/** Host binding for the two closed half-reactions surrounding one fluid step. */
#include "driver/srhd/Step.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace arch::srhd {

void Step::burn(amr::AMRControl& mesh,double dt,bool first,const Inspection& inspect)
{
    const auto cfg = make_burn_config_view(cfg_.physics.burn);
    for (int id : mesh.tree->GetActiveBlocks()) {
        auto& block = mesh.pool->GetBlock(id);
        const auto& g = block.grid;
        const auto input = model_.read(first ? block.fluid_state : block.state_scratch,g.GetTotalSize());
        const auto output = model_.write(block.state_scratch,g.GetTotalSize());
        for (int k=g.Is(); k<g.Ie(); ++k) {
            const int i = g.GetIndex(k);
            const auto u = input.load(i);
            const auto x = Fractions::load(input,i);
            const auto source = first ? &amr::Block::fluid_state : &amr::Block::state_scratch;
            const double Q = heat_ ? heat_->blocks.at(id).at(source,k-g.Is()) : 0;
            const auto result = material_.reaction(u,x,0.5*dt,cfg,mix_->work,Q);
            if (!result) {
                std::ostringstream message;
                message << "SRHD reaction failed on block " << id << ", cell " << k-g.Is()
                        << " after " << result.attempted << " trials ("
                        << (result.status==BurnOdeStatus::MaxSubsteps ? "ode_max_substeps exhausted"
                            : result.status==BurnOdeStatus::EosFailure ? "EOS recovery failed"
                            : "implicit step stalled")
                        << "). Review dt_max, smallt, EOS bounds and ODE tolerances.";
                throw std::domain_error(message.str());
            }
            if (cfg_.physics.burn.burn_macro_rollback && result.dt_limit < 0.5*dt)
                throw std::domain_error("SRHD reaction exceeded enucDtFactor. Reduce dt_max.");
            if (!result.composition.valid() || !std::isfinite(result.release))
                throw std::domain_error("SRHD reaction returned invalid composition or energy.");
            // ENUC is a diagnostic per fixed baryon mass per coordinate second.
            // Store the first integrated half temporarily, never a source to tau.
            const double diagnostic = first ? result.release : (input.enuc(i)+result.release)/dt;
            if (!std::isfinite(diagnostic)) throw std::domain_error("Nonfinite SRHD ENUC.");
            (void)material_.recover(u,result.composition,result.Q);
            if (heat_) heat_->blocks.at(id).at(&amr::Block::state_scratch,k-g.Is())=result.Q;
            output.store(i,u);
            output.set_enuc(i,diagnostic);
            result.composition.store(output,i);
            ++trial_.reaction_calls;
            trial_.skipped += result.status == BurnOdeStatus::ActivationSkipped;
            trial_.substeps += result.accepted;
            trial_.rejected_substeps += result.rejected;
            trial_.iterations += result.iterations;
            trial_.peak_release = std::max(trial_.peak_release,std::abs(result.release));
            trial_.max_residual = std::max(trial_.max_residual,result.residual);
            trial_.dt_burn = std::min(trial_.dt_burn,result.dt_limit);
        }
    }
    if (inspect) inspect(Checkpoint::Reaction);
}

} // namespace arch::srhd

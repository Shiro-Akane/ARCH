/** Stage launches and completion on a single non-blocking stream. The only
 * host-visible result of a normal attempt is a compact feedback record.
 */
#include "cuda/srhd/DeviceStep.h"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace arch::srhd {

std::unique_ptr<Executor> make_device_executor(const SimConfig& cfg, const Material& material,
                                               SrState model, int ordinal)
{
    return std::make_unique<device::DeviceStep>(cfg,material,model,ordinal);
}

namespace device {

DeviceStep::DeviceStep(const SimConfig& cfg, const Material& material, SrState model, int ordinal)
    : Executor(cfg,material,model),session_(ordinal) {}

DeviceStep::~DeviceStep()
{
    session_.drain();
    if (helm_) helm_->mark_stream_quiesced();
}

Shape DeviceStep::shape(const Topology& topology) const
{
    return {static_cast<int>(topology.layout.blocks.size())*n,material_.helm!=nullptr,
            material_.conducting()};
}

Context DeviceStep::context(const Topology& topology) const
{
    return {workspace_.view(shape(topology),options_),material_,table_.get(),
            feedback_.get(),topology.widths.get(),n};
}

Buffer<double>& DeviceStep::fields(Role role)
{
    return role==Role::Accepted ? current_ : role==Role::Trial ? trial_fields_ : next_;
}

Input DeviceStep::input(Role role)
{
    return shape(active_).read(model_,fields(role).get());
}

Output DeviceStep::output(Role role)
{
    return shape(active_).write(model_,fields(role).get());
}

void DeviceStep::reset(const Statistics& previous)
{
    opening_={};
    opening_.stats=previous;
    latest_=opening_;
    session_.send(feedback_,&opening_,1);
    checked_=false;
}

void DeviceStep::check()
{
    if (checked_) return;
    session_.receive(&latest_,feedback_,1);
    session_.complete();
    if (!latest_.fault) {
        checked_=true;
        return;
    }

    std::ostringstream error;
    error << "SRHD CUDA failure at line index " << latest_.index << ". ";
    switch (static_cast<Fault>(latest_.fault)) {
    case Fault::Recovery:
        error << "Primitive recovery failed (" << failure_reason(latest_.reason)
              << ") after " << latest_.attempts << " iterations. Residual=" << latest_.residual
              << ". Check the EOS, physical bounds and time step.";
        break;
    case Fault::Burn:
        error << "Reaction failed after " << latest_.attempts << " trials ("
              << (latest_.reaction==BurnOdeStatus::MaxSubsteps ? "ode_max_substeps exhausted"
                  : latest_.reaction==BurnOdeStatus::EosFailure ? "EOS recovery failed"
                  : "implicit step stalled") << "). Check dt_max, ODE tolerances and EOS bounds.";
        break;
    case Fault::Release:
        error << "Invalid composition, ENUC or burn time limit. Review enucDtFactor and dt_max.";
        break;
    case Fault::Thermal:
        error << "Invalid heat transport or step exceeds diff_cfl. Check conductivity, "
                 "sr_heat_relaxation_time and dt_max.";
        break;
    case Fault::Composition:
        error << "Invalid conservative species update. Reduce cfl.";
        break;
    case Fault::TimeStep:
        error << "Invalid time step. Review wave speeds, heat relaxation and cell width.";
        break;
    case Fault::Indicator:
        error << "Invalid refinement indicator. Review refine_var and the field values.";
        break;
    case Fault::Input:
        error << "Non-finite ENUC or invalid mass fractions. Review the input state.";
        break;
    default: throw std::runtime_error("Unknown SRHD CUDA status.");
    }
    throw std::domain_error(error.str());
}

void DeviceStep::require_owner(const amr::AMRControl& mesh) const
{
    if (!owner_) throw std::logic_error("SRHD CUDA state has not been imported.");
    if (owner_!=&mesh)
        throw std::logic_error("Use the mesh that owns this SRHD CUDA state.");
}

double DeviceStep::estimate(amr::AMRControl& mesh, double cfl)
{
    require_owner(mesh);
    reset({});
    auto ctx=context(active_);
    session_.traffic.kernels+=device::gather(ctx,input(Role::Accepted),!material_.helm,session_.stream());
    session_.traffic.kernels+=device::courant(ctx,cfl,session_.stream());
    check();
    return latest_.dt;
}

void DeviceStep::begin(amr::AMRControl& mesh)
{
    require_owner(mesh);
    const auto size=shape(active_).size();
    session_.traffic.reserve(trial_fields_,size);
    session_.traffic.reserve(next_,size);
    reset(trial_);
}

void DeviceStep::burn(amr::AMRControl&, double dt, bool first, const Inspection& inspect)
{
    const auto& cfg=cfg_.physics.burn;
    const int workers=std::min(shape(active_).cells,static_cast<int>(workspace_.burn.size()));
    checked_=false;
    session_.traffic.kernels+=device::burn(context(active_),input(first ? Role::Accepted : Role::Trial),
        output(Role::Trial),make_burn_config_view(cfg),cfg.burn_macro_rollback,dt,first,
        workspace_.burn.get(),workers,session_.stream());
    if (inspect) {
        check();
        inspect(Checkpoint::Reaction);
    }
}

void DeviceStep::stage(amr::AMRControl&, Stage lane, double dt, const Inspection& inspect)
{
    const auto [current, dest, weight, gathered] = lane;
    const auto ctx=context(active_);
    checked_=false;
    if (!gathered)
        session_.traffic.kernels+=device::gather(ctx,input(current),true,session_.stream());
    session_.traffic.kernels+=device::stage(ctx,input(material_.helm ? Role::Trial : Role::Accepted),
                                            output(dest),dt,weight,session_.stream());
    if (inspect) {
        const auto previous=latest_.stats.interfaces;
        check();
        if (latest_.stats.interfaces>previous) inspect(Checkpoint::Interface);
        if (material_.conducting()) inspect(Checkpoint::Heat);
    }
}

void DeviceStep::commit()
{
    check();
    trial_=latest_.stats;
    std::swap(current_,trial_fields_);
    snapshot_valid_=false;
}

void DeviceStep::report() const
{
    const auto& t=session_.traffic;
    std::cout << "[SRHD CUDA] imports=" << t.imports << " exports=" << t.exports
              << " migrations=" << t.transfers << " launches=" << t.kernels
              << " syncs=" << t.fences << " h2d=" << t.upload << " d2h=" << t.download
              << " pool_allocations=" << t.allocations << " pool_replacements=" << t.replacements
              << " pool_live=" << t.allocations-t.replacements << " pool_bytes=" << t.bytes
              << " pool_peak_bytes=" << t.peak << " burn_workspaces=" << workspace_.burn.size()
              << "\n";
    const auto print=[](const char* name,KernelInfo info) {
        std::cout << "[SRHD CUDA] kernel=" << name << " registers=" << info.registers
                  << " local_bytes=" << info.local_bytes << " active_warps=" << info.active_warps
                  << " max_warps=" << info.max_warps << "\n";
    };
    print("update",stage_info());
    if (material_.helm) print("reaction",burn_info());
}

} // namespace device
} // namespace arch::srhd

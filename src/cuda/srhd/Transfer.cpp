/** Explicit transfer boundary. Host AMR data is stale during device
 * evolution and becomes readable only after export_state completes.
 */
#include "cuda/srhd/DeviceStep.h"

#include <cmath>
#include <stdexcept>

namespace arch::srhd::device {

void DeviceStep::prepare(Topology& topology)
{
    const auto size=shape(topology);
    (void)size.fluid_size();
    const auto blocks=topology.layout.blocks.size();
    auto& t=session_.traffic;
    workspace_.reserve(size,t);
    t.reserve(topology.widths,blocks);
    t.reserve(topology.levels,blocks);
    t.reserve(tags_,blocks);
    topology.dx.resize(blocks);
    topology.level.resize(blocks);
    for (std::size_t i=0; i<blocks; ++i) {
        const int level=topology.layout.blocks[i]->level;
        topology.dx[i]=std::ldexp(root_dx_,-level);
        topology.level[i]=level;
    }
    session_.send(topology.widths,topology.dx.data(),blocks);
    session_.send(topology.levels,topology.level.data(),blocks);
}

void DeviceStep::restore_heat(int id, int k, double Q)
{
    if (owner_ || !material_.conducting() || k<0 || k>=n || !std::isfinite(Q))
        throw std::invalid_argument("Invalid SRHD CUDA heat restore.");
    snapshot_heat_[id][k]=Q;
}

double DeviceStep::accepted_heat(int id, int k) const
{
    if (!owner_ || !snapshot_valid_ || !material_.conducting() || k<0 || k>=n)
        throw std::logic_error("Export a complete SRHD CUDA state before reading heat.");
    return snapshot_heat_.at(id)[k];
}

void DeviceStep::import_state(amr::AMRControl& mesh)
{
    if (owner_) throw std::logic_error("SRHD CUDA state is already bound.");
    active_.layout.gather(mesh,cfg_);
    const auto size=shape(active_);
    staging_.resize(size.size());
    auto packed=size.write(model_,staging_.data());
    int i=0;
    for (const auto* block : active_.layout.blocks) {
        active_.uid.emplace(block->id,active_.identity.issue_uid());
        const auto& g=block->grid;
        const auto input=model_.read(block->fluid_state,g.GetTotalSize());
        for (int k=0; k<n; ++k,++i) {
            const int at=g.GetIndex(g.Is()+k);
            packed.fluid.store(i,input.load(at));
            packed.fluid.set_enuc(i,input.enuc(at));
            if (size.matter) Fractions::load(input,at).store(packed.fluid,i);
            if (size.heat) packed.heat[i]=snapshot_heat_.empty() ? 0 : snapshot_heat_.at(block->id)[k];
        }
    }
    auto& t=session_.traffic;
    if (size.matter) {
        helm_=std::make_unique<cuda::HelmEosDeviceOwner>(*material_.helm,session_.stream());
        t.reserve(table_,1);
        const auto view=helm_->view();
        session_.send(table_,&view,1);
        session_.complete();
    }
    if (cfg_.amr.lrefinemax) {
        const auto fields=amr::indicator::make_selection(cfg_.amr,1,mesh.tree->RefinementSpecies(),
            GridMetrics::geometry_kind(mesh.tree->GetRootGrid()),true);
        if (!fields.empty()) {
            t.reserve(selection_,fields.size());
            session_.send(selection_,fields.data(),fields.size());
            session_.complete();
        }
    }
    prepare(active_);
    t.reserve(current_,size.size());
    t.reserve(feedback_,1);
    session_.send(current_,staging_.data(),size.size());
    reset({});
    t.kernels+=device::gather(context(active_),input(Role::Accepted),true,session_.stream());
    check();
    snapshot_heat_.clear();
    std::vector<double>().swap(staging_);
    ++t.imports;
    owner_=&mesh;
}

void DeviceStep::export_state(amr::AMRControl& mesh)
{
    require_owner(mesh);
    const auto& ids=mesh.tree->GetActiveBlocks();
    const auto& layout=active_.layout;
    if (ids.size()!=layout.blocks.size())
        throw std::logic_error("No matching SRHD CUDA state for export.");
    // Refinement and coarsening can preserve the leaf count. Match every
    // active slot to the accepted block before any download or host write.
    for (std::size_t slot=0; slot<ids.size(); ++slot) {
        const auto row=(layout.offset[slot]-1)/n;
        if (&mesh.pool->GetBlock(ids[slot])!=layout.blocks[row])
            throw std::logic_error("Export requires the accepted SRHD CUDA mesh and block order.");
    }
    const auto size=shape(active_);
    staging_.resize(size.size());
    session_.receive(staging_.data(),current_,size.size());
    session_.complete();
    const auto packed=size.read(model_,staging_.data());
    int i=0;
    snapshot_heat_.clear();
    for (auto* block : active_.layout.blocks) {
        const auto& g=block->grid;
        auto dest=model_.write(block->fluid_state,g.GetTotalSize());
        for (int k=0; k<n; ++k,++i) {
            const int at=g.GetIndex(g.Is()+k);
            dest.store(at,packed.fluid.load(i));
            dest.set_enuc(at,packed.fluid.enuc(i));
            if (size.matter) Fractions::load(packed.fluid,i).store(dest,at);
            if (size.heat) snapshot_heat_[block->id][k]=packed.heat[i];
        }
    }
    std::vector<double>().swap(staging_);
    snapshot_valid_=true;
    ++session_.traffic.exports;
}

} // namespace arch::srhd::device

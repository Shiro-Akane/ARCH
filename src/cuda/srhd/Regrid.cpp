/** Lower the same checked AMR plans as the host executor. The proposal
 * has its own block identities and slot. No Host fluid data participates.
 */
#include "cuda/srhd/DeviceStep.h"

#include <algorithm>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace arch::srhd::device {

void DeviceStep::mark(Role role)
{
    const auto& cfg=cfg_.amr;
    const Refinement policy{selection_.get(),static_cast<int>(selection_.size()),cfg.lrefinemin,
                            cfg.lrefinemax,cfg.refine_threshold,cfg.derefine_threshold};
    const auto ctx=context(active_);
    auto& blocks=active_.layout.blocks;
    flags_.resize(blocks.size());
    checked_=false;
    session_.traffic.kernels+=device::gather(ctx,input(role),true,session_.stream());
    session_.traffic.kernels+=device::tag(ctx,policy,active_.levels.get(),tags_.get(),session_.stream());
    session_.receive(flags_.data(),tags_,flags_.size());
    check();
    for (std::size_t k=0; k<blocks.size(); ++k) blocks[k]->refine_flag=flags_[k];
}

namespace {

std::vector<amr::BlockHandle> handles(const Topology& topology, std::span<const int> ids)
{
    std::vector<amr::BlockHandle> result;
    result.reserve(ids.size());
    for (int id : ids) result.push_back(topology.identity.bind(topology.uid.at(id)));
    return result;
}

std::map<amr::BlockHandle,int> lower(const Topology& topology)
{
    std::map<amr::BlockHandle,int> result;
    int row=0;
    for (const auto* block : topology.layout.blocks) {
        const auto handle=topology.identity.bind(topology.uid.at(block->id));
        if (!result.emplace(handle,row++).second)
            throw std::logic_error("Repeated block handle in SRHD CUDA migration.");
    }
    return result;
}

void plan_sources(const Topology& active, const Topology& pending,
                  const amr::RegridExecutionPlan& plan, std::vector<Source>& recipe)
{
    constexpr int n=amr::BLOCK_NX;
    static_assert(n%2==0);
    const auto old=lower(active), next=lower(pending);
    recipe.assign(next.size(),{0,Transfer::Copy});
    const auto set=[&](amr::BlockHandle h, Source source) {
        auto& slot=recipe.at(next.at(h));
        if (slot.first) throw std::logic_error("Duplicate SRHD CUDA migration destination.");
        slot=source;
    };
    const auto first=[&](amr::BlockHandle h) { return 1+n*old.at(h); };
    for (const auto& [h,index] : next) {
        const auto previous=active.identity.bind(h.uid);
        if (old.contains(previous)) set(h,{first(previous),Transfer::Copy});
    }
    for (const auto& group : plan.prolongations)
        set(group.destination.handle,
            {first(group.source.handle)+group.child_index*(n/2),Transfer::Prolong});
    for (const auto& group : plan.restrictions) {
        const int a=first(group.children[0].handle);
        if (first(group.children[1].handle)!=a+n)
            throw std::logic_error("SRHD CUDA restriction requires adjacent ordered siblings.");
        set(group.destination.handle,{a,Transfer::Restrict});
    }
    for (const auto& source : recipe)
        if (!source.first) throw std::logic_error("Missing SRHD CUDA migration source.");
}

// Moving an entire topology can allocate a map sentinel on MSVC. Swap the
// members in place. The binding must cover every field if Topology grows.
auto topology_fields(Topology& topology) noexcept
{
    auto& [layout,uid,identity,widths,levels,dx,level]=topology;
    return std::tie(layout,uid,identity,widths,levels,dx,level);
}

} // namespace

bool DeviceStep::regrid(amr::AMRControl& mesh, Role role, const Observer& observer, const Inspection& inspect)
{
    auto tx=mesh.tree->PrepareRegrid(cfg_,observer,{},[&] { mark(role); });
    if (!tx.topology_changed()) {
        tx.PublishNoChangeNoexcept();
        return false;
    }
    // Issue identities on a private copy. Aborting the proposal rolls
    // back even a reused pool index or a failure after activation.
    pending_.uid.clear();
    pending_.identity=active_.identity;
    const auto epoch=pending_.identity.commit_topology();
    for (int id : tx.proposed_active_blocks()) {
        const auto keep=active_.uid.find(id);
        pending_.uid.emplace(id,keep==active_.uid.end() ? pending_.identity.issue_uid() : keep->second);
    }
    const auto from=handles(active_,mesh.tree->GetActiveBlocks());
    const auto to=handles(pending_,tx.proposed_active_blocks());
    tx.BuildMigrationPlans(from,to,{epoch.value,active_.identity.current_epoch(),epoch});
    const auto plan=amr::compile_regrid_execution_plan(tx.prolongation_plan(),tx.restriction_plan(),
                                                      material_.helm ? Fractions::count : 0);
    tx.ActivateForDeviceMigration();
    if (inspect) inspect(Checkpoint::Activated);
    pending_.layout.gather(mesh,cfg_);
    plan_sources(active_,pending_,plan,recipe_);
    const auto target=shape(pending_);
    auto& t=session_.traffic;
    t.reserve(sources_,recipe_.size());
    t.reserve(next_,target.size());
    session_.send(sources_,recipe_.data(),recipe_.size());
    checked_=false;
    t.kernels+=device::migrate(context(active_),sources_.get(),static_cast<int>(to.size()),
                                target.write(model_,next_.get()),session_.stream());
    check();

    // Old stencils may now be released. Rebuild all neighbors and recover
    // every migrated cell before making the new epoch externally visible.
    prepare(pending_);
    checked_=false;
    t.kernels+=device::gather(context(pending_),target.read(model_,next_.get()),true,session_.stream());
    check();
    if (inspect) inspect(Checkpoint::Migration);
    trial_=latest_.stats;
    ++trial_.regrids;
    trial_.refined+=static_cast<long long>(plan.prolongations.size()/2);
    trial_.coarsened+=static_cast<long long>(plan.restrictions.size());
    tx.CompleteDeviceMigration();
    auto active=topology_fields(active_);
    auto pending=topology_fields(pending_);
    static_assert(noexcept(active.swap(pending)));
    static_assert(noexcept(std::swap(current_,next_)));
    std::swap(current_,next_);
    active.swap(pending);
    snapshot_valid_=false;
    ++t.transfers;
    tx.PublishNoexcept();
    tx.ReleaseRetiredNoexcept();
    return true;
}

} // namespace arch::srhd::device

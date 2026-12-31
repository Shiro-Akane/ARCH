/** One physical ordering and one acceptance point for Host and Device. */
#include "driver/srhd/Executor.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace arch::srhd {

Executor::Executor(const SimConfig& cfg, const Material& material, SrState model)
    : cfg_(cfg), material_(material), model_(model),
      options_{dispatch::parse_boundary(cfg.grid.x1l_boundary_type).value,
               dispatch::parse_boundary(cfg.grid.x1r_boundary_type).value,
               dispatch::parse_limiter_id(cfg.numerics.limiter).value,
               dispatch::parse_reconstruction_id(cfg.numerics.reconstruction).value
                   == dispatch::ReconstructionId::Muscl,
               cfg.physics.diffusion.diff_cfl},
      root_dx_((cfg.grid.x1_max-cfg.grid.x1_min)/cfg.grid.nblockx1/n),
      reacting_(cfg.physics.burn.use_burn)
{
    if (reacting_ != (material.helm != nullptr))
        throw std::invalid_argument(
            "The SRHD material and use_burn disagree. Use eos_type=helmholtz with network_name=aprox13 "
            "for burning, or eos_type=ideal with use_burn=false for inert gas.");
    if (cfg.physics.diffusion.use_diffusion != material.conducting())
        throw std::invalid_argument("The SRHD material and use_diffusion disagree. Rebuild the material after changing diffusion.");
    if (model_.species_count() != (material.helm ? Fractions::count : 0))
        throw std::invalid_argument("SRHD state has the wrong species count. Expect 13 for aprox13 or zero for ideal gas.");
    if (cfg.grid.dim != 1 || !(root_dx_ > 0) || !std::isfinite(root_dx_))
        throw std::invalid_argument("Invalid SRHD line geometry.");
    if (cfg.amr.lrefinemax && cfg.amr.regrid_interval < 1)
        throw std::invalid_argument("Set regrid_interval to a positive step count for SRHD AMR.");
    if (options_.linear && !dispatch::parse_limiter_id(cfg.numerics.limiter).ok)
        throw std::invalid_argument("Select an available MUSCL limiter for SRHD.");
}

void Layout::gather(amr::AMRControl& mesh, const SimConfig& cfg)
{
    const auto& ids=mesh.tree->GetActiveBlocks();
    if (ids.empty() || ids.size()>static_cast<std::size_t>((std::numeric_limits<int>::max()-2)/amr::BLOCK_NX))
        throw std::length_error("Invalid number of cells in the SRHD line.");
    blocks.clear();
    for (int id : ids) blocks.push_back(&mesh.pool->GetBlock(id));
    const auto coordinate=[&](const amr::Block* b) {
        return std::uint64_t(b->logical_x1) << (cfg.amr.lrefinemax-b->level);
    };
    std::sort(blocks.begin(),blocks.end(),[&](auto a,auto b) { return coordinate(a)<coordinate(b); });
    offset.resize(ids.size());
    std::uint64_t expected=0;
    int j=1;
    for (const auto* block : blocks) {
        if (coordinate(block)!=expected)
            throw std::logic_error("SRHD leaf partition has a gap or overlap.");
        expected+=std::uint64_t{1} << (cfg.amr.lrefinemax-block->level);
        offset.at(block->active_index)=j;
        j+=amr::BLOCK_NX;
    }
    if (expected!=(std::uint64_t(cfg.grid.nblockx1) << cfg.amr.lrefinemax))
        throw std::logic_error("SRHD leaf partition does not span the configured domain.");
}

double Executor::courant(amr::AMRControl& mesh, double cfl)
{
    gathered_ = nullptr;
    const double dt = estimate(mesh, cfl);
    // A first half reaction would invalidate the gathered primitives.
    if (!reacting_) gathered_ = &mesh;
    return dt;
}

bool Executor::initial_pass(amr::AMRControl& mesh, const Observer& observer, const Inspection& inspect)
{
    gathered_ = nullptr;
    trial_=accepted_;
    begin(mesh);
    const bool changed=regrid(mesh,Role::Accepted,observer,inspect);
    accepted_=trial_;
    return changed;
}

void Executor::advance(amr::AMRControl& mesh, double dt, bool adapt, const Inspection& inspect)
{
    const bool gathered = std::exchange(gathered_, nullptr) == &mesh;
    if (!(dt>0) || !std::isfinite(dt))
        throw std::invalid_argument("An SRHD step requires a positive finite time interval.");
    trial_=accepted_;
    trial_.dt_burn=1.e99;
    begin(mesh);
    const Role opening = reacting_ ? Role::Trial : Role::Accepted;
    if (reacting_) burn(mesh,dt,true,inspect);
    stage(mesh, {opening, opening, Role::Next, gathered, 1.0}, dt, inspect);
    stage(mesh, {opening, Role::Next, Role::Trial, false, 0.5}, dt, inspect);
    if (reacting_) burn(mesh,dt,false,inspect);
    // A topology-changing transaction has its own checked commit.
    if (!adapt || !regrid(mesh,Role::Trial,{},inspect)) commit();
    accepted_=trial_;
}

} // namespace arch::srhd

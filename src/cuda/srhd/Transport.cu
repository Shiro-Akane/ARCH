/** Traversal of a resident SRHD line. Numerical operators, including the
 * reconstruction fallback, are the same ones called by the host executor.
 */
#include "cuda/srhd/Control.cuh"
#include "physics/eos/HelmEos.h"
#include "numerics/srhd/LineReconstruction.h"
#include "numerics/srhd/LineTransfer.h"
#include "numerics/srhd/LineUpdate.h"
#include "numerics/srhd/Medium.h"

namespace arch::srhd::device {
namespace {
constexpr int threads=128;

__device__ inline Medium<HelmEosView> medium(const Context& ctx)
{
    return {ctx.parameters,ctx.table};
}

__device__ inline void accumulate(Slope slope, Statistics& stats)
{
    if (slope==Slope::Limited) count(stats.limited);
    if (slope==Slope::Constant) count(stats.constant);
}

__global__ void gather_cells(Context ctx, Input input, bool ghosts)
{
    const int k=blockIdx.x*blockDim.x+threadIdx.x;
    const auto& line=ctx.line;
    if (k>=line.count || stopped(ctx.feedback)) return;
    const int i=k+1;
    auto& cell=line.cells[i];
    cell.dx=ctx.widths[k/ctx.block_size];
    cell.enuc=input.fluid.enuc(k);
    cell.center.u=input.fluid.load(k);
    const auto x=line.mix.cells ? Fractions::load(input.fluid,k) : Fractions{};
    const double Q=input.heat ? input.heat[k] : 0;
    if (!math::isfinite(cell.enuc) || (line.mix.cells && !x.valid()))
        return reject(ctx.feedback,Fault::Input,k);
    const auto m=medium(ctx);
    auto* heat=line.heat.cells ? &line.heat.cells[i] : nullptr;
    const auto recovered=m.try_recover(cell.center.u,x,Q,heat);
    if (!recovered) return reject(ctx.feedback,Fault::Recovery,k,recovered);
    cell.center.v=recovered.point;
    if (line.mix.cells) line.mix.cells[i]=x;
    if (heat) maximum(ctx.feedback->fastest,signal(heat->point.speeds));
    // Only the source thread writes its ghost, after filling the interior.
    // The following kernel sees both from the same stream.
    if (ghosts) {
        if (i==line.ghost_source(false)) line.fill_ghost(false);
        if (i==line.ghost_source(true)) line.fill_ghost(true);
    }
}

__global__ void time_step(Context ctx, double cfl)
{
    const int i=blockIdx.x*blockDim.x+threadIdx.x+1;
    if (i>ctx.line.count || stopped(ctx.feedback)) return;
    const auto dt=ctx.line.time_limit(i,cfl,ctx.feedback->fastest);
    if (!(dt>0) || !math::isfinite(dt)) return reject(ctx.feedback,Fault::TimeStep,i-1);
    minimum(ctx.feedback->dt,dt);
}

__global__ void traces(Context ctx)
{
    const int i=blockIdx.x*blockDim.x+threadIdx.x+1;
    if (i>ctx.line.count || stopped(ctx.feedback)) return;
    Slope slope;
    ctx.line.edges[i]=reconstruct(ctx.line,i,0.5,medium(ctx),slope);
    accumulate(slope,ctx.feedback->stats);
}

__global__ void interfaces(Context ctx)
{
    const int f=blockIdx.x*blockDim.x+threadIdx.x;
    const auto& line=ctx.line;
    if (f>=interface_count(line) || stopped(ctx.feedback)) return;
    const double flow=solve_face(line,f);
    auto& stats=ctx.feedback->stats;
    if (f==0) {
        stats.faces+=interface_count(line);
        if (line.heat.cells) {
            ++stats.heat_stages;
            stats.heat_points+=line.count;
        }
    }
    if (line.cells[f].dx!=line.cells[f+1].dx) {
        count(stats.interfaces);
        if (line.heat.cells) count(stats.heat_interfaces);
    }
    if (line.heat.cells) {
        if (!math::isfinite(flow)) return reject(ctx.feedback,Fault::Thermal,f);
        maximum(stats.max_face_flux,std::abs(flow));
    }
}

__global__ void update(Context ctx, Input start, Output dest, double dt, double weight)
{
    const int k=blockIdx.x*blockDim.x+threadIdx.x;
    const auto& line=ctx.line;
    if (k>=line.count || stopped(ctx.feedback)) return;
    const int i=k+1;
    // Stage two may alias start and dest. Read this cell before any write.
    // Neighbor values always come from the immutable gathered stage.
    const double enuc=start.fluid.enuc(k);
    const auto u=advance_cell(line,i,start.fluid.load(k),dt,weight);
    Fractions x;
    if (line.mix.cells) {
        x=advance_composition(line,i,Fractions::load(start.fluid,k),u.D,dt,weight);
        if (!x.valid()) return reject(ctx.feedback,Fault::Composition,k);
    }
    double Q=0;
    if (line.heat.cells) {
        const auto change=thermal_change(line,i,start.heat[k],dt,weight);
        Q=change.Q;
        if (!math::isfinite(Q*c)) return reject(ctx.feedback,Fault::Thermal,k);
        auto& stats=ctx.feedback->stats;
        const double coefficient=line.heat.cells[i].coefficients.conductivity;
        minimum(stats.min_conductivity,coefficient);
        maximum(stats.conductivity,coefficient);
        maximum(stats.max_heat_flux,std::abs(Q*c));
        maximum(stats.max_heat_speed,change.speed);
        maximum(stats.max_relaxation_cfl,change.courant);
    }
    const auto state=medium(ctx).try_recover(u,x,Q);
    if (!state) return reject(ctx.feedback,Fault::Recovery,k,state);
    dest.fluid.store(k,u);
    dest.fluid.set_enuc(k,enuc);
    if (line.mix.cells) x.store(dest.fluid,k);
    if (dest.heat) dest.heat[k]=Q;
}

__global__ void indicators(Context ctx, Refinement policy, const int* levels, int* flags)
{
    const int block=blockIdx.x*blockDim.x+threadIdx.x;
    if (block>=ctx.line.count/ctx.block_size || stopped(ctx.feedback)) return;
    double error=0;
    for (int k=0; k<ctx.block_size; ++k) {
        const int i=block*ctx.block_size+k+1;
        for (int j=0; j<policy.size; ++j) {
            const double value=indication(ctx.line,i,policy.fields[j]);
            if (!math::isfinite(value)) return reject(ctx.feedback,Fault::Indicator,i-1);
            error=std::fmax(error,value);
        }
    }
    flags[block]=level_flag(error,levels[block],policy.min_level,policy.max_level,
                            policy.refine,policy.derefine);
}

__global__ void migration(Context ctx, const Source* sources, int size, Output dest)
{
    const int k=blockIdx.x*blockDim.x+threadIdx.x;
    if (k>=size || stopped(ctx.feedback)) return;
    const auto& line=ctx.line;
    const auto source=sources[k/ctx.block_size];
    const int j=k%ctx.block_size;
    if (source.action==Transfer::Prolong) {
        if (j%2) return;
        // One writer per parent cell computes both children and owns both
        // composition/heat traces. Distinct children never share a writer.
        const int i=source.first+j/2;
        Slope slope;
        const auto pair=reconstruct(line,i,0.25,medium(ctx),slope);
        accumulate(slope,ctx.feedback->stats);
        dest.fluid.store(k,pair.lower.u);
        dest.fluid.store(k+1,pair.upper.u);
        dest.fluid.set_enuc(k,line.cells[i].enuc);
        dest.fluid.set_enuc(k+1,line.cells[i].enuc);
        if (line.mix.cells) {
            line.mix.lower[i].store(dest.fluid,k);
            line.mix.upper[i].store(dest.fluid,k+1);
        }
        if (dest.heat) {
            dest.heat[k]=line.heat.cells[i].lower;
            dest.heat[k+1]=line.heat.cells[i].upper;
        }
    } else if (source.action==Transfer::Restrict) {
        Fractions x;
        const auto fields=average_pair(line,source.first+2*j,x);
        dest.fluid.store(k,fields.u);
        dest.fluid.set_enuc(k,fields.enuc);
        if (line.mix.cells) x.store(dest.fluid,k);
        if (dest.heat) dest.heat[k]=fields.Q;
    } else {
        const int i=source.first+j;
        dest.fluid.store(k,line.cells[i].center.u);
        dest.fluid.set_enuc(k,line.cells[i].enuc);
        if (line.mix.cells) line.mix.cells[i].store(dest.fluid,k);
        if (dest.heat) dest.heat[k]=line.heat.cells[i].Q;
    }
    // The new mesh gets its own full gather and ghost validation before
    // CompleteDeviceMigration. The old accepted storage is still untouched.
}

} // namespace

int gather(Context ctx, Input input, bool ghosts, Stream stream)
{
    gather_cells<<<grid(ctx.line.count,threads),threads,0,stream>>>(ctx,input,ghosts);
    cuda::check_cuda(cudaGetLastError(),"SRHD primitive gather");
    return 1;
}

int courant(Context ctx, double cfl, Stream stream)
{
    time_step<<<grid(ctx.line.count,threads),threads,0,stream>>>(ctx,cfl);
    cuda::check_cuda(cudaGetLastError(),"SRHD time step");
    return 1;
}

int stage(Context ctx, Input start, Output dest, double dt, double weight, Stream stream)
{
    const int blocks=grid(ctx.line.count,threads);
    traces<<<blocks,threads,0,stream>>>(ctx);
    cuda::check_cuda(cudaGetLastError(),"SRHD reconstruction");
    interfaces<<<grid(interface_count(ctx.line),threads),threads,0,stream>>>(ctx);
    cuda::check_cuda(cudaGetLastError(),"SRHD interfaces");
    update<<<blocks,threads,0,stream>>>(ctx,start,dest,dt,weight);
    cuda::check_cuda(cudaGetLastError(),"SRHD stage update");
    return 3;
}

int tag(Context ctx, Refinement policy, const int* levels, int* flags, Stream stream)
{
    indicators<<<grid(ctx.line.count/ctx.block_size,threads),threads,0,stream>>>(ctx,policy,levels,flags);
    cuda::check_cuda(cudaGetLastError(),"SRHD mesh indicators");
    return 1;
}

int migrate(Context ctx, const Source* sources, int blocks, Output dest, Stream stream)
{
    const int size=blocks*ctx.block_size;
    migration<<<grid(size,threads),threads,0,stream>>>(ctx,sources,size,dest);
    cuda::check_cuda(cudaGetLastError(),"SRHD mesh migration");
    return 1;
}

KernelInfo stage_info() { return resources(update,threads); }

} // namespace arch::srhd::device

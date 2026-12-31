/** An independent dense workspace per active lane. For long lines the
 * grid-stride loop reuses it, so storage is bounded by the executor.
 */
#include "cuda/srhd/Control.cuh"
#include "physics/eos/HelmEos.h"
#include "numerics/srhd/ReactionStep.h"

namespace arch::srhd::device {
namespace {

constexpr int threads=64;

__global__ void reactions(Context ctx, Input src, Output dest, BurnConfigView config,
                          bool rollback, double dt, bool first, BurnWorkspace* work, int workers)
{
    const int lane=blockIdx.x*blockDim.x+threadIdx.x;
    if (lane>=workers) return;
    const Medium<HelmEosView> m{ctx.parameters,ctx.table};
    for (int k=lane; k<ctx.line.count; k+=workers) {
        if (stopped(ctx.feedback)) return;
        const auto u=src.fluid.load(k);
        const auto x=Fractions::load(src.fluid,k);
        const double q=src.heat ? src.heat[k] : 0;
        const auto result=half_reaction(m,u,x,0.5*dt,config,work[lane],q);
        if (!result) {
            const Recovery fail{{},Failure::eos,result.attempted,result.residual};
            return reject(ctx.feedback,Fault::Burn,k,fail,result.status);
        }
        const double rate=diagnostic_rate(first,first ? 0 : src.fluid.enuc(k),result.release,dt);
        if (!accept_reaction(result,rollback,dt,rate))
            return reject(ctx.feedback,Fault::Release,k);
        const auto recovered=m.try_recover(u,result.composition,result.Q);
        if (!recovered) return reject(ctx.feedback,Fault::Recovery,k,recovered);
        dest.fluid.store(k,u);
        dest.fluid.set_enuc(k,rate);
        result.composition.store(dest.fluid,k);
        if (dest.heat) dest.heat[k]=result.Q;
        auto& stats=ctx.feedback->stats;
        count(stats.reaction_calls);
        count(stats.skipped,result.status==BurnOdeStatus::ActivationSkipped);
        count(stats.substeps,result.accepted);
        count(stats.rejected_substeps,result.rejected);
        count(stats.iterations,result.iterations);
        maximum(stats.peak_release,std::abs(result.release));
        maximum(stats.max_residual,result.residual);
        minimum(stats.dt_burn,result.dt_limit);
    }
}

} // namespace

int burn(Context ctx, Input input, Output output, BurnConfigView config,
         bool rollback, double dt, bool first, BurnWorkspace* work, int workers, Stream stream)
{
    reactions<<<grid(workers,threads),threads,0,stream>>>(ctx,input,output,config,rollback,
                                                         dt,first,work,workers);
    cuda::check_cuda(cudaGetLastError(),"SRHD reaction step");
    return 1;
}

KernelInfo burn_info() { return resources(reactions,threads); }

} // namespace arch::srhd::device

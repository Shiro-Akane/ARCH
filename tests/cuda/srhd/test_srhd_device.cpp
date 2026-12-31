/** Guard the in-place RK corrector and test ownership of the two children
 * of each thermal, reacting cell on the actual device. Exercise short CUDA
 * grids and several full warps without relying on a plot or on a fallback.
 */
#include "cuda/srhd/Pool.h"
#include "cuda/microphysics/eos/owners/helm_eos_device_owner.h"
#include "driver/srhd/Host.h"
#include "numerics/srhd/Reaction.h"
#include "numerics/srhd/LineTransfer.h"
#include "physics/eos/HelmEos.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace arch::srhd;
namespace gpu=arch::srhd::device;

void require(bool ok,const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

constexpr double marker=-2.4242e300;

struct Guarded {
    gpu::Buffer<double> storage;
    std::vector<double> h;
    Guarded(gpu::Session& session, gpu::Shape shape) : h(shape.size()+2,marker)
    {
        session.traffic.reserve(storage,h.size());
    }
    double* data() { return storage.get()+1; }
    void upload(gpu::Session& session) { session.send(storage,h.data(),h.size()); }
    void download(gpu::Session& session)
    {
        session.receive(h.data(),storage,h.size());
        session.complete();
        require(h.front()==marker && h.back()==marker,"SRHD write outside a packed slot");
        require(std::all_of(h.begin()+1,h.end()-1,[](double x) {
                    return std::isfinite(x) && x!=marker;
                }),"missing or invalid packed value");
    }
};

void run(gpu::Session& session,const Material& matter,const HelmEosView* table,int blocks)
{
    constexpr int width=16;
    const gpu::Shape coarse{blocks*width,true,true}, fine{2*blocks*width,true,true};
    constexpr auto sr=arch::dispatch::HydroModelId::Srhd;
    auto model=SrState::bind(sr,sr,Fractions::count);
    Guarded start(session,coarse), separate(session,coarse), children(session,fine);
    auto out=coarse.write(model,start.h.data()+1);
    for (int i=0;i<coarse.cells;++i) {
        Fractions x;
        for (double& value : x.x) value=1.e-20;
        x.x[1]=.50+.01*std::sin(.4*i);
        x.x[2]=1-x.x[1];
        const auto v=Stellar<HelmEosHostView>{*matter.helm}.primitive(
            1.e7,.1*c,0,0,3.e9*(1+.001*std::cos(.4*i)),x);
        require(bool(v),"invalid thermal profile");
        out.fluid.store(i,conserved(v.point));
        out.fluid.set_enuc(i,i+1.);
        x.store(out.fluid,i);
        out.heat[i]=1.e12*std::sin(.4*i);
    }
    const auto initial=start.h;
    gpu::Workspace work;
    work.reserve(coarse,session.traffic);
    gpu::Buffer<gpu::Feedback> status;
    gpu::Buffer<double> dx;
    gpu::Buffer<gpu::Source> map;
    std::vector<double> widths(blocks,1.);
    std::vector<gpu::Source> recipe;
    for (int j=0;j<2*blocks;++j) recipe.push_back({1+width*j/2,gpu::Transfer::Prolong});
    session.traffic.reserve(status,1);
    session.traffic.reserve(dx,widths.size());
    session.traffic.reserve(map,recipe.size());
    const gpu::Feedback zero{};
    session.send(status,&zero,1);
    session.send(dx,widths.data(),widths.size());
    session.send(map,recipe.data(),recipe.size());
    start.upload(session);
    separate.upload(session);
    children.upload(session);
    using enum arch::dispatch::BoundaryFeature;
    const LineOptions opts{Periodic,Periodic,arch::dispatch::LimiterId::Mc,true,.8};
    const gpu::Context ctx{work.view(coarse,opts),matter,table,status.get(),dx.get(),width};
    const auto stream=session.stream();
    const auto src=coarse.read(model,start.data());
    gpu::gather(ctx,src,true,stream);
    gpu::stage(ctx,src,coarse.write(model,separate.data()),1.e-13,.5,stream);
    gpu::stage(ctx,src,coarse.write(model,start.data()),1.e-13,.5,stream);
    gpu::migrate(ctx,map.get(),2*blocks,fine.write(model,children.data()),stream);
    gpu::Feedback result;
    session.receive(&result,status,1);
    session.complete();
    require(!result.fault && result.stats.heat_stages==2,"incomplete device stages");
    start.download(session);
    separate.download(session);
    children.download(session);
    require(std::memcmp(start.h.data(),separate.h.data(),start.h.size()*sizeof(double))==0,
            "aliased RK stage differs from a disjoint stage");
    require(initial!=start.h,"RK stage did not modify the input");
    const auto parent=coarse.read(model,initial.data()+1);
    const auto pair=fine.read(model,children.h.data()+1);
    for (int i=0;i<coarse.cells;++i) {
        const int k=2*i;
        const auto u=restrict_pair(pair.fluid.load(k),pair.fluid.load(k+1));
        require(roundtrip(u,parent.fluid.load(i))<1.e-12,"invalid child moment");
        require(pair.fluid.enuc(k)==i+1. && pair.fluid.enuc(k+1)==i+1.,
                "incorrect parent index");
        require(std::abs(.5*(pair.heat[k]+pair.heat[k+1])-parent.heat[i])<.01,
                "heat prolongation changed mean");
        const auto fractions=merge_fractions(Fractions::load(pair.fluid,k),
            Fractions::load(pair.fluid,k+1),pair.fluid.load(k).D,pair.fluid.load(k+1).D);
        for (int s=0;s<Fractions::count;++s)
            require(std::abs(fractions.x[s]-parent.fluid.fraction(s,i))<1.e-12,
                    "partial density prolongation changed mean");
    }
}
} // namespace

int main(int argc,char** argv)
{
    if (argc!=2) return 1;
    int count{};
    const auto rc=cudaGetDeviceCount(&count);
    if (rc==cudaErrorNoDevice || rc==cudaErrorInsufficientDriver ||
        (rc==cudaSuccess && !count)) return 77;
    arch::cuda::check_cuda(rc,"Check SRHD device");
    if (!std::filesystem::exists(argv[1]) || std::filesystem::file_size(argv[1])<1024) return 77;
    SpeciesManager species;
    NetAprox13::RegisterSpecies(species);
    HelmEos eos(argv[1],&species);
    const auto view=eos.get_view();
    SimConfig cfg;
    cfg.physics.burn.use_burn=true;
    cfg.physics.burn.network_name="aprox13";
    auto& d=cfg.physics.diffusion;
    d.use_diffusion=d.use_thermal_diffusion=true;
    d.sr_heat_relaxation_time=2.5e-12;
    Material matter(cfg,species,&view);
    gpu::Session session(0);
    arch::cuda::HelmEosDeviceOwner owner(view,session.stream());
    gpu::Buffer<HelmEosView> table;
    session.traffic.reserve(table,1);
    const auto device=owner.view();
    session.send(table,&device,1);
    for (const int n : {1,17}) run(session,matter,table.get(),n);
    session.complete();
    owner.mark_stream_quiesced();
    std::cout << "SRHD device alias, guarded planes and sibling moments passed.\n";
}

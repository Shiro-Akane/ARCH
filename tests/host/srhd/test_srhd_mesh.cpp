/** Transactional SRHD AMR and slot-lifetime probes with real Host pool blocks. */
#include "ExecutorProbe.h"

#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace arch::srhd;
using arch::dispatch::HydroModelId;

void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

SimConfig make_config(int blocks, int levels, bool heat=false)
{
    SimConfig cfg;
    cfg.physics.hydro_model = HydroModelId::Srhd;
    cfg.physics.gamma = 5./3;
    if (heat) {
        auto& d=cfg.physics.diffusion;
        d.use_diffusion=d.use_thermal_diffusion=true;
        d.alpha_therm=.003*c2;
        d.sr_heat_relaxation_time=.1;
    }
    cfg.grid.dim = 1;
    cfg.grid.geometry = "cartesian";
    cfg.grid.nblockx1 = blocks;
    cfg.grid.nblockx2 = cfg.grid.nblockx3 = 0;
    cfg.grid.x1_min = 0;
    cfg.grid.x1_max = blocks*c;
    cfg.grid.x1l_boundary_type = cfg.grid.x1r_boundary_type = "periodic";
    cfg.numerics.max_eint = 1e25;
    cfg.numerics.reconstruction = "plm";
    cfg.numerics.limiter = "mc";
    cfg.amr.lrefinemax = levels;
    cfg.amr.refine_threshold = 0.45;
    cfg.amr.derefine_threshold = 0.2;
    return cfg;
}

struct Line {
    SimConfig cfg;
    SpeciesManager species;
    Material material;
    SrState model = SrState::bind(HydroModelId::Srhd, HydroModelId::Srhd, 0);
    amr::AMRControl mesh;
    test::Probe step;

    Line(int blocks, int levels, bool heat=false)
        : cfg(make_config(blocks,levels,heat)), material(cfg,species), mesh(64,1),
          step(cfg,material,model,mesh.pool->GetMaxBlocks())
    {
        mesh.tree->InitRootGrid(cfg,0);
    }

    template<class Primitive>
    void fill(Primitive primitive)
    {
        for (int id : mesh.tree->GetActiveBlocks()) {
            auto& b = mesh.pool->GetBlock(id);
            const auto& g = b.grid;
            const auto out = model.write(b.fluid_state,g.GetTotalSize());
            for (int k = 0; k < amr::BLOCK_NX; ++k) {
                auto v = primitive(material.gas,int(b.logical_x1),k);
                require(bool(v),"invalid fixture primitive");
                const int idx = g.GetIndex(g.Is()+k);
                if (material.conducting()) {
                    const double Q=(k+1)*1e-6*c2;
                    step.restore_heat(id,k,Q);
                    out.store(idx,heat_conserved(v.point,Q));
                } else out.store(idx,conserved(v.point));
                out.set_enuc(idx,0);
            }
        }
        step.bind(mesh);
    }

    std::vector<SrConserved> values() const
    {
        std::vector<SrConserved> ret;
        for (int id : mesh.tree->GetActiveBlocks()) {
            const auto& b = mesh.pool->GetBlock(id);
            const auto& g = b.grid;
            auto input = model.read(b.fluid_state,g.GetTotalSize());
            for (int k = g.Is(); k < g.Ie(); ++k) ret.push_back(input.load(g.GetIndex(k)));
        }
        return ret;
    }

    std::vector<const void*> roles() const
    {
        std::vector<const void*> ret;
        for (int id : mesh.tree->GetActiveBlocks()) {
            const auto& b = mesh.pool->GetBlock(id);
            for (auto* slot : {&b.fluid_state,&b.state_next,&b.state_scratch})
                ret.push_back(slot->rho.data());
        }
        return ret;
    }

    SrConserved integral() const
    {
        SrConserved sum{};
        auto cells = values();
        int row = 0;
        for (int id : mesh.tree->GetActiveBlocks()) {
            auto& b = mesh.pool->GetBlock(id);
            for (int k = 0; k < amr::BLOCK_NX; ++k)
                sum = sum + std::ldexp(1.,-b.level)*cells[row++];
        }
        return sum;
    }

    std::vector<double> heat() const
    {
        std::vector<double> result;
        if (material.conducting())
            for (int id : mesh.tree->GetActiveBlocks())
                for (int k=0; k<amr::BLOCK_NX; ++k) result.push_back(step.accepted_heat(id,k));
        return result;
    }

    double heat_integral() const
    {
        long double result=0;
        for (int id : mesh.tree->GetActiveBlocks())
            for (int k=0; k<amr::BLOCK_NX; ++k)
                result+=std::ldexp(step.accepted_heat(id,k),-mesh.pool->GetBlock(id).level);
        return static_cast<double>(result);
    }

    void inject(Checkpoint at)
    {
        auto before = values();
        auto before_q = heat();
        auto handles = roles();
        auto ids = mesh.tree->GetActiveBlocks();
        const auto occupied = mesh.pool->GetNumActiveBlocks();
        const auto faces = step.statistics().faces;
        struct Interrupted {};
        bool triggered = false;
        try {
            step.advance(mesh,step.courant(mesh,0.1),true,[&](Checkpoint now) {
                if (now == at) throw Interrupted{};
            });
        } catch (const Interrupted&) {
            triggered = true;
        }
        require(triggered,"injection point was not reached");
        require(ids == mesh.tree->GetActiveBlocks() && occupied == mesh.pool->GetNumActiveBlocks(),
                "accepted leaves or pool ownership changed");
        require(roles()==handles && step.statistics().faces==faces,"roles or statistics were published");
        require(heat()==before_q,"rejection modified accepted Q");
        auto after = values();
        require(after.size()==before.size() &&
                std::memcmp(after.data(),before.data(),before.size()*sizeof(SrConserved))==0,
                "rejection modified accepted data");
    }
};

void incompatible_plan()
{
    const auto ideal = make_config(1,0);
    const SpeciesManager species;
    const Material matter(ideal,species);
    auto reject = [&](const SimConfig& cfg, int width, std::string_view hint) {
        const auto model = SrState::bind(HydroModelId::Srhd, HydroModelId::Srhd, width);
        try {
            test::Probe step(cfg,matter,model);
        } catch (const std::invalid_argument& error) {
            require(std::string_view(error.what()).find(hint) != std::string_view::npos,
                    "material conflict lacks a configuration hint");
            return;
        }
        throw std::runtime_error("executor accepted an inconsistent material or state");
    };
    auto burn = ideal;
    burn.physics.burn.use_burn = true;
    reject(burn,0,"use_burn");
    reject(make_config(1,0,true),0,"use_diffusion");
    reject(ideal,Fractions::count,"species count");
}

void identical_partition()
{
    for (const char* limiter : {"mc","minmod","vanleer","superbee"}) {
        Line a(1,0), b(5,0);
        auto initialize = [](Ideal gas,int,int k) {
            return gas.primitive(1+0.03*std::sin(k),0.33*c,-0.1*c,0.2*c,0.25*c2);
        };
        a.fill(initialize);
        b.fill(initialize);
        a.cfg.numerics.limiter = b.cfg.numerics.limiter = limiter;
        test::Probe left(a.cfg,a.material,a.model), right(b.cfg,b.material,b.model);
        for (int j = 0; j < 30; ++j) {
            const double dt = left.courant(a.mesh,0.35);
            require(dt==right.courant(b.mesh,0.35),"block-dependent CFL");
            left.advance(a.mesh,dt,false);
            right.advance(b.mesh,dt,false);
        }
        const auto u = a.values(), v = b.values();
        for (std::size_t i = 0; i < v.size(); ++i)
            require(roundtrip(u[i%u.size()],v[i])==0,"partition-dependent solution");
    }
}

void device_mesh_identity()
{
    if (!test::device_requested()) return;
    Line f(12,1);
    auto profile=[](int hot) {
        return [=](Ideal gas,int block,int k) {
            return gas.primitive(1+(block==hot && k>=5 && k<10 ? 1. : 0.),
                                 0.,0.,0.,0.25*c2);
        };
    };
    f.fill(profile(2));
    Line other(12,1);
    other.fill(profile(-1));
    require(f.mesh.tree->GetActiveBlocks()==other.mesh.tree->GetActiveBlocks(),
            "fixture must reuse the same numerical IDs");
    auto& resident=other.step.executor();
    const double uniform_dt=resident.courant(other.mesh,0.1);
    int rejected=0;
    try { (void)resident.courant(f.mesh,0.1); }
    catch (const std::logic_error&) { ++rejected; }
    try { (void)resident.initial_pass(f.mesh); }
    catch (const std::logic_error&) { ++rejected; }
    try { resident.advance(f.mesh,uniform_dt,false); }
    catch (const std::logic_error&) { ++rejected; }
    try { resident.export_state(f.mesh); }
    catch (const std::logic_error&) { ++rejected; }

    require(f.step.initial_pass(f.mesh),"missing first refinement");
    const auto old=f.mesh.tree->GetActiveBlocks();
    // Import a displaced spike with a fresh executor. Coarsening the old
    // pair and splitting the new peak must leave the leaf count unchanged.
    f.fill(profile(9));
    test::Probe moved(f.cfg,f.material,f.model);
    const auto dt=moved.courant(f.mesh,0.1);
    int blocked=0;
    moved.advance(f.mesh,dt,true,[&](Checkpoint point) {
        if (point!=Checkpoint::Activated && point!=Checkpoint::Migration) return;
        const auto& next=f.mesh.tree->GetActiveBlocks();
        require(old.size()==next.size() && old!=next,"expected an equal-size migration");
        try { moved.executor().export_state(f.mesh); }
        catch (const std::logic_error&) { ++blocked; }
    });
    std::cout << "foreign mesh rejected=" << rejected << " precommit exports blocked=" << blocked << '\n';
    require(rejected==4,"device accepted a different mesh with the same leaf IDs");
    require(blocked==2,"export accepted the proposed mesh before publication");
    require(moved.statistics().refined==1 && moved.statistics().coarsened==1,
            "migration lost an operation");
    moved.advance(f.mesh,moved.courant(f.mesh,0.1),false);
}

void transfers()
{
    Line f(6,1);
    f.fill([](Ideal gas,int block,int k) {
        return gas.primitive(1+(block==2 && k>=5 && k<10 ? 1.0 : 0.0),
                             0.2*c,-0.1*c,0.03*c,0.25*c2);
    });
    const auto integral = f.integral();
    f.inject(Checkpoint::Migration);
    f.inject(Checkpoint::Activated);
    require(f.step.initial_pass(f.mesh),"refinement was not triggered");
    const double refine_error = roundtrip(integral,f.integral());
    require(refine_error < 1e-12,"prolongation is not conservative");
    f.inject(Checkpoint::Interface);
    for (int j=0; j<30; ++j) f.step.advance(f.mesh,f.step.courant(f.mesh,0.4),false);
    require(f.step.statistics().interfaces==120,"incorrect number of coarse/fine fluxes");
    const double flux_error = roundtrip(integral,f.integral());
    require(flux_error < 1e-11,"cross-level flux imbalance");

    auto smooth = f.cfg;
    smooth.amr.refine_threshold = 0.999;
    smooth.amr.derefine_threshold = 0.99;
    test::Probe merge(smooth,f.material,f.model);
    auto before = f.integral();
    require(merge.initial_pass(f.mesh) && merge.statistics().coarsened==1,"coarsening missing");
    const double restrict_error = roundtrip(before,f.integral());
    require(restrict_error < 1e-12,"restriction is not conservative");
    std::cout << "prolong=" << refine_error << " flux=" << flux_error
              << " restrict=" << restrict_error << '\n';
}

void heat_transfers()
{
    Line f(6,1,true);
    f.fill([](Ideal gas,int block,int k) {
        return gas.primitive(1+(block==2 && k>=5 && k<10 ? 1. : 0.),0.2*c,0,0,0.25*c2);
    });
    f.inject(Checkpoint::Heat);
    f.inject(Checkpoint::Migration);
    f.inject(Checkpoint::Activated);
    const auto initial=f.integral();
    const auto q=f.heat_integral();
    require(f.step.initial_pass(f.mesh),"failed to refine heat");
    require(difference(f.heat_integral(),q)<1e-12,"heat prolongation");
    f.inject(Checkpoint::Interface);
    f.inject(Checkpoint::Heat);
    const auto old=f.heat();
    bool rejected=false;
    try { f.step.advance(f.mesh,1.,false); }
    catch (const std::domain_error& e) {
        rejected=std::string(e.what()).find("diff_cfl")!=std::string::npos;
    }
    require(rejected && f.heat()==old && !f.step.statistics().heat_stages,"unstable heat step published");
    for (int j=0; j<6; ++j) f.step.advance(f.mesh,f.step.courant(f.mesh,.15),false);
    require(f.heat()!=old && f.step.statistics().heat_stages==12
            && f.step.statistics().heat_interfaces==24,"heat role rotation or interface count");
    require(roundtrip(initial,f.integral())<1e-11,"heat transport imbalance");
    f.cfg.amr.refine_threshold=.999;
    f.cfg.amr.derefine_threshold=.99;
    const auto before=f.heat_integral();
    require(f.step.initial_pass(f.mesh) && f.step.statistics().coarsened==1,"missing heat coarsening");
    require(difference(before,f.heat_integral())<1e-12,"heat restriction");
    require(roundtrip(initial,f.integral())<1e-11,"heat coarsening imbalance");
}

// Reuse all scratch after a failed topology change, once before and once
// after device migration. A clean twin detects stray candidate data, not
// just changes immediately visible in the published slot.
void retry_after_growth(bool prepare)
{
    for (const bool heat : {false,true}) {
        for (auto hook : {Checkpoint::Migration,Checkpoint::Activated}) {
            Line a(6,1,heat), b(6,1,heat);
            const auto pulse=[](Ideal gas,int block,int k) {
                const bool peak=block==0 && k>=5 && k<10;
                return gas.primitive(peak ? 2.0 : 1.0,.2*c,0,0,.25*c2);
            };
            a.fill(pulse);
            b.fill(pulse);
            a.inject(hook);
            for (bool adapt : {false,true,false}) {
                // On a direct retry, a must gather from accepted state
                // again. The clean twin may reuse its Courant gather.
                const double dt=b.step.courant(b.mesh,.1);
                if (prepare) require(dt==a.step.courant(a.mesh,.1),"retry changed CFL");
                a.step.advance(a.mesh,dt,adapt);
                b.step.advance(b.mesh,dt,adapt);
                const auto x=a.values(), y=b.values();
                require(x.size()==y.size() && !std::memcmp(x.data(),y.data(),x.size()*sizeof(SrConserved))
                        && a.heat()==b.heat(),"failed regrid affected subsequent evolution");
                require(a.step.statistics().faces==b.step.statistics().faces &&
                        a.step.statistics().regrids==b.step.statistics().regrids,"retry changed counts");
            }
            require(a.step.statistics().interfaces>0,"missing 2:1 periodic join");
        }
    }
}

void slopes()
{
    using arch::dispatch::LimiterId;
    for (double left : {0.5,1.0,2.0})
        for (double right : {0.5,1.0,2.0}) {
            Stencil s{left,1,right,LimiterId::Mc};
            require(s.increment(-1-left,0,1+right)==2,"linear slope is not exact");
            require(s.indicator(-1-left,0,1+right)<1e-14,"linear function triggered AMR");
        }
    for (double thermal : {1e-3,1e-5,1e-13}) {
        Line f(2,1);
        f.cfg.amr.lrefinemin = 1;
        f.fill([&](Ideal gas,int,int k) {
            const double beta = k<7 ? 0.3 : k==7 ? 0.65 : 0.91;
            return gas.primitive(1,beta*c,0,0,thermal*c2);
        });
        auto old = f.values();
        require(f.step.initial_pass(f.mesh),"minimum refinement missing");
        auto now = f.values();
        require(now.size()==2*old.size(),"wrong child count");
        for (std::size_t i=0; i<old.size(); ++i)
            require(roundtrip(old[i],restrict_pair(now[2*i],now[2*i+1]))<1e-12,
                    "inconsistent sibling averages");
        auto& stats = f.step.statistics();
        std::cout << "pressure=" << thermal << " limited=" << stats.limited
                  << " constant=" << stats.constant << '\n';
        require(stats.limited+stats.constant>0,"inadmissible slope was not reduced");
        if (thermal<1e-10) require(stats.constant>0,"missing constant fallback");
    }
}
} // namespace

int main()
{
    if (!arch::srhd::test::available()) return 77;
    device_mesh_identity();
    incompatible_plan();
    identical_partition();
    transfers();
    heat_transfers();
    retry_after_growth(true);
    retry_after_growth(false);
    slopes();
}

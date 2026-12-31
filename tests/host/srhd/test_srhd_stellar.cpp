/** Helmholtz derivatives, energy accounting and direct local reaction tests.
 * The line protocol also lets the independent reference integrate the same
 * rate library using forward EOS calls only. Test code, no production input.
 */
#include "ExecutorProbe.h"
#include "numerics/srhd/HeatMixture.h"
#include "numerics/srhd/Reaction.h"
#include "physics/eos/HelmEos.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace arch::srhd;
using Gas = Stellar<HelmEosHostView>;
constexpr int n = Fractions::count;
constexpr double rho0 = 1.e7, temperature0 = 3.e9;

void check(bool ok, const char* what)
{
    if (!ok) throw std::runtime_error(what);
}

Fractions mix(double carbon=0.5)
{
    Fractions x;
    for (double& abundance : x.x) abundance = 1.e-20;
    x.x[1] = carbon;
    x.x[2] = 1-carbon;
    return x;
}

BurnConfig settings()
{
    BurnConfig cfg;
    cfg.use_burn = true;
    cfg.nuclearTempMin = 1.e8;
    cfg.use_nse = false;
    cfg.odeconfig.rtol = 1.e-9;
    cfg.odeconfig.atol = 1.e-13;
    cfg.odeconfig.max_substeps = 100000;
    return cfg;
}

template<class F>
double derivative(F f, double x, double h)
{
    return (8*(f(x+h)-f(x-h))-(f(x+2*h)-f(x-2*h)))/(12*h);
}

void chart(Gas gas)
{
    double max_jet = 0, max_t = 0, max_u = 0;
    int negative = 0;
    auto compare = [&](double exact,double measured,double unit) {
        const double rel = std::abs(exact-measured)/std::fmax(std::abs(exact),1.e-300);
        if (std::abs(exact-measured)>1.e-9*unit) {
            if (!(rel < 2.e-5)) std::cerr << "derivative " << exact << ' ' << measured << " unit " << unit << '\n';
            check(rel<2.e-5,"thermodynamic derivative");
        }
        max_jet = std::max(max_jet,rel);
    };
    for (int k=0;k<n;++k) {
        Fractions pure;
        pure.x[k] = 1;
        const long double mass = (static_cast<long double>(NetAprox13::MION[k])
            + NetAprox13::ZION[k]*electron_mass)/NetAprox13::AION[k];
        const double offset = double((mass*timmes::constants::avo-1)*c2);
        check(std::abs(offset-nuclear_offset(pure))/c2 < 1.e-14,"double-counted rest mass");
    }
    const auto x = mix();
    for (double density : {1.e5,1.e7,1.e9}) for (double t : {1.e8,1.e9,3.e9}) {
        auto eval = [&](double d,double temp,double carbon) {
            Thermodynamics a;
            check(gas.evaluate(d,temp,mix(carbon),a),"EOS interior");
            return a;
        };
        auto a = eval(density,t,.5);
        compare(a.dp_drho,derivative([&](double d){return eval(d,t,.5).p;},density,1.e-5*density),a.p/density);
        compare(a.dp_dt,derivative([&](double v){return eval(density,v,.5).p;},t,1.e-5*t),a.p/t);
        compare(a.cv,derivative([&](double v){return eval(density,v,.5).thermal;},t,1.e-5*t),a.thermal/t);
        compare((a.p-t*a.dp_dt)/density/density,
                derivative([&](double d){return eval(d,t,.5).thermal;},density,1.e-5*density),
                a.thermal/density);
        compare(a.de_dy*(1./12-1./16),
                derivative([&](double k){return eval(density,t,k).thermal;},.5,1.e-4),a.thermal);
        DiffFlux::DiffusionConfigView co{};
        co.use_diffusion = co.use_thermal_diffusion = true;
        const auto rest = gas.primitive(density,0,0,0,t,x);
        const auto m = stellar_heat(gas,rest.point,x,co);
        check(m.conductivity>0,"stellar conductivity");
        compare(m.dp_dy*(1./12-1./16),
                derivative([&](double k){return eval(density,t,k).p;},.5,1.e-4),a.p);
        for (double beta : {0.,1.e-6,0.25,0.9,0.99}) {
            const auto v = gas.primitive(density,0.8*beta*c,-0.6*beta*c,0,t,x);
            check(bool(v),"stellar primitive");
            auto u = conserved(v.point);
            negative += u.tau<0;
            const auto recovered = gas.recover(u,x);
            if (!recovered) std::cerr << density << " T=" << t << " beta=" << beta
                << " " << failure_reason(recovered.failure) << " iter=" << recovered.iterations
                << " residual=" << recovered.residual << '\n';
            check(bool(recovered),"stellar recovery");
            const double dt = difference(recovered.point.temperature,t);
            const double limit = 512*std::numeric_limits<double>::epsilon()
                *v.point.W*v.point.W*(c2+std::abs(v.point.energy))/(a.cv*t);
            check(dt<std::max(2.e-8,limit) && recovered.residual<2.e-9,"moving stellar accuracy");
            max_t=std::max(max_t,dt);
            max_u=std::max(max_u,recovered.residual);
        }
    }
    check(negative>0,"missing negative tau example");
    const auto& table = gas.table;
    const double d0=2*table.density_nodes[0], d1=2*table.density_nodes[table.imax-1];
    const double t0=table.temperature_nodes[0],t1=table.temperature_nodes[table.jmax-1];
    Thermodynamics a;
    for (double d : {d0,d1}) check(gas.evaluate(d,1.e9,x,a),"density endpoint");
    check(gas.evaluate(rho0,t0,x,a),"lower temperature endpoint");
    // A table endpoint can be inside the interpolation chart yet fail a
    // physical derivative. Never take an absolute value to force admissibility.
    check(!gas.evaluate(rho0,t1,x,a) && a.dp_drho<0
          && !gas.primitive(rho0,0,0,0,t1,x),"nonpositive compressibility accepted");
    std::cout << "rejected upper-end derivative=" << a.dp_drho << '\n';
    check(gas.evaluate(1.e15,t1,x,a),"upper temperature endpoint");
    for (double d : {std::nextafter(d0,0.),std::nextafter(d1,2*d1)})
        check(!gas.evaluate(d,1.e9,x,a),"density extrapolation");
    for (double t : {std::nextafter(t0,0.),std::nextafter(t1,2*t1)})
        check(!gas.evaluate(rho0,t,x,a),"temperature extrapolation");
    // For this physical endpoint the p=0 trial would be below the first
    // density node even though the root and its temperature are in range.
    const auto edge = gas.primitive(d0*(1+1.e-10),0.6*c,0,0,1.e4,x);
    check(bool(edge),"moving lower edge primitive");
    const auto u=conserved(edge.point);
    const double b=(u.sx/u.D)/c/(1+(u.tau/u.D)/c2);
    check(u.D*std::sqrt(1-b*b)<d0,"lower density bracket regression not exercised");
    const auto inverse=gas.recover(u,x);
    check(inverse && inverse.residual<2.e-9
          && difference(inverse.point.temperature,edge.point.temperature)<2.e-7,
          "in-domain moving lower edge rejected");
    std::cout << "45 moving inverses negative_tau=" << negative << " max_jet=" << max_jet
              << " temperature=" << max_t << " roundtrip=" << max_u << '\n';
}

void screened_rates(Gas gas)
{
    namespace net = timmes_aprox13_detail;
    const auto x = mix();
    const auto v = gas.primitive(rho0,0.6*c,0,0,temperature0,x).point;
    double molar[n],rate[n],jac[n*n];
    for (int k=0;k<n;++k) molar[k]=x.x[k]/NetAprox13::aion(k);
    reaction_rates(v,x,rate,jac);
    std::array<double,net::nrat> screened{};
    NetAprox13::fill_screened_rates<double,timmes::RateValueAccessor>(
        molar,rho0,temperature0,temperature0,screened);
    double norm=0, error=0;
    for (int k=0;k<n;++k) {
        auto component = [&](double s) {
            auto y=mix(s);
            double trial[n],out[n];
            for (int j=0;j<n;++j) trial[j]=y.x[j]/NetAprox13::aion(j);
            net::rhs_aprox13(trial,screened.data(),out);
            return out[k]*NetAprox13::aion(k)/v.W;
        };
        const double fd = derivative(component,.5,1.e-4);
        norm = std::max(norm,std::abs(fd));
        error = std::max(error,std::abs(fd-(jac[n*k+1]-jac[n*k+2])));
    }
    check(norm>0 && error/norm < 1.e-7,"frozen-rate directional Jacobian");
    // Isolate the actual forward/reverse triple-alpha pair. Both rates
    // remain positive. This tests detailed cancellation, not full NSE.
    std::array<double,net::nrat> pair{};
    pair[net::ir3a]=screened[net::ir3a];
    pair[net::irg3a]=screened[net::irg3a];
    check(pair[net::ir3a]>0 && pair[net::irg3a]>0,"triple-alpha rates");
    double y[n]{},rhs[n]{};
    double lo=0,hi=0.25;
    for (int i=0;i<100;++i) {
        const double a=0.5*(lo+hi);
        if (4*a+2*a*a*a*pair[net::ir3a]/pair[net::irg3a]>1) hi=a;
        else lo=a;
    }
    y[0]=lo;
    y[1]=lo*lo*lo*pair[net::ir3a]/(6*pair[net::irg3a]);
    net::rhs_aprox13(y,pair.data(),rhs);
    const double forward = 0.5*y[0]*y[0]*y[0]*pair[net::ir3a];
    check(forward>0 && std::abs(4*y[0]+12*y[1]-1)<1.e-12
          && std::max(std::abs(rhs[0]),std::abs(rhs[1]))<1.e-12*forward,"reaction equilibrium");
    std::cout << "jacobian=" << error/norm << " triple_alpha_balance=" << rhs[0]/forward << '\n';
}

// A moving alpha mixture can vary its binding energy at fixed Ye and
// fixed ion abundance. At constant rho,T,v this is a material contact.
// Its transported energy must not be converted into a heat source.
void material_contact(Gas gas)
{
    DiffFlux::DiffusionConfigView co{};
    co.use_diffusion=co.use_thermal_diffusion=true;
    for (double beta : {-0.6,0.6}) {
        auto x=[](double a) {
            Fractions result;
            result.x[0]=.125+a;
            result.x[1]=.5-9*a;
            result.x[2]=.375+8*a;
            return result;
        };
        auto at=[&](const Fractions& mix) {
            auto state=gas.primitive(rho0,beta*c,0,0,temperature0,mix);
            check(bool(state),"contact EOS");
            return FaceState{conserved(state.point),state.point};
        };
        const auto a=x(-1./128), b=x(0), d=x(1./128);
        const auto l=at(a), m=at(b), r=at(d);
        check(difference(l.v.pressure,r.v.pressure)<1.e-14,"material contact pressure");
        const auto heat=stellar_heat(gas,m.v,b,co);
        HeatPoint point;
        check(point.prepare(m.v,0,heat,2.5e-12),"contact thermal symbol");
        const PartialFace mass{.5*m.u.D*m.v.vx,.5*m.u.D*m.v.vx};
        const auto dx=composition_rate(mass,mass,a,b,b,d,b,1.,m.u.D);
        const auto du=.5*(flux(l.u,l.v)-flux(r.u,r.v));
        const auto bare=point.feedback(du,{});
        const auto coupled=point.feedback(du,composition_change(heat,rho0,dx));
        check(std::abs(bare)>0 && std::abs(coupled/bare)<1.e-8,"contact produced heat");
        std::cout << "contact beta=" << beta << " feedback_fraction=" << coupled/bare << '\n';
    }
}

void impulse(Gas gas)
{
    DiffFlux::DiffusionConfigView co{};
    co.use_diffusion = co.use_thermal_diffusion = true;
    constexpr double tr = 2.5e-12;
    const ReactingHeat<HelmEosHostView> closure{gas,co,tr};
    const auto x = mix();
    for (double beta : {-0.6,0.,0.6}) {
        const auto v = gas.primitive(rho0,beta*c,0,0,temperature0,x).point;
        const auto u = conserved(v);
        const auto m = stellar_heat(gas,v,x,co);
        // Independent centered difference of the material temperature
        // and rapidity along a constant D,S,tau composition perturbation.
        auto change = [&](double carbon) {
            double Q=0;
            auto back=closure.trial(u,x,mix(carbon),0,Q);
            check(back && back.residual<=2.e-9,"composition trial recovery");
            const auto& z=back.point;
            const double jump=beta*(z.temperature-temperature0)
                + temperature0*(std::atanh(z.vx/c)-std::atanh(beta));
            return std::pair{Q,jump};
        };
        const auto plus=change(.5001), minus=change(.4999);
        const double measured=plus.first-minus.first;
        const double predicted=-m.conductivity/(c2*tr)*(plus.second-minus.second);
        if (beta==0) check(measured==0 && predicted==0,"rest heat impulse");
        else check(measured!=0 && difference(measured,predicted)<2.e-5,"moving heat impulse");
        auto cfg = settings();
        BurnWorkspace work;
        const auto result = react(closure,u,x,5.e-11,make_burn_config_view(cfg),work);
        check(result && result.accepted>0 && result.release>0 && (result.Q!=0)==(beta!=0),
              "moving heat and burning");
        const auto back=gas.recover(u,result.composition,result.Q);
        check(back && back.point.temperature>temperature0,"heat and burning response");
        cfg.odeconfig.max_substeps=1;
        cfg.odeconfig.initial_dt_frac=.5;
        const auto rejected=react(closure,u,x,5.e-11,make_burn_config_view(cfg),work);
        check(!rejected && rejected.Q==0 && rejected.composition.x[1]==x.x[1],"rejected heat impulse");
        std::cout << "impulse beta=" << beta << " measured=" << measured << " predicted="
                  << predicted << " Q=" << result.Q << '\n';
    }
}

// The same uniform periodic fixture checks rollback and the independent
// time-dependent comparison. Integrating the latter runs the actual Step.
void uniform_zone(const HelmEosHostView& table,const SpeciesManager& species,bool heat,
                  double beta=0.6,int steps=0)
{
    auto x=mix();
    SimConfig cfg;
    cfg.physics.hydro_model=arch::dispatch::HydroModelId::Srhd;
    cfg.physics.eos_type="helmholtz";
    cfg.physics.burn=settings();
    cfg.physics.burn.network_name="aprox13";
    auto& d=cfg.physics.diffusion;
    d.use_diffusion=d.use_thermal_diffusion=heat;
    d.diff_cfl=.8;
    d.sr_heat_relaxation_time=steps ? 2.5e-12 : 2.5e-11;
    cfg.grid.dim=1;
    cfg.grid.nblockx2=cfg.grid.nblockx3=0;
    cfg.grid.x1_min=0;
    cfg.grid.x1_max=c;
    cfg.grid.geometry="cartesian";
    cfg.grid.x1l_boundary_type=cfg.grid.x1r_boundary_type="periodic";
    Material mat(cfg,species,&table);
    const auto model=SrState::bind(cfg.physics.hydro_model,cfg.physics.hydro_model,n);
    amr::AMRControl mesh(4,1);
    mesh.tree->InitRootGrid(cfg,n);
    auto& b=mesh.pool->GetBlock(mesh.tree->GetActiveBlocks().front());
    const auto& g=b.grid;
    auto u=conserved(Gas{table}.primitive(rho0,beta*c,0,0,temperature0,x).point);
    auto slot=model.write(b.fluid_state,g.GetTotalSize());
    for (int i=g.Is();i<g.Ie();++i) {
        slot.store(g.GetIndex(i),u);
        slot.set_enuc(g.GetIndex(i),0);
        x.store(slot,g.GetIndex(i));
    }
    test::Probe step(cfg,mat,model,mesh.pool->GetMaxBlocks());
    step.bind(mesh);
    if (steps) {
        check(steps>0 && heat && mesh.tree->GetActiveBlocks().size()==1,"uniform zone setup");
        const double dt=4*d.sr_heat_relaxation_time/steps;
        for (int j=0;j<steps;++j) step.advance(mesh,dt,false);
        const auto input=model.read(b.fluid_state,g.GetTotalSize());
        const auto final=Fractions::load(input,g.GetIndex(g.Is()));
        const double Q=step.accepted_heat(b.id,0);
        for (int k=g.Is();k<g.Ie();++k) {
            const int idx=g.GetIndex(k);
            check(roundtrip(input.load(idx),u)==0 && step.accepted_heat(b.id,k-g.Is())==Q,
                  "uniform zone changed conserved state or heat symmetry");
            for (int i=0;i<n;++i)
                check(input.fraction(i,idx)==final.x[i],"uniform zone lost composition symmetry");
        }
        const auto& stats=step.statistics();
        check(final.valid() && stats.substeps>0 && stats.heat_stages==2*steps &&
              stats.reaction_calls==2*steps*amr::BLOCK_NX,"incomplete uniform zone history");
        const auto v=mat.recover(u,final,Q);
        std::cout << v.temperature << ' ' << v.rho << ' ' << v.vx/c << ' ' << Q;
        for (double value : final.x) std::cout << ' ' << value;
        return;
    }
    auto before=[&]() {
        auto input=model.read(b.fluid_state,g.GetTotalSize());
        for (int i=g.Is();i<g.Ie();++i) {
            if (heat) check(step.accepted_heat(b.id,i-g.Is())==0,"failed substep changed Q");
            const int j=g.GetIndex(i);
            check(roundtrip(input.load(j),u)==0 && input.enuc(j)==0,"failed substep changed state");
            for (int k=0;k<n;++k) check(input.fraction(k,j)==x.x[k],"failed substep changed X");
        }
    };
    for (const double bad : {0., -1., std::numeric_limits<double>::infinity()}) {
        bool invalid=false;
        try { step.advance(mesh,bad,false); }
        catch (const std::invalid_argument&) { invalid=true; }
        check(invalid,"invalid reaction interval");
        before();
    }
    cfg.physics.burn.odeconfig.max_substeps=1;
    cfg.physics.burn.odeconfig.initial_dt_frac=.5;
    bool failed=false;
    try { step.advance(mesh,1.e-11,false); }
    catch (const std::domain_error& e) {failed=std::string(e.what()).find("substeps")!=std::string::npos;}
    check(failed && step.statistics().reaction_calls==0,"did not hit substep cap");
    before();
    cfg.physics.burn.odeconfig=settings().odeconfig;
    int barriers=0;
    struct Inject {};
    try {
        step.advance(mesh,1.e-11,false,[&](Checkpoint event) {
            if (event==Checkpoint::Reaction && ++barriers==2) throw Inject{};
        });
    } catch (const Inject&) {}
    check(barriers==2 && step.statistics().substeps==0,"missing rollback barrier");
    before();
    if (heat) {
        // An aborted final source step must leave both the accepted planes
        // and the next use of scratch indistinguishable from a fresh solve.
        amr::AMRControl fresh(4,1);
        fresh.tree->InitRootGrid(cfg,n);
        auto& clean=fresh.pool->GetBlock(fresh.tree->GetActiveBlocks().front());
        const auto& grid=clean.grid;
        auto start=model.write(clean.fluid_state,grid.GetTotalSize());
        for (int i=grid.Is();i<grid.Ie();++i) {
            start.store(grid.GetIndex(i),u);
            start.set_enuc(grid.GetIndex(i),0);
            x.store(start,grid.GetIndex(i));
        }
        test::Probe reference(cfg,mat,model,fresh.pool->GetMaxBlocks());
        step.advance(mesh,1.e-11,false);
        reference.advance(fresh,1.e-11,false);
        auto a=model.read(b.fluid_state,g.GetTotalSize());
        auto z=model.read(clean.fluid_state,grid.GetTotalSize());
        for (int k=0;k<amr::BLOCK_NX;++k) {
            const int j=g.GetIndex(g.Is()+k), l=grid.GetIndex(grid.Is()+k);
            check(roundtrip(a.load(j),z.load(l))==0 && a.enuc(j)==z.enuc(l) &&
                  step.accepted_heat(b.id,k)==reference.accepted_heat(clean.id,k),
                  "heat retry differs from a clean solve");
            for (int s=0;s<n;++s)
                check(a.fraction(s,j)==z.fraction(s,l),"composition changed on retry");
        }
        check(step.statistics().substeps==reference.statistics().substeps &&
              step.statistics().reaction_calls==reference.statistics().reaction_calls,
              "failed reactions were counted");
        return;
    }
    cfg.physics.burn.nuclearTempMin=4.e9;
    step.advance(mesh,1.e-11,false);
    before();
    check(step.statistics().skipped==2*amr::BLOCK_NX,"frozen reactions");
}

void query(Gas gas,const SpeciesManager& species)
{
    std::string op;
    std::cout << "READY" << std::endl;
    while (std::cin >> op) {
        if (op=="forward") {
            double rho,t,y[n],rhs[n],p,e;
            Fractions x;
            std::cin >> rho >> t;
            for (int k=0;k<n;++k) { std::cin>>x.x[k]; y[k]=x.x[k]/NetAprox13::aion(k); }
            gas.table.calc_thermo(rho,t,x.x,p,e);
            NetAprox13::molar_rhs(y,rho,0,t,rhs);
            std::cout << p << ' ' << e;
            for (int k=0;k<n;++k) std::cout << ' ' << rhs[k]*NetAprox13::aion(k);
        } else if (op=="conductivity") {
            double rho,t;
            Fractions x;
            std::cin >> rho >> t;
            for (double& value : x.x) std::cin >> value;
            const auto v=gas.primitive(rho,0,0,0,t,x);
            check(bool(v),"invalid conductivity sample");
            DiffFlux::DiffusionConfigView co{};
            co.use_diffusion=co.use_thermal_diffusion=true;
            std::cout << stellar_heat(gas,v.point,x,co).conductivity;
        } else if (op=="heat-zone") {
            double beta;
            int count;
            std::cin >> beta >> count;
            check(count>0,"invalid heat-zone step count");
            uniform_zone(gas.table,species,true,beta,count);
        } else if (op=="solve") {
            double beta,dt;
            int count;
            std::cin>>beta>>dt>>count;
            auto x=mix();
            auto u=conserved(gas.primitive(rho0,beta*c,0,0,temperature0,x).point);
            auto initial=u;
            BurnWorkspace work;
            const auto cfg=make_burn_config_view(settings());
            double proper=0, residual=0;
            if (count>0) {
                for (int j=0;j<count;++j) {
                    Endpoint end;
                    int iterations=0;
                    check(backward_euler(gas,u,x,dt/count,cfg,work,end,iterations),"fixed BE trial");
                    residual=std::max(residual,end.residual);
                    proper+=(dt/count)/end.v.W;
                    x=end.x;
                }
            } else {
                const auto result=react(gas,u,x,dt,cfg,work);
                check(bool(result),"adaptive reaction");
                proper=result.proper_time;
                residual=result.residual;
                x=result.composition;
            }
            auto v=gas.recover(u,x);
            check(v && x.valid() && roundtrip(initial,u)==0,"uniform endpoint");
            std::cout << v.point.temperature << ' ' << v.point.rho << ' ' << v.point.vx/c
                      << ' ' << proper << ' ' << residual << ' ' << nuclear_release(mix(),x);
            for (double value : x.x) std::cout << ' ' << value;
        } else throw std::runtime_error("Unknown test request");
        std::cout << std::endl;
    }
}
} // namespace

int main(int argc,char** argv)
{
    if (argc<2) return 1;
    if (!arch::srhd::test::available()) return 77;
    if (!std::filesystem::exists(argv[1]) || std::filesystem::file_size(argv[1])<1024) return 77;
    SpeciesManager species;
    NetAprox13::RegisterSpecies(species);
    HelmEos eos(argv[1],&species);
    auto view=eos.get_view();
    std::cout << std::setprecision(17);
    Gas gas{view};
    if (argc>2 && std::string(argv[2])=="--reference") query(gas,species);
    else {
        chart(gas);
        screened_rates(gas);
        impulse(gas);
        material_contact(gas);
        uniform_zone(view,species,false);
        uniform_zone(view,species,true);
    }
}

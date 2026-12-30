/** Helmholtz derivatives, energy accounting and direct local reaction tests.
 * The line protocol also lets the independent reference integrate the same
 * rate library using forward EOS calls only. Test code, no production input.
 */
#include "driver/srhd/Step.h"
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

void rollback(const HelmEosHostView& table,const SpeciesManager& species)
{
    auto x=mix();
    SimConfig cfg;
    cfg.physics.hydro_model=arch::dispatch::HydroModelId::Srhd;
    cfg.physics.eos_type="helmholtz";
    cfg.physics.burn=settings();
    cfg.physics.burn.network_name="aprox13";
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
    auto u=conserved(Gas{table}.primitive(rho0,0.6*c,0,0,temperature0,x).point);
    auto slot=model.write(b.fluid_state,g.GetTotalSize());
    for (int i=g.Is();i<g.Ie();++i) {
        slot.store(g.GetIndex(i),u);
        slot.set_enuc(g.GetIndex(i),0);
        x.store(slot,g.GetIndex(i));
    }
    auto before=[&]() {
        auto input=model.read(b.fluid_state,g.GetTotalSize());
        for (int i=g.Is();i<g.Ie();++i) {
            const int j=g.GetIndex(i);
            check(roundtrip(input.load(j),u)==0 && input.enuc(j)==0,"failed substep changed state");
            for (int k=0;k<n;++k) check(input.fraction(k,j)==x.x[k],"failed substep changed X");
        }
    };
    Step step(cfg,mat,model);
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
    cfg.physics.burn.nuclearTempMin=4.e9;
    step.advance(mesh,1.e-11,false);
    before();
    check(step.statistics().skipped==2*amr::BLOCK_NX,"frozen reactions");
}

void query(Gas gas)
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
    if (!std::filesystem::exists(argv[1]) || std::filesystem::file_size(argv[1])<1024) return 77;
    SpeciesManager species;
    NetAprox13::RegisterSpecies(species);
    HelmEos eos(argv[1],&species);
    auto view=eos.get_view();
    std::cout << std::setprecision(17);
    Gas gas{view};
    if (argc>2 && std::string(argv[2])=="--reference") query(gas);
    else {
        chart(gas);
        screened_rates(gas);
        rollback(view,species);
    }
}

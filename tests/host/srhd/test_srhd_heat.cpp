/** Tensor, inversion, relaxation and symbol probes with no backend storage. */
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

#include "numerics/srhd/HeatFlux.h"

namespace {
using namespace arch::srhd;

void check(bool passed, const char* what)
{
    if (!passed) throw std::runtime_error(what);
}

constexpr Ideal gas{5./3,1.5e8};
constexpr double duration=0.1;

HeatMaterial gas_heat(const SrPrimitive& v)
{
    return {gas.cv,v.pressure/v.rho,v.pressure/v.temperature,0.003*c2*v.rho*gas.cv};
}

// On a smooth periodic composition wave, the exact centered derivative
// differs from the continuum value by sinc(k dx). No Rusanov contribution
// enters this physical rate. Uniform X must cancel even for varying D v.
void composition_gradient()
{
    constexpr double D=2, velocity=0.3*c;
    const auto sample=[](double x) {
        Fractions result;
        result.x[1]=.25+.125*std::sin(x);
        result.x[2]=1-result.x[1];
        return result;
    };
    double prior=0;
    for (int n : {32,64,128}) {
        const double dx=2*std::acos(-1.)/n;
        double worst=0;
        const PartialFace f{.5*D*velocity,.5*D*velocity};
        for (int i=0;i<n;++i) {
            const double x=i*dx;
            const auto m=sample(x);
            const auto r=composition_rate(f,f,sample(x-dx),m,m,sample(x+dx),m,dx,D);
            const double exact=-.125*std::cos(x);
            check(std::abs(r.x[1]/velocity-exact*std::sin(dx)/dx)<2.e-14,
                  "relative species mass flux");
            check(std::abs((r.x[1]+r.x[2])/velocity)<2.e-14,"composition rate sum");
            worst=std::max(worst,std::abs(r.x[1]/velocity-exact));
            const auto zero=composition_rate({-2.,3.},{4.,-7.},m,m,m,m,m,dx,D);
            for (double z : zero.x) check(z==0,"uniform composition in a variable mass flux");
        }
        if (prior) check(std::log2(prior/worst)>1.99,"composition gradient convergence");
        prior=worst;
    }
    std::cout << "composition_gradient_max=" << prior << '\n';
}

void tensor()
{
    double worst=0;
    for (double rho : {1.e-14,1.,1.e8})
        for (double beta : {-0.95,-0.25,0.,0.2,0.93})
            for (double theta : {1.e-5,0.05,1.})
                for (double sign : {-1.,0.,1.}) {
                    auto v=gas.primitive(rho,c*beta,0,0,theta*rho*c2).point;
                    const double Q=0.01*sign*v.pressure;
                    const auto u=heat_conserved(v,Q);
                    const auto f=heat_flux(u,v,Q);
                    const long double W=1/std::sqrt(1-static_cast<long double>(beta)*beta);
                    const long double w=rho*static_cast<long double>(c2)+2.5L*v.pressure;
                    const double stress=static_cast<double>(W*W*(w*beta*beta+2*Q*beta)+v.pressure);
                    const double energy=static_cast<double>(W*W*(w+2*Q*beta)-v.pressure);
                    const double momentum=static_cast<double>(W*W*(w*beta+Q*(1+beta*beta)));
                    check(std::abs(f.sx-stress)<1e-13*w && std::abs(u.tau+u.D*c2-energy)<1e-13*w
                          && std::abs(u.sx*c-momentum)<1e-13*w
                          && std::abs(f.tau/c+u.D*c2*beta-momentum)<1e-13*w,"heat stress tensor");
                    const auto back=recover_ideal_heat(gas,u,Q);
                    if (!back || !(back.residual<2e-9) || !(difference(back.point.rho,rho)<1e-12)
                        || !(difference(back.point.pressure,v.pressure)<2e-9)) {
                        std::cerr << "rho beta theta Q/p " << rho << ' ' << beta << ' ' << theta << ' '
                                  << sign*0.01 << " failure " << static_cast<int>(back.failure) << " iter "
                                  << back.iterations << " residual " << back.residual << " drho "
                                  << difference(back.point.rho,rho) << " dp "
                                  << difference(back.point.pressure,v.pressure) << '\n';
                        throw std::runtime_error("finite heat recovery");
                    }
                    worst=std::fmax(worst,back.residual);
                }
    // At rest M-Q is identically zero. In the second state the matter
    // momentum cancels the heat contribution, so total M is nearly zero.
    for (double beta : {0.,1.e-3,-1.e-3}) {
        const Ideal stiff{2.,1.5e8};
        const auto v=stiff.primitive(1,beta*c,0,0,.02*c2).point;
        const double Q=beta==0 ? .001*c2 : -1.04*c2*beta/(1+beta*beta);
        const auto u=heat_conserved(v,Q);
        const auto back=recover_ideal_heat(stiff,u,Q);
        check(back && back.residual<=2.e-9 && std::abs(back.point.vx/c-beta)<1.e-15
              && difference(back.point.pressure,v.pressure)<2.e-12,"momentum cancellation");
    }
    auto v=gas.primitive(1,0,0,0,0.05*c2).point;
    auto matter=gas_heat(v);
    HeatPoint heat;
    check(heat.prepare(v,0,matter,duration),"admissible thermal point");
    check(!heat.prepare(v,0,matter,-1) && !heat.prepare(v,0,matter,0),"nonpositive relaxation");
    check(!heat.prepare(v,0,matter,1e-5),"excessive heat inertia");
    check(!heat.prepare(v,0,matter,.001),"acausal modes");
    check(!heat.prepare(v,0.6*c2,matter,duration),"dominant energy");
    Waves w;
    check(!ThermalSymbol{1,.3,.2,.2,.1}.bounds(0,w),"non-interlaced spectrum");
    check(!recover_ideal_heat(gas,conserved(v),2*c2),"excessive heat flux");
    v.vy=1;
    check(!heat.prepare(v,0,matter,duration),"transverse heat");
    std::cout << "tensor=135 worst_residual=" << worst << '\n';
}

double relaxation(int steps)
{
    const auto initial=gas.primitive(1,0,0,0,0.05*c2).point;
    const double Q0=1e-8*c2;
    const auto u=heat_conserved(initial,Q0);
    double Q=Q0;
    const double H=.003*initial.temperature*gas.cv/(duration*(c2+initial.energy+initial.pressure));
    const double target=duration*(1-H);
    const double dt=target/steps;
    const auto flux=heat_flux(u,initial,Q0);
    const HeatFace same{flux,{},0,0};
    for (int i=0; i<steps; ++i) {
        const double start=Q;
        for (double weight : {1.,0.5}) {
            auto back=recover_ideal_heat(gas,u,Q);
            HeatPoint state;
            check(back && state.prepare(back.point,Q,gas_heat(back.point),duration),"thermal decay state");
            Q=heat_update(start,Q,state,same,same,{},c,dt,weight);
            check(Q>0 && Q<start,"heat relaxation is not monotone");
        }
    }
    return std::abs(Q/Q0-std::exp(-1.));
}

// The independent Python reference uses the full time/space matrix pair,
// not the polynomial or Schur complement below.
void spectrum()
{
    ThermalSymbol s{};
    double beta;
    while (std::cin >> s.C >> s.J >> s.U >> s.H >> s.q >> beta) {
        Waves w{};
        const bool valid=s.bounds(beta,w);
        std::cout << valid << ' ' << w.left/c << ' ' << w.right/c << '\n';
    }
}

void rates()
{
    double pressure,beta,q,relaxation,dd,dm,de,qx,tx,hx;
    while (std::cin >> pressure >> beta >> q >> relaxation >> dd >> dm >> de >> qx >> tx >> hx) {
        auto v=gas.primitive(1,c*beta,0,0,c2*pressure).point;
        const double w=c2+v.energy+v.pressure;
        HeatPoint point;
        check(point.prepare(v,q*w,gas_heat(v),relaxation),"manufactured heat state");
        const HeatGradient derivative{qx*w/c,tx*v.temperature/c,hx/c};
        std::cout << point.rate(q*w,{dd,dm*w/c,0,0,de*w-c2*dd},{},derivative)/w << '\n';
    }
}
} // namespace

int main(int argc, char** argv)
{
    std::cout << std::setprecision(17);
    if (argc==2 && std::string(argv[1])=="--spectrum") { spectrum(); return 0; }
    if (argc==2 && std::string(argv[1])=="--rates") { rates(); return 0; }
    tensor();
    composition_gradient();
    const double e1=relaxation(16), e2=relaxation(32), e3=relaxation(64);
    check(e1>e2 && e2>e3 && std::log2(e2/e3)>1.8,"RK2 relaxation convergence");
    std::cout << "relaxation_errors=" << e1 << ',' << e2 << ',' << e3
              << " order=" << std::log2(e2/e3) << '\n';
}

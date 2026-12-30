/** Independent gamma-law, round-trip and signal checks. */
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include "numerics/srhd/Ideal.h"

namespace {
using namespace arch::srhd;

void check(bool ok, const char* what)
{
    if (!ok) throw std::runtime_error(what);
}

void sweep()
{
    double worst = 0, max_p = 0;
    int count = 0, max_iterations = 0;
    for (double gamma : {4.0/3, 5.0/3, 2.0})
    for (double rho : {1e-32, 1.0, 1e10})
    for (double theta : {1e-12, 1e-6, 0.2, 1.0, 1e3})
    for (double b : {0.0, 1e-9, 1e-3, 0.3, 0.97, 0.99995})
    for (bool transverse : {false, true}) {
        // Avoid combining the two singular limits in binary64. The pressure
        // in such a sample is smaller than the uncertainty in the kinetic term.
        if (theta < 1e-10 && b > 0.9) continue;
        const Ideal gas{gamma, 7.18e6};
        const double vx = c*b*(transverse ? -0.6 : 1), vy = transverse ? 0.48*c*b : 0;
        const double vz = transverse ? 0.64*c*b : 0, pressure = rho*theta*c2;
        const auto raw = gas.primitive(rho, vx, vy, vz, pressure);
        check(bool(raw), "P2C inputs");
        const auto u = conserved(raw.point);
        const long double x = static_cast<long double>(vx)/c, y = static_cast<long double>(vy)/c;
        const long double z = static_cast<long double>(vz)/c, b2 = x*x+y*y+z*z;
        const long double w = 1/std::sqrt(1-b2), d = rho*w;
        const long double h = 1 + gamma*static_cast<long double>(theta)/(gamma-1);
        const long double tau = (d*w*w*b2/(w+1) + rho*theta*(gamma/(gamma-1)*w*w-1))*c2;
        const SrConserved ref{double(d), double(d*h*w*vx), double(d*h*w*vy),
                              double(d*h*w*vz), double(tau)};
        check(roundtrip(u, ref) < 2e-11, "independent forward state");
        for (auto input : {u, ref}) {
            const Recovery out = gas.recover(input);
            if (!out) {
                std::cerr << "gamma=" << gamma << " rho=" << rho << " theta=" << theta
                          << " beta=" << b << " transverse=" << transverse
                          << " status=" << int(out.failure) << " error=" << out.residual << '\n';
            }
            check(bool(out) && out.repair == 0, "C2P or unintended floor");
            max_iterations = std::max(max_iterations, out.iterations);
            worst = std::max(worst, out.residual);
            const double r2 = (h*w)*(h*w)*b2;
            const double reduced = double(tau/d/c2);
            const double delta = reduced-r2/(1+std::sqrt(1+r2));
            const double condition = 128*std::numeric_limits<double>::epsilon()
                * (1+std::abs(reduced/delta))*w*w;
            const auto& v = out.point;
            max_p = std::max(max_p, difference(v.pressure, pressure));
            const double tol = std::max(2e-11, condition);
            check(difference(v.pressure, pressure) < tol, "pressure conditioning");
            check(difference(v.rho, rho) < tol && difference(v.temperature, raw.point.temperature) < tol,
                  "density or temperature recovery");
            check(difference(v.vx, vx) < tol && difference(v.vy, vy) < tol
                  && difference(v.vz, vz) < tol, "native three-velocity");
            const auto s = waves(v);
            check(s.left < s.right && s.left >= -c && s.right <= c, "signal domain");
            // Check the characteristic equation in the fluid rest frame.
            for (double l : {s.left/c, s.right/c}) {
                const double a = v.W*(l-v.vx/c);
                check(std::abs((1-v.sound2)*a*a - v.sound2*(1-l*l))
                      < 2e-11*(1+a*a), "signal characteristic");
            }
            const auto f = flux(input, v);
            check(!roundtrip(bounds(s,s).solve(input,input,f,f), f), "HLLE constant flux");
            ++count;
        }
    }
    std::cout << count << " round trips, max residual " << worst
              << ", max relative pressure error " << max_p << ", iterations " << max_iterations << '\n';
}

void limits()
{
    const Ideal gas{1.4, 7.18e6};
    const auto rest = gas.primitive(2,0,0,0,10);
    check(bool(rest) && rest.point.W == 1 && std::abs(conserved(rest.point).tau - 25) < 1e-13,
          "cold static state");
    double last_m = 1, last_e = 1, last_a = 1;
    for (double b : {1e-2, 5e-3, 2.5e-3, 1.25e-3}) {
        const double v = b*c, p = v*v;
        const auto point = gas.primitive(1,v,0,0,p).point;
        const auto u = conserved(point);
        const double m = difference(u.sx, v), e = difference(u.tau, p/(gas.gamma-1)+0.5*v*v);
        const double a = difference(c*std::sqrt(point.sound2), std::sqrt(gas.gamma*p));
        check(m < 0.26*last_m && e < 0.26*last_e && a < 0.26*last_a, "Newtonian limit");
        last_m = m;
        last_e = e;
        last_a = a;
    }
    for (double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
        check(!gas.primitive(invalid,0,0,0,1) && !gas.primitive(1,0,0,0,invalid), "illegal primitive");
        check(!gas.recover({invalid,0,0,0,1}) && !gas.recover({1,0,0,0,invalid}),
              "illegal conserved");
    }
    check(!gas.primitive(1,0.8*c,0.8*c,0,1) && !gas.primitive(1,0,0,-c,1),
          "transverse speed check");
    check(!gas.recover({1,0,c,0,1}) && !gas.recover({1,0,0,c,0}), "cold bound");
    for (double tail : {1.9596919516887288e-313,-1.3546835349885723e-318,
                        std::numeric_limits<double>::denorm_min()}) {
        const SrConserved u{5.267347429238046,276271971718.28192,-139653872421.28629,
                            tail,8.8976846311309401e21};
        const auto result = gas.recover(u);
        check(bool(result),"representable transverse momentum tail");
        auto v = result.point;
        const double inertia = v.W*v.W*(v.rho+(v.rho*v.energy+v.pressure)/c2);
        check(v.vz==tail/inertia && u.sz==tail,"nearest velocity without changing S");
        v.vz += 5*std::numeric_limits<double>::denorm_min();
        check(perfect_fluid_residual(u,v)>0,"wrong subnormal velocity must fail exact test");
    }
    check(!Ideal{1,1}.valid() && !Ideal{2.1,1}.valid(), "unphysical gamma");
    const auto state = conserved(rest.point);
    check(!Hlle{1,2}.solve(0.,0.,0.,1.) && Hlle{-2,-1}.solve(0.,0.,0.,1.) == 1.,
          "one-sided flux");
    check(finite(state) && state.D == 2, "conserved rest mass");
}
} // namespace

int main()
{
    static_assert(std::is_trivially_copyable_v<arch::srhd::SrConserved>);
    static_assert(sizeof(arch::srhd::SrConserved) == 5*sizeof(double));
    sweep();
    limits();
}

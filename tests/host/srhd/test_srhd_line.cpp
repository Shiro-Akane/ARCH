/**
 * @file test_srhd_line.cpp
 * @brief Vary resolution independently of the compiled 16-cell AMR tile.
 *
 * Exercise the same signal bounds, recovery, flux and RK leaves as the
 * production step. Emit cell profiles for the independent Python oracle.
 */
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>
#include "numerics/srhd/Hyperbolic.h"
#include "numerics/srhd/Ideal.h"

using namespace arch::srhd;

int main(int argc, char** argv)
{
    if (argc != 3) return 2;
    const int n = std::stoi(argv[2]);
    const std::string test = argv[1];
    if (n < 8 || n > 2048 || (test != "tube" && test != "extended" && test != "wave" && test != "uniform")) return 2;
    const Ideal eos{5.0/3, 7.18e6};
    const double extent = test == "extended" ? 2 : 1;
    const auto coordinate = [&](int i) { return extent*((i+0.5)/n) + 0.5*(1-extent); };
    const double dx = c*extent/n;
    const bool tube = test == "tube" || test == "extended";
    std::vector<SrConserved> u(n), stage(n), faces(n+1);
    std::vector<FaceState> points(n+2);
    for (int i = 0; i < n; ++i) {
        const double x = coordinate(i), a = test == "wave" ? 0.2 : 0;
        const auto v = tube
            ? eos.primitive(x < 0.5 ? 10 : 1, 0, 0, 0, (x < 0.5 ? 13.33 : 1e-6)*c2)
            : eos.primitive(1+a*std::sin(2*std::numbers::pi*x), 0.35*c, -0.2*c, 0.15*c, 0.3*c2);
        if (!v) throw std::runtime_error("Invalid initial state");
        u[i] = conserved(v.point);
    }
    const auto original = u;
    const auto sweep = [&](const std::vector<SrConserved>& input) {
        double max_speed = 0;
        for (int i = 0; i < n; ++i) {
            auto v = eos.recover(input[i]);
            if (!v) throw std::runtime_error("Unrecoverable interior");
            points[i+1] = {input[i], v.point};
            max_speed = std::max(max_speed, signal(waves(v.point)));
        }
        points[0] = points[tube ? 1 : n];
        points[n+1] = points[tube ? n : 1];
        for (int f = 0; f <= n; ++f) faces[f] = hlle(points[f], points[f+1]);
        return max_speed;
    };
    for (double t = 0; t < 0.4; ) {
        const double dt = std::min(0.4-t, 0.4*dx/sweep(u));
        for (int i = 0; i < n; ++i)
            stage[i] = rk_update(u[i], u[i], faces[i], faces[i+1], dt/dx, 1);
        sweep(stage);
        for (int i = 0; i < n; ++i)
            u[i] = rk_update(u[i], stage[i], faces[i], faces[i+1], dt/dx, 0.5);
        t += dt;
    }
    sweep(u);
    std::cout << std::setprecision(17);
    for (int i = 0; i < n; ++i) {
        const auto& v = points[i+1].v;
        if (test == "uniform" && roundtrip(u[i], original[i]) != 0)
            throw std::runtime_error("Uniform-state drift");
        std::cout << coordinate(i) << ' ' << v.rho << ' ' << v.pressure/c2 << ' ' << v.vx/c;
        for (auto s : {original[i],u[i]})
            std::cout << ' ' << s.D << ' ' << s.sx/c << ' ' << s.sy/c << ' ' << s.sz/c << ' ' << s.tau/c2;
        std::cout << '\n';
    }
}

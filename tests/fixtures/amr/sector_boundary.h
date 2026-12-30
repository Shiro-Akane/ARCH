/**
 * @file sector_boundary.h
 * @brief Independent corner values for a reflecting radial origin in a sector.
 */
#pragma once

#include "amr/AMRControl.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace amr::test {

enum class Sector { Polar, PeriodicPolar, Wedge, North, South, Belt, OffsetBelt, RoundedSouth, NearSouth };
inline constexpr std::array sectors{Sector::Polar, Sector::PeriodicPolar, Sector::Wedge,
    Sector::North, Sector::South, Sector::Belt, Sector::OffsetBelt, Sector::RoundedSouth, Sector::NearSouth};

// One coarse low-phi root and one fully refined high-phi root. The hemispheres
// retain a mapped pole, while only the symmetric belt admits radial antipodes.
inline SimConfig sector_config(Sector sector)
{
    const int dim = sector == Sector::Polar || sector == Sector::PeriodicPolar ? 2 : 3;
    const double pi = std::acos(-1.);
    SimConfig config{};
    auto& g = config.grid;
    g.dim = dim;
    g.geometry = "spherical";
    g.nblockx1 = 1;
    g.nblockx2 = dim == 2 ? 2 : 1;
    g.nblockx3 = dim == 2 ? 0 : 2;
    g.x1_min = g.x2_min = g.x3_min = 0.;
    g.x1_max = 1.;
    g.x2_max = g.x3_max = pi;
    g.x1l_boundary_type = "reflecting";
    g.x1r_boundary_type = "outflow";
    g.x2l_boundary_type = dim == 2 ? "outflow" : "reflecting";
    g.x2r_boundary_type = dim == 2 ? "outflow" : "reflecting";
    g.x3l_boundary_type = g.x3r_boundary_type = "outflow";
    if (sector == Sector::PeriodicPolar)
        g.x2l_boundary_type = g.x2r_boundary_type = "periodic";
    if (dim == 3 && sector != Sector::Wedge) {
        g.x3_max = 2. * pi;
        g.x3l_boundary_type = g.x3r_boundary_type = "periodic";
        if (sector == Sector::North) g.x2_max = .5 * pi;
        if (sector == Sector::South) g.x2_min = .5 * pi;
        if (sector == Sector::RoundedSouth || sector == Sector::NearSouth)
            g.x2_min = .95; // reconstructing the upper L1 endpoint loses one ULP
        if (sector == Sector::NearSouth) g.x2_max = std::nextafter(pi, 0.);
        if (sector == Sector::Belt || sector == Sector::OffsetBelt) {
            g.x2_min = .25 * pi;
            g.x2_max = (sector == Sector::Belt ? .75 : .625) * pi;
        }
    }
    g.amr_max_blocks = 12;
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 1;
    config.numerics.sml_rho = 1.e-12;
    config.numerics.min_eint = 1.e-12;
    config.numerics.max_eint = 1.e10;
    return config;
}

inline void seed_sector(AMRControl& control, const SimConfig& config)
{
    const int dim = config.grid.dim;
    std::vector<int> levels{0};
    std::vector<std::uint32_t> x{0}, y{0}, z{0};
    for (int child = 0; child < (1 << dim); ++child) {
        levels.push_back(1);
        x.push_back(child & 1);
        y.push_back(((child >> 1) & 1) + (dim == 2 ? 2 : 0));
        z.push_back(dim == 2 ? 0 : 2 + (child >> 2));
    }
    control.tree->LoadLeafGrid(config, 2, levels, x, y, z);
    control.flux_register.EnsureSpecies(2);
    for (int id : control.tree->GetActiveBlocks()) {
        auto& b = control.pool->GetBlock(id);
        auto& u = b.fluid_state;
        const auto& g = b.grid;
        for (int k = g.Ks(); k < g.Ke(); ++k)
            for (int j = g.Js(); j < g.Je(); ++j)
                for (int i = g.Is(); i < g.Ie(); ++i) {
                    const int c = g.GetIndex(i,j,k);
                    u.set(c, {b.level ? 2. : 1., .25, .5, .125, 20.});
                    u.enuc_rate[c] = b.level ? .625 : .125;
                    u.X(0,c) = b.level ? .75 : .25;
                    u.X(1,c) = 1. - u.X(0,c);
                }
    }
}

inline void check_sector_corner(AMRControl& control, Sector sector)
{
    const Block& coarse = control.pool->GetBlock(control.tree->GetActiveBlocks().front());
    if (sector == Sector::RoundedSouth || sector == Sector::NearSouth) {
        const int id = control.tree->FindBlock(1,0,1,2);
        if (id < 0) throw std::runtime_error("missing southern fine leaf");
        const auto& fine = control.pool->GetBlock(id);
        const auto& grid = fine.grid;
        const int c = grid.GetIndex(grid.Is(), grid.Je(), grid.Ks());
        const bool pole = sector == Sector::RoundedSouth;
        if (fine.fluid_state.rho[c] != (pole ? 1. : 2.)
            || fine.fluid_state.mom_v[c] != -.5
            || fine.fluid_state.mom_w[c] != (pole ? -.125 : .125))
            throw std::runtime_error("southern fine face confused a pole and its adjacent wall");
    }
    const auto& g = coarse.grid;
    const auto& u = coarse.fluid_state;
    const auto close = [](double a, double b) { return std::abs(a-b) < 1.e-13; };
    const auto check = [&](int i, int j, int k, bool fine, double v, double w) {
        const int c = g.GetIndex(i, j, k);
        if (!close(u.rho[c], fine ? 2. : 1.) || !close(u.mom_u[c], -.25)
            || !close(u.mom_v[c], v) || !close(u.mom_w[c], w) || !close(u.eng[c], 20.)
            || !close(u.enuc_rate[c], fine ? .625 : .125)
            || !close(u.X(0,c), fine ? .75 : .25) || !close(u.X(1,c), fine ? .25 : .75))
            throw std::runtime_error("wrong donor or basis signs in sector "
                + std::to_string(static_cast<int>(sector)) + " at " + std::to_string(i)
                + "," + std::to_string(j) + "," + std::to_string(k));
    };
    for (int d = 1; d <= g.ng; ++d) {
        const int i = g.Is() - d;
        if (g.dim == 2) {
            check(i, g.Je(), 0, true, .5, .125);
            if (sector == Sector::PeriodicPolar) check(i, g.Js()-d, 0, true, .5, .125);
        } else if (sector == Sector::Wedge) {
            check(i, g.Js()-d, g.Ke(), true, -.5, .125);
        } else if (sector == Sector::Belt) {
            check(i, g.Js(), g.Ks(), true, .5, -.125);
            check(i, g.Js(), g.Ke(), false, .5, -.125);
        } else {
            // The offset belt overlaps its antipode only in part. Even where
            // one point would map, the entire radial face must keep one rule.
            const int j = g.Js() + (g.Je() - g.Js()) / 2;
            check(i, j, g.Ks(), false, .5, .125);
            check(i, j, g.Ke(), true, .5, .125);
            if (sector == Sector::OffsetBelt || sector == Sector::NearSouth) continue;
            // A pole shifts phi by pi. The radial wall must reflect the
            // resulting fine-side strip and its periodic coarse-side corner.
            const int pole = sector == Sector::North ? g.Js()-d : g.Je()-1+d;
            check(i, pole, g.Ks(), true, -.5, -.125);
            check(i, pole, g.Ke(), false, -.5, -.125);
        }
    }
}

} // namespace amr::test

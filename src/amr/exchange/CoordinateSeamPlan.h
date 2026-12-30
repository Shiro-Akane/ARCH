/**
 * @file CoordinateSeamPlan.h
 * @brief Map zero-area polar/axis ghosts to the same physical point in another chart.
 *
 * Workflow:
 * 1. Inspect committed leaf geometry for an origin or spherical pole. The
 *    resolved angular charts require a full turn; an axisymmetric chart
 *    mirrors r alone without requiring an angular domain.
 * 2. Map each singular-face ghost center through the regular coordinate chart
 *    and locate its active AMR donor. Record native-vector basis signs.
 * 3. On every Host or CUDA stage, apply shared reconstruction after ordinary
 *    exchange. No source cell, active cell, or zero-area face flux changes
 *    ownership. Runtime owns full EOS acceptance after whole-domain exchange.
 *
 * This plan is independent of self-gravity: Hydro, diffusion, and regridding
 * consume the same ghost state.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <tuple>
#include <vector>

#include "amr/exchange/CoordinateSeamMath.h"
#include "amr/storage/Block.h"
#include "amr/storage/MemoryPool.h"
#include "grid/CoordinateBoundary.h"
#include "physics/constant/PhysicalConstants.h"

namespace amr {

struct CoordinateSeamPlan {
    std::vector<CoordinateSeamTransfer> transfers;
};

struct SplitCoordinateSeamPlan {
    CoordinateSeamPlan pre_exchange_faces;
    CoordinateSeamPlan post_exchange_corners;
    CoordinateSeamPlan combined;
    std::array<bool, 6> mapped_faces{};
};

namespace seam_detail {

/** Bring a ghost center into the regular chart and record native basis flips. */
inline std::array<double, 3> regular_position(
    std::array<double, 3> point, int dimension, GridMetrics::Geometry geometry,
    double phi_lower, double phi_width, const std::array<bool, 6>& mapped_faces,
    std::array<std::int8_t, 3>& signs)
{
    const double pi = arch::constants::math::pi;
    const auto layout=GridMetrics::resolve_coordinate_layout(geometry,dimension);
    const int azimuth=layout.azimuth;
    const bool spherical=geometry==GridMetrics::Geometry::Spherical;
    const bool resolved_azimuth=layout.resolved_derivatives[azimuth];
    // Across r=0: (r,phi) -> (-r,phi+pi); for a sphere also
    // (theta,phi) -> (pi-theta,phi+pi). Basis signs follow those maps.
    if (mapped_faces[0] && point[0] < 0.) {
        point[0] = -point[0];
        // Axisymmetric basis continuation reverses ur/uphi at the radial
        // mirror, but z is unchanged. There is no resolved phi coordinate to
        // shift or wrap; in particular dimension-1 is z, not azimuth.
        if (resolved_azimuth) point[azimuth] += pi;
        signs[0] = -signs[0];
        signs[azimuth] = -signs[azimuth];
        if (spherical && dimension == 3) point[1] = pi - point[1];
    }
    if (mapped_faces[2] || mapped_faces[3]) {
        // Crossing r=0 may already have exchanged the two poles.
        // Across either pole: theta -> -theta or 2*pi-theta,
        // phi -> phi+pi; e_theta and e_phi reverse orientation.
        if (point[1] < 0.) {
            point[1] = -point[1];
            point[2] += pi;
            signs[1] = -signs[1];
            signs[2] = -signs[2];
        } else if (point[1] > pi) {
            point[1] = 2. * pi - point[1];
            point[2] += pi;
            signs[1] = -signs[1];
            signs[2] = -signs[2];
        }
    }
    if (resolved_azimuth)
        point[azimuth] = phi_lower
            + std::fmod(std::fmod(point[azimuth] - phi_lower, phi_width)
                        + phi_width, phi_width);
    return point;
}

/** Choose an active donor leaf at the mapped center, regardless of AMR level. */
inline int locate_donor(
    const std::map<std::tuple<int, int, int, int>, int>& leaves,
    std::array<double, 3> point, const std::array<double, 3>& lower,
    const std::array<double, 3>& upper,
    const std::array<int, 3>& root_blocks, int dimension, int max_level)
{
    for (int axis = 0; axis < dimension; ++axis) {
        if (!(point[axis] >= lower[axis] && point[axis] < upper[axis]))
            throw std::invalid_argument("Coordinate seam donor lies outside the physical domain");
    }
    for (int level = max_level; level >= 0; --level) {
        std::array<int, 3> key{};
        for (int axis = 0; axis < dimension; ++axis) {
            const int extent = root_blocks[axis] << level;
            const double fraction = (point[axis] - lower[axis])
                / (upper[axis] - lower[axis]);
            key[axis] = std::clamp(static_cast<int>(fraction * extent),
                                   0, extent - 1);
        }
        const auto found = leaves.find({level, key[0], key[1], key[2]});
        if (found != leaves.end()) return found->second;
    }
    throw std::invalid_argument("Coordinate seam has no active AMR donor");
}

/** Lower the donor center and three one-sided slopes to block-local storage. */
inline void donor_stencil(const Grid& grid,
    const std::array<double, 3>& point, CoordinateSeamTransfer& transfer)
{
    const std::array<double, 3> lower{grid.x1_min, grid.x2_min, grid.x3_min};
    const std::array<double, 3> step{grid.dx1, grid.dx2, grid.dx3};
    const std::array<int, 3> origin{grid.Is(), grid.Js(), grid.Ks()};
    const std::array<int, 3> extent{BLOCK_NX,
        grid.dim >= 2 ? BLOCK_NY : 1, grid.dim == 3 ? BLOCK_NZ : 1};
    std::array<int, 3> center=origin;
    std::array<int, 3> neighbor=origin;
    for (int axis = 0; axis < grid.dim; ++axis) {
        const double logical = (point[axis] - lower[axis]) / step[axis] - 0.5;
        const int local = std::clamp(static_cast<int>(std::floor(logical + 0.5)),
                                     0, extent[axis] - 1);
        center[axis] = origin[axis] + local;
        const double displacement = logical - local;
        int adjacent = local + (displacement < 0. ? -1 : 1);
        if (adjacent < 0 || adjacent >= extent[axis])
            adjacent = local + (displacement < 0. ? 1 : -1);
        neighbor[axis] = origin[axis] + adjacent;
        // Displacement is a fraction of a logical cell. Treat a centre match
        // within 1e-12 cell as zero neighbor weight; this is not a physical
        // distance tolerance. Edge donors can still require extrapolation.
        transfer.neighbor_weight[axis] = std::abs(displacement) < 1e-12
            ? 0. : displacement / static_cast<double>(adjacent - local);
    }
    transfer.source_center = grid.GetIndex(center[0], center[1], center[2]);
    for (int axis = 0; axis < 3; ++axis) {
        auto cell = center;
        cell[axis] = neighbor[axis];
        transfer.source_neighbor[axis] = grid.GetIndex(cell[0], cell[1], cell[2]);
    }
}

} // namespace seam_detail

// Zero area controls fluxes. A singular face owns a mapped ghost only
// when its chart has a donor. Measure the whole hierarchy, since a leaf
// of a full turn can itself span an arbitrarily narrow sector.
struct CoordinateSeamDomain {
    std::array<double, 3> lower{
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::infinity()};
    std::array<double, 3> upper{
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity()};

    void include(const Grid& grid)
    {
        lower[0] = std::min(lower[0], grid.x1_min);
        upper[0] = std::max(upper[0], grid.x1_max);
        lower[1] = std::min(lower[1], grid.x2_min);
        upper[1] = std::max(upper[1], grid.x2_max);
        lower[2] = std::min(lower[2], grid.x3_min);
        upper[2] = std::max(upper[2], grid.x3_max);
    }

    std::array<bool, 6> mapped_faces(const Grid& grid) const
    {
        std::array<bool, 6> faces{};
        if (grid.dim < 2 || (grid.geometry != "spherical" && grid.geometry != "cylindrical"))
            return faces;
        const auto geometry = GridMetrics::geometry_from_name(grid.geometry);
        const auto layout = GridMetrics::resolve_coordinate_layout(geometry, grid.dim);
        const int phi = layout.azimuth;
        constexpr double pi = arch::constants::math::pi;
        constexpr double tolerance = 64. * std::numeric_limits<double>::epsilon();
        if (layout.resolved_derivatives[phi]
            && std::abs((upper[phi] - lower[phi]) - 2. * pi) > tolerance * 2. * pi)
            return faces;

        // Crossing a spherical origin needs the entire reflected theta
        // interval. A pole only needs the azimuthal shift. In a hemisphere
        // the pole maps first, then the radial wall reflects its ghost strip.
        const bool spherical3d = geometry == GridMetrics::Geometry::Spherical && grid.dim == 3;
        const bool antipodal = !spherical3d
            || std::abs((lower[1] + upper[1]) - pi) <= tolerance * pi;
        faces[0] = antipodal && GridMetrics::IsCoordinateJoin(geometry, grid.dim, 0, lower[0]);
        faces[2] = GridMetrics::IsCoordinateJoin(geometry, grid.dim, 1, lower[1]);
        faces[3] = GridMetrics::IsCoordinateJoin(geometry, grid.dim, 1, upper[1]);
        return faces;
    }
};

/** Build immutable singular-face and transverse-corner operations from the
 * current active hierarchy. Active-face seam cells run before same-level and
 * coarse-fine exchange so coarse prolongation slopes near r=0 or spherical
 * poles read basis-flipped seam ghosts; transverse seam corners intersecting
 * interior or periodic neighbors run after corner exchange.
 */
inline SplitCoordinateSeamPlan make_split_coordinate_seam_plan(
    const std::shared_ptr<MemoryPool>& pool,
    std::span<const int> active_blocks, int dimension,
    std::array<bool, 3> periodic_axes = {false, false, false})
{
    SplitCoordinateSeamPlan split;
    if (active_blocks.empty() || dimension < 2 || dimension > 3) return split;
    const Grid& first = pool->GetBlock(active_blocks.front()).grid;
    const bool spherical = first.geometry == "spherical";
    if (!spherical && first.geometry != "cylindrical") return split;
    const auto geometry=GridMetrics::geometry_from_name(first.geometry);
    const auto layout=GridMetrics::resolve_coordinate_layout(geometry,dimension);
    CoordinateSeamDomain domain;
    const auto& lower = domain.lower;
    const auto& upper = domain.upper;
    std::array<int, 3> root_blocks{first.nblockx1, first.nblockx2,
                                    first.nblockx3};
    int max_level = 0;
    for (int id : active_blocks) {
        const Block& block = pool->GetBlock(id);
        const Grid& grid = block.grid;
        if (grid.geometry != first.geometry || grid.dim != dimension)
            throw std::invalid_argument("Coordinate seam blocks disagree on geometry");
        domain.include(grid);
        max_level = std::max(max_level, block.level);
    }
    split.mapped_faces = domain.mapped_faces(first);
    const bool origin = split.mapped_faces[0];
    const bool north = split.mapped_faces[2];
    const bool south = split.mapped_faces[3];
    if (!origin && !north && !south) return split;
    const int azimuth=layout.azimuth;
    const bool resolved_azimuth=layout.resolved_derivatives[azimuth];
    const double phi_width=resolved_azimuth?upper[azimuth]-lower[azimuth]:0.;

    // Leaf lookup is needed for a singular full-turn chart. Ordinary curved
    // domains retain their previous construction cost.
    std::map<std::tuple<int, int, int, int>, int> leaves;
    for (int id : active_blocks) {
        const Block& block = pool->GetBlock(id);
        if (!leaves.emplace(std::make_tuple(block.level,
                static_cast<int>(block.logical_x1),
                static_cast<int>(block.logical_x2),
                static_cast<int>(block.logical_x3)), id).second)
            throw std::invalid_argument("Coordinate seam has duplicate active leaf");
    }

    const auto wrap_periodic_axis = [&](int axis, double value) -> double {
        const double width = upper[axis] - lower[axis];
        if (!(width > 0.)) return value;
        double wrapped = lower[axis]
            + std::fmod(std::fmod(value - lower[axis], width) + width, width);
        if (wrapped >= upper[axis])
            wrapped = std::nextafter(upper[axis], lower[axis]);
        if (wrapped < lower[axis])
            wrapped = lower[axis];
        return wrapped;
    };

    const auto make_transfer = [&](int destination_id, int i, int j, int k) {
        const Grid& grid = pool->GetBlock(destination_id).grid;
        CoordinateSeamTransfer transfer;
        transfer.destination_id = destination_id;
        transfer.destination_cell = grid.GetIndex(i, j, k);
        const std::array<double, 3> ghost{
            grid.GetCellCenterX(i), grid.GetCellCenterY(j),
            grid.GetCellCenterZ(k)};
        auto mapped = seam_detail::regular_position(ghost, dimension,
            geometry, resolved_azimuth ? lower[azimuth] : 0., phi_width,
            split.mapped_faces, transfer.momentum_sign);
        for (int axis = 0; axis < dimension; ++axis) {
            if (periodic_axes[axis] && !(resolved_azimuth && axis == azimuth))
                mapped[axis] = wrap_periodic_axis(axis, mapped[axis]);
        }
        transfer.source_id = seam_detail::locate_donor(leaves, mapped,
            lower, upper, root_blocks, dimension, max_level);
        seam_detail::donor_stencil(
            pool->GetBlock(transfer.source_id).grid, mapped, transfer);
        return transfer;
    };

    for (int id : active_blocks) {
        const Block& block = pool->GetBlock(id);
        const Grid& grid = block.grid;
        const bool block_origin = origin && grid.x1_min == 0.;
        const bool block_north = north && grid.x2_min == lower[1];
        const bool block_south = south && grid.x2_max == upper[1];
        if (!block_origin && !block_north && !block_south) continue;

        const std::array<int, 3> active_lo{grid.Is(), grid.Js(), grid.Ks()};
        const std::array<int, 3> active_hi{grid.Ie(), grid.Je(), grid.Ke()};
        const std::array<int, 3> total_hi{
            grid.Is() + BLOCK_NX + grid.ng,
            dimension >= 2 ? grid.Js() + BLOCK_NY + grid.ng : 1,
            dimension == 3 ? grid.Ks() + BLOCK_NZ + grid.ng : 1};
        const std::array<int, 3> root_ext{
            std::max(1, root_blocks[0]) << block.level,
            std::max(1, root_blocks[1]) << block.level,
            std::max(1, root_blocks[2]) << block.level};
        const std::array<std::uint32_t, 3> logical{
            block.logical_x1, block.logical_x2, block.logical_x3};

        // First emit pure active-face seam transfers in the exact original
        // traversal order so existing single-face ordering stays unchanged.
        if (block_origin) {
            for (int k = grid.Ks(); k < grid.Ke(); ++k)
                for (int j = grid.Js(); j < grid.Je(); ++j)
                    for (int depth = 1; depth <= grid.ng; ++depth)
                        split.pre_exchange_faces.transfers.push_back(
                            make_transfer(id, grid.Is() - depth, j, k));
        }
        if (block_north) {
            for (int k = grid.Ks(); k < grid.Ke(); ++k)
                for (int i = grid.Is(); i < grid.Ie(); ++i)
                    for (int depth = 1; depth <= grid.ng; ++depth)
                        split.pre_exchange_faces.transfers.push_back(
                            make_transfer(id, i, grid.Js() - depth, k));
        }
        if (block_south) {
            for (int k = grid.Ks(); k < grid.Ke(); ++k)
                for (int i = grid.Is(); i < grid.Ie(); ++i)
                    for (int depth = 1; depth <= grid.ng; ++depth)
                        split.pre_exchange_faces.transfers.push_back(
                            make_transfer(id, i, grid.Je() - 1 + depth, k));
        }

        // Next emit multi-axis seam edges/corners where every non-singular
        // out-of-range axis crosses an interior neighbor or periodic boundary.
        const int k_begin = dimension == 3 ? 0 : grid.Ks();
        const int k_end = dimension == 3 ? total_hi[2] : grid.Ke();
        for (int k = k_begin; k < k_end; ++k) {
            for (int j = 0; j < total_hi[1]; ++j) {
                for (int i = 0; i < total_hi[0]; ++i) {
                    const bool s_origin = block_origin && i < active_lo[0];
                    const bool s_north = block_north && j < active_lo[1];
                    const bool s_south = block_south && j >= active_hi[1];
                    if (!s_origin && !s_north && !s_south) continue;

                    const std::array<int, 3> idx{i, j, k};
                    int out_axes = 0;
                    bool crosses_outer_wall = false;
                    for (int axis = 0; axis < dimension; ++axis) {
                        if (idx[axis] >= active_lo[axis] && idx[axis] < active_hi[axis])
                            continue;
                        ++out_axes;
                        const bool lower_side = idx[axis] < active_lo[axis];
                        const bool is_singular_side =
                            (axis == 0 && lower_side && s_origin)
                            || (axis == 1 && lower_side && s_north)
                            || (axis == 1 && !lower_side && s_south);
                        if (is_singular_side) continue;
                        const bool at_root_outer = lower_side
                            ? (logical[axis] == 0U)
                            : (static_cast<int>(logical[axis]) + 1 == root_ext[axis]);
                        const bool is_periodic = periodic_axes[axis]
                            || (resolved_azimuth && axis == azimuth);
                        if (at_root_outer && !is_periodic) {
                            crosses_outer_wall = true;
                            break;
                        }
                    }
                    if (out_axes < 2 || crosses_outer_wall) continue;
                    split.post_exchange_corners.transfers.push_back(
                        make_transfer(id, i, j, k));
                }
            }
        }
    }
    split.combined.transfers.reserve(
        split.pre_exchange_faces.transfers.size()
        + split.post_exchange_corners.transfers.size());
    split.combined.transfers.insert(
        split.combined.transfers.end(),
        split.pre_exchange_faces.transfers.begin(),
        split.pre_exchange_faces.transfers.end());
    split.combined.transfers.insert(
        split.combined.transfers.end(),
        split.post_exchange_corners.transfers.begin(),
        split.post_exchange_corners.transfers.end());
    return split;
}

inline CoordinateSeamPlan make_coordinate_seam_plan(
    const std::shared_ptr<MemoryPool>& pool,
    std::span<const int> active_blocks, int dimension,
    std::array<bool, 3> periodic_axes = {false, false, false})
{
    return make_split_coordinate_seam_plan(
        pool, active_blocks, dimension, periodic_axes).pre_exchange_faces;
}

/** Apply cached donor stencils to one Host state slot after ordinary exchange. */
inline void execute_coordinate_seam_plan(const CoordinateSeamPlan& plan,
    const std::shared_ptr<MemoryPool>& pool, FluidState Block::* state_ptr)
{
    for (const auto& transfer : plan.transfers) {
        const FluidState& source = pool->GetBlock(transfer.source_id).*state_ptr;
        FluidState& destination = pool->GetBlock(transfer.destination_id).*state_ptr;
        if (source.GetNumSpecies() != destination.GetNumSpecies())
            throw std::invalid_argument("Coordinate seam species counts disagree");
        const CoordinateSeamFields<const double> donor{
            source.rho.data(), source.mom_u.data(), source.mom_v.data(),
            source.mom_w.data(), source.eng.data(), source.enuc_rate.data(),
            source.mass_fractions.data(), source.block_total_size_,
            source.GetNumSpecies()};
        const CoordinateSeamFields<double> ghost{
            destination.rho.data(), destination.mom_u.data(),
            destination.mom_v.data(), destination.mom_w.data(),
            destination.eng.data(), destination.enuc_rate.data(),
            destination.mass_fractions.data(), destination.block_total_size_,
            destination.GetNumSpecies()};
        if (!apply_coordinate_seam_transfer(transfer, donor, ghost))
            throw std::invalid_argument("Coordinate seam donor has invalid fluid state");
    }
}

} // namespace amr

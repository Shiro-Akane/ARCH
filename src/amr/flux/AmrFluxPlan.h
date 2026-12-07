/**
 * @file AmrFluxPlan.h
 * @brief Value-independent, topology-scoped AMR flux registration plans.
 * Workflow:
 * 1. Read oriented hydro face fluxes and AMR level interfaces.
 * 2. Construct or apply conservative flux-register contributions.
 * 3. Return coarse-fine corrections to the stage conservation update.
 */

#pragma once

#include "amr/flux/AmrFluxMath.h"
#include "amr/storage/MemoryPool.h"
#include "numerics/curvilinear/GridMetrics.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <span>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace amr {

struct AmrFluxRouteKey {
    int source_block = -1;
    AmrAxis axis = AmrAxis::X;
    friend constexpr auto operator<=>(const AmrFluxRouteKey&,
                                      const AmrFluxRouteKey&) = default;
};

struct AmrFluxRegistrationRoute {
    AmrFluxRouteKey key{};
    AmrEndpoint source{};
    FluxRegistrationPlan plan{};
};

/**
 * One immutable plan for a topology epoch.  Routes contain geometry only;
 * face-flux values and integrator stage weights are execution-time inputs.
 */
struct AmrIncomingFluxRoute {
    AmrEndpoint source{};
    AmrAxis axis = AmrAxis::X;
    FluxRegistrationPlan plan{};
};

struct AmrFluxTopologyPlan {
    int partition_rank = 0, partition_size = 1;
    std::map<AmrEndpoint, int> owners;
    std::vector<AmrIncomingFluxRoute> incoming;

    int dimension = 0;
    int species_count = 0;
    TopologyEpoch epoch{};
    std::vector<int> active_blocks;
    std::vector<AmrEndpoint> active_endpoints;
    std::map<AmrEndpoint, int> pool_lowering;
    std::vector<AmrFluxRegistrationRoute> routes;
    std::map<AmrFluxRouteKey, std::size_t> route_index;
    std::uint64_t fingerprint = 0;
    // Exact native geometry snapshots, not field values or storage pointers.
    std::vector<Grid> native_grids;
    std::map<int,std::size_t> native_grid_index;

    const AmrFluxRegistrationRoute* find(int block_id, int direction) const
        noexcept
    {
        if (direction < 0 || direction >= dimension) return nullptr;
        const auto found = route_index.find({
            block_id, static_cast<AmrAxis>(direction)});
        return found == route_index.end() ? nullptr
                                         : &routes[found->second];
    }
};

namespace flux_plan_detail {

inline LogicalBlockKey logical_key(const Block& block, int dimension)
{
    return {dimension, block.level, block.logical_x1,
            block.logical_x2, block.logical_x3};
}

/** Compare the local geometry contract so an unbound cached seed cannot
 * authenticate a drifted hierarchy.
 */
inline bool same_grid_contract(const Grid& left, const Grid& right) noexcept
{
    return left.dim == right.dim && left.ng == right.ng
        && left.stride_y == right.stride_y
        && left.stride_z == right.stride_z
        && left.GetTotalSize() == right.GetTotalSize()
        && left.geometry == right.geometry
        && left.dx1 == right.dx1 && left.dx2 == right.dx2
        && left.dx3 == right.dx3
        && left.x1_min == right.x1_min && left.x1_max == right.x1_max
        && left.x2_min == right.x2_min && left.x2_max == right.x2_max
        && left.x3_min == right.x3_min && left.x3_max == right.x3_max;
}

inline int face_cell_count(int dimension, AmrAxis axis) noexcept
{
    switch (axis) {
    case AmrAxis::X:
        return (dimension >= 2 ? BLOCK_NY : 1)
            * (dimension == 3 ? BLOCK_NZ : 1);
    case AmrAxis::Y:
        return BLOCK_NX * (dimension == 3 ? BLOCK_NZ : 1);
    case AmrAxis::Z:
        return BLOCK_NX * (dimension >= 2 ? BLOCK_NY : 1);
    }
    return 0;
}

inline int face_cell_index(const LogicalAmrBox& box, AmrAxis axis)
{
    if (box.extent != std::array<std::uint32_t, 3>{1, 1, 1})
        throw std::invalid_argument("AMR flux destination is not one cell");
    switch (axis) {
    case AmrAxis::X: return box.first[2] * BLOCK_NY + box.first[1];
    case AmrAxis::Y: return box.first[2] * BLOCK_NX + box.first[0];
    case AmrAxis::Z: return box.first[1] * BLOCK_NX + box.first[0];
    }
    throw std::invalid_argument("invalid AMR flux axis");
}

inline int source_face_cell_index(const LogicalAmrBox& box, AmrAxis axis)
{
    return face_cell_index(box, axis);
}

inline std::array<std::int32_t, 3> face_cell_coordinates(
    int cell, AmrAxis axis, AmrSide side, int dimension)
{
    const int ny = dimension >= 2 ? BLOCK_NY : 1;
    const int nz = dimension == 3 ? BLOCK_NZ : 1;
    switch (axis) {
    case AmrAxis::X:
        return {side == AmrSide::Lower ? 0 : BLOCK_NX - 1,
                cell % ny, cell / ny};
    case AmrAxis::Y:
        return {cell % BLOCK_NX,
                side == AmrSide::Lower ? 0 : BLOCK_NY - 1,
                cell / BLOCK_NX};
    case AmrAxis::Z:
        return {cell % BLOCK_NX, cell / BLOCK_NX,
                side == AmrSide::Lower ? 0 : nz - 1};
    }
    throw std::invalid_argument("invalid AMR flux face");
}

struct CoarseFaceIndex {
    int i = 0;
    int j = 0;
    int k = 0;
    bool high = false;
};

inline CoarseFaceIndex coarse_face_index(const Grid& grid, int normal_direction, int coarse_face,
                                         int face_cell) {
    const int ny = grid.dim >= 2 ? BLOCK_NY : 1;
    CoarseFaceIndex index{grid.Is(), grid.Js(), grid.Ks(), coarse_face % 2 == 1};
    if (normal_direction == 0) {
        index.j += face_cell % ny;
        index.k += face_cell / ny;
        index.i += coarse_face % 2 == 0 ? 0 : BLOCK_NX - 1;
    } else if (normal_direction == 1) {
        index.i += face_cell % BLOCK_NX;
        index.k += face_cell / BLOCK_NX;
        index.j += coarse_face % 2 == 0 ? 0 : BLOCK_NY - 1;
    } else {
        index.i += face_cell % BLOCK_NX;
        index.j += face_cell / BLOCK_NX;
        index.k += coarse_face % 2 == 0 ? 0 : BLOCK_NZ - 1;
    }
    return index;
}

inline CoarseFaceIndex coarse_face_index(const Block& coarse, int normal_direction, int coarse_face,
                                         int face_cell) {
    return coarse_face_index(coarse.grid, normal_direction, coarse_face, face_cell);
}

inline double coarse_face_area(const Block& coarse, int normal_direction,
                               int coarse_face, int face_cell)
{
    const auto index = coarse_face_index(
        coarse, normal_direction, coarse_face, face_cell);
    return GridMetrics::FaceArea(
        GridMetrics::make_geometry_view(coarse.grid),
        normal_direction, index.i, index.j, index.k, index.high);
}

inline void append_fields(FluxRegistrationPlan& plan,
                          const AmrTransferOperation& prototype,
                          int species_count,
                          double moment_weight
                              = std::numeric_limits<double>::quiet_NaN())
{
    const auto append = [&](AmrField field, int component) {
        auto operation = prototype;
        operation.field = field;
        operation.component = component;
        if (field == AmrField::MomW && std::isfinite(moment_weight))
            operation.weight = moment_weight;
        plan.operations.push_back(std::move(operation));
    };
    append(AmrField::Rho, -1);
    append(AmrField::MomU, -1);
    append(AmrField::MomV, -1);
    append(AmrField::MomW, -1);
    append(AmrField::Energy, -1);
    for (int species = 0; species < species_count; ++species)
        append(AmrField::Species, species);
}

inline void append_registration_face(FluxRegistrationPlan& plan, const AmrEndpoint& source_endpoint,
                                     const Grid& source_grid, const AmrEndpoint& coarse_endpoint,
                                     const Grid* coarse_grid, int direction, int side,
                                     int species_count) {
    const int dimension = plan.dimension;
    const int nx = BLOCK_NX, ny = dimension >= 2 ? BLOCK_NY : 1, nz = dimension == 3 ? BLOCK_NZ : 1;
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                if ((direction == 0 && i != (side == 0 ? 0 : nx - 1)) ||
                    (direction == 1 && j != (side == 0 ? 0 : ny - 1)) ||
                    (direction == 2 && k != (side == 0 ? 0 : nz - 1)))
                    continue;
                const double fine_area = GridMetrics::FaceArea(
                    GridMetrics::make_geometry_view(source_grid), direction, source_grid.Is() + i,
                    source_grid.Js() + j, source_grid.Ks() + k, side == 1);
                if (!amr_plan_detail::is_finite_binary64(fine_area) || fine_area <= 0.0)
                    throw std::invalid_argument("invalid fine flux metric");
                const LogicalAmrBox source_face{{i + (direction == 0 && side == 1 ? 1 : 0),
                                                 j + (direction == 1 && side == 1 ? 1 : 0),
                                                 k + (direction == 2 && side == 1 ? 1 : 0)},
                                                {1, 1, 1}};

                if (coarse_grid != nullptr) {
                    int coarse_i = (source_endpoint.logical.logical_x1 & 1U) * (nx / 2) + i / 2;
                    int coarse_j =
                        dimension >= 2
                            ? (source_endpoint.logical.logical_x2 & 1U) * (ny / 2) + j / 2
                            : 0;
                    int coarse_k =
                        dimension == 3
                            ? (source_endpoint.logical.logical_x3 & 1U) * (nz / 2) + k / 2
                            : 0;
                    int coarse_cell = 0;
                    if (direction == 0)
                        coarse_cell = coarse_k * ny + coarse_j;
                    else if (direction == 1)
                        coarse_cell = coarse_k * nx + coarse_i;
                    else
                        coarse_cell = coarse_j * nx + coarse_i;
                    const int coarse_face = 2 * direction + (side == 0 ? 1 : 0);
                    const auto coarse_location =
                        coarse_face_index(*coarse_grid, direction, coarse_face, coarse_cell);
                    const double coarse_area = GridMetrics::FaceArea(
                        GridMetrics::make_geometry_view(*coarse_grid), direction, coarse_location.i,
                        coarse_location.j, coarse_location.k, coarse_location.high);
                    if (!amr_plan_detail::is_finite_binary64(coarse_area) || coarse_area <= 0.0)
                        throw std::invalid_argument("invalid coarse flux metric");
                    double moment_weight = std::numeric_limits<double>::quiet_NaN();
                    if (dimension == 2 && source_grid.geometry == "cylindrical") {
                        const double fine_moment = GridMetrics::AngularMomentumFaceMoment(
                            GridMetrics::make_geometry_view(source_grid), direction,
                            source_grid.Is() + i, source_grid.Js() + j, source_grid.Ks() + k,
                            side == 1);
                        const double coarse_moment = GridMetrics::AngularMomentumFaceMoment(
                            GridMetrics::make_geometry_view(*coarse_grid), direction,
                            coarse_location.i, coarse_location.j, coarse_location.k,
                            coarse_location.high);
                        if (!amr_plan_detail::is_finite_binary64(fine_moment) ||
                            !amr_plan_detail::is_finite_binary64(coarse_moment) ||
                            fine_moment <= 0.0 || coarse_moment <= 0.0)
                            throw std::invalid_argument("invalid azimuthal face moment");
                        moment_weight = fine_moment / coarse_moment;
                    }
                    if (direction == 0)
                        coarse_i = coarse_face % 2 == 0 ? 0 : nx - 1;
                    else if (direction == 1)
                        coarse_j = coarse_face % 2 == 0 ? 0 : ny - 1;
                    else
                        coarse_k = coarse_face % 2 == 0 ? 0 : nz - 1;
                    const AmrTransferOperation prototype{
                        0,
                        source_endpoint,
                        coarse_endpoint,
                        source_face,
                        {{coarse_i, coarse_j, coarse_k}, {1, 1, 1}},
                        static_cast<AmrAxis>(direction),
                        static_cast<AmrSide>(coarse_face % 2),
                        AmrField::Rho,
                        -1,
                        RefinementRule::FineFluxContribution,
                        fine_area / coarse_area,
                        1.0};
                    append_fields(plan, prototype, species_count, moment_weight);
                } else {
                    const AmrTransferOperation prototype{0,
                                                         source_endpoint,
                                                         source_endpoint,
                                                         source_face,
                                                         {{i, j, k}, {1, 1, 1}},
                                                         static_cast<AmrAxis>(direction),
                                                         static_cast<AmrSide>(side),
                                                         AmrField::Rho,
                                                         -1,
                                                         RefinementRule::CoarseFluxContribution,
                                                         1.0,
                                                         -1.0};
                    append_fields(plan, prototype, species_count);
                }
            }
        }
    }
}

class Fingerprint {
public:
    void u64(std::uint64_t value) noexcept
    {
        for (int shift = 0; shift < 64; shift += 8) {
            value_ ^= static_cast<std::uint8_t>(value >> shift);
            value_ *= UINT64_C(0x100000001b3);
        }
    }

    std::uint64_t value() const noexcept { return value_; }

private:
    std::uint64_t value_ = UINT64_C(0xcbf29ce484222325);
};

inline std::uint64_t compute_fingerprint(const AmrFluxTopologyPlan& plan)
    noexcept
{
    Fingerprint hash;
    hash.u64(4); // Geometry and local/remote route identity.
    hash.u64(plan.partition_rank);
    hash.u64(plan.partition_size);
    for (const auto& [endpoint, owner] : plan.owners) {
        hash.u64(endpoint.logical.dimension);
        hash.u64(endpoint.logical.level);
        hash.u64(endpoint.logical.logical_x1);
        hash.u64(endpoint.logical.logical_x2);
        hash.u64(endpoint.logical.logical_x3);
        hash.u64(endpoint.handle.uid.value);
        hash.u64(endpoint.handle.epoch.value);
        hash.u64(owner);
    }
    for (const auto& route : plan.incoming)
        hash.u64(route.plan.fingerprint);
    hash.u64(plan.native_grids.size());
    for (const auto& grid : plan.native_grids) {
        hash.u64(grid.geometry.size());
        for (unsigned char character : grid.geometry) hash.u64(character);
        for (int value : {grid.dim,grid.ng,grid.stride_y,grid.stride_z,grid.GetTotalSize(),
                          grid.nblockx1,grid.nblockx2,grid.nblockx3})
            hash.u64(static_cast<std::uint64_t>(value));
        for (double value : {grid.dx1,grid.dx2,grid.dx3,
                grid.x1_min,grid.x1_max,grid.x2_min,grid.x2_max,grid.x3_min,grid.x3_max})
            hash.u64(std::bit_cast<std::uint64_t>(value));
    }
    hash.u64(static_cast<std::uint64_t>(plan.dimension));
    hash.u64(static_cast<std::uint64_t>(plan.species_count));
    hash.u64(plan.epoch.value);
    hash.u64(static_cast<std::uint64_t>(plan.routes.size()));
    for (const auto& route : plan.routes) {
        hash.u64(static_cast<std::uint64_t>(route.key.source_block));
        hash.u64(static_cast<std::uint64_t>(axis_value(route.key.axis)));
        hash.u64(route.plan.fingerprint);
    }
    return hash.value();
}

} // namespace flux_plan_detail

inline bool matches_amr_flux_geometry(
    const AmrFluxTopologyPlan& plan, const MemoryPool& pool,
    std::span<const int> active, int source_block = -1)
{
    if (plan.native_grids.size() != active.size()
        || plan.active_blocks.size() != active.size()
        || plan.native_grid_index.size() != active.size())
        return false;
    const auto matches = [&](std::size_t index, int id) {
        if (plan.active_blocks[index] != id) return false;
        const auto& current=pool.GetBlock(id).grid;
        const auto& saved=plan.native_grids[index];
        return flux_plan_detail::same_grid_contract(saved,current)
            && saved.nblockx1 == current.nblockx1
            && saved.nblockx2 == current.nblockx2
            && saved.nblockx3 == current.nblockx3;
    };
    // Each patch-stage validates only its indexed source. Full-plan consumers
    // check all bindings once, not once for every patch/direction.
    if (source_block >= 0) {
        const auto found=plan.native_grid_index.find(source_block);
        return found != plan.native_grid_index.end() && matches(found->second,source_block);
    }
    for (std::size_t index=0;index<active.size();++index)
        if (!matches(index,active[index])) return false;
    return true;
}

inline void validate_amr_flux_topology_plan(const AmrFluxTopologyPlan& plan)
{
    if (plan.dimension < 1 || plan.dimension > 3
        || plan.species_count < 0 || !is_valid(plan.epoch)
        || plan.active_blocks.empty()
        || plan.active_blocks.size() != plan.active_endpoints.size()
        || plan.pool_lowering.size() != plan.active_blocks.size()
        || plan.route_index.size() != plan.routes.size())
        throw std::invalid_argument("invalid AMR flux topology plan");

    // Small synthetic logical-plan fixtures have no physical Grid snapshots.
    if (plan.native_grid_index.size() != plan.native_grids.size()
        || (!plan.native_grids.empty()
            && plan.native_grids.size() != plan.active_blocks.size()))
        throw std::invalid_argument("incomplete AMR flux geometry snapshots");
    for (std::size_t index=0;index<plan.native_grids.size();++index) {
        (void)GridMetrics::make_geometry_view(plan.native_grids[index]);
        const auto found=plan.native_grid_index.find(plan.active_blocks[index]);
        if (found==plan.native_grid_index.end() || found->second!=index)
            throw std::invalid_argument("invalid AMR native geometry index");
    }

    std::map<int, AmrEndpoint> endpoints_by_block;
    for (std::size_t index = 0; index < plan.active_blocks.size(); ++index) {
        const int block = plan.active_blocks[index];
        const auto& endpoint = plan.active_endpoints[index];
        const auto lowered = plan.pool_lowering.find(endpoint);
        if (block < 0 || endpoint.handle.epoch != plan.epoch
            || lowered == plan.pool_lowering.end() || lowered->second != block
            || !endpoints_by_block.emplace(block, endpoint).second)
            throw std::invalid_argument("invalid AMR flux endpoint binding");
    }

    for (std::size_t index = 0; index < plan.routes.size(); ++index) {
        const auto& route = plan.routes[index];
        const auto route_lookup = plan.route_index.find(route.key);
        const auto endpoint = endpoints_by_block.find(route.key.source_block);
        if (route_lookup == plan.route_index.end()
            || route_lookup->second != index || endpoint == endpoints_by_block.end()
            || endpoint->second != route.source || route.plan.operations.empty()
            || route.plan.dimension != plan.dimension
            || route.plan.scope.from_epoch != plan.epoch
            || route.plan.scope.to_epoch != plan.epoch)
            throw std::invalid_argument("invalid AMR flux route binding");
        validate_amr_plan(route.plan);
        for (const auto& operation : route.plan.operations) {
            if (operation.source != route.source
                || operation.axis != route.key.axis
                || operation.sign
                    != flux_math::registration_route_sign(operation.rule))
                throw std::invalid_argument("AMR flux route is not canonical");
        }
    }
    if (plan.partition_rank < 0 || plan.partition_rank >= plan.partition_size)
        throw std::invalid_argument("invalid AMR flux partition");
    for (const auto& incoming : plan.incoming) {
        validate_amr_plan(incoming.plan);
        if (plan.partition_size == 1 || incoming.plan.operations.empty() ||
            incoming.plan.dimension != plan.dimension ||
            incoming.plan.scope.from_epoch != plan.epoch ||
            incoming.plan.scope.to_epoch != plan.epoch)
            throw std::invalid_argument("invalid incoming AMR flux route");
        for (const auto& operation : incoming.plan.operations)
            if (operation.source != incoming.source || operation.axis != incoming.axis ||
                operation.rule != RefinementRule::FineFluxContribution ||
                !plan.pool_lowering.contains(operation.destination) ||
                !plan.owners.contains(operation.source) ||
                plan.owners.at(operation.source) == plan.partition_rank ||
                plan.owners.at(operation.destination) != plan.partition_rank)
                throw std::invalid_argument("incoming AMR flux owner binding drifted");
    }
    if (plan.fingerprint != flux_plan_detail::compute_fingerprint(plan))
        throw std::invalid_argument("AMR flux topology fingerprint mismatch");
}

/**
 * Compile every coarse-fine face exactly once for the current topology.
 * Complexity is O(blocks * face cells); stage execution performs an indexed
 * route lookup and never scans the hierarchy.
 */
inline AmrFluxTopologyPlan build_amr_flux_topology_plan(const MemoryPool& pool,
                                                        std::span<const int> active_blocks,
                                                        std::span<const BlockHandle> active_handles,
                                                        int dimension, int species_count,
                                                        const Grid* root = nullptr, int rank = 0,
                                                        int ranks = 1) {
    using namespace flux_plan_detail;
    if (dimension < 1 || dimension > 3 || species_count < 0
        || active_blocks.empty()
        || active_blocks.size() != active_handles.size())
        throw std::invalid_argument("invalid AMR flux topology inputs");

    if (rank < 0 || rank >= ranks || ranks < 1 ||
        (ranks > 1 && !root))
        throw std::invalid_argument("distributed AMR flux requires valid rank and root identity");
    if (ranks > 1)
        GridMetrics::resolve_public_chart(root->geometry, dimension);
    AmrFluxTopologyPlan result{};
    result.partition_rank = rank;
    result.partition_size = ranks;
    result.dimension = dimension;
    result.species_count = species_count;
    result.epoch = active_handles.front().epoch;
    if (!is_valid(result.epoch))
        throw std::invalid_argument("invalid AMR flux topology epoch");
    result.active_blocks.assign(active_blocks.begin(), active_blocks.end());
    result.active_endpoints.reserve(active_blocks.size());

    std::map<int, std::size_t> active_index;
    for (std::size_t index = 0; index < active_blocks.size(); ++index) {
        const int block_id = active_blocks[index];
        if (block_id < 0)
            throw std::invalid_argument("negative AMR flux block id");
        const Block& block = pool.GetBlock(block_id);
        if (!block.active || block.id != block_id
            || block.grid.dim != dimension
            || block.fluid_state.GetNumSpecies() != species_count
            || !is_valid(active_handles[index])
            || active_handles[index].epoch != result.epoch)
            throw std::invalid_argument("AMR flux active layout drifted");
        const AmrEndpoint endpoint{
            logical_key(block, dimension), active_handles[index]};
        if (!active_index.emplace(block_id, index).second
            || !result.pool_lowering.emplace(endpoint, block_id).second)
            throw std::invalid_argument("AMR flux lowering is not bijective");
        (void)GridMetrics::make_geometry_view(block.grid);
        result.native_grid_index.emplace(block_id,result.native_grids.size());
        result.native_grids.push_back(block.grid);
        result.active_endpoints.push_back(endpoint);
        result.owners.emplace(endpoint, rank);
        if (ranks > 1)
            block.RequireLogicalGeometryIdentity(*root);
    }

    const auto endpoint_for = [&](const BlockTopology& descriptor) {
        AmrEndpoint endpoint{descriptor.logical, descriptor.handle};
        if (descriptor.pool_index >= 0) {
            const auto found = active_index.find(descriptor.pool_index);
            if (found == active_index.end() || descriptor.owner_rank != rank ||
                logical_key(pool.GetBlock(descriptor.pool_index), dimension) != descriptor.logical)
                throw std::invalid_argument("AMR flux local neighbor binding drifted");
            endpoint = result.active_endpoints[found->second];
            if (is_valid(descriptor.handle) && descriptor.handle != endpoint.handle)
                throw std::invalid_argument("AMR flux local neighbor handle drifted");
        } else if (descriptor.owner_rank == rank || !root)
            throw std::invalid_argument("AMR flux remote endpoint has no owner");
        if (descriptor.owner_rank < 0 || descriptor.owner_rank >= ranks ||
            !is_valid(endpoint.handle) || endpoint.handle.epoch != result.epoch)
            throw std::invalid_argument("AMR flux remote owner/epoch drifted");
        const auto [it, inserted] = result.owners.emplace(endpoint, descriptor.owner_rank);
        if (!inserted && it->second != descriptor.owner_rank)
            throw std::invalid_argument("AMR flux conflicting endpoint owners");
        return endpoint;
    };
    const auto remote_grid = [&](const AmrEndpoint& endpoint) {
        const auto& key = endpoint.logical;
        if (!root || key.dimension != dimension || key.level < 0 ||
            key.level > kMaxRefinementLevel)
            throw std::invalid_argument("AMR remote flux geometry is unsupported");
        const std::array<int, 3> counts{root->nblockx1, root->nblockx2, root->nblockx3};
        const std::array<std::uint32_t, 3> coord{key.logical_x1, key.logical_x2, key.logical_x3};
        for (int axis = 0; axis < 3; ++axis)
            if (counts[axis] < 0 || (axis < dimension && counts[axis] == 0) ||
                (axis >= dimension && coord[axis] != 0) ||
                coord[axis] >= (static_cast<std::uint64_t>(std::max(counts[axis], 1)) << key.level))
                throw std::invalid_argument("AMR remote flux coordinate is outside root");
        return Block::MakeLogicalGrid(
            *root, key, (root->x1_max - root->x1_min) / (root->nblockx1 * BLOCK_NX),
            root->nblockx2 > 0 ? (root->x2_max - root->x2_min) / (root->nblockx2 * BLOCK_NY) : 0.,
            root->nblockx3 > 0 ? (root->x3_max - root->x3_min) / (root->nblockx3 * BLOCK_NZ) : 0.);
    };
    std::map<std::pair<AmrEndpoint, AmrAxis>, FluxRegistrationPlan> incoming;
    for (std::size_t index = 0; index < active_blocks.size(); ++index) {
        const int id = active_blocks[index];
        const Block& block = pool.GetBlock(id);
        const auto source = result.active_endpoints[index];
        for (int direction = 0; direction < dimension; ++direction) {
            AmrFluxRegistrationRoute route{};
            route.key = {id, static_cast<AmrAxis>(direction)};
            route.source = source;
            route.plan.dimension = dimension;
            route.plan.scope = {0, result.epoch, result.epoch};
            for (int side = 0; side < 2; ++side) {
                const auto& neighbors = block.face_neighbors[2 * direction + side];
                if (neighbors.count < 0 || neighbors.count > 4)
                    throw std::invalid_argument("AMR flux neighbor count invalid");
                if (neighbors.count == 0) {
                    if (neighbors.level_diff != 0)
                        throw std::invalid_argument("empty AMR face has a refinement relation");
                    continue;
                }
                if (neighbors.level_diff == 0)
                    continue;
                const int expected = neighbors.level_diff == -1 ? 1 : 1 << (dimension - 1);
                if ((neighbors.level_diff != -1 && neighbors.level_diff != 1) ||
                    neighbors.count != expected)
                    throw std::invalid_argument("AMR flux coarse-fine face is incomplete");
                for (int n = 0; n < neighbors.count; ++n) {
                    const auto& descriptor = neighbors.blocks[n];
                    const auto neighbor = endpoint_for(descriptor);
                    if (neighbor.logical.level != block.level + neighbors.level_diff)
                        throw std::invalid_argument("AMR flux neighbor level drifted");
                    // Only scalar/Grid topology is needed for remote metrics.
                    const Grid geometry = descriptor.pool_index >= 0
                                              ? pool.GetBlock(descriptor.pool_index).grid
                                              : remote_grid(neighbor);
                    if (neighbors.level_diff == -1)
                        append_registration_face(route.plan, source, block.grid, neighbor,
                                                 &geometry, direction, side, species_count);
                    else if (descriptor.owner_rank != rank) {
                        auto& receive = incoming[{neighbor, static_cast<AmrAxis>(direction)}];
                        receive.dimension = dimension;
                        receive.scope = route.plan.scope;
                        append_registration_face(receive, neighbor, geometry, source, &block.grid,
                                                 direction, side ^ 1, species_count);
                    }
                }
                if (neighbors.level_diff == 1)
                    append_registration_face(route.plan, source, block.grid, {}, nullptr, direction,
                                             side, species_count);
            }
            if (!route.plan.operations.empty()) {
                finalize_amr_plan(route.plan);
                result.routes.push_back(std::move(route));
            }
        }
    }
    for (auto& [key, plan] : incoming) {
        finalize_amr_plan(plan);
        result.incoming.push_back({key.first, key.second, std::move(plan)});
    }

    std::sort(result.routes.begin(), result.routes.end(),
              [](const auto& left, const auto& right) {
                  return std::tuple{left.source, left.key.axis}
                      < std::tuple{right.source, right.key.axis};
              });
    for (std::size_t index = 0; index < result.routes.size(); ++index)
        if (!result.route_index.emplace(result.routes[index].key, index).second)
            throw std::invalid_argument("duplicate AMR flux route");
    result.fingerprint = compute_fingerprint(result);
    validate_amr_flux_topology_plan(result);
    return result;
}

/**
 * Build the reflux geometry directly from coarse-fine topology.  The returned
 * plan stores area/volume only; callers pass dt to their executor.  It does
 * not inspect FluxRegister::HasData, so a device-only registration path does
 * not need to manufacture Host activity witnesses.
 */
inline RefluxPlan build_amr_reflux_topology_plan(
    const MemoryPool& pool, const AmrFluxTopologyPlan& topology)
{
    using namespace flux_plan_detail;
    validate_amr_flux_topology_plan(topology);
    if (!topology.native_grids.empty() && !matches_amr_flux_geometry(
            topology,pool,topology.active_blocks))
        throw std::invalid_argument("AMR reflux topology native geometry drifted");
    RefluxPlan result{};
    result.dimension = topology.dimension;
    result.scope = {0, topology.epoch, topology.epoch};
    for (std::size_t block_index = 0;
         block_index < topology.active_blocks.size(); ++block_index) {
        const int block_id = topology.active_blocks[block_index];
        const Block& block = pool.GetBlock(block_id);
        if (block.fluid_state.GetNumSpecies() != topology.species_count)
            throw std::invalid_argument("AMR reflux species layout drifted");
        const AmrEndpoint endpoint = topology.active_endpoints[block_index];
        for (int face = 0; face < 2 * topology.dimension; ++face) {
            const auto& neighbours = block.face_neighbors[face];
            if (neighbours.count == 0 || neighbours.level_diff != 1)
                continue;
            const AmrAxis axis = static_cast<AmrAxis>(face / 2);
            const AmrSide side = static_cast<AmrSide>(face % 2);
            const auto* route = topology.find(block_id, face / 2);
            if (route == nullptr)
                throw std::invalid_argument(
                    "AMR reflux face has no registration route");
            const int cells = face_cell_count(topology.dimension, axis);
            for (int cell = 0; cell < cells; ++cell) {
                const auto logical = face_cell_coordinates(
                    cell, axis, side, topology.dimension);
                const int i = block.grid.Is() + logical[0];
                const int j = block.grid.Js() + logical[1];
                const int k = block.grid.Ks() + logical[2];
                const double area = GridMetrics::FaceArea(
                    GridMetrics::make_geometry_view(block.grid),
                    axis_value(axis), i, j, k,
                    side == AmrSide::Upper);
                const double volume = GridMetrics::CellVolume(
                    GridMetrics::make_geometry_view(block.grid), i, j, k);
                if (!amr_plan_detail::is_finite_binary64(area)
                    || !amr_plan_detail::is_finite_binary64(volume)
                    || area <= 0.0 || volume <= 0.0)
                    throw std::invalid_argument(
                        "AMR reflux metric is nonpositive or nonfinite");
                double moment_weight = area / volume;
                if (topology.dimension == 2
                    && block.grid.geometry == "cylindrical") {
                    const double moment = GridMetrics::AngularMomentumFaceMoment(
                        GridMetrics::make_geometry_view(block.grid),
                        axis_value(axis), i, j, k,
                        side == AmrSide::Upper);
                    const double volume_moment =
                        GridMetrics::AngularMomentumVolumeMoment(
                            GridMetrics::make_geometry_view(block.grid),
                            i, j, k);
                    if (!amr_plan_detail::is_finite_binary64(moment)
                        || !amr_plan_detail::is_finite_binary64(volume_moment)
                        || moment <= 0.0 || volume_moment <= 0.0)
                        throw std::invalid_argument(
                            "AMR reflux azimuthal moment is nonpositive or nonfinite");
                    moment_weight = moment / volume_moment;
                }
                const LogicalAmrBox box{logical, {1, 1, 1}};
                const auto append = [&](AmrField field, int component,
                                        double weight) {
                    result.operations.push_back({
                        0, endpoint, endpoint, box, box, axis, side,
                        field, component, RefinementRule::RefluxCorrection,
                        weight,
                        side == AmrSide::Lower ? 1.0 : -1.0});
                };
                const double weight = area / volume;
                append(AmrField::Rho, -1, weight);
                append(AmrField::MomU, -1, weight);
                append(AmrField::MomV, -1, weight);
                append(AmrField::MomW, -1, moment_weight);
                append(AmrField::Energy, -1, weight);
                for (int species = 0;
                     species < topology.species_count; ++species)
                    append(AmrField::Species, species, weight);
            }
        }
    }
    finalize_amr_plan(result);
    return result;
}

} // namespace amr

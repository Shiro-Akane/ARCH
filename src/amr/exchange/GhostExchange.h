/**
 * @file GhostExchange.h
 * @brief Synchronizes same-level and coarse-fine AMR ghost cells.
 *
 * Host plan construction resolves neighbours and logical source/destination
 * cells. Execution binds those cells to block storage, using direct same-level
 * copies or the shared coarse-fine prolongation/restriction rules. Ghost
 * synchronization changes field data, not hierarchy ownership.
 * Workflow:
 * 1. Borrow stable AMR topology and native cell/face storage.
 * 2. Build or execute ghost, boundary and coarse-fine exchange plans.
 * 3. Return filled ghost state without changing active-cell ownership.
 */

#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <map>
#include <span>
#include <utility>
#include <vector>

#include "amr/exchange/CoarseFineCellPlan.h"
#include "amr/exchange/CoordinateSeamPlan.h"
#include "amr/exchange/ExchangePlan.h"
#include "amr/exchange/HostBoundaryPlan.h"
#include "amr/storage/Block.h"
#include "amr/topology/AmrTree.h"
#include "amr/transfer/AmrTransferPlans.h"
#include "amr/transfer/ConservativeRestriction.h"
#include "amr/transfer/LimitedLinearProlongation.h"
#include "amr/transfer/RegridTransferMath.h"
#include "core/policy/PolicyIds.h"
#include "data/GlobalDefs.h"

namespace amr {

inline arch::boundary::BoundaryType builtin_boundary_type_for_token(
    std::string_view token)
{
    using arch::boundary::BoundaryType;
    if (token == "user" || token == "inflow" || token == "dirichlet" || token == "neumann")
        return BoundaryType::Outflow;
    const auto parsed = arch::dispatch::parse_boundary(token);
    if (!parsed.ok)
        throw std::invalid_argument("Unknown physical boundary type: " + std::string(token));
    if (parsed.value == arch::dispatch::BoundaryFeature::Periodic)
        return BoundaryType::Periodic;
    if (parsed.value == arch::dispatch::BoundaryFeature::Reflecting)
        return BoundaryType::Reflecting;
    return BoundaryType::Outflow;
}

inline arch::boundary::BoundaryPlanInput make_builtin_boundary_plan_input(
    int dim, const std::array<std::string, 6>& face_tokens)
{
    arch::boundary::BoundaryPlanInput input{};
    input.dimension = dim;
    input.active_extent = {BLOCK_NX, dim >= 2 ? BLOCK_NY : 1, dim == 3 ? BLOCK_NZ : 1};
    input.ghost_depth = MAX_NG;
    input.faces.fill(arch::boundary::BoundaryType::Inactive);
    for (int face = 0; face < 2 * dim; ++face)
        input.faces[static_cast<std::size_t>(face)] =
            builtin_boundary_type_for_token(face_tokens[static_cast<std::size_t>(face)]);
    return input;
}

inline std::uint8_t compute_block_physical_wall_mask(
    const Block& block, const arch::boundary::BoundaryPlanInput& input,
    const std::array<bool, 6>& mapped_faces)
{
    if (block.level < 0 || block.level >= 60) return 0U;
    const Grid& grid = block.grid;
    const std::array<int, 3> root_counts{
        std::max(1, grid.nblockx1),
        std::max(1, grid.nblockx2),
        std::max(1, grid.nblockx3)};
    const std::array<std::uint32_t, 3> logical{
        block.logical_x1, block.logical_x2, block.logical_x3};
    std::uint8_t mask = 0U;
    for (int axis = 0; axis < input.dimension; ++axis) {
        const std::uint64_t extent =
            static_cast<std::uint64_t>(root_counts[axis]) << block.level;
        for (int side = 0; side < 2; ++side) {
            const int face = 2 * axis + side;
            const auto ftype = input.faces[static_cast<std::size_t>(face)];
            if (ftype == arch::boundary::BoundaryType::Periodic
                || ftype == arch::boundary::BoundaryType::Inactive)
                continue;
            const bool root_outer = side == 0
                ? (logical[axis] == 0U)
                : (static_cast<std::uint64_t>(logical[axis]) + 1ULL == extent);
            if (!root_outer) continue;
            if (block.face_neighbors[face].count > 0) continue;
            if (mapped_faces[face]) continue;
            mask |= static_cast<std::uint8_t>(1U << face);
        }
    }
    return mask;
}

class GhostExchange {
public:
    GhostExchange() = default;

    struct CachedPlans {
        std::vector<SameLevelExchangePlan> same_level;
        std::vector<SameLevelExchangePlan> same_level_corners;
        CoarseFineTransferPlan coarse_fine;
        CoordinateSeamPlan coordinate_seam_pre;
        CoordinateSeamPlan coordinate_seam_post;
        CoordinateSeamPlan coordinate_seam;
        std::vector<std::vector<std::size_t>> level_indices;
        std::optional<arch::boundary::BoundaryPlanInput> builtin_boundary_input;
        std::vector<std::uint8_t> physical_wall_masks;
    };

    /** Construct the complete shared logical exchange plan set without
     * mutating the committed topology cache. Both regular exchange and staged
     * CUDA regrid consume this single plan authority.
     */
    CachedPlans BuildPlans(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim,
        std::span<const BlockHandle> handles) const
    {
        if (!pool || !tree || dim < 1 || dim > 3)
            throw std::invalid_argument("invalid exchange plan construction context");
        const auto& active = tree->GetActiveBlocks();
        if (active.empty() || handles.size() != active.size())
            throw std::invalid_argument("exchange plans require committed handles");

        CachedPlans result;
        const auto periodic = resolve_periodic_axes(pool, tree, dim);
        result.same_level = BuildSameLevelPlans(pool, tree, dim, handles);
        for (const auto& plan : result.same_level)
            validate_same_level_phase_unique_writers(plan);
        result.coarse_fine = BuildCoarseFinePlan(pool, tree, dim, handles);
        if (dim >= 2) {
            const bool needs_corners = !result.coarse_fine.operations.empty()
                || std::any_of(result.same_level.begin(), result.same_level.end(),
                    [dim](const SameLevelExchangePlan& faces) {
                        return !faces.operations.empty()
                            && faces.operations.size()
                                < faces.blocks.size() * static_cast<std::size_t>(2 * dim);
                    });
            if (needs_corners) {
                for (const auto& faces : result.same_level) {
                    const int level = faces.blocks.empty()
                        ? 0 : faces.blocks.front().logical.level;
                    result.same_level_corners.push_back(
                        make_same_level_corner_completion_plan(
                            faces, periodic_level_extents(tree, level, dim, periodic)));
                }
            }
        }
        auto split_seam = make_split_coordinate_seam_plan(pool, active, dim, periodic);
        result.coordinate_seam_pre = std::move(split_seam.pre_exchange_faces);
        result.coordinate_seam_post = std::move(split_seam.post_exchange_corners);
        result.coordinate_seam = std::move(split_seam.combined);

        if (tree->HasBoundaryMetadata()) {
            const auto& names = tree->OuterBoundaryNames();
            bool valid_names = true;
            for (int f = 0; f < 2 * dim; ++f) {
                if (names[static_cast<std::size_t>(f)].empty()) {
                    valid_names = false;
                    break;
                }
            }
            if (valid_names) {
                result.builtin_boundary_input =
                    make_builtin_boundary_plan_input(dim, names);
                result.physical_wall_masks.reserve(active.size());
                for (const int id : active) {
                    result.physical_wall_masks.push_back(
                        compute_block_physical_wall_mask(
                            pool->GetBlock(id), *result.builtin_boundary_input,
                            split_seam.mapped_faces));
                }
            }
        }

        std::map<BlockHandle, std::size_t> indices;
        for (std::size_t i = 0; i < handles.size(); ++i)
            if (!indices.emplace(handles[i], i).second)
                throw std::invalid_argument("exchange cache has duplicate handles");
        for (const auto& plan : result.same_level) {
            auto& level = result.level_indices.emplace_back();
            level.reserve(plan.blocks.size());
            for (const auto& endpoint : plan.blocks)
                level.push_back(indices.at(endpoint.handle));
        }
        return result;
    }

    // One entry per exchange owner, not one entry per historical topology.
    // Logical plans contain no storage/view pointers. Slots, generations,
    // layouts and physical measures are deliberately rebound by each executor.
    // Geometry keys this cache because seam stencils store physical donor
    // weights; field/slot contents remain outside the key.
    // The returned reference is valid until the next cache miss on this owner.
    const CachedPlans& GetPlans(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim,
        std::span<const BlockHandle> handles) const
    {
        if (!pool || !tree || dim < 1 || dim > 3)
            throw std::invalid_argument("invalid exchange plan cache context");
        const auto& active = tree->GetActiveBlocks();
        if (active.empty() || handles.size() != active.size())
            throw std::invalid_argument("exchange cache requires committed handles");
        auto& key = cache_probe_;
        key.clear();
        key.reserve(3 + active.size() * 72);
        key.push_back(static_cast<std::uint64_t>(dim));
        key.push_back(active.size());
        for (std::size_t i = 0; i < active.size(); ++i) {
            if (!is_valid(handles[i]))
                throw std::invalid_argument("exchange cache has invalid handle");
            const auto& block = pool->GetBlock(active[i]);
            key.insert(key.end(), {
                static_cast<std::uint64_t>(active[i]),
                handles[i].uid.value, handles[i].epoch.value,
                static_cast<std::uint64_t>(block.level),
                block.logical_x1, block.logical_x2, block.logical_x3,
                static_cast<std::uint64_t>(block.fluid_state.GetNumSpecies())});
            // Seam donor positions/weights depend on chart and native
            // geometry, even if logical topology and handles are unchanged.
            // Preserve binary64 identity instead of a lossy numeric hash.
            const auto& grid = block.grid;
            key.push_back(grid.geometry.size());
            for (unsigned char byte : grid.geometry) key.push_back(byte);
            for (double value : {grid.x1_min,grid.x1_max,grid.x2_min,grid.x2_max,
                    grid.x3_min,grid.x3_max,grid.dx1,grid.dx2,grid.dx3})
                key.push_back(std::bit_cast<std::uint64_t>(value));

            key.insert(key.end(), {static_cast<std::uint64_t>(grid.dim),
                static_cast<std::uint64_t>(grid.nblockx1),
                static_cast<std::uint64_t>(grid.nblockx2),
                static_cast<std::uint64_t>(grid.nblockx3),
                static_cast<std::uint64_t>(grid.ng)});
            for (int face = 0; face < 2 * dim; ++face) {
                const auto& neighbor = block.face_neighbors[face];
                if (neighbor.count < 0 || neighbor.count > 4)
                    throw std::invalid_argument("exchange cache has invalid neighbor count");
                key.push_back(static_cast<std::uint64_t>(neighbor.count));
                key.push_back(static_cast<std::uint64_t>(neighbor.level_diff));
                for (const auto id : neighbor.ids)
                    key.push_back(static_cast<std::uint64_t>(id));
            }
        }
        key.push_back(static_cast<std::uint64_t>(tree->HasBoundaryMetadata() ? 1 : 0));
        if (tree->HasBoundaryMetadata()) {
            for (bool p : tree->PeriodicAxes())
                key.push_back(static_cast<std::uint64_t>(p ? 1 : 0));
            for (const auto& name : tree->OuterBoundaryNames()) {
                key.push_back(name.size());
                for (unsigned char byte : name) key.push_back(byte);
            }
        }
        // Exact equality avoids a fingerprint collision becoming a cache hit.
        if (cached_plans_ && key == cached_key_) {
            ++cache_hits_;
            return *cached_plans_;
        }
        auto candidate = std::make_unique<CachedPlans>(
            BuildPlans(pool, tree, dim, handles));
        cached_key_.swap(key);
        cached_plans_.swap(candidate);
        host_compiled_.clear();
        host_post_wall_compiled_.clear();
        ++cache_builds_;
        return *cached_plans_;
    }

    std::size_t PlanCacheBuilds() const noexcept { return cache_builds_; }
    std::size_t PlanCacheHits() const noexcept { return cache_hits_; }
    std::size_t HostPlanCacheBuilds() const noexcept { return host_cache_builds_; }

    SameLevelExchangePlan BuildSameLevelPlan(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim,
        std::span<const BlockHandle> handles = {}) const
    {
        auto plans = BuildSameLevelPlans(pool, tree, dim, handles);
        if (plans.size() != 1)
            throw std::invalid_argument(
                "one same-level plan cannot represent mixed AMR levels");
        return std::move(plans.front());
    }

    std::vector<SameLevelExchangePlan> BuildSameLevelPlans(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim,
        std::span<const BlockHandle> handles = {}) const
    {
        const auto& active_blocks = tree->GetActiveBlocks();
        if (active_blocks.empty())
            throw std::invalid_argument(
                "same-level exchange requires active blocks");
        if (handles.empty() || handles.size() != active_blocks.size())
            throw std::invalid_argument(
                "same-level exchange requires committed handles");

        std::map<int, std::size_t> active_index;
        std::map<int, std::vector<std::size_t>> indices_by_level;
        for (std::size_t index = 0; index < active_blocks.size(); ++index) {
            if (!active_index.emplace(active_blocks[index], index).second)
                throw std::invalid_argument(
                    "same-level active pool index is duplicated");
            const Block& block = pool->GetBlock(active_blocks[index]);
            indices_by_level[block.level].push_back(index);
        }

        std::vector<SameLevelExchangePlan> plans;
        plans.reserve(indices_by_level.size());
        for (const auto& [level, indices] : indices_by_level) {
            std::vector<SameLevelTopologyEntry> topology(indices.size());
            std::map<std::size_t, std::size_t> local_index;
            for (std::size_t local = 0; local < indices.size(); ++local) {
                const std::size_t global = indices[local];
                local_index.emplace(global, local);
                const Block& block = pool->GetBlock(active_blocks[global]);
                if (block.level != level)
                    throw std::logic_error(
                        "same-level grouping changed during plan construction");
                topology[local].logical = {
                    dim, block.level, block.logical_x1,
                    block.logical_x2, block.logical_x3};
                topology[local].handle = handles[global];
            }
            for (std::size_t local = 0; local < indices.size(); ++local) {
                const std::size_t global = indices[local];
                const Block& block = pool->GetBlock(active_blocks[global]);
                for (int face = 0; face < 2 * dim; ++face) {
                    const Block::FaceNeighbors& neighbors =
                        block.face_neighbors[face];
                    if (neighbors.count == 0 || neighbors.level_diff != 0)
                        continue;
                    if (neighbors.count != 1 || neighbors.ids[0] < 0)
                        throw std::invalid_argument(
                            "same-level face has invalid neighbor cardinality");
                    const auto found = active_index.find(neighbors.ids[0]);
                    if (found == active_index.end())
                        throw std::invalid_argument(
                            "same-level neighbor is not active");
                    const auto grouped = local_index.find(found->second);
                    if (grouped == local_index.end())
                        throw std::invalid_argument(
                            "same-level neighbor crossed a level group");
                    topology[local].neighbors[
                        static_cast<std::size_t>(face)] =
                        topology[grouped->second].logical;
                }
            }
            const TopologyEpoch epoch = topology.front().handle.epoch;
            plans.push_back(make_same_level_exchange_plan(
                topology, dim,
                {BLOCK_NX, dim >= 2 ? BLOCK_NY : 1,
                 dim == 3 ? BLOCK_NZ : 1},
                MAX_NG, epoch));
        }
        return plans;
    }

    CoarseFineTransferPlan BuildCoarseFinePlan(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim,
        std::span<const BlockHandle> handles) const
    {
        const auto& active_blocks = tree->GetActiveBlocks();
        if (active_blocks.empty())
            throw std::invalid_argument(
                "coarse-fine exchange requires active blocks");
        if (handles.size() != active_blocks.size())
            throw std::invalid_argument(
                "coarse-fine exchange requires committed handles");

        std::map<int, std::size_t> active_index;
        for (std::size_t index = 0; index < active_blocks.size(); ++index) {
            if (!active_index.emplace(active_blocks[index], index).second)
                throw std::invalid_argument(
                    "coarse-fine active pool index is duplicated");
        }

        CoarseFineTransferPlan plan{};
        plan.dimension = dim;
        plan.scope = {0, handles.front().epoch, handles.front().epoch};
        const auto append_fields = [&](const Block& source,
                                       const Block& destination,
                                       std::size_t source_index,
                                       std::size_t destination_index,
                                       int face, RefinementRule rule,
                                       const LogicalAmrBox& source_box,
                                       const LogicalAmrBox& destination_box) {
            const AmrEndpoint source_endpoint{
                logical_key(source, dim), handles[source_index]};
            const AmrEndpoint destination_endpoint{
                logical_key(destination, dim), handles[destination_index]};
            const int species = destination.fluid_state.GetNumSpecies();
            if (source.fluid_state.GetNumSpecies() != species)
                throw std::invalid_argument(
                    "coarse-fine blocks have inconsistent species counts");
            const auto append = [&](AmrField field, int component) {
                plan.operations.push_back({
                    0, source_endpoint, destination_endpoint,
                    source_box, destination_box,
                    static_cast<AmrAxis>(face / 2),
                    static_cast<AmrSide>(face % 2), field, component,
                    rule, 1.0, 1.0});
            };
            append(AmrField::Rho, -1);
            append(AmrField::MomU, -1);
            append(AmrField::MomV, -1);
            append(AmrField::MomW, -1);
            append(AmrField::Energy, -1);
            append(AmrField::EnucRate, -1);
            for (int component = 0; component < species; ++component)
                append(AmrField::Species, component);
        };

        for (std::size_t destination_index = 0;
             destination_index < active_blocks.size(); ++destination_index) {
            const Block& destination = pool->GetBlock(
                active_blocks[destination_index]);
            for (int face = 0; face < 2 * dim; ++face) {
                const Block::FaceNeighbors& neighbors =
                    destination.face_neighbors[face];
                if (neighbors.count == 0 || neighbors.level_diff == 0)
                    continue;
                if (neighbors.level_diff == -1) {
                    if (neighbors.count != 1 || neighbors.ids[0] < 0)
                        throw std::invalid_argument(
                            "fine block has invalid coarse neighbor");
                    const auto found = active_index.find(neighbors.ids[0]);
                    if (found == active_index.end())
                        throw std::invalid_argument(
                            "coarse ghost source is not active");
                    const Block& source = pool->GetBlock(neighbors.ids[0]);
                    const auto boxes = coarse_injection_boxes(
                        destination, face, dim);
                    append_fields(
                        source, destination, found->second,
                        destination_index, face,
                        RefinementRule::CoarseGhostInjection,
                        boxes.first, boxes.second);
                } else if (neighbors.level_diff == 1) {
                    for (int neighbor = 0; neighbor < neighbors.count;
                         ++neighbor) {
                        if (neighbors.ids[neighbor] < 0)
                            throw std::invalid_argument(
                                "coarse block has invalid fine neighbor");
                        const auto found = active_index.find(
                            neighbors.ids[neighbor]);
                        if (found == active_index.end())
                            throw std::invalid_argument(
                                "fine ghost source is not active");
                        const Block& source = pool->GetBlock(
                            neighbors.ids[neighbor]);
                        const auto boxes = fine_average_boxes(
                            source, face, dim);
                        append_fields(
                            source, destination, found->second,
                            destination_index, face,
                            RefinementRule::FineGhostAverage,
                            boxes.first, boxes.second);
                    }
                } else {
                    throw std::invalid_argument(
                        "coarse-fine neighbor level difference is invalid");
                }
            }
        }

        if (dim >= 2) {
            const auto periodic = resolve_periodic_axes(pool, tree, dim);
            const auto root_ext = root_block_extents(tree);
            const int max_oz = dim == 3 ? 1 : 0;
            for (std::size_t destination_index = 0;
                 destination_index < active_blocks.size(); ++destination_index) {
                const Block& destination = pool->GetBlock(
                    active_blocks[destination_index]);
                const std::array<int, 3> extents{
                    root_ext[0] << destination.level,
                    root_ext[1] << destination.level,
                    root_ext[2] << destination.level};
                for (int oz = -max_oz; oz <= max_oz; ++oz) {
                    for (int oy = -1; oy <= 1; ++oy) {
                        for (int ox = -1; ox <= 1; ++ox) {
                            const int rank = (ox != 0) + (oy != 0) + (oz != 0);
                            if (rank < 2) continue;
                            const std::array<int, 3> offset{ox, oy, oz};
                            int nx = static_cast<int>(destination.logical_x1) + ox;
                            int ny = static_cast<int>(destination.logical_x2) + oy;
                            int nz = static_cast<int>(destination.logical_x3) + oz;
                            if (!wrap_logical_coordinate(nx, extents[0], periodic[0], nx)
                                || !wrap_logical_coordinate(ny, extents[1], periodic[1], ny)
                                || (dim == 3 && !wrap_logical_coordinate(nz, extents[2], periodic[2], nz))) {
                                continue;
                            }
                            if (tree->FindBlock(destination.level, nx, ny, nz) != -1) {
                                continue;
                            }
                            int primary_face = 0;
                            for (int a = 0; a < dim; ++a) {
                                if (offset[a] != 0) {
                                    primary_face = 2 * a + (offset[a] > 0 ? 1 : 0);
                                    break;
                                }
                            }
                            if (destination.level >= 1) {
                                const int cid = tree->FindBlock(
                                    destination.level - 1, nx >> 1, ny >> 1, nz >> 1);
                                if (cid != -1) {
                                    const auto found = active_index.find(cid);
                                    if (found == active_index.end())
                                        throw std::invalid_argument(
                                            "coarse diagonal ghost source is not active");
                                    const Block& source = pool->GetBlock(cid);
                                    const auto boxes = coarse_offset_injection_boxes(
                                        offset,
                                        {static_cast<std::uint32_t>(nx),
                                         static_cast<std::uint32_t>(ny),
                                         static_cast<std::uint32_t>(nz)},
                                        dim);
                                    append_fields(
                                        source, destination, found->second,
                                        destination_index, primary_face,
                                        RefinementRule::CoarseGhostInjection,
                                        boxes.first, boxes.second);
                                    continue;
                                }
                            }

                            const int fx = nx << 1;
                            const int fy = ny << 1;
                            const int fz = nz << 1;
                            const int dx_start = ox < 0 ? 1 : 0;
                            const int dy_start = oy < 0 ? 1 : 0;
                            const int dz_start = oz < 0 ? 1 : 0;
                            const int len_x = ox == 0 ? 2 : 1;
                            const int len_y = oy == 0 ? 2 : 1;
                            const int len_z = (dim == 3 && oz == 0) ? 2 : 1;
                            int found_fine = 0;
                            for (int dz = dz_start; dz < dz_start + len_z; ++dz) {
                                for (int dy = dy_start; dy < dy_start + len_y; ++dy) {
                                    for (int dx = dx_start; dx < dx_start + len_x; ++dx) {
                                        const int fid = tree->FindBlock(
                                            destination.level + 1,
                                            fx + dx, fy + dy, fz + dz);
                                        if (fid == -1) continue;
                                        const auto found = active_index.find(fid);
                                        if (found == active_index.end())
                                            throw std::invalid_argument(
                                                "fine diagonal ghost source is not active");
                                        const Block& source = pool->GetBlock(fid);
                                        const auto boxes = fine_offset_average_boxes(
                                            source, offset, dim);
                                        append_fields(
                                            source, destination, found->second,
                                            destination_index, primary_face,
                                            RefinementRule::FineGhostAverage,
                                            boxes.first, boxes.second);
                                        ++found_fine;
                                    }
                                }
                            }
                            if (found_fine != len_x * len_y * len_z) {
                                throw std::invalid_argument(
                                    "coarse-fine diagonal neighbor violates 2:1 proper nesting");
                            }
                        }
                    }
                }
            }
        }
        finalize_amr_plan(plan);
        return plan;
    }

    void ExecuteCoarseFinePlan(
        const CoarseFineTransferPlan& plan,
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim,
        FluidState Block::* state_ptr,
        std::span<const BlockHandle> handles)
    {
        const auto& active_blocks = tree->GetActiveBlocks();
        if (state_ptr == nullptr || plan.dimension != dim
            || handles.size() != active_blocks.size())
            throw std::invalid_argument(
                "coarse-fine Host execution view mismatch");

        struct CompiledTransfer {
            int source_id = -1;
            int destination_id = -1;
            int destination_cell = -1;
            std::array<int, 8> source_cells{};
            std::array<int, 6> slope_cells{};
            std::array<double, 3> fine_position{};
            std::array<double, 8> source_measures{};
            std::array<double, 8> source_moment_measures{};
            std::uint8_t source_count = 0;
            double source_measure_sum = 0.0;
            double source_moment_measure_sum = 0.0;
            RefinementRule rule = RefinementRule::CoarseGhostInjection;
        };
        std::map<LogicalBlockKey, std::size_t> active_index;
        int species_count = -1;
        for (std::size_t index = 0; index < active_blocks.size(); ++index) {
            const Block& block = pool->GetBlock(active_blocks[index]);
            if (!active_index.emplace(logical_key(block, dim), index).second)
                throw std::invalid_argument(
                    "coarse-fine Host view has duplicate logical block");
            if (!is_valid(handles[index])
                || handles[index].epoch != plan.scope.from_epoch)
                throw std::invalid_argument(
                    "coarse-fine Host view has stale handle");
            const int block_species = (block.*state_ptr).GetNumSpecies();
            if (species_count >= 0 && block_species != species_count)
                throw std::invalid_argument(
                    "coarse-fine Host species count mismatch");
            species_count = block_species;
        }
        if (species_count < 0)
            throw std::invalid_argument(
                "coarse-fine Host execution requires active blocks");

        const CoarseFineCellPlan cell_plan =
            compile_coarse_fine_cell_plan(plan, species_count);
        const auto cell_index = [](const Grid& grid,
                                   const LogicalAmrCell& cell) {
            const std::array<std::int64_t, 3> absolute{
                static_cast<std::int64_t>(grid.Is()) + cell[0],
                static_cast<std::int64_t>(grid.Js()) + cell[1],
                static_cast<std::int64_t>(grid.Ks()) + cell[2]};
            if (absolute[0] < 0 || absolute[0] >= grid.GetTotalX()
                || absolute[1] < 0 || absolute[1] >= grid.GetTotalY()
                || absolute[2] < 0 || absolute[2] >= grid.GetTotalZ())
                throw std::out_of_range(
                    "coarse-fine cell is outside Host block layout");
            return grid.GetIndex(
                static_cast<int>(absolute[0]),
                static_cast<int>(absolute[1]),
                static_cast<int>(absolute[2]));
        };

        std::vector<CompiledTransfer> compiled;
        compiled.reserve(cell_plan.transfers.size());
        for (const CoarseFineCellTransfer& transfer : cell_plan.transfers) {
            const auto source = active_index.find(transfer.source.logical);
            const auto destination = active_index.find(
                transfer.destination.logical);
            if (source == active_index.end()
                || destination == active_index.end()
                || handles[source->second] != transfer.source.handle
                || handles[destination->second]
                    != transfer.destination.handle)
                throw std::invalid_argument(
                    "coarse-fine logical endpoint is stale");
            const Block& source_block = pool->GetBlock(
                active_blocks[source->second]);
            const Block& destination_block = pool->GetBlock(
                active_blocks[destination->second]);
            if ((source_block.*state_ptr).GetNumSpecies() != species_count
                || (destination_block.*state_ptr).GetNumSpecies()
                    != species_count)
                throw std::invalid_argument(
                    "coarse-fine Host species count mismatch");
            CompiledTransfer lowered{};
            lowered.source_id = active_blocks[source->second];
            lowered.destination_id = active_blocks[destination->second];
            lowered.destination_cell = cell_index(
                destination_block.grid, transfer.destination_cell);
            lowered.source_count = transfer.source_count;
            lowered.fine_position = transfer.fine_position;
            lowered.rule = transfer.rule;
            const bool angular_momentum =
                source_block.grid.geometry == "cylindrical" && dim == 2
                && transfer.rule == RefinementRule::FineGhostAverage;
            if (lowered.source_count == 0
                || lowered.source_count > lowered.source_cells.size())
                throw std::invalid_argument(
                    "coarse-fine Host source count is invalid");
            for (std::size_t cell = 0; cell < lowered.source_count; ++cell) {
                lowered.source_cells[cell] = cell_index(
                    source_block.grid, transfer.source_cells[cell]);
                const LogicalAmrCell& logical =
                    transfer.source_cells[cell];

                // Cartesian fine cells have one common measure, so unit
                // weights preserve the existing arithmetic.  Curvilinear
                // restriction must use physical cell volumes.
                double measure = 1.0;
                if (source_block.grid.geometry != "cartesian") {
                    measure = GridMetrics::CellVolume(
                        GridMetrics::make_geometry_view(source_block.grid),
                        source_block.grid.Is() + logical[0],
                        source_block.grid.Js() + logical[1],
                        source_block.grid.Ks() + logical[2]);
                }
                if (!std::isfinite(measure) || measure <= 0.0)
                    throw std::invalid_argument(
                        "coarse-fine Host source measure is invalid");
                lowered.source_measures[cell] = measure;
                lowered.source_measure_sum += measure;
                if (angular_momentum) {
                    const double moment =
                        GridMetrics::AngularMomentumVolumeMoment(
                            GridMetrics::make_geometry_view(source_block.grid),
                            source_block.grid.Is() + logical[0],
                            source_block.grid.Js() + logical[1],
                            source_block.grid.Ks() + logical[2]);
                    if (!std::isfinite(moment) || moment <= 0.0)
                        throw std::invalid_argument(
                            "coarse-fine Host source moment is invalid");
                    lowered.source_moment_measures[cell] = moment;
                    lowered.source_moment_measure_sum += moment;
                }
            }
            if (lowered.rule == RefinementRule::CoarseGhostInjection) {
                for (std::size_t cell = 0;
                     cell < lowered.slope_cells.size(); ++cell)
                    lowered.slope_cells[cell] = cell_index(
                        source_block.grid, transfer.slope_cells[cell]);
            }
            if (!std::isfinite(lowered.source_measure_sum)
                || lowered.source_measure_sum <= 0.0)
                throw std::invalid_argument(
                    "coarse-fine Host source measure sum is invalid");
            if (angular_momentum
                && (!std::isfinite(lowered.source_moment_measure_sum)
                    || lowered.source_moment_measure_sum <= 0.0))
                throw std::invalid_argument(
                    "coarse-fine Host source moment sum is invalid");

            compiled.push_back(lowered);
        }

        struct GatheredTransfer {
            std::array<double, 6> fields{};
            std::vector<double> mass_fractions;
        };
        std::vector<GatheredTransfer> gathered;
        gathered.reserve(compiled.size());

        // Gather the complete plan before scattering.  Besides matching the
        // CUDA two-kernel execution, this prevents the fine-to-coarse route
        // from overwriting a coarse stencil needed by its reciprocal
        // coarse-to-fine route.

        for (const CompiledTransfer& transfer : compiled) {
            const FluidState& source =
                pool->GetBlock(transfer.source_id).*state_ptr;
            const prolongation_math::CompositionStencilView stencil{
                source.rho.data(), source.mass_fractions.data(),
                source.rho.size(), transfer.source_cells[0],
                transfer.slope_cells.data(), plan.dimension, species_count};
            const auto transfer_field = [&](const std::vector<double>& field,
                                            bool moment_measure) {
                if (transfer.rule == RefinementRule::CoarseGhostInjection)
                    return prolongation_math::reconstruct_field(
                        stencil, field.data(),
                        transfer.fine_position.data());
                const auto& measures = moment_measure
                    ? transfer.source_moment_measures
                    : transfer.source_measures;
                const double measure_sum = moment_measure
                    ? transfer.source_moment_measure_sum
                    : transfer.source_measure_sum;
                double integral = 0.0;
                for (std::size_t cell = 0;
                     cell < transfer.source_count; ++cell)
                    integral += restriction_math::weighted_conserved_value(
                        field[transfer.source_cells[cell]], measures[cell]);
                return restriction_math::restricted_average(
                    integral, measure_sum);
            };
            double density_integral = 0.0;
            for (std::size_t cell = 0;
                 cell < transfer.source_count; ++cell)
                density_integral +=
                    restriction_math::weighted_conserved_value(
                        source.rho[transfer.source_cells[cell]],
                        transfer.source_measures[cell]);
            GatheredTransfer values{};
            const bool angular_momentum =
                transfer.rule == RefinementRule::FineGhostAverage
                && transfer.source_moment_measure_sum > 0.0;
            values.fields = {
                transfer_field(source.rho, false),
                transfer_field(source.mom_u, false),
                transfer_field(source.mom_v, false),
                transfer_field(source.mom_w, angular_momentum),
                transfer_field(source.eng, false),
                transfer_field(source.enuc_rate, false)};
            values.mass_fractions.resize(
                static_cast<std::size_t>(species_count));
            if (transfer.rule == RefinementRule::CoarseGhostInjection) {
                const double fine_density = values.fields[0];
                const int closure_species =
                    prolongation_math::composition_closure_species(stencil);
                const auto family =
                    prolongation_math::classify_composition_family(stencil, closure_species);
                if (family == prolongation_math::CompositionFamily::InvalidDensity)
                    throw std::runtime_error(
                        prolongation_math::invalid_prolongation_density_message());
                for (int species = 0; species < species_count; ++species)
                    values.mass_fractions[species] =
                        prolongation_math::reconstruct_mass_fraction(
                            stencil, family, fine_density, species,
                            transfer.fine_position.data(), closure_species);
            } else {
                for (int species = 0; species < species_count; ++species) {
                    double species_density_integral = 0.0;
                    for (std::size_t cell = 0;
                         cell < transfer.source_count; ++cell) {
                        const int source_cell = transfer.source_cells[cell];
                        species_density_integral +=
                            restriction_math::weighted_species_density(
                                source.rho[source_cell],
                                source.X(species, source_cell),
                                transfer.source_measures[cell]);
                    }
                    values.mass_fractions[species] =
                        restriction_math::restricted_mass_fraction(
                            species_density_integral, density_integral);
                }
            }
            gathered.push_back(std::move(values));
        }

        

        for (std::size_t index = 0; index < compiled.size(); ++index) {
            const CompiledTransfer& transfer = compiled[index];
            const GatheredTransfer& values = gathered[index];
            FluidState& destination =
                pool->GetBlock(transfer.destination_id).*state_ptr;
            destination.rho[transfer.destination_cell] = values.fields[0];
            destination.mom_u[transfer.destination_cell] = values.fields[1];
            destination.mom_v[transfer.destination_cell] = values.fields[2];
            destination.mom_w[transfer.destination_cell] = values.fields[3];
            destination.eng[transfer.destination_cell] = values.fields[4];
            destination.enuc_rate[transfer.destination_cell] = values.fields[5];
            for (int species = 0; species < species_count; ++species)
                destination.X(species, transfer.destination_cell) =
                    values.mass_fractions[species];
        }
    }

    void ExecuteExchange(
        std::shared_ptr<MemoryPool> pool, std::shared_ptr<AmrTree> tree,
        int dim, FluidState Block::* state_ptr,
        std::span<const BlockHandle> handles = {})
    {
        const auto& active_blocks = tree->GetActiveBlocks();
        if (handles.empty() || handles.size() != active_blocks.size())
            throw std::invalid_argument(
                "Host exchange requires committed handles");
        if (active_blocks.empty()) return;

        int n_species = pool->GetBlock(active_blocks[0]).fluid_state.GetNumSpecies();
        std::vector<HostExchangeBlockView> views;
        views.reserve(active_blocks.size());
        for (std::size_t index = 0; index < active_blocks.size(); ++index) {
            Block& block = pool->GetBlock(active_blocks[index]);
            FluidState& state = block.*state_ptr;
            if (state.GetNumSpecies() != n_species)
                throw std::invalid_argument(
                    "same-level blocks have inconsistent species counts");
            HostExchangeBlockView view{};
            view.logical = {
                dim, block.level, block.logical_x1,
                block.logical_x2, block.logical_x3};
            view.handle = handles[index];
            view.layout = {
                dim,
                {block.grid.Is(), block.grid.Js(), block.grid.Ks()},
                {block.grid.GetTotalX(), block.grid.GetTotalY(),
                 block.grid.GetTotalZ()},
                {1, block.grid.stride_y, block.grid.stride_z},
                block.grid.GetTotalSize()};
            view.conserved = {
                state.rho.data(), state.mom_u.data(), state.mom_v.data(),
                state.mom_w.data(), state.eng.data(), state.enuc_rate.data()};
            view.species = n_species == 0
                ? nullptr : state.mass_fractions.data();
            view.species_count = n_species;
            view.species_stride = block.grid.GetTotalSize();
            views.push_back(view);
        }
        const auto& plans = GetPlans(pool, tree, dim, handles);
        host_compiled_.resize(plans.same_level.size()+plans.same_level_corners.size());
        std::vector<HostExchangeBlockView> level_views;
        const auto execute_level=[&](const SameLevelExchangePlan& plan,
                                    std::size_t group,std::size_t cache_index) {
            level_views.clear();
            level_views.reserve(plan.blocks.size());
            for (const auto index : plans.level_indices[group])
                level_views.push_back(views[index]);
            auto& compiled = host_compiled_[cache_index];
            bool reusable = compiled.has_value()
                && compiled->blocks.size() == level_views.size()
                && compiled->species_count == n_species;
            for (std::size_t i = 0; i < level_views.size(); ++i) {
                const auto& view = level_views[i];
                // Pointers/stride and live storage remain validated on hits.
                exchange_detail::validate_host_view(plan, view);
                if (reusable && (compiled->layouts[i] != view.layout
                    || compiled->blocks[i].logical != view.logical
                    || compiled->blocks[i].handle != view.handle))
                    reusable = false;
            }
            if (!reusable) {
                auto candidate = compile_host_exchange_plan(plan, level_views);
                exchange_detail::validate_compiled_host_exchange_plan(
                    candidate, level_views);
                compiled = std::move(candidate);
                ++host_cache_builds_;
            }
            // The private compiled plan has passed complete fail-before-scatter
            // validation once. Above, every current view and topology identity
            // is still checked on each exchange before any destination write.
            exchange_detail::execute_prevalidated_host_exchange_plan(
                *compiled, level_views, host_workspace_);
        };
        execute_coordinate_seam_plan(plans.coordinate_seam_pre, pool, state_ptr);
        for(std::size_t group=0;group<plans.same_level.size();++group)
            execute_level(plans.same_level[group],group,group);
        ExecuteCoarseFinePlan(
            plans.coarse_fine, pool, tree, dim, state_ptr, handles);
        for(std::size_t group=0;group<plans.same_level_corners.size();++group)
            execute_level(plans.same_level_corners[group],group,plans.same_level.size()+group);

        execute_coordinate_seam_plan(plans.coordinate_seam_post, pool, state_ptr);
        if (plans.builtin_boundary_input && dim >= 2
            && plans.physical_wall_masks.size() == active_blocks.size()) {
            const auto canonical = arch::boundary::host::make_canonical_layout(dim);
            for (std::size_t idx = 0; idx < active_blocks.size(); ++idx) {
                const std::uint8_t mask = plans.physical_wall_masks[idx];
                if (mask == 0U) continue;
                auto& compiled = host_post_wall_compiled_[mask];
                if (!compiled.has_value()) {
                    const auto logical = arch::boundary::make_post_exchange_boundary_plan(
                        *plans.builtin_boundary_input, mask);
                    compiled = arch::boundary::host::compile(logical, canonical);
                }
                if (!compiled->transfers.empty()) {
                    Block& block = pool->GetBlock(active_blocks[idx]);
                    arch::boundary::host::execute(*compiled, block.*state_ptr);
                }
            }
        }
    }

    /** Deterministically verify phase-level single-writer disjointness and
     * full ghost-halo cell coverage across the complete pre-boundary +
     * coordinate-seam + same-level + coarse-fine + corner + post-wall pipeline.
     */
    static void ValidateDomainGhostCoverage(
        const CachedPlans& plans,
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree,
        int dim,
        std::span<const BlockHandle> handles)
    {
        if (!pool || !tree || dim < 1 || dim > 3)
            throw std::invalid_argument("invalid ghost coverage validation domain");
        const auto& active = tree->GetActiveBlocks();
        if (active.empty() || handles.size() != active.size())
            throw std::invalid_argument("ghost coverage requires committed handles");

        for (const auto& sl : plans.same_level)
            validate_same_level_phase_unique_writers(sl);
        for (const auto& slc : plans.same_level_corners)
            validate_same_level_phase_unique_writers(slc);

        std::map<BlockHandle, std::size_t> by_handle;
        std::map<int, std::size_t> by_id;
        for (std::size_t i = 0; i < active.size(); ++i) {
            by_handle.emplace(handles[i], i);
            by_id.emplace(active[i], i);
        }

        // Track whether each cell holds valid interior/neighbor/true-wall data
        // (false = uninitialized or fake pre-fill from a non-outer face).
        std::vector<std::vector<unsigned char>> authentic(active.size());
        const auto mark_logical = [&](std::size_t block_idx,
                                      int li, int lj, int lk, unsigned char val) {
            const Grid& g = pool->GetBlock(active[block_idx]).grid;
            const int i = g.Is() + li;
            const int j = (dim >= 2 ? g.Js() : 0) + lj;
            const int k = (dim == 3 ? g.Ks() : 0) + lk;
            authentic[block_idx][static_cast<std::size_t>(g.GetIndex(i, j, k))] = val;
        };
        const auto read_logical = [&](std::size_t block_idx,
                                      int li, int lj, int lk) -> unsigned char {
            const Grid& g = pool->GetBlock(active[block_idx]).grid;
            const int i = g.Is() + li;
            const int j = (dim >= 2 ? g.Js() : 0) + lj;
            const int k = (dim == 3 ? g.Ks() : 0) + lk;
            return authentic[block_idx][static_cast<std::size_t>(g.GetIndex(i, j, k))];
        };

        for (std::size_t b = 0; b < active.size(); ++b) {
            const Block& block = pool->GetBlock(active[b]);
            const Grid& g = block.grid;
            authentic[b].assign(static_cast<std::size_t>(g.GetTotalSize()), 0U);
            for (int k = 0; k < (dim == 3 ? BLOCK_NZ : 1); ++k)
                for (int j = 0; j < (dim >= 2 ? BLOCK_NY : 1); ++j)
                    for (int i = 0; i < BLOCK_NX; ++i)
                        mark_logical(b, i, j, k, 1U);

            if (plans.builtin_boundary_input && plans.physical_wall_masks.size() == active.size()) {
                const std::uint8_t mask = plans.physical_wall_masks[b];
                const auto pre_plan = arch::boundary::make_boundary_plan(*plans.builtin_boundary_input);
                for (std::size_t p = 0; p < pre_plan.phases().size(); ++p) {
                    const auto phase = pre_plan.phases()[p];
                    for (std::size_t idx = phase.first; idx < phase.first + phase.count; ++idx) {
                        const auto& op = pre_plan.operations()[idx];
                        const int f = 2 * static_cast<int>(op.axis) + static_cast<int>(op.side);
                        const bool true_wall = (mask & static_cast<std::uint8_t>(1U << f)) != 0U;
                        const unsigned char src_ok = read_logical(
                            b, op.source.i, op.source.j, op.source.k);
                        mark_logical(b, op.destination.i, op.destination.j, op.destination.k,
                                     (true_wall && src_ok) ? 1U : 0U);
                    }
                }
            }
        }

        const auto apply_seam = [&](const CoordinateSeamPlan& seam) {
            std::set<std::pair<int, int>> seam_dests;
            for (const auto& tr : seam.transfers) {
                if (!seam_dests.emplace(tr.destination_id, tr.destination_cell).second)
                    throw std::invalid_argument("coordinate seam has duplicate destination writer");
                const std::size_t dst_b = by_id.at(tr.destination_id);
                const std::size_t src_b = by_id.at(tr.source_id);
                if (!authentic[src_b][static_cast<std::size_t>(tr.source_center)])
                    throw std::invalid_argument("coordinate seam reads unauthenticated donor");
                authentic[dst_b][static_cast<std::size_t>(tr.destination_cell)] = 1U;
            }
        };
        const auto apply_same_level = [&](const SameLevelExchangePlan& sl) {
            for (const auto& phase : sl.phases) {
                struct PendingWrite { std::size_t b; int i, j, k; unsigned char ok; };
                std::vector<PendingWrite> writes;
                for (std::size_t idx = phase.first; idx < phase.first + phase.count; ++idx) {
                    const auto& op = sl.operations[idx];
                    const std::size_t src_b = by_handle.at(op.source.handle);
                    const std::size_t dst_b = by_handle.at(op.destination.handle);
                    const int ez = dim == 3 ? static_cast<int>(op.destination_box.extent[2]) : 1;
                    const int ey = dim >= 2 ? static_cast<int>(op.destination_box.extent[1]) : 1;
                    const int ex = static_cast<int>(op.destination_box.extent[0]);
                    for (int dz = 0; dz < ez; ++dz)
                        for (int dy = 0; dy < ey; ++dy)
                            for (int dx = 0; dx < ex; ++dx) {
                                const unsigned char ok = read_logical(
                                    src_b,
                                    op.source_box.first[0] + dx,
                                    dim >= 2 ? op.source_box.first[1] + dy : 0,
                                    dim == 3 ? op.source_box.first[2] + dz : 0);
                                writes.push_back({
                                    dst_b,
                                    op.destination_box.first[0] + dx,
                                    dim >= 2 ? op.destination_box.first[1] + dy : 0,
                                    dim == 3 ? op.destination_box.first[2] + dz : 0,
                                    ok});
                            }
                }
                for (const auto& w : writes) mark_logical(w.b, w.i, w.j, w.k, w.ok);
            }
        };

        apply_seam(plans.coordinate_seam_pre);
        for (const auto& sl : plans.same_level) apply_same_level(sl);

        if (!plans.coarse_fine.operations.empty()) {
            const int sp = pool->GetBlock(active.front()).fluid_state.GetNumSpecies();
            const auto cell_plan = compile_coarse_fine_cell_plan(plans.coarse_fine, sp);
            std::set<std::tuple<std::size_t, int, int, int>> cf_dests;
            struct PendingCf { std::size_t b; int i, j, k; unsigned char ok; };
            std::vector<PendingCf> cf_writes;
            cf_writes.reserve(cell_plan.transfers.size());
            for (const auto& tr : cell_plan.transfers) {
                const std::size_t src_b = by_handle.at(tr.source.handle);
                const std::size_t dst_b = by_handle.at(tr.destination.handle);
                if (!cf_dests.emplace(dst_b, tr.destination_cell[0],
                                      tr.destination_cell[1], tr.destination_cell[2]).second) {
                    throw std::invalid_argument(
                        "coarse-fine exchange phase has duplicate destination writer");
                }
                unsigned char ok = 1U;
                for (std::size_t c = 0; c < tr.source_count; ++c) {
                    ok = ok && read_logical(src_b, tr.source_cells[c][0],
                                            tr.source_cells[c][1], tr.source_cells[c][2]);
                }
                if (tr.rule == RefinementRule::CoarseGhostInjection) {
                    const Block& src_block = pool->GetBlock(active[src_b]);
                    const auto check_slope_cell = [&](const LogicalAmrCell& sc) -> bool {
                        if (read_logical(src_b, sc[0], sc[1], sc[2])) return true;
                        // Simultaneous coarse-fine gather reads Stage 1 interior
                        // seed only on a reciprocal fine-facing face before scatter
                        // overwrites it with FineGhostAverage; seams, same-level
                        // neighbors, and physical outer walls MUST already be authentic.
                        const int active_ext[3]{BLOCK_NX, dim >= 2 ? BLOCK_NY : 1, dim == 3 ? BLOCK_NZ : 1};
                        int out_count = 0, out_face = -1;
                        for (int axis = 0; axis < dim; ++axis) {
                            if (sc[axis] < 0) { ++out_count; out_face = 2 * axis; }
                            else if (sc[axis] >= active_ext[axis]) { ++out_count; out_face = 2 * axis + 1; }
                        }
                        return out_count == 1 && out_face >= 0
                            && src_block.face_neighbors[out_face].count > 0
                            && src_block.face_neighbors[out_face].level_diff == 1;
                    };
                    for (int a = 0; a < dim; ++a) {
                        ok = ok && check_slope_cell(tr.slope_cells[2 * a]);
                        ok = ok && check_slope_cell(tr.slope_cells[2 * a + 1]);
                    }
                }
                cf_writes.push_back({dst_b, tr.destination_cell[0],
                                     tr.destination_cell[1], tr.destination_cell[2], ok});
            }
            for (const auto& w : cf_writes) mark_logical(w.b, w.i, w.j, w.k, w.ok);
        }

        for (const auto& slc : plans.same_level_corners) apply_same_level(slc);
        apply_seam(plans.coordinate_seam_post);

        if (plans.builtin_boundary_input && dim >= 2
            && plans.physical_wall_masks.size() == active.size()) {
            for (std::size_t b = 0; b < active.size(); ++b) {
                const std::uint8_t mask = plans.physical_wall_masks[b];
                if (mask == 0U) continue;
                const auto post = arch::boundary::make_post_exchange_boundary_plan(
                    *plans.builtin_boundary_input, mask);
                for (const auto& phase : post.phases()) {
                    std::set<std::tuple<int, int, int>> phase_dests;
                    for (std::size_t idx = phase.first; idx < phase.first + phase.count; ++idx) {
                        const auto& op = post.operations()[idx];
                        if (!phase_dests.emplace(op.destination.i, op.destination.j, op.destination.k).second)
                            throw std::invalid_argument("post-exchange boundary phase has duplicate writer");
                        const unsigned char ok = read_logical(b, op.source.i, op.source.j, op.source.k);
                        if (!ok)
                            throw std::invalid_argument("post-exchange boundary reads unauthenticated ghost donor");
                        mark_logical(b, op.destination.i, op.destination.j, op.destination.k, 1U);
                    }
                }
            }
        }

        const int k_lo = dim == 3 ? -MAX_NG : 0;
        const int k_hi = dim == 3 ? BLOCK_NZ + MAX_NG : 1;
        const int j_lo = dim >= 2 ? -MAX_NG : 0;
        const int j_hi = dim >= 2 ? BLOCK_NY + MAX_NG : 1;
        for (std::size_t b = 0; b < active.size(); ++b) {
            for (int lk = k_lo; lk < k_hi; ++lk) {
                for (int lj = j_lo; lj < j_hi; ++lj) {
                    for (int li = -MAX_NG; li < BLOCK_NX + MAX_NG; ++li) {
                        if (!read_logical(b, li, lj, lk)) {
                            throw std::invalid_argument(
                                "AMR ghost coverage gap detected at block "
                                + std::to_string(active[b]) + " cell ("
                                + std::to_string(li) + "," + std::to_string(lj)
                                + "," + std::to_string(lk) + ")");
                        }
                    }
                }
            }
        }
    }

private:
    mutable std::vector<std::uint64_t> cached_key_;
    mutable std::vector<std::uint64_t> cache_probe_;
    mutable std::unique_ptr<CachedPlans> cached_plans_;
    mutable std::size_t cache_builds_ = 0, cache_hits_ = 0;
    mutable std::vector<std::optional<HostCompiledSameLevelExchangePlan>> host_compiled_;
    mutable std::map<std::uint8_t, std::optional<arch::boundary::host::HostCompiledBoundaryPlan>>
        host_post_wall_compiled_;
    std::size_t host_cache_builds_ = 0;
    HostExchangeWorkspace host_workspace_;

    static std::array<bool, 3> resolve_periodic_axes(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim)
    {
        if (tree->HasBoundaryMetadata()) return tree->PeriodicAxes();
        return infer_periodic_axes(pool, tree, dim);
    }

    static LogicalBlockKey logical_key(const Block& block, int dim)
    {
        return {dim, block.level, block.logical_x1,
                block.logical_x2, block.logical_x3};
    }

    static std::array<int, 3> active_extents(int dim)
    {
        return {BLOCK_NX, dim >= 2 ? BLOCK_NY : 1,
                dim == 3 ? BLOCK_NZ : 1};
    }

    static std::array<int, 3> root_block_extents(
        const std::shared_ptr<AmrTree>& tree)
    {
        const Grid& root = tree->GetRootGrid();
        return {std::max(1, root.nblockx1),
                std::max(1, root.nblockx2),
                std::max(1, root.nblockx3)};
    }

    static std::array<bool, 3> infer_periodic_axes(
        const std::shared_ptr<MemoryPool>& pool,
        const std::shared_ptr<AmrTree>& tree, int dim)
    {
        std::array<bool, 3> periodic{false, false, false};
        std::array<bool, 3> seen{false, false, false};
        for (const int id : tree->GetActiveBlocks()) {
            const Block& b = pool->GetBlock(id);
            const std::uint32_t coords[3]{
                b.logical_x1, b.logical_x2, b.logical_x3};
            for (int axis = 0; axis < dim; ++axis) {
                if (!seen[axis] && coords[axis] == 0) {
                    periodic[axis] = b.face_neighbors[2 * axis].count > 0;
                    seen[axis] = true;
                }
            }
            if (seen[0] && (dim < 2 || seen[1]) && (dim < 3 || seen[2])) {
                break;
            }
        }
        return periodic;
    }

    static std::array<int, 3> periodic_level_extents(
        const std::shared_ptr<AmrTree>& tree, int level, int dim,
        const std::array<bool, 3>& periodic)
    {
        const auto root = root_block_extents(tree);
        std::array<int, 3> extents{0, 0, 0};
        for (int axis = 0; axis < dim; ++axis) {
            if (periodic[axis]) extents[axis] = root[axis] << level;
        }
        return extents;
    }

    static bool wrap_logical_coordinate(
        int value, int extent, bool is_periodic, int& wrapped) noexcept
    {
        if (value >= 0 && value < extent) {
            wrapped = value;
            return true;
        }
        if (!is_periodic || extent <= 0) return false;
        wrapped = value % extent;
        if (wrapped < 0) wrapped += extent;
        return true;
    }

    static std::pair<LogicalAmrBox, LogicalAmrBox>
    coarse_offset_injection_boxes(
        const std::array<int, 3>& offset,
        const std::array<std::uint32_t, 3>& target_fine_logical,
        int dim)
    {
        const auto active = active_extents(dim);
        constexpr int coarse_cells = (MAX_NG + 1) / 2;
        LogicalAmrBox source{};
        LogicalAmrBox destination{};
        for (int axis = 0; axis < 3; ++axis) {
            if (axis >= dim) {
                source.first[axis] = destination.first[axis] = 0;
                source.extent[axis] = destination.extent[axis] = 1;
                continue;
            }
            const int half = active[axis] / 2;
            const int quadrant = static_cast<int>(target_fine_logical[axis] & 1U);
            if (offset[axis] == 0) {
                source.first[axis] = quadrant * half;
                source.extent[axis] = static_cast<std::uint32_t>(half);
                destination.first[axis] = 0;
                destination.extent[axis] = static_cast<std::uint32_t>(active[axis]);
            } else if (offset[axis] > 0) {
                source.first[axis] = quadrant * half;
                source.extent[axis] = coarse_cells;
                destination.first[axis] = active[axis];
                destination.extent[axis] = MAX_NG;
            } else {
                source.first[axis] = (quadrant + 1) * half - coarse_cells;
                source.extent[axis] = coarse_cells;
                destination.first[axis] = -MAX_NG;
                destination.extent[axis] = MAX_NG;
            }
        }
        return {source, destination};
    }

    static std::pair<LogicalAmrBox, LogicalAmrBox>
    fine_offset_average_boxes(
        const Block& fine, const std::array<int, 3>& offset, int dim)
    {
        const auto active = active_extents(dim);
        LogicalAmrBox source{};
        LogicalAmrBox destination{};
        for (int axis = 0; axis < 3; ++axis) {
            if (axis >= dim) {
                source.first[axis] = destination.first[axis] = 0;
                source.extent[axis] = destination.extent[axis] = 1;
            } else if (offset[axis] != 0) {
                const bool upper = offset[axis] > 0;
                source.first[axis] = upper ? 0 : active[axis] - 2 * MAX_NG;
                source.extent[axis] = 2 * MAX_NG;
                destination.first[axis] = upper ? active[axis] : -MAX_NG;
                destination.extent[axis] = MAX_NG;
            } else {
                const std::uint32_t logical = axis == 0
                    ? fine.logical_x1
                    : axis == 1 ? fine.logical_x2 : fine.logical_x3;
                source.first[axis] = 0;
                source.extent[axis] = static_cast<std::uint32_t>(active[axis]);
                destination.first[axis] = static_cast<std::int32_t>(
                    (logical & 1U) * static_cast<std::uint32_t>(active[axis] / 2));
                destination.extent[axis] = static_cast<std::uint32_t>(active[axis] / 2);
            }
        }
        return {source, destination};
    }

    static std::pair<LogicalAmrBox, LogicalAmrBox>
    coarse_injection_boxes(const Block& fine, int face, int dim)
    {
        const int normal = face / 2;
        const bool upper = (face & 1) != 0;
        const auto active = active_extents(dim);
        LogicalAmrBox source{};
        LogicalAmrBox destination{};
        for (int axis = 0; axis < 3; ++axis) {
            if (axis >= dim) {
                source.first[axis] = destination.first[axis] = 0;
                source.extent[axis] = destination.extent[axis] = 1;
            } else if (axis == normal) {
                const int coarse_cells = (MAX_NG + 1) / 2;
                source.first[axis] = upper
                    ? 0 : active[axis] - coarse_cells;
                source.extent[axis] = coarse_cells;
                destination.first[axis] = upper ? active[axis] : -MAX_NG;
                destination.extent[axis] = MAX_NG;
            } else {
                const std::uint32_t logical = axis == 0
                    ? fine.logical_x1
                    : axis == 1 ? fine.logical_x2 : fine.logical_x3;
                source.first[axis] = static_cast<std::int32_t>(
                    (logical & 1U) * static_cast<std::uint32_t>(
                        active[axis] / 2));
                source.extent[axis] = active[axis] / 2;
                destination.first[axis] = 0;
                destination.extent[axis] = active[axis];
            }
        }
        return {source, destination};
    }

    static std::pair<LogicalAmrBox, LogicalAmrBox>
    fine_average_boxes(const Block& fine, int face, int dim)
    {
        const int normal = face / 2;
        const bool upper = (face & 1) != 0;
        const auto active = active_extents(dim);
        LogicalAmrBox source{};
        LogicalAmrBox destination{};
        for (int axis = 0; axis < 3; ++axis) {
            if (axis >= dim) {
                source.first[axis] = destination.first[axis] = 0;
                source.extent[axis] = destination.extent[axis] = 1;
            } else if (axis == normal) {
                source.first[axis] = upper ? 0 : active[axis] - 2 * MAX_NG;
                source.extent[axis] = 2 * MAX_NG;
                destination.first[axis] = upper ? active[axis] : -MAX_NG;
                destination.extent[axis] = MAX_NG;
            } else {
                const std::uint32_t logical = axis == 0
                    ? fine.logical_x1
                    : axis == 1 ? fine.logical_x2 : fine.logical_x3;
                source.first[axis] = 0;
                source.extent[axis] = active[axis];
                destination.first[axis] = static_cast<std::int32_t>(
                    (logical & 1U) * static_cast<std::uint32_t>(
                        active[axis] / 2));
                destination.extent[axis] = active[axis] / 2;
            }
        }
        return {source, destination};
    }

};

} // namespace amr

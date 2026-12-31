/** Preview resource accounting and leaf geometry shared by the model initializers. */
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "amr/AMRControl.h"
#include "api/Preview.h"
#include "api/preview/ResourceEstimates.h"
#include "api/protocol/Json.h"
#include "physics/species/Species.h"

namespace arch::api {
struct MeshResult { detail::Json data; bool complete; bool constructed; };
struct MeshBudgetStop : std::runtime_error { using std::runtime_error::runtime_error; };

struct MeshBudget {
    std::chrono::steady_clock::time_point start;
    int capacity;
    int dimension;

    void check_time() const {
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(contract::mesh_seconds))
            throw MeshBudgetStop("mesh-time-budget");
    }

    void before_regrid(const amr::AMRControl& control, const amr::AmrTree& tree) const {
        check_time();
        std::int64_t required = control.pool->GetNumActiveBlocks();
        for (int id : tree.GetActiveBlocks()) {
            const auto flag = control.pool->GetBlock(id).refine_flag;
            if (flag == 1) required += 1 << dimension;
            // A coarsened parent needs a slot before its children can be released.
            if (flag == -1) ++required;
        }
        if (required > capacity) throw MeshBudgetStop("regrid-exceeds-working-capacity");
    }
};

// Invoked once per request. Keep the budget and JSON schema out of the
// EOS templates, leaving the model-specific refinement loops statically typed.
using MeshInitializer = std::function<void(amr::AMRControl&, int&, const MeshBudget&)>;

inline MeshResult BuildBoundedMesh(const SimConfig& config, const SpeciesManager& species,
                                   const PreviewRequest& request, const MeshInitializer& initialize) {
    using detail::Json;
    const auto start = std::chrono::steady_clock::now();
    const auto roots = RootBlockCount(config.grid.dim,
        {config.grid.nblockx1, config.grid.nblockx2, config.grid.nblockx3});
    if (!roots)
        throw std::invalid_argument("Root grid count is invalid or exceeds the int64 range");
    const auto cells = PaddedCells(config.grid.dim);
    // Three states plus deliberately conservative headroom for transfer plans,
    // backup states, species, geometry, exchange and response. This working-set
    // estimate is not an RSS guarantee; the worker has a separate process limit.
    const bool heat = config.physics.hydro_model == dispatch::HydroModelId::Srhd
        && config.physics.diffusion.use_diffusion;
    const std::int64_t bytes_per_slot = cells * (6LL + species.count() + heat) * 8 * 3 * 4 + 65536;
    const int configured_capacity = config.grid.amr_max_blocks > 0 ? config.grid.amr_max_blocks : 10000;
    const auto memory_capacity = std::int64_t(request.mesh_memory_mib) * 1024 * 1024 / bytes_per_slot;
    const int capacity = static_cast<int>(std::min<std::int64_t>({configured_capacity, request.mesh_max_blocks, memory_capacity}));
    auto result = Json::object({{"kind", "amr-leaf-mesh"}, {"version", "1"},
        {"dimension", config.grid.dim}, {"geometry", config.grid.geometry}, {"unit", "cm"},
        {"refinementRatio", 2}, {"balance", "face-neighbor-2:1"},
        {"configuredMaxLevel", config.amr.lrefinemax}, {"configuredMaxBlocks", configured_capacity},
        {"workingCapacity", capacity}, {"workingBudgetBytes", std::int64_t(request.mesh_memory_mib) * 1024 * 1024},
        {"budgetedBytesPerSlot", bytes_per_slot}, {"completedPasses", 0},
        {"complete", false}, {"limitedReason", Json()}, {"leaves", Json::array()},
        {"leafCount", 0}, {"levelCounts", Json::array()},
        {"resources", AmrResourceMetadata(config, species.count())},
        {"fieldOverlay", "separate uniform Init samples; not AMR cell averages"}});
    if (*roots > capacity) {
        result["limitedReason"] = "root-grid-exceeds-working-capacity";
        result["snapshot"] = "none";
        return {std::move(result), false, false};
    }
    amr::AMRControl control(capacity, config.grid.dim);
    control.tree->ConfigureRefinementSpecies(config.amr, species);
    bool complete = true;
    int passes = 0;
    try {
        initialize(control, passes, {start, capacity, config.grid.dim});
    } catch (const MeshBudgetStop& stop) {
        complete = false;
        result["limitedReason"] = stop.what();
    }
    auto leaves = Json::array();
    auto counts = Json::array();
    std::vector<int> level_counts(config.amr.lrefinemax + 1, 0);
    for (int id : control.tree->GetActiveBlocks()) {
        const auto& block = control.pool->GetBlock(id);
        ++level_counts.at(block.level);
        const auto& g = block.grid;
        const std::string key = std::to_string(block.level) + ":" + std::to_string(block.logical_x1)
            + ":" + std::to_string(block.logical_x2) + ":" + std::to_string(block.logical_x3);
        auto lower = Json::array({g.x1_min}); auto upper = Json::array({g.x1_max});
        auto shape = Json::array({amr::BLOCK_NX}); auto spacing = Json::array({(g.x1_max-g.x1_min)/amr::BLOCK_NX});
        if (config.grid.dim >= 2) {
            lower.push(g.x2_min); upper.push(g.x2_max); shape.push(amr::BLOCK_NY);
            spacing.push((g.x2_max-g.x2_min)/amr::BLOCK_NY);
        }
        if (config.grid.dim == 3) {
            lower.push(g.x3_min); upper.push(g.x3_max); shape.push(amr::BLOCK_NZ);
            spacing.push((g.x3_max-g.x3_min)/amr::BLOCK_NZ);
        }
        leaves.push(Json::object({{"logicalKey", key}, {"level", block.level},
            {"logicalIndex", Json::array({std::int64_t(block.logical_x1), std::int64_t(block.logical_x2), std::int64_t(block.logical_x3)})},
            {"lower", lower}, {"upper", upper}, {"cellShape", shape}, {"cellSpacing", spacing}}));
    }
    for (int level = 0; level <= config.amr.lrefinemax; ++level)
        counts.push(Json::object({{"level", level}, {"leafBlocks", level_counts[level]}}));
    result["leaves"] = leaves; result["levelCounts"] = counts;
    result["leafCount"] = std::int64_t(control.tree->GetActiveBlocks().size());
    result["complete"] = complete; result["completedPasses"] = passes;
    result["snapshot"] = "last-completed-balanced-hierarchy";
    return {std::move(result), complete, true};
}
} // namespace arch::api

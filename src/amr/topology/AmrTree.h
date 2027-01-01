/**
 * @file AmrTree.h
 * @brief Manages the hierarchy and active block list for AMR.
 *
 * The Host owns Morton lookup, leaf ordering, neighbour relations, and the
 * balanced refinement decision. Regridding prepares a candidate hierarchy
 * and logical transfer plans before committing the topology. Executors bind
 * those plans to storage without maintaining a second hierarchy algorithm.
 * Workflow:
 * 1. Receive current block identities and logical coordinates.
 * 2. Construct or validate the AMR tree and topology epoch.
 * 3. Publish changed topology only after a successful transaction.
 */

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "amr/transfer/AmrTransferPlans.h"
#include "amr/transfer/RegridExecutionPlan.h"
#include "amr/refinement/RefinementIndicatorMath.h"
#include "physics/diagnostics/JeansDiagnostics.h"
#include "amr/storage/MemoryPool.h"
#include "amr/topology/Morton.h"

#include "data/GlobalDefs.h"
#include "data/StateDiagnostics.h"
#include "grid/Grid.h"
#include "physics/diagnostics/VelocityDiagnostics.h"
#include "physics/species/Species.h"

namespace amr {

class AmrTree {
private:
    /**
     * @brief Owns one freshly allocated pool block until a logical owner records it.
     *
     * AllocateBlock makes the block active before any staging vector can record
     * its id.  Keeping that short ownership window in a non-copyable guard gives
     * the caller a strong per-allocation guarantee even when the recording
     * push_back (or a diagnostic observer immediately before it) throws.
     */
    class PoolBlockAllocationGuard {
    public:
        PoolBlockAllocationGuard(MemoryPool& pool, int id) noexcept
            : pool_(&pool), id_(id)
        {
        }

        PoolBlockAllocationGuard(const PoolBlockAllocationGuard&) = delete;
        PoolBlockAllocationGuard& operator=(const PoolBlockAllocationGuard&)
            = delete;
        PoolBlockAllocationGuard(PoolBlockAllocationGuard&&) = delete;
        PoolBlockAllocationGuard& operator=(PoolBlockAllocationGuard&&) = delete;

        ~PoolBlockAllocationGuard() noexcept
        {
            if (pool_ == nullptr) return;
            try {
                pool_->FreeBlock(id_);
            } catch (...) {
                std::terminate();
            }
        }

        int id() const noexcept { return id_; }

        void transfer_to(std::vector<int>& allocated)
        {
            allocated.push_back(id_);
            pool_ = nullptr;
        }

    private:
        MemoryPool* pool_ = nullptr;
        int id_ = -1;
    };

    std::shared_ptr<MemoryPool> pool;
    std::vector<int> active_blocks; // List of active block IDs

    // Global Domain (root-level grid topology)
    Grid root_grid;
    double root_dx1, root_dx2, root_dx3;
    std::array<bool, 3> periodic_axes_{false, false, false};
    std::array<std::string, 6> outer_boundary_names_{};
    bool boundary_metadata_configured_ = false;
    std::vector<int> refinement_species_indices;
    using ThermodynamicEvaluator = std::function<void(const FluidState&,const Grid&,
        std::vector<double>*,std::vector<double>*,std::vector<double>*)>;
    ThermodynamicEvaluator thermodynamic_evaluator;
    using JeansEvaluator = std::function<JeansDiagnostics::Resolution(
        const FluidVector&, const double*, const GridMetrics::GeometryView&, int, int)>;
    JeansEvaluator jeans_evaluator;
    int deferred_initial_refinement_passes = 0;

public:
    AmrTree(std::shared_ptr<MemoryPool> memory_pool) : pool(memory_pool) {}

    int GetRootGridDim() const { return root_grid.dim; }
    /** Immutable native domain identity for IO; no geometry reconstruction. */
    const Grid& GetRootGrid() const { return root_grid; }
    /**
     * @brief Installs the EOS-backed pressure/temperature batch evaluator.
     *
     * A type-erased batch callback keeps regridding shared by ideal, tabular,
     * and Helmholtz closures.
     */
    void SetThermodynamicEvaluator(ThermodynamicEvaluator evaluator)
    {
        thermodynamic_evaluator = std::move(evaluator);
    }

    /** Bind the current immutable EOS; no result or stage state is cached. */
    void SetJeansEvaluator(JeansEvaluator evaluator)
    {
        jeans_evaluator = std::move(evaluator);
    }

    /** Inspect active accepted cells only, through authoritative EOS and metrics.
     */
    double MinimumJeansCells(const Block& block) const
    {
        if (!jeans_evaluator)
            throw std::runtime_error("JENS requires the current EOS evaluator before regridding.");
        const auto& state = block.fluid_state;
        const auto& grid = block.grid;
        const auto geometry = GridMetrics::make_geometry_view(grid);
        std::vector<double> fractions(state.GetNumSpecies());
        double minimum = std::numeric_limits<double>::infinity();
        for (int k=grid.Ks();k<grid.Ke();++k)
            for (int j=grid.Js();j<grid.Je();++j)
                for (int i=grid.Is();i<grid.Ie();++i) {
                    const int cell=grid.GetIndex(i,j,k);
                    for (int species=0;species<state.GetNumSpecies();++species)
                        fractions[species]=state.X(species,cell);
                    const auto value=[&] {

                        return jeans_evaluator(state.get(cell),fractions.data(),geometry,i,j);
                    }();
                    if (value.status!=JeansDiagnostics::Status::valid)
                        throw std::runtime_error("JENS rejected nonfinite, nonpositive or unrepresentable accepted state.");
                    minimum=std::min(minimum,value.cells);
                }
        return minimum;
    }

    /** Construct authoritative geometry for one complete logical child family.
     * No pool destination or accepted field is allocated/published by this hook.
     */
    Block CandidateParentGeometry(std::span<const int> siblings) const
    {
        if(siblings.size()!=static_cast<std::size_t>(1<<root_grid.dim))
            throw std::logic_error("candidate parent requires a complete child family");
        const auto& first=pool->GetBlock(siblings.front());
        if(first.level<=0 || (first.logical_x1&1)
            || (root_grid.dim>=2 && (first.logical_x2&1))
            || (root_grid.dim==3 && (first.logical_x3&1)))
            throw std::logic_error("candidate parent requires the lower logical child");
        for(std::size_t child=0;child<siblings.size();++child) {
            const auto& block=pool->GetBlock(siblings[child]);
            if(block.level!=first.level
                || block.logical_x1!=first.logical_x1+int(child&1)
                || block.logical_x2!=first.logical_x2+(root_grid.dim>=2?int((child>>1)&1):0)
                || block.logical_x3!=first.logical_x3+(root_grid.dim==3?int((child>>2)&1):0))
                throw std::logic_error("candidate parent child order/identity mismatch");
        }
        Block candidate{};
        candidate.level=first.level-1;
        candidate.logical_x1=first.logical_x1>>1;
        candidate.logical_x2=first.logical_x2>>1;
        candidate.logical_x3=first.logical_x3>>1;
        candidate.InitGeometry(root_grid,root_dx1,root_dx2,root_dx3);
        return candidate;
    }

    /** Preflight the real restricted parent without publishing a pool block.
     */
    bool CandidateParentResolved(const SimConfig& config, std::span<const int> siblings) const
    {
        auto candidate=CandidateParentGeometry(siblings);
        const auto& first=pool->GetBlock(siblings.front());
        candidate.fluid_state.Preallocate(candidate.grid.GetTotalSize());
        candidate.fluid_state.InitSpecies(first.fluid_state.GetNumSpecies());
        const Block* children[8]{};
        for (std::size_t child=0;child<siblings.size();++child)
            children[child]=&pool->GetBlock(siblings[child]);
        const auto status=candidate.TryAverageToCoarse(children,root_grid.dim,
            config.numerics.sml_rho,config.numerics.min_eint);

        // Existing-geometry inadmissible parents retain their original local
        // preflight veto; other contract failures remain fatal.
        if(status==regrid_math::Status::CoarseFluid) return false;
        if(status!=regrid_math::Status::Ok)
            throw std::runtime_error(regrid_math::status_message(status));
        // The same W/V-restricted candidate feeds authoritative EOS/JENS.
        return !config.amr.refine_on_jeans
            || MinimumJeansCells(candidate)>=config.amr.jeans_cells;
    }

    /** @brief Defers initial thermodynamic regridding until the EOS is live. */
    void DeferInitialRefinement(int passes)
    {
        deferred_initial_refinement_passes = std::max(0, passes);
    }

    /** @brief Returns and clears deferred initial AMR passes. */
    int ConsumeDeferredInitialRefinement()
    {
        const int passes = deferred_initial_refinement_passes;
        deferred_initial_refinement_passes = 0;
        return passes;
    }

    void ConfigureRefinementSpecies(const AmrConfig& config, const SpeciesManager& species)
    {
        refinement_species_indices.clear();
        if (!config.refine_on_species) return;
        if (config.refine_all_species) {
            for (int index = 0; index < species.count(); ++index) refinement_species_indices.push_back(index);
            return;
        }
        for (const std::string& name : config.refine_species_names) {
            const int index = species.GetSpeciesID(name);
            if (index < 0) throw std::invalid_argument("Unknown AMR species indicator: " + name);
            refinement_species_indices.push_back(index);
        }
    }

    /**
     * @brief Initialize the Level 0 root blocks.
     */
    void InitRootGrid(const SimConfig& config, int n_species) {
        if (config.amr.lrefinemin < 0 ||
            config.amr.lrefinemax < config.amr.lrefinemin ||
            config.amr.lrefinemax > kMaxRefinementLevel) {
            throw std::invalid_argument("AMR refinement levels must satisfy 0 <= lrefinemin <= lrefinemax <= 15.");
        }

        const uint64_t refinement_scale = uint64_t{1} << config.amr.lrefinemax;
        const auto coordinate_supported = [refinement_scale](int root_blocks) {
            return static_cast<uint64_t>(std::max(root_blocks, 1)) * refinement_scale - 1u
                   <= kMortonCoordinateMask;
        };
        if (!coordinate_supported(config.grid.nblockx1) ||
            !coordinate_supported(config.grid.nblockx2) ||
            !coordinate_supported(config.grid.nblockx3)) {
            throw std::invalid_argument("AMR root-block extent exceeds the 20-bit Morton coordinate range at lrefinemax.");
        }

        // Populate root grid from user config
        root_grid = Grid(amr::MAX_NG,
                         config.grid.x1_min, config.grid.x1_max,
                         config.grid.x2_min, config.grid.x2_max,
                         config.grid.x3_min, config.grid.x3_max,
                         config.grid.nblockx1, config.grid.nblockx2, config.grid.nblockx3);
        root_grid.dim = config.grid.dim;
        root_grid.geometry = config.grid.geometry;


        // Root-level cell spacing
        double total_x1_len = config.grid.x1_max - config.grid.x1_min;
        double total_x2_len = config.grid.x2_max - config.grid.x2_min;
        double total_x3_len = config.grid.x3_max - config.grid.x3_min;

        root_dx1 = total_x1_len / (root_grid.nblockx1 * BLOCK_NX);
        root_dx2 = (root_grid.nblockx2 > 0) ? total_x2_len / (root_grid.nblockx2 * BLOCK_NY) : 0.0;
        root_dx3 = (root_grid.nblockx3 > 0) ? total_x3_len / (root_grid.nblockx3 * BLOCK_NZ) : 0.0;

        active_blocks.clear();

        int loop_k = std::max(1, root_grid.nblockx3);
        int loop_j = std::max(1, root_grid.nblockx2);
        int loop_i = std::max(1, root_grid.nblockx1);

        for (int k = 0; k < loop_k; ++k) {
            for (int j = 0; j < loop_j; ++j) {
                for (int i = 0; i < loop_i; ++i) {
                    PoolBlockAllocationGuard allocation(
                        *pool, pool->AllocateBlock());
                    const int id = allocation.id();
                    Block& b = pool->GetBlock(id);

                    b.level = 0;
                    b.logical_x1 = i;
                    b.logical_x2 = j;
                    b.logical_x3 = k;
                    b.morton_code = encodeMorton(0, i, j, k);
                    b.InitGeometry(root_grid, root_dx1, root_dx2, root_dx3);
                    b.fluid_state.InitSpecies(n_species);
                    b.state_next.InitSpecies(n_species);
                    b.state_scratch.InitSpecies(n_species);

                    allocation.transfer_to(active_blocks);
                }
            }
        }

        // Sort blocks by morton code (Z-curve)
        SortActiveBlocks();

        // The first initial-refinement pass also relies on face_neighbors in
        // RippleCheck(). Populate the root-level cache during initialization so the
        // 2:1 balance constraint is enforced from the very first pass.
        UpdateNeighbors(config);
    }

    /**
     * @brief Validate leaf topology, partition completeness, and full Moore
     * (face, edge, and corner) 2:1 proper nesting without mutating any state.
     */
    static void ValidateLeafTopology(
        const SimConfig& config,
        const std::vector<int>& levels,
        const std::vector<uint32_t>& logical_x1,
        const std::vector<uint32_t>& logical_x2,
        const std::vector<uint32_t>& logical_x3)
    {
        const size_t count = levels.size();
        if (count == 0 || logical_x1.size() != count || logical_x2.size() != count ||
            logical_x3.size() != count) {
            throw std::invalid_argument("Checkpoint AMR leaf metadata is inconsistent.");
        }
        if (config.grid.dim < 1 || config.grid.dim > 3) {
            throw std::invalid_argument("AMR leaf topology requires dimension in [1, 3].");
        }
        if (config.amr.lrefinemin < 0 ||
            config.amr.lrefinemax < config.amr.lrefinemin ||
            config.amr.lrefinemax > kMaxRefinementLevel) {
            throw std::invalid_argument("AMR refinement levels must satisfy 0 <= lrefinemin <= lrefinemax <= 15.");
        }

        const int dim = config.grid.dim;
        const uint64_t refinement_scale = uint64_t{1} << config.amr.lrefinemax;
        const auto coordinate_supported = [refinement_scale](int root_blocks) {
            return static_cast<uint64_t>(std::max(root_blocks, 1)) * refinement_scale - 1u
                   <= kMortonCoordinateMask;
        };
        if (!coordinate_supported(config.grid.nblockx1) ||
            !coordinate_supported(config.grid.nblockx2) ||
            !coordinate_supported(config.grid.nblockx3)) {
            throw std::invalid_argument("AMR root-block extent exceeds the 20-bit Morton coordinate range at lrefinemax.");
        }

        const std::array<int, 3> root_ext{
            std::max(1, config.grid.nblockx1),
            dim >= 2 ? std::max(1, config.grid.nblockx2) : 1,
            dim == 3 ? std::max(1, config.grid.nblockx3) : 1};
        const std::array<bool, 3> periodic{
            config.grid.x1l_boundary_type == "periodic" && config.grid.x1r_boundary_type == "periodic",
            dim >= 2 && config.grid.x2l_boundary_type == "periodic" && config.grid.x2r_boundary_type == "periodic",
            dim == 3 && config.grid.x3l_boundary_type == "periodic" && config.grid.x3r_boundary_type == "periodic"};

        std::set<uint64_t> morton_set;
        int max_level = 0;
        for (size_t i = 0; i < count; ++i) {
            const int lv = levels[i];
            if (lv < 0 || lv > config.amr.lrefinemax) {
                throw std::invalid_argument("Checkpoint leaf level is outside the configured AMR range.");
            }
            max_level = std::max(max_level, lv);
            const uint64_t ext_x = static_cast<uint64_t>(root_ext[0]) << lv;
            const uint64_t ext_y = dim >= 2 ? (static_cast<uint64_t>(root_ext[1]) << lv) : 1ULL;
            const uint64_t ext_z = dim == 3 ? (static_cast<uint64_t>(root_ext[2]) << lv) : 1ULL;
            if (logical_x1[i] >= ext_x || logical_x2[i] >= ext_y || logical_x3[i] >= ext_z) {
                throw std::invalid_argument("Checkpoint leaf logical coordinates exceed domain extent.");
            }
            const uint64_t code = encodeMorton(lv, logical_x1[i], logical_x2[i], logical_x3[i]);
            if (!morton_set.insert(code).second) {
                throw std::invalid_argument("Checkpoint AMR leaf topology contains duplicate leaves.");
            }
        }

        // Each finest axis has at most 2^20 positions. Unique in-domain
        // leaves are disjoint once we exclude ancestors before adding each
        // volume, so even a full 3D partition needs at most 2^60 units.
        static_assert(3 * std::bit_width(kMortonCoordinateMask) < std::numeric_limits<uint64_t>::digits);
        uint64_t finest_units = 0;
        for (size_t i = 0; i < count; ++i) {
            const int lv = levels[i];
            for (int anc = 0; anc < lv; ++anc) {
                const int shift = lv - anc;
                const uint64_t anc_code = encodeMorton(
                    anc, logical_x1[i] >> shift,
                    dim >= 2 ? (logical_x2[i] >> shift) : 0U,
                    dim == 3 ? (logical_x3[i] >> shift) : 0U);
                if (morton_set.contains(anc_code)) {
                    throw std::invalid_argument("Checkpoint AMR leaf topology contains overlapping octants.");
                }
            }
            const int scale_shift = dim * (max_level - lv);
            finest_units += uint64_t{1} << scale_shift;
        }
        const uint64_t root_count = static_cast<uint64_t>(root_ext[0]) * root_ext[1] * root_ext[2];
        const uint64_t expected_units = root_count << (dim * max_level);
        if (finest_units != expected_units) {
            throw std::invalid_argument("Checkpoint AMR leaf topology does not partition the root domain.");
        }

        const auto wrap_coord = [](int val, int ext, bool is_per, int& out) noexcept -> bool {
            if (val >= 0 && val < ext) { out = val; return true; }
            if (!is_per || ext <= 0) return false;
            out = val % ext;
            if (out < 0) out += ext;
            return true;
        };

        // Enforce full Moore-neighborhood (face, edge, and corner) 2:1 proper nesting.
        const int max_oy = dim >= 2 ? 1 : 0;
        const int max_oz = dim == 3 ? 1 : 0;
        for (size_t i = 0; i < count; ++i) {
            const int lv = levels[i];
            if (lv <= 1) continue;
            const int ext_x = root_ext[0] << lv;
            const int ext_y = dim >= 2 ? (root_ext[1] << lv) : 1;
            const int ext_z = dim == 3 ? (root_ext[2] << lv) : 1;
            for (int oz = -max_oz; oz <= max_oz; ++oz) {
                for (int oy = -max_oy; oy <= max_oy; ++oy) {
                    for (int ox = -1; ox <= 1; ++ox) {
                        if (ox == 0 && oy == 0 && oz == 0) continue;
                        int nx = static_cast<int>(logical_x1[i]) + ox;
                        int ny = static_cast<int>(logical_x2[i]) + oy;
                        int nz = static_cast<int>(logical_x3[i]) + oz;
                        if (!wrap_coord(nx, ext_x, periodic[0], nx)
                            || (dim >= 2 && !wrap_coord(ny, ext_y, periodic[1], ny))
                            || (dim == 3 && !wrap_coord(nz, ext_z, periodic[2], nz))) {
                            continue;
                        }
                        for (int coarse_lv = 0; coarse_lv <= lv - 2; ++coarse_lv) {
                            const int shift = lv - coarse_lv;
                            const uint64_t coarse_code = encodeMorton(
                                coarse_lv,
                                static_cast<uint32_t>(nx >> shift),
                                dim >= 2 ? static_cast<uint32_t>(ny >> shift) : 0U,
                                dim == 3 ? static_cast<uint32_t>(nz >> shift) : 0U);
                            if (morton_set.contains(coarse_code)) {
                                throw std::invalid_argument(
                                    "Checkpoint AMR leaf topology violates full Moore 2:1 proper nesting.");
                            }
                        }
                    }
                }
            }
        }
    }

    bool HasBoundaryMetadata() const noexcept { return boundary_metadata_configured_; }
    const std::array<bool, 3>& PeriodicAxes() const noexcept { return periodic_axes_; }
    const std::array<std::string, 6>& OuterBoundaryNames() const noexcept { return outer_boundary_names_; }

    /**
     * @brief Rebuild active AMR leaves from checkpoint topology records.
     *
     * Accept topology records in any order. Checkpoint I/O separately owns
     * the positional row order of serialized fields. Keep the previous tree
     * recoverable until the sorted leaves and their neighbours are ready.
     */
    void LoadLeafGrid(const SimConfig& config, int n_species,
                      const std::vector<int>& levels,
                      const std::vector<uint32_t>& logical_x1,
                      const std::vector<uint32_t>& logical_x2,
                      const std::vector<uint32_t>& logical_x3)
    {
        ValidateLeafTopology(config, levels, logical_x1, logical_x2, logical_x3);
        if (!pool) {
            throw std::logic_error("AMR tree has no bound MemoryPool.");
        }
        const size_t count = levels.size();
        if (n_species < 0) {
            throw std::invalid_argument("AMR leaf species count must be non-negative.");
        }
        if (count > static_cast<size_t>(pool->GetMaxBlocks())) {
            throw std::runtime_error("AMR MemoryPool exhausted! Increase MaxBlocks.");
        }

        Grid candidate_root(amr::MAX_NG,
                            config.grid.x1_min, config.grid.x1_max,
                            config.grid.x2_min, config.grid.x2_max,
                            config.grid.x3_min, config.grid.x3_max,
                            config.grid.nblockx1, config.grid.nblockx2, config.grid.nblockx3);
        candidate_root.dim = config.grid.dim;
        candidate_root.geometry = config.grid.geometry;
        candidate_root.InitializeTopology();

        const double total_x1_len = config.grid.x1_max - config.grid.x1_min;
        const double total_x2_len = config.grid.x2_max - config.grid.x2_min;
        const double total_x3_len = config.grid.x3_max - config.grid.x3_min;
        const double cand_dx1 = total_x1_len / (std::max(1, candidate_root.nblockx1) * BLOCK_NX);
        const double cand_dx2 = (candidate_root.nblockx2 > 0)
            ? total_x2_len / (candidate_root.nblockx2 * BLOCK_NY) : 0.0;
        const double cand_dx3 = (candidate_root.nblockx3 > 0)
            ? total_x3_len / (candidate_root.nblockx3 * BLOCK_NZ) : 0.0;

        const size_t free_slots = static_cast<size_t>(
            pool->GetMaxBlocks() - pool->GetNumActiveBlocks());
        const size_t fresh = std::min(count, free_slots);
        const size_t reused = count - fresh;
        if (reused > active_blocks.size()) {
            throw std::runtime_error("AMR MemoryPool has insufficient available slots.");
        }
        const int cells = pool->GetBlockTotalSize();
        (void)FluidState::CheckedSpeciesSize(n_species, cells);

        // A cold restart uses only free slots, even at capacity. A populated
        // tree lends just the missing slots, retaining their previous payloads
        // until the last fallible neighbour and boundary operation succeeds.
        static_assert(std::is_nothrow_move_constructible_v<Block>);
        static_assert(std::is_nothrow_move_assignable_v<Block>);
        struct StagedPoolBatch {
            MemoryPool& pool_ref;
            std::vector<int> allocated;
            std::vector<Block> displaced;
            bool committed = false;
            ~StagedPoolBatch() noexcept {
                if (committed) return;
                for (auto& block : displaced)
                    pool_ref.GetBlock(block.id) = std::move(block);
                for (auto it = allocated.rbegin(); it != allocated.rend(); ++it)
                    pool_ref.FreeBlock(*it);
            }
        } staged{*pool, {}, {}};
        staged.allocated.reserve(fresh);
        staged.displaced.reserve(reused);

        AmrTree candidate(pool);
        candidate.root_grid = std::move(candidate_root);
        candidate.active_blocks.reserve(count);
        const auto initialize = [&](Block& block, size_t index) {
            block.level = levels[index];
            block.logical_x1 = logical_x1[index];
            block.logical_x2 = logical_x2[index];
            block.logical_x3 = logical_x3[index];
            block.morton_code = encodeMorton(block.level, block.logical_x1,
                                             block.logical_x2, block.logical_x3);
            block.InitGeometry(candidate.root_grid, cand_dx1, cand_dx2, cand_dx3);
            if (block.grid.GetTotalSize() != cells)
                throw std::invalid_argument("AMR leaf grid and memory pool dimensions disagree.");
            block.fluid_state.InitSpecies(n_species);
            block.state_next.InitSpecies(n_species);
            block.state_scratch.InitSpecies(n_species);
            candidate.active_blocks.push_back(block.id);
        };
        for (size_t i = 0; i < fresh; ++i) {
            PoolBlockAllocationGuard allocation(*pool, pool->AllocateBlock());
            allocation.transfer_to(staged.allocated);
            initialize(pool->GetBlock(allocation.id()), i);
        }
        for (size_t i = 0; i < reused; ++i) {
            Block replacement;
            replacement.id = active_blocks[i];
            replacement.active = true;
            replacement.fluid_state.Preallocate(cells);
            replacement.state_next.Preallocate(cells);
            replacement.state_scratch.Preallocate(cells);
            initialize(replacement, fresh + i);
            Block& current = pool->GetBlock(replacement.id);
            staged.displaced.push_back(std::move(current));
            current = std::move(replacement);
        }
        candidate.SortActiveBlocks();
        candidate.UpdateNeighbors(config);

        // Publish only topology. Refinement species and EOS callbacks belong
        // to the retained tree instance.
        static_assert(std::is_nothrow_move_assignable_v<Grid>);
        for (size_t i = reused; i < active_blocks.size(); ++i)
            pool->FreeBlock(active_blocks[i]);
        root_grid = std::move(candidate.root_grid);
        root_dx1 = cand_dx1;
        root_dx2 = cand_dx2;
        root_dx3 = cand_dx3;
        active_blocks.swap(candidate.active_blocks);
        periodic_axes_ = candidate.periodic_axes_;
        outer_boundary_names_.swap(candidate.outer_boundary_names_);
        boundary_metadata_configured_ = candidate.boundary_metadata_configured_;
        // Initial refinement belongs to the replaced initial condition.
        deferred_initial_refinement_passes = 0;
        staged.committed = true;
    }

    void SortActiveBlocks() {
        std::sort(active_blocks.begin(), active_blocks.end(),
            [this](int a, int b) {
                return pool->GetBlock(a).morton_code < pool->GetBlock(b).morton_code;
            });

        // Update active_index for $O(1)$ buffer addressing
        for (size_t i = 0; i < active_blocks.size(); ++i) {
            pool->GetBlock(active_blocks[i]).active_index = i;
        }
    }

    const std::vector<int>& GetActiveBlocks() const {
        return active_blocks;
    }

    /**
     * @brief Finds a block ID given its level and logical coordinates using binary search.
     * @return Block ID if found, -1 otherwise.
     */
    int FindBlock(int level, uint32_t x, uint32_t y, uint32_t z) const {
        // Neighbour probes can cross either end of the level range. Morton
        // encoding masks excess bits, so an L-1 probe would alias L15.
        if (level < 0 || level > kMaxRefinementLevel ||
            x > kMortonCoordinateMask || y > kMortonCoordinateMask ||
            z > kMortonCoordinateMask) return -1;
        const uint64_t target_code = encodeMorton(level, x, y, z);

        auto it = std::lower_bound(active_blocks.begin(), active_blocks.end(), target_code,
            [this](int block_id, uint64_t code) {
                return pool->GetBlock(block_id).morton_code < code;
            });

        if (it != active_blocks.end() && pool->GetBlock(*it).morton_code == target_code) {
            return *it;
        }
        return -1;
    }

    /**
     * @brief Updates neighbor cache for all active blocks.
     * Searches for adjacent blocks in all 6 directions using binary search.
     */

    /**
     * @brief Evaluates all requested AMR indicators with a dimensionless Lohner estimator.
     *
     * Each selected scalar produces an error in [0, 1] from directional second
     * differences.  The block uses the maximum error over cells, directions,
     * and variables; thresholds consequently remain dimensionless and common
     * to DENS, species, EOS fields, and derivative diagnostics.
     */
    std::span<const int> RefinementSpecies() const noexcept
    {
        return refinement_species_indices;
    }

    /** Repair accepted-state JENS deficits without changing ordinary cadence. */
    void EvaluateJeansRepair(const SimConfig& config)
    {
        (void)indicator::make_selection(config.amr,root_grid.dim,refinement_species_indices,GridMetrics::geometry_kind(root_grid));
        for (int id:active_blocks) {
            auto& block=pool->GetBlock(id);
            block.refine_flag=0;
            if (!config.amr.refine_on_jeans) continue;
            if (MinimumJeansCells(block)<config.amr.jeans_cells) {
                if (block.level>=config.amr.lrefinemax)
                    throw std::runtime_error("JENS remains underresolved at lrefinemax; increase allowed resolution.");
                block.refine_flag=1;
            }
        }
    }

    void EvaluateRefinement(const SimConfig& config) {
        const auto selection = indicator::make_selection(
            config.amr, root_grid.dim, refinement_species_indices,GridMetrics::geometry_kind(root_grid));
        const bool needs_pressure = config.amr.refine_on_p || config.amr.refine_on_entropy;
        const bool needs_temperature = config.amr.refine_on_temp;
        const bool needs_gamma1 = config.amr.refine_on_entropy;
        const bool needs_thermodynamics = needs_pressure || needs_temperature || needs_gamma1;
        if (needs_thermodynamics && !thermodynamic_evaluator)
            throw std::runtime_error(
                "EOS-backed AMR indicators require the thermodynamic evaluator before regridding.");

        // EOS-backed block indicators are independent until RippleCheck.
        // Distribute their unchanged per-cell mathematics among Host workers;
        // publish no topology decision until every worker has succeeded.
        arch::state::HostFailure failure;
#pragma omp parallel for schedule(dynamic) if(active_blocks.size() >= 4)
        for (std::size_t block_index = 0;
             block_index < active_blocks.size(); ++block_index) {
            try {
                Block& block = pool->GetBlock(active_blocks[block_index]);
                const Grid& grid = block.grid;
                const FluidState& state = block.fluid_state;
                const int total = grid.GetTotalSize();
                std::vector<double> pressure, temperature, gamma1;
                if (needs_thermodynamics) {
                    thermodynamic_evaluator(state,grid,
                        needs_pressure ? &pressure : nullptr,needs_temperature ? &temperature : nullptr,
                        needs_gamma1 ? &gamma1 : nullptr);
                    if ((needs_pressure && pressure.size() != static_cast<std::size_t>(total))
                        || (needs_temperature && temperature.size() != static_cast<std::size_t>(total))
                        || (needs_gamma1 && gamma1.size() != static_cast<std::size_t>(total)))
                        throw std::runtime_error("EOS evaluator returned an invalid AMR buffer.");
                }
                const indicator::StateView view{
                    state.rho.data(), {state.mom_u.data(), state.mom_v.data(), state.mom_w.data()},
                    state.eng.data(), state.enuc_rate.data(), state.mass_fractions.data(),
                    pressure.data(), temperature.data(), gamma1.data(), total,
                    grid.Is(), grid.Ie(), grid.Js(), grid.Je(), grid.Ks(), grid.Ke(),
                    config.numerics.sml_rho,state.GetNumSpecies()};
                const auto geometry = GridMetrics::make_geometry_view(grid);
                double maximum = 0.0;
                for (int k = grid.Ks(); k < grid.Ke(); ++k)
                    for (int j = grid.Js(); j < grid.Je(); ++j)
                        for (int i = grid.Is(); i < grid.Ie(); ++i) {
                            const double error = indicator::cell_error(view, geometry,
                                selection.data(), static_cast<int>(selection.size()), i, j, k);
                            if (!std::isfinite(error))
                                throw std::runtime_error("Non-finite AMR indicator value encountered.");
                            maximum = std::max(maximum, error);
                        }
                block.refine_flag = indicator::refinement_flag(maximum, block.level,
                    config.amr.lrefinemin, config.amr.lrefinemax,
                    config.amr.refine_threshold, config.amr.derefine_threshold);
                if (config.amr.refine_on_jeans) {
                    const double minimum=MinimumJeansCells(block);
                    if (minimum<config.amr.jeans_cells) {
                        if (block.level>=config.amr.lrefinemax)
                            throw std::runtime_error("JENS remains underresolved at lrefinemax; increase allowed resolution.");
                        block.refine_flag=1;
                    }
                }
            } catch (...) { failure.capture_current(); }
        }
        failure.rethrow();
    }
    void RippleCheck() {
        const int dim = std::clamp(root_grid.dim, 1, 3);
        const std::array<int, 3> root_extent{
            std::max(1, root_grid.nblockx1),
            dim >= 2 ? std::max(1, root_grid.nblockx2) : 1,
            dim == 3 ? std::max(1, root_grid.nblockx3) : 1};
        std::array<bool, 3> periodic = periodic_axes_;
        if (!boundary_metadata_configured_) {
            std::array<bool, 3> seen{false, false, false};
            for (const int id : active_blocks) {
                const Block& blk = pool->GetBlock(id);
                const std::uint32_t coords[3]{blk.logical_x1, blk.logical_x2, blk.logical_x3};
                for (int axis = 0; axis < dim; ++axis) {
                    if (!seen[axis] && coords[axis] == 0U) {
                        periodic[axis] = blk.face_neighbors[2 * axis].count > 0;
                        seen[axis] = true;
                    }
                }
                if (seen[0] && (dim < 2 || seen[1]) && (dim < 3 || seen[2])) break;
            }
        }
        const auto wrap_coord = [](int val, int ext, bool is_per, int& out) noexcept -> bool {
            if (val >= 0 && val < ext) { out = val; return true; }
            if (!is_per || ext <= 0) return false;
            out = val % ext;
            if (out < 0) out += ext;
            return true;
        };
        const int max_oy = dim >= 2 ? 1 : 0;
        const int max_oz = dim == 3 ? 1 : 0;

        bool changed = true;
        while (changed) {
            changed = false;
            for (int block_id : active_blocks) {
                Block& b = pool->GetBlock(block_id);
                // Coarsening is kept at its current level until its group is
                // verified below not to violate the full Moore 2:1 balance
                // constraint across faces, edges, and corners.
                const int future_L = b.level + (b.refine_flag == 1 ? 1 : 0);
                const int ext_x = root_extent[0] << b.level;
                const int ext_y = dim >= 2 ? (root_extent[1] << b.level) : 1;
                const int ext_z = dim == 3 ? (root_extent[2] << b.level) : 1;

                for (int oz = -max_oz; oz <= max_oz; ++oz) {
                    for (int oy = -max_oy; oy <= max_oy; ++oy) {
                        for (int ox = -1; ox <= 1; ++ox) {
                            if (ox == 0 && oy == 0 && oz == 0) continue;
                            int nx = static_cast<int>(b.logical_x1) + ox;
                            int ny = static_cast<int>(b.logical_x2) + oy;
                            int nz = static_cast<int>(b.logical_x3) + oz;
                            if (!wrap_coord(nx, ext_x, periodic[0], nx)
                                || (dim >= 2 && !wrap_coord(ny, ext_y, periodic[1], ny))
                                || (dim == 3 && !wrap_coord(nz, ext_z, periodic[2], nz))) {
                                continue;
                            }
                            for (int cand_L = b.level; cand_L >= 0; --cand_L) {
                                const int shift = b.level - cand_L;
                                const int n_id = FindBlock(
                                    cand_L,
                                    static_cast<uint32_t>(nx >> shift),
                                    dim >= 2 ? static_cast<uint32_t>(ny >> shift) : 0U,
                                    dim == 3 ? static_cast<uint32_t>(nz >> shift) : 0U);
                                if (n_id == -1) continue;
                                if (n_id == block_id) break;
                                Block& nb = pool->GetBlock(n_id);
                                // Merging nb would lower it one more level. If that
                                // would leave a Moore gap larger than one level,
                                // keep the sibling group intact.
                                if (nb.refine_flag == -1 && future_L > nb.level) {
                                    nb.refine_flag = 0;
                                    changed = true;
                                }
                                const int nb_future_L = nb.level + (nb.refine_flag == 1 ? 1 : 0);
                                if (future_L > nb_future_L + 1) {
                                    if (nb.refine_flag != 1) {
                                        nb.refine_flag = 1;
                                        changed = true;
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    using PreApplyRegridObserver = std::function<void(const AmrTree&)>;
    // Called while a no-throw guard still owns the freshly allocated block.
    // This is useful for diagnostics and deterministic exception-safety tests.
    using StagedAllocationObserver =
        std::function<void(const AmrTree&, int)>;

    class PreparedRegrid {
    public:
        PreparedRegrid(const PreparedRegrid&) = delete;
        PreparedRegrid& operator=(const PreparedRegrid&) = delete;
        PreparedRegrid& operator=(PreparedRegrid&&) = delete;

        PreparedRegrid(PreparedRegrid&& other) noexcept
            : owner_(std::exchange(other.owner_, nullptr)),
              config_(std::move(other.config_)),
              old_active_(std::move(other.old_active_)),
              proposed_active_(std::move(other.proposed_active_)),
              allocated_(std::move(other.allocated_)),
              retire_(std::move(other.retire_)),
              old_refinement_(std::move(other.old_refinement_)),
              refinements_(std::move(other.refinements_)),
              restrictions_(std::move(other.restrictions_)),
              old_handles_(std::move(other.old_handles_)),
              proposed_handles_(std::move(other.proposed_handles_)),
              prolongation_(std::move(other.prolongation_)),
              restriction_(std::move(other.restriction_)),
              changed_(other.changed_), plans_built_(other.plans_built_),
              migration_complete_(other.migration_complete_),
              activated_(other.activated_), published_(other.published_),
              retired_released_(other.retired_released_)
        {
            other.published_ = true;
            other.retired_released_ = true;
        }

        ~PreparedRegrid() { abort_noexcept(); }

        bool topology_changed() const noexcept { return changed_; }

        std::span<const int> proposed_active_blocks() const noexcept
        {
            return proposed_active_;
        }

        const ProlongationPlan& prolongation_plan() const
        {
            require_owner();
            if (!plans_built_)
                throw std::logic_error("prolongation plan is not built");
            return prolongation_;
        }

        const RestrictionPlan& restriction_plan() const
        {
            require_owner();
            if (!plans_built_)
                throw std::logic_error("restriction plan is not built");
            return restriction_;
        }

        /** Exact proposed restricted-parent identity for a genuine final gate.
         * Workflow: require this live unpublished owner and built plans; look up
         * only actual restriction relations. Unchanged/prolonged cells return
         * nullopt, never a nearest geometry or guessed parent identity.
         */
        std::optional<LogicalBlockKey> restricted_parent_key(int proposed_pool_index) const
        {
            require_owner();
            if(!plans_built_)
                throw std::logic_error("restricted parent identities require built migration plans");
            for(const auto& relation:restrictions_)
                if(relation.parent==proposed_pool_index)
                    return logical_key(owner_->pool->GetBlock(relation.parent),
                        owner_->root_grid.dim);
            return std::nullopt;
        }

        void BuildMigrationPlans(std::span<const BlockHandle> old_handles,
                                 std::span<const BlockHandle> proposed_handles,
                                 const AmrPlanScope& scope)
        {
            require_owner();
            if (!changed_ || plans_built_ || old_handles.size() != old_active_.size()
                || proposed_handles.size() != proposed_active_.size()
                || scope.transaction_id == 0
                || scope.from_epoch == scope.to_epoch)
                throw std::invalid_argument("invalid staged AMR migration inputs");
            old_handles_.assign(old_handles.begin(), old_handles.end());
            proposed_handles_.assign(
                proposed_handles.begin(), proposed_handles.end());
            std::tie(prolongation_, restriction_) = make_migration_plans(scope);
            plans_built_ = true;
        }

        // Topology, handle lowering and rollback are shared. Only the cold,
        // block-sized transfer operations depend on the conserved quantities.
        template<class Prolong, class Restrict>
        void ExecuteHostMigration(Prolong&& prolong, Restrict&& restrict_parent)
        {
            ValidateMigrationPlans();
            std::map<BlockHandle, int> old_lowering;
            std::map<BlockHandle, int> proposed_lowering;
            for (std::size_t index = 0; index < old_active_.size(); ++index)
                old_lowering.emplace(old_handles_[index], old_active_[index]);
            for (std::size_t index = 0; index < proposed_active_.size(); ++index)
                proposed_lowering.emplace(
                    proposed_handles_[index], proposed_active_[index]);

            // Both backends lower the same validated all-field groups. Only
            // the state/geometry adapters and execution location differ.
            const auto groups = compile_regrid_execution_plan(
                prolongation_, restriction_,
                owner_->pool->GetBlock(old_active_.front()).fluid_state.GetNumSpecies());
            for (const auto& group : groups.prolongations) {
                const Block& parent = owner_->pool->GetBlock(
                    old_lowering.at(group.source.handle));
                prolong(parent, group.child_index,
                        owner_->pool->GetBlock(proposed_lowering.at(group.destination.handle)));
            }
            for (const auto& group : groups.restrictions) {
                const Block* children[8]{};
                for (int child = 0; child < (1 << owner_->root_grid.dim); ++child)
                    children[child] = &owner_->pool->GetBlock(
                        old_lowering.at(group.children[child].handle));
                restrict_parent(children,
                    owner_->pool->GetBlock(proposed_lowering.at(group.destination.handle)));
            }
            migration_complete_ = true;
        }

        void ExecuteMigration()
        {
            ExecuteHostMigration(
                [this](const Block& parent, int child_index, Block& child) {
                    child.InterpolateFromCoarse(parent, child_index, owner_->root_grid.dim,
                        config_.numerics.sml_rho, config_.numerics.min_eint);
                },
                [this](const Block** children, Block& parent) {
                    parent.AverageToCoarse(children, owner_->root_grid.dim,
                        config_.numerics.sml_rho, config_.numerics.min_eint);
                });
        }

        void ActivateForFinalization()
        {
            require_owner();
            if (!changed_ || !migration_complete_ || activated_ || published_)
                throw std::logic_error("staged AMR topology is not activatable");
            activate_topology();
        }

        // A device executor needs the proposed neighbor geometry before its
        // private runtime is constructed. This changes metadata only: old
        // accepted fields remain untouched and abort restores the old tree.
        void ActivateForDeviceMigration()
        {
            ValidateMigrationPlans();
            if (!changed_ || activated_)
                throw std::logic_error("staged device topology is not activatable");
            activate_topology();
        }

        // Call only after checked backend migration AND ghost completion. The
        // Host arrays intentionally stay stale until an explicit IO consumer.
        void CompleteDeviceMigration()
        {
            require_owner();
            if (!plans_built_ || !activated_ || migration_complete_)
                throw std::logic_error("staged device migration is not completable");
            migration_complete_ = true;
        }

    private:
        void ValidateMigrationPlans() const
        {
            require_owner();
            if (!plans_built_ || migration_complete_ || activated_)
                throw std::logic_error("staged AMR migration is not executable");
            const auto expected = make_migration_plans(prolongation_.scope);
            if (expected.first.operations != prolongation_.operations
                || expected.first.fingerprint != prolongation_.fingerprint
                || expected.second.operations != restriction_.operations
                || expected.second.fingerprint != restriction_.fingerprint)
                throw std::invalid_argument("staged AMR migration plan drifted");
            validate_amr_plan(prolongation_);
            validate_amr_plan(restriction_);
        }

        void activate_topology()
        {
            owner_->active_blocks.swap(proposed_active_);
            try {
                owner_->SortActiveBlocks();
                owner_->UpdateNeighbors(config_);
                activated_ = true;
            } catch (...) {
                owner_->active_blocks.swap(proposed_active_);
                owner_->SortActiveBlocks();
                owner_->UpdateNeighbors(config_);
                throw;
            }
        }

    public:
        void PublishNoexcept() noexcept
        {
            if (owner_ == nullptr || !activated_ || !migration_complete_ || published_)
                std::terminate();
            published_ = true;
        }

        void PublishNoChangeNoexcept() noexcept
        {
            if (owner_ == nullptr || changed_ || published_)
                std::terminate();
            published_ = true;
        }

        void ReleaseRetired()
        {
            if (owner_ == nullptr || !published_ || retired_released_)
                throw std::logic_error("retired AMR blocks are not releasable");
            ReleaseRetiredNoexcept();
        }

        void ReleaseRetiredNoexcept() noexcept
        {
            if (owner_ == nullptr || !published_ || retired_released_)
                std::terminate();
            for (const int id : retire_) owner_->pool->FreeBlock(id);
            retire_.clear();
            allocated_.clear();
            retired_released_ = true;
        }

        void AbortNoexcept() noexcept { abort_noexcept(); }

    private:
        friend class AmrTree;

        struct RefinementSnapshot {
            int id = -1;
            int refine_flag = 0;
        };
        struct RefinementRelation {
            int parent = -1;
            std::vector<int> children;
        };
        struct RestrictionRelation {
            std::vector<int> children;
            int parent = -1;
        };

        PreparedRegrid(AmrTree& owner, const SimConfig& config)
            : owner_(&owner), config_(config), old_active_(owner.active_blocks)
        {
            old_refinement_.reserve(old_active_.size());
            for (const int id : old_active_) {
                const Block& block = owner_->pool->GetBlock(id);
                old_refinement_.push_back({id, block.refine_flag});
            }
        }

        void require_owner() const
        {
            if (owner_ == nullptr || published_)
                throw std::logic_error("staged AMR regrid is no longer usable");
        }

        static LogicalBlockKey logical_key(const Block& block, int dim)
        {
            return {dim, block.level, block.logical_x1,
                    block.logical_x2, block.logical_x3};
        }

        std::pair<ProlongationPlan, RestrictionPlan>
        make_migration_plans(const AmrPlanScope& scope) const
        {
            std::map<int, BlockHandle> old_lowering;
            std::map<int, BlockHandle> proposed_lowering;
            for (std::size_t index = 0; index < old_active_.size(); ++index)
                old_lowering.emplace(old_active_[index], old_handles_[index]);
            for (std::size_t index = 0; index < proposed_active_.size(); ++index)
                proposed_lowering.emplace(
                    proposed_active_[index], proposed_handles_[index]);

            ProlongationPlan prolongation{};
            RestrictionPlan restriction{};
            prolongation.dimension = restriction.dimension = owner_->root_grid.dim;
            prolongation.scope = restriction.scope = scope;
            const std::array<std::uint32_t, 3> extent{
                static_cast<std::uint32_t>(BLOCK_NX),
                static_cast<std::uint32_t>(owner_->root_grid.dim >= 2 ? BLOCK_NY : 1),
                static_cast<std::uint32_t>(owner_->root_grid.dim == 3 ? BLOCK_NZ : 1)};
            const LogicalAmrBox active_box{{0, 0, 0}, extent};
            const auto append_fields = [&](auto& plan,
                                           const AmrEndpoint& source,
                                           const AmrEndpoint& destination,
                                           RefinementRule rule,
                                           int species) {
                const auto append = [&](AmrField field, int component) {
                    plan.operations.push_back({
                        0, source, destination, active_box, active_box,
                        AmrAxis::X, AmrSide::Lower, field, component,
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

            for (const auto& relation : refinements_) {
                const Block& parent = owner_->pool->GetBlock(relation.parent);
                const auto parent_handle = old_lowering.at(relation.parent);
                const AmrEndpoint source{
                    logical_key(parent, owner_->root_grid.dim), parent_handle};
                for (const int child_id : relation.children) {
                    const Block& child = owner_->pool->GetBlock(child_id);
                    const AmrEndpoint destination{
                        logical_key(child, owner_->root_grid.dim),
                        proposed_lowering.at(child_id)};
                    append_fields(
                        prolongation, source, destination,
                        RefinementRule::ConservativeMinmodProlongation,
                        child.fluid_state.GetNumSpecies());
                }
            }
            for (const auto& relation : restrictions_) {
                const Block& parent = owner_->pool->GetBlock(relation.parent);
                const AmrEndpoint destination{
                    logical_key(parent, owner_->root_grid.dim),
                    proposed_lowering.at(relation.parent)};
                for (const int child_id : relation.children) {
                    const Block& child = owner_->pool->GetBlock(child_id);
                    const AmrEndpoint source{
                        logical_key(child, owner_->root_grid.dim),
                        old_lowering.at(child_id)};
                    append_fields(
                        restriction, source, destination,
                        RefinementRule::VolumeRestriction,
                        child.fluid_state.GetNumSpecies());
                }
            }
            finalize_amr_plan(prolongation);
            finalize_amr_plan(restriction);
            return {std::move(prolongation), std::move(restriction)};
        }

        void abort_noexcept() noexcept
        {
            if (owner_ == nullptr || published_) return;
            try {
                if (activated_) {
                    owner_->active_blocks.swap(proposed_active_);
                    owner_->SortActiveBlocks();
                    owner_->UpdateNeighbors(config_);
                    activated_ = false;
                }
                for (const int id : allocated_) owner_->pool->FreeBlock(id);
                for (const auto& snapshot : old_refinement_) {
                    Block& block = owner_->pool->GetBlock(snapshot.id);
                    block.refine_flag = snapshot.refine_flag;
                }
                allocated_.clear();
                owner_ = nullptr;
            } catch (...) {
                std::terminate();
            }
        }

        AmrTree* owner_ = nullptr;
        SimConfig config_{};
        std::vector<int> old_active_;
        std::vector<int> proposed_active_;
        std::vector<int> allocated_;
        std::vector<int> retire_;
        std::vector<RefinementSnapshot> old_refinement_;
        std::vector<RefinementRelation> refinements_;
        std::vector<RestrictionRelation> restrictions_;
        std::vector<BlockHandle> old_handles_;
        std::vector<BlockHandle> proposed_handles_;
        ProlongationPlan prolongation_{};
        RestrictionPlan restriction_{};
        bool changed_ = false;
        bool plans_built_ = false;
        bool migration_complete_ = false;
        bool activated_ = false;
        bool published_ = false;
        bool retired_released_ = false;
    };

public:
    /** Prepare conservative topology/transfer relations without publication.
     */
    PreparedRegrid PrepareRegrid(
        const SimConfig& config,
        const PreApplyRegridObserver& observer = {},
        const StagedAllocationObserver& allocation_observer = {},
        const std::function<void()>& evaluate_indicators = {},
        bool jeans_repair_only = false,
        const std::function<bool(const Block&,std::span<const int>)>& candidate_parent = {})
    {
        PreparedRegrid prepared(*this, config);
        if (evaluate_indicators) evaluate_indicators();
        else if (jeans_repair_only) EvaluateJeansRepair(config);
        else EvaluateRefinement(config);
        RippleCheck();
        if (observer) observer(*this);

        const int num_children = 1 << root_grid.dim;
        for (const int block_id : active_blocks) {
            Block& block = pool->GetBlock(block_id);
            if (block.refine_flag == 1) {
                prepared.changed_ = true;
                typename PreparedRegrid::RefinementRelation relation{};
                relation.parent = block_id;
                relation.children.reserve(num_children);
                for (int child_index = 0; child_index < num_children;
                     ++child_index) {
                    PoolBlockAllocationGuard allocation(
                        *pool, pool->AllocateBlock());
                    const int child_id = allocation.id();
                    if (allocation_observer)
                        allocation_observer(*this, child_id);
                    allocation.transfer_to(prepared.allocated_);
                    Block& child = pool->GetBlock(child_id);
                    child.level = block.level + 1;
                    child.logical_x1 = (block.logical_x1 << 1)
                        + ((child_index & 1) ? 1 : 0);
                    child.logical_x2 = (block.logical_x2 << 1)
                        + ((root_grid.dim >= 2 && (child_index & 2)) ? 1 : 0);
                    child.logical_x3 = (block.logical_x3 << 1)
                        + ((root_grid.dim == 3 && (child_index & 4)) ? 1 : 0);
                    child.morton_code = encodeMorton(
                        child.level, child.logical_x1,
                        child.logical_x2, child.logical_x3);
                    child.InitGeometry(
                        root_grid, root_dx1, root_dx2, root_dx3);
                    const int species = block.fluid_state.GetNumSpecies();
                    child.fluid_state.InitSpecies(species);
                    child.state_next.InitSpecies(species);
                    child.state_scratch.InitSpecies(species);
                    relation.children.push_back(child_id);
                    prepared.proposed_active_.push_back(child_id);
                }
                prepared.refinements_.push_back(std::move(relation));
                prepared.retire_.push_back(block_id);
            } else if (block.refine_flag == -1) {
                const bool first = ((block.logical_x1 & 1) == 0)
                    && (root_grid.dim < 2 || (block.logical_x2 & 1) == 0)
                    && (root_grid.dim < 3 || (block.logical_x3 & 1) == 0);
                bool can_merge = first;
                std::vector<int> siblings;
                if (can_merge) {
                    siblings.push_back(block_id);
                    for (int child_index = 1; child_index < num_children;
                         ++child_index) {
                        const int x = block.logical_x1
                            + ((child_index & 1) ? 1 : 0);
                        const int y = block.logical_x2
                            + ((root_grid.dim >= 2 && (child_index & 2)) ? 1 : 0);
                        const int z = block.logical_x3
                            + ((root_grid.dim == 3 && (child_index & 4)) ? 1 : 0);
                        const int sibling = FindBlock(block.level, x, y, z);
                        if (sibling == -1
                            || pool->GetBlock(sibling).refine_flag != -1) {
                            can_merge = false;
                            break;
                        }
                        siblings.push_back(sibling);
                    }
                }
                if (can_merge && config.amr.refine_on_jeans) {
                    if(candidate_parent) {
                        can_merge=candidate_parent(CandidateParentGeometry(siblings),siblings);
                    } else can_merge=CandidateParentResolved(config,siblings);
                }
                if (can_merge) {
                    prepared.changed_ = true;
                    PoolBlockAllocationGuard allocation(
                        *pool, pool->AllocateBlock());
                    const int parent_id = allocation.id();
                    if (allocation_observer)
                        allocation_observer(*this, parent_id);
                    allocation.transfer_to(prepared.allocated_);
                    Block& parent = pool->GetBlock(parent_id);
                    parent.level = block.level - 1;
                    parent.logical_x1 = block.logical_x1 >> 1;
                    parent.logical_x2 = block.logical_x2 >> 1;
                    parent.logical_x3 = block.logical_x3 >> 1;
                    parent.morton_code = encodeMorton(
                        parent.level, parent.logical_x1,
                        parent.logical_x2, parent.logical_x3);
                    parent.InitGeometry(
                        root_grid, root_dx1, root_dx2, root_dx3);
                    const int species = block.fluid_state.GetNumSpecies();
                    parent.fluid_state.InitSpecies(species);
                    parent.state_next.InitSpecies(species);
                    parent.state_scratch.InitSpecies(species);
                    prepared.restrictions_.push_back({siblings, parent_id});
                    prepared.proposed_active_.push_back(parent_id);
                    for (const int sibling : siblings) {
                        prepared.retire_.push_back(sibling);
                        pool->GetBlock(sibling).refine_flag = 2;
                    }
                } else {
                    prepared.proposed_active_.push_back(block_id);
                }
            } else if (block.refine_flag != 2) {
                prepared.proposed_active_.push_back(block_id);
            }
        }
        std::sort(prepared.proposed_active_.begin(),
                  prepared.proposed_active_.end(),
                  [this](int lhs, int rhs) {
                      return pool->GetBlock(lhs).morton_code
                          < pool->GetBlock(rhs).morton_code;
                  });
        return prepared;
    }

    // Generate transaction-local identities for single-process Host migration.
    void BuildLocalMigrationPlans(PreparedRegrid& prepared) const
    {
        if (prepared.owner_ != this)
            throw std::logic_error("Prepared regrid belongs to a different AMR tree.");
        std::map<LogicalBlockKey, BlockUid> old_uids;
        std::uint64_t next_uid = 1;
        std::vector<BlockHandle> old_handles;
        old_handles.reserve(active_blocks.size());
        for (const int id : active_blocks) {
            const auto key = PreparedRegrid::logical_key(
                pool->GetBlock(id), root_grid.dim);
            const BlockUid uid{next_uid++};
            old_uids.emplace(key, uid);
            old_handles.push_back({uid, {1}});
        }
        std::vector<BlockHandle> proposed_handles;
        proposed_handles.reserve(prepared.proposed_active_.size());
        for (const int id : prepared.proposed_active_) {
            const auto key = PreparedRegrid::logical_key(
                pool->GetBlock(id), root_grid.dim);
            const auto found = old_uids.find(key);
            const BlockUid uid = found == old_uids.end()
                ? BlockUid{next_uid++} : found->second;
            proposed_handles.push_back({uid, {2}});
        }
        prepared.BuildMigrationPlans(
            old_handles, proposed_handles, {1, {1}, {2}});
    }

    bool Regrid(const SimConfig& config,
                const PreApplyRegridObserver& observer = {})
    {
        auto prepared = PrepareRegrid(config, observer);
        if (!prepared.topology_changed()) {
            prepared.PublishNoChangeNoexcept();
            return false;
        }

        BuildLocalMigrationPlans(prepared);
        prepared.ExecuteMigration();
        prepared.ActivateForFinalization();
        prepared.PublishNoexcept();
        prepared.ReleaseRetired();
        return true;
    }

    void UpdateNeighbors(const SimConfig& config) {
        const std::array<int, 3> root_extent = {
            std::max(1, root_grid.nblockx1),
            std::max(1, root_grid.nblockx2),
            std::max(1, root_grid.nblockx3)
        };
        const std::array<bool, 3> periodic = {
            config.grid.x1l_boundary_type == "periodic" && config.grid.x1r_boundary_type == "periodic",
            root_grid.dim >= 2 && config.grid.x2l_boundary_type == "periodic" && config.grid.x2r_boundary_type == "periodic",
            root_grid.dim == 3 && config.grid.x3l_boundary_type == "periodic" && config.grid.x3r_boundary_type == "periodic"
        };
        periodic_axes_ = periodic;
        outer_boundary_names_ = {
            config.grid.x1l_boundary_type, config.grid.x1r_boundary_type,
            config.grid.x2l_boundary_type, config.grid.x2r_boundary_type,
            config.grid.x3l_boundary_type, config.grid.x3r_boundary_type};
        boundary_metadata_configured_ = true;

        for (int block_id : active_blocks) {
            Block& b = pool->GetBlock(block_id);
            int offsets[6][3] = {
                {-1, 0, 0}, {1, 0, 0},
                {0, -1, 0}, {0, 1, 0},
                {0, 0, -1}, {0, 0, 1}
            };

            for (int f = 0; f < 6; ++f) {
                b.face_neighbors[f].count = 0;
                b.face_neighbors[f].level_diff = 0;
                b.grid.amr_coarse_fine_face[f] = false;

                if (root_grid.dim < 2 && (f == 2 || f == 3)) continue;
                if (root_grid.dim < 3 && (f == 4 || f == 5)) continue;

                int nx = static_cast<int>(b.logical_x1) + offsets[f][0];
                int ny = static_cast<int>(b.logical_x2) + offsets[f][1];
                int nz = static_cast<int>(b.logical_x3) + offsets[f][2];

                // Convert a face coordinate at this level to the equivalent
                // periodic coordinate before every same/coarse/fine lookup.
                // Without this, each edge patch applies a local boundary
                // condition instead of exchanging with the patch across the
                // global periodic seam, breaking flux conservation.
                const int extent_x = root_extent[0] << b.level;
                const int extent_y = root_extent[1] << b.level;
                const int extent_z = root_extent[2] << b.level;
                auto wrap_coordinate = [](int value, int extent, bool is_periodic, int& wrapped) {
                    if (value >= 0 && value < extent) {
                        wrapped = value;
                        return true;
                    }
                    if (!is_periodic) return false;
                    wrapped = value % extent;
                    if (wrapped < 0) wrapped += extent;
                    return true;
                };
                if (!wrap_coordinate(nx, extent_x, periodic[0], nx) ||
                    !wrap_coordinate(ny, extent_y, periodic[1], ny) ||
                    !wrap_coordinate(nz, extent_z, periodic[2], nz)) continue;

                // 1. Try same level
                int n_id = FindBlock(b.level, nx, ny, nz);
                if (n_id != -1) {
                    b.face_neighbors[f].ids[0] = n_id;
                    b.face_neighbors[f].count = 1;
                    b.face_neighbors[f].level_diff = 0;
                    continue;
                }

                // 2. Try coarse level
                int cx = nx >> 1;
                int cy = ny >> 1;
                int cz = nz >> 1;
                n_id = FindBlock(b.level - 1, cx, cy, cz);
                if (n_id != -1) {
                    b.face_neighbors[f].ids[0] = n_id;
                    b.face_neighbors[f].count = 1;
                    b.face_neighbors[f].level_diff = -1;
                    b.grid.amr_coarse_fine_face[f] = true;
                    continue;
                }

                // 3. Try fine level
                int fx = nx << 1;
                int fy = ny << 1;
                int fz = nz << 1;

                // A face can have up to 4 fine neighbors
                int f_count = 0;
                int dx_start = (f == 0) ? 1 : 0;
                int dy_start = (f == 2) ? 1 : 0;
                int dz_start = (f == 4) ? 1 : 0;

                int len_x = (f == 0 || f == 1) ? 1 : 2;
                int len_y = (f == 2 || f == 3) ? 1 : (root_grid.dim >= 2 ? 2 : 1);
                int len_z = (f == 4 || f == 5) ? 1 : (root_grid.dim == 3 ? 2 : 1);

                for (int dz = dz_start; dz < dz_start + len_z; ++dz) {
                    for (int dy = dy_start; dy < dy_start + len_y; ++dy) {
                        for (int dx = dx_start; dx < dx_start + len_x; ++dx) {
                            n_id = FindBlock(b.level + 1, fx + dx, fy + dy, fz + dz);
                            if (n_id != -1) {
                                b.face_neighbors[f].ids[f_count++] = n_id;
                            }
                        }
                    }
                }
                if (f_count > 0) {
                    b.face_neighbors[f].count = f_count;
                    b.face_neighbors[f].level_diff = 1;
                    b.grid.amr_coarse_fine_face[f] = true;
                }
            }
        }
    }
};

} // namespace amr

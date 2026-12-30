/**
 * @file ChkIO.cpp
 * @brief Pack and restore checkpoint metadata, controller state and AMR leaves.
 *
 * Workflow:
 * 1. Write synchronized Host interiors with native composition and identities.
 * 2. Read and check the exact geometry/schema, provenance and incoming layout.
 * 3. Check the serialized finite/rho/composition contract strictly.
 * 4. Restore original state means and timestep/output controller state.
 * 5. The Runtime binds the same actual EOS and completes real BC/exchange before
 *    its post-ghost thermal acceptance. This reader does not certify that EOS
 *    gate, perform backend transfers, repair energy or advance a trajectory.
 */

#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "amr/AMRControl.h"
#include "core/config/RuntimeParams.h" // For SimConfig
#include "data/GlobalDefs.h"

#include "io/IO.h"
#include "numerics/state/StateAdmissibility.h"
#include "io/chk/CheckpointCompatibility.h"
#include "io/hdf5/HDF5Writer.h"
#include "physics/species/Species.h"

namespace fs = std::filesystem;

// Checkpoint output for restart.
namespace {

size_t checkpoint_cells_per_block(int dim)
{
    return static_cast<size_t>(amr::BLOCK_NX)
         * static_cast<size_t>(dim >= 2 ? amr::BLOCK_NY : 1)
         * static_cast<size_t>(dim == 3 ? amr::BLOCK_NZ : 1);
}

} // namespace

// 2. Checkpoint file output
void write_chk(amr::AMRControl &amr_ctrl,
               int chk_file_index, int plt_file_index,
               int step_count, double current_time,
               double dt_old, double dt_burn,
               bool resume_after_regrid,
               const SimConfig &config, const SpeciesManager &specs,
               const io::CheckpointProvenance &provenance,
               const arch::state::RepairBudget &repairs,
               const io::CheckpointGeometryIdentity &geometry_identity)
{
    io::require_checkpoint_geometry_compatible(config.grid.dim, config.grid.geometry,
                                               geometry_identity, geometry_identity);
    if (!fs::exists(config.io.out_dir)) fs::create_directories(config.io.out_dir);

    std::ostringstream filename;
    filename << config.io.out_dir << "/" << config.io.base_name << "_chk_"
             << std::setw(4) << std::setfill('0') << chk_file_index << ".h5";

    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    if (active_blocks.empty()) throw std::runtime_error("Cannot checkpoint an empty AMR hierarchy.");

    const int dim = amr_ctrl.tree->GetRootGridDim();
    const size_t cells_per_block = checkpoint_cells_per_block(dim);
    const size_t field_size = active_blocks.size() * cells_per_block;
    io::CheckpointData checkpoint;
    checkpoint.repairs = repairs;
    checkpoint.state_controls = arch::config::StateControlIdentity(config);
    checkpoint.time = current_time;
    checkpoint.dt_old = dt_old;
    checkpoint.dt_burn = dt_burn;
    checkpoint.step_count = step_count;
    checkpoint.chk_file_index = chk_file_index;
    checkpoint.plt_file_index = plt_file_index;
    checkpoint.dim = dim;
    checkpoint.geometry = config.grid.geometry;
    checkpoint.geometry_identity = geometry_identity;
    checkpoint.cells_per_block = cells_per_block;
    checkpoint.has_timestep_state = true;
    checkpoint.resume_after_regrid = resume_after_regrid;
    checkpoint.has_enuc_rate = true;
    checkpoint.has_mass_fractions = true;
    checkpoint.provenance = provenance;
    checkpoint.num_species = amr_ctrl.pool->GetBlock(active_blocks.front()).fluid_state.GetNumSpecies();
    if (checkpoint.num_species != specs.count())
        throw std::runtime_error(
            "Checkpoint state and registered species counts disagree.");
    checkpoint.levels.reserve(active_blocks.size());
    checkpoint.logical_x1.reserve(active_blocks.size());
    checkpoint.logical_x2.reserve(active_blocks.size());
    checkpoint.logical_x3.reserve(active_blocks.size());
    checkpoint.rho.resize(field_size);
    checkpoint.mom_u.resize(field_size);
    checkpoint.mom_v.resize(field_size);
    checkpoint.mom_w.resize(field_size);
    checkpoint.eng.resize(field_size);
    checkpoint.enuc_rate.resize(field_size);
    checkpoint.rhoX.resize(static_cast<size_t>(checkpoint.num_species) * field_size);
    checkpoint.mass_fractions.resize(checkpoint.rhoX.size());

    for (size_t block_index = 0; block_index < active_blocks.size(); ++block_index) {
        const amr::Block& block = amr_ctrl.pool->GetBlock(active_blocks[block_index]);
        if (block.fluid_state.GetNumSpecies() != checkpoint.num_species)
            throw std::runtime_error("AMR blocks disagree on their species count.");
        checkpoint.levels.push_back(block.level);
        checkpoint.logical_x1.push_back(block.logical_x1);
        checkpoint.logical_x2.push_back(block.logical_x2);
        checkpoint.logical_x3.push_back(block.logical_x3);

        size_t local_cell = 0;
        for (int k = block.grid.Ks(); k < block.grid.Ke(); ++k) {
            for (int j = block.grid.Js(); j < block.grid.Je(); ++j) {
                for (int i = block.grid.Is(); i < block.grid.Ie(); ++i, ++local_cell) {
                    const size_t offset = block_index * cells_per_block + local_cell;
                    const int cell = block.grid.GetIndex(i, j, k);
                    checkpoint.rho[offset] = block.fluid_state.rho[cell];
                    checkpoint.mom_u[offset] = block.fluid_state.mom_u[cell];
                    checkpoint.mom_v[offset] = block.fluid_state.mom_v[cell];
                    checkpoint.mom_w[offset] = block.fluid_state.mom_w[cell];
                    checkpoint.eng[offset] = block.fluid_state.eng[cell];
                    checkpoint.enuc_rate[offset] =
                        block.fluid_state.enuc_rate[cell];
                    for (int species = 0; species < checkpoint.num_species; ++species) {
                        const size_t entry = static_cast<size_t>(species) * field_size + offset;
                        checkpoint.mass_fractions[entry] = block.fluid_state.X(species, cell);
                        checkpoint.rhoX[entry] =
                            block.fluid_state.rho[cell] * checkpoint.mass_fractions[entry];
                    }
                }
            }
        }
    }
    io::write_hdf5_chk_impl(filename.str(), checkpoint);
}

// 3. Checkpoint file input
void read_chk(const std::string &filepath, amr::AMRControl &amr_ctrl,
              RunState &run_state, const SimConfig &config,
              const SpeciesManager &specs,
              const io::CheckpointProvenance &expected_provenance,
              const io::CheckpointGeometryIdentity &expected_geometry)
{
    io::CheckpointData checkpoint = io::read_hdf5_chk_impl(filepath);
    io::require_checkpoint_geometry_compatible(checkpoint.dim, checkpoint.geometry,
                                               checkpoint.geometry_identity, expected_geometry);
    if (checkpoint.state_controls != arch::config::StateControlIdentity(config))
        throw std::runtime_error("Checkpoint state controls differ from the active configuration");
    const int expected_species = specs.count();
    const size_t cells_per_block = checkpoint_cells_per_block(config.grid.dim);
    if (checkpoint.dim != config.grid.dim || checkpoint.geometry != config.grid.geometry ||
        checkpoint.num_species != expected_species || checkpoint.cells_per_block != cells_per_block) {
        throw std::runtime_error("Checkpoint is incompatible with the configured dimension, geometry, or species network.");
    }
    const bool verified_identity = io::require_checkpoint_provenance_compatible(
        checkpoint.provenance, expected_provenance);
    // Serialized cells carry no ghost stencil, so check the original strict
    // raw-state finite/rho/composition contract here. Runtime initialization
    // owns actual post-ghost mean/point EOS acceptance before evolution.
    const auto& limits = config.numerics;
    const size_t incoming_cells = checkpoint.rho.size();
    if (incoming_cells == 0
        || checkpoint.mom_u.size() != incoming_cells
        || checkpoint.mom_v.size() != incoming_cells
        || checkpoint.mom_w.size() != incoming_cells
        || checkpoint.eng.size() != incoming_cells
        || checkpoint.enuc_rate.size() != incoming_cells) {
        throw std::runtime_error("Checkpoint conserved field extents are empty or inconsistent.");
    }
    if (expected_species > 0) {
        const auto species_count = static_cast<size_t>(expected_species);
        if (incoming_cells > std::numeric_limits<size_t>::max() / species_count
            || checkpoint.mass_fractions.size() != species_count * incoming_cells) {
            throw std::runtime_error("Checkpoint species field extent disagrees with incoming cell count.");
        }
    }
    if (checkpoint.repairs.species() != expected_species)
        throw std::runtime_error("Checkpoint repair ledger and species count disagree");
    for (size_t cell = 0; cell < incoming_cells; ++cell) {
        const FluidVector fluid{checkpoint.rho[cell], checkpoint.mom_u[cell],
            checkpoint.mom_v[cell], checkpoint.mom_w[cell], checkpoint.eng[cell]};
        const double* fractions = expected_species ? checkpoint.mass_fractions.data() + cell : nullptr;
        const auto status = arch::state::validate(
            fluid, fractions, expected_species, incoming_cells,
            limits.sml_rho, limits.min_eint, limits.max_eint);
        if (status != arch::state::Status::valid || !std::isfinite(checkpoint.enuc_rate[cell]))
            throw std::runtime_error("Invalid checkpoint state at cell " + std::to_string(cell));
    }

    // Complete the potentially allocating controller state before replacing
    // any leaves. The checked row layout then permits direct scalar stores.
    static_assert(std::is_nothrow_move_assignable_v<RunState>);
    RunState restored;
    restored.repairs = std::move(checkpoint.repairs);
    restored.time = checkpoint.time;
    restored.dt_old = checkpoint.dt_old;
    restored.dt_burn = checkpoint.dt_burn;
    restored.step = checkpoint.step_count;
    restored.plt_idx = checkpoint.plt_file_index;
    restored.chk_idx = checkpoint.chk_file_index;
    restored.has_timestep_state = checkpoint.has_timestep_state;
    restored.resume_after_regrid = checkpoint.resume_after_regrid;
    restored.checkpoint_provenance_verified = verified_identity;
    restored.verified_eos_table_sha256 = std::move(checkpoint.provenance.eos_table_sha256);

    amr_ctrl.tree->LoadLeafGrid(config, expected_species, checkpoint.levels,
                                checkpoint.logical_x1, checkpoint.logical_x2, checkpoint.logical_x3);
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();

    const size_t field_size = active_blocks.size() * cells_per_block;
    for (size_t block_index = 0; block_index < active_blocks.size(); ++block_index) {
        amr::Block& block = amr_ctrl.pool->GetBlock(active_blocks[block_index]);
        size_t local_cell = 0;
        for (int k = block.grid.Ks(); k < block.grid.Ke(); ++k) {
            for (int j = block.grid.Js(); j < block.grid.Je(); ++j) {
                for (int i = block.grid.Is(); i < block.grid.Ie(); ++i, ++local_cell) {
                    const size_t offset = block_index * cells_per_block + local_cell;
                    const int cell = block.grid.GetIndex(i, j, k);
                    block.fluid_state.rho[cell] = checkpoint.rho[offset];
                    block.fluid_state.mom_u[cell] = checkpoint.mom_u[offset];
                    block.fluid_state.mom_v[cell] = checkpoint.mom_v[offset];
                    block.fluid_state.mom_w[cell] = checkpoint.mom_w[offset];
                    block.fluid_state.eng[cell] = checkpoint.eng[offset];
                    block.fluid_state.enuc_rate[cell] = checkpoint.enuc_rate[offset];
                    for (int species = 0; species < expected_species; ++species) {
                        block.fluid_state.X(species, cell) =
                            checkpoint.mass_fractions[static_cast<size_t>(species) * field_size + offset];
                    }
                }
            }
        }
    }
    run_state = std::move(restored);
    std::printf("[IO] Restored CHK: %s at step %d with %zu AMR leaves.\n",
                filepath.c_str(), run_state.step, active_blocks.size());
}

/**
 * @file ProvenanceTypes.h
 * @brief Backend- and serializer-neutral checkpoint and plotfile provenance records.
 *
 * Keeps immutable identity and payload value types independent of HDF5 I/O
 * libraries so core configuration identity and restart validators can inspect
 * provenance without importing serializer headers.
 */

#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "StateDiagnostics.h"

namespace io {

// On-disk layout discriminator, independent of the ARCH software release.
inline constexpr int checkpoint_format_version = 7;

struct CheckpointGeometryIdentity {
    int revision = 0;
    std::string chart;
};

inline CheckpointGeometryIdentity checkpoint_geometry_identity(
    int dim, std::string_view geometry)
{
    return {1, dim == 2 && geometry == "cylindrical" ? "cylindrical-rz-pwc" : "existing"};
}

inline void require_checkpoint_geometry_compatible(
    int dim, std::string_view geometry,
    const CheckpointGeometryIdentity& saved,
    const CheckpointGeometryIdentity& expected)
{
    const auto current = checkpoint_geometry_identity(dim, geometry);
    if (expected.revision != current.revision || expected.chart != current.chart)
        throw std::runtime_error("Unsupported expected checkpoint geometry semantics");
    if (saved.revision == 0 && saved.chart.empty() && current.chart == "existing")
        return;
    if (saved.revision != current.revision || saved.chart != current.chart)
        throw std::runtime_error(
            "Checkpoint geometry semantics mismatch: expected " + current.chart);
}

inline void require_checkpoint_geometry_compatible(
    int dim, std::string_view geometry, const CheckpointGeometryIdentity& saved)
{
    require_checkpoint_geometry_compatible(
        dim, geometry, saved, checkpoint_geometry_identity(dim, geometry));
}

/** Scientific/state-layout identity required for a verified restart. */
struct CheckpointProvenance {
    bool available = false;
    std::string eos_type;
    std::string boundary_identity; // Compiled callbacks, face types and scientific case inputs.
    std::string gravity_type = "none", gravity_boundary = "none";
    std::vector<double> gravity_controls; // external: gx,gy,gz; self: G,rtol,atol,max_cycles
    double ideal_gamma = 0.0;
    bool burn_enabled = false;
    std::string active_network = "none";
    bool nse_enabled = false;
    // The path is audit metadata only. Compatibility is determined by the
    // content digest so an unchanged table may be relocated between machines.
    std::string eos_table_path;
    std::string eos_table_sha256;
    std::vector<std::string> species_names;
    std::vector<double> species_A, species_Z;
    std::vector<double> species_gamma, species_Cv;
};

/** Complete restart payload in Morton-sorted AMR leaf and interior-cell order. */
struct CheckpointData {
    arch::state::RepairBudget repairs;
    std::vector<double> state_controls;
    double time = 0.0;
    double dt_old = 0.0;
    double dt_burn = 0.0;
    int step_count = 0;
    int chk_file_index = 0;
    int plt_file_index = 0;
    int dim = 1;
    int num_species = 0;
    std::string geometry;
    CheckpointGeometryIdentity geometry_identity;
    std::size_t cells_per_block = 0;
    bool has_timestep_state = false;
    bool resume_after_regrid = false;
    bool has_enuc_rate = false;
    bool has_mass_fractions = false;
    CheckpointProvenance provenance;
    std::vector<int> levels;
    std::vector<std::uint32_t> logical_x1, logical_x2, logical_x3;
    std::vector<double> rho, mom_u, mom_v, mom_w, eng, enuc_rate, rhoX;
    // Native evolved composition. rhoX alone cannot preserve X bit-for-bit:
    // division after a rounded multiplication is not an inverse operation.
    std::vector<double> mass_fractions;
};

// Partial evidence supplied from the immutable load boundary and resolved EOS.
// Missing run/config/build/binary identities remain explicitly unknown.
struct PlotSourceIdentity {
    // Formal producer records are immutable per run. Low-level legacy callers
    // may leave formal=false and retain explicitly partial provenance.
    bool formal = false;
    std::string case_source_sha256;
    std::string effective_config_version, effective_config_sha256, effective_config_record;
    std::string build_identity_version, build_identity_scope, build_id;
    std::string source_manifest_sha256, build_profile_sha256;
    std::string source_manifest_record, build_profile_record;
    std::string source_git_head, source_git_dirty;
    std::string eos_identity_version, eos_identity_sha256, eos_identity_record;
    std::string resolved_backend;
    std::string run_id;
    std::string case_id;
    std::string raw_config_sha256;
    std::string binary_sha256;
    std::string eos_type, eos_table_sha256;
    double ideal_gamma = 0.;
    std::string unit_system;
    std::vector<std::string> species_names;
    // Exact resolved constituents; absent vectors remain unknown for legacy callers.
    std::vector<double> species_A, species_Z, species_gamma, species_Cv;
    std::string hydro_model = "newtonian";
};

// Candidate native metadata for retained leaf interiors.
// Cell arrays use exactly the Data field flattening; inactive bounds are zero.
struct PlotNativeGrid {
    std::array<std::string, 3> axes{"x", "y", "z"};
    std::array<std::string, 3> axis_units{"cm", "cm", "cm"};
    std::string measure_convention = "active-coordinate-product; inactive-measures-omitted";
    std::array<std::vector<double>, 3> lower, upper;
    std::vector<double> cell_measure;
    std::array<std::vector<std::uint32_t>, 3> logical;
    std::string measure_unit = "unknown", normalization = "unknown";
};

// Declarations come from the actual producer, not inferred by the HDF serializer.
struct PlotFieldMetadata {
    std::string unit = "unknown", basis = "unknown", meaning = "unknown";
    std::string unit_reason = "producer declaration unavailable";
    std::string averaging = "unknown";
};

} // namespace io

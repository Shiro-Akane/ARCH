/**
 * @file HDF5Writer.cpp
 * @brief Read and write the common HDF5 datasets and attributes.
 *
 * Checkpoint serialization checks payload lengths, native composition and
 * restart metadata using the declared format.
 *
 * Workflow:
 * 1. Reject unsupported format/control identities before reading live state.
 * 2. Validate finite control values, repair accounting and scientific payloads.
 * 3. Return a complete host payload; ChkIO alone replaces the live AMR state.
 * Writers apply the same checks before opening/truncating the destination.
 */

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cmath>
#include <filesystem>
#include <system_error>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// MinGW's Windows headers expose this NT constant, which collides with a
// HighFive enum. This translation unit uses Win32 CREATE_NEW, not FILE_CREATE.
#ifdef FILE_CREATE
#undef FILE_CREATE
#endif
#else
#include <unistd.h>
#endif
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

#include "io/hdf5/HDF5Writer.h"
#include "io/hdf5/AtomicFile.h"
#include "io/plot/PlotNotice.h"
#include "amr/topology/Morton.h"
#include "io/chk/CheckpointCompatibility.h"
#include "data/FluidState.h"
#include "core/config/ConfigValidation.h"
#include "core/config/ConfigurationRecord.h"
#include "core/files/FileFingerprint.h"
#include "core/files/RunIdentity.h"

#include <highfive/H5DataSet.hpp>
#include <highfive/H5DataSpace.hpp>
#include <highfive/H5File.hpp>

using namespace HighFive;

namespace io {

namespace {

/** Reserve a same-directory temporary; publication/schema checks stay shared. */
std::filesystem::path create_plot_temporary(const std::string& filepath)
{
#if defined(_WIN32)
    for (int attempt = 0; attempt < 32; ++attempt) {
        const auto candidate = std::filesystem::u8path(
            filepath + ".partial-" + arch::core::new_run_identity());
        const HANDLE file = CreateFileW(candidate.c_str(), GENERIC_READ | GENERIC_WRITE,
            0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) continue;
            throw std::system_error(error, std::system_category(), "Create plot temporary");
        }
        if (!CloseHandle(file)) {
            const DWORD error = GetLastError();
            std::error_code ignored; std::filesystem::remove(candidate, ignored);
            throw std::system_error(error, std::system_category(), "Close temporary descriptor");
        }
        return candidate;
    }
    throw std::runtime_error("Create plot temporary: unique-name attempts exhausted");
#else
    std::string pattern = filepath + ".partial-XXXXXX";
    std::vector<char> temporary(pattern.begin(), pattern.end());
    temporary.push_back(0);
    int fd = ::mkstemp(temporary.data());
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Create plot temporary");
    const std::filesystem::path temporary_path(temporary.data());
    if (::close(fd) != 0) {
        int error = errno;
        std::error_code ignored; std::filesystem::remove(temporary_path, ignored);
        throw std::system_error(error, std::generic_category(), "Close temporary descriptor");
    }
    return temporary_path;
#endif
}

/** Explain identity/payload failures without changing reader/writer exception types. */
std::string state_control_error(const std::vector<double>& controls)
{
    if (controls.empty() || !std::all_of(controls.begin(), controls.end(),
                                      [](double value) { return std::isfinite(value); }))
        return "Invalid checkpoint state controls: missing or nonfinite values.";
    if (controls.front() != arch::config::StateControlRevision)
        return "Unsupported checkpoint state-control revision " + std::to_string(controls.front())
            + "; expected " + std::to_string(arch::config::StateControlRevision)
            + ". Continue with the original executable or start from new initial data; "
              "old controls are not migrated.";
    if (controls.size() != arch::config::StateControlCount)
        return "Invalid checkpoint state-control length: expected "
            + std::to_string(arch::config::StateControlCount) + ", got "
            + std::to_string(controls.size()) + ".";
    if ((controls[18] != 0.0 && controls[18] != 1.0)
        || (controls[18] == 0.0 ? controls[19] != 0.0 : controls[19] < 4.0))
        return "Invalid checkpoint Jeans resolution controls.";
    return {};
}

/** Validate repair magnitudes and locations after checking control identity. */
bool has_valid_repair_ledger(const CheckpointData& c)
{
    const auto finite = [](double value) { return std::isfinite(value); };
    const auto& v = c.repairs.values;
    if (c.num_species < 0 || v.size() != arch::state::RepairView::fixed_size + 2 * c.num_species
        || !std::all_of(v.begin(), v.end(), finite)
        || !std::all_of(c.repairs.position, c.repairs.position + 3, finite)
        || !finite(c.repairs.time) || c.repairs.time < 0.0 || c.repairs.time > c.time
        || c.repairs.stage < 0 || c.repairs.stage > 3)
        return false;
    if (v[0] < 0.0 || std::floor(v[0]) != v[0] || v[1] < 0.0
        || v[3] < std::abs(v[2]) || v[8] < std::abs(v[7])
        || v[9] < 0.0 || std::floor(v[9]) != v[9]) return false;
    for (int species = 0; species < c.num_species; ++species)
        if (v[11 + 2 * species] < std::abs(v[10 + 2 * species])) return false;
    return true;
}

bool has_valid_timestep_state(const CheckpointData& checkpoint)
{
    return checkpoint.has_timestep_state &&
           std::isfinite(checkpoint.dt_old) && checkpoint.dt_old > 0.0 &&
           std::isfinite(checkpoint.dt_burn) && checkpoint.dt_burn > 0.0;
}

bool has_consistent_checkpoint_payload(const CheckpointData& checkpoint)
{
    const size_t blocks = checkpoint.levels.size();
    if (blocks == 0 || checkpoint.cells_per_block == 0 ||
        checkpoint.num_species < 0 ||
        checkpoint.cells_per_block >
            std::numeric_limits<size_t>::max() / blocks) {
        return false;
    }
    const size_t cells = blocks * checkpoint.cells_per_block;
    if (checkpoint.num_species > 0 &&
        cells > std::numeric_limits<size_t>::max() /
                    static_cast<size_t>(checkpoint.num_species)) {
        return false;
    }
    return
           checkpoint.logical_x1.size() == blocks &&
           checkpoint.logical_x2.size() == blocks &&
           checkpoint.logical_x3.size() == blocks &&
           checkpoint.rho.size() == cells &&
           checkpoint.mom_u.size() == cells &&
           checkpoint.mom_v.size() == cells &&
           checkpoint.mom_w.size() == cells &&
           checkpoint.eng.size() == cells &&
           (!checkpoint.has_enuc_rate ||
            checkpoint.enuc_rate.size() == cells) &&
           checkpoint.rhoX.size() ==
               static_cast<size_t>(checkpoint.num_species) * cells &&
           (checkpoint.has_mass_fractions
                ? checkpoint.mass_fractions.size() == checkpoint.rhoX.size()
                : checkpoint.mass_fractions.empty());
}

/** Each field row is positional in the restored, Morton-sorted hierarchy.
 * After checking coordinate lengths, reject unrepresentable keys before
 * encoding and reject permutations before any live block is replaced.
 */
bool has_canonical_checkpoint_rows(const CheckpointData& checkpoint)
{
    std::uint64_t previous = 0;
    for (size_t i = 0; i < checkpoint.levels.size(); ++i) {
        const int level = checkpoint.levels[i];
        const auto x = checkpoint.logical_x1[i];
        const auto y = checkpoint.logical_x2[i];
        const auto z = checkpoint.logical_x3[i];
        if (level < 0 || level > amr::kMaxRefinementLevel ||
            x > amr::kMortonCoordinateMask || y > amr::kMortonCoordinateMask ||
            z > amr::kMortonCoordinateMask) return false;
        const auto key = amr::encodeMorton(level, x, y, z);
        if (i != 0 && key <= previous) return false;
        previous = key;
    }
    return true;
}

bool has_consistent_checkpoint_composition(const CheckpointData& checkpoint)
{
    // Payload dimensions must be checked first. Preserve the native fraction
    // and verify the redundant conserved representation without renormalizing.
    if (!checkpoint.has_mass_fractions) return true;
    const size_t cells = checkpoint.rho.size();
    for (size_t entry = 0; entry < checkpoint.mass_fractions.size(); ++entry) {
        const double rho = checkpoint.rho[entry % cells];
        const double fraction = checkpoint.mass_fractions[entry];
        const double rhoX = checkpoint.rhoX[entry];
        if (!std::isfinite(rho) || !std::isfinite(fraction) || !std::isfinite(rhoX)
            || rho * fraction != rhoX)
            return false;
    }
    return true;
}

bool has_consistent_checkpoint_provenance(const CheckpointData& checkpoint)
{
    const auto& provenance = checkpoint.provenance;
    const auto species = static_cast<size_t>(checkpoint.num_species);
    const auto is_canonical_identity = [](const std::string& identity) {
        return std::none_of(identity.begin(), identity.end(), [](char character) {
            return character >= 'A' && character <= 'Z';
        });
    };
    const auto& gravity=provenance.gravity_controls;
    if (!std::all_of(gravity.begin(),gravity.end(),[](double x){return std::isfinite(x);})) return false;
    if (provenance.gravity_type=="self") {
        if ((provenance.gravity_boundary!="periodic" && provenance.gravity_boundary!="isolated"
             && provenance.gravity_boundary!="dirichlet" && provenance.gravity_boundary!="neumann"
             && provenance.gravity_boundary!="user") || gravity.size()!=4 || gravity[0]<=0.
            || gravity[1]<=0. || gravity[1]>=1. || gravity[2]<0. || gravity[3]<1. || std::floor(gravity[3])!=gravity[3]) return false;
    } else if (provenance.gravity_type=="external") {
        if (gravity.size()!=3 || provenance.gravity_boundary!="none") return false;
    } else if (provenance.gravity_type!="none" || !gravity.empty() || provenance.gravity_boundary!="none") return false;
    if (!provenance.available || provenance.boundary_identity.empty() || provenance.eos_type.empty()
        || provenance.active_network.empty()
        || !is_canonical_identity(provenance.eos_type)
        || !is_canonical_identity(provenance.active_network)
        || provenance.species_names.size() != species
        || provenance.species_A.size() != species
        || provenance.species_Z.size() != species
        || provenance.species_gamma.size() != species
        || provenance.species_Cv.size() != species) {
        return false;
    }
    if (std::any_of(provenance.species_names.begin(),
                    provenance.species_names.end(),
                    [](const std::string& name) { return name.empty(); })) {
        return false;
    }
    if (provenance.burn_enabled) {
        if (provenance.active_network == "none") return false;
    } else if (provenance.active_network != "none"
               || provenance.nse_enabled) {
        return false;
    }
    if (provenance.eos_type == "ideal") {
        return std::isfinite(provenance.ideal_gamma)
            && provenance.ideal_gamma > 1.0
            && provenance.eos_table_path.empty()
            && provenance.eos_table_sha256.empty();
    }
    const bool valid_sha256 = provenance.eos_table_sha256.size() == 64
        && std::all_of(provenance.eos_table_sha256.begin(),
                       provenance.eos_table_sha256.end(), [](char character) {
                           return (character >= '0' && character <= '9')
                               || (character >= 'a' && character <= 'f');
                       });
    return !provenance.eos_table_path.empty()
        && valid_sha256;
}

} // namespace

// Explicit close is required: HighFive destructor errors are only logged.
// Retain an extra HDF5 C reference across HighFive::File teardown so H5Fclose
// is checked explicitly without inheriting from File or mutating protected _hid.
class CheckedHdf5File final {
public:
    CheckedHdf5File(const std::string& filename, unsigned open_flags)
        : file_(std::in_place, filename, open_flags)
    {
    }

    File& get() { return *file_; }

    void flush_and_close_checked(const char* label)
    {
        if (!file_.has_value()) {
            throw std::logic_error(std::string(label) + " already closed.");
        }
        file_->flush();
        const hid_t fid = file_->getId();
        if (H5Fget_obj_count(fid, H5F_OBJ_ALL | H5F_OBJ_LOCAL) != 1) {
            throw std::runtime_error(std::string(label) + " still has open child handles.");
        }
        if (H5Iinc_ref(fid) < 0) {
            throw std::runtime_error(std::string(label) + " handle retention failed.");
        }
        file_.reset();
        if (H5Fclose(fid) < 0) {
            if (H5Iis_valid(fid) > 0) {
                (void)H5Idec_ref(fid);
            }
            throw std::runtime_error(std::string(label) + " close failed.");
        }
    }

private:
    std::optional<File> file_;
};

void write_atomic_hdf5(const std::string& filepath, const char* label,
                       const std::function<void(HighFive::File&)>& populate)
{
    const auto temporary = create_plot_temporary(filepath);
    try {
        CheckedHdf5File file(temporary.string(), File::ReadWrite | File::Truncate);
        populate(file.get());
        file.flush_and_close_checked(label);
        std::filesystem::rename(temporary, filepath);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

void write_hdf5_plt_impl(const std::string& filepath, double current_time, int dim, const std::string& geom,
                         const std::vector<size_t>& dims,
                         const std::vector<double>& coord_x, const std::vector<double>& coord_y, const std::vector<double>& coord_z,
                         const std::vector<int>& block_levels, const std::vector<std::uint64_t>& block_mortons,
                         const std::map<std::string, std::vector<double>>& data_map,
                         const PlotNativeGrid* native_grid,
                         const PlotSourceIdentity* source_identity,
                         const std::map<std::string, PlotFieldMetadata>* field_metadata,
                         int publication_index)
{
    const bool axisymmetric = dim == 2 && geom == "cylindrical";
    // New Cyl2 publications always carry authoritative native bounds/identity;
    // a legacy/partial writer cannot silently publish this chart.
    if (axisymmetric && (!native_grid || !source_identity || !source_identity->formal))
        throw std::invalid_argument("Cylindrical2D Plotfile requires formal native chart identity.");
    if (dim < 1 || dim > 3 || dims.size() != static_cast<size_t>(dim + 1)
        || !std::isfinite(current_time) || dims.front() == 0 || data_map.empty())
        throw std::invalid_argument("Invalid plotfile dimensions/time/fields.");
    size_t cells = 1;
    for (size_t extent : dims) {
        if (extent == 0 || cells > std::numeric_limits<size_t>::max() / extent)
            throw std::invalid_argument("Invalid plotfile shape.");
        cells *= extent;
    }
    if (coord_x.size() != cells || coord_y.size() != cells || coord_z.size() != cells
        || block_levels.size() != dims.front() || block_mortons.size() != dims.front())
        throw std::invalid_argument("Inconsistent plotfile coordinate/block payload.");
    for (const auto& [name, buffer] : data_map)
        if (name.empty() || name.find('/') != std::string::npos || buffer.size() != cells)
            throw std::invalid_argument("Invalid plotfile field name/length.");
    if (native_grid) {
        if ((geom!="cartesian" && geom!="cylindrical" && geom!="spherical") || native_grid->cell_measure.size() != cells)
            throw std::invalid_argument("Invalid candidate native grid geometry/length.");
        for (size_t axis = 0; axis < 3; ++axis) {
            if (native_grid->lower[axis].size() != cells
                || native_grid->upper[axis].size() != cells
                || native_grid->logical[axis].size() != dims.front())
                throw std::invalid_argument("Invalid native grid bounds/logical shape.");
            for (size_t cell = 0; cell < cells; ++cell) {
                double lo = native_grid->lower[axis][cell], hi = native_grid->upper[axis][cell];
                if (!std::isfinite(lo) || !std::isfinite(hi)
                    || (axis < static_cast<size_t>(dim) ? hi <= lo : lo != 0. || hi != 0.))
                    throw std::invalid_argument("Invalid native cell bounds.");
            }
        }
        const auto expected_unit=geom=="cartesian"?(dim==1?"cm":dim==2?"cm^2":"cm^3"):
            dim==3 || (geom=="spherical" && dim==1) || axisymmetric?"cm^3":"cm^2";
        const auto expected_normalization=geom=="cartesian"?
            (dim==1?"per_unit_transverse_area":dim==2?"per_unit_transverse_length":"full_volume"):
            dim==3?"full_volume":axisymmetric?"per_unit_azimuth":geom=="spherical" && dim==1?"per_unit_solid_angle":
            dim==1?"per_unit_azimuth_and_axial_length":"per_unit_transverse_length";
        if ((native_grid->measure_unit!="unknown" || native_grid->normalization!="unknown")
            && (native_grid->measure_unit!=expected_unit || native_grid->normalization!=expected_normalization))
            throw std::invalid_argument("Invalid native measure declaration.");
        for (double measure : native_grid->cell_measure)
            if (!std::isfinite(measure) || measure <= 0.)
                throw std::invalid_argument("Invalid native cell measure.");
    }
    if (field_metadata) {
        const auto text_ok=[](const std::string& v) {
            return !v.empty() && v.size()<=256 && v.find(char(0))==std::string::npos;
        };
        for (const auto& [name,m] : *field_metadata) {
            if (!data_map.contains(name) || !text_ok(m.unit) || !text_ok(m.basis)
                || !text_ok(m.meaning) || !text_ok(m.averaging) || m.unit_reason.size()>256
                || m.unit_reason.find(char(0))!=std::string::npos
                || (m.unit=="unknown" && m.unit_reason.empty()))
                throw std::invalid_argument("Invalid plot field metadata.");
        }
    }
    if (source_identity) {
        const auto& id=*source_identity;
        if (!id.run_id.empty() && !arch::core::valid_run_identity(id.run_id))
            throw std::invalid_argument("Invalid plot run identity.");
        if (!id.unit_system.empty() && id.unit_system!="cgs")
            throw std::invalid_argument("Unsupported plot unit system.");
        const auto text_ok=[](const std::string& text) {
            return text.size()<=128 && text.find(char(0))==std::string::npos;
        };
        if (!text_ok(id.case_id) || !text_ok(id.eos_type) || id.species_names.size()>128
            || !std::all_of(id.species_names.begin(),id.species_names.end(),[&](const auto& n){return !n.empty()&&text_ok(n);}))
            throw std::invalid_argument("Invalid plot source identity text.");
        if (!id.eos_table_sha256.empty() &&
            (id.eos_table_sha256.size()!=64 || !std::all_of(id.eos_table_sha256.begin(),id.eos_table_sha256.end(),
             [](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})))
            throw std::invalid_argument("Invalid plot EOS table digest.");
        if (!id.raw_config_sha256.empty() &&
            (id.raw_config_sha256.size()!=64 || !std::all_of(id.raw_config_sha256.begin(),id.raw_config_sha256.end(),
             [](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})))
            throw std::invalid_argument("Invalid raw config digest.");
        if (!id.binary_sha256.empty() &&
            (id.binary_sha256.size()!=64 || !std::all_of(id.binary_sha256.begin(),id.binary_sha256.end(),
             [](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})))
            throw std::invalid_argument("Invalid plot binary digest.");
        if (id.eos_type=="ideal" && (!std::isfinite(id.ideal_gamma) || id.ideal_gamma<=1. || !id.eos_table_sha256.empty()))
            throw std::invalid_argument("Invalid plot ideal EOS identity.");
        if (id.eos_type.empty() && (!id.eos_table_sha256.empty() || !id.species_names.empty()))
            throw std::invalid_argument("Plot EOS evidence requires its resolved policy.");
        const bool has_properties=!id.species_A.empty() || !id.species_Z.empty()
            || !id.species_gamma.empty() || !id.species_Cv.empty();
        if (has_properties) {
            for(const auto* values:{&id.species_A,&id.species_Z,&id.species_gamma,&id.species_Cv})
                if (id.eos_type.empty() || id.species_names.empty()
                    || values->size()!=id.species_names.size()
                    || !std::all_of(values->begin(),values->end(),[](double v){return std::isfinite(v);}))
                    throw std::invalid_argument("Invalid plot resolved species properties.");
        }
    }
    if (source_identity && source_identity->formal) {
        const auto& id=*source_identity;
        const auto config_fields=arch::config::decode_identity_record(id.effective_config_record);
        arch::config::require_configuration_identity_coverage(config_fields);
        const auto eos_fields=arch::config::decode_identity_record(id.eos_identity_record);
        if(arch::config::identity_value(config_fields,"version",'s')!=arch::config::effective_configuration_version
            || arch::config::identity_value(config_fields,"physics.hydro_model",'s')!=id.hydro_model
            || (id.hydro_model!="newtonian" && id.hydro_model!="srhd")
            || (id.hydro_model=="srhd" && (geom!="cartesian" || dim!=1 || !field_metadata
                || !data_map.contains("D") || !data_map.contains("SX") || !data_map.contains("SY")
                || !data_map.contains("SZ") || !data_map.contains("TAU") || !data_map.contains("W")))
            || arch::config::identity_value(config_fields,"case.id",'s')!=id.case_id
            || arch::config::identity_value(config_fields,"case.compiled-source",'s')!=id.case_source_sha256
            || arch::config::identity_value(config_fields,"backend",'s')!=id.resolved_backend
            || arch::config::identity_value(config_fields,"grid.dim",'i')!=std::to_string(dim)
            || arch::config::identity_value(config_fields,"grid.geometry",'s')!=geom
            || arch::config::identity_value(eos_fields,"version",'s')!="arch-eos-identity-1"
            || arch::config::identity_value(eos_fields,"type",'s')!=id.eos_type
            || arch::config::identity_value(eos_fields,"accepted-table-fingerprint",'s')!=id.eos_table_sha256
            || arch::config::identity_value(config_fields,"physics.eos_coulomb_mult",'d')
                !=arch::config::identity_value(eos_fields,"coulomb-multiplier",'d'))
            throw std::invalid_argument("Contradictory formal configuration/EOS record");
        // IEEE-754 binary64 bits, in fixed big-endian hexadecimal order, are
        // identity evidence; decimal formatting must not round these fields.
        const auto bits=[](double value) {
            const auto number=std::bit_cast<std::uint64_t>(value);
            const char* digits="0123456789abcdef";std::string encoded(16,'0');
            for(int i=0;i<16;++i)encoded[15-i]=digits[(number>>(4*i))&15];
            return encoded;
        };
        if(id.species_names.empty() && id.eos_type!="ideal")
            throw std::invalid_argument("Formal table EOS provenance requires resolved constituents");
        // A gamma-only IdealGas has a known, empty composition. Every ordered
        // vector must explicitly record count zero; absent counts or extra
        // indexed entries cannot certify that state.
        for(const auto* name:{"names","A","Z","gamma","Cv"}) {
            const std::string prefix="species."+std::string(name)+".";
            if(arch::config::identity_value(eos_fields,prefix+"count",'i')!=std::to_string(id.species_names.size()))
                throw std::invalid_argument("Contradictory formal EOS constituent count: "+std::string(name));
            for(const auto& [key,value]:eos_fields) {
                (void)value;
                if(!key.starts_with(prefix) || key==prefix+"count")continue;
                const auto index_text=std::string_view(key).substr(prefix.size());
                std::size_t index=0;
                const auto parsed=std::from_chars(index_text.data(),index_text.data()+index_text.size(),index);
                if(parsed.ec!=std::errc{} || parsed.ptr!=index_text.data()+index_text.size()
                    || index>=id.species_names.size() || index_text!=std::to_string(index))
                    throw std::invalid_argument("Unexpected formal EOS constituent entry: "+key);
            }
        }
        if(id.eos_type=="ideal" && (arch::config::identity_value(eos_fields,"ideal-gamma",'d')!=bits(id.ideal_gamma)
            || arch::config::identity_value(config_fields,"physics.gamma",'d')!=bits(id.ideal_gamma)))
            throw std::invalid_argument("Contradictory formal IdealGas gamma");
        for(const auto* values:{&id.species_A,&id.species_Z,&id.species_gamma,&id.species_Cv})
            if(values->size()!=id.species_names.size())
                throw std::invalid_argument("Incomplete formal EOS constituent properties");
        for(std::size_t i=0;i<id.species_names.size();++i) {
            if(arch::config::identity_value(eos_fields,"species.names."+std::to_string(i),'s')!=id.species_names[i])
                throw std::invalid_argument("Contradictory formal species name");
            for(const auto& [name,values]:std::initializer_list<std::pair<const char*,const std::vector<double>*>>{
                {"A",&id.species_A},{"Z",&id.species_Z},{"gamma",&id.species_gamma},{"Cv",&id.species_Cv}})
                if(values->size()!=id.species_names.size() || arch::config::identity_value(eos_fields,
                    "species."+std::string(name)+"."+std::to_string(i),'d')!=bits((*values)[i]))
                    throw std::invalid_argument("Contradictory formal EOS constituent property");
        }
        if(native_grid) {
            const std::array<std::string,3> axes=geom=="cartesian"?std::array<std::string,3>{"x","y","z"}:
                dim==3?
                (geom=="cylindrical"?std::array<std::string,3>{"r","z","phi"}:std::array<std::string,3>{"r","theta","phi"}):
                std::array<std::string,3>{"r",axisymmetric?"z":"phi","inactive"};
            for(int i=0;i<3;++i) {
                const std::string axis=i<dim?axes[i]:"inactive";
                const std::string unit=i>=dim?"inactive":axis=="theta"||axis=="phi"?"rad":"cm";
                if(native_grid->axes[i]!=axis||native_grid->axis_units[i]!=unit)
                    throw std::invalid_argument("Contradictory formal native coordinate declaration");
            }
            const std::string convention=geom=="cartesian"?
                "active-coordinate-product; inactive-measures-omitted":"GridMetrics-native-coordinate-integral";
            if(native_grid->measure_convention!=convention)
                throw std::invalid_argument("Contradictory formal native measure convention");
        }
        const auto digest=[](const std::string& value) {
            return value.size()==64 && std::all_of(value.begin(),value.end(),[](char c) {
                return (c>='0'&&c<='9') || (c>='a'&&c<='f');
            });
        };
        const auto record_ok=[&](const std::string& record,const std::string& hash) {
            return !record.empty() && record.size()<=1024*1024 && record.find(char(0))==std::string::npos
                && digest(hash) && arch::core::string_sha256(record)==hash;
        };
        if (!native_grid || !arch::core::valid_run_identity(id.run_id)
            || id.case_id.empty() || !digest(id.case_source_sha256)
            || !digest(id.raw_config_sha256) || !digest(id.binary_sha256)
            || id.effective_config_version!=arch::config::effective_configuration_version
            || !record_ok(id.effective_config_record,id.effective_config_sha256)
            || id.build_identity_version!="arch-build-identity-1"
            || id.build_identity_scope!="project-source-and-configured-compiler-profile"
            || !record_ok(id.source_manifest_record,id.source_manifest_sha256)
            || !record_ok(id.build_profile_record,id.build_profile_sha256)
            || !digest(id.build_id)
            || arch::core::string_sha256(id.build_identity_version+"\n"+id.source_manifest_sha256
                    +"\n"+id.build_profile_sha256+"\n")!=id.build_id
            || id.eos_identity_version!="arch-eos-identity-1"
            || !record_ok(id.eos_identity_record,id.eos_identity_sha256)
            || id.eos_type.empty() || id.unit_system!="cgs"
            || (id.eos_type!="ideal" && !digest(id.eos_table_sha256))
            || (id.resolved_backend!="cpu" && id.resolved_backend!="cuda")
            || (!id.source_git_head.empty() && (id.source_git_head.size()!=40
                || !std::all_of(id.source_git_head.begin(),id.source_git_head.end(),[](char c) {
                    return (c>='0'&&c<='9') || (c>='a'&&c<='f');
                })))
            || (id.source_git_dirty!="true" && id.source_git_dirty!="false" && id.source_git_dirty!="unknown"))
            throw std::invalid_argument("Incomplete or inconsistent formal Plotfile provenance");
    }
    // Same-directory atomic replacement retains legacy overwrite semantics.
    // Atomic visibility does not promise power-loss durability (no fsync).
    const auto temporary_path = create_plot_temporary(filepath);
    try {
        CheckedHdf5File checked_file(temporary_path.string(), File::ReadWrite | File::Truncate);
        File& file = checked_file.get();
        file.createAttribute("time", current_time);
        file.createAttribute("dim", dim);
        file.createAttribute("geometry", geom);
        if (source_identity && source_identity->formal) {
            const auto chart = checkpoint_geometry_identity(dim,geom);
            file.createAttribute("geometry_semantics_revision",chart.revision);
            file.createAttribute("geometry_chart",chart.chart);
        }
        file.createAttribute("time_unit",std::string(source_identity && source_identity->unit_system=="cgs" ? "s" : "unknown"));

        {
        const bool formal=source_identity && source_identity->formal;
        file.createAttribute("plot_publication_version", std::string(formal?"arch-plot-publication-1":"candidate-1"));
        file.createAttribute("plot_publication_state", std::string("complete"));
        if (source_identity && source_identity->formal && source_identity->hydro_model == "srhd") {
            file.createAttribute("hydro_model", std::string("srhd"));
            file.createAttribute("energy_reference", std::string("total-minus-D-c2"));
        }
        file.createAttribute("plot_publication_method", std::string("checked-close-atomic-replace"));
        file.createAttribute("plot_storage_order", std::string("x1-fastest"));
        file.createAttribute("plot_identity_state", std::string(formal?"recorded":"unknown"));
        Group grid_group = file.createGroup("Grid");
        Group data_group = file.createGroup("Data");
        grid_group.createAttribute("coordinate_basis",std::string("cartesian"));
        grid_group.createAttribute("coordinate_unit",std::string(source_identity && source_identity->unit_system=="cgs" ? "cm" : "unknown"));

        grid_group.createDataSet("x", coord_x);
        grid_group.createDataSet("y", coord_y);
        grid_group.createDataSet("z", coord_z);
        grid_group.createDataSet("level", block_levels);
        grid_group.createDataSet("morton", block_mortons);

        if (source_identity) {
            const auto& id=*source_identity;
            Group identity=file.createGroup("SourceIdentity");
            identity.createAttribute("version",std::string(formal?"arch-plot-identity-1":"candidate-identity-1"));
            identity.createAttribute("scope",std::string(formal?"resolved-runtime":"partial"));
            identity.createAttribute("case_id",id.case_id.empty()?std::string("unknown"):id.case_id);
            identity.createAttribute("case_source",id.case_id.empty()?std::string("unknown"):std::string("ConfigurationInput.case_id"));
            identity.createAttribute("binary_sha256",id.binary_sha256.empty()?std::string("unknown"):id.binary_sha256);
            identity.createAttribute("binary_source",id.binary_sha256.empty()?std::string("unknown"):
                std::string(arch::core::running_executable_source()));
            identity.createAttribute("binary_scope",std::string("main-executable-only"));
            identity.createAttribute("raw_config_sha256",id.raw_config_sha256.empty()?std::string("unknown"):id.raw_config_sha256);
            identity.createAttribute("raw_config_source",id.raw_config_sha256.empty()?std::string("unknown"):
                std::string("ConfigurationInput.raw_text; exact parser bytes"));
            identity.createAttribute("eos_type",id.eos_type.empty()?std::string("unknown"):id.eos_type);
            identity.createAttribute("eos_source",id.eos_type.empty()?std::string("unknown"):std::string("resolved-runtime-checkpoint-provenance"));
            identity.createAttribute("eos_table_sha256",id.eos_table_sha256.empty()?std::string("unknown"):id.eos_table_sha256);
            identity.createAttribute("eos_table_state",id.eos_type=="ideal"?std::string("not-applicable"):
                id.eos_table_sha256.empty()?std::string("unknown"):std::string("recorded"));
            identity.createAttribute("species_identity_state",id.eos_type.empty()?std::string("unknown"):std::string("recorded"));
            identity.createAttribute("ideal_gamma_available",id.eos_type=="ideal"?1:0);
            if(id.eos_type=="ideal")identity.createAttribute("ideal_gamma",id.ideal_gamma);
            identity.createAttribute("species_count",static_cast<int>(id.species_names.size()));
            if(!id.species_names.empty())identity.createDataSet("species_names",id.species_names);
            const bool has_properties=!id.species_A.empty();
            // Formal gamma-only IdealGas records an exact empty composition;
            // omitting its zero-length datasets does not mean evidence is unknown.
            const bool recorded_properties=has_properties || (formal && id.eos_type=="ideal" && id.species_names.empty());
            identity.createAttribute("species_properties_version",std::string("checkpoint-species-1"));
            identity.createAttribute("species_properties_state",std::string(recorded_properties?"recorded":"unknown"));
            identity.createAttribute("species_properties_source",std::string(recorded_properties?
                "resolved-runtime-checkpoint-provenance":"unknown"));
            if(has_properties) {
                identity.createDataSet("species_A",id.species_A);
                identity.createDataSet("species_Z",id.species_Z);
                identity.createDataSet("species_gamma",id.species_gamma);
                identity.createDataSet("species_Cv",id.species_Cv);
            } else if(!recorded_properties) {
                identity.createAttribute("species_properties_reason",
                    std::string("resolved species properties not supplied by caller"));
            }
            identity.createAttribute("run_id",id.run_id.empty()?std::string("unknown"):id.run_id);
            identity.createAttribute("run_id_source",id.run_id.empty()?std::string("unknown"):
                std::string("DriverIO output session; OS-generated UUIDv4"));
            if(formal) {
                // This binds the closed file to the managed invocation even
                // when a later run publishes to precisely the same name.
                if (const auto* job = plot_notice::owner(publication_index))
                    identity.createAttribute("studio_publication",std::string(job)+"/"+std::to_string(publication_index));
                identity.createAttribute("case_source_sha256",id.case_source_sha256);
                identity.createAttribute("case_source_identity_source",std::string("compiled-case-registration"));
                identity.createAttribute("effective_config_version",id.effective_config_version);
                identity.createAttribute("effective_config_sha256",id.effective_config_sha256);
                identity.createAttribute("effective_config_source",std::string("immutable-runtime-config-and-resolved-plan"));
                identity.createAttribute("build_identity_version",id.build_identity_version);
                identity.createAttribute("build_identity_scope",id.build_identity_scope);
                identity.createAttribute("build_id",id.build_id);
                identity.createAttribute("build_source",std::string("CMake-embedded-project-source-and-compiler-profile"));
                identity.createAttribute("source_manifest_sha256",id.source_manifest_sha256);
                identity.createAttribute("build_profile_sha256",id.build_profile_sha256);
                identity.createAttribute("source_git_head",id.source_git_head.empty()?std::string("not-applicable"):id.source_git_head);
                identity.createAttribute("source_git_dirty",id.source_git_dirty);
                identity.createAttribute("source_git_source",std::string("optional-build-time-annotation"));
                identity.createAttribute("eos_identity_version",id.eos_identity_version);
                identity.createAttribute("eos_identity_sha256",id.eos_identity_sha256);
                identity.createAttribute("eos_table_identity_kind",std::string(id.eos_type=="ideal"?"not-applicable":
                    id.eos_type=="helmholtz"?"accepted-table-content":"accepted-table-content-and-component-interpretation"));
                identity.createAttribute("resolved_backend",id.resolved_backend);
                identity.createDataSet("effective_config_record",id.effective_config_record);
                identity.createDataSet("source_manifest_record",id.source_manifest_record);
                identity.createDataSet("build_profile_record",id.build_profile_record);
                identity.createDataSet("eos_identity_record",id.eos_identity_record);
            } else {
                for(const auto& [name,reason]:std::map<std::string,std::string>{
                    {"effective_config_sha256","authoritative effective-config identity not supplied to writer"},
                    {"build_id","authoritative Build Manifest identity not supplied to writer"},
                    {"source_git_head","authoritative source Git identity not supplied to writer"}}) {
                    identity.createAttribute(name,std::string("unknown"));
                    identity.createAttribute(name+"_reason",reason);
                }
            }
            identity.createAttribute("eos_unit_system",id.unit_system.empty()?std::string("unknown"):id.unit_system);
        }

        if (native_grid) {
            Group native = file.createGroup("NativeGrid");
            native.createAttribute("version", std::string(
                formal?(geom=="cartesian"?"arch-native-cartesian-1":"arch-native-curvilinear-1"):"candidate-cartesian-1"));
            if(formal) {
                native.createAttribute("native_geometry",geom);
                for(std::size_t axis=0;axis<3;++axis) {
                    const std::string key="x"+std::to_string(axis+1);
                    native.createAttribute(key+"_axis",native_grid->axes[axis]);
                    native.createAttribute(key+"_unit",native_grid->axis_units[axis]);
                }
            }
            native.createAttribute("centering", std::string("cell"));
            native.createAttribute("ghost_cells", 0);
            native.createAttribute("block_kind", std::string("active-leaf"));
            native.createAttribute("center_basis", std::string("cartesian"));
            native.createAttribute("measure_source", std::string("GridMetrics::CellVolume"));
            native.createAttribute("measure_convention",
                std::string(formal?native_grid->measure_convention:
                    "active-coordinate-product; inactive-measures-omitted"));
            native.createAttribute("measure_unit", native_grid->measure_unit);
            native.createAttribute("measure_normalization", native_grid->normalization);
            native.createAttribute("logical_identity",
                std::string("file-local level/logical_x1/logical_x2/logical_x3"));
            for (size_t axis = 0; axis < 3; ++axis) {
                const std::string name = "x" + std::to_string(axis+1);
                native.createDataSet(name + "_lower", native_grid->lower[axis]);
                native.createDataSet(name + "_upper", native_grid->upper[axis]);
                native.createDataSet("logical_" + name, native_grid->logical[axis]);
            }
            native.createDataSet("cell_measure", native_grid->cell_measure);
        }

        for (const auto& [name, buffer] : data_map) {
            DataSet ds = data_group.createDataSet<double>(name, DataSpace(dims));
            ds.write_raw(buffer.data());
            PlotFieldMetadata metadata;
            if (field_metadata) {
                if (const auto it=field_metadata->find(name);it!=field_metadata->end()) metadata=it->second;
            }
            ds.createAttribute("metadata_version",std::string(formal?"arch-field-1":"candidate-field-1"));
            ds.createAttribute("unit",metadata.unit);
            ds.createAttribute("centering",std::string("cell"));
            ds.createAttribute("basis",metadata.basis);
            ds.createAttribute("meaning",metadata.meaning);
            ds.createAttribute("averaging",metadata.averaging);
            if (!metadata.unit_reason.empty()) ds.createAttribute("unit_reason",metadata.unit_reason);
        }

        }
        checked_file.flush_and_close_checked("Plotfile");
        const auto notice = plot_notice::prepare(temporary_path, filepath, source_identity,
                                                  publication_index, current_time);
        std::filesystem::rename(temporary_path, filepath);
        plot_notice::report(notice);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary_path, ignored);
        throw;
    }
    std::cout << "[IO] Saved PLT: " << filepath << " at t=" << current_time << std::endl;
}

void write_hdf5_chk_impl(const std::string& filepath, const CheckpointData& checkpoint)
{
    const auto geometry_identity = (checkpoint.geometry_identity.revision == 0 && checkpoint.geometry_identity.chart.empty()
        && !(checkpoint.dim == 2 && checkpoint.geometry == "cylindrical"))
        ? CheckpointGeometryIdentity{1, "existing"} : checkpoint.geometry_identity;
    require_checkpoint_geometry_compatible(checkpoint.dim, checkpoint.geometry,
                                          geometry_identity, geometry_identity);
    const size_t blocks = checkpoint.levels.size();
    if (!has_consistent_checkpoint_payload(checkpoint)) {
        throw std::invalid_argument("Checkpoint payload dimensions are inconsistent.");
    }
    if (!has_canonical_checkpoint_rows(checkpoint))
        throw std::invalid_argument("Checkpoint rows must have representable, strictly increasing Morton keys.");
    if (!has_valid_timestep_state(checkpoint)) {
        throw std::invalid_argument("Checkpoint timestep-controller state is invalid.");
    }
    if (!checkpoint.has_enuc_rate) {
        throw std::invalid_argument(
            "Checkpoint ENUC restart state is unavailable.");
    }
    if ((checkpoint.num_species > 0 && !checkpoint.has_mass_fractions)
        || !has_consistent_checkpoint_composition(checkpoint)) {
        throw std::invalid_argument(
            "Checkpoint native mass fractions are missing or inconsistent with rhoX.");
    }
    if (!has_consistent_checkpoint_provenance(checkpoint)) {
        throw std::invalid_argument(
            "Checkpoint scientific provenance is inconsistent.");
    }
    if (const auto error = state_control_error(checkpoint.state_controls); !error.empty())
        throw std::invalid_argument(error);
    if (!has_valid_repair_ledger(checkpoint))
        throw std::invalid_argument("Checkpoint repair ledger is invalid.");
    std::filesystem::path temporary_path;
    try {
        temporary_path = create_plot_temporary(filepath);
        CheckedHdf5File checked_file(temporary_path.string(), File::ReadWrite | File::Truncate);
        File& file = checked_file.get();
        {
            file.createAttribute("checkpoint_version", checkpoint_format_version);
            file.createDataSet("state_repairs", checkpoint.repairs.values);
            file.createAttribute("repair_semantics",std::string("existing-volume-v1"));
            file.createDataSet("state_controls", checkpoint.state_controls);
            file.createAttribute("repair_block_uid", checkpoint.repairs.block_uid);
            file.createAttribute("repair_stage", checkpoint.repairs.stage);
            file.createAttribute("repair_time", checkpoint.repairs.time);
            file.createDataSet("repair_position", std::vector<double>(checkpoint.repairs.position, checkpoint.repairs.position+3));
            file.createAttribute("time", checkpoint.time);
            file.createAttribute("dt_old", checkpoint.dt_old);
            file.createAttribute("dt_burn", checkpoint.dt_burn);
            file.createAttribute("resume_after_regrid", checkpoint.resume_after_regrid ? 1 : 0);
            file.createAttribute("step", checkpoint.step_count);
            file.createAttribute("chk_index", checkpoint.chk_file_index);
            file.createAttribute("plt_index", checkpoint.plt_file_index);
            file.createAttribute("dim", checkpoint.dim);
            file.createAttribute("geometry", checkpoint.geometry);
            file.createAttribute("geometry_semantics_revision", geometry_identity.revision);
            file.createAttribute("geometry_chart", geometry_identity.chart);
            file.createAttribute("num_species", checkpoint.num_species);
            file.createAttribute("cells_per_block", checkpoint.cells_per_block);
            file.createAttribute("eos_type", checkpoint.provenance.eos_type);
            file.createAttribute("boundary_identity", checkpoint.provenance.boundary_identity);
            file.createAttribute("gravity_type", checkpoint.provenance.gravity_type);
            file.createAttribute("gravity_boundary", checkpoint.provenance.gravity_boundary);
            file.createDataSet("gravity_controls", checkpoint.provenance.gravity_controls);
            file.createAttribute("ideal_gamma", checkpoint.provenance.ideal_gamma);
            file.createAttribute(
                "burn_enabled", checkpoint.provenance.burn_enabled ? 1 : 0);
            file.createAttribute(
                "active_network", checkpoint.provenance.active_network);
            file.createAttribute(
                "nse_enabled", checkpoint.provenance.nse_enabled ? 1 : 0);
            file.createAttribute(
                "eos_table_path", checkpoint.provenance.eos_table_path);
            file.createAttribute(
                "eos_table_sha256", checkpoint.provenance.eos_table_sha256);

            Group blocks_group = file.createGroup("Blocks");
            blocks_group.createDataSet("level", checkpoint.levels);
            blocks_group.createDataSet("logical_x1", checkpoint.logical_x1);
            blocks_group.createDataSet("logical_x2", checkpoint.logical_x2);
            blocks_group.createDataSet("logical_x3", checkpoint.logical_x3);

            Group data = file.createGroup("Data");
            const std::vector<size_t> field_dims = {blocks, checkpoint.cells_per_block};
            const auto write_field = [&](const std::string& name, const std::vector<double>& values) {
                DataSet dataset = data.createDataSet<double>(name, DataSpace(field_dims));
                dataset.write_raw(values.data());
            };
            write_field("rho", checkpoint.rho);
            write_field("mom_u", checkpoint.mom_u);
            write_field("mom_v", checkpoint.mom_v);
            write_field("mom_w", checkpoint.mom_w);
            write_field("eng", checkpoint.eng);
            write_field("enuc_rate", checkpoint.enuc_rate);
            if (checkpoint.num_species > 0) {
                const std::vector<size_t> dims = {
                    static_cast<size_t>(checkpoint.num_species), blocks, checkpoint.cells_per_block};
                DataSet dataset = data.createDataSet<double>("rhoX", DataSpace(dims));
                dataset.write_raw(checkpoint.rhoX.data());
                DataSet fractions = data.createDataSet<double>("X", DataSpace(dims));
                fractions.write_raw(checkpoint.mass_fractions.data());
                Group species = file.createGroup("Species");
                species.createDataSet("name", checkpoint.provenance.species_names);
                species.createDataSet("A", checkpoint.provenance.species_A);
                species.createDataSet("Z", checkpoint.provenance.species_Z);
                species.createDataSet("gamma", checkpoint.provenance.species_gamma);
                species.createDataSet("Cv", checkpoint.provenance.species_Cv);
            }
        }
        checked_file.flush_and_close_checked("Checkpoint");
        std::filesystem::rename(temporary_path, filepath);
    } catch (const std::exception& err) {
        if (!temporary_path.empty()) {
            std::error_code ignored;
            std::filesystem::remove(temporary_path, ignored);
        }
        throw std::runtime_error("Checkpoint write failed: " + std::string(err.what()));
    } catch (...) {
        if (!temporary_path.empty()) {
            std::error_code ignored;
            std::filesystem::remove(temporary_path, ignored);
        }
        throw;
    }
    std::cout << "[IO] Saved CHK: " << filepath << " at step "
              << checkpoint.step_count << " with " << blocks << " AMR leaves." << std::endl;
}

CheckpointData read_hdf5_chk_impl(const std::string& filepath)
{
    try {
        File file(filepath, File::ReadOnly);
        CheckpointData checkpoint;
        int version = 0;
        file.getAttribute("checkpoint_version").read(version);
        if (version == 8)
            throw std::runtime_error("SRHD checkpoint v8 cannot initialize a Newtonian run. "
                                     "Provide a Newtonian checkpoint or start from initial data.");
        if (version != checkpoint_format_version)
            throw std::runtime_error("Unsupported checkpoint format version.");
        file.getDataSet("state_repairs").read(checkpoint.repairs.values);
        file.getDataSet("state_controls").read(checkpoint.state_controls);
        if (const auto error = state_control_error(checkpoint.state_controls); !error.empty())
            throw std::runtime_error(error);
        file.getAttribute("repair_block_uid").read(checkpoint.repairs.block_uid);
        file.getAttribute("repair_stage").read(checkpoint.repairs.stage);
        file.getAttribute("repair_time").read(checkpoint.repairs.time);
        std::vector<double> position;
        file.getDataSet("repair_position").read(position);
        if (position.size()!=3 || !std::all_of(position.begin(),position.end(),[](double v){return std::isfinite(v);})
            || !std::isfinite(checkpoint.repairs.time) || checkpoint.repairs.time < 0.0
            || checkpoint.repairs.stage < 0 || checkpoint.repairs.stage > 3)
            throw std::runtime_error("Invalid checkpoint repair location");
        std::copy_n(position.begin(),3,checkpoint.repairs.position);
        file.getAttribute("time").read(checkpoint.time);
        int resume_after_regrid = 0;
        file.getAttribute("dt_old").read(checkpoint.dt_old);
        file.getAttribute("dt_burn").read(checkpoint.dt_burn);
        file.getAttribute("resume_after_regrid").read(resume_after_regrid);
        checkpoint.has_timestep_state = true;
        checkpoint.resume_after_regrid = resume_after_regrid != 0;
        if (!has_valid_timestep_state(checkpoint)) {
            throw std::runtime_error("Checkpoint timestep-controller state is invalid.");
        }
        file.getAttribute("step").read(checkpoint.step_count);
        file.getAttribute("chk_index").read(checkpoint.chk_file_index);
        file.getAttribute("plt_index").read(checkpoint.plt_file_index);
        file.getAttribute("dim").read(checkpoint.dim);
        file.getAttribute("geometry").read(checkpoint.geometry);
        const bool has_revision = file.hasAttribute("geometry_semantics_revision");
        const bool has_chart = file.hasAttribute("geometry_chart");
        if (has_revision != has_chart)
            throw std::runtime_error("Incomplete checkpoint geometry identity");
        if (has_revision) {
            file.getAttribute("geometry_semantics_revision").read(checkpoint.geometry_identity.revision);
            file.getAttribute("geometry_chart").read(checkpoint.geometry_identity.chart);
        }
        // Validate even when both attributes are absent: legacy Cyl2 is never
        // promoted to the new chart merely because its payload shape fits.
        require_checkpoint_geometry_compatible(checkpoint.dim, checkpoint.geometry,
                                               checkpoint.geometry_identity);
        if(file.hasAttribute("repair_semantics")) {
            std::string saved_repairs;
            file.getAttribute("repair_semantics").read(saved_repairs);
            if(saved_repairs!="existing-volume-v1")
                throw std::runtime_error("Checkpoint repair measure identity mismatch");
        }
        // Identity has been validated; never infer a historical nonzero ledger from its values.
        file.getAttribute("num_species").read(checkpoint.num_species);
        file.getAttribute("cells_per_block").read(checkpoint.cells_per_block);
        int burn_enabled = 0;
        int nse_enabled = 0;
        checkpoint.provenance.available = true;
        file.getAttribute("eos_type").read(checkpoint.provenance.eos_type);
        file.getAttribute("boundary_identity").read(checkpoint.provenance.boundary_identity);
        file.getAttribute("gravity_type").read(checkpoint.provenance.gravity_type);
        file.getAttribute("gravity_boundary").read(checkpoint.provenance.gravity_boundary);
        file.getDataSet("gravity_controls").read(checkpoint.provenance.gravity_controls);
        file.getAttribute("ideal_gamma").read(
            checkpoint.provenance.ideal_gamma);
        file.getAttribute("burn_enabled").read(burn_enabled);
        file.getAttribute("active_network").read(
            checkpoint.provenance.active_network);
        file.getAttribute("nse_enabled").read(nse_enabled);
        if ((burn_enabled != 0 && burn_enabled != 1)
            || (nse_enabled != 0 && nse_enabled != 1)) {
            throw std::runtime_error(
                "Checkpoint burn/NSE provenance flags are not Boolean.");
        }
        checkpoint.provenance.burn_enabled = burn_enabled != 0;
        checkpoint.provenance.nse_enabled = nse_enabled != 0;
        file.getAttribute("eos_table_path").read(
            checkpoint.provenance.eos_table_path);
        file.getAttribute("eos_table_sha256").read(
            checkpoint.provenance.eos_table_sha256);

        Group blocks_group = file.getGroup("Blocks");
        blocks_group.getDataSet("level").read(checkpoint.levels);
        blocks_group.getDataSet("logical_x1").read(checkpoint.logical_x1);
        blocks_group.getDataSet("logical_x2").read(checkpoint.logical_x2);
        blocks_group.getDataSet("logical_x3").read(checkpoint.logical_x3);
        Group data = file.getGroup("Data");
        const size_t blocks = checkpoint.levels.size();
        const std::vector<size_t> field_dims = {blocks, checkpoint.cells_per_block};
        const auto read_field = [&](const std::string& name,
                                    const std::vector<size_t>& expected_dims,
                                    std::vector<double>& values) {
            DataSet dataset = data.getDataSet(name);
            const auto actual_dims = dataset.getDimensions();
            if (actual_dims != expected_dims)
                throw std::runtime_error("Checkpoint dataset '" + name + "' has incompatible dimensions.");
            size_t count = 1;
            for (const size_t extent : actual_dims) {
                if (extent == 0 ||
                    count > std::numeric_limits<size_t>::max() / extent) {
                    throw std::runtime_error(
                        "Checkpoint dataset '" + name + "' size overflows.");
                }
                count *= extent;
            }
            values.resize(count);
            dataset.read(values.data());
        };
        read_field("rho", field_dims, checkpoint.rho);
        read_field("mom_u", field_dims, checkpoint.mom_u);
        read_field("mom_v", field_dims, checkpoint.mom_v);
        read_field("mom_w", field_dims, checkpoint.mom_w);
        read_field("eng", field_dims, checkpoint.eng);
        read_field("enuc_rate", field_dims, checkpoint.enuc_rate);
        checkpoint.has_enuc_rate = true;
        checkpoint.has_mass_fractions = true;
        if (checkpoint.num_species > 0) {
            read_field("rhoX", {static_cast<size_t>(checkpoint.num_species),
                                blocks, checkpoint.cells_per_block}, checkpoint.rhoX);
            read_field("X", {static_cast<size_t>(checkpoint.num_species),
                             blocks, checkpoint.cells_per_block}, checkpoint.mass_fractions);
            Group species = file.getGroup("Species");
            species.getDataSet("name").read(
                checkpoint.provenance.species_names);
            species.getDataSet("A").read(checkpoint.provenance.species_A);
            species.getDataSet("Z").read(checkpoint.provenance.species_Z);
            species.getDataSet("gamma").read(
                checkpoint.provenance.species_gamma);
            species.getDataSet("Cv").read(
                checkpoint.provenance.species_Cv);
        }

        if (!has_consistent_checkpoint_payload(checkpoint)) {
            throw std::runtime_error("Checkpoint datasets have inconsistent dimensions.");
        }
        if (!has_canonical_checkpoint_rows(checkpoint))
            throw std::runtime_error("Checkpoint rows must have representable, strictly increasing Morton keys.");
        if (!has_consistent_checkpoint_composition(checkpoint)) {
            throw std::runtime_error(
                "Checkpoint native mass fractions are inconsistent with rhoX.");
        }
        if (!has_consistent_checkpoint_provenance(checkpoint)) {
            throw std::runtime_error(
                "Checkpoint scientific provenance is inconsistent.");
        }
        if (!has_valid_repair_ledger(checkpoint))
            throw std::runtime_error("Checkpoint repair ledger is invalid.");
        return checkpoint;
    } catch (const Exception& err) {
        throw std::runtime_error("Checkpoint read failed: " + std::string(err.what()));
    }
}

} // namespace io

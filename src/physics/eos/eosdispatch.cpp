/**
 * @file eosdispatch.cpp
 * @brief HDF5 rank inspection kept out of the templated EOS dispatcher.
 *
 * Workflow: inspect the declared source/rank, reject couplings that require
 * unavailable physical diagnostics, and fingerprint the source interpretation.
 */

#include "physics/eos/eosdispatch.h"
#include "physics/eos/sources/TabularSource.h"
#include "physics/eos/sources/TabularLoaderUtils.h"
#include "physics/eos/sources/TabularBaryonSource.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include <highfive/H5File.hpp>

namespace {
constexpr char completion_interpretation[] =
    ";completion=missing-components-free-energy;derivatives=shared-biquintic;"
    "electron-density=source-baryon-mass;validity=source-and-component-stencils;"
    "energy-reference=constant-grid-envelope";

int normalized_rank(const HighFive::File& file)
{
    if (file.exist("table_rank")) {
        int rank = 0;
        file.getDataSet("table_rank").read(rank);
        if (rank != 3 && rank != 4) {
            throw std::runtime_error(
                "Tabular EOS table_rank must be exactly 3 or 4");
        }
        const bool has_A = file.exist("n_A");
        const bool has_Z = file.exist("n_Z");
        const bool has_X = file.exist("n_X");
        const bool valid_3d = rank == 3 && has_X && !has_A && !has_Z;
        const bool valid_4d = rank == 4 && has_A && has_Z && !has_X;
        if (!valid_3d && !valid_4d) {
            throw std::runtime_error(
                "Tabular EOS table_rank disagrees with its composition axes");
        }
        return rank;
    }

    throw std::runtime_error("Normalized EOS requires explicit table_rank");
}
bool ascii_iequals_local(std::string_view left, std::string_view right) noexcept
{
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto lc = static_cast<unsigned char>(left[i]);
        const auto rc = static_cast<unsigned char>(right[i]);
        if (std::tolower(lc) != std::tolower(rc)) return false;
    }
    return true;
}

} // namespace

TabularSourceInfo inspect_tabular_source(const std::string& path)
{
    if (H5Fis_hdf5(path.c_str()) <= 0) {
        if (tabular_eos::source::is_baryon_ascii_table(path))
            return {3, TabularSourceFormat::BaryonAscii, true,
                std::string(tabular_eos::source::baryon_ascii16::interpretation)
                    + ";constraints=source-F-P-S" + completion_interpretation,
                {true,false,false},tabular_eos::source::baryon_ascii16::baryon_mass_g};
        throw std::runtime_error(
            "Unrecognized tabular EOS format: expected normalized HDF5, EOSDriver total HDF5 "
            "or a supported finite-temperature baryon-table schema");
    }
    const HighFive::File file(path, HighFive::File::ReadOnly);
    const bool normalized = file.exist("n_rho") || file.exist("table_rank")
        || file.exist("arch_eos_version");
    const bool eosdriver = file.exist("pointsrho") || file.exist("pointstemp")
        || file.exist("pointsye") || file.exist("logpress")
        || file.exist("logenergy");
    if (normalized && eosdriver)
        throw std::runtime_error("Ambiguous normalized/EOSDriver table schema");
    TabularComponents components;
    if (file.exist("eos_components")) {
        std::string declaration;
        file.getDataSet("eos_components").read(declaration);
        components={true,false,false};
        if (declaration=="total") components={true,true,true};
        else {
            std::set<std::string> tokens;
            std::istringstream input(declaration);
            std::string token;
            while (std::getline(input,token,',')) {
                if ((token!="baryons" && token!="electrons_positrons" && token!="photons")
                    || !tokens.insert(token).second)
                    throw std::runtime_error("Unknown or repeated eos_components entry: "+token);
            }
            if (!tokens.contains("baryons") || declaration.empty() || declaration.back()==',')
                throw std::runtime_error("eos_components must explicitly include baryons");
            components.electrons_positrons=tokens.contains("electrons_positrons");
            components.photons=tokens.contains("photons");
        }
    }
    if (eosdriver) {
        if (components.needs_completion())
            throw std::runtime_error("EOSDriver total-table schema cannot declare missing components");
        for (const char* name : {"pointsrho", "pointstemp", "pointsye",
                "logrho", "logtemp", "ye", "logpress", "logenergy",
                "energy_shift", "dedt", "dpdrhoe", "dpderho", "cs2"}) {
            if (!file.exist(name))
                throw std::runtime_error(
                    std::string("Incomplete EOSDriver total table: missing '")
                    + name + "'");
        }
        return {3, TabularSourceFormat::EosDriver, true,
            "eosdriver-total-v1;rho=cgs;T=MeV;Ye=charge-neutral;"
            "energy=source-shifted;fields=native-log-linear;"
            "axes=native;domain=valid-cells;thermal-acoustic=interpolant-first-law"};
    }
    tabular_eos::loader::validate_schema_version(file);
    if (!components.declared || !file.exist("nuclear_equilibrium"))
        throw std::runtime_error("Normalized EOS requires eos_components and nuclear_equilibrium");
    std::string model;
    tabular_eos::loader::read_required(file,"thermodynamic_model",model);
    if (model != "free_energy")
        throw std::runtime_error("Normalized direct EOS is retired; supply a strict free_energy potential");
    bool equilibrium=false;
    if (file.exist("nuclear_equilibrium")) {
        const auto data=file.getDataSet("nuclear_equilibrium");
        if (data.getElementCount()!=1 || H5Tget_class(data.getDataType().getId())!=H5T_INTEGER)
            throw std::runtime_error("nuclear_equilibrium requires one integer 0 or 1");
        int flag=0;
        data.read(flag);
        if (flag!=0 && flag!=1) throw std::runtime_error("nuclear_equilibrium must be 0 or 1");
        equilibrium=flag==1;
    }
    if (components.needs_completion()) {
        std::string model;
        if (file.exist("thermodynamic_model")) file.getDataSet("thermodynamic_model").read(model);
        if (model!="free_energy")
            throw std::runtime_error("Automatic component completion requires a free_energy potential; "
                "independent pressure/energy fields do not define a thermodynamic potential");
    }
    double baryon_mass=0.0;
    if (file.exist("baryon_mass_g")) {
        const auto data=file.getDataSet("baryon_mass_g");
        if (data.getElementCount()!=1) throw std::runtime_error("baryon_mass_g must be one scalar");
        data.read(baryon_mass);
        if (!(baryon_mass>0.0) || !std::isfinite(baryon_mass))
            throw std::runtime_error("baryon_mass_g must be finite and positive");
    }
    return {normalized_rank(file), TabularSourceFormat::Normalized, equilibrium,
        std::string("normalized-v2;declared-physics;constraints=F-with-optional-log-derivatives")
                + completion_interpretation, components,baryon_mass};
}

int inspect_eos_table_rank(const std::string& path)
{
    return inspect_tabular_source(path).rank;
}

std::optional<arch::dispatch::EosId> EOSDispatcher::configured_eos(const SimConfig& config)
{
    using arch::dispatch::EosId;
    const std::string_view requested = config.physics.eos_type;
    if (ascii_iequals_local(requested, "ideal")) return EosId::Ideal;
    if (ascii_iequals_local(requested, "helmholtz")) return EosId::Helmholtz;
    if (!ascii_iequals_local(requested, "tabular")) return std::nullopt;
    switch (inspect_eos_table_rank(table_path(config, "Tabular"))) {
    case 3: return EosId::Tabular3D;
    case 4: return EosId::Tabular4D;
    default: return std::nullopt;
    }
}

void EOSDispatcher::validate_coupling(const SimConfig& config,
    const TabularSourceInfo& source, bool requires_composition_gamma,
    bool requires_electron_chemical_potential)
{
    if (source.nuclear_equilibrium && config.physics.burn.use_burn)
        throw std::invalid_argument(
            "This EOS source already includes nuclear-equilibrium binding energy. "
            "Independent kinetic burning/NSE would double-count nuclear energy; "
            "use_burn must be false until a consistent coupled model is supplied.");
    // Total pressure/free energy does not determine an electron chemical
    // potential. The table view's unused eta placeholder must never feed
    // weak electron/positron captures required by the selected network policy.
    if (config.physics.burn.use_burn && requires_electron_chemical_potential)
        throw std::invalid_argument(
            "Tabular EOS does not provide the physical electron chemical-potential "
            "diagnostic eta required by the selected reaction network. "
            "Disable burning for this network or select an EOS with electron diagnostics.");
    if (requires_composition_gamma)
        throw std::invalid_argument(
            "Steger-Warming requires a composition-only gamma and is not compatible "
            "with this declared tabular EOS; select a general-EOS flux.");
    const auto& diffusion = config.physics.diffusion;
    if (diffusion.use_diffusion && diffusion.use_thermal_diffusion
        && !(diffusion.alpha_therm > 0.0))
        throw std::invalid_argument(
            "This tabular EOS does not supply the electron diagnostics required by "
            "automatic stellar conductivity. Declare a positive alpha_therm for a "
            "constant-diffusivity model or disable thermal diffusion.");
}

std::string tabular_source_fingerprint(const std::string& path,const std::string& helm_path)
{
    const std::string digest = arch::core::file_sha256(path);
    // Fingerprinting is also used before construction by restart diagnostics.
    // The loader, not a content-identity operation, rejects non-table bytes.
    if (H5Fis_hdf5(path.c_str()) <= 0
        && !tabular_eos::source::is_baryon_ascii_table(path)) return digest;
    const auto source = inspect_tabular_source(path);
    std::string identity=source.interpretation+"\n"+digest;
    if (!source.components.electrons_positrons)
        identity+="\nhelm-electrons="+arch::core::file_sha256(
            helm_path.empty() ? default_tabular_helm_path : helm_path);
    return arch::core::string_sha256(identity);
}

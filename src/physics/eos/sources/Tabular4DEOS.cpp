/**
 * @file Tabular4DEOS.cpp
 * @brief Validated 4D HDF5 EOS loader for (log10 rho, log10 T, Abar, Zbar).
 * Workflow:
 * 1. Read a verified tabular EOS data source.
 * 2. Load or complete interpolation inputs under EOS ownership.
 * 3. Return immutable thermodynamic data to tabular evaluation.
 */

#include "physics/eos/tabular/Tabular4DEOS.h"
#include "physics/eos/sources/TabularLoaderUtils.h"
#include "physics/eos/sources/TabularCompletion.h"

#include <algorithm>
#include <cmath>

Tabular4DEOS::Tabular4DEOS(const std::string& h5_filename,
                           const SpeciesManager* specs_ptr,const std::string& helm_path)
    : table_path(h5_filename)
{
    std::cout << "[Tabular4DEOS] Loading validated 4D HDF5 table: "
              << h5_filename << std::endl;
    HighFive::File file(h5_filename, HighFive::File::ReadOnly);
    const auto source=inspect_tabular_source(h5_filename);
    tabular_eos::loader::validate_schema_version(file);

    if (file.exist("table_rank")) {
        int rank = 0;
        file.getDataSet("table_rank").read(rank);
        if (rank != 4) {
            throw std::runtime_error(
                "Tabular4DEOS received a table whose table_rank is not 4");
        }
    }

    tabular_eos::loader::read_required(file, "n_rho", view.n_rho);
    tabular_eos::loader::read_required(file, "n_T", view.n_T);
    tabular_eos::loader::read_required(file, "n_A", view.n_A);
    tabular_eos::loader::read_required(file, "n_Z", view.n_Z);
    if (view.n_rho < 2 || view.n_T < 2 || view.n_A < 2 || view.n_Z < 2) {
        throw std::runtime_error(
            "A 4D tabular EOS requires at least two points on every axis");
    }

    tabular_eos::loader::read_required(file, "log_rho_min", view.log_rho_min);
    tabular_eos::loader::read_required(file, "log_rho_max", view.log_rho_max);
    tabular_eos::loader::read_required(file, "log_T_min", view.log_T_min);
    tabular_eos::loader::read_required(file, "log_T_max", view.log_T_max);
    tabular_eos::loader::read_required(file, "A_min", view.A_min);
    tabular_eos::loader::read_required(file, "A_max", view.A_max);
    tabular_eos::loader::read_required(file, "Z_min", view.Z_min);
    tabular_eos::loader::read_required(file, "Z_max", view.Z_max);
    tabular_eos::loader::validate_bounds(
        view.log_rho_min, view.log_rho_max, "log10_rho");
    tabular_eos::loader::validate_bounds(
        view.log_T_min, view.log_T_max, "log10_temperature");
    tabular_eos::loader::validate_bounds(view.A_min, view.A_max, "Abar");
    tabular_eos::loader::validate_bounds(view.Z_min, view.Z_max, "Zbar");

    view.dlog_rho =
        (view.log_rho_max - view.log_rho_min) / (view.n_rho - 1);
    view.dlog_T = (view.log_T_max - view.log_T_min) / (view.n_T - 1);
    view.dA = (view.A_max - view.A_min) / (view.n_A - 1);
    view.dZ = (view.Z_max - view.Z_min) / (view.n_Z - 1);
    tabular_eos::loader::warn_if_coarse_spacing(
        "Tabular4DEOS", view.dlog_rho, view.dlog_T);

    const int composition_count =
        tabular_eos::loader::checked_composition_product(view.n_A, view.n_Z);
    const std::vector<std::size_t> shape{
        static_cast<std::size_t>(view.n_rho),
        static_cast<std::size_t>(view.n_T),
        static_cast<std::size_t>(view.n_A),
        static_cast<std::size_t>(view.n_Z)
    };
    // inspect_tabular_source validated the sole normalized representation.
    {
        if (view.n_rho < 5 || view.n_T < 5) {
            throw std::runtime_error(
                "Free-energy tables require at least five rho and temperature points");
        }
        std::vector<double> free_energy =
            tabular_eos::loader::read_table_field(file, "free_energy", shape);
        std::vector<double> seed_rho,seed_temperature;
        if (file.exist("free_energy_dlnrho")) seed_rho=
            tabular_eos::loader::read_table_field(file,"free_energy_dlnrho",shape);
        if (file.exist("free_energy_dlnT")) seed_temperature=
            tabular_eos::loader::read_table_field(file,"free_energy_dlnT",shape);
        if (source.components.needs_completion()) {
            if (!specs_ptr || specs_ptr->count()==0)
                throw std::runtime_error("Component-completed EOS requires species metadata");
            const auto a=tabular_eos::uniform_axis(view.n_A,view.A_min,view.A_max);
            const auto z=tabular_eos::uniform_axis(view.n_Z,view.Z_min,view.Z_max);
            std::vector<double> ye(static_cast<std::size_t>(composition_count));
            for (int ia=0;ia<view.n_A;++ia) for (int iz=0;iz<view.n_Z;++iz)
                ye[static_cast<std::size_t>(ia)*static_cast<std::size_t>(view.n_Z)+static_cast<std::size_t>(iz)]=z[iz]/a[ia];
            tabular_eos::complete_free_energy(free_energy,h_table_valid,
                tabular_eos::uniform_axis(view.n_rho,view.log_rho_min,view.log_rho_max),
                tabular_eos::uniform_axis(view.n_T,view.log_T_min,view.log_T_max),
                ye,source.components,helm_path,source.baryon_mass_g,
                seed_rho.empty()?nullptr:&seed_rho,seed_temperature.empty()?nullptr:&seed_temperature);
        }
        h_free_energy_fields = tabular_eos::build_derivative_fields(
            free_energy, view.n_rho, view.n_T, composition_count,
            std::log(10.0) * view.dlog_rho,
            std::log(10.0) * view.dlog_T,seed_rho.empty()?nullptr:&seed_rho,
            seed_temperature.empty()?nullptr:&seed_temperature);
        {
            if (h_table_valid.empty()) h_table_valid.assign(free_energy.size(),1.0);
            h_table_valid=tabular_eos::free_energy_derivative_validity(
                h_table_valid,view.n_rho,view.n_T,composition_count);
            view.energy_reference_shift=tabular_eos::positive_energy_reference(
                h_free_energy_fields,h_table_valid);
            view.table_valid=h_table_valid.data();
        }
        for (int field = 0; field < tabular_eos::FieldCount; ++field) {
            view.free_energy_fields[field] =
                h_free_energy_fields[field].data();
        }
    }

    specs_owner = specs_ptr;
    view.specs = specs_ptr ? specs_ptr->get_host_view() : SpeciesHostView{};
    std::cout << "[Tabular4DEOS] Loaded "
              << "strict free-energy"
              << " table with automatic rank validation." << std::endl;
}

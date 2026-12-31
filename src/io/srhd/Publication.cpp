/** Pack the same native grid and formal producer metadata as the Newtonian writer. */
#include "io/srhd/Publication.h"

#include <algorithm>
#include <iomanip>
#include <map>
#include <sstream>
#include "amr/AMRControl.h"
#include "io/hdf5/HDF5Writer.h"
#include "io/plot/PlotFieldMetadata.h"
#include "io/plot/PlotGridMetadata.h"

namespace io::sr {

void plot(const SimConfig& cfg, const amr::AMRControl& mesh, const Frame& frame,
          const RunState& run, const PlotSourceIdentity& identity)
{
    const auto& blocks = mesh.tree->GetActiveBlocks();
    if (identity.hydro_model != "srhd" || !identity.formal || frame.level.size() != blocks.size()
        || frame.cells.size() != blocks.size()*amr::BLOCK_NX
        || frame.composition.size() != (identity.species_names.empty() ? 0 : frame.cells.size())
        || frame.primitives.size() != frame.cells.size() || frame.enuc.size() != frame.cells.size())
        throw std::invalid_argument("Incomplete SRHD Plotfile snapshot or producer identity.");
    PlotNativeGrid native;
    std::vector<double> x, y, z;
    std::vector<std::uint64_t> morton;
    std::map<std::string, std::vector<double>> fields;
    std::map<std::string, PlotFieldMetadata> metadata;
    for (int id : blocks) {
        const auto& b = mesh.pool->GetBlock(id);
        morton.push_back(b.morton_code);
        native.logical[0].push_back(b.logical_x1);
        native.logical[1].push_back(b.logical_x2);
        native.logical[2].push_back(b.logical_x3);
        for (int i = b.grid.Is(); i < b.grid.Ie(); ++i) {
            const auto p = b.grid.GetPhysicalCoords(i);
            x.push_back(p.x);
            y.push_back(p.y);
            z.push_back(p.z);
            append_plot_native_cell(native, b.grid, i, b.grid.Js(), b.grid.Ks());
        }
    }
    const auto& vars = cfg.io.vars;
    for (std::size_t i = 0; i < frame.cells.size(); ++i) {
        const auto u = frame.cells[i];
        const auto v = frame.primitives[i];
        fields["D"].push_back(u.D);
        fields["SX"].push_back(u.sx);
        fields["SY"].push_back(u.sy);
        fields["SZ"].push_back(u.sz);
        fields["TAU"].push_back(u.tau);
        fields["W"].push_back(v.W);
        if (cfg.physics.diffusion.use_diffusion) {
            fields["QHEAT"].push_back(arch::srhd::c*frame.heat.at(i));
            fields["KAPPA"].push_back(frame.conductivity.at(i));
        }
        if (vars.rho) fields["DENS"].push_back(v.rho);
        if (vars.p) fields["PRES"].push_back(v.pressure);
        if (vars.temp) fields["TEMP"].push_back(v.temperature);
        if (vars.eng) fields["ENER"].push_back(u.tau);
        if (vars.u) fields["VELX"].push_back(v.vx);
        if (vars.v) fields["VELY"].push_back(v.vy);
        if (vars.w) fields["VELZ"].push_back(v.vz);
        if (vars.enuc) fields["ENUC"].push_back(frame.enuc[i]);
    }
    if (!frame.composition.empty()) {
        if (identity.species_names.size()!=arch::srhd::Fractions::count)
            throw std::invalid_argument("Wrong species identity for SRHD Plotfile.");
        for (int k=0; k<arch::srhd::Fractions::count; ++k) {
            const auto& key = identity.species_names[k];
            if (!vars.species && !std::any_of(cfg.io.plot_species_names.begin(),
                    cfg.io.plot_species_names.end(),[&](const auto& name) {
                        return arch::dispatch::ascii_iequals(name,key);
                    })) continue;
            metadata.emplace(key,plot_species_metadata());
            auto& values = fields[key];
            for (const auto& x : frame.composition) values.push_back(x.x[k]);
        }
    }
    for (const auto& [key, values] : fields) {
        if (metadata.contains(key)) continue;
        auto info = plot_field_metadata(key, true);
        info.averaging = "derived-from-cell-averages";
        if (key == "D") info = {"g/cm^3", "scalar", "lab_baryon_mass_density", "", "cell-average"};
        if (key == "DENS") info.meaning = "proper_baryon_mass_density";
        if (key == "SX" || key == "SY" || key == "SZ")
            info = {"g/cm^2/s", "cartesian", "momentum_density_component", "", "cell-average"};
        if (key == "TAU" || key == "ENER")
            info = {"erg/cm^3", "scalar", "lab_energy_density_minus_D_c2", "", "cell-average"};
        if (key == "ENUC")
            info = {"erg/g/s", "scalar", "binding_release_per_baryon_mass_lab_time", "", "cell-average"};
        if (key == "W") info = {"1", "scalar", "lorentz_factor", "", "derived-from-cell-averages"};
        if (key == "QHEAT")
            info = {"erg/cm^2/s","cartesian","proper_longitudinal_heat_flux","","cell-average"};
        if (key == "KAPPA")
            info = {"erg/cm/s/K","scalar","proper_thermal_conductivity","","derived-from-cell-averages"};
        metadata.emplace(key, std::move(info));
    }
    std::ostringstream name;
    name << cfg.io.out_dir << "/" << cfg.io.base_name << "_" << cfg.numerics.solver_name
         << "_plt_" << std::setfill('0') << std::setw(4) << run.plt_idx << ".h5";
    write_hdf5_plt_impl(name.str(), run.time, 1, "cartesian", {blocks.size(), amr::BLOCK_NX},
                        x, y, z, frame.level, morton, fields, &native, &identity, &metadata, run.plt_idx);
}

} // namespace io::sr

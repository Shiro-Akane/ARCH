/**
 * @file Checkpoint.cpp
 * @brief SRHD checkpoint v8. Read identity and bounded shapes before any
 * live mesh is constructed. Newtonian v7 retains its separate reader.
 */
#include "io/srhd/Publication.h"

#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <highfive/H5File.hpp>
#include "amr/topology/AmrTree.h"
#include "core/config/ConfigurationRecord.h"
#include "core/files/FileFingerprint.h"
#include "io/hdf5/AtomicFile.h"

namespace io::sr {
namespace {

using HighFive::File;
using arch::srhd::SrConserved;
constexpr int version = 8;
constexpr char layout[] = "srhd-flat-1d-D-Sxyz-tau-X-ENUC-f64-v1";
constexpr char stellar_layout[] = "srhd-1d-D-Sxyz-tau-ENUC-X-species-major-f64-aprox13-v1";
constexpr char heat_unit[] = "proper-longitudinal-flux-over-c-erg-per-cm3";
std::string layout_id(bool burn, bool heat)
{
    return std::string(burn ? stellar_layout : layout)+(heat ? "+Q-v1" : "");
}
constexpr char mass_reference[] = "timmes-baryon-helm-net-electrons-binding-v1";
constexpr char energy[] = "total-minus-D-c2";
constexpr std::pair<const char*, double SrConserved::*> components[] = {
    {"D", &SrConserved::D}, {"SX", &SrConserved::sx}, {"SY", &SrConserved::sy},
    {"SZ", &SrConserved::sz}, {"TAU", &SrConserved::tau}
};

// Stopping time, publication destination and requested backend may change.
// The equation, case source, private parameters, numerical, material and
// refinement controls are all part of the trajectory.
std::string trajectory(const PlotSourceIdentity& identity)
{
    const auto fields = arch::config::decode_identity_record(identity.effective_config_record);
    arch::config::require_configuration_identity_coverage(fields);
    std::string signature = identity.eos_identity_sha256;
    for (const auto& [key, entry] : fields) {
        if (key.starts_with("io.") || key.starts_with("execution.") || key == "backend"
            || key.starts_with("auxiliary.log_dir")) continue;
        signature.append(std::to_string(key.size()) + ":" + key);
        signature.push_back(entry.first);
        signature.append(std::to_string(entry.second.size()) + ":" + entry.second);
    }
    return arch::core::string_sha256(signature);
}

void check_run(const RunState& run)
{
    const auto valid_index = [](int n) { return n >= 0 && n < std::numeric_limits<int>::max(); };
    if (!valid_index(run.step) || !valid_index(run.plt_idx) || !valid_index(run.chk_idx)
        || !std::isfinite(run.time) || run.time < 0 || !std::isfinite(run.dt_old)
        || (run.step == 0 ? run.time != 0 || run.dt_old != 0 : !(run.time > 0 && run.dt_old > 0)))
        throw std::runtime_error("Invalid SRHD checkpoint time, step or output counter.");
    // Step zero publishes plot 0 and checkpoint 0. The next plot is already
    // counted, but the stored checkpoint index refers to this file. Both
    // schedules can fire at most once per accepted step.
    if (run.plt_idx == 0 || run.plt_idx - 1 > run.step || run.chk_idx > run.step)
        throw std::runtime_error("SRHD output counter is inconsistent with the accepted step count. "
                                 "Use a complete checkpoint from this run.");
}

template<class T>
T scalar(File& file, const std::string& name)
{
    auto attr = file.getAttribute(name);
    if (attr.getSpace().getElementCount() != 1)
        throw std::runtime_error("Invalid SRHD scalar attribute " + name);
    if constexpr (!std::is_same_v<T, std::string>) {
        if (attr.getDataType() != HighFive::create_datatype<T>())
            throw std::runtime_error("Wrong SRHD attribute precision for " + name);
    }
    T value{};
    attr.read(value);
    return value;
}

template<class T>
std::vector<T> field(File& file, const std::string& name, std::size_t extent)
{
    if (!file.exist(name)) throw std::runtime_error("Missing SRHD checkpoint field " + name);
    auto ds = file.getDataSet(name);
    if (ds.getDimensions() != std::vector<std::size_t>{extent}
        || ds.getDataType() != HighFive::create_datatype<T>())
        throw std::runtime_error("Wrong SRHD field length or precision for " + name);
    std::vector<T> values;
    ds.read(values);
    return values;
}
} // namespace

void checkpoint(const SimConfig& cfg, const Frame& frame,
                const RunState& run, const PlotSourceIdentity& identity)
{
    check_run(run);
    const bool burn = cfg.physics.burn.use_burn;
    const bool heat = cfg.physics.diffusion.use_diffusion;
    constexpr int species = arch::srhd::Fractions::count;
    if (frame.heat.size()!=(heat ? frame.cells.size() : 0))
        throw std::invalid_argument("SRHD checkpoint heat extent is inconsistent with the active closure.");
    if (identity.species_names.size() != (burn ? species : 0)
        || frame.composition.size() != (burn ? frame.cells.size() : 0)
        || (burn && (!(run.dt_burn>0) || !std::isfinite(run.dt_burn))))
        throw std::invalid_argument("Invalid SRHD burning checkpoint state.");
    if (identity.hydro_model != "srhd" || !identity.formal || frame.level.empty()
        || frame.logical.size() != frame.level.size()
        || frame.cells.size() != frame.level.size()*amr::BLOCK_NX
        || frame.enuc.size() != frame.cells.size())
        throw std::invalid_argument("Incomplete SRHD checkpoint state or provenance.");
    std::ostringstream name;
    name << cfg.io.out_dir << '/' << cfg.io.base_name << "_chk_"
         << std::setw(4) << std::setfill('0') << run.chk_idx << ".h5";
    write_atomic_hdf5(name.str(), "SRHD checkpoint", [&](File& f) {
        f.createAttribute("checkpoint_version", version);
        f.createAttribute("hydro_model", std::string("srhd"));
        f.createAttribute("layout", layout_id(burn,heat));
        f.createAttribute("energy_reference", std::string(energy));
        f.createAttribute("unit_system", std::string("cgs"));
        f.createAttribute("trajectory_sha256", trajectory(identity));
        f.createAttribute("eos_identity_sha256", identity.eos_identity_sha256);
        f.createAttribute("blocks", static_cast<int>(frame.level.size()));
        f.createAttribute("time", run.time);
        f.createAttribute("step", run.step);
        f.createAttribute("dt_old", run.dt_old);
        f.createAttribute("next_plot", run.plt_idx);
        f.createAttribute("checkpoint_index", run.chk_idx);
        f.createDataSet("level", frame.level);
        f.createDataSet("logical_x1", frame.logical);
        std::vector<double> values(frame.cells.size());
        for (auto [key, member] : components) {
            for (std::size_t i = 0; i < values.size(); ++i) values[i] = frame.cells[i].*member;
            f.createDataSet(key, values);
        }
        f.createDataSet("ENUC", frame.enuc);
        if (heat) {
            f.createAttribute("heat_unit",std::string(heat_unit));
            f.createDataSet("Q",frame.heat);
        }
        if (burn) {
            f.createAttribute("species_count",species);
            f.createAttribute("mass_reference",std::string(mass_reference));
            f.createAttribute("dt_burn",run.dt_burn);
            std::vector<double> x(frame.cells.size()*species);
            for (std::size_t i=0; i<frame.cells.size(); ++i) {
                if (!frame.composition[i].valid())
                    throw std::invalid_argument("Invalid SRHD checkpoint mass fractions.");
                for (int k=0; k<species; ++k) x[k*frame.cells.size()+i] = frame.composition[i].x[k];
            }
            f.createDataSet("X",x);
        }
    });
}

Resume read(const SimConfig& cfg, const PlotSourceIdentity& identity)
{
    File f(cfg.io.restart_file, File::ReadOnly);
    const bool burn = cfg.physics.burn.use_burn;
    const bool heat = cfg.physics.diffusion.use_diffusion;
    constexpr int species = arch::srhd::Fractions::count;
    if (scalar<int>(f, "checkpoint_version") != version || identity.hydro_model != "srhd"
        || scalar<std::string>(f, "hydro_model") != "srhd"
        || scalar<std::string>(f, "layout") != layout_id(burn,heat)
        || scalar<std::string>(f, "energy_reference") != energy
        || scalar<std::string>(f, "unit_system") != "cgs")
        throw std::runtime_error("Expected an SRHD v8 checkpoint with the same layout and CGS energy convention. "
                                 "A Newtonian run cannot be resumed as SRHD.");
    if (scalar<std::string>(f, "trajectory_sha256") != trajectory(identity)
        || scalar<std::string>(f, "eos_identity_sha256") != identity.eos_identity_sha256)
        throw std::runtime_error("SRHD checkpoint does not match the case, grid, EOS or evolution controls.");
    const int blocks = scalar<int>(f, "blocks");
    const int capacity = cfg.grid.amr_max_blocks > 0 ? cfg.grid.amr_max_blocks : 10000;
    if (blocks < 1 || blocks > capacity)
        throw std::runtime_error("SRHD checkpoint exceeds the configured block capacity.");
    Resume out;
    auto& run = out.run;
    run.step = scalar<int>(f, "step");
    run.time = scalar<double>(f, "time");
    run.dt_old = scalar<double>(f, "dt_old");
    run.plt_idx = scalar<int>(f, "next_plot");
    run.chk_idx = scalar<int>(f, "checkpoint_index");
    check_run(run);
    if (burn) {
        if (scalar<int>(f,"species_count")!=species || identity.species_names.size()!=species
            || scalar<std::string>(f,"mass_reference")!=mass_reference)
            throw std::invalid_argument("SRHD restart species or mass_reference mismatch.");
        run.dt_burn = scalar<double>(f,"dt_burn");
        if (!(run.dt_burn>0) || !std::isfinite(run.dt_burn))
            throw std::invalid_argument("Invalid SRHD restart dt_burn.");
    } else if (f.exist("X") || f.hasAttribute("species_count")
               || f.hasAttribute("mass_reference") || f.hasAttribute("dt_burn"))
        throw std::invalid_argument("Unexpected reaction state in an ideal SRHD checkpoint.");
    run.has_timestep_state = true;
    if (cfg.io.tmax < run.time || (cfg.io.max_steps >= 0 && cfg.io.max_steps < run.step))
        throw std::runtime_error("The requested endpoint precedes the SRHD checkpoint.");
    auto& frame = out.frame;
    frame.level = field<int>(f, "level", blocks);
    frame.logical = field<std::uint32_t>(f, "logical_x1", blocks);
    const std::vector<std::uint32_t> zero(blocks);
    amr::AmrTree::ValidateLeafTopology(cfg, frame.level, frame.logical, zero, zero);
    const auto count = std::size_t(blocks)*amr::BLOCK_NX;
    frame.cells.resize(count);
    for (auto [key, member] : components) {
        const auto values = field<double>(f, key, count);
        for (std::size_t i = 0; i < count; ++i) frame.cells[i].*member = values[i];
    }
    frame.enuc = field<double>(f, "ENUC", count);
    for (double rate : frame.enuc) {
        if (!std::isfinite(rate)) throw std::invalid_argument("Invalid SRHD restart ENUC.");
        if (!burn && rate != 0)
            throw std::invalid_argument("SRHD restart ENUC must be zero when burning is disabled. "
                                        "Check the checkpoint and its reaction settings.");
    }
    if (heat) {
        if (!f.hasAttribute("heat_unit") || scalar<std::string>(f,"heat_unit")!=heat_unit)
            throw std::invalid_argument("SRHD restart is missing the proper heat flux unit.");
        frame.heat = field<double>(f,"Q",count);
        for (double value : frame.heat)
            if (!std::isfinite(value)) throw std::invalid_argument("Invalid SRHD restart heat flux Q.");
    } else if (f.exist("Q") || f.hasAttribute("heat_unit"))
        throw std::invalid_argument("Unexpected heat flux in an adiabatic SRHD checkpoint.");
    if (burn) {
        const auto x = field<double>(f,"X",species*count);
        frame.composition.resize(count);
        for (std::size_t i=0; i<count; ++i) {
            for (int k=0; k<species; ++k) frame.composition[i].x[k] = x[k*count+i];
            if (!frame.composition[i].valid())
                throw std::invalid_argument("Invalid SRHD restart mass fractions.");
        }
    }
    return out;
}

} // namespace io::sr

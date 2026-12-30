/**
 * @file PresentationMetadata.cpp
 * @brief Combine stored parameter metadata with solver and geometry capabilities.
 *
 * Workflow:
 * 1. Accept a bounded, verified request at the read-only API boundary.
 * 2. Combine stored parameter metadata with solver and geometry capabilities.
 * 3. Return typed evidence or an explicit error; do not start the simulation Driver.
 */

#include <algorithm>

#include "api/Configuration.h"

#include "core/config/RefinementSelection.h"
#include "data/FieldUnits.h"
#include "driver/dispatch/PolicyDescriptor.h"
#include "grid/Grid.h"
#include "numerics/curvilinear/GridMetrics.h"

namespace arch::api {
using detail::Json;
std::string UnitSystem(const SimConfig& config) {
    (void)config;
    return "cgs"; // All Core inputs and outputs use CGS, including IdealGas.
}

std::string FieldUnit(const std::string& key, const std::string& system) {
    if (system == "unknown") return {};
    if (system != "cgs") return {};
    return std::string(arch::fields::cgs_unit(key));
}
std::string AxisUnit(const std::string& label, const std::string& system) {
    if (label == "phi" || label == "phi_cy" || label == "theta") return "rad";
    if (system == "cgs") return "cm";
    return {};
}
/** Describe active logical axes and physical coordinate units. */
Json CoordinateMetadata(const GridConfig& g, const std::string& system) {
    Grid grid;
    grid.geometry = g.geometry;
    grid.dim = g.dim;
    const bool known_geometry = dispatch::parse_geometry(g.geometry).ok;
    // Canonicalize only the local, parser-known geometry for Grid/chart queries.
    // Keep the original input in the response; unknown inspection stays unknown.
    if (known_geometry)
        std::transform(grid.geometry.begin(),grid.geometry.end(),grid.geometry.begin(),
            dispatch::ascii_lower);
    const auto names = grid.GetAxisNames();
    const int blocks[] = {g.nblockx1, g.nblockx2, g.nblockx3};
    auto axes = Json::array();
    for (int i = 0; i < 3; ++i) {
        const std::string raw = "x" + std::to_string(i+1);
        const bool active = i < g.dim;
        const auto label = active && known_geometry ? names.at(i) : raw;
        const bool angular = label == "theta" || label == "phi" || label == "phi_cy";
        const auto unit = active && known_geometry ? AxisUnit(label, system) : std::string();
        const auto display = label.ends_with("_cy") ? label.substr(0, label.size()-3) : label;
        axes.push(Json::object({{"key", raw}, {"displayName", display}, {"nativeName", label}, {"active", active},
            {"kind", !active ? "inactive" : !known_geometry ? "unknown" : angular ? "angle" : "length"},
            {"unit", unit.empty() ? Json() : Json(unit)},
            {"blocksKey", "nblock" + raw}, {"blocks", blocks[i]},
            {"minKey", raw+"_min"}, {"maxKey", raw+"_max"},
            {"lowerBoundaryKey", raw+"l_boundary_type"},
            {"upperBoundaryKey", raw+"r_boundary_type"}}));
    }
    return Json::object({{"geometry", g.geometry}, {"dimension", g.dim},
        {"axes", axes}, {"chart", grid.geometry == "cylindrical" && g.dim == 2 ? "cylindrical-rz-pwc" : "existing"},
        {"geometrySemanticsRevision", 1}, {"activation", "positive-block-count"}, {"disabledBlockCount", 0},
        {"thirdAxisRequiresSecond", true}, {"unitSystem", system}});
}
/** Summarize requested AMR routes; no runtime probe or EOS qualification occurs here. */
Json RefinementMetadata(const AmrConfig& a, int dimension, bool burn_enabled, bool self_gravity, bool jeans_backend, std::string_view geometry, bool three_velocities) {
    struct Item { const char* name; bool selected; const char* unavailable; };
    const Item items[] = {{"DENS", a.refine_on_rho, ""}, {"PRES", a.refine_on_p, ""},
        {"TEMP", a.refine_on_temp, ""}, {"VELX", a.refine_on_velx, ""},
        {"VELY", a.refine_on_vely, !three_velocities && dimension < 2 ? "requires at least 2D" : ""},
        {"VELZ", a.refine_on_velz, !three_velocities && dimension < 3 && !(dimension == 2 && dispatch::ascii_iequals(geometry,"cylindrical")) ? "requires a third physical velocity component" : ""},
        {"ENER", a.refine_on_eng, ""}, {"VORT", a.refine_on_vorticity, ""},
        {"DIVV", a.refine_on_div_v, ""}, {"ENTR", a.refine_on_entropy, ""},
        {"ENUC", a.refine_on_enuc, !burn_enabled ? "requires reactions" : ""},
        {"JENS", a.refine_on_jeans, self_gravity && jeans_backend ? "" : config::JeansBackendRequirement},
        {"SPECIES", a.refine_all_species, ""}};
    auto choices = Json::array();
    for (const auto& item : items)
        choices.push(Json::object({{"value", item.name}, {"selected", item.selected},
            {"available", *item.unavailable == 0}, {"reason", *item.unavailable ? Json(item.unavailable) : Json()}}));
    auto names = Json::array();
    for (const auto& name : a.refine_species_names) names.push(name);
    return Json::object({{"choices", choices}, {"namedSpecies", names},
        {"speciesResolution", "requires case Setup"}, {"separator", ","}, {"alternativeSeparator", "+"}});
}
Json RefinementMetadata(const SimConfig& c) {
    return RefinementMetadata(c.amr, c.grid.dim, c.physics.burn.use_burn,
        c.physics.gravity.type=="self",
        config::SupportsJeansBackend(c.execution.compute_backend,c.grid.geometry),c.grid.geometry,
        c.physics.hydro_model == dispatch::HydroModelId::Srhd);
}
/** Expose the applicable diffusion controls and their state. */
Json DiffusionMetadata(const std::string& eos_type, bool enabled) {
    const bool helm = dispatch::ascii_iequals(eos_type, "helmholtz");
    const bool ideal = dispatch::ascii_iequals(eos_type, "ideal");
    auto channels = Json::array();
    const char* toggles[] = {"use_thermal_diff", "use_viscous_diff", "use_species_diff"};
    const char* coefficients[] = {"alpha_therm", "nu_visc", "D_spec"};
    for (int i = 0; i < 3; ++i)
        channels.push(Json::object({{"toggleKey", toggles[i]}, {"coefficientKey", coefficients[i]},
            {"unit", "cm^2/s"}, {"constantInputAllowed", !helm},
            {"stellarModelSuppliesCoefficient", i == 0}}));
    return Json::object({{"version", "1"}, {"enabled", enabled},
        {"modeEditable", false}, {"source", ideal ? "constant" : "state-dependent"},
        {"sourceScope", "configuration; EOS state not evaluated"},
        {"possibleSources", ideal ? Json::array({"constant"}) : Json::array({"constant", "stellar-conductivity"})},
        {"selectionRule", "species_count > 0 and EOS electron density > 0 selects stellar transport; positive viscosity/thermal overrides then fail"},
        {"forbiddenExplicitKeys", helm && enabled ? Json::array({"alpha_therm", "nu_visc", "D_spec"}) : Json::array()},
        {"channels", channels}, {"conflictResolution", "explicit reversible removal from working text; hiding fields is insufficient"}});
}
Json DiffusionMetadata(const SimConfig& c) {
    return DiffusionMetadata(c.physics.eos_type, c.physics.diffusion.use_diffusion);
}
} // namespace arch::api

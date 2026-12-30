/**
 * @file ParameterPresentation.h
 * @brief Map typed parameters to human-readable units and display descriptions.
 *
 * Workflow:
 * 1. Accept a bounded, verified request at the read-only API boundary.
 * 2. Map typed parameters to human-readable units and display descriptions.
 * 3. Return typed evidence or an explicit error; do not start the simulation Driver.
 */

#pragma once

#include <map>

#include "api/protocol/Json.h"
#include "core/config/StandardParameters.h"

namespace arch::api {
// Presentation strings only. Defaults, parsing and numerical rules stay in Core.
/** Map a Core parameter to UI-facing text without changing its parser default. */
inline detail::Json ParameterPresentation(const config::ParameterDefinition& definition) {
    static const std::map<std::string, std::pair<const char*, const char*>> text{
        {"geometry", {"Coordinate system", "Coordinate system used to interpret the three logical axes."}},
        {"max_blocks", {"Block pool capacity", "Positive capacity of the simulation block pool; insufficient capacity rejects refinement."}},
        {"hydro_model", {"Hydrodynamic model", "Select the fluid equations. Existing inputs default to Newtonian hydrodynamics. SRHD requires a build with ARCH_HYDRO_MODELS=SRHD or BOTH. Check the selected case and physics with --check-run."}},
        {"solver", {"Flux solver", "Numerical flux used to advance the fluid state."}},
        {"dt_init", {"Initial burning step", "Initial macro-step cap when burning is enabled, in seconds."}},
        {"dt_min", {"Minimum time step", "Abort below this positive macro-step size, in seconds."}},
        {"tstep_change_factor", {"Time-step growth", "Maximum growth factor between consecutive macro steps."}},
        {"cfl", {"CFL factor", "Safety factor for the fluid time step."}},
        {"limiter", {"Slope limiter", "Limits reconstructed slopes near sharp changes."}},
        {"reconstruct", {"Reconstruction", "Reconstructs the state at cell faces."}},
        {"time_integrator", {"Time integrator", "Time stepping method for fluid evolution."}},
        {"EntropyFix", {"Entropy correction", "Enables the solver entropy correction where supported."}},
        {"EntropyFixCoefficient", {"Entropy correction strength", "Strength of the correction when EntropyFix is enabled."}},
        {"sml_rho", {"Density floor", "Minimum permitted density used by numerical state repairs."}},
        {"min_eint", {"Internal energy floor", "Lower bound on specific internal energy."}},
        {"max_eint", {"Internal energy ceiling", "Upper bound on specific internal energy."}},
        {"compute_backend", {"Compute backend", "Requested backend for simulation. Initial previews always use CPU."}},
        {"cuda_device", {"CUDA device", "Device index for a CUDA simulation; configuration inspection does not probe devices."}},
        {"eos_type", {"Equation of state", "Converts between density, pressure, temperature and internal energy."}},
        {"eos_table_path", {"Main EOS table", "Main table used by Helmholtz or Tabular. Relative paths use the worker working directory."}},
        {"eos_coulomb_mult", {"Coulomb correction fraction", "Helm ion Coulomb free-energy contribution and all its derivatives: 1 retains the full correction, 0 disables it. Does not disable electron/positron thermodynamics."}},
        {"hll_wave_speed", {"HLL-family wave speeds", "roe retains the Roe-Glaister acoustic estimate; davis uses endpoint acoustic bounds. Cell means and the conservative flux limiter always use the physical EOS."}},
        {"dt_max", {"Maximum physical timestep", "Optional macro-step cap in seconds, before output alignment. -1 disables the cap; otherwise it must be at least dt_min."}},
        {"eos_helm_table_path", {"Supplementary EOS table", "Optional electron and positron table for Tabular tables that need this component. This is not an alias of the main table."}},
        {"gamma", {"Heat capacity ratio", "Global ideal-gas gamma; a case can supply species-specific values."}},
        {"use_burn", {"Enable reactions", "Enables reaction evolution; case composition setup can still need the selected network when disabled."}},
        {"network_name", {"Reaction network", "Registered network used for species and reaction data."}},
        {"nuclearTempMin", {"Reaction temperature threshold", "Minimum temperature at which reaction evolution is attempted."}},
        {"nuclearDensMin", {"Reaction density threshold", "Minimum density at which reaction evolution is attempted."}},
        {"smallt", {"Temperature floor", "Temperature floor used by the reaction solver."}},
        {"smallx", {"Abundance floor", "Small abundance cutoff used by the reaction solver."}},
        {"enucDtFactor", {"Energy time step factor", "Controls the reaction energy based time step restriction."}},
        {"burn_macro_rollback", {"Macro-step burn rollback", "Rolls back and retries the split macro step with a shrunken dt when accepted burn energy release exceeds enucDtFactor."}},
        {"use_shock_burn_limiter", {"Shock-interior burn limiter", "Suppresses nuclear reaction evolution inside compressive numerical shock transition zones."}},
        {"use_nse", {"Equilibrium mode", "Enables, disables or automatically selects the nuclear equilibrium shortcut."}},
        {"nseTempThreshold", {"Equilibrium temperature threshold", "Temperature threshold for the equilibrium shortcut."}},
        {"nseDensThreshold", {"Equilibrium density threshold", "Density threshold for the equilibrium shortcut."}},
        {"ode_solver", {"Reaction integrator", "ODE integration method for reactions."}},
        {"linear_solver", {"Linear solver", "Linear system solver used by implicit reaction integration."}},
        {"ode_rtol", {"Relative tolerance", "Relative component error tolerance for reaction integration."}},
        {"ode_atol", {"Absolute tolerance", "Absolute component error tolerance for the mixed temperature and abundance state; there is no single scalar unit."}},
        {"ode_max_newton_iter", {"Maximum Newton iterations", "Iteration limit for an implicit reaction substep."}},
        {"ode_max_substeps", {"Maximum reaction substeps", "Maximum substeps allowed in one reaction advance."}},
        {"ode_dt_safe_fac", {"Reaction step safety factor", "Safety factor used when choosing the next reaction substep."}},
        {"ode_dt_fac_max", {"Maximum step growth", "Upper multiplier for reaction substep adaptation."}},
        {"ode_dt_fac_min", {"Minimum step shrink factor", "Lower multiplier for reaction substep adaptation."}},
        {"ode_initial_dt_frac", {"Initial substep fraction", "Fraction of the requested reaction interval used for the first substep."}},
        {"use_diffusion", {"Enable diffusion", "Enables diffusion evolution and reveals diffusion settings."}},
        {"diff_integrator", {"Diffusion integrator", "Newtonian diffusion method. SRHD thermal transport with sr_heat_relaxation_time uses the coupled RK2 heat law."}},
        {"sr_heat_relaxation_time", {"SRHD heat relaxation time (s)", "Required for SRHD heat conduction. Supply a positive proper relaxation time in seconds. SRHD evolves the heat flux with RK2. Newtonian runs retain their RKL settings."}},
        {"diff_cfl", {"Diffusion CFL factor", "Safety factor used by diffusion time step estimates."}},
        {"diff_max_stages", {"Maximum diffusion stages", "Stage limit for diffusion integration."}},
        {"use_thermal_diff", {"Thermal diffusion", "Enables heat transport. Constant thermal diffusivity is entered only on the constant coefficient path."}},
        {"use_viscous_diff", {"Viscous diffusion", "Enables momentum diffusion. The stellar model currently supplies no viscosity."}},
        {"use_species_diff", {"Species diffusion", "Enables composition diffusion. The stellar model currently supplies no species diffusivity."}},
        {"nu_visc", {"Kinematic viscosity", "Constant kinematic viscosity on the constant coefficient path."}},
        {"alpha_therm", {"Thermal diffusivity", "Constant thermal diffusivity, not thermal conductivity."}},
        {"D_spec", {"Species diffusivity", "Constant composition diffusivity on the constant coefficient path."}},
        {"gravity_type", {"Gravity model", "Selects disabled, external, or Cartesian self gravity. Periodic domains support 1D-3D; isolated finite-mass domains require 3D."}},
        {"gravity_boundary", {"Gravity boundary", "Periodic gravity removes volume-mean density; isolated 3D gravity uses the finite-domain mass distribution."}},
        {"gravity_rtol", {"Gravity relative tolerance", "Relative volume RMS residual target."}},
        {"gravity_atol", {"Gravity absolute tolerance", "Absolute Poisson RHS residual in s^-2; zero uses relative accuracy."}},
        {"gravity_max_cycles", {"Gravity iteration limit", "Maximum outer composite MG/Krylov iterations; failure stops evolution."}},
        {"lrefinemin", {"Minimum refinement level", "Prevents coarsening below this level; it does not force uniform initial refinement."}},
        {"lrefinemax", {"Maximum refinement level", "Highest allowed refinement level; each active direction is halved per level."}},
        {"regrid_interval", {"Regrid interval", "Number of simulation steps between regrids. Must be positive; it is not an initial preview iteration count."}},
        {"refine_var", {"Refinement fields", "Fields used by the refinement indicators, separated by commas or plus signs; species names are resolved after Setup."}},
        {"jeans_cells", {"Jeans resolution target", "Minimum cells per Jeans length; required only when refine_var requests JENS. No implicit default."}},
        {"refine_threshold", {"Refinement threshold", "Refines blocks when their indicator exceeds this threshold."}},
        {"derefine_threshold", {"Coarsening threshold", "Coarsens eligible block families when their indicators fall below this threshold."}},
        {"tmax", {"End time", "Requested simulation end time."}},
        {"max_steps", {"Step limit", "Stops after this many steps when non-negative; -1 disables this limit."}},
        {"out_dir", {"Output directory", "Directory for simulation output. Preview does not create it."}},
        {"base_name", {"Output base name", "Prefix for simulation output files."}},
        {"plt_dt", {"Plot time interval", "Writes plot output at this positive time interval; -1 disables this trigger."}},
        {"plt_dstep", {"Plot step interval", "Writes plot output every this many steps when positive; -1 disables this trigger."}},
        {"chk_dt", {"Checkpoint time interval", "Writes recovery checkpoints at this positive time interval; -1 disables this trigger."}},
        {"chk_dstep", {"Checkpoint step interval", "Writes recovery checkpoints every this many steps when positive; -1 disables this trigger."}},
        {"restart", {"Resume from checkpoint", "Loads a saved simulation state instead of creating initial conditions."}},
        {"restart_file", {"Checkpoint file", "Input checkpoint used when restart is enabled."}},
        {"plt_variables", {"Plot fields", "Selects the fields written to plot output; ALL selects the default complete set."}},
        {"nblockx1", {"Axis 1 blocks", "Root block count. Axis 1 must be positive; axes 2 and 3 use zero to disable the axis. Any positive integer enables it."}},
        {"x1_min", {"Axis 1 minimum", "Physical domain bound for this logical axis. Angular coordinates use radians; lengths use cm."}},
        {"x1_max", {"Axis 1 maximum", "Physical domain bound for this logical axis. Angular coordinates use radians; lengths use cm."}},
        {"x1l_boundary_type", {"Axis 1 lower boundary", "Boundary behavior at the lower end of this active axis."}},
        {"x1r_boundary_type", {"Axis 1 upper boundary", "Boundary behavior at the upper end of this active axis."}},
        {"nblockx2", {"Axis 2 blocks", "Root block count. Axis 1 must be positive; axes 2 and 3 use zero to disable the axis. Any positive integer enables it."}},
        {"x2_min", {"Axis 2 minimum", "Physical domain bound for this logical axis. Angular coordinates use radians; lengths use cm."}},
        {"x2_max", {"Axis 2 maximum", "Physical domain bound for this logical axis. Angular coordinates use radians; lengths use cm."}},
        {"x2l_boundary_type", {"Axis 2 lower boundary", "Boundary behavior at the lower end of this active axis."}},
        {"x2r_boundary_type", {"Axis 2 upper boundary", "Boundary behavior at the upper end of this active axis."}},
        {"nblockx3", {"Axis 3 blocks", "Root block count. Axis 1 must be positive; axes 2 and 3 use zero to disable the axis. Any positive integer enables it."}},
        {"x3_min", {"Axis 3 minimum", "Physical domain bound for this logical axis. Angular coordinates use radians; lengths use cm."}},
        {"x3_max", {"Axis 3 maximum", "Physical domain bound for this logical axis. Angular coordinates use radians; lengths use cm."}},
        {"x3l_boundary_type", {"Axis 3 lower boundary", "Boundary behavior at the lower end of this active axis."}},
        {"x3r_boundary_type", {"Axis 3 upper boundary", "Boundary behavior at the upper end of this active axis."}},
        {"gravity_g_x", {"External acceleration: first component", "Constant acceleration in the first native orthonormal momentum slot: Cartesian x or cylindrical radial r."}},
        {"gravity_g_y", {"External acceleration: second component", "Constant acceleration in the second native orthonormal momentum slot: Cartesian y or cylindrical axial z."}},
        {"gravity_g_z", {"External acceleration: third component", "Constant acceleration in the third native orthonormal momentum slot: Cartesian z or cylindrical azimuthal phi, including cylindrical 2D."}},
    };
    const std::string key(definition.key);
    const auto& entry = text.at(key);
    const bool amr = key == "max_blocks" || key.starts_with("lrefine") || key == "regrid_interval"
        || key == "refine_var" || key == "jeans_cells" || key == "refine_threshold" || key == "derefine_threshold";
    auto result = detail::Json::object({{"displayName", entry.first}, {"description", entry.second},
        {"subgroup", amr ? "AMR" : std::string(definition.group)}});
    if (key == "max_steps" || key == "plt_dt" || key == "plt_dstep" || key == "chk_dt" || key == "chk_dstep")
        result["toggle"] = detail::Json::object({
            {"enabledWhen", key == "max_steps" ? "value >= 0" : "value > 0"},
            {"offValue", -1},
            {"preserveUneditedInput", true}, {"enabledValueRequired", true}});
    if (key == "alpha_therm" || key == "nu_visc" || key == "D_spec")
        result["enabledBy"] = key == "alpha_therm" ? "use_thermal_diff" : key == "nu_visc" ? "use_viscous_diff" : "use_species_diff";
    return result;
}
/** Return a stable short display label for a canonical option token. */
inline std::string OptionDisplayName(std::string_view name) {
    if (name == "bd") return "Bader-Deuflhard (BD)";
    if (name == "be_nr") return "Backward Euler (Newton)";
    if (name == "rk2") return "RK2";
    if (name == "rk3") return "RK3";
    if (name == "ros4") return "ROS4";
    return std::string(name);
}
} // namespace arch::api

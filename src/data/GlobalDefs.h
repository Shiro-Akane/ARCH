/**
 * @file GlobalDefs.h
 * @brief Global configuration parameters parsed from input files.
 * Workflow:
 * 1. Load typed grid, numerics, physics and IO configuration in CGS units.
 * 2. Pass the same resolved SimConfig to case setup and every stage.
 * 3. Lower only numeric views required by shared host/device mathematics.
 */

/**
 * Configuration is divided into typed core sections and private resolved model
 * records. Input presence and source identity are retained by the loader.
 */

#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "../core/ArchPortability.h"
#include "../core/config/ParameterKeys.h"
#include "../core/policy/HydroModel.h"
#include "StateDiagnostics.h"
#include "MaterialValue.h"
#include "../interface/PreviewMetadata.h"
#include "../physics/constant/PhysicalConstants.h"

class RuntimeParams;
namespace arch::config { struct ConfigurationInput; }

// Grid and domain configuration.
struct GridConfig
{
    bool operator==(const GridConfig&) const = default;
    // Root-block topology and active dimensionality.
    int nblockx1 = 1; ///< Number of root blocks in X
    int nblockx2 = 1; ///< Number of root blocks in Y
    int nblockx3 = 1; ///< Number of root blocks in Z
    int dim = 3;      ///< Dimensionality (1, 2, or 3)
    int amr_max_blocks = 2000; ///< Maximum number of AMR blocks

    // Physical domain bounds: CGS lengths in cm, angular coordinates in radians.
    double x1_min = 0.0;
    double x1_max = 1.0;
    double x2_min = 0.0;
    double x2_max = 1.0;
    double x3_min = 0.0;
    double x3_max = 1.0;
    // Coordinate system used by metric terms: cartesian, spherical, or cylindrical.
    std::string geometry = "cartesian";

    std::string x1l_boundary_type = "outflow";
    std::string x1r_boundary_type = "outflow";
    std::string x2l_boundary_type = "outflow";
    std::string x2r_boundary_type = "outflow";
    std::string x3l_boundary_type = "outflow";
    std::string x3r_boundary_type = "outflow";
};

// Hydrodynamic discretization and stability controls.
struct NumericsConfig
{
    bool operator==(const NumericsConfig&) const = default;
    std::string solver_name = "SW";    ///< Numerical flux: SW, VL, HLL, HLLC, or Roe.

    // Runtime dispatch maps these names to compile-time reconstruction policies.
    std::string reconstruction = "pcm";  ///< "pcm" (1st), "plm" (2nd), "ppm" (3rd)
    std::string limiter = "minmod";      ///< "minmod", "mc", "superbee"
    std::string time_integrator = "RK2"; ///< "RK2","RK3"

    double dt_init = 1e-16; ///< Initial burning macro-step cap, s.
    double dt_max = -1.0; ///< Optional macro-step cap, s; -1 means unlimited.
    bool hll_roe_wave_speed = true; ///< HLL/HLLC Roe-Glaister speeds; false selects Davis endpoints.
    double dt_min = 1e-20; ///< Minimum accepted macro step, s.
    double tstep_change_factor = 1.2; ///< Maximum macro-step growth factor.

    double cfl = 0.8; ///< Courant factor (CFL) for time-step stability control (0 < CFL <= 1).

    double entropy_fix_coeff = 0.1; ///< Roe entropy-fix width relative to the local sound speed.

    double sml_rho = 1e-12; ///< Positive density floor in g/cm^3.
    double min_eint = 1e-10; ///< Positive specific internal-energy floor in erg/g.
    double max_eint = 1e21; ///< Specific internal-energy ceiling in erg/g.
};

// Execution backend selection.
struct ExecutionConfig
{
    bool operator==(const ExecutionConfig&) const = default;
    // "cpu" always selects the host implementation.  "cuda" is strict and
    // must fail when the binary/device/selected physics combination cannot
    // provide a CUDA launcher.  "auto" may choose either, but must log it.
    std::string compute_backend = "cpu";
    int cuda_device = 0;
};

// Stiff ODE integration controls.
struct OdeConfig
{
    bool operator==(const OdeConfig&) const = default;
    std::string ode_solver = "BE_NR";      ///< Default ODE solver: Backward Euler with Newton-Raphson
    std::string linear_solver = "Auto";    ///< DenseLU through 31 total ODE equations; larger CPU/CUDA systems use KLU/cuDSS.

    double rtol = 1e-4; ///< Relative tolerance for ODE integration
    double atol = 1e-8; ///< Absolute tolerance for ODE integration

    int max_newton_iter = 50; ///< Maximum Newton-Raphson iterations per ODE step
    int max_substeps = 10000;   ///< Maximum adaptive sub-steps for stiff ODEs

    double dt_safe_factor = 0.9;    ///< Safety factor for adaptive time-stepping
    double dt_fac_max = 2.0;        ///< Maximum factor to increase dt
    double dt_fac_min = 0.1;        ///< Minimum factor to decrease dt
    // Try the full requested interval first; each stiff integrator must still
    // reject inaccurate trials and reduce its internal step before acceptance.
    double initial_dt_frac = 1.0; ///< Initial fraction of the first ODE trial interval

};

struct BurnLimits
{
    static constexpr int MAX_ODE_NEQ = 31; ///< Compact matrix limit, including thermal and auxiliary equations
    static constexpr int MAX_SPECIES = MAX_ODE_NEQ - 1; ///< Maximum with temperature and no auxiliary state

    static constexpr bool uses_compact_matrix(std::size_t equations) noexcept
    {
        return equations > 0 && equations <= MAX_ODE_NEQ;
    }

    static constexpr std::size_t equation_count(
        std::size_t species, std::size_t auxiliary = 0) noexcept
    {
        const auto maximum = std::numeric_limits<std::size_t>::max();
        return auxiliary >= maximum || species >= maximum - auxiliary
            ? maximum : species + 1 + auxiliary;
    }
};

/**
 * Plain numeric ODE controls passed through compile-time host/device policies.
 * Runtime-only names stay in OdeConfig and never enter a device-visible ABI.
 */
struct OdeConfigView
{
    double rtol;
    double atol;
    int max_newton_iter;
    int max_substeps;
    double dt_safe_factor;
    double dt_fac_max;
    double dt_fac_min;
    double initial_dt_frac;
};

/**
 * Plain numeric burn controls shared by the CPU authority and CUDA policy calls.
 */
struct BurnConfigView
{
    bool use_burn;
    double nuclearTempMin;
    double nuclearDensMin;
    double smallt;
    double smallx;
    double enucDtFactor;
    bool use_nse;
    double nseTempThreshold;
    double nseDensThreshold;
    OdeConfigView odeconfig;
    bool use_shock_burn_limiter = false;
};

enum class BurnOdeStatus : std::uint8_t
{
    ActivationSkipped,
    NseSuccess,
    OdeSuccess,
    MaxSubsteps,
    Stalled,
    EosFailure // Backend-retained shared EOS error; never an adaptive retry.
};

struct BurnOdeReport
{
    BurnOdeStatus status = BurnOdeStatus::ActivationSkipped;
    int attempted_substeps = 0;
    int rejected_substeps = 0;
    int nse_attempts = 0;
    int nse_failures = 0;
    double dt_recommended = 0.0;
    // Signed specific energy from accepted ODE increments / NSE projection.
    // This is an integration result, not another ODE unknown.
    double energy_change = 0.0;

    ARCH_HOST_DEVICE constexpr bool success() const
    {
        return status == BurnOdeStatus::ActivationSkipped
            || status == BurnOdeStatus::NseSuccess
            || status == BurnOdeStatus::OdeSuccess;
    }
};

struct BurnConfig
{
    bool operator==(const BurnConfig&) const = default;

    bool use_burn = false;                ///< Master switch for the burn module
    std::string network_name = "aprox19"; ///< Built-in network: aprox13, aprox19, aprox21, or iso7.

    double nuclearTempMin = 1e9; ///< Minimum temperature for burning (in Kelvin)
    double nuclearDensMin = 1e-10;  ///< Minimum density for burning (in g/cm^3)

    double smallt = 1e5; ///< Minimum temperature for burning (in Kelvin)
    double smallx = 1e-20;  ///< Minimum mass fraction for species (to avoid negative or zero)

    double enucDtFactor = 1e30; ///< Maximum fractional change in internal energy per burn step (1e30 = practically off)
    bool burn_macro_rollback = false; ///< Roll back and retry the full macro step when accepted burn energy exceeds enucDtFactor
    bool use_shock_burn_limiter = false; ///< Suppress nuclear burning inside detected compressive shock transition zones
    bool use_nse = true; ///< Effective NSE switch; explicit true requires a capable network.
    bool nse_auto = false; ///< Host-only request: resolve capability before constructing either backend.
    double nseTempThreshold = 4.5e9; ///< Temperature threshold for NSE projection
    double nseDensThreshold = 1.0e6; ///< Density threshold for NSE projection



    OdeConfig odeconfig; ///< ODE solver configuration for the burn module
};

inline BurnConfigView make_burn_config_view(const BurnConfig& config)
{
    return {
        config.use_burn,
        config.nuclearTempMin,
        config.nuclearDensMin,
        config.smallt,
        config.smallx,
        config.enucDtFactor,
        config.use_nse,
        config.nseTempThreshold,
        config.nseDensThreshold,
        {
            config.odeconfig.rtol,
            config.odeconfig.atol,
            config.odeconfig.max_newton_iter,
            config.odeconfig.max_substeps,
            config.odeconfig.dt_safe_factor,
            config.odeconfig.dt_fac_max,
            config.odeconfig.dt_fac_min,
            config.odeconfig.initial_dt_frac,
        },
        config.use_shock_burn_limiter,
    };
}

// Gravity configuration.
struct GravityConfig
{
    bool operator==(const GravityConfig&) const = default;
    std::string type = "none"; // "none", "external", "self"

    // External Gravity Components (Logical Dimensions)
    // - Cartesian:   g_x = X-gravity, g_y = Y-gravity
    // - Cylindrical: g_x = Radial (r), g_y = Axial (z)
    // - Spherical:   g_x = Radial (r), g_y = Polar (theta)
    double g_x = 0.0;
    double g_y = 0.0;
    double g_z = 0.0;
    std::string boundary = "periodic";
    double relative_tolerance = 1e-10;
    double absolute_tolerance = 0.0; // Poisson RHS units (s^-2); relative control is active by default.
    int max_cycles = 200;
};

// Diffusion configuration.
struct DiffusionConfig
{
    bool operator==(const DiffusionConfig&) const = default;
    bool use_diffusion = false;          ///< Master switch for the diffusion module
    std::string integrator = "RKL2";     ///< Time integrator: "RKL1", "RKL2"
    double diff_cfl = 0.8;                    ///< CFL condition for explicit diffusion integrator
    int max_stages = 256;                ///< Maximum number of stages (s) allowed for RKL integrators

    // Independently enabled diffusion operators.
    bool use_thermal_diffusion = false;
    bool use_viscous_diffusion = false;
    bool use_species_diffusion = false;

    // Constant IdealGas coefficients or explicit transport overrides. A zero
    // value delegates to an EOS transport interface when one is available.
    double nu_visc = 0.0;     ///< Constant kinematic viscosity (nu)
    double alpha_therm = 0.0; ///< Constant thermal diffusivity (alpha = k / (rho * cv))
    double D_spec = 0.0;      ///< Constant species diffusivity
    double sr_heat_relaxation_time = 0.;  ///< Seconds. Zero marks an absent SR value.
};

struct PhysicsConfig
{
    bool operator==(const PhysicsConfig&) const = default;
    std::string eos_type = "ideal";  ///< Equation of state: ideal, tabular, or helmholtz.
    std::string eos_table_path = ""; ///< Selected EOS source table.
    std::string eos_helm_table_path = ""; ///< Optional electron-completion dependency; empty selects bundled data.
    double eos_coulomb_mult = 1.0; ///< Helm ion Coulomb correction fraction [0,1].
    double gamma = 1.4;              ///< Default adiabatic index

    GravityConfig gravity;
    BurnConfig burn;
    DiffusionConfig diffusion;
    arch::dispatch::HydroModelId hydro_model = arch::dispatch::HydroModelId::Newtonian;
};

// Adaptive mesh refinement controls.
struct AmrConfig
{
    bool operator==(const AmrConfig&) const = default;
    int lrefinemin = 0;            ///< Minimum refinement level
    int lrefinemax = 0;            ///< Maximum refinement level (0 = AMR disabled)
    int regrid_interval = 2;       ///< Number of steps between regridding
    std::string refine_var = "DENS"; ///< Canonical comma-separated AMR indicator list
    bool refine_on_rho = true;       ///< DENS: density gradient
    bool refine_on_p = false;        ///< PRES: pressure gradient
    bool refine_on_temp = false;     ///< TEMP: EOS temperature gradient
    bool refine_on_velx = false;     ///< VELX: x-velocity gradient
    bool refine_on_vely = false;     ///< VELY: y-velocity gradient
    bool refine_on_velz = false;     ///< VELZ: z-velocity gradient
    bool refine_on_eng = false;      ///< ENER: total-energy density gradient
    bool refine_on_vorticity = false; ///< VORT: magnitude of curl(v)
    bool refine_on_div_v = false;     ///< DIVV: velocity divergence
    bool refine_on_entropy = false;   ///< ENTR: EOS-local Gamma1 entropy proxy
    bool refine_on_enuc = false;      ///< ENUC: nuclear specific-energy source rate
    bool refine_on_jeans = false;     ///< JENS: direct self-gravity resolution criterion
    // Zero represents an absent conditional control, never a model default.
    // Runtime/API exposure remains gated until the complete consumer chain is qualified.
    double jeans_cells = 0.0;
    bool refine_on_species = false;  ///< SPECIES or named network-tracer gradient
    bool refine_all_species = false; ///< SPECIES selects every registered species
    std::vector<std::string> refine_species_names; ///< Case-insensitive species tracer names
    double refine_threshold = 0.8;   ///< Dimensionless Lohner error threshold for refinement
    double derefine_threshold = 0.2; ///< Dimensionless Lohner error threshold for derefinement
};

// Plot-variable selection.
struct OutputVariables
{
    bool operator==(const OutputVariables&) const = default;
    bool rho = true;     ///< DENS
    bool temp = false;   ///< TEMP
    bool u = true;       ///< VELX
    bool v = false;      ///< VELY
    bool w = false;      ///< VELZ
    bool p = true;       ///< PRES
    bool eng = true;     ///< ENER
    bool species = true; ///< SPECIES or all named tracers
    bool vort = false;    ///< VORT: metric-aware magnitude of curl(v)
    bool divv = false;    ///< DIVV: metric-aware velocity divergence
    bool entr = false;    ///< ENTR: EOS-local Gamma1 entropy proxy
    bool enuc = false;    ///< ENUC: signed nuclear specific-energy source rate
    bool jens = false;    ///< JENS: reserved until self gravity is available
};

struct IOConfig
{
    bool operator==(const IOConfig&) const = default;
    double tmax = 0.0;  ///< Simulation end time
    int max_steps = -1; ///< Maximum number of steps (-1 for no limit)

    // Plot-file cadence.
    double plt_dt = -1.0; ///< Output interval (-1.0 for no output)
    int plt_dstep = -1;   ///< Output every N steps (-1 for no output)

    // Checkpoint cadence.
    double chk_dt = -1.0; ///< Checkpoint interval (-1.0 for no checkpoints)
    int chk_dstep = -1;   ///< Checkpoint every N steps (-1 for no checkpoints)

    std::string out_dir = "output";
    std::string base_name = "arch";

    bool restart = false; ///< Is this a restart run?
    std::string restart_file = "";

    OutputVariables vars;
    std::vector<std::string> plot_species_names; ///< Individual case-insensitive species fields selected for PLT
};

struct RunState
{
    arch::state::RepairBudget repairs;
    double time = 0.0; ///< Current physical time
    int step = 0;      ///< Current iteration step count
    int plt_idx = 0;   ///< Current plot file index
    int chk_idx = 0;   ///< Current checkpoint file index
    double dt_old = 0.0; ///< Unsynchronized macro-step proposal used by the growth limiter
    double dt_burn = 0.0; ///< Burn-reported limit carried into the next macro step
    bool has_timestep_state = false; ///< Restored controller limits are available; false for a fresh simulation.
    bool resume_after_regrid = false; ///< The saved loop checkpoint already completed regrid/I/O
    bool checkpoint_provenance_verified = false; ///< True after validating the restored scientific identity.
    std::string verified_eos_table_sha256; ///< Saved table identity rechecked after the EOS owner loads
};

// Mutable preparation storage; default construction is not scientific readiness.
struct SimConfig
{
private:
    friend class RuntimeParams;
    std::shared_ptr<const arch::config::ConfigurationInput> loaded_input_;
    std::string loaded_case_id_;
    std::shared_ptr<const SimConfig> loaded_values_;
    struct ResolvedCaseValue {
        std::optional<arch::preview::ParameterValue> value;
        std::optional<std::string> raw;
        std::string input_key;
        bool explicit_input = false;
        bool operator==(const ResolvedCaseValue&) const = default;
    };
    // The checked loader is the only writer of model values and lexical identity.
    std::map<std::string, ResolvedCaseValue> resolved_case_values_;
    std::map<std::string, arch::config::MaterialValue> material_inputs_;
    std::string material_model_owner_, material_model_identity_;



public:
    // Immutable evidence of the load boundary, not certification of subsequent
    // mutable fields, Setup results, resources or simulation readiness.
    std::shared_ptr<const arch::config::ConfigurationInput> LoadedInput() const {
        return loaded_input_;
    }

    // Preparation checks compare values, never object bytes/padding. Derived
    // storage (dimension, selected fields, etc.) is guarded with input fields.
    void RequireSamePreparation(const SimConfig& expected) const {
        const char* changed = nullptr;
        if (loaded_input_ != expected.loaded_input_) changed = "configuration";
        else if (loaded_case_id_ != expected.loaded_case_id_) changed = "case";
        else if (grid != expected.grid) changed = "grid";
        else if (numerics != expected.numerics) changed = "numerics";
        else if (execution != expected.execution) changed = "execution";
        else if (physics != expected.physics) changed = "physics";
        else if (amr != expected.amr) changed = "amr";
        else if (io != expected.io) changed = "output";
        else if (resolved_case_values_ != expected.resolved_case_values_) changed = "case";
        if (changed)
            throw ConfigValueError(changed, "UNDECLARED_CONFIGURATION_CHANGE",
                "Preparation changed loaded values without a declared source.");
    }
    void RequireLoadedValues() const {
        if (!loaded_input_ || !loaded_values_)
            throw ConfigValueError("configuration", "INCOMPLETE_CONFIGURATION",
                "Preparation requires case-aware declared input loading.");
        RequireSamePreparation(*loaded_values_);
    }

    const std::string& LoadedCaseId() const {
        RequireLoadedValues();
        return loaded_case_id_;
    }

    GridConfig grid;
    NumericsConfig numerics;
    ExecutionConfig execution;
    PhysicsConfig physics;
    AmrConfig amr;
    IOConfig io;

    // Enabled only in the isolated initialization inspector; no global logger or UI state.
    std::shared_ptr<arch::preview::ParameterReadTrace> parameter_reads;

    arch::config::MaterialValue MaterialInput(const std::string& key) const {
        RequireLoadedValues();
        const auto found = material_inputs_.find(key);
        if (found == material_inputs_.end())
            throw ConfigValueError(key, "MISSING_MATERIAL_INPUT",
                "Material registration requires a resolved numeric input.");
        return found->second;
    }
    arch::config::MaterialValue MaterialConstant(double value, const std::string& field) const {
        RequireLoadedValues();
        if (material_model_owner_.empty() || material_model_identity_.empty() || field.empty())
            throw ConfigValueError(field, "MISSING_MATERIAL_SOURCE",
                "Model constants require registered source identity and a field owner.");
        return {value, arch::config::MaterialOrigin::ModelDefinition,
                material_model_owner_ + ":" + field, material_model_identity_, {}};
    }

    std::string CaseInputKey(const std::string& key) const {
        const auto found = resolved_case_values_.find(key);
        return found == resolved_case_values_.end() ? key : found->second.input_key;
    }

    // Read-only lexical identity of declared inputs, including composition
    // aliases. This does not restore mutable custom maps or supply defaults.
    std::map<std::string, std::string> DeclaredInputTokens() const {
        std::map<std::string, std::string> result;
        for (const auto& [key, record] : resolved_case_values_)
            if (record.value && record.raw)
                result.emplace(record.input_key, *record.raw);
        return result;
    }

    // Read a resolved declared value. The legacy fallback argument is observed
    // for API compatibility but never supplies a missing scientific input.
    template <typename T>
    T Get(const std::string &key, T default_val) const
    {
        if (arch::config::IsStandardInputKey(key))
            throw ConfigValueError(key, "STANDARD_PARAMETER_ACCESS",
                "Standard inputs have one typed configuration owner; do not read them through Get.");
        for (const auto retired : arch::config::retired_input_keys)
            if (key == retired)
                throw ConfigValueError(key, "RETIRED_PARAMETER", "Retired input cannot be read as a custom value.");
        if (loaded_input_) {
            const auto found = resolved_case_values_.find(key);
            if (found == resolved_case_values_.end())
                throw ConfigValueError(key, "UNDECLARED_PARAMETER_ACCESS",
                    "Model read has no registered case, composition or auxiliary declaration.");
            if (!found->second.value)
                throw ConfigValueError(key, "MISSING_PARAMETER",
                    "Model consumed an unresolved input; a Get fallback is not an approved value.");
            const auto value = std::visit([&](const auto& resolved) -> T {
                using V = std::decay_t<decltype(resolved)>;
                if constexpr (std::is_same_v<T, std::string> && std::is_same_v<V, std::string>)
                    return resolved;
                else if constexpr (std::is_same_v<T, bool> && std::is_same_v<V, bool>)
                    return resolved;
                else if constexpr (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>
                                   && std::is_arithmetic_v<V> && !std::is_same_v<V, bool>) {
                    const double number = static_cast<double>(resolved);
                    const auto& raw = found->second.raw;
                    ConfigParser::ValidateNumeric<T>(key, number, raw ? &*raw : nullptr);
                    return static_cast<T>(resolved);
                } else
                    throw ConfigValueError(key, "PARAMETER_TYPE_MISMATCH",
                        "Model read type conflicts with the declared resolved value.");
            }, *found->second.value);
            if (parameter_reads)
                parameter_reads->observe(found->second.input_key, default_val, value, found->second.explicit_input);
            return value;
        }
        throw ConfigValueError(key, "INCOMPLETE_CONFIGURATION",
            "Model reads require case-aware declared input loading.");
    }

    double GetCustomParam(const std::string &key, double default_val) const
    {
        return Get<double>(key, default_val);
    }
};

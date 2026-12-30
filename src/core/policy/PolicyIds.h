/**
 * @file PolicyIds.h
 * @brief Backend-neutral policy identifiers, execution plans and lexical option parsing.
 *
 * Keeps policy enum IDs, resolved execution plan value types and canonical/alias
 * token parsing in src/core so configuration validation, case interfaces and
 * provenance records never import src/driver headers.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "HydroModel.h"

#if defined(ARCH_CASE_NETWORK_REGISTRY)
#include ARCH_CASE_NETWORK_REGISTRY
#elif __has_include("CustomNetworkRegistry.generated.h")
#include "CustomNetworkRegistry.generated.h"
#else
#define ARCH_FOR_EACH_CUSTOM_NETWORK(MACRO)
#define ARCH_FOR_EACH_CPU_ONLY_CUSTOM_NETWORK(MACRO)
#define ARCH_FOR_EACH_CUDA_CUSTOM_NETWORK(MACRO)
#endif

namespace arch::dispatch
{

enum class ComputeBackend : std::uint8_t { Cpu, Cuda, Auto };
enum class FluxId : std::uint8_t { Vl, Sw, Roe, Hll, Hllc };
enum class ReconstructionId : std::uint8_t { Pcm, Muscl, Ppm };
enum class LimiterId : std::uint8_t { MinMod, Mc, SuperBee, VanLeer };
enum class TimeIntegratorId : std::uint8_t { Euler, Rk2, Rk3 };
enum class EosId : std::uint8_t { Ideal, Helmholtz, Tabular3D, Tabular4D };
enum class NetworkId : std::uint16_t {
    None,
    Aprox13,
    Aprox19,
    Aprox21,
    Iso7,
#define ARCH_CUSTOM_NETWORK_ENUM(TAG, VALUE, NAME, TYPE) TAG = VALUE,
    ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_CUSTOM_NETWORK_ENUM)
#undef ARCH_CUSTOM_NETWORK_ENUM
};
enum class OdeSolverId : std::uint8_t { None, BeNr, Bd, Ros4 };
enum class LinearSolverRequest : std::uint8_t {
    None,
    Auto,
    DenseLu,
    SparseKlu,
    CuDss,
};
enum class LinearSolverId : std::uint8_t {
    None,
    DenseLu,
    SparseKlu,
    CuDss,
};
enum class DiffusionIntegratorId : std::uint8_t { None, Rkl1, Rkl2, SrHeatRk2 };
enum class GeometryId : std::uint8_t { Cartesian, Cylindrical, Spherical };
enum class GravityId : std::uint8_t { None, External, Self };

enum class StateLayoutRequirement : std::uint32_t
{
    None = 0,
    HydroConserved = 1u << 0,
    SpeciesMassFractions = 1u << 1,
    EnucDiagnostic = 1u << 2,
};

constexpr StateLayoutRequirement operator|(
    StateLayoutRequirement left, StateLayoutRequirement right) noexcept
{
    return static_cast<StateLayoutRequirement>(
        static_cast<std::uint32_t>(left) | static_cast<std::uint32_t>(right));
}

constexpr StateLayoutRequirement& operator|=(
    StateLayoutRequirement& left, StateLayoutRequirement right) noexcept
{
    left = left | right;
    return left;
}

constexpr bool has_layout(
    StateLayoutRequirement value, StateLayoutRequirement required) noexcept
{
    return (static_cast<std::uint32_t>(value)
            & static_cast<std::uint32_t>(required))
        == static_cast<std::uint32_t>(required);
}

enum class BoundaryFeature : std::uint32_t
{
    Periodic = 1u << 0,
    Outflow = 1u << 1,
    Reflecting = 1u << 2,
    User = 1u << 3,
    Unknown = 1u << 31,
};

using BoundaryFeatureMask = std::uint32_t;

constexpr BoundaryFeatureMask boundary_bit(BoundaryFeature feature) noexcept
{
    return static_cast<BoundaryFeatureMask>(feature);
}

template <class LinearPolicy>
struct BasicExecutionPlan
{
    FluxId flux;
    ReconstructionId reconstruction;
    LimiterId limiter;
    TimeIntegratorId time_integrator;
    EosId eos;
    NetworkId network;
    OdeSolverId ode_solver;
    LinearPolicy linear_solver;
    DiffusionIntegratorId diffusion_integrator;
    HydroModelId hydro_model = HydroModelId::Newtonian;
};

// Linear-solver Auto is backend-dependent. Keep it in the parsed request and
// only expose a ResolvedExecutionPlan after one CPU or CUDA candidate has been
// materialized.
using ExecutionPlanRequest = BasicExecutionPlan<LinearSolverRequest>;
using ResolvedExecutionPlan = BasicExecutionPlan<LinearSolverId>;

struct ExecutionRequirements
{
    int dimension;
    int root_blocks_x1;
    int root_blocks_x2;
    int root_blocks_x3;
    GeometryId geometry;
    bool uniform_multiblock;
    bool amr;
    GravityId gravity;
    bool restart;
    bool burn;
    bool diffusion;
    bool use_nse;
    bool thermal_diffusion;
    bool species_diffusion;
    bool viscous_diffusion;
    std::size_t species_count;
    int required_ghost_depth;
    StateLayoutRequirement state_layout;
    BoundaryFeatureMask boundary_features;
    HydroModelId hydro_model = HydroModelId::Newtonian;
};

template <class T>
struct ParseResult
{
    T value{};
    bool ok = false;
    std::string_view error{};
};

constexpr char ascii_lower(char value) noexcept
{
    return value >= 'A' && value <= 'Z'
        ? static_cast<char>(value - 'A' + 'a')
        : value;
}

constexpr bool ascii_iequals(std::string_view left, std::string_view right) noexcept
{
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (ascii_lower(left[i]) != ascii_lower(right[i])) return false;
    return true;
}

constexpr ParseResult<HydroModelId> parse_hydro_model(std::string_view value) noexcept
{
    for (const auto id : hydro_model_ids)
        if (ascii_iequals(value, canonical_hydro_model_name(id))) return {id, true, {}};
    return {HydroModelId::Unknown, false, "Unknown hydro_model. Recognized values are newtonian and srhd."};
}

namespace policy_lexicon_detail
{
inline constexpr std::array<std::string_view, 0> empty_names{};

inline constexpr std::array<std::string_view, 1> flux_vl_canonical{"vl"};
inline constexpr std::array<std::string_view, 2> flux_vl_parse{"vl", "vanleer"};
inline constexpr std::array<std::string_view, 1> flux_sw_canonical{"sw"};
inline constexpr std::array<std::string_view, 2> flux_sw_parse{"sw", "stegerwarming"};
inline constexpr std::array<std::string_view, 1> flux_roe_names{"roe"};
inline constexpr std::array<std::string_view, 1> flux_hll_names{"hll"};
inline constexpr std::array<std::string_view, 1> flux_hllc_names{"hllc"};

inline constexpr std::array<std::string_view, 1> recon_pcm_canonical{"pcm"};
inline constexpr std::array<std::string_view, 2> recon_pcm_parse{"pcm", "donor_cell"};
inline constexpr std::array<std::string_view, 1> recon_muscl_canonical{"plm"};
inline constexpr std::array<std::string_view, 2> recon_muscl_parse{"plm", "muscl"};
inline constexpr std::array<std::string_view, 1> recon_ppm_names{"ppm"};

inline constexpr std::array<std::string_view, 1> limiter_minmod_names{"minmod"};
inline constexpr std::array<std::string_view, 1> limiter_mc_names{"mc"};
inline constexpr std::array<std::string_view, 1> limiter_superbee_names{"superbee"};
inline constexpr std::array<std::string_view, 1> limiter_vanleer_names{"vanleer"};

inline constexpr std::array<std::string_view, 1> ti_euler_canonical{"euler"};
inline constexpr std::array<std::string_view, 2> ti_euler_parse{"euler", "rk1"};
inline constexpr std::array<std::string_view, 1> ti_rk2_canonical{"rk2"};
inline constexpr std::array<std::string_view, 2> ti_rk2_parse{"rk2", "ssprk2"};
inline constexpr std::array<std::string_view, 1> ti_rk3_canonical{"rk3"};
inline constexpr std::array<std::string_view, 2> ti_rk3_parse{"rk3", "ssprk3"};

inline constexpr std::array<std::string_view, 1> eos_ideal_names{"ideal"};
inline constexpr std::array<std::string_view, 1> eos_helmholtz_names{"helmholtz"};
// "tabular" is the rank-unresolved user configuration token; "tabular3d" and
// "tabular4d" are internal resolved diagnostic names and must not be parsed.
inline constexpr std::array<std::string_view, 1> eos_tabular3d_canonical{"tabular3d"};
inline constexpr std::array<std::string_view, 1> eos_tabular3d_parse{"tabular"};
inline constexpr std::array<std::string_view, 1> eos_tabular4d_canonical{"tabular4d"};

inline constexpr std::array<std::string_view, 1> common_none_names{"none"};
inline constexpr std::array<std::string_view, 1> net_aprox13_names{"aprox13"};
inline constexpr std::array<std::string_view, 1> net_aprox19_names{"aprox19"};
inline constexpr std::array<std::string_view, 1> net_aprox21_names{"aprox21"};
inline constexpr std::array<std::string_view, 1> net_iso7_names{"iso7"};
#define ARCH_CUSTOM_NETWORK_LEXICON_ENTRY(TAG, VALUE, NAME, TYPE) \
    inline constexpr std::array<std::string_view, 1> custom_net_##TAG##_names{NAME};
ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_CUSTOM_NETWORK_LEXICON_ENTRY)
#undef ARCH_CUSTOM_NETWORK_LEXICON_ENTRY

inline constexpr std::array<std::string_view, 1> ode_benr_canonical{"be_nr"};
inline constexpr std::array<std::string_view, 2> ode_benr_parse{"be_nr", "be-nr"};
inline constexpr std::array<std::string_view, 1> ode_bd_names{"bd"};
inline constexpr std::array<std::string_view, 1> ode_ros4_names{"ros4"};

inline constexpr std::array<std::string_view, 1> lin_denselu_canonical{"denselu"};
inline constexpr std::array<std::string_view, 2> lin_denselu_parse{"denselu", "dense_lu"};
inline constexpr std::array<std::string_view, 1> lin_sparseklu_canonical{"sparseklu"};
inline constexpr std::array<std::string_view, 2> lin_sparseklu_parse{"sparseklu", "sparse_klu"};
inline constexpr std::array<std::string_view, 1> lin_cudss_canonical{"cudss"};
inline constexpr std::array<std::string_view, 2> lin_cudss_parse{"cudss", "cu_dss"};

inline constexpr std::array<std::string_view, 1> diff_rkl1_names{"rkl1"};
inline constexpr std::array<std::string_view, 1> diff_rkl2_names{"rkl2"};
// Derived execution identity only. The two RKL policies remain the complete
// set of methods selectable through the shared diff_integrator input.
inline constexpr std::array<std::string_view, 1> diff_sr_names{"sr_heat_rk2"};

inline constexpr std::array all_flux_ids{
    FluxId::Vl, FluxId::Sw, FluxId::Roe, FluxId::Hll, FluxId::Hllc};
inline constexpr std::array all_reconstruction_ids{
    ReconstructionId::Pcm, ReconstructionId::Muscl, ReconstructionId::Ppm};
inline constexpr std::array all_limiter_ids{
    LimiterId::MinMod, LimiterId::Mc, LimiterId::SuperBee, LimiterId::VanLeer};
inline constexpr std::array all_time_integrator_ids{
    TimeIntegratorId::Euler, TimeIntegratorId::Rk2, TimeIntegratorId::Rk3};
inline constexpr std::array all_eos_ids{
    EosId::Ideal, EosId::Helmholtz, EosId::Tabular3D, EosId::Tabular4D};
inline constexpr std::array all_network_ids{
    NetworkId::None, NetworkId::Aprox13, NetworkId::Aprox19,
    NetworkId::Aprox21, NetworkId::Iso7
#define ARCH_CUSTOM_NETWORK_ID_LIST(TAG, VALUE, NAME, TYPE) , NetworkId::TAG
    ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_CUSTOM_NETWORK_ID_LIST)
#undef ARCH_CUSTOM_NETWORK_ID_LIST
};
inline constexpr std::array all_ode_solver_ids{
    OdeSolverId::None, OdeSolverId::BeNr, OdeSolverId::Bd, OdeSolverId::Ros4};
inline constexpr std::array all_linear_solver_ids{
    LinearSolverId::None, LinearSolverId::DenseLu,
    LinearSolverId::SparseKlu, LinearSolverId::CuDss};
inline constexpr std::array all_diffusion_integrator_ids{
    DiffusionIntegratorId::None, DiffusionIntegratorId::Rkl1,
    DiffusionIntegratorId::Rkl2};
} // namespace policy_lexicon_detail

constexpr std::span<const std::string_view> policy_canonical_names(FluxId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case FluxId::Vl: return flux_vl_canonical;
    case FluxId::Sw: return flux_sw_canonical;
    case FluxId::Roe: return flux_roe_names;
    case FluxId::Hll: return flux_hll_names;
    case FluxId::Hllc: return flux_hllc_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(FluxId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case FluxId::Vl: return flux_vl_parse;
    case FluxId::Sw: return flux_sw_parse;
    case FluxId::Roe: return flux_roe_names;
    case FluxId::Hll: return flux_hll_names;
    case FluxId::Hllc: return flux_hllc_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_canonical_names(
    ReconstructionId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case ReconstructionId::Pcm: return recon_pcm_canonical;
    case ReconstructionId::Muscl: return recon_muscl_canonical;
    case ReconstructionId::Ppm: return recon_ppm_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(
    ReconstructionId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case ReconstructionId::Pcm: return recon_pcm_parse;
    case ReconstructionId::Muscl: return recon_muscl_parse;
    case ReconstructionId::Ppm: return recon_ppm_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_canonical_names(LimiterId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case LimiterId::MinMod: return limiter_minmod_names;
    case LimiterId::Mc: return limiter_mc_names;
    case LimiterId::SuperBee: return limiter_superbee_names;
    case LimiterId::VanLeer: return limiter_vanleer_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(LimiterId id) noexcept
{
    return policy_canonical_names(id);
}

constexpr std::span<const std::string_view> policy_canonical_names(
    TimeIntegratorId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case TimeIntegratorId::Euler: return ti_euler_canonical;
    case TimeIntegratorId::Rk2: return ti_rk2_canonical;
    case TimeIntegratorId::Rk3: return ti_rk3_canonical;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(
    TimeIntegratorId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case TimeIntegratorId::Euler: return ti_euler_parse;
    case TimeIntegratorId::Rk2: return ti_rk2_parse;
    case TimeIntegratorId::Rk3: return ti_rk3_parse;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_canonical_names(EosId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case EosId::Ideal: return eos_ideal_names;
    case EosId::Helmholtz: return eos_helmholtz_names;
    case EosId::Tabular3D: return eos_tabular3d_canonical;
    case EosId::Tabular4D: return eos_tabular4d_canonical;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(EosId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case EosId::Ideal: return eos_ideal_names;
    case EosId::Helmholtz: return eos_helmholtz_names;
    case EosId::Tabular3D: return eos_tabular3d_parse;
    case EosId::Tabular4D: return empty_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_canonical_names(NetworkId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case NetworkId::None: return common_none_names;
    case NetworkId::Aprox13: return net_aprox13_names;
    case NetworkId::Aprox19: return net_aprox19_names;
    case NetworkId::Aprox21: return net_aprox21_names;
    case NetworkId::Iso7: return net_iso7_names;
#define ARCH_CUSTOM_NETWORK_CANONICAL_SPAN(TAG, VALUE, NAME, TYPE) \
    case NetworkId::TAG: return custom_net_##TAG##_names;
    ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_CUSTOM_NETWORK_CANONICAL_SPAN)
#undef ARCH_CUSTOM_NETWORK_CANONICAL_SPAN
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(NetworkId id) noexcept
{
    return policy_canonical_names(id);
}

constexpr std::span<const std::string_view> policy_canonical_names(
    OdeSolverId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case OdeSolverId::None: return common_none_names;
    case OdeSolverId::BeNr: return ode_benr_canonical;
    case OdeSolverId::Bd: return ode_bd_names;
    case OdeSolverId::Ros4: return ode_ros4_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(
    OdeSolverId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case OdeSolverId::None: return common_none_names;
    case OdeSolverId::BeNr: return ode_benr_parse;
    case OdeSolverId::Bd: return ode_bd_names;
    case OdeSolverId::Ros4: return ode_ros4_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_canonical_names(
    LinearSolverId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case LinearSolverId::None: return common_none_names;
    case LinearSolverId::DenseLu: return lin_denselu_canonical;
    case LinearSolverId::SparseKlu: return lin_sparseklu_canonical;
    case LinearSolverId::CuDss: return lin_cudss_canonical;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(
    LinearSolverId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case LinearSolverId::None: return common_none_names;
    case LinearSolverId::DenseLu: return lin_denselu_parse;
    case LinearSolverId::SparseKlu: return lin_sparseklu_parse;
    case LinearSolverId::CuDss: return lin_cudss_parse;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_canonical_names(
    DiffusionIntegratorId id) noexcept
{
    using namespace policy_lexicon_detail;
    switch (id) {
    case DiffusionIntegratorId::None: return common_none_names;
    case DiffusionIntegratorId::Rkl1: return diff_rkl1_names;
    case DiffusionIntegratorId::Rkl2: return diff_rkl2_names;
    case DiffusionIntegratorId::SrHeatRk2: return diff_sr_names;
    }
    return empty_names;
}

constexpr std::span<const std::string_view> policy_parse_names(
    DiffusionIntegratorId id) noexcept
{
    if (id == DiffusionIntegratorId::SrHeatRk2) return {};
    return policy_canonical_names(id);
}

namespace policy_lexicon_detail
{
template <class Id, std::size_t N>
constexpr ParseResult<Id> parse_from_lexicon(
    std::string_view value, const std::array<Id, N>& ids) noexcept
{
    for (const Id candidate : ids) {
        for (const std::string_view alias : policy_parse_names(candidate)) {
            if (ascii_iequals(value, alias)) return {candidate, true, {}};
        }
    }
    return {{}, false, "unknown registered policy"};
}

template <class Id>
constexpr std::string_view first_canonical_name(Id id) noexcept
{
    const auto names = policy_canonical_names(id);
    return names.empty() ? std::string_view{} : names[0];
}
} // namespace policy_lexicon_detail

constexpr ParseResult<FluxId> parse_flux_id(std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_flux_ids);
}

constexpr std::string_view canonical_flux_name(FluxId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr ParseResult<ReconstructionId> parse_reconstruction_id(
    std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_reconstruction_ids);
}

constexpr std::string_view canonical_reconstruction_name(
    ReconstructionId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr ParseResult<LimiterId> parse_limiter_id(std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_limiter_ids);
}

constexpr std::string_view canonical_limiter_name(LimiterId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr ParseResult<TimeIntegratorId> parse_time_integrator_id(
    std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_time_integrator_ids);
}

constexpr std::string_view canonical_time_integrator_name(
    TimeIntegratorId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr bool is_valid_eos_option(std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
               value, policy_lexicon_detail::all_eos_ids).ok;
}

constexpr std::string_view canonical_eos_name(EosId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr ParseResult<NetworkId> parse_network_id(std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_network_ids);
}

constexpr std::string_view canonical_network_name(NetworkId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr bool network_supports_nse(NetworkId id) noexcept
{
    switch (id) {
    case NetworkId::None: return false;
    case NetworkId::Aprox13:
    case NetworkId::Aprox19:
    case NetworkId::Aprox21:
    case NetworkId::Iso7: return true;
#ifdef ARCH_FOR_EACH_CUSTOM_NETWORK_NSE
#define ARCH_CUSTOM_NETWORK_NSE_SUPPORT(TAG, SUPPORTED, REASON) \
    case NetworkId::TAG: return SUPPORTED;
    ARCH_FOR_EACH_CUSTOM_NETWORK_NSE(ARCH_CUSTOM_NETWORK_NSE_SUPPORT)
#undef ARCH_CUSTOM_NETWORK_NSE_SUPPORT
#else
    default: return false;
#endif
    }
    return false;
}

constexpr ParseResult<OdeSolverId> parse_ode_solver_id(
    std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_ode_solver_ids);
}

constexpr std::string_view canonical_ode_solver_name(OdeSolverId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr ParseResult<LinearSolverId> parse_linear_solver_id(
    std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_linear_solver_ids);
}

constexpr std::string_view canonical_linear_solver_name(
    LinearSolverId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

constexpr ParseResult<DiffusionIntegratorId> parse_diffusion_integrator_id(
    std::string_view value) noexcept
{
    return policy_lexicon_detail::parse_from_lexicon(
        value, policy_lexicon_detail::all_diffusion_integrator_ids);
}

constexpr std::string_view canonical_diffusion_integrator_name(
    DiffusionIntegratorId id) noexcept
{
    return policy_lexicon_detail::first_canonical_name(id);
}

inline ParseResult<ComputeBackend> parse_compute_backend(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "cpu")) return {ComputeBackend::Cpu, true, {}};
    if (ascii_iequals(value, "cuda")) return {ComputeBackend::Cuda, true, {}};
    if (ascii_iequals(value, "auto")) return {ComputeBackend::Auto, true, {}};
    return {{}, false, "unknown compute backend"};
}

inline ParseResult<LinearSolverRequest> parse_linear_solver_request(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "auto"))
        return {LinearSolverRequest::Auto, true, {}};
    const auto parsed = parse_linear_solver_id(value);
    if (!parsed.ok)
        return {{}, false, "unknown linear solver"};
    switch (parsed.value) {
    case LinearSolverId::None:
        return {LinearSolverRequest::None, true, {}};
    case LinearSolverId::DenseLu:
        return {LinearSolverRequest::DenseLu, true, {}};
    case LinearSolverId::SparseKlu:
        return {LinearSolverRequest::SparseKlu, true, {}};
    case LinearSolverId::CuDss:
        return {LinearSolverRequest::CuDss, true, {}};
    }
    return {{}, false, "unknown linear solver"};
}

inline ParseResult<GeometryId> parse_geometry(std::string_view value) noexcept
{
    if (ascii_iequals(value, "cartesian"))
        return {GeometryId::Cartesian, true, {}};
    if (ascii_iequals(value, "cylindrical"))
        return {GeometryId::Cylindrical, true, {}};
    if (ascii_iequals(value, "spherical"))
        return {GeometryId::Spherical, true, {}};
    return {{}, false, "unknown geometry"};
}

inline ParseResult<GravityId> parse_gravity(std::string_view value) noexcept
{
    if (ascii_iequals(value, "none")) return {GravityId::None, true, {}};
    if (ascii_iequals(value, "external"))
        return {GravityId::External, true, {}};
    if (ascii_iequals(value, "self")) return {GravityId::Self, true, {}};
    return {{}, false, "unknown gravity"};
}

inline ParseResult<BoundaryFeature> parse_boundary(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "periodic"))
        return {BoundaryFeature::Periodic, true, {}};
    if (ascii_iequals(value, "outflow") || ascii_iequals(value, "neumann"))
        return {BoundaryFeature::Outflow, true, {}};
    if (ascii_iequals(value, "reflect") || ascii_iequals(value, "reflecting"))
        return {BoundaryFeature::Reflecting, true, {}};
    if (ascii_iequals(value, "user") || ascii_iequals(value, "inflow")
        || ascii_iequals(value, "dirichlet"))
        return {BoundaryFeature::User, true, {}};
    return {BoundaryFeature::Unknown, false, "unknown boundary"};
}

} // namespace arch::dispatch

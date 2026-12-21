/**
 * @file PolicyIds.h
 * @brief Backend-neutral policy identifiers, execution plans and lexical option parsing.
 *
 * Keeps policy enum IDs, resolved execution plan value types and canonical/alias
 * token parsing in src/core so configuration validation, case interfaces and
 * provenance records never import src/driver headers.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#if __has_include("CustomNetworkRegistry.generated.h")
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
enum class DiffusionIntegratorId : std::uint8_t { None, Rkl1, Rkl2 };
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

constexpr ParseResult<FluxId> parse_flux_id(std::string_view value) noexcept
{
    if (ascii_iequals(value, "vl") || ascii_iequals(value, "vanleer"))
        return {FluxId::Vl, true, {}};
    if (ascii_iequals(value, "sw") || ascii_iequals(value, "stegerwarming"))
        return {FluxId::Sw, true, {}};
    if (ascii_iequals(value, "roe")) return {FluxId::Roe, true, {}};
    if (ascii_iequals(value, "hll")) return {FluxId::Hll, true, {}};
    if (ascii_iequals(value, "hllc")) return {FluxId::Hllc, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_flux_name(FluxId id) noexcept
{
    switch (id) {
    case FluxId::Vl: return "vl";
    case FluxId::Sw: return "sw";
    case FluxId::Roe: return "roe";
    case FluxId::Hll: return "hll";
    case FluxId::Hllc: return "hllc";
    }
    return {};
}

constexpr ParseResult<ReconstructionId> parse_reconstruction_id(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "pcm") || ascii_iequals(value, "donor_cell"))
        return {ReconstructionId::Pcm, true, {}};
    if (ascii_iequals(value, "plm") || ascii_iequals(value, "muscl"))
        return {ReconstructionId::Muscl, true, {}};
    if (ascii_iequals(value, "ppm"))
        return {ReconstructionId::Ppm, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_reconstruction_name(
    ReconstructionId id) noexcept
{
    switch (id) {
    case ReconstructionId::Pcm: return "pcm";
    case ReconstructionId::Muscl: return "plm";
    case ReconstructionId::Ppm: return "ppm";
    }
    return {};
}

constexpr ParseResult<LimiterId> parse_limiter_id(std::string_view value) noexcept
{
    if (ascii_iequals(value, "minmod")) return {LimiterId::MinMod, true, {}};
    if (ascii_iequals(value, "mc")) return {LimiterId::Mc, true, {}};
    if (ascii_iequals(value, "superbee")) return {LimiterId::SuperBee, true, {}};
    if (ascii_iequals(value, "vanleer")) return {LimiterId::VanLeer, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_limiter_name(LimiterId id) noexcept
{
    switch (id) {
    case LimiterId::MinMod: return "minmod";
    case LimiterId::Mc: return "mc";
    case LimiterId::SuperBee: return "superbee";
    case LimiterId::VanLeer: return "vanleer";
    }
    return {};
}

constexpr ParseResult<TimeIntegratorId> parse_time_integrator_id(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "euler") || ascii_iequals(value, "rk1"))
        return {TimeIntegratorId::Euler, true, {}};
    if (ascii_iequals(value, "rk2") || ascii_iequals(value, "ssprk2"))
        return {TimeIntegratorId::Rk2, true, {}};
    if (ascii_iequals(value, "rk3") || ascii_iequals(value, "ssprk3"))
        return {TimeIntegratorId::Rk3, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_time_integrator_name(
    TimeIntegratorId id) noexcept
{
    switch (id) {
    case TimeIntegratorId::Euler: return "euler";
    case TimeIntegratorId::Rk2: return "rk2";
    case TimeIntegratorId::Rk3: return "rk3";
    }
    return {};
}

constexpr bool is_valid_eos_option(std::string_view value) noexcept
{
    return ascii_iequals(value, "ideal")
        || ascii_iequals(value, "helmholtz")
        || ascii_iequals(value, "tabular");
}

constexpr std::string_view canonical_eos_name(EosId id) noexcept
{
    switch (id) {
    case EosId::Ideal: return "ideal";
    case EosId::Helmholtz: return "helmholtz";
    case EosId::Tabular3D: return "tabular3d";
    case EosId::Tabular4D: return "tabular4d";
    }
    return {};
}

constexpr ParseResult<NetworkId> parse_network_id(std::string_view value) noexcept
{
    if (ascii_iequals(value, "none")) return {NetworkId::None, true, {}};
    if (ascii_iequals(value, "aprox13")) return {NetworkId::Aprox13, true, {}};
    if (ascii_iequals(value, "aprox19")) return {NetworkId::Aprox19, true, {}};
    if (ascii_iequals(value, "aprox21")) return {NetworkId::Aprox21, true, {}};
    if (ascii_iequals(value, "iso7")) return {NetworkId::Iso7, true, {}};
#define ARCH_PARSE_CUSTOM_NETWORK_ID(TAG, VALUE, NAME, TYPE) \
    if (ascii_iequals(value, NAME)) return {NetworkId::TAG, true, {}};
    ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_PARSE_CUSTOM_NETWORK_ID)
#undef ARCH_PARSE_CUSTOM_NETWORK_ID
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_network_name(NetworkId id) noexcept
{
    switch (id) {
    case NetworkId::None: return "none";
    case NetworkId::Aprox13: return "aprox13";
    case NetworkId::Aprox19: return "aprox19";
    case NetworkId::Aprox21: return "aprox21";
    case NetworkId::Iso7: return "iso7";
#define ARCH_CANONICAL_CUSTOM_NETWORK_NAME(TAG, VALUE, NAME, TYPE) \
    case NetworkId::TAG: return NAME;
    ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_CANONICAL_CUSTOM_NETWORK_NAME)
#undef ARCH_CANONICAL_CUSTOM_NETWORK_NAME
    }
    return {};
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
    if (ascii_iequals(value, "none")) return {OdeSolverId::None, true, {}};
    if (ascii_iequals(value, "be_nr") || ascii_iequals(value, "be-nr"))
        return {OdeSolverId::BeNr, true, {}};
    if (ascii_iequals(value, "bd")) return {OdeSolverId::Bd, true, {}};
    if (ascii_iequals(value, "ros4")) return {OdeSolverId::Ros4, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_ode_solver_name(OdeSolverId id) noexcept
{
    switch (id) {
    case OdeSolverId::None: return "none";
    case OdeSolverId::BeNr: return "be_nr";
    case OdeSolverId::Bd: return "bd";
    case OdeSolverId::Ros4: return "ros4";
    }
    return {};
}

constexpr ParseResult<LinearSolverId> parse_linear_solver_id(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "none")) return {LinearSolverId::None, true, {}};
    if (ascii_iequals(value, "denselu") || ascii_iequals(value, "dense_lu"))
        return {LinearSolverId::DenseLu, true, {}};
    if (ascii_iequals(value, "sparseklu") || ascii_iequals(value, "sparse_klu"))
        return {LinearSolverId::SparseKlu, true, {}};
    if (ascii_iequals(value, "cudss") || ascii_iequals(value, "cu_dss"))
        return {LinearSolverId::CuDss, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_linear_solver_name(
    LinearSolverId id) noexcept
{
    switch (id) {
    case LinearSolverId::None: return "none";
    case LinearSolverId::DenseLu: return "denselu";
    case LinearSolverId::SparseKlu: return "sparseklu";
    case LinearSolverId::CuDss: return "cudss";
    }
    return {};
}

constexpr ParseResult<DiffusionIntegratorId> parse_diffusion_integrator_id(
    std::string_view value) noexcept
{
    if (ascii_iequals(value, "none"))
        return {DiffusionIntegratorId::None, true, {}};
    if (ascii_iequals(value, "rkl1"))
        return {DiffusionIntegratorId::Rkl1, true, {}};
    if (ascii_iequals(value, "rkl2"))
        return {DiffusionIntegratorId::Rkl2, true, {}};
    return {{}, false, "unknown registered policy"};
}

constexpr std::string_view canonical_diffusion_integrator_name(
    DiffusionIntegratorId id) noexcept
{
    switch (id) {
    case DiffusionIntegratorId::None: return "none";
    case DiffusionIntegratorId::Rkl1: return "rkl1";
    case DiffusionIntegratorId::Rkl2: return "rkl2";
    }
    return {};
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

/**
 * @file PolicyDescriptor.h
 * @brief Common policy registrations, names, requirements and binding visitors.
 *
 * The registry connects parsed choices to CPU/CUDA binding tags and exposes
 * network shape and feature requirements without importing numerical kernels.
 * Backend factories consume these registrations rather than maintaining separate
 * lists of physical models.
 */

#pragma once

#include "driver/dispatch/capability/ResolvedExecutionPlan.h"
#include "data/GlobalDefs.h"

#include <array>
#include <cstddef>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>

namespace arch::dispatch
{

enum class UnknownPolicyBehavior : std::uint8_t { Error };

template <class Id, UnknownPolicyBehavior Behavior, class... Registrations>
struct TypeList
{
    using id_type = Id;
    static constexpr UnknownPolicyBehavior unknown_behavior = Behavior;
};

template <class List>
struct ListSize;

template <class Id, UnknownPolicyBehavior Behavior, class... Registrations>
struct ListSize<TypeList<Id, Behavior, Registrations...>>
    : std::integral_constant<std::size_t, sizeof...(Registrations)> {};

template <class List>
inline constexpr std::size_t list_size_v = ListSize<List>::value;

struct AbsentBinding {};

#define ARCH_DECLARE_BINDINGS(NAME) \
    struct Cpu##NAME##Binding {}; \
    struct Cuda##NAME##Binding {}

ARCH_DECLARE_BINDINGS(Vl);
ARCH_DECLARE_BINDINGS(Sw);
ARCH_DECLARE_BINDINGS(Roe);
ARCH_DECLARE_BINDINGS(Hll);
ARCH_DECLARE_BINDINGS(Hllc);
ARCH_DECLARE_BINDINGS(Pcm);
ARCH_DECLARE_BINDINGS(Muscl);
ARCH_DECLARE_BINDINGS(Ppm);
ARCH_DECLARE_BINDINGS(MinMod);
ARCH_DECLARE_BINDINGS(Mc);
ARCH_DECLARE_BINDINGS(SuperBee);
struct CpuVanLeerLimiterBinding {};
struct CudaVanLeerLimiterBinding {};
ARCH_DECLARE_BINDINGS(Euler);
ARCH_DECLARE_BINDINGS(Rk2);
ARCH_DECLARE_BINDINGS(Rk3);
ARCH_DECLARE_BINDINGS(Ideal);
ARCH_DECLARE_BINDINGS(Helmholtz);
ARCH_DECLARE_BINDINGS(Tabular3D);
ARCH_DECLARE_BINDINGS(Tabular4D);
ARCH_DECLARE_BINDINGS(NoNetwork);
ARCH_DECLARE_BINDINGS(Aprox13);
ARCH_DECLARE_BINDINGS(Aprox19);
ARCH_DECLARE_BINDINGS(Aprox21);
ARCH_DECLARE_BINDINGS(Iso7);
ARCH_DECLARE_BINDINGS(NoOde);
ARCH_DECLARE_BINDINGS(BeNr);
ARCH_DECLARE_BINDINGS(Bd);
ARCH_DECLARE_BINDINGS(Ros4);
ARCH_DECLARE_BINDINGS(NoLinear);
ARCH_DECLARE_BINDINGS(DenseLu);
struct CpuSparseKluBinding {};
struct CudaCuDssBinding {};
ARCH_DECLARE_BINDINGS(NoDiffusion);
ARCH_DECLARE_BINDINGS(Rkl1);
ARCH_DECLARE_BINDINGS(Rkl2);

#undef ARCH_DECLARE_BINDINGS

struct VlPolicy {};
struct SwPolicy {};
struct RoePolicy {};
struct HllPolicy {};
struct HllcPolicy {};
struct PcmPolicy {};
struct MusclPolicy {};
struct PpmPolicy {};
struct MinModPolicy {};
struct McPolicy {};
struct SuperBeePolicy {};
struct VanLeerLimiterPolicy {};
struct EulerPolicy {};
struct Rk2Policy {};
struct Rk3Policy {};
struct IdealPolicy {};
struct HelmholtzPolicy {};
struct Tabular3DPolicy {};
struct Tabular4DPolicy {};
struct NoNetworkPolicy {};
struct Aprox13Policy {};
struct Aprox19Policy {};
struct Aprox21Policy {};
struct Iso7Policy {};
struct NoOdePolicy {};
struct BeNrPolicy {};
struct BdPolicy {};
struct Ros4Policy {};
struct NoLinearPolicy {};
struct DenseLuPolicy {};
struct SparseKluPolicy {};
struct CuDssPolicy {};
struct NoDiffusionPolicy {};
struct Rkl1Policy {};
struct Rkl2Policy {};

#define ARCH_DECLARE_CUSTOM_NETWORK(TAG, VALUE, NAME, TYPE) \
    struct Cpu##TAG##Binding {}; \
    struct TAG##Policy {};
ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_DECLARE_CUSTOM_NETWORK)
#undef ARCH_DECLARE_CUSTOM_NETWORK

#define ARCH_DECLARE_CUDA_CUSTOM_NETWORK(TAG, VALUE, NAME, TYPE) \
    struct Cuda##TAG##Binding {};
ARCH_FOR_EACH_CUDA_CUSTOM_NETWORK(ARCH_DECLARE_CUDA_CUSTOM_NETWORK)
#undef ARCH_DECLARE_CUDA_CUSTOM_NETWORK

template <class PolicyTag>
struct FluxPolicyMetadata
{
    static constexpr bool requires_composition_gamma = false;
};

template <>
struct FluxPolicyMetadata<SwPolicy>
{
    static constexpr bool requires_composition_gamma = true;
};

template <class PolicyTag>
struct EosPolicyMetadata
{
    static constexpr bool requires_external_table = false;
    static constexpr bool requires_species = false;
    static constexpr bool requires_stage_thermo_cache = false;
    static constexpr bool uses_tabular_source_fingerprint = false;
    static constexpr bool provides_composition_gamma = false;
    static constexpr bool provides_electron_chemical_potential = false;
};

template <>
struct EosPolicyMetadata<IdealPolicy>
{
    static constexpr bool requires_external_table = false;
    static constexpr bool requires_species = false;
    static constexpr bool requires_stage_thermo_cache = false;
    static constexpr bool uses_tabular_source_fingerprint = false;
    static constexpr bool provides_composition_gamma = true;
    static constexpr bool provides_electron_chemical_potential = false;
};

template <>
struct EosPolicyMetadata<HelmholtzPolicy>
{
    static constexpr bool requires_external_table = true;
    static constexpr bool requires_species = true;
    static constexpr bool requires_stage_thermo_cache = true;
    static constexpr bool uses_tabular_source_fingerprint = false;
    static constexpr bool provides_composition_gamma = false;
    static constexpr bool provides_electron_chemical_potential = true;
};

template <>
struct EosPolicyMetadata<Tabular3DPolicy>
{
    static constexpr bool requires_external_table = true;
    static constexpr bool requires_species = true;
    static constexpr bool requires_stage_thermo_cache = true;
    static constexpr bool uses_tabular_source_fingerprint = true;
    static constexpr bool provides_composition_gamma = false;
    static constexpr bool provides_electron_chemical_potential = false;
};

template <>
struct EosPolicyMetadata<Tabular4DPolicy> : EosPolicyMetadata<Tabular3DPolicy>
{
};

template <class PolicyTag>
struct NetworkPolicyMetadata
{
    static constexpr bool supports_nse = false;
    // Retained conservatively on weak-capable Timmes networks until a full
    // tabular weak-process closure audit replaces the fixed Scheme-A zeroing.
    static constexpr bool requires_electron_chemical_potential = false;
    static constexpr std::string_view nse_reason = "missing_nse_metadata";
};

template <>
struct NetworkPolicyMetadata<NoNetworkPolicy>
{
    static constexpr bool supports_nse = false;
    static constexpr bool requires_electron_chemical_potential = false;
    static constexpr std::string_view nse_reason = "burn_disabled";
};

#define ARCH_DECLARE_NSE_NETWORK_METADATA(TAG, REQUIRES_ETA) \
    template <> struct NetworkPolicyMetadata<TAG> { \
        static constexpr bool supports_nse = true; \
        static constexpr bool requires_electron_chemical_potential = REQUIRES_ETA; \
        static constexpr std::string_view nse_reason = "builtin_timmes"; \
    }
ARCH_DECLARE_NSE_NETWORK_METADATA(Aprox13Policy, false);
ARCH_DECLARE_NSE_NETWORK_METADATA(Aprox19Policy, true);
ARCH_DECLARE_NSE_NETWORK_METADATA(Aprox21Policy, true);
ARCH_DECLARE_NSE_NETWORK_METADATA(Iso7Policy, false);
#undef ARCH_DECLARE_NSE_NETWORK_METADATA

#ifdef ARCH_FOR_EACH_CUSTOM_NETWORK_NSE
#define ARCH_DECLARE_CUSTOM_NETWORK_METADATA(TAG, SUPPORTED, REASON) \
    template <> struct NetworkPolicyMetadata<TAG##Policy> { \
        static constexpr bool supports_nse = SUPPORTED; \
        static constexpr bool requires_electron_chemical_potential = false; \
        static constexpr std::string_view nse_reason = REASON; \
    };
ARCH_FOR_EACH_CUSTOM_NETWORK_NSE(ARCH_DECLARE_CUSTOM_NETWORK_METADATA)
#undef ARCH_DECLARE_CUSTOM_NETWORK_METADATA
#endif

// Plain generated metadata only: dispatch must not include reaction bodies.
template <class PolicyTag>
struct NetworkAuxiliaryState : std::integral_constant<std::size_t, 0> {};
#ifdef ARCH_FOR_EACH_CUSTOM_NETWORK_LAYOUT
#define ARCH_DECLARE_NETWORK_LAYOUT(TAG, SPECIES, AUXILIARY) \
    template <> struct NetworkAuxiliaryState<TAG##Policy> \
        : std::integral_constant<std::size_t, AUXILIARY> {};
ARCH_FOR_EACH_CUSTOM_NETWORK_LAYOUT(ARCH_DECLARE_NETWORK_LAYOUT)
#undef ARCH_DECLARE_NETWORK_LAYOUT
#endif

struct StaticRequirements
{
    int ghost_depth;
    StateLayoutRequirement state_layout;
    int minimum_cuda_cc_major;
    int minimum_cuda_cc_minor;
};

template <class PolicyTag>
struct PolicyRegistration;

#define ARCH_REGISTER_POLICY(TAG, ID_TYPE, ID_VALUE, DEFAULT_VALUE, CPU_BINDING, CUDA_BINDING, GHOST, LAYOUT, ...) \
    template <> struct PolicyRegistration<TAG> { \
        using IdType = ID_TYPE; \
        static constexpr ID_TYPE id = ID_VALUE; \
        inline static constexpr std::string_view names[] = {__VA_ARGS__}; \
        inline static constexpr std::string_view parse_names[] = {__VA_ARGS__}; \
        static constexpr bool is_default = DEFAULT_VALUE; \
        using CpuBinding = CPU_BINDING; \
        using CudaBinding = CUDA_BINDING; \
        static constexpr StaticRequirements requirements{GHOST, LAYOUT, 0, 0}; \
    }

ARCH_REGISTER_POLICY(VlPolicy, FluxId, FluxId::Vl, false, CpuVlBinding, CudaVlBinding,
                     0, StateLayoutRequirement::HydroConserved, "vl", "vanleer");
ARCH_REGISTER_POLICY(SwPolicy, FluxId, FluxId::Sw, false, CpuSwBinding, CudaSwBinding,
                     0, StateLayoutRequirement::HydroConserved, "sw", "stegerwarming");
ARCH_REGISTER_POLICY(RoePolicy, FluxId, FluxId::Roe, false, CpuRoeBinding, CudaRoeBinding,
                     0, StateLayoutRequirement::HydroConserved, "roe");
ARCH_REGISTER_POLICY(HllPolicy, FluxId, FluxId::Hll, false, CpuHllBinding, CudaHllBinding,
                     0, StateLayoutRequirement::HydroConserved, "hll");
ARCH_REGISTER_POLICY(HllcPolicy, FluxId, FluxId::Hllc, true, CpuHllcBinding, CudaHllcBinding,
                     0, StateLayoutRequirement::HydroConserved, "hllc");

ARCH_REGISTER_POLICY(PcmPolicy, ReconstructionId, ReconstructionId::Pcm, true,
                     CpuPcmBinding, CudaPcmBinding, 1,
                     StateLayoutRequirement::HydroConserved, "pcm", "donor_cell");
ARCH_REGISTER_POLICY(MusclPolicy, ReconstructionId, ReconstructionId::Muscl, false,
                     CpuMusclBinding, CudaMusclBinding, 2,
                     StateLayoutRequirement::HydroConserved, "plm", "muscl");
ARCH_REGISTER_POLICY(PpmPolicy, ReconstructionId, ReconstructionId::Ppm, false,
                     CpuPpmBinding, CudaPpmBinding, 3,
                     StateLayoutRequirement::HydroConserved, "ppm");

ARCH_REGISTER_POLICY(MinModPolicy, LimiterId, LimiterId::MinMod, true,
                     CpuMinModBinding, CudaMinModBinding, 0,
                     StateLayoutRequirement::HydroConserved, "minmod");
ARCH_REGISTER_POLICY(McPolicy, LimiterId, LimiterId::Mc, false,
                     CpuMcBinding, CudaMcBinding, 0,
                     StateLayoutRequirement::HydroConserved, "mc");
ARCH_REGISTER_POLICY(SuperBeePolicy, LimiterId, LimiterId::SuperBee, false,
                     CpuSuperBeeBinding, CudaSuperBeeBinding, 0,
                     StateLayoutRequirement::HydroConserved, "superbee");
ARCH_REGISTER_POLICY(VanLeerLimiterPolicy, LimiterId, LimiterId::VanLeer, false,
                     CpuVanLeerLimiterBinding, CudaVanLeerLimiterBinding, 0,
                     StateLayoutRequirement::HydroConserved, "vanleer");

ARCH_REGISTER_POLICY(EulerPolicy, TimeIntegratorId, TimeIntegratorId::Euler, false,
                     CpuEulerBinding, CudaEulerBinding, 0,
                     StateLayoutRequirement::HydroConserved, "euler", "rk1");
ARCH_REGISTER_POLICY(Rk2Policy, TimeIntegratorId, TimeIntegratorId::Rk2, true,
                     CpuRk2Binding, CudaRk2Binding, 0,
                     StateLayoutRequirement::HydroConserved, "rk2", "ssprk2");
ARCH_REGISTER_POLICY(Rk3Policy, TimeIntegratorId, TimeIntegratorId::Rk3, false,
                     CpuRk3Binding, CudaRk3Binding, 0,
                     StateLayoutRequirement::HydroConserved, "rk3", "ssprk3");

ARCH_REGISTER_POLICY(IdealPolicy, EosId, EosId::Ideal, true,
                     CpuIdealBinding, CudaIdealBinding, 0,
                     StateLayoutRequirement::HydroConserved, "ideal");
ARCH_REGISTER_POLICY(HelmholtzPolicy, EosId, EosId::Helmholtz, false,
                     CpuHelmholtzBinding, CudaHelmholtzBinding, 0,
                     StateLayoutRequirement::HydroConserved, "helmholtz");
template <> struct PolicyRegistration<Tabular3DPolicy> {
    using IdType = EosId;
    static constexpr EosId id = EosId::Tabular3D;
    inline static constexpr std::string_view names[]{"tabular3d"};
    inline static constexpr std::string_view parse_names[]{"tabular"};
    static constexpr bool is_default = false;
    using CpuBinding = CpuTabular3DBinding;
    using CudaBinding = CudaTabular3DBinding;
    static constexpr StaticRequirements requirements{
        0, StateLayoutRequirement::HydroConserved, 0, 0};
};
template <> struct PolicyRegistration<Tabular4DPolicy> {
    using IdType = EosId;
    static constexpr EosId id = EosId::Tabular4D;
    inline static constexpr std::string_view names[]{"tabular4d"};
    inline static constexpr std::array<std::string_view, 0> parse_names{};
    static constexpr bool is_default = false;
    using CpuBinding = CpuTabular4DBinding;
    using CudaBinding = CudaTabular4DBinding;
    static constexpr StaticRequirements requirements{
        0, StateLayoutRequirement::HydroConserved, 0, 0};
};

ARCH_REGISTER_POLICY(NoNetworkPolicy, NetworkId, NetworkId::None, true,
                     CpuNoNetworkBinding, CudaNoNetworkBinding, 0,
                     StateLayoutRequirement::None, "none");
ARCH_REGISTER_POLICY(Aprox13Policy, NetworkId, NetworkId::Aprox13, false,
                     CpuAprox13Binding, CudaAprox13Binding, 0,
                     StateLayoutRequirement::SpeciesMassFractions | StateLayoutRequirement::EnucDiagnostic,
                     "aprox13");
ARCH_REGISTER_POLICY(Aprox19Policy, NetworkId, NetworkId::Aprox19, false,
                     CpuAprox19Binding, CudaAprox19Binding, 0,
                     StateLayoutRequirement::SpeciesMassFractions | StateLayoutRequirement::EnucDiagnostic,
                     "aprox19");
ARCH_REGISTER_POLICY(Aprox21Policy, NetworkId, NetworkId::Aprox21, false,
                     CpuAprox21Binding, CudaAprox21Binding, 0,
                     StateLayoutRequirement::SpeciesMassFractions | StateLayoutRequirement::EnucDiagnostic,
                     "aprox21");
ARCH_REGISTER_POLICY(Iso7Policy, NetworkId, NetworkId::Iso7, false,
                     CpuIso7Binding, CudaIso7Binding, 0,
                     StateLayoutRequirement::SpeciesMassFractions | StateLayoutRequirement::EnucDiagnostic,
                     "iso7");

#define ARCH_REGISTER_CPU_ONLY_CUSTOM_NETWORK(TAG, VALUE, NAME, TYPE) \
    ARCH_REGISTER_POLICY(TAG##Policy, NetworkId, NetworkId::TAG, false, \
                         Cpu##TAG##Binding, AbsentBinding, 0, \
                         StateLayoutRequirement::SpeciesMassFractions | \
                             StateLayoutRequirement::EnucDiagnostic, \
                         NAME);
ARCH_FOR_EACH_CPU_ONLY_CUSTOM_NETWORK(
    ARCH_REGISTER_CPU_ONLY_CUSTOM_NETWORK)
#undef ARCH_REGISTER_CPU_ONLY_CUSTOM_NETWORK

#define ARCH_REGISTER_CUDA_CUSTOM_NETWORK(TAG, VALUE, NAME, TYPE) \
    ARCH_REGISTER_POLICY(TAG##Policy, NetworkId, NetworkId::TAG, false, \
                         Cpu##TAG##Binding, Cuda##TAG##Binding, 0, \
                         StateLayoutRequirement::SpeciesMassFractions | \
                             StateLayoutRequirement::EnucDiagnostic, \
                         NAME);
ARCH_FOR_EACH_CUDA_CUSTOM_NETWORK(ARCH_REGISTER_CUDA_CUSTOM_NETWORK)
#undef ARCH_REGISTER_CUDA_CUSTOM_NETWORK

ARCH_REGISTER_POLICY(NoOdePolicy, OdeSolverId, OdeSolverId::None, true,
                     CpuNoOdeBinding, CudaNoOdeBinding, 0,
                     StateLayoutRequirement::None, "none");
ARCH_REGISTER_POLICY(BeNrPolicy, OdeSolverId, OdeSolverId::BeNr, false,
                     CpuBeNrBinding, CudaBeNrBinding, 0,
                     StateLayoutRequirement::SpeciesMassFractions, "be_nr", "be-nr");
ARCH_REGISTER_POLICY(BdPolicy, OdeSolverId, OdeSolverId::Bd, false,
                     CpuBdBinding, CudaBdBinding, 0,
                     StateLayoutRequirement::SpeciesMassFractions, "bd");
ARCH_REGISTER_POLICY(Ros4Policy, OdeSolverId, OdeSolverId::Ros4, false,
                     CpuRos4Binding, CudaRos4Binding, 0,
                     StateLayoutRequirement::SpeciesMassFractions, "ros4");

ARCH_REGISTER_POLICY(NoLinearPolicy, LinearSolverId, LinearSolverId::None, true,
                     CpuNoLinearBinding, CudaNoLinearBinding, 0,
                     StateLayoutRequirement::None, "none");
ARCH_REGISTER_POLICY(DenseLuPolicy, LinearSolverId, LinearSolverId::DenseLu, false,
                     CpuDenseLuBinding, CudaDenseLuBinding, 0,
                     StateLayoutRequirement::SpeciesMassFractions, "denselu", "dense_lu");
#ifndef ARCH_HAS_KLU
#define ARCH_HAS_KLU 0
#endif
using CpuSparseKluBuildBinding = std::conditional_t<
    (ARCH_HAS_KLU != 0), CpuSparseKluBinding, AbsentBinding>;
ARCH_REGISTER_POLICY(SparseKluPolicy, LinearSolverId, LinearSolverId::SparseKlu, false,
                     CpuSparseKluBuildBinding, AbsentBinding, 0,
                     StateLayoutRequirement::SpeciesMassFractions, "sparseklu", "sparse_klu");
#ifndef ARCH_HAS_CUDSS_PROVIDER
#define ARCH_HAS_CUDSS_PROVIDER 0
#endif
using CudaCuDssProviderBinding = std::conditional_t<
    (ARCH_HAS_CUDSS_PROVIDER != 0), CudaCuDssBinding, AbsentBinding>;
ARCH_REGISTER_POLICY(CuDssPolicy, LinearSolverId, LinearSolverId::CuDss, false,
                     AbsentBinding, CudaCuDssProviderBinding, 0,
                     StateLayoutRequirement::SpeciesMassFractions, "cudss", "cu_dss");

ARCH_REGISTER_POLICY(NoDiffusionPolicy, DiffusionIntegratorId, DiffusionIntegratorId::None, true,
                     CpuNoDiffusionBinding, CudaNoDiffusionBinding, 0,
                     StateLayoutRequirement::None, "none");
ARCH_REGISTER_POLICY(Rkl1Policy, DiffusionIntegratorId, DiffusionIntegratorId::Rkl1, false,
                     CpuRkl1Binding, CudaRkl1Binding, 0,
                     StateLayoutRequirement::HydroConserved, "rkl1");
ARCH_REGISTER_POLICY(Rkl2Policy, DiffusionIntegratorId, DiffusionIntegratorId::Rkl2, false,
                     CpuRkl2Binding, CudaRkl2Binding, 0,
                     StateLayoutRequirement::HydroConserved, "rkl2");

#undef ARCH_REGISTER_POLICY

using FluxPolicies = TypeList<FluxId, UnknownPolicyBehavior::Error,
    VlPolicy, SwPolicy, RoePolicy, HllPolicy, HllcPolicy>;
using ReconstructionPolicies = TypeList<ReconstructionId, UnknownPolicyBehavior::Error,
    PcmPolicy, MusclPolicy, PpmPolicy>;
using LimiterPolicies = TypeList<LimiterId, UnknownPolicyBehavior::Error,
    MinModPolicy, McPolicy, SuperBeePolicy, VanLeerLimiterPolicy>;
using TimeIntegratorPolicies = TypeList<TimeIntegratorId, UnknownPolicyBehavior::Error,
    EulerPolicy, Rk2Policy, Rk3Policy>;
using EosPolicies = TypeList<EosId, UnknownPolicyBehavior::Error,
    IdealPolicy, HelmholtzPolicy, Tabular3DPolicy, Tabular4DPolicy>;
using NetworkPolicies = TypeList<NetworkId, UnknownPolicyBehavior::Error,
    NoNetworkPolicy, Aprox13Policy, Aprox19Policy, Aprox21Policy, Iso7Policy
#define ARCH_APPEND_CUSTOM_NETWORK_POLICY(TAG, VALUE, NAME, TYPE) \
    , TAG##Policy
    ARCH_FOR_EACH_CUSTOM_NETWORK(ARCH_APPEND_CUSTOM_NETWORK_POLICY)
#undef ARCH_APPEND_CUSTOM_NETWORK_POLICY
    >;
using OdeSolverPolicies = TypeList<OdeSolverId, UnknownPolicyBehavior::Error,
    NoOdePolicy, BeNrPolicy, BdPolicy, Ros4Policy>;
using LinearSolverPolicies = TypeList<LinearSolverId, UnknownPolicyBehavior::Error,
    NoLinearPolicy, DenseLuPolicy, SparseKluPolicy, CuDssPolicy>;
using DiffusionIntegratorPolicies = TypeList<DiffusionIntegratorId, UnknownPolicyBehavior::Error,
    NoDiffusionPolicy, Rkl1Policy, Rkl2Policy>;

struct PolicyCapabilities
{
    bool requires_composition_gamma = false;
    bool requires_external_table = false;
    bool requires_species = false;
    bool requires_stage_thermo_cache = false;
    bool uses_tabular_source_fingerprint = false;
    bool provides_composition_gamma = false;
    bool provides_electron_chemical_potential = false;
    bool requires_electron_chemical_potential = false;
};

template <class Id>
struct PolicyDescriptor
{
    Id id;
    std::string_view canonical_name;
    bool is_default;
    bool cpu_supported;
    bool cuda_supported;
    bool supports_nse;
    std::size_t auxiliary_equations;
    StaticRequirements requirements;
    std::string_view nse_reason;
    PolicyCapabilities capabilities{};
};

template <class Registration>
consteval auto describe_policy()
{
    using Data = PolicyRegistration<Registration>;
    return PolicyDescriptor<typename Data::IdType>{
        Data::id, Data::names[0], Data::is_default,
        !std::is_same_v<typename Data::CpuBinding, AbsentBinding>,
        !std::is_same_v<typename Data::CudaBinding, AbsentBinding>,
        NetworkPolicyMetadata<Registration>::supports_nse,
        NetworkAuxiliaryState<Registration>::value,
        Data::requirements,
        NetworkPolicyMetadata<Registration>::nse_reason,
        PolicyCapabilities{
            FluxPolicyMetadata<Registration>::requires_composition_gamma,
            EosPolicyMetadata<Registration>::requires_external_table,
            EosPolicyMetadata<Registration>::requires_species,
            EosPolicyMetadata<Registration>::requires_stage_thermo_cache,
            EosPolicyMetadata<Registration>::uses_tabular_source_fingerprint,
            EosPolicyMetadata<Registration>::provides_composition_gamma,
            EosPolicyMetadata<Registration>::provides_electron_chemical_potential,
            NetworkPolicyMetadata<Registration>::requires_electron_chemical_potential}};
}

template <class List>
struct DescriptorBuilder;

template <class Id, UnknownPolicyBehavior Behavior, class... Registrations>
struct DescriptorBuilder<TypeList<Id, Behavior, Registrations...>>
{
    static consteval auto make()
    {
        return std::array{describe_policy<Registrations>()...};
    }
};

template <class List>
consteval auto make_policy_descriptors()
{
    return DescriptorBuilder<List>::make();
}

/** Return the registered canonical spelling for one resolved policy id. */
template <class List>
constexpr std::string_view canonical_policy_name(
    typename List::id_type id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<List>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return descriptor.canonical_name;
    return {};
}

template <class T>
struct ParseResult
{
    T value{};
    bool ok = false;
    std::string_view error{};
};

constexpr char ascii_lower(char value) noexcept
{
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

constexpr bool ascii_iequals(std::string_view left, std::string_view right) noexcept
{
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (ascii_lower(left[i]) != ascii_lower(right[i])) return false;
    return true;
}

template <class Registration>
constexpr bool registration_matches(std::string_view value) noexcept
{
    for (std::string_view name : PolicyRegistration<Registration>::parse_names)
        if (ascii_iequals(value, name)) return true;
    return false;
}

template <class List>
struct PolicyParser;

template <class Id, UnknownPolicyBehavior Behavior, class... Registrations>
struct PolicyParser<TypeList<Id, Behavior, Registrations...>>
{
    static constexpr ParseResult<Id> parse(std::string_view value) noexcept
    {
        ParseResult<Id> result{};
        const bool matched = ([&] {
            if (registration_matches<Registrations>(value)) {
                result.value = PolicyRegistration<Registrations>::id;
                result.ok = true;
                return true;
            }
            return false;
        }() || ...);
        if (matched) return result;
        result.error = "unknown registered policy";
        return result;
    }
};

template <class List>
constexpr auto parse_registered_policy(std::string_view value) noexcept
{
    return PolicyParser<List>::parse(value);
}

template <class List, class Function>
bool visit_policy(typename List::id_type id, Function&& function)
{
    return []<class Id, UnknownPolicyBehavior Behavior, class... Registrations>(
               TypeList<Id, Behavior, Registrations...>, Id selected, Function&& visitor) {
        return ((PolicyRegistration<Registrations>::id == selected
                     ? (visitor.template operator()<Registrations>(), true)
                     : false) || ...);
    }(List{}, id, std::forward<Function>(function));
}

template <class List>
constexpr bool policy_id_registered(typename List::id_type id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<List>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return true;
    return false;
}

template <class List>
constexpr bool policy_cpu_supported(typename List::id_type id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<List>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return descriptor.cpu_supported;
    return false;
}

template <class List>
constexpr bool policy_cuda_supported(typename List::id_type id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<List>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return descriptor.cuda_supported;
    return false;
}

constexpr bool flux_requires_composition_gamma(FluxId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<FluxPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.requires_composition_gamma;
    return false;
}

constexpr bool eos_requires_external_table(EosId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.requires_external_table;
    return false;
}

constexpr bool eos_requires_species(EosId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.requires_species;
    return false;
}

constexpr bool eos_requires_stage_thermo_cache(EosId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.requires_stage_thermo_cache;
    return false;
}

constexpr bool eos_uses_tabular_source_fingerprint(EosId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.uses_tabular_source_fingerprint;
    return false;
}

constexpr bool eos_provides_composition_gamma(EosId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.provides_composition_gamma;
    return false;
}

constexpr bool eos_provides_electron_chemical_potential(EosId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.provides_electron_chemical_potential;
    return false;
}

constexpr bool eos_name_requires_external_table(std::string_view canonical_name) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<EosPolicies>();
    for (const auto& descriptor : descriptors)
        if (ascii_iequals(descriptor.canonical_name, canonical_name))
            return descriptor.capabilities.requires_external_table;
    return true;
}

constexpr bool network_requires_electron_chemical_potential(NetworkId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<NetworkPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return descriptor.capabilities.requires_electron_chemical_potential;
    return false;
}

constexpr bool network_supports_nse(NetworkId id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<NetworkPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return descriptor.supports_nse;
    return false;
}

inline std::string_view network_nse_reason(NetworkId id) noexcept
{
    // A metadata query needs no concrete-policy visitor. Keep the reason with
    // the same descriptors that provide NSE capability and avoid instantiating
    // nested generic lambdas in a non-template NVCC call site.
    constexpr auto descriptors = make_policy_descriptors<NetworkPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return descriptor.nse_reason;
    return "unknown_network";
}

// Auto is capability selection, not a second physical activation criterion.
// Resolve the host request once; the unchanged device view receives only the
// effective boolean and the user's common temperature/density thresholds.
inline void resolve_nse_request(BurnConfig& config, NetworkId network) noexcept
{
    if (config.nse_auto)
        config.use_nse = config.use_burn && network_supports_nse(network);
}

constexpr std::size_t network_ode_equations(NetworkId id, std::size_t species) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<NetworkPolicies>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id)
            return BurnLimits::equation_count(species, descriptor.auxiliary_equations);
    return std::numeric_limits<std::size_t>::max();
}

template <class List>
constexpr StaticRequirements static_requirements_for(typename List::id_type id) noexcept
{
    constexpr auto descriptors = make_policy_descriptors<List>();
    for (const auto& descriptor : descriptors)
        if (descriptor.id == id) return descriptor.requirements;
    return {};
}

inline ParseResult<ComputeBackend> parse_compute_backend(std::string_view value) noexcept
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
    const auto parsed = parse_registered_policy<LinearSolverPolicies>(value);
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
    if (ascii_iequals(value, "cartesian")) return {GeometryId::Cartesian, true, {}};
    if (ascii_iequals(value, "cylindrical")) return {GeometryId::Cylindrical, true, {}};
    if (ascii_iequals(value, "spherical")) return {GeometryId::Spherical, true, {}};
    return {{}, false, "unknown geometry"};
}

inline ParseResult<GravityId> parse_gravity(std::string_view value) noexcept
{
    if (ascii_iequals(value, "none")) return {GravityId::None, true, {}};
    if (ascii_iequals(value, "external")) return {GravityId::External, true, {}};
    if (ascii_iequals(value, "self")) return {GravityId::Self, true, {}};
    return {{}, false, "unknown gravity"};
}

inline ParseResult<BoundaryFeature> parse_boundary(std::string_view value) noexcept
{
    if (ascii_iequals(value, "periodic")) return {BoundaryFeature::Periodic, true, {}};
    if (ascii_iequals(value, "outflow") || ascii_iequals(value, "neumann")) return {BoundaryFeature::Outflow, true, {}};
    if (ascii_iequals(value, "reflect") || ascii_iequals(value, "reflecting"))
        return {BoundaryFeature::Reflecting, true, {}};
    if (ascii_iequals(value, "user") || ascii_iequals(value, "inflow") || ascii_iequals(value, "dirichlet"))
        return {BoundaryFeature::User, true, {}};
    return {BoundaryFeature::Unknown, false, "unknown boundary"};
}

// The public "tabular" registration selects its concrete EOS from the source.
// Non-tabular and unknown names must not inspect a table.
template <class TableRankResolver>
ParseResult<EosId> resolve_eos_policy(std::string_view name, TableRankResolver&& table_rank)
{
    auto eos = parse_registered_policy<EosPolicies>(name);
    if (!eos.ok || eos.value != EosId::Tabular3D) return eos;
    switch (table_rank()) {
    case 3: return eos;
    case 4: return {EosId::Tabular4D, true, {}};
    default: return {{}, false, "Tabular EOS rank must be 3 or 4"};
    }
}

template <class TableRankResolver>
ParseResult<ExecutionPlanRequest> resolve_execution_plan(
    const SimConfig& config, TableRankResolver&& table_rank,
    std::size_t = 0)
{
    ParseResult<ExecutionPlanRequest> result{};
    const auto flux = parse_registered_policy<FluxPolicies>(config.numerics.solver_name);
    const auto reconstruction = parse_registered_policy<ReconstructionPolicies>(
        config.numerics.reconstruction);
    const auto limiter = parse_registered_policy<LimiterPolicies>(config.numerics.limiter);
    const auto time = parse_registered_policy<TimeIntegratorPolicies>(
        config.numerics.time_integrator);
    if (!flux.ok || !reconstruction.ok || !limiter.ok || !time.ok) {
        result.error = "invalid hydro policy";
        return result;
    }
    result.value.flux = flux.value;
    result.value.reconstruction = reconstruction.value;
    result.value.limiter = limiter.value;
    result.value.time_integrator = time.value;

    const auto eos = resolve_eos_policy(config.physics.eos_type, table_rank);
    if (!eos.ok) { result.error = eos.error; return result; }
    result.value.eos = eos.value;

    if (!config.physics.burn.use_burn) {
        result.value.network = NetworkId::None;
        result.value.ode_solver = OdeSolverId::None;
        result.value.linear_solver = LinearSolverRequest::None;
    } else {
        const auto network = parse_registered_policy<NetworkPolicies>(
            config.physics.burn.network_name);
        const auto ode = parse_registered_policy<OdeSolverPolicies>(
            config.physics.burn.odeconfig.ode_solver);
        const auto linear = parse_linear_solver_request(
            config.physics.burn.odeconfig.linear_solver);
        if (!network.ok || network.value == NetworkId::None) {
            result.error = "unknown burn network";
            return result;
        }
        if (!ode.ok || ode.value == OdeSolverId::None) {
            result.error = "unknown ODE solver";
            return result;
        }
        if (!linear.ok || linear.value == LinearSolverRequest::None) {
            result.error = "unknown linear solver";
            return result;
        }
        result.value.network = network.value;
        result.value.ode_solver = ode.value;
        result.value.linear_solver = linear.value;
    }

    if (!config.physics.diffusion.use_diffusion) {
        result.value.diffusion_integrator = DiffusionIntegratorId::None;
    } else {
        const auto diffusion = parse_registered_policy<DiffusionIntegratorPolicies>(
            config.physics.diffusion.integrator);
        if (!diffusion.ok || diffusion.value == DiffusionIntegratorId::None) {
            result.error = "unknown diffusion integrator";
            return result;
        }
        result.value.diffusion_integrator = diffusion.value;
    }
    result.ok = true;
    return result;
}

inline ParseResult<ResolvedExecutionPlan> materialize_execution_plan(
    const ExecutionPlanRequest& request, ComputeBackend backend,
    std::size_t species_count) noexcept
{
    ParseResult<ResolvedExecutionPlan> result{};
    if (backend == ComputeBackend::Auto) {
        result.error = "linear solver materialization requires a concrete backend";
        return result;
    }

    result.value = {
        request.flux,
        request.reconstruction,
        request.limiter,
        request.time_integrator,
        request.eos,
        request.network,
        request.ode_solver,
        LinearSolverId::None,
        request.diffusion_integrator};

    switch (request.linear_solver) {
    case LinearSolverRequest::None:
        result.value.linear_solver = LinearSolverId::None;
        break;
    case LinearSolverRequest::Auto:
        result.value.linear_solver = BurnLimits::uses_compact_matrix(
                network_ode_equations(request.network, species_count))
            ? LinearSolverId::DenseLu
            : (backend == ComputeBackend::Cpu
                   ? LinearSolverId::SparseKlu
                   : LinearSolverId::CuDss);
        break;
    case LinearSolverRequest::DenseLu:
        result.value.linear_solver = LinearSolverId::DenseLu;
        break;
    case LinearSolverRequest::SparseKlu:
        result.value.linear_solver = LinearSolverId::SparseKlu;
        break;
    case LinearSolverRequest::CuDss:
        result.value.linear_solver = LinearSolverId::CuDss;
        break;
    default:
        result.error = "unknown linear solver request";
        return result;
    }
    result.ok = true;
    return result;
}

inline ParseResult<ExecutionRequirements> resolve_execution_requirements(
    const SimConfig& config, std::size_t species_count)
{
    ParseResult<ExecutionRequirements> result{};
    const auto geometry = parse_geometry(config.grid.geometry);
    const auto gravity = parse_gravity(config.physics.gravity.type);
    if (!geometry.ok) { result.error = geometry.error; return result; }
    if (!gravity.ok) { result.error = gravity.error; return result; }

    BoundaryFeatureMask boundaries = 0;
    const auto add_boundary = [&](std::string_view name) {
        const auto parsed = parse_boundary(name);
        if (!parsed.ok) return false;
        boundaries |= boundary_bit(parsed.value);
        return true;
    };
    if (!add_boundary(config.grid.x1l_boundary_type)
        || !add_boundary(config.grid.x1r_boundary_type)
        || (config.grid.dim >= 2
            && (!add_boundary(config.grid.x2l_boundary_type)
                || !add_boundary(config.grid.x2r_boundary_type)))
        || (config.grid.dim == 3
            && (!add_boundary(config.grid.x3l_boundary_type)
                || !add_boundary(config.grid.x3r_boundary_type)))) {
        result.error = "unknown boundary feature";
        return result;
    }

    const auto reconstruction = parse_registered_policy<ReconstructionPolicies>(
        config.numerics.reconstruction);
    if (!reconstruction.ok) { result.error = reconstruction.error; return result; }
    const int ghost_depth = static_requirements_for<ReconstructionPolicies>(
        reconstruction.value).ghost_depth;
    const bool burn = config.physics.burn.use_burn;
    const bool diffusion = config.physics.diffusion.use_diffusion;
    StateLayoutRequirement layout = StateLayoutRequirement::HydroConserved;
    if (species_count > 0) layout |= StateLayoutRequirement::SpeciesMassFractions;
    if (burn) layout |= StateLayoutRequirement::EnucDiagnostic;

    result.value = {
        config.grid.dim,
        config.grid.nblockx1,
        config.grid.nblockx2,
        config.grid.nblockx3,
        geometry.value,
        config.grid.nblockx1 > 1
            || (config.grid.dim >= 2 && config.grid.nblockx2 > 1)
            || (config.grid.dim == 3 && config.grid.nblockx3 > 1),
        config.amr.lrefinemax > 0,
        gravity.value,
        config.io.restart,
        burn,
        diffusion,
        burn && config.physics.burn.use_nse,
        diffusion && config.physics.diffusion.use_thermal_diffusion,
        diffusion && config.physics.diffusion.use_species_diffusion,
        diffusion && config.physics.diffusion.use_viscous_diffusion,
        species_count,
        ghost_depth,
        layout,
        boundaries};
    result.ok = true;
    return result;
}

} // namespace arch::dispatch

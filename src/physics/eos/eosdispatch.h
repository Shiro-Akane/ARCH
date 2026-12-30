/**
 * @file eosdispatch.h
 * @brief Selects and constructs the requested equation-of-state policy.
 *
 * Host construction binds species and table ownership before handing a
 * concrete policy to the caller. Cache identity includes ordered species
 * values and table file identity; thermodynamic evaluation remains in the
 * selected EOS implementation rather than being duplicated in the factory.
 */

#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "physics/eos/HelmEos.h"
#include "physics/eos/IdealGas.h"
#include "physics/eos/tabular/Tabular3DEOS.h"
#include "physics/eos/tabular/Tabular4DEOS.h"
#include "physics/eos/sources/TabularSource.h"
#include "physics/eos/eos.h"
#include "physics/eos/InspectionEosCache.h"

#include "core/files/FileFingerprint.h"
#include "core/files/InspectionSources.h"
#include "data/GlobalDefs.h"
#include "driver/dispatch/capability/ResolvedExecutionPlan.h"
#include "physics/species/Species.h"

int inspect_eos_table_rank(const std::string& path);

struct EOSDispatcher
{
    // Scoped thread-local bindings only; zero process-wide mutable table or
    // species caches survive outside an active runtime/preview/inspection scope.
    inline static thread_local arch::core::InspectionSources* inspection_sources = nullptr;
    inline static thread_local InspectionEosCache* inspection_cache = nullptr;
    static bool has_cache_scope() noexcept { return inspection_cache != nullptr; }
    class CacheScope {
        InspectionEosCache* previous_;
    public:
        explicit CacheScope(InspectionEosCache& cache) : previous_(inspection_cache) { inspection_cache = &cache; }
        ~CacheScope() { inspection_cache = previous_; }
        CacheScope(const CacheScope&) = delete;
        CacheScope& operator=(const CacheScope&) = delete;
    };
    class ConditionalCacheScope {
        InspectionEosCache owned_;
        std::optional<CacheScope> scope_;
    public:
        ConditionalCacheScope() {
            if (!has_cache_scope()) scope_.emplace(owned_);
        }
        ConditionalCacheScope(const ConditionalCacheScope&) = delete;
        ConditionalCacheScope& operator=(const ConditionalCacheScope&) = delete;
    };
    class InspectionScope {
        arch::core::InspectionSources sources_;
        arch::core::InspectionSources* previous_;
        ConditionalCacheScope cache_scope_;
    public:
        InspectionScope() : previous_(inspection_sources) { inspection_sources = &sources_; }
        ~InspectionScope() { inspection_sources = previous_; }
        InspectionScope(const InspectionScope&) = delete;
        InspectionScope& operator=(const InspectionScope&) = delete;
        void validate() const { sources_.validate(); }
    };
    static std::string inspected_source(const std::string& key, std::function<std::string()> read) {
        return inspection_sources ? inspection_sources->fingerprint(key, std::move(read)) : read();
    }

    template <typename Func, typename Eos>
    static void invoke_callback(Func&& func, Eos&& eos,
                                const std::string& loaded_table_sha256)
    {
        if constexpr (std::is_invocable_v<
                          Func&&, Eos&&, std::string_view>) {
            std::invoke(std::forward<Func>(func), std::forward<Eos>(eos),
                        std::string_view(loaded_table_sha256));
        } else {
            static_assert(std::is_invocable_v<Func&&, Eos&&>,
                          "EOS callback must accept the EOS, optionally "
                          "followed by its loaded table SHA-256");
            std::invoke(std::forward<Func>(func), std::forward<Eos>(eos));
        }
    }

    static std::string table_path(const SimConfig& config, const char* label)
    {
        std::string path = config.physics.eos_table_path;
        path.erase(std::remove(path.begin(), path.end(), '\"'), path.end());
        path.erase(std::remove(path.begin(), path.end(), '\''), path.end());
        if (path.empty())
            throw std::runtime_error(std::string(label)
                + " EOS requires 'eos_table_path' in .par file!");
        return path;
    }

    static std::string component_table_path(const SimConfig& config)
    {
        std::string path=config.physics.eos_helm_table_path;
        path.erase(std::remove(path.begin(),path.end(),'\"'),path.end());
        path.erase(std::remove(path.begin(),path.end(),'\''),path.end());
        return path.empty() ? default_tabular_helm_path : path;
    }

    // Unknown names have no policy. A requested table with an invalid source
    // raises the reader's diagnostic.
    static std::optional<arch::dispatch::EosId> configured_eos(const SimConfig& config);

    // Source declarations constrain coupling before either backend is built.
    // Existing undeclared normalized-table behavior remains unchanged.
    static void validate_coupling(const SimConfig& config,
        const TabularSourceInfo& source, bool requires_composition_gamma,
        bool requires_electron_chemical_potential = false);

    /**
     * @brief Visit the already-resolved EOS without parsing configuration.
     * A callback may accept a second `std::string_view`; it is the digest
     * bound to the loaded table owner, or empty for the ideal-gas policy.
     */
    template <typename Func>
    static void dispatch_eos(arch::dispatch::EosId eos_id,
                             const SimConfig& config,
                             const SpeciesManager& specs, Func&& func)
    {
        using arch::dispatch::EosId;
        InspectionEosCache transient_cache;
        InspectionEosCache& active_cache =
            inspection_cache ? *inspection_cache : transient_cache;
        if (!active_cache.announced) {
            active_cache.announced = true;
            std::cout << "[EOS Dispatch] Resolving EOS Policy: "
                      << config.physics.eos_type << std::endl;
        }

        switch (eos_id) {
        case EosId::Ideal: {
            IdealGas eos(config.physics.gamma, specs);
            invoke_callback(std::forward<Func>(func), eos, {});
            break;
        }
        case EosId::Helmholtz: {
            const std::string path = table_path(config, "Helmholtz");
            const std::string before = inspected_source(
                "helm:" + path, [path] { return arch::core::file_sha256(path); });
            const std::string key = "helm:" + path + ":coulomb:"
                + std::to_string(std::bit_cast<std::uint64_t>(
                    config.physics.eos_coulomb_mult));
            auto& owner = active_cache.owner<HelmEos>(
                key, before, specs,
                [&](const SpeciesManager* owned) {
                    return std::make_unique<HelmEos>(
                        path, owned, config.physics.eos_coulomb_mult);
                },
                [&] { return arch::core::file_sha256(path); });
            InspectionEosCache::HelmBinding binding(owner, specs);
            invoke_callback(std::forward<Func>(func), owner, before);
            break;
        }
        case EosId::Tabular3D: {
            const std::string path = table_path(config, "Tabular");
            const std::string helm_path = component_table_path(config);
            const std::string key = "tabular:" + std::to_string(path.size())
                + ":" + path + helm_path;
            const std::string before = inspected_source(
                key, [path, helm_path] {
                    return tabular_source_fingerprint(path, helm_path);
                });
            auto view = active_cache.view<Tabular3DEOS>(
                "3d:" + key, before, specs,
                [&](const SpeciesManager* owned) {
                    return std::make_unique<Tabular3DEOS>(path, owned, helm_path);
                },
                [&] { return tabular_source_fingerprint(path, helm_path); });
            invoke_callback(std::forward<Func>(func), view, before);
            break;
        }
        case EosId::Tabular4D: {
            const std::string path = table_path(config, "Tabular");
            const std::string helm_path = component_table_path(config);
            const std::string key = "tabular:" + std::to_string(path.size())
                + ":" + path + helm_path;
            const std::string before = inspected_source(
                key, [path, helm_path] {
                    return tabular_source_fingerprint(path, helm_path);
                });
            auto view = active_cache.view<Tabular4DEOS>(
                "4d:" + key, before, specs,
                [&](const SpeciesManager* owned) {
                    return std::make_unique<Tabular4DEOS>(path, owned, helm_path);
                },
                [&] { return tabular_source_fingerprint(path, helm_path); });
            invoke_callback(std::forward<Func>(func), view, before);
            break;
        }
        default:
            throw std::runtime_error("Unknown resolved EOS policy");
        }
    }

    /**
     * @brief Resolve a runtime EOS name and invoke a callback with its concrete policy.
     * The generic callback preserves compile-time EOS specialization after this
     * single runtime branch.
     */
    template <typename Func>
    static void dispatch_eos(const SimConfig &config, const SpeciesManager &specs, Func &&func)
    {
        const auto eos = configured_eos(config);
        if (!eos)
            throw std::runtime_error("Unknown EOS Type: " + config.physics.eos_type);
        dispatch_eos(*eos, config, specs, std::forward<Func>(func));
    }
};

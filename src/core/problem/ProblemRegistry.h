/**
 * @file ProblemRegistry.h
 * @brief Singleton factory for registering and creating simulation problems.
 * Implements the Factory Design Pattern to decouple problem implementation
 * from the main execution loop.
 * Workflow:
 * 1. Receive a registered case and resolved configuration.
 * 2. Run setup and convert case initial fields with shared helpers.
 * 3. Return a valid species registry and initial state to Driver.
 */

#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../../interface/ProblemGenerator.h"
#include "../config/CaseConfiguration.h"

namespace arch::preview {

inline constexpr unsigned line = 1u << 1;
inline constexpr unsigned plane = 1u << 2;
inline constexpr unsigned volume = 1u << 3;
inline constexpr unsigned all_dimensions = line | plane | volume;

// Explicit audited initialization domains owned by each registered case.
// SetupChecked remains authoritative for configuration-dependent restrictions.
struct InitialPreviewDomain {
    unsigned dimensions = 0;
    bool curved = false;
    bool uniform_state = false;

    constexpr bool supported() const noexcept { return dimensions != 0; }

    constexpr bool accepts(int dimension, std::string_view geometry) const noexcept {
        return dimension >= 1 && dimension <= 3 && (dimensions & (1u << dimension))
            && (geometry == "cartesian" || (curved
                && (geometry == "spherical" || geometry == "cylindrical")));
    }
};

struct GraphicalBindingCapability {
    std::string id;
    std::string kind;
};

struct CasePreviewDeclaration {
    InitialPreviewDomain domain{};
    int display_order = 1000;
    bool legacy_sampling = false;
    bool legacy_flat_capability = false;
    std::vector<int> supported_shock_directions;
    std::vector<std::string> traced_parameters;
    std::vector<GraphicalBindingCapability> graphical_bindings;
    std::function<void(const SimConfig&)> validate_support;
};

template <class T>
CasePreviewDeclaration DescribeRegisteredPreview() {
    if constexpr (requires { T::DescribePreview(); })
        return T::DescribePreview();
    else
        return {};
}

} // namespace arch::preview

/**
 * @brief Callback signature to instantiate a specific problem generator.
 * Returns a unique_ptr to ensure ownership transfer to the caller.
 */
using ProblemCreator = std::function<std::unique_ptr<ProblemGenerator>()>;

struct ProblemRegistration {
    std::string source_file, source_sha256;
    bool point_initialization = false;
    std::function<arch::config::CaseConfiguration(
        const arch::config::StandardInputResolution&)> configuration_declaration;
    arch::preview::CasePreviewDeclaration preview{};
};

class ProblemRegistry
{
public:
    /**
     * @brief Access the global singleton instance (Meyers' Singleton).
     * Guaranteed to be thread-safe in C++11 and later.
     */
    static ProblemRegistry &Get()
    {
        static ProblemRegistry instance;
        return instance;
    }

    /**
     * @brief Registers a new problem type with a unique string key.
     * Typically called by static initializers in problem-specific .cpp files.
     * @param name The unique identifier for the problem (e.g., "Sod", "Sedov").
     * @param creator The lambda/function to create the object.
     */
    void Register(const std::string &name, ProblemCreator creator, ProblemRegistration info = {})
    {
        creators_[name] = creator;
        registrations_[name] = std::move(info);
    }

    /**
     * @brief Instantiates a problem generator based on the provided name.
     * @param name The lookup key (usually from the input parameter file).
     * @return std::unique_ptr<ProblemGenerator> or nullptr if not found.
     */
    std::unique_ptr<ProblemGenerator> Create(const std::string &name)
    {
        const auto creator = creators_.find(name);
        if (creator == creators_.end())
            return nullptr; // Caller must check for validity!

        std::unique_ptr<ProblemGenerator> generator = creator->second();
        if (generator)
        {
            // The created case carries its own registration identity; the
            // caller never has to re-read registry-owned state.
            const auto registration = registrations_.find(name);
            if (registration != registrations_.end())
            {
                generator->BindRegistration(name, registration->second.source_file,
                                            registration->second.source_sha256);
            }
            else
            {
                generator->BindRegistration(name, {}, {});
            }
            generator->registered_case_id_ = name;
        }
        return generator;
    }

    // Registration names only: enumeration never constructs a case or calls Setup.
    std::vector<std::string> Names() const {
        std::vector<std::string> result;
        for (const auto& [name, creator] : creators_) result.push_back(name);
        return result;
    }

    arch::config::CaseConfiguration DescribeConfiguration(
        const std::string& name, const arch::config::StandardInputResolution& inputs) const {
        const auto* info = Registration(name);
        if (!info) throw std::invalid_argument("Unknown registered case: " + name);
        if (!info->configuration_declaration) return {};
        return info->configuration_declaration(inputs);
    }

    const ProblemRegistration* Registration(const std::string& name) const {
        const auto it = registrations_.find(name);
        return it == registrations_.end() ? nullptr : &it->second;
    }
private:
    std::map<std::string, ProblemRegistration> registrations_;
    /// Map connecting string keys (from inputs) to factory functions.
    std::map<std::string, ProblemCreator> creators_;

    // Private constructor/destructor for Singleton pattern
    ProblemRegistry() = default;
    ~ProblemRegistry() = default;

    // Delete copy/move semantics to enforce Singleton uniqueness
    ProblemRegistry(const ProblemRegistry &) = delete;
    ProblemRegistry &operator=(const ProblemRegistry &) = delete;
};

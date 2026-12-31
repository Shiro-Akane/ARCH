/**
 * @file ConfigurationInput.h
 * @brief Combine standard, registered case and auxiliary input before Setup.
 *
 * This analysis allocates only input records. It does not construct a model,
 * evaluate an EOS, allocate a mesh or establish simulation readiness.
 */
#pragma once

#include <algorithm>
#include <unordered_map>

#include "core/problem/ProblemRegistry.h"
#include "core/policy/HydroCase.h"
#include "core/config/RefinementSelection.h"

namespace arch::config {
struct ConfigurationInput {
    std::string case_id;
    // Exact parser bytes, captured only after successful case-aware loading.
    // Distinct from parsed tokens/resolved values; never reread from a path.
    bool raw_text_available = false;
    std::string raw_text;
    std::string case_source_file, case_source_sha256;
    ConfigurationPurpose purpose = ConfigurationPurpose::Evolution;
    // Filled only at successful loading; partial analysis must not demand a valid parser.
    std::map<std::string, std::string> raw_tokens;
    StandardInputResolution standard;
    std::optional<AmrConfig> refinement_selection;
    CaseConfiguration declaration;
    CaseInputResolution model;
    std::map<std::string, InputRecord> auxiliary;
    InputOwnershipResolution ownership;
    std::vector<ConfigInputDiagnostic> diagnostics;

    bool requirements_known() const {
        if (!model.declarations_complete || !ownership.complete) return false;
        for (const auto& [key, record] : standard.parameters)
            if (!record.requirement.value.has_value()) return false;
        for (const auto& [key, record] : model.parameters)
            if (!record.requirement.value.has_value()) return false;
        return true;
    }
    void RequireDeclaredInputs() const {
        if (!diagnostics.empty()) throw ConfigInputError(diagnostics);
        if (!requirements_known())
            throw ConfigInputError({{"", "INCOMPLETE_CONFIGURATION",
                "Configuration requirements or input consumers remain unresolved.", {}}});
    }
};

namespace input_detail {
inline void diagnose_case(ConfigurationInput& result, bool registered)
{
    const auto issue = dispatch::check_hydro_case(result.case_id, result.standard.hydro_model, registered);
    if (!issue.model_message.empty())
        for (auto& d : result.diagnostics)
            if (d.code == "HYDRO_MODEL_NOT_COMPILED") d.message = issue.model_message;
    if (!issue.code.empty())
        result.diagnostics.push_back({"case", issue.code, issue.message, {}});
    if (registered && !result.declaration.complete)
        result.diagnostics.push_back({"case", "INCOMPLETE_CASE_DECLARATION",
            "The registered case has not declared all configuration consumers.", {}});
}
} // namespace input_detail

inline ConfigurationInput AnalyzeConfigurationInput(
    const ConfigParser& parser, const std::string& case_id,
    ConfigurationPurpose purpose = ConfigurationPurpose::Evolution) {
    ConfigurationInput result;
    result.case_id = case_id;
    result.purpose = purpose;
    InputContext context;
    context.purpose = purpose;
    result.standard = ResolveStandardInput(parser, context);
    const auto& registry = ProblemRegistry::Get();
    const auto* registration = registry.Registration(case_id);
    if (registration) {
        result.case_source_file = registration->source_file;
        result.case_source_sha256 = registration->source_sha256;
        result.declaration = registry.DescribeConfiguration(case_id, result.standard);
        context = result.declaration.consumers;
        context.purpose = purpose;
        result.standard = ResolveStandardInput(parser, context, result.declaration.standard_values);
        // Re-evaluate consumer conditions with model-provided switches resolved.
        // Values themselves must be stable; do not silently chase a declaration
        // which invents a different source/value on each pass.
        const auto completed = registry.DescribeConfiguration(case_id, result.standard);
        if (completed.standard_values != result.declaration.standard_values) {
            result.standard.diagnostics.push_back({"case", "UNSTABLE_MODEL_PROVISION",
                "Model-provided values changed while resolving their consumers.", {}});
        } else {
            result.declaration = completed;
            context = completed.consumers;
            context.purpose = purpose;
            result.standard = ResolveStandardInput(parser, context, completed.standard_values);
        }
        if (!result.declaration.standard_values.empty()
            && (result.case_source_file.empty() || result.case_source_sha256.empty()))
            result.standard.diagnostics.push_back({"case", "MISSING_MODEL_SOURCE",
                "Model-provided inputs require registered source identity.", {}});
        result.model = ResolveCaseInput(parser, result.declaration);
        result.ownership = ResolveInputOwnership(parser, result.declaration, {"log_dir"});
    }
    // Resolve only known selection inputs, without a mesh, model or species
    // registry. All loading/inspection entries receive the same diagnostic.
    const auto* indicators = input_detail::get<std::string>(result.standard, "refine_var");
    const auto* burn = input_detail::get<bool>(result.standard, "use_burn");
    const auto* x1 = input_detail::get<int>(result.standard, "nblockx1");
    const auto* x2 = input_detail::get<int>(result.standard, "nblockx2");
    const auto* x3 = input_detail::get<int>(result.standard, "nblockx3");
    const auto* geometry = input_detail::get<std::string>(result.standard, "geometry");
    if (indicators && burn && geometry && x1 && x2 && x3 && *x1 > 0
        && *x2 >= 0 && *x3 >= 0 && !(*x3 > 0 && *x2 == 0)) {
        AmrConfig selection;
        selection.refine_var = *indicators;
        if (const auto* target=input_detail::get<double>(result.standard,"jeans_cells"))
            selection.jeans_cells=*target;
        const auto* gravity=input_detail::get<std::string>(result.standard,"gravity_type");
        const auto* backend=input_detail::get<std::string>(result.standard,"compute_backend");
        try {
            ResolveRefinementSelection(selection, *x3 > 0 ? 3 : *x2 > 0 ? 2 : 1, *burn, false,
                gravity && *gravity=="self",backend && SupportsJeansBackend(*backend,*geometry),*geometry,
                result.standard.hydro_model == dispatch::HydroModelId::Srhd);
            result.refinement_selection = std::move(selection);
        } catch (const std::invalid_argument& error) {
            auto& record = result.standard.parameters.at("refine_var");
            result.standard.diagnostics.push_back({"refine_var", "INVALID_REFINEMENT_SELECTION",
                error.what(), record.locations});
            record.state = InputState::Invalid;
            record.resolved.reset();
            record.source.reset();
            record.source_evidence.reset();
        }
    }
    if (result.standard.hydro_model == dispatch::HydroModelId::Srhd) {
        const auto* gravity = input_detail::get<std::string>(result.standard, "gravity_type");
        if (gravity && (dispatch::ascii_iequals(*gravity, "self") || dispatch::ascii_iequals(*gravity, "external")))
            result.standard.diagnostics.push_back({"gravity_type", "SRHD_GRAVITY_CONFLICT",
                "Case '" + case_id + "' selects gravity_type=" + *gravity
                + ". SRHD supports only flat, gravity-free 1D Cartesian cases. "
                  "Keep hydro_model=newtonian for this case or choose a supported gravity-free input.",
                parser.Locations("gravity_type")});
    }
    result.diagnostics = result.standard.diagnostics;
    input_detail::diagnose_case(result, registration != nullptr);

    // The main logging owner derives its directory from out_dir when absent.
    InputRecord log;
    log.requirement = {false, {}};
    log.locations = parser.Locations("log_dir");
    if (log.locations.size() > 1) log.state = InputState::Duplicate;
    else if (parser.HasKey("log_dir")) {
        log.state = InputState::Present;
        log.parsed = parser.GetString("log_dir", "");
        log.resolved = log.parsed;
        log.source = InputValueSource::Input;
    } else if (const auto* directory = input_detail::get<std::string>(result.standard, "out_dir")) {
        log.resolved = *directory;
        log.source = InputValueSource::Derived;
        log.source_evidence = InputSourceEvidence{"main:log-output-directory", {"out_dir"}};
    }
    result.auxiliary.emplace("log_dir", std::move(log));

    // The parser and case layer can both diagnose one repeated key. Preserve
    // all source positions while emitting one diagnostic for the same key/code.
    std::unordered_map<std::string, std::vector<std::size_t>> indices_by_key;
    indices_by_key.reserve(result.diagnostics.size()
                           + result.model.diagnostics.size()
                           + result.ownership.diagnostics.size());
    for (std::size_t index = 0; index < result.diagnostics.size(); ++index)
        indices_by_key[result.diagnostics[index].key].push_back(index);
    const auto append = [&](const ConfigInputDiagnostic& diagnostic) {
        auto& bucket = indices_by_key[diagnostic.key];
        auto match = std::find_if(bucket.begin(), bucket.end(),
            [&](std::size_t index) {
                const auto& item = result.diagnostics[index];
                return item.code == diagnostic.code
                    && (item.code == "DUPLICATE_PARAMETER" || item.message == diagnostic.message);
            });
        if (match == bucket.end()) {
            bucket.push_back(result.diagnostics.size());
            result.diagnostics.push_back(diagnostic);
        } else {
            auto& target = result.diagnostics[*match];
            for (const auto& key : diagnostic.related_keys)
                if (std::find(target.related_keys.begin(), target.related_keys.end(), key) == target.related_keys.end())
                    target.related_keys.push_back(key);
            for (const auto& location : diagnostic.locations) {
                const auto same = [&](const auto& item) {
                    return item.source == location.source && item.line == location.line
                        && item.column == location.column && item.end_column == location.end_column;
                };
                if (std::none_of(target.locations.begin(), target.locations.end(), same))
                    target.locations.push_back(location);
            }
        }
    };
    for (const auto& diagnostic : result.model.diagnostics) append(diagnostic);
    for (const auto& diagnostic : result.ownership.diagnostics) append(diagnostic);
    return result;
}
} // namespace arch::config

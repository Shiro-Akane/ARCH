/**
 * @file ParameterMetadata.cpp
 * @brief Publish names, types and provenance for recognized configuration parameters.
 *
 * Workflow:
 * 1. Accept a bounded, verified request at the read-only API boundary.
 * 2. Publish names, types and provenance for recognized configuration parameters.
 * 3. Return typed evidence or an explicit error; do not start the simulation Driver.
 */

#include <cmath>

#include "api/configuration/ParameterMetadata.h"
#include "core/problem/ProblemRegistry.h"

namespace arch::api {
namespace {
using detail::Json;
/** Serialize one observed case parameter value. */
Json value(const preview::ParameterValue &v) {
    return std::visit([](const auto &item) { return Json(item); }, v);
}
/** Create a compact diagnostic annotation for a case parameter. */
Json note(const char *code, const char *message) {
    return Json::object({{"severity", "warning"}, {"code", code}, {"message", message}});
}
/** Report range evidence collected for an axis-position parameter. */
Json constraints(const preview::AxisPosition &p) {
    return Json::object({{"min", p.min}, {"max", p.max},
        {"minInclusive", p.min_inclusive}, {"maxInclusive", p.max_inclusive}});
}
/** Reject nonfinite or reversed case parameter bounds. */
bool valid_bounds(const preview::AxisPosition &p) {
    return std::isfinite(p.min) && std::isfinite(p.max) && p.min < p.max;
}
} // namespace

/** Attach observed case parameter metadata to the inspection result. */
void PublishParameterMetadata(Json &response, const preview::ParameterReadTrace &trace,
                              const std::vector<preview::AxisPosition> &positions,
                              bool preview_succeeded) {
    auto parameters = Json::array();
    auto bindings = Json::array();
    for (const auto &[key, read] : trace.reads()) {
        auto diagnostics = Json::array();
        if (read.ambiguous)
            diagnostics.push(note("AMBIGUOUS_PARAMETER_READ", "Different reads cannot be represented by one effective value."));
        else if (read.source == "unknown")
            diagnostics.push(note("PARAMETER_SOURCE_UNKNOWN", "The read value cannot be attributed to the parsed input."));
        else if (read.reason == "parse-failure")
            diagnostics.push(note("PARAMETER_DEFAULT_FALLBACK", "The existing reader used its default after the token could not be read as the requested type."));
        auto parameter = Json::object({{"key", key}, {"type", read.ambiguous ? Json() : Json(read.type)},
            {"explicitValue", !read.ambiguous && read.explicit_value ? value(*read.explicit_value) : Json()},
            {"effectiveValue", read.ambiguous ? Json() : value(read.effective_value)},
            {"defaultValue", read.ambiguous ? Json() : value(read.default_value)},
            {"valueSource", read.ambiguous ? "unknown" : read.source},
            {"sourceReason", read.ambiguous ? Json("ambiguous-reads") : read.reason.empty() ? Json() : Json(read.reason)},
            {"unit", Json()}, {"description", Json()}, {"diagnostics", diagnostics}});
        parameter["readCount"] = std::int64_t(read.read_count);
        const auto evidence = trace.units.find(key);
        const bool scalar = read.type != "string" && read.type != "bool";
        parameter["unitEvidence"] = Json::object({{"status", scalar ? "uncovered" : "not-applicable"},
            {"basis", Json()}, {"automaticInference", false}});
        if (evidence != trace.units.end()) {
            const auto& unit = evidence->second;
            if (unit.basis == "core-composition-input-before-normalization")
                parameter["valueStage"] = "input-before-floor-and-normalization";
            parameter["unit"] = unit.conflict ? Json() : Json(unit.unit);
            parameter["unitEvidence"] = Json::object({{"status", unit.conflict ? "conflict" : unit.unit == "1" ? "dimensionless" : "known"},
                {"basis", unit.basis}, {"automaticInference", false}});
            if (unit.conflict) parameter["diagnostics"].push(note("UNIT_EVIDENCE_CONFLICT", "Conflicting dimensional evidence; no unit is published."));
        }
        if (read.raw_value) parameter["rawValue"] = *read.raw_value;
        for (const auto &position : positions) {
            if (position.parameter_key != key || !valid_bounds(position)) continue;
            parameter["constraints"] = constraints(position);
            if (evidence == trace.units.end()) {
            parameter["unit"] = "cm";
            parameter["unitEvidence"] = Json::object({{"status", "known"},
                {"basis", "explicit-cartesian-axis-binding"}, {"axis", position.axis},
                {"automaticInference", false}});
            }
            const auto *effective = std::get_if<double>(&read.effective_value);
            if (!preview_succeeded || read.ambiguous || read.source == "unknown" || !effective
                || !std::isfinite(position.coordinate) || position.coordinate != *effective
                || position.outside(position.coordinate)) continue;
            bindings.push(Json::object({{"id", position.id}, {"parameterKey", key},
                {"kind", "axis-position"}, {"axis", position.axis}, {"coordinate", position.coordinate},
                {"min", position.min}, {"max", position.max},
                {"minInclusive", position.min_inclusive}, {"maxInclusive", position.max_inclusive},
                {"clamping", "none"}, {"invalidBehavior", "retain-input-and-report"}, {"editable", true}}));
        }
        parameters.push(std::move(parameter));
    }
    response["parameterMetadata"] = Json::object({{"version", "1"},
        {"coverage", "observed-case-setup-reads"}, {"complete", false}, {"parameters", parameters}});
    response["graphicalBindings"] = Json::object({{"version", "1"}, {"items", bindings}});
}

detail::Json ParameterExtensionCapabilities() {
    auto metadata_cases = Json::array();
    auto binding_cases = Json::array();
    const auto &registry = ProblemRegistry::Get();
    for (const auto &name : registry.Names()) {
        const auto *registration = registry.Registration(name);
        if (!registration) continue;
        if (!registration->preview.traced_parameters.empty()) {
            auto keys = Json::array();
            for (const auto &key : registration->preview.traced_parameters)
                keys.push(key);
            metadata_cases.push(Json::object({{"caseId", name}, {"keys", keys}}));
        }
        if (!registration->preview.graphical_bindings.empty()) {
            auto ids = Json::array();
            auto kinds = Json::array();
            for (const auto &binding : registration->preview.graphical_bindings) {
                ids.push(binding.id);
                kinds.push(binding.kind);
            }
            binding_cases.push(Json::object({{"caseId", name}, {"ids", ids}, {"kinds", kinds}}));
        }
    }
    return Json::object({
        {"parameterMetadata", Json::object({{"version", "1"}, {"complete", false},
            {"coverage", "observed-case-setup-reads"},
            {"cases", metadata_cases}})},
        {"graphicalBindings", Json::object({{"version", "1"},
            {"cases", binding_cases}})}
    });
}
} // namespace arch::api

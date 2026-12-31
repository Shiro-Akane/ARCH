/**
 * @file ExecutionPreflight.cpp
 * @brief Expose production Setup and backend resolution as a Run preparation query.
 */
#include "api/ExecutionPreflight.h"

#include "api/protocol/LogCapture.h"
#include "api/protocol/Response.h"
#include "api/protocol/RequestInput.h"
#include "api/resources/WorkerLimits.h"
#include "core/config/RuntimeParams.h"
#include "core/files/FileFingerprint.h"
#include "core/problem/ProblemRegistry.h"
#include "driver/dispatch/ExecutionPreflight.h"
#include "physics/boundary/UserBoundary.h"

namespace arch::api {
namespace {
using detail::Json;

Json response_envelope(const PreviewRequest& request)
{
    return Json::object({{"schemaVersion", contract::schema_version},
        {"kind", "execution-preflight"}, {"version", "1"}, {"status", "error"},
        {"identity", Json::object({{"caseId", request.case_id},
            {"configRevision", core::string_sha256(request.config_text)},
            {"requestId", request.request_id}})},
        {"data", Json()},
        {"execution", Json::object({{"meshConstruction", "not_executed"},
            {"timeStepping", "not_executed"}})},
        {"diagnostics", Json::array()}});
}

const char* backend_name(dispatch::ComputeBackend backend)
{
    switch (backend) {
    case dispatch::ComputeBackend::Cpu: return "cpu";
    case dispatch::ComputeBackend::Cuda: return "cuda";
    case dispatch::ComputeBackend::Auto: return "auto";
    }
    throw std::logic_error("invalid backend id");
}

PreviewResponse serialize(Json& out, int code)
{
    auto response = SerializePreviewResponse(out, code);
    if (response.exit_code != 0) response.exit_code = 3;
    return response;
}

Json backend_diagnostic(const dispatch::BackendSelectionError& error)
{
    using Code = dispatch::BackendCapabilityCode;
    auto result = Json::object({{"severity", "error"}, {"message", error.what()}});
    const auto build_option = [&](const char* code, const char* key, const char* option) {
        result["code"] = code;
        result["parameterKey"] = key;
        result["remediation"] = Json::object({{"option", option}, {"value", "ON"}});
    };
    switch (error.code) {
    case Code::BuildDisabled:
        build_option("CUDA_NOT_BUILT", "compute_backend", "ARCH_ENABLE_CUDA");
        break;
    case Code::SrhdCudaNotCompiled:
        build_option("SRHD_CUDA_NOT_BUILT", "compute_backend", "ARCH_ENABLE_SRHD_CUDA");
        break;
    case Code::SparseKluBuildUnavailable:
        build_option("KLU_NOT_BUILT", "linear_solver", "ARCH_ENABLE_KLU");
        break;
    case Code::CuDssProviderUnavailable:
        build_option("CUDSS_NOT_BUILT", "linear_solver", "ARCH_ENABLE_CUDSS");
        break;
    case Code::RuntimeUnavailable:
        result["code"] = "CUDA_RUNTIME_UNAVAILABLE";
        result["parameterKey"] = "cuda_device";
        break;
    case Code::CuDssRuntimeUnavailable:
        result["code"] = "CUDSS_RUNTIME_UNAVAILABLE";
        result["parameterKey"] = "linear_solver";
        break;
    default:
        result["code"] = "BACKEND_SELECTION_FAILED";
    }
    return result;
}
} // namespace

PreviewResponse ExecutionPreflightInputError(
    const PreviewRequest& request, const std::string& message)
{
    auto out = response_envelope(request);
    // Invalid byte sequences cannot be represented as JSON identifiers. Keep
    // each valid identity field and the hash of the exact configuration bytes.
    if (!detail::ValidUtf8(request.case_id)) out["identity"]["caseId"] = "";
    if (!detail::ValidUtf8(request.request_id)) out["identity"]["requestId"] = "";
    out["diagnostics"].push(Json::object({{"severity", "error"},
        {"code", "INVALID_REQUEST"}, {"message", message}}));
    return serialize(out, 3);
}

PreviewResponse CheckExecutionPreflight(const PreviewRequest& request)
{
    detail::CaptureLogs logs;
    auto out = response_envelope(request);
    int code = 3;
    try {
        ExecutionPreflightLimits limits;
        auto config = RuntimeParams::LoadText(request.config_text, request.case_id,
            arch::config::ConfigurationPurpose::Evolution);
        auto problem = ProblemRegistry::Get().Create(request.case_id);
        if (!problem) throw std::invalid_argument("Case is not registered in this binary");
        SpeciesManager species;
        const auto prepared = problem->SetupChecked(config, species);
        SimConfig effective = prepared.config();
        (void)dispatch::ResolveEvolutionBoundaries(*problem, effective);
        dispatch::StartupOrder order;
        const auto ready = dispatch::ResolveExecutionPreflight(
            effective, prepared.species(), order);
        dispatch::ReportNseSelection(effective, ready.plan);
        out["data"] = Json::object({
            {"hydroModel", std::string(dispatch::canonical_hydro_model_name(ready.plan.hydro_model))},
            {"requestedBackend", backend_name(ready.backend.requested_backend)},
            {"diffusionIntegrator",std::string(dispatch::canonical_diffusion_integrator_name(
                ready.plan.diffusion_integrator))},
            {"resolvedBackend", backend_name(ready.backend.resolved_backend)},
            {"linearSolver", std::string(dispatch::canonical_policy_name<
                dispatch::LinearSolverPolicies>(ready.plan.linear_solver))},
            {"fallbackReason", ready.backend.fallback_reason}});
        if (ready.plan.diffusion_integrator == dispatch::DiffusionIntegratorId::SrHeatRk2)
            out["data"]["heatRelaxationSeconds"] = effective.physics.diffusion.sr_heat_relaxation_time;
        out["status"] = "ok";
        code = 0;
    } catch (const dispatch::BackendSelectionError& error) {
        out["diagnostics"].push(backend_diagnostic(error));
    } catch (const ConfigInputError& error) {
        // Preserve Core's parameter-specific remediation before any case setup.
        // Leave room in Studio's 128-entry envelope for truncation and two logs.
        constexpr std::size_t limit = 125;
        for (std::size_t i = 0; i < error.diagnostics.size() && i < limit; ++i) {
            const auto& d = error.diagnostics[i];
            out["diagnostics"].push(Json::object({{"severity", "error"},
                {"code", d.code}, {"parameterKey", d.key.empty() ? Json() : Json(d.key)},
                {"message", d.message}}));
        }
        if (error.diagnostics.size() > limit)
            out["diagnostics"].push(Json::object({{"severity", "warning"},
                {"code", "DIAGNOSTICS_TRUNCATED"},
                {"message", "More input errors were found. Run --inspect-config for the full list."}}));
    } catch (const std::exception& error) {
        out["diagnostics"].push(Json::object({{"severity", "error"},
            {"code", "RUN_PREFLIGHT_FAILED"}, {"message", error.what()}}));
    }
    if (!logs.info.text.empty())
        out["diagnostics"].push(Json::object({{"severity", "info"},
            {"code", "CORE_LOG"}, {"message", logs.info.message()}}));
    if (!logs.warning.text.empty())
        out["diagnostics"].push(Json::object({{"severity", "warning"},
            {"code", "CORE_LOG"}, {"message", logs.warning.message()}}));
    return serialize(out, code);
}
} // namespace arch::api

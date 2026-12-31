/** The executable model set has one owner, independent of public header layout. */
#include "core/policy/HydroModel.h"
#include "core/policy/HydroCase.h"

namespace arch::dispatch {

HydroCase hydro_case(std::string_view id) noexcept
{
    struct Builtin {
        std::string_view id;
        HydroCase profile;
    };
    static constexpr Builtin cases[] = {
#include "BuiltinHydroCases.inc"
        {{}, HydroCase::Unlisted}
    };
    for (const auto& item : cases)
        if (item.id == id) return item.profile;
    return HydroCase::Unlisted;
}

// A solver can be missing at the same time as an initial-state contract.
// Make the proposed build applicable to the exact case and requested model.
HydroCaseAdvice check_hydro_case(const std::string& id, HydroModelId model, bool registered)
{
    const auto profile = hydro_case(id);
    if (profile == HydroCase::Newtonian && model == HydroModelId::Srhd) {
        HydroCaseAdvice issue{"CASE_HYDRO_MODEL_CONFLICT",
            "Built-in case '" + id + "' has no SRHD initial-state contract. "
            "Use hydro_model=newtonian with a Newtonian binary, or select a supported SRHD case.", {}};
        if (!hydro_model_available(model))
            issue.model_message = "Rebuilding alone cannot enable SRHD for '" + id + "'. "
                "The following instructions apply only to compatible cases. "
                + std::string(hydro_model_error_message(model));
        return issue;
    }

    // Wave fixtures are compiled with SRHD. Their Newtonian limit needs
    // the fixture and the Newtonian solver in the same executable.
    if (profile == HydroCase::Wave && model == HydroModelId::Newtonian
        && (!registered || !hydro_model_available(model))) {
        const auto help = "Using '" + id + "' with hydro_model=newtonian requires BOTH. "
            "The case is included with SRHD and the solver is Newtonian. From the source root, "
            "run cmake -S . -B build -DARCH_HYDRO_MODELS=BOTH then cmake --build build --target ARCH. "
            "Use your build directory after -B and --build.";
        if (registered) return {{}, {}, help};
        return {"CASE_NOT_COMPILED", help, {}};
    }

    if (registered) return {};
    std::string_view help;
    if (profile == HydroCase::Newtonian)
        help = hydro_model_error_message(HydroModelId::Newtonian);
    else if (profile == HydroCase::Wave)
        help = hydro_model_error_message(HydroModelId::Srhd);
    if (help.empty())
        return {"UNKNOWN_CASE", "No case is registered under the supplied case ID: " + id
            + ". Check the spelling and run ARCH --list-cases.", {}};

    // Keep both API codes when a single rebuild fixes both missing entries.
    if (model == HydroModelId::Unknown)
        help = "Correct hydro_model first, then check the selected case again.";
    else if (!hydro_model_available(model))
        help = "The hydro_model rebuild also restores this case.";
    return {"CASE_NOT_COMPILED", "Built-in case '" + id + "' was excluded by ARCH_HYDRO_MODELS. "
        + std::string(help), {}};
}

bool hydro_model_available(HydroModelId id) noexcept
{
    switch (id) {
    case HydroModelId::Newtonian: return ARCH_REGISTER_NEWTONIAN;
    case HydroModelId::Srhd: return ARCH_REGISTER_SRHD;
    default: return false;
    }
}

bool srhd_cuda_available() noexcept
{
#if defined(ARCH_REGISTER_SRHD_CUDA) && ARCH_REGISTER_SRHD_CUDA
    return true;
#else
    return false;
#endif
}

std::string_view hydro_model_error_code(HydroModelId id) noexcept
{
    if (hydro_model_available(id)) return {};
    return canonical_hydro_model_name(id).empty()
        ? "UNKNOWN_HYDRO_MODEL" : "HYDRO_MODEL_NOT_COMPILED";
}

std::string_view hydro_model_error_message(HydroModelId id) noexcept
{
    if (hydro_model_available(id)) return {};
    if (id == HydroModelId::Srhd)
        return "This binary was built without SRHD. From the source root, run "
               "cmake -S . -B build -DARCH_HYDRO_MODELS=BOTH then cmake --build build --target ARCH. "
               "Use your build directory after -B and --build. For SRHD alone use "
               "-DARCH_HYDRO_MODELS=SRHD. Add -DARCH_ENABLE_CUDA=OFF for CPU only.";
    if (id == HydroModelId::Newtonian)
        return "This binary was built without Newtonian hydrodynamics. An omitted hydro_model "
               "requests newtonian. From the source root, run "
               "cmake -S . -B build -DARCH_HYDRO_MODELS=BOTH then cmake --build build --target ARCH. "
               "Use your build directory after -B and --build. For Newtonian alone use "
               "-DARCH_HYDRO_MODELS=NEWTONIAN.";
    return "Unknown hydro_model. Recognized values are newtonian and srhd.";
}

} // namespace arch::dispatch

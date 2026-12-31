/**
 * @file Preview.cpp
 * @brief Resolve and sample requested initial state on the CPU preview path.
 *
 * Workflow:
 * 1. Accept a bounded, verified request at the read-only API boundary.
 * 2. Resolve and sample requested initial state on the CPU preview path.
 * 3. Return typed evidence or an explicit error; do not start the simulation Driver.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <iterator>
#include <limits>
#include <span>
#include <streambuf>

#include "api/Preview.h"

#include "api/Configuration.h"
#include "core/policy/HydroCase.h"
#include "api/PreviewSession.h"
#include "api/configuration/ParameterMetadata.h"
#include "api/configuration/ValueDomain.h"
#include "api/preview/InitialMesh.h"
#if ARCH_REGISTER_SRHD
#include "driver/srhd/Step.h"
#endif
#include "api/preview/Sampling.h"
#include "api/preview/StateSnapshot.h"
#include "api/protocol/Json.h"
#include "api/protocol/LogCapture.h"
#include "api/protocol/Progress.h"
#include "api/protocol/Response.h"
#include "api/session/InitialSampleCache.h"
#include "core/config/RuntimeParams.h"
#include "core/files/FileFingerprint.h"
#include "core/problem/InitialStateConversion.h"
#include "core/problem/ProblemHelper.h"
#include "core/problem/ProblemRegistry.h"
#include "driver/dispatch/PolicyDescriptor.h"
#include "grid/Grid.h"
#include "numerics/curvilinear/GridMetrics.h"
#include "physics/eos/eosdispatch.h"

namespace arch::api {
namespace {
constexpr const char *field_keys[] = {"DENS", "PRES", "TEMP", "VELX", "ENER", "EINT", "VELY", "VELZ"};

// A line in SRHD retains both transverse velocities. A cylindrical
// meridional plane retains the azimuthal component.
constexpr int preview_field_count(int dimension, bool cylindrical, bool srhd = false) {
    if (srhd || (dimension == 2 && cylindrical)) return static_cast<int>(std::size(field_keys));
    return 5 + dimension;
}

const ProblemRegistration *find_preview_registration(std::string_view name) {
    const auto *registration = ProblemRegistry::Get().Registration(std::string(name));
    if (!registration || !registration->preview.domain.supported())
        return nullptr;
    return registration;
}
} // namespace

InitialPreviewDomain PreviewDomain(std::string_view name) {
    const auto *registration = find_preview_registration(name);
    return registration ? registration->preview.domain : InitialPreviewDomain{};
}

namespace {
using detail::Json;

using detail::CaptureLogs;
/** Create a structured preview diagnostic with severity and code. */
Json diagnostic(const char *severity, const std::string &code, const std::string &message) {
    return Json::object({{"severity", severity}, {"code", code}, {"message", message}});
}
/** Initialize a versioned preview response with request identity and CPU-only status. */
Json envelope(const PreviewRequest &request) {
    return Json::object({
        {"schemaVersion", preview_schema_version}, {"kind", request.initial_mesh ? "initial-amr-preview" : "initial-state-preview"},
        {"status", "error"}, {"stage", "input"},
        {"identity", Json::object({{"requestId", request.request_id}, {"caseId", request.case_id},
            {"configRevision", core::string_sha256(request.config_text)}})},
        {"execution", Json::object({{"previewBackend", "cpu"}, {"simulationReadiness", "not_checked"},
            {"timeStepping", "not_executed"}, {"scientificOutput", "not_created"}})},
        {"state", Json::object({{"configuration", "not_loaded"}, {"setup", "not_executed"},
            {"grid", Json()}, {"amr", Json()}, {"eos", Json()}, {"species", Json()}})},
        {"data", Json()}, {"diagnostics", Json::array()}});
}

/** Place distinct finite sampling coordinates at interior cell centers. */
std::vector<double> sample_axis(double lo, double hi, int count) {
    std::vector<double> coordinates;
    coordinates.reserve(count);
    for (int i = 0; i < count; ++i) {
        const double x = lo + (hi - lo) * ((i + 0.5) / count);
        if (!std::isfinite(x) || !(x > lo) || !(x < hi)
            || (!coordinates.empty() && !(x > coordinates.back())))
            throw std::invalid_argument("Domain cannot represent distinct interior sample coordinates");
        coordinates.push_back(x);
    }
    return coordinates;
}
/** Serialize one coordinate axis and its CGS unit. */
Json axis_json(const char *name, const std::string& native_name, const std::vector<double> &coordinates, const std::string& system) {
    auto values = Json::array();
    for (double x : coordinates) values.push(x);
    return Json::object({{"name", name}, {"unit", AxisUnit(native_name, system)}, {"values", values}});
}

/** Serialize one sampled field with its finite range and unit. */
Json field(const char *key, const char *name, const std::vector<double> &values, const std::string& system) {
    auto data = Json::array();
    ValueDomain domain;
    for (double value : values) { data.push(value); domain.observe(value); }
    const auto [low, high] = std::minmax_element(values.begin(), values.end());
    return Json::object({{"key", key}, {"displayName", name}, {"unit", FieldUnit(key, system)},
        {"values", data}, {"min", *low}, {"max", *high}, {"logDomain", domain.json()}});
}
} // namespace

/** Run bounded case setup and initial-field sampling through CPU-owned resources. */
PreviewResponse GeneratePreview(const PreviewRequest &request) {
    CaptureLogs logs;
    Json result = envelope(request);
    int exit_code = 2;
    std::string error_code = "INVALID_REQUEST";
    try {
        EOSDispatcher::ConditionalCacheScope eos_cache;
        EOSDispatcher::InspectionScope eos_sources;
        if (request.config_text.size() > max_config_bytes || request.config_text.empty()
            || request.request_id.size() > 128 || request.case_id.size() > 128)
            throw std::invalid_argument("Expected nonempty config <= 1 MiB and identifiers <= 128 bytes");
        SamplingPlan sampling;
        ReportStage(request, result, "configuration");
        exit_code = 3; error_code = "INVALID_CONFIGURATION";
        const auto *registration = ProblemRegistry::Get().Registration(request.case_id);
        std::shared_ptr<preview::ParameterReadTrace> reads;
        if (registration && !registration->preview.traced_parameters.empty()) {
            reads = std::make_shared<preview::ParameterReadTrace>(
                std::set<std::string>(registration->preview.traced_parameters.begin(),
                                      registration->preview.traced_parameters.end()));
        }
        SimConfig config = RuntimeParams::LoadText(request.config_text, request.case_id,
            arch::config::ConfigurationPurpose::InitialState, reads);
        auto &state = result["state"];
        PublishStateSnapshot(state, config);
        ReportStage(request, result, "support");
        exit_code = 4; error_code = "UNSUPPORTED_PREVIEW";
        const auto *preview_reg = find_preview_registration(request.case_id);
        if (!preview_reg || !preview_reg->preview.domain.accepts(config.grid.dim, config.grid.geometry))
            throw std::invalid_argument("Case dimension/geometry is outside its documented initial preview domain");
        if (config.io.restart)
            throw std::invalid_argument("Initial-state preview does not load restart checkpoints");
        ReportStage(request, result, "configuration");
        exit_code = 3; error_code = "INVALID_CONFIGURATION";
        config.RequireLoadedValues();
        ValidateInitialPreviewGrid(config.grid, config.amr);
        if (!request.initial_mesh) {
            ReportStage(request, result, "input");
            exit_code = 2; error_code = "INVALID_REQUEST";
            try { sampling = ResolveSampling(request, config.grid.dim); }
            catch (const SamplingLimitError &) { error_code = "SAMPLING_LIMIT_EXCEEDED"; throw; }
        } else {
            sampling = {0, 0, 0, config.grid.dim == 2, 0};
        }
        if (preview_reg->preview.validate_support) {
            ReportStage(request, result, "support");
            exit_code = 4; error_code = "UNSUPPORTED_PREVIEW";
            preview_reg->preview.validate_support(config);
        }
        ReportStage(request, result, "setup");
        exit_code = 5; error_code = "SETUP_FAILED";
        state["setup"] = "error";
        auto problem = ProblemRegistry::Get().Create(request.case_id);
        if (!problem) throw std::runtime_error("The selected problem is not registered in this binary");
        SpeciesManager specs;
        try {
            problem->SetupChecked(config, specs);
        } catch (const ProblemHelper::InitialEosError &) {
            config.parameter_reads.reset();
            state["species"] = SpeciesSnapshot(specs);
            state["eos"]["status"] = "error";
            ReportStage(request, result, "eos");
            error_code = "EOS_FAILED";
            throw;
        } catch (...) {
            config.parameter_reads.reset();
            if (reads) PublishParameterMetadata(result, *reads, problem->PreviewPositions(config), false);
            throw;
        }
        config.parameter_reads.reset();
        const auto callbacks = arch::boundary::ResolveCaseBoundaries(
            request.case_id, problem->SourceFile(), config);
        const auto positions = problem->PreviewPositions(config);
        if (reads) PublishParameterMetadata(result, *reads, positions, false);
        PublishStateSnapshot(state, config); // Setup can change the effective configuration.
        state["setup"] = "ready";
        state["species"] = SpeciesSnapshot(specs);
        ReportStage(request, result, "eos");
        error_code = "EOS_FAILED";
        state["eos"]["status"] = "error";
        const bool relativistic = config.physics.hydro_model == dispatch::HydroModelId::Srhd;
#if ARCH_REGISTER_SRHD
        std::optional<srhd::Material> sr_material;
        if (relativistic && !dispatch::supports_srhd(dispatch::hydro_case(request.case_id)))
            throw std::invalid_argument("This case has no SRHD initial-state contract.");
#endif
        const auto selected_eos = EOSDispatcher::configured_eos(config);
        if (!selected_eos) throw std::invalid_argument("Unknown EOS type: " + config.physics.eos_type);
        const auto eos_id = *selected_eos;
        // Pure-fluid models legitimately register no species. Analytic EOSes
        // without a species requirement own that closure; do not add a fake gas.
        if (specs.count() == 0 && dispatch::eos_requires_species(eos_id))
            throw std::runtime_error("The selected non-ideal EOS requires species");
        state["eos"]["resolved"] = std::string(dispatch::canonical_policy_name<dispatch::EosPolicies>(eos_id));
        std::optional<MeshResult> mesh;
        std::vector<double> x_coordinates, y_coordinates, z_coordinates;
        const auto field_count = preview_field_count(
            config.grid.dim, config.grid.geometry == "cylindrical", relativistic);
        std::vector<std::vector<double>> values(field_count);
        for (auto &field_values : values) field_values.reserve(sampling.count);
        EOSDispatcher::dispatch_eos(eos_id, config, specs, [&](auto &&eos, std::string_view fingerprint) {
#if ARCH_REGISTER_SRHD
            if (relativistic) sr_material.emplace(config,specs,srhd::Material::borrow_helm(eos));
#endif
            state["eos"]["status"] = "ready";
            if (dispatch::eos_requires_external_table(eos_id))
                state["eos"]["loadedTablePath"] = EOSDispatcher::table_path(config, "Preview");
            state["eos"]["sourceFingerprint"] = fingerprint.empty() ? Json() : Json(std::string(fingerprint));
            if (request.initial_mesh) {
                ReportStage(request, result, "initial-refinement");
                error_code = "INITIAL_MESH_FAILED"; exit_code = 6;
#if ARCH_REGISTER_SRHD
                if (relativistic) {
                    mesh = BuildBoundedMesh(config, specs, request,
                        [&](amr::AMRControl& control, int capacity, int& passes, const auto& check_time) {
                            check_time();
                            control.tree->InitRootGrid(config, specs.count());
                            control.tree->ConfigureRefinementSpecies(config.amr,specs);
                            problem->InitializeData(control, config, specs, {eos_id, config.physics.hydro_model,sr_material->helm});
                            srhd::Step step(config,*sr_material,srhd::SrState::bind(
                                config.physics.hydro_model,dispatch::HydroModelId::Srhd,specs.count()),capacity);
                            for (int pass = 0; pass < config.amr.lrefinemax; ++pass) {
                                check_time();
                                bool changed = step.initial_pass(control,[&](const amr::AmrTree& tree) {
                                    check_time();
                                    int required = control.pool->GetNumActiveBlocks();
                                    for (int id : tree.GetActiveBlocks()) {
                                        int flag = control.pool->GetBlock(id).refine_flag;
                                        if (flag) required += flag > 0 ? 2 : 1;
                                    }
                                    if (required > capacity)
                                        throw MeshBudgetStop("regrid-exceeds-working-capacity");
                                });
                                ++passes;
                                if (!changed) break;
                            }
                        });
                    return;
                }
#endif
#if !ARCH_REGISTER_SRHD || ARCH_REGISTER_NEWTONIAN
                mesh = BuildInitialMesh(*problem, config, specs, eos_id, eos, request, callbacks);
#else
                throw std::logic_error("Missing initial mesh implementation for this model.");
#endif
                return;
            }
            ReportStage(request, result, "sampling");
            exit_code = 6; error_code = "INITIALIZATION_FAILED";
            PrimitiveData data{};
            InitialSampleCache conversions;
            x_coordinates = sample_axis(config.grid.x1_min, config.grid.x1_max, sampling.nx);
            if (config.grid.dim >= 2)
                y_coordinates = sample_axis(config.grid.x2_min, config.grid.x2_max, sampling.ny);
            if (config.grid.dim == 3)
                z_coordinates = sample_axis(config.grid.x3_min, config.grid.x3_max, sampling.nz);
            for (int k = 0; k < sampling.nz; ++k) {
                for (int j = 0; j < sampling.ny; ++j) {
                    for (int i = 0; i < sampling.nx; ++i) {
                        data = PrimitiveData{};
                        data.mass_fractions.resize(specs.count(), 0.0);
                        const PointCoords point = Grid::PhysicalCoordsFromNative(config.grid.dim, config.grid.geometry,
                            x_coordinates[i], config.grid.dim >= 2 ? y_coordinates[j] : 0.0,
                            config.grid.dim == 3 ? z_coordinates[k] : 0.0);
                        problem->SampleInitialPrimitive(point, data);
                        ProblemHelper::detail::RequireInitialCompositionExtent(data, specs.count());
                        if (!std::isfinite(data.rho) || data.rho <= 0)
                            throw std::runtime_error("Initial density must be finite and positive.");
                        for (double fraction : data.mass_fractions)
                            if (!std::isfinite(fraction)) throw std::runtime_error("Non-finite initial composition");
                        const auto row = conversions.evaluate(data, [&]() -> InitialSampleCache::Row {
#if ARCH_REGISTER_SRHD
                            if (relativistic) {
                                const auto x = sr_material->composition(data);
                                const auto u = srhd::conserved(sr_material->initial(data, point.x,x));
                                const auto v = sr_material->recover(u,x);
                                return {v.rho, v.pressure, v.temperature, v.vx, u.tau, v.energy, v.vy, v.vz};
                            }
#endif
#if !ARCH_REGISTER_SRHD || ARCH_REGISTER_NEWTONIAN
                            const auto model = arch::state::NewtonianState::bind(config.physics.hydro_model);
                            const FluidVector conserved = ProblemHelper::detail::InitialConservedState(model, data, eos, config.numerics);
                            const double pressure = eos.get_pressure(conserved, data.mass_fractions.data());
                            const auto recovered = arch::state::recover_point(model, conserved, data.mass_fractions, eos);
                            const double temperature = recovered.material.temperature;
                            // Preview reports the sampled Init velocities, including after a floor repair.
                            const InitialSampleCache::Row converted{recovered.material.rho_b, pressure, temperature,
                                data.u, conserved.eng, recovered.motion.internal, data.v, data.w};
                            if (pressure <= 0 || temperature <= 0)
                                throw std::runtime_error("EOS returned non-positive initial pressure or temperature");
                            for (double value : converted)
                                if (!std::isfinite(value)) throw std::runtime_error("Non-finite initial field value");
                            return converted;
#else
                            throw std::logic_error("Missing point conversion for this model.");
#endif
                        });
                        for (std::size_t f = 0; f < values.size(); ++f) {
                            values[f].push_back(row[f]);
                        }
                    }
                }
            }
            if (request.sample_evaluation)
                request.sample_evaluation(sampling.count, conversions.conversions, conversions.hits);
        });
        ReportStage(request, result, "source-validation");
        error_code = "EOS_SOURCE_CHANGED"; exit_code = 6;
        eos_sources.validate();
        if (mesh) {
            if (reads && mesh->constructed) PublishParameterMetadata(result, *reads, positions, true);
            result["data"] = std::move(mesh->data);
            if (config.grid.geometry != "cartesian") result["data"]["unit"] = Json();
            result["data"]["coordinates"] = Json::object({
                {"version", "1"}, {"basis", "native-grid"},
                {"metadata", CoordinateMetadata(config.grid, UnitSystem(config))},
                {"boundsAndSpacingUnits", "per active axis; never a single length unit for angular axes"}});
            result["status"] = mesh->complete ? "ok" : "limited";
            ReportStage(request, result, "complete");
            state["grid"]["hierarchy"] = mesh->constructed ? "constructed" : "not_constructed";
            state["amr"]["actualHierarchy"] = mesh->constructed ? Json::object({{"location", "data.leaves"}}) : Json();
            state["amr"]["initialRefinement"] = mesh->complete ? "complete" : "limited";
            state["amr"]["indicatorEvaluation"] = "see-data-completedPasses";
            if (!mesh->complete) {
                result["diagnostics"].push(diagnostic("warning", "PREVIEW_BUDGET_LIMIT", "Preview stopped at its working budget; this is not an OOM prediction."));
            }
            for (const auto& [log, severity] : {std::pair{&logs.info, "info"}, std::pair{&logs.warning, "warning"}}) {
                if (!log->text.empty()) result["diagnostics"].push(diagnostic(severity, "CORE_LOG", log->message()));
                if (log->truncated) result["diagnostics"].push(diagnostic("warning", "LOG_TRUNCATED", "Core log exceeded 16 KiB"));
            }
            return SerializePreviewResponse(result, 0);
        }
        Grid coordinate_grid;
        coordinate_grid.dim = config.grid.dim;
        coordinate_grid.geometry = config.grid.geometry;
        const auto axis_names = coordinate_grid.GetAxisNames();
        auto axes = Json::array({axis_json("x1", axis_names[0], x_coordinates, UnitSystem(config))});
        auto shape = Json::array({sampling.nx});
        if (config.grid.dim >= 2) {
            axes.push(axis_json("x2", axis_names[1], y_coordinates, UnitSystem(config)));
            shape = Json::array({sampling.ny, sampling.nx});
        }
        if (config.grid.dim == 3) {
            axes.push(axis_json("x3", axis_names[2], z_coordinates, UnitSystem(config)));
            shape = Json::array({sampling.nz, sampling.ny, sampling.nx});
        }
        auto fields = Json::array();
        const char *names[] = {"Density", "Pressure", "Temperature", "X velocity", "Total energy density", "Specific internal energy", "Y velocity", "Z velocity"};
        for (std::size_t j = 0; j < values.size(); ++j) {
            std::string display_name = names[j];
            if (relativistic && j == 0) display_name = "Proper baryon density";
            if (relativistic && j == 4) display_name = "Energy density excluding reference rest mass";
            if (config.grid.geometry != "cartesian" && (j == 3 || j == 6 || j == 7)) {
                const int axis = j == 3 ? 0 : j == 6 ? 1 : 2;
                display_name = "Native " + (config.grid.geometry == "cylindrical" && axis == 2
                    ? std::string("phi_cy") : axis_names.at(axis)) + " velocity";
            }
            fields.push(field(field_keys[j], display_name.c_str(), values[j], UnitSystem(config)));
        }
        auto sampling_json = Json::object({{"kind", "uniform"}, {"valueLocation", "init-sample"},
            {"position", "bin-center"}, {"count", std::int64_t(sampling.count)},
            {"shape", shape}, {"order", "x1-fastest"}});
        if (sampling.two_dimensional)
            sampling_json["fixedCoordinates"] = Json::array({Json::object({{"name", "x3"}, {"value", 0}, {"unit", AxisUnit("x", UnitSystem(config))}})});
        result["data"] = Json::object({{"dimension", config.grid.dim}, {"kind", config.grid.dim == 3 ? "volume" : config.grid.dim == 2 ? "grid" : "line"},
            {"sampling", sampling_json}, {"axes", axes},
            {"fields", fields}});
        result["data"]["coordinates"] = Json::object({
            {"version", "1"}, {"basis", "native-grid"},
            {"velocityBasis", "native-orthonormal"}, {"geometry", config.grid.geometry},
            {"metadata", CoordinateMetadata(config.grid, UnitSystem(config))},
            {"pointExpansion", "Grid::PhysicalCoordsFromNative"},
            {"representation", preview_reg->preview.domain.uniform_state ? "uniform-state" : "spatial-samples"}});
        // Inactive physical coordinates are expanded by Grid, not inferred from
        // the logical x3 label (which is azimuth in spherical 3D).
        if (config.grid.dim < 3 && config.grid.geometry != "cartesian") {
            auto fixed = Json::array();
            if (config.grid.geometry == "spherical") {
                if (config.grid.dim <= 2)
                    fixed.push(Json::object({{"name", "theta"}, {"value", arch::constants::math::pi / 2.0}, {"unit", "rad"}}));
                if (config.grid.dim == 1)
                    fixed.push(Json::object({{"name", "phi"}, {"value", 0}, {"unit", "rad"}}));
            } else {
                if (config.grid.dim == 1)
                    fixed.push(Json::object({{"name", "z_cy"}, {"value", 0}, {"unit", "cm"}}));
                fixed.push(Json::object({{"name", "phi_cy"}, {"value", 0}, {"unit", "rad"}}));
            }
            result["data"]["sampling"]["fixedCoordinates"] = fixed;
        }
        if (reads) PublishParameterMetadata(result, *reads, positions, true);
        result["status"] = "ok"; ReportStage(request, result, "complete");
        exit_code = 0;
    } catch (const ConfigValueError& error) {
        auto item = diagnostic("error", error_code, error.what());
        item["parameterKey"] = error.key; item["detailCode"] = error.code;
        result["diagnostics"].push(std::move(item));
    } catch (const std::exception &error) {
        result["diagnostics"].push(diagnostic("error", error_code, error.what()));
    }
    for (const auto &[log, severity] : {std::pair{&logs.info, "info"}, std::pair{&logs.warning, "warning"}}) {
        if (!log->text.empty()) result["diagnostics"].push(diagnostic(severity, "CORE_LOG", log->message()));
        if (log->truncated) result["diagnostics"].push(diagnostic("warning", "LOG_TRUNCATED", "Core log exceeded 16 KiB"));
    }
    return SerializePreviewResponse(result, exit_code);
}

std::string PreviewCapabilities() {
    auto models = Json::array();
    auto amr_cases = Json::array();
    auto legacy_flat_cases = Json::array();
    const auto &registry = ProblemRegistry::Get();
    struct OrderedPreviewEntry {
        std::string name;
        const ProblemRegistration *registration;
    };
    std::vector<OrderedPreviewEntry> ordered_entries;
    for (const auto &name : registry.Names()) {
        const auto *registration = find_preview_registration(name);
        if (!registration) continue;
        amr_cases.push(name);
        ordered_entries.push_back({name, registration});
    }
    std::sort(ordered_entries.begin(), ordered_entries.end(),
              [](const OrderedPreviewEntry &left, const OrderedPreviewEntry &right) {
                  if (left.registration->preview.display_order
                      != right.registration->preview.display_order) {
                      return left.registration->preview.display_order
                          < right.registration->preview.display_order;
                  }
                  return left.name < right.name;
              });

    for (const auto &entry : ordered_entries) {
        const auto &preview = entry.registration->preview;
        const auto &domain = preview.domain;
        if (preview.legacy_flat_capability)
            legacy_flat_cases.push(entry.name);
        auto row = Json::object({{"caseId", entry.name}, {"previewBackend", "cpu"},
            {"geometries", domain.curved ? Json::array({"cartesian", "cylindrical", "spherical"}) : Json::array({"cartesian"})},
            {"maxResponseBytes", std::int64_t(max_response_bytes)}});
        auto dimensions = Json::array();
        auto budgets = Json::array();
        int largest_dimension = 0;
        for (int dim = 1; dim <= 3; ++dim) {
            if (!(domain.dimensions & (1u << dim))) continue;
            dimensions.push(dim);
            largest_dimension = dim;
            const auto limits = SamplingLimitsForDimension(dim);
            auto shape = Json::array();
            for (int axis = 0; axis < dim; ++axis) shape.push(limits.default_axis);
            auto budget = Json::object({{"defaultShape", shape}, {"minPerAxis", 2},
                {"maxPerAxis", limits.max_axis}, {"maxTotalSamples", std::int64_t(limits.max_total)}});
            if (preview.legacy_sampling) {
                row["sampling"] = budget;
            } else {
                budget["dimension"] = dim;
                budgets.push(budget);
            }
        }
        row["dimensions"] = dimensions;
        if (!preview.legacy_sampling) {
            row["samplingByDimension"] = budgets;
            row["representation"] = domain.uniform_state ? "uniform-state" : "spatial-samples";
            row["supportScope"] = "initializer only; SetupChecked validates configuration; no gravity solve or evolution certification";
        }
        if (!preview.supported_shock_directions.empty()) {
            auto directions = Json::array();
            for (int value : preview.supported_shock_directions) directions.push(value);
            row["supportedShockDirections"] = directions;
        }
        // Discovery describes the maximum for this case across compiled models.
        const bool srhd = dispatch::hydro_model_available(dispatch::HydroModelId::Srhd)
            && dispatch::supports_srhd(dispatch::hydro_case(entry.name));
        const int field_count = preview_field_count(largest_dimension, domain.curved, srhd);
        row["maxFields"] = field_count;
        auto fields = Json::array();
        for (int i = 0; i < field_count; ++i) fields.push(field_keys[i]);
        row["fields"] = fields;
        models.push(row);
    }
    // Preserve the flat Sod capability view for existing 1D clients. New
    // clients use modelCapabilities to negotiate each case independently.
    const auto field_counts = [](bool cylindrical) {
        auto counts = Json::array();
        for (int dim = 1; dim <= 3; ++dim) counts.push(preview_field_count(dim, cylindrical));
        return counts;
    };
    const auto standard_field_counts = field_counts(false);
    auto extensions = ParameterExtensionCapabilities();
    extensions["initialSampling"] = Json::object({{"version", "1"},
        {"dimensionSource", "parsed configuration"}, {"shapeOrder", "last-active-axis-first"},
        {"flattening", "x1-fastest"}, {"coordinates", "native-grid"},
        {"velocityBasis", "native-orthonormal"}, {"threeDimensionalKind", "volume"},
        {"cliAxisOptions", Json::array({"--samples-x1", "--samples-x2", "--samples-x3"})},
        {"sessionAxisMembers", Json::array({"samplesX1", "samplesX2", "samplesX3"})},
        {"fieldCountByDimension", standard_field_counts},
        {"fieldCountByGeometry", Json::object({{"cartesian", standard_field_counts},
            {"cylindrical", field_counts(true)}, {"spherical", standard_field_counts}})},
        {"scope", "initialization only; no simulation timestep or scientific output"}});
    extensions["session"] = PreviewSessionCapability();
    extensions["configuration"] = ConfigurationExtensions();
    extensions["discovery"] = Json::object({{"version", "1"}, {"command", "--list-cases"}});
    extensions["amr"] = Json::object({{"version", "1"}, {"resourcesCommand", "--amr-resources"},
        {"meshCommand", "--preview-amr"},
#ifdef _WIN32
        {"workerPlatform", "windows"}, {"resourcePolicy", WindowsPreviewResourcePolicy()},
#else
        {"workerPlatform", "linux"},
#endif
        {"cases", amr_cases}, {"geometries", Json::array({"cartesian", "cylindrical", "spherical"})},
        {"domainNegotiation", "modelCapabilities; SetupChecked restrictions still apply"},
        {"defaultMaxBlocks", contract::mesh_default_blocks}, {"defaultMemoryMiB", contract::mesh_default_memory_mib},
#ifndef _WIN32
        {"processAddressSpaceMiB", contract::worker_address_space_mib},
#endif
        {"processCpuSeconds", contract::worker_cpu_seconds}, {"hostWallTimeoutRequired", true}});
    extensions["caseInspection"] = Json::object({{"version", contract::initialization_version},
        {"command", "--inspect-case"}, {"caseDiscovery", "--list-cases"},
        {"automaticExpressionInference", false},
#ifdef _WIN32
        {"workerPlatform", "windows"}, {"resourcePolicy", WindowsPreviewResourcePolicy()},
#else
        {"workerPlatform", "linux"},
#endif
        {"hostWallTimeoutSeconds", contract::case_wall_seconds}, {"processCpuSeconds", contract::case_cpu_seconds},
#ifndef _WIN32
        {"processAddressSpaceMiB", contract::worker_address_space_mib},
#endif
        {"primitiveProbeSamplesPerAxis", 3}});
    auto resolved_eos_policies = Json::array();
    for (const auto &descriptor : dispatch::make_policy_descriptors<dispatch::EosPolicies>())
        resolved_eos_policies.push(std::string(descriptor.canonical_name));
    return Json::object({{"schemaVersion", preview_schema_version}, {"kind", "preview-capabilities"},
        {"status", "ok"}, {"cases", legacy_flat_cases}, {"dimensions", Json::array({1})},
        {"geometries", Json::array({"cartesian"})}, {"previewBackend", "cpu"},
        {"eosTypes", Json::array({"ideal", "helmholtz", "tabular"})},
        {"resolvedEosPolicies", resolved_eos_policies},
        {"fields", Json::array({"DENS", "PRES", "TEMP", "VELX", "ENER", "EINT"})},
        {"configInput", "stdin-par-text"}, {"defaultSamples", default_sample_count},
        {"minSamples", 2}, {"maxSamples", max_sample_count},
        {"maxConfigBytes", std::int64_t(max_config_bytes)}, {"maxResponseBytes", std::int64_t(max_response_bytes)},
        {"amrHierarchy", false}, {"parameterTracing", false}, {"markers", true},
        {"modelCapabilities", models},
        {"extensions", extensions}}).dump();
}
/** Return an input-stage error envelope without starting setup. */
PreviewResponse PreviewInputError(const std::string &message) {
    return {Json::object({{"schemaVersion", preview_schema_version}, {"kind", "initial-state-preview"},
        {"status", "error"}, {"stage", "input"}, {"identity", Json()}, {"state", Json()}, {"data", Json()},
        {"diagnostics", Json::array({diagnostic("error", "INVALID_REQUEST", message)})}}).dump(), 2};
}
} // namespace arch::api

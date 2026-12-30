#include "core/files/FileFingerprint.h"
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <unistd.h>
#endif
/**
 * @file test_configuration_input.cpp
 * @brief Exercise declared production loading before any model or output exists.
 */
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include "core/config/RuntimeParams.h"
#include "core/config/RuntimeConfiguration.h"
#include <type_traits>
#include "fixtures/config/burn_controller_input.h"
#include "physics/network/aprox13/NetAprox13.h"
#include "physics/network/aprox19/NetAprox19.h"

namespace {
template<class T> concept HasMutableCaseMaps = requires(T value) { value.custom_params; value.custom_string_params; };
static_assert(!HasMutableCaseMaps<SimConfig>);
template<class T> concept HasMutableGravityConstant = requires(T value) { value.G_const; };
static_assert(!HasMutableGravityConstant<GravityConfig>);
static_assert(!std::is_default_constructible_v<arch::config::RuntimeConfiguration>);
static_assert(!std::is_constructible_v<arch::config::RuntimeConfiguration,
    const SimConfig&, const arch::config::PreparedConfiguration&>);
static_assert(std::is_same_v<decltype(std::declval<const arch::config::RuntimeConfiguration&>().config()),
    const SimConfig&>);

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
std::string without(const std::string& input, const std::string& key) {
    std::istringstream lines(input);
    std::string output, line;
    while (std::getline(lines, line))
        if (!line.starts_with(key + " ") && !line.starts_with(key + "="))
            output += line + "\n";
    return output;
}
arch::config::ConfigurationInput inspect(const std::string& text,
    arch::config::ConfigurationPurpose purpose = arch::config::ConfigurationPurpose::Evolution) {
    ConfigParser parser;
    std::istringstream stream(text);
    parser.Read(stream);
    return arch::config::AnalyzeConfigurationInput(parser, "declared-test", purpose);
}
bool has(const arch::config::ConfigurationInput& input, const std::string& key,
         const std::string& code) {
    return std::any_of(input.diagnostics.begin(), input.diagnostics.end(),
        [&](const auto& error) { return error.key == key && error.code == code; });
}
}
int main(int argc, char** argv) {
    try {
        using namespace arch::config;
        require(argc == 2, "fixture directory required");
        std::ifstream file(std::filesystem::path(argv[1]) / "sod-valid.par");
        require(file.good(), "fixture not readable");
        const std::string fixture((std::istreambuf_iterator<char>(file)), {});
        auto& registry = ProblemRegistry::Get();
        registry.Register("declared-test", []() -> std::unique_ptr<ProblemGenerator> {
            throw std::runtime_error("input analysis constructed a model");
        }, {"test", "test", true, [](const StandardInputResolution&) {
            CaseConfiguration declaration;
            declaration.complete = true;
            declaration.consumers.needs_network = false;
            declaration.consumers.needs_temperature_floor = false;
            declaration.consumers.needs_composition_floor = false;
            declaration.parameters = {
                {"x_pos", "float", "cm"}, {"rho_left", "float", "g/cm^3"},
                {"rho_right", "float", "g/cm^3"}, {"p_left", "float", "erg/cm^3"},
                {"p_right", "float", "erg/cm^3"}, {"u_left", "float", "cm/s"},
                {"u_right", "float", "cm/s"}};
            return declaration;
        }});
        for (const auto& definition : standard_parameters) {
            require(definition.declared_default.has_value()
                        == (definition.requirement == RequirementKind::Optional),
                    "unapproved standard runtime default exists");
        }
        using arch::dispatch::HydroModelId;
        for (const auto purpose : {ConfigurationPurpose::Evolution, ConfigurationPurpose::InitialState}) {
            const auto implicit_model = RuntimeParams::LoadText(fixture, "declared-test", purpose);
            const auto explicit_model = RuntimeParams::LoadText(
                fixture + "\nhydro_model=newtonian\n", "declared-test", purpose);
            require(implicit_model.physics.hydro_model == HydroModelId::Newtonian
                    && implicit_model.physics == explicit_model.physics
                    && StateControlIdentity(implicit_model) == StateControlIdentity(explicit_model),
                    "explicit Newtonian selection changed physics or checkpoint controls");
            for (const auto& [value, code] : {std::pair{"srhd", "HYDRO_MODEL_NOT_COMPILED"},
                                             std::pair{"bogus", "UNKNOWN_HYDRO_MODEL"}}) {
                if (std::string_view(value) == "srhd" && arch::dispatch::hydro_model_available(HydroModelId::Srhd)) {
                    require(RuntimeParams::LoadText(fixture + "\nhydro_model=srhd\n", "declared-test", purpose)
                            .physics.hydro_model == HydroModelId::Srhd, "SRHD input lost the model");
                    continue;
                }
                bool rejected = false;
                try {
                    (void)RuntimeParams::LoadText(fixture + "\nhydro_model=" + value + "\n",
                                                  "declared-test", purpose);
                } catch (const ConfigInputError& e) {
                    rejected = e.key == "hydro_model" && e.code == code;
                }
                require(rejected, "unsupported model reached case construction or lost its input diagnostic");
            }
            auto mutated = explicit_model;
            mutated.physics.hydro_model = HydroModelId::Srhd;
            bool rejected = false;
            try { ValidateControls(mutated); }
            catch (const ConfigValueError& e) {
                rejected = e.key == "hydro_model" && e.code == "HYDRO_MODEL_NOT_COMPILED";
            }
            require(rejected != arch::dispatch::hydro_model_available(HydroModelId::Srhd),
                    "typed controls bypassed the executable model gate");
        }
        const auto invalid_amr = inspect(without(without(fixture, "refine_var"), "cfl")
            + "refine_var=JENS\n");
        require(has(invalid_amr, "refine_var", "INVALID_REFINEMENT_SELECTION")
                && has(invalid_amr, "cfl", "MISSING_PARAMETER"),
                "shared analysis failed to aggregate AMR selection with missing input");
        require(!invalid_amr.refinement_selection
                && std::get<std::string>(*invalid_amr.standard.parameters.at("refine_var").parsed) == "JENS",
                "invalid selection lost raw parsed input or produced a selection");
        bool amr_rejected = false;
        try { invalid_amr.RequireDeclaredInputs(); }
        catch (const ConfigInputError&) { amr_rejected = true; }
        require(amr_rejected, "invalid AMR selection passed the shared loading gate");
        require(has(invalid_amr,"jeans_cells","MISSING_PARAMETER"),
                "JENS AMR did not require explicit target");
        auto output_only=inspect(without(fixture,"plt_variables")+"plt_variables=DENS,JENS\n");
        require(!has(output_only,"jeans_cells","MISSING_PARAMETER"),
                "output-only JENS incorrectly required target");
        require(!has(inspect(fixture),"jeans_cells","MISSING_PARAMETER"),
                "disabled JENS incorrectly required target");
        // The current cylindrical chart retains azimuthal momentum in (r,z).
        // Loading only checks inputs: it must not construct geometry or gravity.
        std::string two_axis = fixture;
        for (const auto* key : {"geometry", "nblockx1", "nblockx2", "nblockx3",
                "x1_min", "x1_max", "x2_min", "x2_max", "plt_variables"})
            two_axis = without(two_axis, key);
        two_axis += "nblockx1=2\nnblockx2=1\nnblockx3=0\nx1_min=.25\nx1_max=1.25\n"
                    "x2_min=.4\nx2_max=1.4\nplt_variables=VELZ\n";
        inspect(two_axis+"geometry=cylindrical\n",ConfigurationPurpose::InitialState)
            .RequireDeclaredInputs();
        const auto cylindrical_output = RuntimeParams::LoadText(two_axis+"geometry=cylindrical\n",
            "declared-test", ConfigurationPurpose::InitialState);
        require(cylindrical_output.grid.geometry=="cylindrical"
                && cylindrical_output.grid.dim==2 && cylindrical_output.io.vars.w
                && cylindrical_output.physics.gravity.type=="none",
                "cylindrical loading lost its azimuthal velocity or enabled gravity");
        require(has(inspect(without(two_axis,"x2_max")+"geometry=cylindrical\n",
                ConfigurationPurpose::InitialState),
            "x2_max","MISSING_PARAMETER"),"cylindrical axial extent acquired a silent default");
        SimConfig direct=cylindrical_output;
        arch::config::ValidateControls(direct);
        // Physical invalidity remains a rejection; chart availability is no
        // longer the retired implementation's blanket dimension prohibition.
        direct.grid.x1_min=-0.25;
        bool direct_rejected=false;
        try {arch::config::ValidateControls(direct);}
        catch(const ConfigValueError& error) {direct_rejected=error.key=="x1_min"&&error.code=="INVALID_RANGE";}
        require(direct_rejected,"direct typed controls accepted a negative cylindrical radius");
        direct.grid.x1_min=0.0;
        direct_rejected=false;
        try {arch::config::ValidateControls(direct);}
        catch(const ConfigValueError& error) {direct_rejected=error.key=="x1l_boundary_type"&&error.code=="INVALID_RANGE";}
        require(direct_rejected,"direct typed controls accepted an axis without reflecting parity");
        const auto planar_output = RuntimeParams::LoadText(two_axis+"geometry=cartesian\n",
            "declared-test", ConfigurationPurpose::InitialState);
        require(!planar_output.io.vars.w, "planar Cartesian acquired an inactive velocity component");
        const auto bad_target=inspect(fixture+"jeans_cells=3\n");
        require(has(bad_target,"jeans_cells","INVALID_RANGE"),
                "explicit illegal unused Jeans target was ignored");
        const auto& definition=Definition("jeans_cells");
        require(!definition.declared_default&&definition.condition==InputCondition::JeansAmr,
                "Jeans target acquired implicit default or wrong condition");
        auto jeans_input=without(without(without(fixture,"refine_var"),"gravity_type"),"compute_backend")
            +"refine_var=JENS\njeans_cells=160\ngravity_type=self\ncompute_backend=cuda\n";
        const auto device_jeans=inspect(jeans_input);
        require(device_jeans.refinement_selection && device_jeans.refinement_selection->refine_on_jeans,
                "explicit Cartesian CUDA JENS rejected before setup");
        require(has(inspect(without(jeans_input,"compute_backend")+"compute_backend=auto\n"),
                "refine_var","INVALID_REFINEMENT_SELECTION"),"auto silently acquired JENS capability");
        for(const std::string geometry:{"cylindrical","spherical"})
            require(has(inspect(without(jeans_input,"geometry")+"geometry="+geometry+"\n"),
                    "refine_var","INVALID_REFINEMENT_SELECTION"),"native-coordinate CUDA JENS acquired capability");
        require(has(inspect(without(jeans_input,"gravity_type")+"gravity_type=none\n"),
                "refine_var","INVALID_REFINEMENT_SELECTION"),"JENS acquired capability without self gravity");

        // Exercise the actual production PLT resolver, not just its API catalog.
        // InitialState loading performs no Setup, EOS, mesh or CUDA construction.
        std::string self_input=fixture;
        for(const std::string key:{"gravity_type","gravity_boundary","gravity_rtol",
                "gravity_atol","gravity_max_cycles","compute_backend","plt_variables",
                "x1l_boundary_type","x1r_boundary_type"})
            self_input=without(self_input,key);
        self_input+="gravity_type=self\ngravity_boundary=periodic\ngravity_rtol=1e-10\n"
            "gravity_atol=0\ngravity_max_cycles=100\nx1l_boundary_type=periodic\n"
            "x1r_boundary_type=periodic\n";
        for(const std::string backend:{"cpu","cuda"}) {
            const auto all=RuntimeParams::LoadText(self_input+"compute_backend="+backend+"\nplt_variables=ALL\n",
                "declared-test",ConfigurationPurpose::InitialState);
            const auto explicit_output=RuntimeParams::LoadText(self_input+"compute_backend="+backend+"\nplt_variables=DENS,JENS\n",
                "declared-test",ConfigurationPurpose::InitialState);
            require(all.io.vars.jens && explicit_output.io.vars.jens,
                    "ALL and explicit JENS disagreed on a supported requested route");
            require(!all.amr.refine_on_jeans && !explicit_output.amr.refine_on_jeans,
                    "output-only JENS changed the AMR selection");
            require(!has(*explicit_output.LoadedInput(),"jeans_cells","MISSING_PARAMETER"),
                    "production output-only JENS required an AMR target");
        }
        const auto auto_all=RuntimeParams::LoadText(self_input+"compute_backend=auto\nplt_variables=ALL\n",
            "declared-test",ConfigurationPurpose::InitialState);
        require(!auto_all.io.vars.jens,"ALL silently enabled JENS for automatic backend selection");
        struct RequestedRoute { const char* backend; const char* geometry; };
        const RequestedRoute unsupported_routes[]={{"auto","cartesian"},
            {"cuda","cylindrical"},{"cuda","spherical"}};
        for(const auto& route:unsupported_routes) {
            auto request=without(self_input,"geometry")+"geometry="+route.geometry+"\n";
            if(std::string(route.geometry)!="cartesian") {
                // Valid radial topology isolates the JENS-route rejection
                // from the independent prohibition on radial periodic gravity.
                request=without(without(without(request,"gravity_boundary"),
                    "x1l_boundary_type"),"x1r_boundary_type")
                    +"gravity_boundary=isolated\nx1l_boundary_type=reflecting\nx1r_boundary_type=reflecting\n";
            }
            bool rejected=false;
            try {
                RuntimeParams::LoadText(request+"compute_backend="+route.backend+"\nplt_variables=DENS,JENS\n",
                    "declared-test",ConfigurationPurpose::InitialState);
            } catch(const std::invalid_argument& error) {
                rejected=std::string(error.what()).find("JENS output ")!=std::string::npos;
            }
            require(rejected,"unsupported explicit JENS output reached production loading");
        }
        const auto unknown_amr = inspect(without(fixture, "nblockx2"));
        require(!unknown_amr.refinement_selection
                && !has(unknown_amr, "refine_var", "INVALID_REFINEMENT_SELECTION"),
                "unknown dimension was guessed for AMR selection");
        auto input = inspect(fixture);
        require(!input.raw_text_available, "partial analysis falsely claimed successful raw capture");
        // Exact input identity must preserve comments, CRLF and missing final LF.
        std::string exact="# raw provenance comment\r\n";
        for(char c:fixture) exact += c=='\n' ? std::string("\r\n") : std::string(1,c);
        if(exact.ends_with("\r\n")) exact.resize(exact.size()-2);
        auto exact_config=RuntimeParams::LoadText(exact,"declared-test",ConfigurationPurpose::InitialState);
        require(exact_config.LoadedInput()->raw_text_available &&
                exact_config.LoadedInput()->raw_text==exact,"LoadText raw bytes normalized/lost");
        require(arch::core::string_sha256(exact_config.LoadedInput()->raw_text)=="8c34bcbd520d7672aad2a2ff09c747771eb6898e7692c9a3e1cce8892d8cfa8f",
                "raw SHA disagrees with independent Python hashlib");
        std::string pattern=(std::filesystem::temp_directory_path()/"arch-raw-config-XXXXXX").string();
        std::vector<char> temporary(pattern.begin(),pattern.end());temporary.push_back(0);
#ifdef _WIN32
        int fd=-1;
        require(::_mktemp_s(temporary.data(),temporary.size())==0 &&
                ::_sopen_s(&fd,temporary.data(),_O_CREAT|_O_EXCL|_O_RDWR|_O_BINARY,
                    _SH_DENYRW,_S_IREAD|_S_IWRITE)==0,"raw fixture create failed");
        require(::_close(fd)==0,"raw fixture close failed");
#else
        const int fd=::mkstemp(temporary.data());require(fd>=0,"raw fixture create failed");
        require(::close(fd)==0,"raw fixture close failed");
#endif
        const std::filesystem::path raw_path(temporary.data());
        { std::ofstream output(raw_path,std::ios::binary);output<<exact;require(output.good(),"raw fixture write failed"); }
        auto file_config=RuntimeParams::Load(raw_path.string(),"declared-test");
        { std::ofstream output(raw_path,std::ios::binary);output<<"# replaced after load"; }
        require(file_config.LoadedInput()->raw_text_available &&
                file_config.LoadedInput()->raw_text==exact &&
                arch::core::string_sha256(file_config.LoadedInput()->raw_text)=="8c34bcbd520d7672aad2a2ff09c747771eb6898e7692c9a3e1cce8892d8cfa8f",
                "file replacement relabeled loaded raw identity");
        std::filesystem::remove(raw_path);
        auto comment_config=RuntimeParams::LoadText(exact+"\r\n# another comment",
                "declared-test",ConfigurationPurpose::InitialState);
        require(comment_config.LoadedInput()->raw_tokens==exact_config.LoadedInput()->raw_tokens &&
                comment_config.LoadedInput()->raw_text!=exact_config.LoadedInput()->raw_text,
                "raw and parsed input identities collapsed");
        input.RequireDeclaredInputs();
        require(input.requirements_known(), "complete input retained unknown requirements");
        const auto& log = input.auxiliary.at("log_dir");
        require(log.state == InputState::Missing && !log.parsed
                && log.source == InputValueSource::Derived && log.source_evidence
                && std::get<std::string>(*log.resolved) == "output/sod_standard",
                "derived log directory was reported as explicit/default input");
        input = inspect(fixture + "log_dir=separate logs\n");
        require(input.auxiliary.at("log_dir").source == InputValueSource::Input,
                "explicit log path overwritten by derived path");
        input = inspect(without(without(fixture, "rho_left"), "cfl"));
        require(has(input, "rho_left", "MISSING_PARAMETER") && has(input, "cfl", "MISSING_PARAMETER"),
                "standard/case missing errors were not aggregated");
        input = inspect(fixture + "broken line\nx_pos=0.2\nunknown_input=1\n");
        require(has(input, "", "MALFORMED_LINE") && has(input, "x_pos", "DUPLICATE_PARAMETER")
                && has(input, "unknown_input", "UNKNOWN_PARAMETER"),
                "syntax/duplicate/unknown diagnostics were not aggregated");
        require(std::count_if(input.diagnostics.begin(), input.diagnostics.end(),
            [](const auto& error) { return error.key == "x_pos" && error.code == "DUPLICATE_PARAMETER"; }) == 1,
            "duplicate input was diagnosed twice");
        try { input.RequireDeclaredInputs(); require(false, "invalid input accepted"); }
        catch (const ConfigInputError& error) {
            require(std::string(error.what()).find("[x_pos]") != std::string::npos,
                    "CLI aggregate does not identify failed keys");
        }
        const auto no_endpoint = without(fixture, "tmax");
        require(has(inspect(no_endpoint), "tmax", "MISSING_PARAMETER"), "evolution omitted endpoint");
        inspect(no_endpoint, ConfigurationPurpose::InitialState).RequireDeclaredInputs();


        // NSE parsing belongs to the complete input boundary, not checkpoint
        // serialization. Missing burn controls must not re-create old defaults.
        const auto burn_input = without(without(fixture, "use_burn"), "network_name")
            + "use_burn=true\nnetwork_name=aprox19\ndt_init=1e-16\n"
              "nuclearTempMin=1e9\nnuclearDensMin=1e-10\nsmallt=1e5\nsmallx=1e-20\n"
              "enucDtFactor=1e30\node_solver=BE_NR\node_rtol=1e-4\node_atol=1e-8\n";
        for (const std::string request : {"true", "false", "auto", "AuTo", "TRUE"}) {
            const auto config = RuntimeParams::LoadText(burn_input + "use_nse=" + request
                + "\nnseTempThreshold=5.25e9\nnseDensThreshold=2.75e6\n",
                "declared-test", ConfigurationPurpose::Evolution);
            const auto& burn = config.physics.burn;
            require(burn.nse_auto == (request == "auto" || request == "AuTo"),
                    "NSE auto parsing must be case-insensitive");
            require(burn.use_nse == (request != "false"), "NSE explicit boolean changed");
            require(burn.nseTempThreshold == 5.25e9 && burn.nseDensThreshold == 2.75e6,
                    "NSE mode changed explicit activation thresholds");
        }
        require(has(inspect(burn_input), "use_nse", "MISSING_PARAMETER"),
                "missing NSE selection was defaulted");
        const auto missing_thresholds = inspect(burn_input + "use_nse=true\n");
        require(has(missing_thresholds, "nseTempThreshold", "MISSING_PARAMETER")
                && has(missing_thresholds, "nseDensThreshold", "MISSING_PARAMETER"),
                "missing NSE thresholds were defaulted");
        for (const std::string request : {"sometimes", "1"}) {
            require(has(inspect(burn_input + "use_nse=" + request + "\n"),
                        "use_nse", "INVALID_OPTION"), "invalid NSE option accepted");
        }
        for (const auto& [key, token] : {
                std::pair{"nseTempThreshold", "nan"}, {"nseTempThreshold", "0"},
                {"nseDensThreshold", "-1"}, {"nseDensThreshold", "inf"}}) {
            auto invalid = burn_input + "use_nse=auto\nnseTempThreshold=5.25e9\nnseDensThreshold=2.75e6\n";
            invalid = without(invalid, key) + key + "=" + token + "\n";
            bool rejected = false;
            try { (void)RuntimeParams::LoadText(invalid, "declared-test", ConfigurationPurpose::Evolution); }
            catch (const ConfigInputError& error) {
                rejected = std::any_of(error.diagnostics.begin(), error.diagnostics.end(),
                    [&](const auto& item) { return item.key == key && item.code != "MISSING_PARAMETER"; });
            }
            require(rejected, "invalid explicit NSE threshold accepted or misreported as missing");
        }

        const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto output = std::filesystem::temp_directory_path() / ("arch-input-no-output-" + unique);
        const auto text = without(fixture, "out_dir") + "out_dir=" + output.string() + "\n";
        require(!std::filesystem::exists(output), "test output already exists");
        const auto config = RuntimeParams::LoadText(text, "declared-test", ConfigurationPurpose::Evolution);
        require(config.io.out_dir == output.string() && config.io.tmax == 0.2,
                "declared loading changed valid controls");
        require(!std::filesystem::exists(output), "loading created scientific output");
        const auto origin = config.LoadedInput();
        static_assert(std::is_const_v<std::remove_reference_t<decltype(*origin)>>);
        require(origin && origin->case_id == "declared-test"
                && origin->purpose == ConfigurationPurpose::Evolution,
                "loaded input lost case or purpose identity");
        require(!SimConfig{}.LoadedInput(), "default storage claimed inspected inputs");
        const auto& loaded_cfl = origin->standard.parameters.at("cfl");
        require(loaded_cfl.source == InputValueSource::Input
                && std::get<double>(*loaded_cfl.resolved) == 0.4
                && !loaded_cfl.locations.empty()
                && origin->raw_tokens.at("cfl") == "0.4",
                "explicit input lost lexical value, location or typed origin");
        const auto& default_steps = origin->standard.parameters.at("ode_max_substeps");
        require(default_steps.state == InputState::Missing
                && default_steps.source == InputValueSource::DocumentedDefault
                && !default_steps.parsed && default_steps.resolved,
                "approved default was relabelled explicit");
        const auto& absent_restart = origin->standard.parameters.at("restart_file");
        require(absent_restart.state == InputState::Missing && !absent_restart.resolved
                && !absent_restart.source, "inactive absent input acquired a source");
        require(origin->model.parameters.at("x_pos").source == InputValueSource::Input
                && origin->auxiliary.at("log_dir").source == InputValueSource::Derived,
                "case or auxiliary origin was lost");
        auto edited = config;
        edited.numerics.cfl = 0.3;
        require(edited.LoadedInput() == origin
                && std::get<double>(*origin->standard.parameters.at("cfl").resolved) == 0.4
                && std::get<double>(*origin->model.parameters.at("x_pos").resolved) == 0.5,
                "mutable preparation rewrote the original inspection evidence");
        const auto retained = RuntimeParams::LoadText(text, "declared-test",
            ConfigurationPurpose::InitialState).LoadedInput();
        require(retained && retained->purpose == ConfigurationPurpose::InitialState
                && retained->raw_tokens.at("x_pos") == "0.5",
                "origin lifetime depended on parser or configuration storage");

        const auto memory = RuntimeParams::LoadText(
            without(text, "nblockx1") + "nblockx1=2\n", "declared-test",
            ConfigurationPurpose::InitialState);
        require(memory.grid.dim == 1 && memory.grid.nblockx1 == 2,
                "in-memory grid configuration changed");
        const auto expressions = RuntimeParams::LoadText(
            without(text, "x1_max") + "x1_max=exp(1)\n", "declared-test",
            ConfigurationPurpose::InitialState);
        require(expressions.LoadedInput()->raw_tokens.at("x1_max") == "exp(1)",
                "expression origin was replaced by its evaluated number");
        require(std::abs(expressions.grid.x1_max - std::exp(1.0)) < 1e-14,
                "runtime grid expression evaluates exp");
        const auto acceleration = RuntimeParams::LoadText(
            without(text, "gravity_type") +
                "gravity_type=external\ngravity_g_x=exp(-17)\ngravity_g_y=0\ngravity_g_z=0\n",
            "declared-test", ConfigurationPurpose::InitialState);
        require(std::abs(acceleration.physics.gravity.g_x - std::exp(-17.0)) < 1e-20,
                "runtime external acceleration expression evaluates exp");


        require(config.Get<double>("x_pos", -1.0) == 0.5,
                "case parameter lost its authoritative lexical value");
        require(config.Get<std::string>("log_dir", "missing") == output.string()
                && !config.LoadedInput()->raw_tokens.contains("log_dir"),
                "derived auxiliary value did not use its resolved source");
        auto injected = config;
        for (const auto key : {"cfl", "network_name", "timeintegrator"}) {
            bool access_rejected = false;
            try { (void)injected.Get<std::string>(key, "fallback"); }
            catch (const ConfigValueError&) { access_rejected = true; }
            require(access_rejected, "standard/retired key bypassed typed ownership through Get");
        }

        for (const bool observed : {false, true}) {
            auto checked = config;
            if (observed) checked.parameter_reads =
                std::make_shared<arch::preview::ParameterReadTrace>(std::set<std::string>{}, true);
            bool undeclared = false;
            try { (void)checked.Get<double>("not_declared", 123.0); }
            catch (const ConfigValueError& error) {
                undeclared = error.code == "UNDECLARED_PARAMETER_ACCESS";
            }
            require(undeclared, "undeclared read accepted a caller fallback");
            bool wrong_type = false;
            try { (void)checked.Get<std::string>("x_pos", "fallback"); }
            catch (const ConfigValueError& error) {
                wrong_type = error.code == "PARAMETER_TYPE_MISMATCH";
            }
            require(wrong_type, "case reader changed the declared type");
        }

        bool rejected = false;
        try { (void)RuntimeParams::LoadText(without(text, "rho_left"), "declared-test",
                                           ConfigurationPurpose::Evolution); }
        catch (const ConfigInputError&) { rejected = true; }
        require(rejected && !std::filesystem::exists(output), "missing input acquired resources");
        rejected = false;
        try { (void)RuntimeParams::LoadText(text, "unregistered", ConfigurationPurpose::InitialState); }
        catch (const ConfigInputError& error) {
            rejected = std::any_of(error.diagnostics.begin(), error.diagnostics.end(),
                [](const auto& item) { return item.code == "UNKNOWN_CASE"; });
        }
        require(rejected, "unknown case accepted");
        // Model-provided controls use the same typed checks and source records;
        // these synthetic declarations do not alter any production model.
        const auto base_declaration = registry.DescribeConfiguration("declared-test", inspect(fixture).standard);
        const auto register_values = [&](const std::string& name, std::vector<ModelInputValue> values) {
            auto declaration = base_declaration;
            declaration.standard_values = std::move(values);
            registry.Register(name, []() -> std::unique_ptr<ProblemGenerator> {
                throw std::runtime_error("provision analysis constructed a model");
            }, {"provision-test.cpp", "test-source-identity", true,
                [declaration](const StandardInputResolution&) { return declaration; }});
        };
        auto conditional_declaration = base_declaration;
        conditional_declaration.parameters.push_back({"inactive_case_value", "float", "",
            "simulation", {false, {}}});
        registry.Register("inactive-case", []() -> std::unique_ptr<ProblemGenerator> {
            throw std::runtime_error("conditional analysis constructed a model");
        }, {"test.cpp", "source", true,
            [conditional_declaration](const StandardInputResolution&) { return conditional_declaration; }});
        const auto conditional = RuntimeParams::LoadText(text, "inactive-case",
            ConfigurationPurpose::Evolution);
        bool missing_read = false;
        try { (void)conditional.Get<double>("inactive_case_value", 123.0); }
        catch (const ConfigValueError& error) { missing_read = error.code == "MISSING_PARAMETER"; }
        require(missing_read, "inactive-but-consumed case value accepted caller fallback");
        register_values("provided", {
            {"cfl", 0.4, InputValueSource::CaseDefined, {"test:fixed-control", {}}},
            {"dt_max", 0.1, InputValueSource::Derived, {"test:half-endpoint", {"tmax"}}}});
        const auto provided = RuntimeParams::LoadText(without(text, "cfl"), "provided",
            ConfigurationPurpose::Evolution);
        provided.RequireLoadedValues();
        require(provided.numerics.cfl == 0.4 && provided.numerics.dt_max == 0.1,
                "model controls did not reach typed storage");
        const auto supplied = provided.LoadedInput();
        const auto& supplied_cfl = supplied->standard.parameters.at("cfl");
        require(supplied_cfl.state == InputState::Missing && !supplied_cfl.parsed
                && supplied_cfl.source == InputValueSource::CaseDefined
                && supplied_cfl.locations.empty() && !supplied->raw_tokens.contains("cfl")
                && supplied->case_source_sha256 == "test-source-identity",
                "model value was forged into explicit input or lost source identity");
        require(supplied->standard.parameters.at("dt_max").source == InputValueSource::Derived,
                "derivation became a documented default");
        const auto explicit_value = RuntimeParams::LoadText(without(text, "cfl") + "cfl=0.3\n",
            "provided", ConfigurationPurpose::Evolution);
        require(explicit_value.numerics.cfl == 0.3
                && explicit_value.LoadedInput()->standard.parameters.at("cfl").source == InputValueSource::Input,
                "model provision silently overrode explicit input");
        const auto rejects = [&](const std::string& name, const std::string& input_text,
                                 const std::string& code) {
            try { (void)RuntimeParams::LoadText(input_text, name, ConfigurationPurpose::Evolution); }
            catch (const ConfigInputError& error) {
                return std::any_of(error.diagnostics.begin(), error.diagnostics.end(),
                    [&](const auto& item) { return item.code == code; });
            }
            return false;
        };
        require(rejects("provided", without(text, "cfl") + "cfl=broken\n", "INVALID_NUMBER"),
                "invalid explicit value fell back to the model");
        register_values("bad-type", {{"cfl", 1, InputValueSource::CaseDefined, {"test", {}}}});
        require(rejects("bad-type", without(text, "cfl"), "INVALID_MODEL_PROVISION"),
                "wrong typed provision accepted");
        register_values("bad-value", {{"cfl", 2.0, InputValueSource::CaseDefined, {"test", {}}}});
        require(rejects("bad-value", without(text, "cfl"), "INVALID_RANGE"),
                "model value bypassed scalar range checks");
        register_values("bad-source", {{"cfl", 0.4, InputValueSource::DocumentedDefault, {"test", {}}}});
        require(rejects("bad-source", text, "INVALID_MODEL_PROVISION"),
                "model declaration expanded the allowed default catalog");
        register_values("bad-key", {{"gravity_G", 1.0, InputValueSource::CaseDefined, {"test", {}}}});
        require(rejects("bad-key", text, "INVALID_MODEL_PROVISION"), "retired key provision accepted");
        register_values("cycle", {
            {"dt_max", 0.1, InputValueSource::Derived, {"test", {"cfl"}}},
            {"cfl", 0.4, InputValueSource::Derived, {"test", {"dt_max"}}}});
        require(rejects("cycle", without(text, "cfl"), "UNRESOLVED_MODEL_DEPENDENCY"),
                "cyclic derivation accepted");
        register_values("unknown-dependency", {
            {"dt_max", 0.1, InputValueSource::Derived, {"test", {"unknown"}}}});
        require(rejects("unknown-dependency", text, "UNRESOLVED_MODEL_DEPENDENCY"),
                "unknown derivation dependency accepted");
        require(rejects("provided", without(text, "tmax"), "UNRESOLVED_MODEL_DEPENDENCY"),
                "missing derivation input retained a usable value");

        registry.Register("provided-consumers", []() -> std::unique_ptr<ProblemGenerator> {
            throw std::runtime_error("consumer analysis constructed a model");
        }, {"test.cpp", "source", true, [base_declaration](const StandardInputResolution& values) {
            auto declaration = base_declaration;
            declaration.standard_values = {{"eos_type", std::string("ideal"),
                InputValueSource::CaseDefined, {"test:ideal-model", {}}}};
            declaration.consumers.needs_network = input_detail::get<std::string>(values, "eos_type")
                ? std::optional<bool>(false) : std::nullopt;
            return declaration;
        }});
        const auto completed_consumers = RuntimeParams::LoadText(without(text, "eos_type"),
            "provided-consumers", ConfigurationPurpose::Evolution);
        require(completed_consumers.LoadedInput()->requirements_known()
                && completed_consumers.physics.eos_type == "ideal",
                "model-provided switch did not resolve consumer conditions");
        registry.Register("unstable-provision", []() -> std::unique_ptr<ProblemGenerator> {
            throw std::runtime_error("unstable analysis constructed a model");
        }, {"test.cpp", "source", true, [base_declaration](const StandardInputResolution& values) {
            auto declaration = base_declaration;
            declaration.standard_values = {{"cfl",
                input_detail::get<double>(values, "cfl") ? 0.3 : 0.4,
                InputValueSource::CaseDefined, {"test", {}}}};
            return declaration;
        }});
        require(rejects("unstable-provision", without(text, "cfl"), "UNSTABLE_MODEL_PROVISION"),
                "unstable model values silently converged or changed identity");
        auto missing_source = base_declaration;
        missing_source.standard_values = {{"cfl", 0.4, InputValueSource::CaseDefined, {"test", {}}}};
        registry.Register("no-provision-source", []() -> std::unique_ptr<ProblemGenerator> {
            throw std::runtime_error("source analysis constructed a model");
        }, {"", "", true, [missing_source](const StandardInputResolution&) { return missing_source; }});
        require(rejects("no-provision-source", text, "MISSING_MODEL_SOURCE"),
                "model-provided input lost mandatory registered source identity");

        const auto bd = burn_controller_fixture::load(ARCH_SOURCE_DIR);
        require(bd.numerics.tstep_change_factor == 2.0
                && bd.physics.burn.odeconfig.ode_solver == "BD"
                && bd.physics.burn.odeconfig.rtol == 1e-6
                && bd.physics.burn.odeconfig.atol == 1e-10
                && bd.Get<double>("rho0", -1.0) == 1e7
                && bd.Get<double>("temperature0", -1.0) == 3e9,
                "actual BD controller input values changed");
        const auto bd_origin = bd.LoadedInput();
        require(bd_origin && bd_origin->case_id == "BurnOneZone"
                && bd_origin->model.composition.has_value(),
                "file loader discarded composition input evidence");
        const auto& composition = bd_origin->model.composition->parameters;
        require(composition.at("xc12").source == InputValueSource::Input
                && std::get<double>(*composition.at("xc12").resolved) == 0.5
                && !composition.at("xc12").locations.front().source.empty(),
                "file composition lost explicit input or filename");
        SpeciesManager material;
        material.add_species("checked", config.MaterialConstant(1.0, "checked.A"),
            config.MaterialConstant(1.0, "checked.Z"), config.MaterialInput("gamma"),
            config.MaterialConstant(1.0, "checked.Cv"));
        material.ValidateRegistrationSources();
        require(material.species_list.front().provenance[2].parameter_key == "gamma"
                && material.species_list.front().provenance[0].source_identity == "test",
                "material lost input key or registered model identity");
        material.species_list.front().Cv_ref = 2.0;
        bool material_rejected = false;
        try { material.ValidateRegistrationSources(); }
        catch (const std::invalid_argument&) { material_rejected = true; }
        require(material_rejected, "material mutation retained old provenance");
        SpeciesManager unattributed;
        unattributed.add_species("unattributed", 1, 1, 1.4, 1);
        material_rejected = false;
        try { unattributed.ValidateRegistrationSources(); }
        catch (const std::invalid_argument&) { material_rejected = true; }
        require(material_rejected, "raw mathematical species claimed application provenance");
        SpeciesManager{}.ValidateRegistrationSources(); // Existing species-free cases remain legal.
        SpeciesManager network_species;
        NetAprox13::RegisterSpecies(network_species);
        network_species.ValidateRegistrationSources();
        require(network_species.species_list.front().provenance[0].origin
                    == MaterialOrigin::NetworkTable
                && network_species.species_list.front().provenance[2].origin
                    == MaterialOrigin::NetworkDefinition,
                "network table and adapter constant origins were conflated");
        auto network_input = bd;
        const auto raw_fractions = arch::network::ReadInitialComposition(network_input, network_species);
        std::vector<double> expected(network_species.count(), 0.0);
        expected[network_species.GetSpeciesID("c12")] = 0.5;
        expected[network_species.GetSpeciesID("o16")] = 0.5;
        require(raw_fractions == expected, "declared sparse input changed raw fractions");
        require(arch::state::normalize_composition(expected.data(), network_species.count(), 1,
                network_input.physics.burn.smallx), "reference normalization failed");
        std::vector<double> normalized;
        NetAprox13::SetupInitialFractions(network_input, network_species, normalized);
        require(normalized == expected, "network normalization changed after input migration");

        std::ifstream bd_file(std::string(ARCH_SOURCE_DIR) + "/validation/burn/inputs/bd.par");
        const std::string bd_text((std::istreambuf_iterator<char>(bd_file)), {});
        auto trace = std::make_shared<arch::preview::ParameterReadTrace>(std::set<std::string>{}, true);
        auto capitalized = RuntimeParams::LoadText(without(bd_text, "xc12") + "XC12=0.5\n",
            "BurnOneZone", ConfigurationPurpose::InitialState, trace);
        require(arch::network::ReadInitialComposition(capitalized, network_species) == raw_fractions,
                "case-insensitive species input changed values");
        require(trace->reads().at("XC12").source == "explicit"
                && trace->reads().at("XC12").raw_value == std::optional<std::string>("0.5")
                && trace->units.at("XC12").unit == "1",
                "canonical species lookup lost original input observation");
        require(capitalized.Get<double>("XC12", -1) == 0.5,
                "explicit species spelling did not resolve");
        SpeciesManager wrong_network_species;
        NetAprox19::RegisterSpecies(wrong_network_species);
        bool wrong_network_rejected = false;
        try { (void)arch::network::ReadInitialComposition(network_input, wrong_network_species); }
        catch (const ConfigValueError& error) {
            wrong_network_rejected = error.code == "UNDECLARED_PARAMETER_ACCESS";
        }
        require(wrong_network_rejected, "unregistered species were silently initialized to zero");
        SimConfig unprepared;
        bool composition_rejected = false;
        try { (void)arch::network::ReadInitialComposition(unprepared, network_species); }
        catch (const ConfigValueError& error) { composition_rejected = error.code == "INCOMPLETE_CONFIGURATION"; }
        require(composition_rejected, "network accepted default-constructed configuration");
        network_input.physics.burn.smallx = 1e-15;
        composition_rejected = false;
        try { (void)arch::network::ReadInitialComposition(network_input, network_species); }
        catch (const ConfigValueError& error) { composition_rejected = error.code == "UNDECLARED_CONFIGURATION_CHANGE"; }
        require(composition_rejected, "network accepted modified preparation controls");

        std::cout << "PASS: aggregate declared loading without model or scientific resources\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

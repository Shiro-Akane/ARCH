import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))

from audit_architecture import audit_tree, _source_files


class CombinationAuditTests(unittest.TestCase):
    def test_audit_scope_prunes_configured_builds_and_nested_checkouts(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            self.populate_protected(root)
            for name in ("build-cpu", "custom-cache"):
                build = root / name
                (build / "CMakeFiles").mkdir(parents=True)
                (build / "CMakeCache.txt").write_text("configured build")
                (build / "CMakeLists.txt").write_text("file(GLOB sources *.cu)")
            nested = root / ".worktrees" / "other-revision"
            nested.mkdir(parents=True)
            (nested / ".git").write_text("gitdir: /another/checkout")
            (nested / "CMakeLists.txt").write_text("file(GLOB sources *.cu)")
            self.assertEqual(audit_tree(root), [])
            visited = {p.relative_to(root).parts[0] for p in _source_files(root)}
            self.assertTrue(visited.isdisjoint({"build-cpu", "custom-cache", ".worktrees"}))

    def test_scope_does_not_hide_untracked_source_or_build_named_modules(self):
        with tempfile.TemporaryDirectory() as temporary:
            # The caller's root can itself be called build; only descendants
            # are pruned. No Git index is required to discover new source.
            root = pathlib.Path(temporary) / "build"
            self.populate_protected(root)
            module = root / "src" / "build_helpers"
            module.mkdir()
            (module / "New.cpp").write_text("void run() { cpu_fallback(); }")
            (module / ".git").write_text("gitdir: /user/source/submodule")
            (module / "CMakeCache.txt").write_text("not a configured build root")
            self.assertIn("hidden CUDA fallback is forbidden: src/build_helpers/New.cpp",
                          audit_tree(root))

    object_helpers = """
function(arch_configure_cuda_backend_object target source)
    add_library(${target} OBJECT ${source})
endfunction()
function(arch_configure_cuda_host_object target source debug_level)
    add_library(${target} OBJECT ${source})
endfunction()
"""

    def hydro_family_definitions(self, eos):
        owner = "arch_cuda_backend_hydro_" + eos
        return (f"target_compile_definitions({owner} PRIVATE ARCH_CUDA_HYDRO_FLUX_FAMILY1)\n"
                f"target_compile_definitions({owner}_hll PRIVATE ARCH_CUDA_HYDRO_FLUX_FAMILY2)\n")

    def hydro_family_objects(self, eos="ideal", eos_source="Ideal"):
        owner = "arch_cuda_backend_hydro_" + eos
        source = f"src/cuda/runtime/hydro/CudaBackendHydro{eos_source}.cu"
        return (f"arch_configure_cuda_backend_object({owner} {source})\n"
                f"arch_configure_cuda_backend_object({owner}_hll {source})\n"
                + self.hydro_family_definitions(eos))

    def generated_route_files(self, kind="dense"):
        if kind == "custom":
            template = "cmake/templates/CudaCustomDenseRoute.cu.in"
            target = "arch_cuda_burn_${custom_eos_tag}_${custom_id}"
            source = "${ARCH_CUSTOM_REGISTRY_DIR}/burn_${custom_eos_tag}_${custom_id}.cu"
            directory = ""
        else:
            template = ("cmake/templates/CudaBurnDenseRoute.cu.in" if kind == "dense"
                        else "cmake/templates/CudaBurnSparseOwner.cu.in")
            target = ("arch_cuda_backend_burn_${eos_token}_${network_name}"
                      if kind == "dense"
                      else "arch_cuda_backend_sparse_${network_name}_${eos_token}")
            source = ("${route_dir}/${eos_token}_${network_name}.cu" if kind == "dense"
                      else "${route_dir}/${network_name}_${eos_token}.cu")
            directory = f'set(route_dir "${{CMAKE_CURRENT_BINARY_DIR}}/generated/cuda_{kind}_burn")'
        return {
            "CMakeLists.txt": self.object_helpers + "include(cmake/Routes.cmake)\n",
            "cmake/Routes.cmake": directory + f"""
set(route_target "{target}")
set(route_source "{source}")
configure_file({template} "${{route_source}}" @ONLY)
arch_configure_cuda_backend_object(${{route_target}} "${{route_source}}")
target_sources(arch_cuda_backend PRIVATE $<TARGET_OBJECTS:${{route_target}}>)
""",
            template: (ROOT / template).read_text(encoding="utf-8"),
        }

    def test_rejects_fast_math_for_shared_physics(self):
        for flag in ("-ffast-math", "-Ofast", "--use_fast_math",
                     "-fassociative-math", "-funsafe-math-optimizations"):
            with self.subTest(flag=flag):
                self.assert_rejected_with(
                    {"CMakeLists.txt": f'add_compile_options({flag})'},
                    "shared mathematics forbids")

    def test_header_guards_do_not_excuse_include_cycles(self):
        self.assert_rejected_with({
            "src/physics/A.h": '#pragma once\n#include "B.h"\n',
            "src/physics/B.h": '#pragma once\n#include "A.h"\n',
        }, "local header include cycle")

    def test_rejects_missing_explicit_relative_source_header(self):
        self.assert_rejected_with({
            "src/physics/A.h": '#include "../numerics/Missing.h"\n',
        }, "unresolved relative source include")

    def test_generated_bare_header_is_left_to_configured_compiler(self):
        self.assert_accepted({
            "src/physics/A.h": '#include "CustomNetworks.generated.h"\n',
        })

    def test_missing_project_header_is_not_mistaken_for_external_dependency(self):
        self.assert_rejected_with({
            "src/physics/A.h": '#include "physics/Retired.h"\n',
        }, "unresolved project source include")

    def test_sdk_prefix_is_not_guessed_from_a_matching_basename(self):
        self.assert_accepted({
            "src/physics/A.h": '#include "sdk/Properties.h"\n',
            "src/physics/Properties.h": '// unrelated project record\n',
        })

    def test_generic_burn_cannot_reintroduce_catalogue_through_helper(self):
        self.assert_rejected_with({
            "src/numerics/burnsolver/ode/ode_bd.h": '#include "../Helper.h"\n',
            "src/numerics/burnsolver/Helper.h": '#include "Networks.h"\n',
            "src/numerics/burnsolver/Networks.h": '// fixture catalogue\n',
        }, "generic burn mathematics must not include the network catalogue")

    def test_factory_may_include_catalogue_but_unrelated_basenames_are_not_edges(self):
        self.assert_accepted({
            "src/numerics/burnsolver/BurnDispatch.h": '#include "Networks.h"\n',
            "src/numerics/burnsolver/Networks.h": '// fixture catalogue\n',
            "src/numerics/burnsolver/ode/ode_bd.h": '#include "external/Networks.h"\n',
        })

    def test_shared_flux_operators_cannot_import_gravity_through_bridge(self):
        for operator in ("numerics/integrator/TimeIntegratorHelper.h",
                         "numerics/diffusion/DiffFlux.h",
                         "numerics/diffusion/DiffFluxMath.h"):
            for owner in ("HydroSourceBinding.h", "SelfGravity.h",
                          "GravitySolveTypes.h", "NewSourceOwner.h"):
                with self.subTest(operator=operator, owner=owner):
                    self.assert_rejected_with({
                        "src/" + operator: '#include "Bridge.h"\n',
                        "src/Bridge.h": f'#include "physics/gravity/{owner}"\n',
                        "src/physics/gravity/" + owner: '// fixture owner\n',
                    }, "shared flux operators must not import concrete gravity ownership")

    def test_shared_state_cannot_import_boundary_definition_indirectly(self):
        for owner in ("BoundaryDiagnostics.h", "BoundaryFlux.h", "NewWallOwner.h"):
            with self.subTest(owner=owner):
                self.assert_rejected_with({
                    "src/data/FluidState.h": '#include "Bridge.h"\n',
                    "src/Bridge.h": f'#include "physics/boundary/{owner}"\n',
                    "src/physics/boundary/" + owner: '// fixture owner\n',
                }, "shared fluid storage must not import boundary implementations")

    def test_hydro_interface_cannot_import_parser_through_value_bridge(self):
        for parser in ("core/config/RuntimeParams.h", "core/config/ConfigParser.h"):
            with self.subTest(parser=parser):
                self.assert_rejected_with({
                    "src/numerics/integrator/IHydroSolver.h": '#include "Values.h"\n',
                    "src/numerics/integrator/Values.h": f'#include "{parser}"\n',
                    "src/" + parser: '// fixture parser\n',
                }, "Hydro interface must not import configuration parsing")

    def test_actual_source_owner_and_forward_declared_attachments_are_allowed(self):
        for operator in ("numerics/integrator/TimeIntegratorHelper.h",
                         "numerics/diffusion/DiffFlux.h",
                         "numerics/diffusion/DiffFluxMath.h"):
            for declaration in ("GravitySourceTypes.h", "IGravityPolicy.h"):
                with self.subTest(operator=operator, declaration=declaration):
                    files = {
                        "src/" + operator: '#include "Bridge.h"\n',
                        "src/Bridge.h": f'#include "physics/gravity/{declaration}"\n',
                        "src/physics/gravity/" + declaration: '// borrowed interface/view\n',
                    }
                    self.assert_accepted(files)
                    # A permitted interface cannot launder a concrete owner.
                    self.assert_rejected_with({
                        **files,
                        "src/physics/gravity/" + declaration:
                            '#include "SelfGravity.h"\n',
                        "src/physics/gravity/SelfGravity.h": '// field owner\n',
                    }, "shared flux operators must not import concrete gravity ownership")
        self.assert_accepted({
            "src/numerics/integrator/HydroSolverImpl.h":
                '#include "TimeIntegratorHelper.h"\n'
                '#include "physics/gravity/HydroSourceBinding.h"\n',
            "src/numerics/integrator/TimeIntegratorHelper.h":
                'template<class Source> void evaluate(Source& source);\n',
            "src/physics/gravity/HydroSourceBinding.h": '// actual source owner\n',
            "src/data/FluidState.h":
                '#include <memory>\n'
                'namespace arch::boundary { struct BoundaryFluxCaptureStorage; }\n'
                'struct FluidState { std::shared_ptr<arch::boundary::BoundaryFluxCaptureStorage> capture; };\n',
            "src/numerics/integrator/IHydroSolver.h": 'struct NumericsConfig;\n',
            "src/physics/boundary/BoundaryDiagnostics.h": '// actual face owner\n',
        })

    def test_declaration_abi_cannot_import_eos_indirectly(self):
        self.assert_rejected_with({
            "src/cuda/runtime/burn/CudaBackendBurn.h": '#include "Helper.h"\n',
            "src/cuda/runtime/burn/Helper.h": '#include "physics/eos/HelmEos.h"\n',
            "src/physics/eos/HelmEos.h": '// fixture implementation\n',
        }, "CUDA declaration ABI must not import EOS implementations")

    def test_launch_types_cannot_import_operators_through_forwarding_header(self):
        for header in ("cuda/common/CudaLaunchConfig.h",
                       "cuda/runtime/diffusion/CudaBackendDiffusion.h",
                       "numerics/diffusion/DiffusionTypes.h"):
            for body in ("grid/Grid.h", "numerics/diffusion/DiffFlux.h",
                         "numerics/diffusion/DiffFluxMath.h",
                         "numerics/integrator/TimeIntegratorHelper.h"):
                with self.subTest(header=header, body=body):
                    self.assert_rejected_with({
                        "src/" + header: '#include "Bridge.h"\n',
                        "src/Bridge.h": f'#include "{body}"\n',
                        "src/" + body: '// fixture body\n',
                    }, "must not import grid or numerical operators")

    def test_cell_policy_and_workspace_must_not_import_host_or_nse(self):
        for header, imported in (
                ("driver/stages/DriverBurnPolicy.h", "core/config/RuntimeParams.h"),
                ("cuda/microphysics/common.h", "physics/nse/nse_solver.h")):
            with self.subTest(header=header):
                self.assert_rejected_with({
                    "src/" + header: f'#include "{imported}"\n',
                    "src/" + imported: '// fixture body\n',
                }, "must not import host iteration, parsing or NSE")

    def test_duck_typed_network_support_does_not_own_linear_provider(self):
        for body in ("core/config/RuntimeParams.h", "numerics/linalg/DenseWrap.h",
                     "numerics/linalg/SparseWrap.h"):
            with self.subTest(body=body):
                self.assert_rejected_with({
                    "src/physics/network/timmes_common/TimmesNetworkSupport.h":
                        f'#include "{body}"\n',
                    "src/" + body: '// fixture body\n',
                }, "network support must not import parsing or linear providers")

    def test_complete_eos_is_allowed_in_actual_owner(self):
        self.assert_accepted({
            "src/cuda/runtime/control/CudaBackendInternal.h": '#include "physics/eos/HelmEos.h"\n',
            "src/physics/eos/HelmEos.h": '// fixture body\n',
            "src/cuda/runtime/burn/CudaBackendBurn.h": '#include "physics/eos/eos.h"\n',
            "src/physics/eos/eos.h": 'struct IdealGasView;\n',
        })

    def test_sparse_allocation_reuse_must_not_import_complete_runtime(self):
        self.assert_rejected_with({
            "src/cuda/runtime/burn/sparse/CudaBackendBurnSparseImpl.cuh": '#include "cuda/runtime/control/CudaBackendInternal.h"\n',
            "src/cuda/runtime/control/CudaBackendInternal.h": '// fixture runtime owner\n',
        }, "typed sparse/allocation owner must not import the complete runtime layout")

    def test_layer_boundaries_reject_upward_or_host_loop_imports(self):
        for layer in ("io/hdf5/HDF5Writer.h", "driver/dispatch/PolicyDescriptor.h",
                      "cuda/runtime/CudaBackend.h"):
            with self.subTest(core_forbidden=layer):
                self.assert_rejected_with({
                    "src/core/config/Probe.h": f'#include "{layer}"\n',
                    "src/" + layer: '// fixture upper layer\n',
                }, "core headers must not import io, driver or cuda layers")
        for forbidden in ("amr/AMRControl.h", "physics/eos/IdealGas.h",
                          "driver/dispatch/PolicyDescriptor.h", "io/hdf5/HDF5Writer.h"):
            with self.subTest(interface_forbidden=forbidden):
                self.assert_rejected_with({
                    "src/interface/ProblemGenerator.h": f'#include "{forbidden}"\n',
                    "src/" + forbidden: '// fixture forbidden dependency\n',
                }, "case interface headers must not import AMR control, EOS implementations, io, driver or cuda")
        self.assert_rejected_with({
            "src/cuda/diffusion/DiffusionKernels.cuh": '#include "numerics/integrator/TimeIntegratorHelper.h"\n',
            "src/numerics/integrator/TimeIntegratorHelper.h": '// fixture host integrator\n',
        }, "CUDA diffusion kernels must not import Host diffusion/integrator loops")
        self.assert_rejected_with({
            "src/driver/stages/DriverStages.h": '#include "cuda/runtime/CudaBackend.h"\n',
            "src/cuda/runtime/CudaBackend.h": '// fixture cuda backend\n',
        }, "shared driver stage header must not import concrete CUDA runtime owner")

    def test_shared_build_contract_requires_strict_host_and_device(self):
        self.assert_rejected_with(
            {"CMakeLists.txt": "add_library(arch_build_contract INTERFACE)"},
            "one strict Host/CUDA build contract")
        self.assert_rejected_with(
            {"cmake/project/Application.cmake": "link_libraries(arch_build_contract)"},
            "directory-wide link_libraries() is forbidden")
        self.assert_rejected_with(
            {"cmake/project/Application.cmake": "target_include_directories(arch_build_contract INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)"},
            "arch_build_contract must not export global include directories")
        self.assert_rejected_with(
            {"cmake/project/Application.cmake": "target_include_directories(arch_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/cases)"},
            "nonexistent cases/ include path is forbidden")
        self.assert_rejected_with(
            {"cmake/project/Application.cmake": "target_include_directories(arch_cases PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)"},
            "simulation target arch_cases must only include public include/")

    def test_accepts_shared_strict_floating_point_contract(self):
        contract = """
add_library(arch_build_contract INTERFACE)
target_compile_options(arch_build_contract INTERFACE
    $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-fast-math;-ffp-contract=off>
    $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:--fmad=false;--ftz=false;--prec-div=true;--prec-sqrt=true;-Xcompiler=-fno-fast-math,-ffp-contract=off>)
target_link_options(arch_build_contract INTERFACE
    $<$<LINK_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-fast-math;-ffp-contract=off>
    $<$<LINK_LANG_AND_ID:CUDA,NVIDIA>:$<HOST_LINK:-fno-fast-math;-ffp-contract=off>>)
"""
        original = "-Xcompiler=-fno-fast-math,-ffp-contract=off"
        for flags in ("-fno-fast-math,-ffp-contract=off",
                      "-fno-fast-math,-fno-math-errno,-ffp-contract=off",
                      "-ffp-contract=off,-fno-math-errno,-fno-fast-math"):
            self.assert_accepted({"CMakeLists.txt": contract.replace(original,"-Xcompiler="+flags)})
        for flags in ("-fno-math-errno,-ffp-contract=off",
                      "-fno-fast-math,-fno-math-errno"):
            self.assert_rejected_with({"CMakeLists.txt": contract.replace(original,"-Xcompiler="+flags)},
                                      "one strict Host/CUDA build contract")

    def test_native_msvc_contract_preserves_both_host_fp_paths(self):
        contract = """
add_library(arch_build_contract INTERFACE)
if(MSVC)
target_compile_options(arch_build_contract INTERFACE
    $<$<COMPILE_LANGUAGE:CXX>:/fp:strict;/utf-8>
    $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:-Xcompiler=/fp:strict,/utf-8>)
else()
target_compile_options(arch_build_contract INTERFACE
    $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-fast-math;-ffp-contract=off>
    $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:-Xcompiler=-fno-fast-math,-ffp-contract=off>)
endif()
target_compile_options(arch_build_contract INTERFACE
    $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:--fmad=false;--ftz=false;--prec-div=true;--prec-sqrt=true>)
target_link_options(arch_build_contract INTERFACE
    $<$<LINK_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-fast-math;-ffp-contract=off>
    $<$<LINK_LANG_AND_ID:CUDA,NVIDIA>:$<HOST_LINK:-fno-fast-math;-ffp-contract=off>>)
"""
        self.assert_accepted({"CMakeLists.txt": contract})
        self.assert_accepted({"CMakeLists.txt": """
if(MSVC)
set(arch_windows_resource_sources ARCH.manifest)
else()
set(arch_windows_resource_sources ARCH.rc ARCH.manifest)
endif()
""" + contract})
        for strict in ("CXX>:/fp:strict", "-Xcompiler=/fp:strict"):
            self.assert_rejected_with(
                {"CMakeLists.txt": contract.replace(strict, strict.replace("strict", "precise"))},
                "native MSVC needs strict Host/CUDA floating-point options")
        self.assert_rejected_with(
            {"CMakeLists.txt": contract + "\nadd_compile_options(/fp:fast)\n"},
            "forbids fast-math/reassociation")

    protected = {
        "src/physics/diffusionCoe/diffusion_math.hpp": "double vie = iec * zbar * ymas * cint;",
        "src/core/config/ConfigParser.h": 'throw ConfigValueError(key, "INVALID_BOOLEAN",',
        "src/core/config/RuntimeParams.h": "arch::config::AnalyzeConfigurationInput; input.RequireDeclaredInputs();",
        "src/driver/schedule/DriverControl.h": "1.0e-12",
        "src/main.cpp": "config.Get<std::string>(\"log_dir\", config.io.out_dir)",
        "src/physics/eos/eos_Utils.h": "get_isentropic_state_at_pressure_factor",
        "src/physics/eos/tabular/Tabular3DEOS.h": "eos_utils",
        "src/physics/eos/tabular/Tabular4DEOS.h": "eos_utils",
        "src/core/config/UserInterface.h": "ProblemHelper.h",
        "src/core/problem/ProblemHelper.cpp": "eos_utils::get_isentropic_state_at_pressure_factor",
        "src/core/problem/ProblemHelper.h": "GetRootCellWidth",
        "simulation/SmoothAdvection/SmoothAdvection.cpp": "ProblemHelper::GetRootCellWidth",
        "simulation/DiffusionMode/DiffusionMode.cpp": "ProblemHelper::GetRootCellWidth",
        "simulation/Cellular/Cellular.par": "EOS_toolkit/tables/helmholtz/helm_table.dat",
    }

    @classmethod
    def populate_protected(cls, root):
        for relative, contents in cls.protected.items():
            target = root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(contents, encoding="utf-8")

    def audit_fixture(self, files):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            self.populate_protected(root)
            for relative_path, contents in files.items():
                target = root / relative_path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(contents, encoding="utf-8")
            return audit_tree(root)

    def assert_rejected(self, relative_path, contents):
        self.assertTrue(self.audit_fixture({relative_path: contents}), relative_path)

    def assert_rejected_with(self, files, expected):
        violations = self.audit_fixture(files)
        self.assertTrue(any(expected in violation for violation in violations), violations)

    def assert_accepted(self, files):
        self.assertEqual(self.audit_fixture(files), [])

    def test_rejects_formula_copy_filenames(self):
        for path, body in (
            ("src/cuda/HydroCore.cuh", 'double flux = rho * velocity;'),
            ("src/cuda/EosAdapter.cuh", 'return pressure_from_rho_T(rho, T);'),
            ("src/cuda/diffusion_device.cuh", 'double vie = iec * zbar;'),
            ("src/cuda/microphysics/custom_eos_device_owner.cpp", 'void upload_custom_table();'),
        ):
            with self.subTest(path=path):
                self.assert_rejected_with({path: body}, "formula-copy filename is forbidden: " + path)

    def test_rejects_retired_include_only_diagnostic_adapter(self):
        self.assert_rejected_with({
            "src/cuda/common/DiffusionConfigViewAdapter.h":
                "#pragma once\n"
                "#pragma GCC system_header\n"
                "#include \"numerics/diffusion/DiffFlux.h\"\n"
        }, "formula-copy filename")

    def test_rejects_diagnostic_adapter_with_owned_declaration(self):
        self.assert_rejected(
            "src/cuda/common/DiffusionConfigViewAdapter.h",
            "#pragma GCC system_header\n"
            "#include \"numerics/diffusion/DiffFlux.h\"\n"
            "inline int copied_formula(int value) { return value + 1; }\n")

    def test_accepts_only_pod_geometry_field_binding(self):
        relative = "src/cuda/hydro/GridGeometryAdapter.cuh"
        source = (ROOT / relative).read_text(encoding="utf-8")
        dependencies = {
            "src/cuda/common/CudaCommon.cuh": "// fixture device records\n",
            "src/numerics/curvilinear/GridMetrics.h": "// fixture shared metric interface\n",
        }
        self.assert_accepted({**dependencies, relative: source})
        for mutation in (
                source + "inline double copied_volume(double r) { return r * r; }",
                source.replace("grid.dx1,", "grid.dx1 * grid.dx1,"),
                source.replace("Geometry::Unsupported", "Geometry::Cartesian"),
                source.replace(", grid.x2_max, grid.je", ""),
                source.replace("grid.x2_max, grid.je", "grid.x2_max, grid.ie"),
                source.replace("grid.x1_min, grid.x2_min", "grid.x2_min, grid.x1_min")):
            with self.subTest(mutation=mutation[-100:]):
                self.assert_rejected_with({**dependencies, relative: mutation}, "formula-copy filename")

    def test_gravity_pod_split_does_not_authorize_grid_import_into_launch_abi(self):
        # The real source views remain annotation-only; an accidental Grid edge
        # must still reject every declaration ABI that borrows these PODs.
        relative = "src/physics/gravity/GravitySourceTypes.h"
        source = (ROOT / relative).read_text(encoding="utf-8")
        interfaces = {
            "src/cuda/runtime/hydro/CudaBackendHydro.h": '#include "physics/gravity/GravitySourceTypes.h"\n',
            "src/cuda/runtime/diffusion/CudaBackendDiffusion.h": '#include "cuda/runtime/hydro/CudaBackendHydro.h"\n',
            "src/cuda/common/CudaLaunchConfig.h": '#include "physics/gravity/GravitySourceTypes.h"\n',
        }
        dependencies = {
            "src/core/ArchPortability.h": "#define ARCH_INLINE inline\n",
            "src/grid/Grid.h": "struct Grid;\n",
        }
        self.assert_accepted({**dependencies, **interfaces, relative: source})
        forbidden = {**dependencies, **interfaces,
                     relative: source + '#include "grid/Grid.h"\n'}
        for owner in interfaces:
            self.assert_rejected_with(forbidden,
                "launch/types declarations must not import grid or numerical operators: "
                + owner.removeprefix("src/"))

    def test_diagnostics_and_comments_do_not_define_backend_rules(self):
        self.assert_accepted({
            "src/cuda/runtime/amr/CudaBackendMigration.cpp": """
// CPU fallback is forbidden; physical boundary mapping lives in shared plans.
void stage() { check(launch_plan(), "launch staged CUDA physical boundary"); }
""",
            "src/cuda/microphysics/linalg/CuDssSparseSolver.cpp": """
// Destructor cleanup is not a CPU fallback.
void cleanup() { throw Error("CUDA failure, no CPU fallback"); }
const char* explanation = R"note(physical boundary "outflow"
    fallback CPU)note";
""",
        })

    def test_diagnostic_stripping_keeps_actual_backend_fallback_and_rules(self):
        for source, expected in (
                ('// no CPU fallback\nvoid run() { cpu_fallback(); }', "hidden CUDA fallback"),
                ('void fill() { if (mode == "reflect") update(); }', "boundary-rule duplication"),
                ('void fill() { if ("periodic" != mode) update(); }', "boundary-rule duplication"),
                ('// physical boundary error\nvoid fill() { if (boundary_type == outflow) update(); }',
                 "boundary-rule duplication")):
            with self.subTest(source=source):
                self.assert_rejected_with({"src/cuda/transport.cu": source}, expected)

    def test_shared_wall_lookup_is_delegation_not_a_copied_boundary_rule(self):
        path="src/cuda/hydro/kernels/HydroFaceKernel.cuh"
        call="state.hydro_boundary.reflecting_side(direction, face_coordinate, lower, upper, wall_side);"
        self.assert_accepted({path:"void face() {"+call+"}"})
        for body in (call+'if (mode == "reflect") update();',
                     call.replace("state.hydro_boundary", "local"),
                     call.replace("face_coordinate", "guessed_face")):
            with self.subTest(body=body):
                self.assert_rejected_with({path:"void face() {"+body+"}"}, "boundary-rule duplication")
        self.assert_rejected_with({"src/cuda/transport.cu":"void face() {"+call+"}"}, "boundary-rule duplication")

    def test_device_poisson_reuses_only_the_original_executor_object(self):
        sources=("tests/host/gravity/test_composite_poisson.cpp "
                 "src/numerics/elliptic/CartesianPoisson.cpp src/numerics/elliptic/CompositePoisson.cpp "
                 "src/numerics/multigrid/HostMultigrid.cpp src/numerics/multigrid/CompositeMultigrid.cpp "
                 "src/numerics/multigrid/CompositeExecution.cpp src/physics/gravity/GravityBoundary.cpp")
        declaration="add_executable(arch_composite_poisson "+sources+")"
        link="target_link_libraries(arch_composite_poisson PRIVATE arch_cuda_gravity_execution CUDA::cudart)"
        self.assert_accepted({"CMakeLists.txt":declaration,"cmake/Tests.cmake":link})
        for bad_declaration,bad_link in ((declaration.replace("test_composite_poisson.cpp","other.cpp"),link),
                (declaration.replace(sources,sources+" extra.cpp"),link),
                (declaration,link.replace("arch_cuda_gravity_execution","arch_cuda_backend_core"))):
            with self.subTest(link=bad_link):
                self.assert_rejected_with({"CMakeLists.txt":bad_declaration,"cmake/Tests.cmake":bad_link},"canonical owner")

    def test_accepts_reviewed_cuda_infrastructure_owner_names(self):
        self.assert_accepted({
            "src/cuda/runtime/control/CudaBackendCore.cpp":
                "void quiesce_runtime();",
            "src/cuda/microphysics/eos/owners/helm_eos_device_owner.h":
                "struct HelmTableOwner;",
            "src/cuda/microphysics/eos/owners/helm_eos_device_owner.cpp":
                "void upload_helm_table();",
            "src/cuda/microphysics/eos/owners/tabular3_eos_device_owner.h":
                "struct Tabular3TableOwner;",
            "src/cuda/microphysics/eos/owners/tabular3_eos_device_owner.cpp":
                "void upload_tabular3_table();",
            "src/cuda/microphysics/eos/owners/tabular4_eos_device_owner.h":
                "struct Tabular4TableOwner;",
            "src/cuda/microphysics/eos/owners/tabular4_eos_device_owner.cpp":
                "void upload_tabular4_table();",
        })

    def test_rejects_second_runner(self):
        self.assert_rejected("src/cuda/CudaRunner.cu", "int main() { return 0; }")

    def test_rejects_cuda_stage_controllers(self):
        for path, body in (
            ("src/cuda/RKController.cu", 'for (int stage = 0; stage < 3; ++stage) {}'),
            ("src/cuda/RKLController.cu", 'for (int stage = 0; stage < 3; ++stage) {}'),
            ("src/cuda/solver.cuh", 'for (int stage = 0; stage < 3; ++stage) launch();'),
        ):
            with self.subTest(path=path):
                self.assert_rejected_with({path: body}, "complete CUDA RK/RKL controller is forbidden: " + path)

    def test_rejects_cuda_boundary_rules(self):
        for path, body in (
            ("src/cuda/Boundary.cuh", 'void fill_boundary() {}'),
            ("src/cuda/primitive.cu", 'boundary_type = outflow'),
            ("src/cuda/halo.cuh", 'if (boundary_type == outflow) update();'),
        ):
            with self.subTest(path=path):
                self.assert_rejected_with({path: body}, "CUDA boundary-rule duplication is forbidden: " + path)

    def test_rejects_production_cuda_glob(self):
        self.assert_rejected("CMakeLists.txt", "file(GLOB_RECURSE cuda *.cu)\nadd_executable(ARCH ${cuda})")

    def test_rejects_noncanonical_cuda_objects(self):
        for declaration in (
            'target_sources(ARCH PRIVATE $<TARGET_OBJECTS:cuda>)',
            'target_sources(ARCH PRIVATE $<TARGET_OBJECTS:backend>)',
        ):
            with self.subTest(declaration=declaration):
                self.assert_rejected_with({"CMakeLists.txt": declaration}, "OBJECT files may enter only their canonical owner")

    def test_rejects_legacy_cuda_entrypoints(self):
        self.assert_rejected("src/cuda/main_cuda.cu", "int main() { return 0; }")

    def test_rejects_hidden_fallback_and_authority_regression(self):
        self.assert_rejected("src/driver/schedule/DriverControl.h", "if (cuda_failed) use_cpu_fallback();\n1e-14")

    def test_rejects_missing_protected_file(self):
        with tempfile.TemporaryDirectory() as temporary:
            self.assertTrue(audit_tree(pathlib.Path(temporary)))

    def test_rejects_retired_helm_path(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            self.populate_protected(root)
            (root / "simulation/Cellular/Cellular.par").write_text(
                "EOS_toolkit/eos_tabular/helmholtz/helm_table.dat", encoding="utf-8")
            self.assertTrue(audit_tree(root))

    def test_rejects_historical_controller_identifier(self):
        self.assert_rejected("src/cuda/primitive.cu", "CudaAuthorityIntegrator loop;")

    def test_rejects_generic_cpu_fallback(self):
        self.assert_rejected("src/driver/Execution.cpp", "if (failed) cpu fallback")

    def test_rejects_direct_cuda_inputs_to_arch(self):
        cases = (
            ("add_executable(ARCH src/cuda/primitive.cu)", "ARCH must not compile CUDA sources directly"),
            ("target_sources(ARCH PRIVATE ${cuda_sources})", "ARCH must not receive CUDA sources or CUDA variables"),
        )
        for declaration, diagnostic in cases:
            with self.subTest(declaration=declaration):
                self.assert_rejected_with({"CMakeLists.txt": declaration}, diagnostic)

    def test_rejects_duplicate_cuda_source_owners(self):
        for declaration in (
            'add_library(x OBJECT cuda.cu)\nadd_library(y STATIC cuda.cu)',
            'add_library(x STATIC cuda.cu)\nadd_library(y STATIC cuda.cu)',
        ):
            with self.subTest(declaration=declaration):
                self.assert_rejected_with({"CMakeLists.txt": declaration}, "a CUDA source may not have multiple target owners")

    def test_cmake_modules_are_audited_for_flags_and_source_globs(self):
        for contents, expected in (
                ("target_compile_options(component PRIVATE --use_fast_math)", "shared mathematics forbids"),
                ("file(GLOB sources *.cu)", "source glob is forbidden"),
                ("target_sources(ARCH PRIVATE $<TARGET_OBJECTS:foreign>)", "canonical owner")):
            with self.subTest(contents=contents):
                self.assert_rejected_with({"cmake/Module.cmake": contents}, expected)
        self.assert_accepted({"cmake/Module.cmake":
            '# --use_fast_math is forbidden\n#[=[ do not use -Ofast ]=]\nset(label "#metadata")'})

    def test_rejects_cross_module_duplicate_cuda_compilation(self):
        self.assert_rejected_with({
            "CMakeLists.txt": "add_library(one STATIC src/cuda/transport.cu)",
            "cmake/Duplicate.cmake":
                'add_library(two STATIC "${CMAKE_CURRENT_SOURCE_DIR}/src/cuda/transport.cu")',
        }, "multiple target owners")

    def test_helper_and_direct_compilation_share_global_ownership(self):
        self.assert_rejected_with({
            "CMakeLists.txt": self.object_helpers + """
arch_configure_cuda_backend_object(arch_cuda_backend_amr_migration
    src/cuda/amr/RegridMigration.cu)
""",
            "cmake/Duplicate.cmake": "add_executable(copy src/cuda/amr/RegridMigration.cu)",
        }, "multiple target owners")

    def test_duplicate_helper_compilation_is_not_object_reuse(self):
        registration = """
arch_configure_cuda_backend_object(arch_cuda_backend_amr_migration
    src/cuda/amr/RegridMigration.cu)
"""
        self.assert_rejected_with({
            "CMakeLists.txt": self.object_helpers + registration,
            "cmake/Duplicate.cmake": registration,
        }, "only once per target")

    def test_accepts_exact_hydro_flux_family_object_pairs(self):
        for eos, eos_source in (("ideal", "Ideal"), ("helm", "Helm"),
                                ("tabular3", "Tabular3"), ("tabular4", "Tabular4")):
            with self.subTest(eos=eos):
                self.assert_accepted({"CMakeLists.txt": self.object_helpers
                                      + self.hydro_family_objects(eos, eos_source)})

    def test_accepts_hydro_pair_definitions_in_a_separate_cmake_module(self):
        definitions = self.hydro_family_definitions("ideal")
        objects = self.hydro_family_objects().replace(definitions, "")
        self.assert_accepted({"CMakeLists.txt": self.object_helpers + objects,
                              "cmake/FamilyDefinitions.cmake": definitions})

    def test_accepts_direct_canonical_hydro_flux_family_object_pair(self):
        objects = self.hydro_family_objects().replace(
            "arch_configure_cuda_backend_object(", "add_library(")
        objects = objects.replace(" src/cuda/runtime/hydro/", " OBJECT src/cuda/runtime/hydro/")
        self.assert_accepted({"CMakeLists.txt": objects})

    def test_hydro_family_exception_rejects_a_third_source_owner(self):
        self.assert_rejected_with({
            "CMakeLists.txt": self.object_helpers + self.hydro_family_objects(),
            "cmake/ExtraOwner.cmake":
                "add_executable(copy src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)",
        }, "multiple target owners")

    def test_hydro_family_pair_does_not_authorize_an_unrelated_source(self):
        objects = self.hydro_family_objects().replace(
            "src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu",
            "src/cuda/runtime/diffusion/CudaBackendDiffusion.cu")
        self.assert_rejected_with({"CMakeLists.txt": self.object_helpers + objects},
                                  "canonical owners")
        self.assert_rejected_with({"CMakeLists.txt": self.object_helpers + objects},
                                  "multiple target owners")

    def test_hydro_family_pair_does_not_authorize_nonobject_compilation(self):
        objects = self.hydro_family_objects().replace(
            "arch_configure_cuda_backend_object(", "add_library(")
        objects = objects.replace(" src/cuda/runtime/hydro/", " STATIC src/cuda/runtime/hydro/")
        self.assert_rejected_with({"CMakeLists.txt": objects}, "multiple target owners")

    def test_hydro_family_pair_rejects_duplicate_compilation_per_target(self):
        for duplicate in (
                "arch_configure_cuda_backend_object(arch_cuda_backend_hydro_ideal "
                "src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)",
                "target_sources(arch_cuda_backend_hydro_ideal_hll PRIVATE "
                "src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)"):
            with self.subTest(duplicate=duplicate):
                self.assert_rejected_with({
                    "CMakeLists.txt": self.object_helpers + self.hydro_family_objects(),
                    "cmake/Duplicate.cmake": duplicate,
                }, "only once per target")

    def test_hydro_family_targets_require_exact_private_family_definitions(self):
        objects = self.hydro_family_objects()
        expected = "target-private definitions"
        for family in ("1", "2"):
            marker = "ARCH_CUDA_HYDRO_FLUX_FAMILY" + family
            for mutation in (
                    objects.replace("PRIVATE " + marker, "PUBLIC " + marker),
                    objects.replace("PRIVATE " + marker, "INTERFACE " + marker),
                    objects.replace(marker, "ARCH_CUDA_HYDRO_FLUX_FAMILY" + ("2" if family == "1" else "1")),
                    objects.replace(marker, marker + "=1"),
                    objects.replace(marker, marker + " ARCH_CUDA_HYDRO_FLUX_FAMILY" + ("2" if family == "1" else "1")),
                    objects.replace(marker, "OTHER_DEFINITION"),
                    objects.replace(marker, "")):
                with self.subTest(family=family, mutation=mutation):
                    self.assert_rejected_with({"CMakeLists.txt": self.object_helpers + mutation},
                                              expected)

    def test_hydro_family_definition_cannot_be_missing_or_repeated_across_modules(self):
        objects = self.hydro_family_objects()
        definitions = self.hydro_family_definitions("ideal")
        self.assert_rejected_with({"CMakeLists.txt": self.object_helpers
                                  + objects.replace(definitions, "")},
                                  "target-private definitions")
        self.assert_rejected_with({"CMakeLists.txt": self.object_helpers + objects,
                                  "cmake/DuplicateDefinitions.cmake": definitions},
                                  "target-private definitions")

    def test_unpaired_hydro_owner_still_requires_its_private_family_definition(self):
        self.assert_rejected_with({"CMakeLists.txt": self.object_helpers
                                  + "arch_configure_cuda_backend_object("
                                  "arch_cuda_backend_hydro_ideal "
                                  "src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)"},
                                  "target-private definitions")

    def test_newtonian_binding_objects_are_private_to_the_dispatch_archive(self):
        link = "target_sources(arch_solver_dispatch PRIVATE $<TARGET_OBJECTS:arch_newtonian_bindings>)"
        self.assert_accepted({"CMakeLists.txt": link})
        for mutation in (
                link.replace("arch_solver_dispatch", "arch_core"),
                link.replace("PRIVATE", "PUBLIC"),
                link.replace("arch_newtonian_bindings", "other"),
                link.replace("target_sources", "target_link_libraries")):
            self.assert_rejected_with({"CMakeLists.txt": mutation}, "canonical owner")
        self.assert_rejected_with(
            {"CMakeLists.txt": "target_link_libraries(arch_core PRIVATE arch_newtonian_bindings)"},
            "only in the dispatch archive")

    def test_accepts_exact_focused_production_object_reuse(self):
        self.assert_accepted({"CMakeLists.txt": self.object_helpers + """
arch_configure_cuda_backend_object(arch_cuda_backend_amr_migration
    src/cuda/amr/RegridMigration.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_amr_indicators
    src/cuda/amr/RefinementIndicators.cu)
add_library(arch_cuda_backend STATIC
    $<TARGET_OBJECTS:arch_cuda_backend_amr_migration>
    $<TARGET_OBJECTS:arch_cuda_backend_amr_indicators>)
add_executable(arch_cuda_regrid_migration tests/cuda/amr/test_cuda_regrid_migration.cu
    $<TARGET_OBJECTS:arch_cuda_backend_amr_migration>)
add_executable(arch_cuda_refinement_indicators tests/cuda/amr/test_refinement_indicators.cpp
    $<TARGET_OBJECTS:arch_cuda_backend_amr_indicators>)
"""})

    def test_rejects_object_reuse_by_unrelated_executable_or_test_source(self):
        valid = """add_executable(arch_cuda_regrid_migration
    tests/cuda/amr/test_cuda_regrid_migration.cu
    $<TARGET_OBJECTS:arch_cuda_backend_amr_migration>)"""
        for invalid in (
                valid.replace("add_executable(arch_cuda_regrid_migration", "add_executable(other"),
                valid.replace("tests/cuda/amr/test_cuda_regrid_migration.cu", "src/main.cpp"),
                valid.replace("arch_cuda_backend_amr_migration", "arch_cuda_backend_amr_indicators"),
                valid.replace("add_executable", "add_library"),
                "target_link_libraries(other PRIVATE arch_cuda_backend_amr_migration)"):
            with self.subTest(invalid=invalid):
                self.assert_rejected_with({"CMakeLists.txt": invalid}, "canonical owner")

    def test_accepts_exact_grid_metrics_production_object_reuse(self):
        self.assert_accepted({"CMakeLists.txt": self.object_helpers + """
arch_configure_cuda_backend_object(arch_cuda_backend_grid_metrics
    src/cuda/common/GridMetricsCache.cu)
add_library(arch_cuda_backend STATIC $<TARGET_OBJECTS:arch_cuda_backend_grid_metrics>)
add_executable(arch_cuda_grid_metrics_cache tests/cuda/grid/test_grid_metrics_cache.cu
    $<TARGET_OBJECTS:arch_cuda_backend_grid_metrics>)
"""})

    def test_grid_metrics_object_requires_exact_source_owner_and_consumer(self):
        registration = """arch_configure_cuda_backend_object(arch_cuda_backend_grid_metrics
    src/cuda/common/GridMetricsCache.cu)
"""
        consumer = """add_executable(arch_cuda_grid_metrics_cache
    tests/cuda/grid/test_grid_metrics_cache.cu
    $<TARGET_OBJECTS:arch_cuda_backend_grid_metrics>)"""
        for invalid in (
                registration.replace("common/GridMetricsCache.cu", "common/OtherCache.cu") + consumer,
                registration.replace("arch_cuda_backend_grid_metrics", "other_metrics") + consumer,
                registration + consumer.replace("add_executable(arch_cuda_grid_metrics_cache", "add_executable(other"),
                registration + consumer.replace("tests/cuda/grid/test_grid_metrics_cache.cu", "src/main.cpp"),
                registration + consumer.replace("arch_cuda_backend_grid_metrics", "arch_cuda_backend_amr_migration"),
                registration + consumer.replace("add_executable", "add_library"),
                registration + consumer.replace("tests/cuda/grid/test_grid_metrics_cache.cu", "tests/cuda/grid/test_grid_metrics_cache.cu extra.cpp"),
                registration + "target_link_libraries(other PRIVATE arch_cuda_backend_grid_metrics)"):
            with self.subTest(invalid=invalid):
                self.assert_rejected_with({"CMakeLists.txt": self.object_helpers + invalid},
                                          "canonical owner")

    def test_grid_metrics_test_cannot_recompile_the_production_source(self):
        self.assert_rejected_with({
            "CMakeLists.txt": self.object_helpers + """
arch_configure_cuda_backend_object(arch_cuda_backend_grid_metrics
    src/cuda/common/GridMetricsCache.cu)
""",
            "cmake/Tests.cmake": """add_executable(arch_cuda_grid_metrics_cache
    tests/cuda/grid/test_grid_metrics_cache.cu src/cuda/common/GridMetricsCache.cu)""",
        }, "multiple target owners")

    def test_reduction_contract_reuses_only_its_gravity_object(self):
        definition = ("add_executable(arch_cuda_reduction_contract "
                      "tests/cuda/runtime/test_cuda_reduction_contract.cu)\n")
        linkage = "target_link_libraries(arch_cuda_reduction_contract PRIVATE arch_cuda_gravity_execution)"
        self.assert_accepted({"CMakeLists.txt": definition+linkage})
        for invalid in (
                definition.replace("test_cuda_reduction_contract.cu","other.cu")+linkage,
                definition+linkage.replace("arch_cuda_gravity_execution","arch_cuda_backend_core"),
                definition+linkage.replace("arch_cuda_reduction_contract","other_test")):
            self.assert_rejected_with({"CMakeLists.txt":invalid},"canonical owner")

    def test_accepts_exact_burn_resource_object_links(self):
        for name, extra, provider in (
                ("policy", " src/core/files/FileFingerprint.cpp", "arch_build_contract"),
                ("controller", "", "arch_core")):
            target = f"arch_cuda_burn_{name}_parity"
            source = f"tests/cuda/microphysics/burn/test_burn_{name}_parity.cu"
            definition = f"add_executable({target} {source}{extra})"
            linkage = f"""target_link_libraries({target} PRIVATE
                arch_cuda_backend_eos_helm arch_cuda_backend_eos_species
                arch_cuda_backend_eos_utils {provider} CUDA::cudart)"""
            with self.subTest(target=target):
                self.assert_accepted({"CMakeLists.txt": definition,
                                      "cmake/Tests.cmake": linkage})
            for invalid_definition, invalid_linkage in (
                    (definition.replace(source, "src/main.cpp"), linkage),
                    (definition.replace(source, source + " extra.cpp"), linkage),
                    (definition, linkage.replace("arch_cuda_backend_eos_helm", "arch_cuda_backend_core")),
                    (definition, linkage.replace(target, "other"))):
                with self.subTest(linkage=invalid_linkage, definition=invalid_definition):
                    self.assert_rejected_with({"CMakeLists.txt": invalid_definition,
                                               "cmake/Tests.cmake": invalid_linkage}, "canonical owner")

    def test_runtime_params_requires_both_migrated_configuration_gates(self):
        valid = self.protected["src/core/config/RuntimeParams.h"]
        for mutation in (
                valid.replace("arch::config::AnalyzeConfigurationInput", ""),
                valid.replace("input.RequireDeclaredInputs();", ""),
                "parser.GetBool"):
            with self.subTest(mutation=mutation):
                self.assert_rejected_with(
                    {"src/core/config/RuntimeParams.h": mutation},
                    "protected mainline authority changed: src/core/config/RuntimeParams.h")

    def test_burn_controller_keeps_exact_helper_and_object_ownership(self):
        definition = """add_executable(arch_cuda_burn_controller_parity
            tests/cuda/microphysics/burn/test_burn_controller_parity.cu)"""
        linkage = """target_link_libraries(arch_cuda_burn_controller_parity PRIVATE
            arch_cuda_backend_eos_helm arch_cuda_backend_eos_species
            arch_cuda_backend_eos_utils arch_core CUDA::cudart)"""
        self.assert_accepted({"CMakeLists.txt": definition, "cmake/Tests.cmake": linkage})
        mutations = (
            ("missing-core", definition, linkage.replace("arch_core", "arch_build_contract")),
            ("duplicate-helper", definition.replace(".cu)", ".cu src/core/config/CompositionInput.cpp)"), linkage),
            ("replaced-test", definition.replace("test_burn_controller_parity.cu", "other.cu"), linkage),
            ("extra-backend", definition, linkage.replace("PRIVATE", "PRIVATE arch_cuda_backend_core")),
            ("missing-object", definition, linkage.replace("arch_cuda_backend_eos_helm", "")),
            ("replaced-object", definition, linkage.replace("arch_cuda_backend_eos_helm", "arch_cuda_backend_eos_tabular3")),
            ("reordered-objects", definition, linkage.replace(
                "arch_cuda_backend_eos_helm arch_cuda_backend_eos_species",
                "arch_cuda_backend_eos_species arch_cuda_backend_eos_helm")),
        )
        for name, bad_definition, bad_linkage in mutations:
            with self.subTest(mutation=name):
                self.assert_rejected_with(
                    {"CMakeLists.txt": bad_definition, "cmake/Tests.cmake": bad_linkage},
                    "canonical owner")

    def test_accepts_module_host_helper_with_root_definition(self):
        self.assert_accepted({
            "CMakeLists.txt": self.object_helpers,
            "cmake/Hosts.cmake": """
arch_configure_cuda_host_object(arch_cuda_backend_sparse_factory
    "${CMAKE_CURRENT_SOURCE_DIR}/src/cuda/runtime/burn/sparse/CudaBackendBurnSparseFactory.cpp" -g1)
arch_configure_cuda_host_object(arch_cuda_backend_migration
    src/cuda/runtime/amr/CudaBackendMigration.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_indicators
    src/cuda/runtime/amr/CudaBackendIndicators.cpp -g1)
target_sources(arch_cuda_backend PRIVATE $<TARGET_OBJECTS:arch_cuda_backend_sparse_factory>
    $<TARGET_OBJECTS:arch_cuda_backend_migration> $<TARGET_OBJECTS:arch_cuda_backend_indicators>)
""",
        })

    def test_rejects_cross_module_helper_source_swap(self):
        self.assert_rejected_with({
            "CMakeLists.txt": self.object_helpers,
            "cmake/Hosts.cmake": """
arch_configure_cuda_host_object(arch_cuda_backend_sparse_factory
    "${CMAKE_CURRENT_SOURCE_DIR}/src/cuda/runtime/amr/CudaBackendMigration.cpp" -g1)
""",
        }, "Host OBJECT libraries must keep their canonical owners")

    def test_accepts_generated_dense_sparse_custom_backend_delegates(self):
        for kind in ("dense", "sparse", "custom"):
            with self.subTest(kind=kind):
                self.assert_accepted(self.generated_route_files(kind))

    def test_dense_delegates_cannot_revert_to_species_only_cutoff(self):
        for kind in ("dense", "custom"):
            files = self.generated_route_files(kind)
            for path in tuple(files):
                if path.endswith('.cu.in'):
                    files[path] = files[path].replace(
                        'BurnLimits::uses_compact_matrix(Network::ODE_NEQ)',
                        'Network::NUM_SPECIES <= BurnLimits::MAX_SPECIES')
            self.assert_rejected_with(files, 'shared-implementation delegates')

    def test_generated_routes_require_matching_template_source_and_target(self):
        for kind in ("dense", "sparse", "custom"):
            for before, after in (
                    ("set(route_target \"arch_cuda", "set(route_target \"other_cuda"),
                    (".cu\")", "_copy.cu\")"),
                    ("target_sources(arch_cuda_backend", "target_sources(ARCH"),
                    ("${route_source}\" @ONLY", "${unrelated}\" @ONLY"),
                    ("@ONLY", "COPYONLY")):
                with self.subTest(kind=kind, before=before):
                    files = self.generated_route_files(kind)
                    files["cmake/Routes.cmake"] = files["cmake/Routes.cmake"].replace(before, after)
                    self.assert_rejected_with(files, "generated CUDA binding")

    def test_generated_route_reassignment_and_extra_compilation_fail_closed(self):
        for extra in (
                'set(route_target "other")',
                'set(route_source "${route_dir}/second.cu")',
                'add_executable(copy "${route_source}")',
                'target_sources(arch_cuda_backend PRIVATE "${route_source}")',
                'arch_configure_cuda_backend_object(${route_target} "${route_source}")',
                'target_sources(other PRIVATE $<TARGET_OBJECTS:${route_target}>)'):
            with self.subTest(extra=extra):
                files = self.generated_route_files()
                files["cmake/Routes.cmake"] += extra
                self.assert_rejected_with(files, "generated CUDA binding")

    def test_generated_route_cannot_be_linked_into_second_owner(self):
        for argument in ("${route_target}", "$<TARGET_OBJECTS:${route_target}>"):
            with self.subTest(argument=argument):
                files = self.generated_route_files()
                files["cmake/Routes.cmake"] += f"target_link_libraries(other PRIVATE {argument})"
                self.assert_rejected_with(files, "canonical owner")

    def test_generated_routes_require_reviewed_existing_template(self):
        files = self.generated_route_files()
        del files["cmake/templates/CudaBurnDenseRoute.cu.in"]
        self.assert_rejected_with(files, "generated CUDA binding")
        files = self.generated_route_files()
        files["cmake/Routes.cmake"] = files["cmake/Routes.cmake"].replace(
            "cmake/templates/CudaBurnDenseRoute.cu.in", "cmake/templates/Other.cu.in")
        self.assert_rejected_with(files, "generated CUDA binding")

    def test_generated_templates_cannot_copy_numerics_or_skip_shared_route(self):
        for kind in ("dense", "sparse", "custom"):
            original = self.generated_route_files(kind)
            template = next(path for path in original if path.endswith(".cu.in"))
            for mutation in (
                    original[template] + "\ndouble own_rhs(double y) { return y * y; }\n",
                    original[template] + "\nconst double own_energy = 3.0 * 2.0;\n",
                    original[template].replace("return ", "return alternate_", 1)):
                with self.subTest(kind=kind, mutation=mutation[-100:]):
                    files = dict(original)
                    files[template] = mutation
                    self.assert_rejected_with(files, "templates must remain shared-implementation delegates")

    def test_rejects_duplicate_cuda_source_within_one_target(self):
        self.assert_rejected(
            "CMakeLists.txt",
            "add_library(x STATIC cuda.cu cuda.cu)")

    def test_rejects_unconditional_cmake_feature_guard(self):
        self.assert_rejected(
            "CMakeLists.txt",
            "if(TRUE)\nadd_executable(arch_cuda_test test.cu)\nendif()")

    def test_rejects_production_cuda_backend_under_testing_guard(self):
        self.assert_rejected(
            "CMakeLists.txt",
            "if(BUILD_TESTING)\nadd_library(arch_cuda_backend STATIC x.cu)\nendif()")

    def test_rejects_duplicate_runtime_probe_owner(self):
        self.assert_rejected(
            "CMakeLists.txt",
            "target_sources(ARCH PRIVATE src/driver/RuntimeProbe.cpp)")

    def test_rejects_e3_resolution_regression_markers(self):
        for marker in (
                "resolve_execution_plan_bypassed",
                "handwritten_network_mapping",
                "parse_ode_again",
                "probe_after_backend_construction",
                "allocate_backend_before_resolution",
                "requested_omitted=",
                "mutate_plan_after_sidecar"):
            with self.subTest(marker=marker):
                self.assert_rejected(
                    "src/driver/SolverDispatch.cpp", marker)

    def test_rejects_e3_ownership_regression_markers(self):
        markers = {
            "retained_block": "src/cuda/runtime/control/CudaBackendStore.cpp",
            "retained_pool_index": "src/cuda/runtime/control/CudaBackendStore.cpp",
            "upload_current_fluid_state":
                "src/cuda/runtime/control/CudaBackendStore.cpp",
            "allocate_and_initialize":
                "src/cuda/runtime/control/CudaBackendResources.cpp",
            "leaked_helm_owner":
                "src/cuda/microphysics/eos/owners/helm_eos_device_owner.cpp",
            "recomputed_boundary_sources":
                "src/cuda/runtime/control/CudaBackendResources.cpp",
            "get_rkl_coeffs_drifted":
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
        }
        for marker, owner in markers.items():
            with self.subTest(marker=marker, owner=owner):
                self.assert_rejected(owner, marker)

    def test_rejects_incomplete_bounded_hydro_lowering(self):
        self.assert_rejected(
            "src/cuda/hydro/policies/HydroIntegratorPolicies.cuh",
            "void launch_bounded_hydro_stage();")

    def test_rejects_explicit_cuda_owned_stage_loops(self):
        for marker in ("stage_loop_owned_by_cuda", "cuda_owned_rkl_loop"):
            with self.subTest(marker=marker):
                self.assert_rejected("src/cuda/stage.cuh", marker)

    def test_rejects_cuda_runtime_accepting_mutable_config(self):
        self.assert_rejected(
            "src/cuda/runtime/CudaBackend.h",
            "void make(const SimConfig& launch);")

    def test_accepts_one_owner_with_repeated_source_metadata(self):
        self.assert_accepted({
            "CMakeLists.txt":
                "add_executable(one tests/cuda/hydro/test_cuda_hydro_block.cu)\n"
                "set_source_files_properties(tests/cuda/hydro/test_cuda_hydro_block.cu "
                "PROPERTIES LANGUAGE CXX)"
        })

    def test_accepts_bounded_e3_stage_seams_without_a_controller(self):
        self.assert_accepted({
            "src/cuda/hydro/policies/HydroIntegratorPolicies.cuh":
                "/** @file HydroIntegratorPolicies.cuh */\n"
                "void launch_one_bounded_hydro_stage();",
            "src/cuda/diffusion/DiffusionSolver.cuh":
                "/** @file DiffusionSolver.cuh */\n"
                "void launch_one_bounded_diffusion_stage();",
            "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":
                "#include \"cuda/hydro/policies/HydroIntegratorPolicies.cuh\"\n"
                "#include \"cuda/diffusion/DiffusionSolver.cuh\""
        })

    def test_accepts_split_cuda_backend_object_assembly(self):
        self.assert_accepted({
            "CMakeLists.txt":
                "add_library(arch_cuda_backend_burn_ideal OBJECT "
                "src/cuda/runtime/burn/routes/CudaBackendBurnIdeal.cu)\n"
                "add_library(arch_cuda_backend STATIC runtime.cu "
                "$<TARGET_OBJECTS:arch_cuda_backend_burn_ideal>)\n"
                "target_link_libraries(ARCH PRIVATE arch_cuda_backend)\n"
        })

    def test_accepts_canonical_split_cuda_backend_helper(self):
        self.assert_accepted({
            "CMakeLists.txt":
                "function(arch_configure_cuda_backend_object target source)\n"
                "  add_library(${target} OBJECT ${source})\n"
                "endfunction()\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_burn_ideal "
                "src/cuda/runtime/burn/routes/CudaBackendBurnIdeal.cu)\n"
                "add_library(arch_cuda_backend STATIC runtime.cu "
                "$<TARGET_OBJECTS:arch_cuda_backend_burn_ideal>)\n"
        })

    def test_accepts_canonical_functional_device_objects(self):
        self.assert_accepted({
            "CMakeLists.txt":
                "function(arch_configure_cuda_backend_object target source)\n"
                "  add_library(${target} OBJECT ${source})\n"
                "endfunction()\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_hydro_ideal "
                "src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)\n"
                "arch_configure_cuda_backend_object(arch_cuda_backend_hydro_ideal_hll "
                "src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_hydro_helm "
                "src/cuda/runtime/hydro/CudaBackendHydroHelm.cu)\n"
                "arch_configure_cuda_backend_object(arch_cuda_backend_hydro_helm_hll "
                "src/cuda/runtime/hydro/CudaBackendHydroHelm.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_hydro_tabular3 "
                "src/cuda/runtime/hydro/CudaBackendHydroTabular3.cu)\n"
                "arch_configure_cuda_backend_object(arch_cuda_backend_hydro_tabular3_hll "
                "src/cuda/runtime/hydro/CudaBackendHydroTabular3.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_hydro_tabular4 "
                "src/cuda/runtime/hydro/CudaBackendHydroTabular4.cu)\n"
                "arch_configure_cuda_backend_object(arch_cuda_backend_hydro_tabular4_hll "
                "src/cuda/runtime/hydro/CudaBackendHydroTabular4.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_diffusion "
                "src/cuda/runtime/diffusion/CudaBackendDiffusion.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_exchange "
                "src/cuda/runtime/amr/CudaBackendExchange.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_amr_flux "
                "src/cuda/runtime/amr/CudaBackendAmrFlux.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_burn_tabular3d_aprox13 "
                "src/cuda/runtime/burn/routes/tabular3/CudaBackendBurnTabular3DAprox13.cu)\n"
                "arch_configure_cuda_backend_object("
                "arch_cuda_backend_burn_tabular4d_iso7 "
                "src/cuda/runtime/burn/routes/tabular4/CudaBackendBurnTabular4DIso7.cu)\n"
                "add_library(arch_cuda_backend STATIC runtime.cu "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_ideal> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_ideal_hll> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_helm> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_helm_hll> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular3> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular3_hll> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular4> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular4_hll> "
                "$<TARGET_OBJECTS:arch_cuda_backend_diffusion> "
                "$<TARGET_OBJECTS:arch_cuda_backend_exchange> "
                "$<TARGET_OBJECTS:arch_cuda_backend_amr_flux> "
                "$<TARGET_OBJECTS:arch_cuda_backend_burn_tabular3d_aprox13> "
                "$<TARGET_OBJECTS:arch_cuda_backend_burn_tabular4d_iso7>)\n"
                + "".join(self.hydro_family_definitions(eos) for eos in
                          ("ideal", "helm", "tabular3", "tabular4"))
        })

    def test_accepts_canonical_functional_host_objects(self):
        self.assert_accepted({
            "CMakeLists.txt":
                "function(arch_configure_cuda_host_object "
                "target source debug_level)\n"
                "  add_library(${target} OBJECT ${source})\n"
                "endfunction()\n"
                "arch_configure_cuda_host_object("
                "arch_cuda_backend_eos_helm "
                "src/cuda/microphysics/eos/owners/helm_eos_device_owner.cpp -g0)\n"
                "arch_configure_cuda_host_object("
                "arch_cuda_backend_core "
                "src/cuda/runtime/control/CudaBackendCore.cpp -g1)\n"
                "arch_configure_cuda_host_object("
                "arch_cuda_backend_hydro_control "
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp -g1)\n"
                "add_library(arch_cuda_backend STATIC "
                "$<TARGET_OBJECTS:arch_cuda_backend_eos_helm> "
                "$<TARGET_OBJECTS:arch_cuda_backend_core> "
                "$<TARGET_OBJECTS:arch_cuda_backend_hydro_control>)\n"
        })

    def test_rejects_swapped_canonical_backend_object_source(self):
        for target in ("arch_cuda_backend_hydro_ideal", "arch_cuda_backend_hydro_ideal_hll"):
            with self.subTest(target=target):
                self.assert_rejected(
                    "CMakeLists.txt",
                    "function(arch_configure_cuda_backend_object target source)\n"
                    "  add_library(${target} OBJECT ${source})\n"
                    "endfunction()\n"
                    "arch_configure_cuda_backend_object("
                    + target + " "
                    "src/cuda/runtime/diffusion/CudaBackendDiffusion.cu)\n")

    def test_rejects_swapped_canonical_host_object_source(self):
        self.assert_rejected_with({
            "CMakeLists.txt":
                "function(arch_configure_cuda_host_object "
                "target source debug_level)\n"
                "  add_library(${target} OBJECT ${source})\n"
                "endfunction()\n"
                "arch_configure_cuda_host_object("
                "arch_cuda_backend_core "
                "src/cuda/runtime/control/CudaBackendResources.cpp -g1)\n"
        }, "CUDA Host OBJECT libraries must keep their canonical owners")

    def test_rejects_wrong_canonical_host_object_debug_policy(self):
        self.assert_rejected_with({
            "CMakeLists.txt":
                "function(arch_configure_cuda_host_object "
                "target source debug_level)\n"
                "  add_library(${target} OBJECT ${source})\n"
                "endfunction()\n"
                "arch_configure_cuda_host_object("
                "arch_cuda_backend_core "
                "src/cuda/runtime/control/CudaBackendCore.cpp -g0)\n"
        }, "CUDA Host OBJECT libraries must keep their canonical owners")

    def test_accepts_only_central_resolver_fallback_reason_field(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = pathlib.Path(temporary)
            self.populate_protected(root)
            target = root / "src/driver/dispatch/capability/BackendCapabilities.h"
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(
                "enum class ComputeBackend { Cpu, Cuda }; "
                "struct BackendResolution { ComputeBackend requested_backend; ComputeBackend resolved_backend; "
                "const char* fallback_reason; };",
                encoding="utf-8")
            self.assertEqual(audit_tree(root), [])

    def test_accepts_resolved_fallback_reason_sidecar_read(self):
        self.assert_accepted({
            "src/driver/SolverDispatch.cpp":
                "output << resolution.fallback_reason; "
                "if (resolution.resolved_backend == ComputeBackend::Cpu) {}"
        })

    def test_run_query_only_displays_central_resolution_reason(self):
        path = "src/api/inspection/ExecutionPreflight.cpp"
        display = "export_value(ready.backend.fallback_reason);"
        self.assert_accepted({path: display})
        self.assert_rejected_with({
            path: display + " if (cuda_failed) cpu_fallback();"
        }, "hidden CUDA fallback")
        self.assert_rejected_with({
            path: "struct Result { const char* fallback_reason; };"
        }, "hidden CUDA fallback")

    def test_schema_parameter_default_is_not_backend_fallback(self):
        self.assert_accepted({
            "src/api/configuration/Configuration.cpp":
                "export_value(definition.fallback); export_value(info.cpu_supported);"
        })
        self.assert_rejected_with({
            "src/api/configuration/Configuration.cpp":
                "export_value(definition.fallback); if (cuda_failed) cpu_fallback();"
        }, "hidden CUDA fallback")

    def test_strict_boolean_error_authority_is_preserved(self):
        self.assert_rejected_with({
            "src/core/config/ConfigParser.h": "bool GetBool() { return false; }"
        }, "protected mainline authority changed: src/core/config/ConfigParser.h")

    def test_rejects_fallback_reason_field_outside_central_resolver(self):
        self.assert_rejected(
            "src/driver/Execution.cpp",
            "struct Result { const char* fallback_reason; }; // cpu cuda")

    def test_rejects_generic_fallback_inside_central_resolver_path(self):
        self.assert_rejected(
            "src/driver/dispatch/capability/BackendCapabilities.h",
            "if (cuda_failed) cpu_fallback();")

    def test_rejects_cuda_burn_route_without_caller_workspace(self):
        self.assert_rejected_with({
            "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp":
                "void CudaBackend::execute_burn() {\n"
                "  launch_cuda_burn_route(nullptr, block.burn_candidates.get(), "
                "block.burn_statuses.get(), block.burn_summary.get());\n"
                "  quiesce();\n"
                "  impl_->runtime_counters.kernel_count += 2;\n"
                "}\n"
        }, "CUDA burn routes must consume the caller workspace")

    def test_accepts_split_runtime_completion_contracts(self):
        self.assert_accepted({
            "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":
                "double CudaBackend::compute_hydro_dt() {\n"
                "  launch_cuda_backend_hydro_dt(); quiesce();\n"
                "  impl_->runtime_counters.kernel_count += 2; return 1.0;\n"
                "}\n"
                "void CudaBackend::execute_hydro_stage() {\n"
                "  launch_cuda_backend_hydro_stage_batch(); quiesce();\n"
                "  impl_->runtime_counters.kernel_count += 1;\n"
                "}\n"
                "void CudaBackend::execute_physical_boundary() {\n"
                "  launch_cuda_backend_boundary_plan(); quiesce();\n"
                "  for (const auto& phase : block.boundary.phases) use(phase);\n"
                "}\n",
            "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp":
                "double CudaBackend::compute_diffusion_dt() {\n"
                "  launch_cuda_backend_diffusion_dt(); quiesce();\n"
                "  impl_->runtime_counters.kernel_count += 1; return 1.0;\n"
                "}\n"
                "void CudaBackend::execute_diffusion_stage() {\n"
                "  launch_cuda_backend_diffusion_stage(); quiesce();\n"
                "  impl_->runtime_counters.kernel_count += 1;\n"
                "}\n"
                "void CudaBackend::execute_burn() {\n"
                "  launch_cuda_burn_route("
                "block.burn_workspace_storage.get(), "
                "block.burn_candidates.get(), block.burn_statuses.get(), "
                "block.burn_summary.get());\n"
                "  quiesce(); impl_->runtime_counters.kernel_count += 2;\n"
                "}\n",
        })

    def test_rejects_split_runtime_completion_before_quiescence(self):
        cases = {
            "compute_diffusion_dt_batch": (
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
                "launch_cuda_backend_diffusion_dt_batch();"),
            "execute_diffusion_stage_batch": (
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
                "launch_cuda_backend_diffusion_stage_batch();"),
            "execute_burn_batch": (
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
                "launch_cuda_burn_route(block.burn_workspace_storage.get(), "
                "block.burn_candidates.get(), block.burn_statuses.get(), scratch.get() + index);"),
            "compute_hydro_dt_batch": (
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp",
                "launch_cuda_backend_hydro_dt();"),
            "execute_hydro_stage_batch": (
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp",
                "launch_cuda_backend_hydro_stage_batch();"),
            "execute_physical_boundary_batch": (
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp",
                "launch_cuda_backend_boundary_batch();"),
            "compute_hydro_dt": (
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp",
                "launch_cuda_backend_hydro_dt();"),
            "execute_hydro_stage": (
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp",
                "launch_cuda_backend_hydro_stage_batch();"),
            "compute_diffusion_dt": (
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
                "launch_cuda_backend_diffusion_dt();"),
            "execute_diffusion_stage": (
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
                "launch_cuda_backend_diffusion_stage();"),
            "execute_burn": (
                "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
                "launch_cuda_burn_route("
                "block.burn_workspace_storage.get(), "
                "block.burn_candidates.get(), block.burn_statuses.get(), "
                "block.burn_summary.get());"),
        }
        for function_name, (owner, launch) in cases.items():
            with self.subTest(function_name=function_name):
                self.assert_rejected_with({
                    owner:
                        f"void CudaBackend::{function_name}() {{\n"
                        f"  {launch}\n"
                        "  impl_->runtime_counters.kernel_count += 1;\n"
                        "  quiesce();\n"
                        "}\n"
                }, f"CUDA bounded work must quiesce before completion: "
                   f"{function_name}")

    physical_boundary_wrappers = """
state::CompletionToken CudaBackend::execute_physical_boundary_batch(
    std::span<const backend::BackendStateAccess> accesses,
    state::StateVersion version, state::CompletionToken expected)
{
    validate_hydro_batch_accesses(accesses, accesses.empty()
        ? state::StateSlot::Current : accesses.front().slot);
    return impl_->execute_physical_boundary_batch(accesses, version, expected,
        [&](backend::BackendStateAccess access) -> CudaBlockRuntime& {
            return impl_->require_block(access);
        });
}
state::CompletionToken CudaBackend::execute_physical_boundary_batch(
    backend::BackendTopologyStoreTransaction& transaction,
    std::span<const backend::BackendStateAccess> accesses,
    state::StateVersion version, state::CompletionToken expected)
{
    auto& staged = require_staged_boundary_transaction(transaction);
    return impl_->execute_physical_boundary_batch(accesses, version, expected,
        [&](backend::BackendStateAccess access) -> CudaBlockRuntime& {
            if (access.slot != state::StateSlot::Current)
                throw std::invalid_argument("staged boundary requires Current");
            return resolve_staged_block(staged, access);
        });
}
"""
    physical_boundary_impl_prefix = """
state::CompletionToken CudaBackend::Impl::execute_physical_boundary_batch(
    std::span<const backend::BackendStateAccess> accesses,
    state::StateVersion version, state::CompletionToken expected,
    const BlockResolver& resolve)
{
"""
    physical_boundary_impl_work = """
    launch_cuda_backend_boundary_batch();
    checked_quiesce("synchronize CUDA backend");
    runtime_counters.kernel_count += kernels;
    return expected;
"""

    def test_accepts_exact_physical_boundary_batch_impl_delegation(self):
        owner = "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp"
        self.assert_accepted({owner: self.physical_boundary_wrappers
            + self.physical_boundary_impl_prefix + self.physical_boundary_impl_work + "}"})
        # Keep the original direct single-owner recipe valid as well.
        self.assert_accepted({owner:
            "auto CudaBackend::execute_physical_boundary_batch() {"
            "launch_cuda_backend_boundary_batch(); quiesce();"
            "impl_->runtime_counters.kernel_count += kernels; }"})

    def test_physical_boundary_delegate_requires_unique_same_file_impl(self):
        owner = "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp"
        impl = self.physical_boundary_impl_prefix + self.physical_boundary_impl_work + "}"
        for bodies in ("", impl + impl, impl.replace("BlockResolver&", "OtherResolver&")):
            with self.subTest(bodies=bodies):
                self.assert_rejected_with({owner: self.physical_boundary_wrappers + bodies},
                    "CUDA physical boundary delegate requires its unique Impl owner")
        self.assert_rejected_with({owner: self.physical_boundary_wrappers,
            "src/cuda/runtime/control/CudaBackendCore.cpp": impl},
            "CUDA runtime function has the wrong functional owner")
        for wrong_owner in ("src/cuda/runtime/control/CudaBackendCore.cpp",
                            "src/cuda/transport.cu"):
            with self.subTest(wrong_owner=wrong_owner):
                self.assert_rejected_with({wrong_owner: self.physical_boundary_wrappers + impl},
                    "CUDA runtime function has the wrong functional owner")

    def test_physical_boundary_impl_requires_launch_fence_then_count(self):
        owner = "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp"
        launch = "launch_cuda_backend_boundary_batch();"
        fence = 'checked_quiesce("synchronize CUDA backend");'
        count = "runtime_counters.kernel_count += kernels;"
        for work in (launch + count, fence + launch + count,
                     launch + count + fence, launch + count + fence + count,
                     "launch_cuda_backend_hydro_stage_batch();" + fence + count,
                     launch + fence + count + launch):
            with self.subTest(work=work):
                self.assert_rejected_with({owner: self.physical_boundary_wrappers
                    + self.physical_boundary_impl_prefix + work + "}"},
                    "CUDA bounded work must quiesce before completion: execute_physical_boundary_batch")

    def test_physical_boundary_delegate_rejects_wrong_resolvers_and_extra_work(self):
        owner = "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp"
        impl = self.physical_boundary_impl_prefix + self.physical_boundary_impl_work + "}"
        wrappers = self.physical_boundary_wrappers
        for changed in (
                wrappers.replace("require_staged_boundary_transaction(transaction)",
                                 "require_other_transaction(transaction)"),
                wrappers.replace("return resolve_staged_block(staged, access);",
                                 "return impl_->require_block(access);"),
                wrappers.replace("access.slot != state::StateSlot::Current",
                                 "access.slot != state::StateSlot::Next"),
                wrappers.replace("accesses, version, expected,", "accesses, version, other,"),
                wrappers.replace("    validate_hydro_batch_accesses(",
                                 "    auto extra = 1 + 2; validate_hydro_batch_accesses("),
                wrappers.replace("    auto& staged =", "    launch_extra_work(); auto& staged ="),
                wrappers + wrappers):
            with self.subTest(changed=changed):
                self.assert_rejected_with({owner: changed + impl},
                    "CUDA physical boundary delegate must retain exact committed/staged resolvers")

    def test_accepts_exact_scalar_batch_delegates(self):
        self.assert_accepted({
            "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":
                "double CudaBackend::compute_hydro_dt() {\n"
                "return compute_hydro_dt_batch({&current, 1}, cfl).front(); }\n"
                "auto CudaBackend::compute_hydro_dt_batch() {\n"
                "launch_cuda_backend_hydro_dt_batch(); quiesce();\n"
                "impl_->runtime_counters.kernel_count += 2; }\n"
                "auto CudaBackend::execute_hydro_stage() {\n"
                "return execute_hydro_stage_batch({&current, 1}, descriptor, dt, expected); }\n"
                "auto CudaBackend::execute_hydro_stage_batch() {\n"
                "launch_cuda_backend_hydro_stage_batch(); quiesce();\n"
                "impl_->runtime_counters.kernel_count += 1; }\n",
        })

    def test_hydro_cfl_batch_requires_its_launch_before_fence_and_publication(self):
        prefix="auto CudaBackend::compute_hydro_dt_batch() {"
        launch="launch_cuda_backend_hydro_dt_batch();"
        count="impl_->runtime_counters.kernel_count += 2;"
        for body in (launch+count, "quiesce();"+launch+count,
                     launch+count+"quiesce();",
                     "launch_cuda_backend_hydro_dt(); quiesce();"+count):
            self.assert_rejected_with({
                "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":prefix+body+"}"},
                "CUDA bounded work must quiesce before completion: compute_hydro_dt_batch")

    def test_accepts_exact_microphysics_batch_delegates(self):
        self.assert_accepted({
            "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp":
                "double CudaBackend::compute_diffusion_dt() {"
                "return compute_diffusion_dt_batch({&current, 1}).front(); }\n"
                "double CudaBackend::compute_diffusion_dt_batch() {"
                "launch_cuda_backend_diffusion_dt_batch(); quiesce();"
                "impl_->runtime_counters.kernel_count += 2; }\n"
                "void CudaBackend::execute_diffusion_stage() {"
                "return execute_diffusion_stage_batch({&current, 1}, plan, descriptor, dt, dt_fe, expected); }\n"
                "void CudaBackend::execute_diffusion_stage_batch() {"
                "launch_cuda_backend_diffusion_stage_batch(); quiesce();"
                "impl_->runtime_counters.kernel_count += 2; }\n"
                "void CudaBackend::execute_burn() {"
                "return execute_burn_batch({&current, 1}, dt, expected).front(); }\n"
                "void CudaBackend::execute_burn_batch() {"
                "launch_cuda_burn_route(block.burn_workspace_storage.get(), block.burn_candidates.get(), "
                "block.burn_statuses.get(), scratch.get() + index); quiesce();"
                "impl_->runtime_counters.kernel_count += 2; }\n",
        })

    def test_rejects_unowned_microphysics_delegates(self):
        for name, body in {
            "compute_diffusion_dt": "return compute_diffusion_dt_batch({&current, 1}).front();",
            "execute_diffusion_stage": "return execute_diffusion_stage_batch({&current, 1}, plan, descriptor, dt, dt_fe, expected);",
            "execute_burn": "return execute_burn_batch({&current, 1}, dt, expected).front();",
        }.items():
            with self.subTest(name=name):
                self.assert_rejected_with({
                    "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp":
                        f"void CudaBackend::{name}() {{ {body} }}\n",
                }, "CUDA scalar delegate requires its batch owner")

    def test_rejects_scalar_delegate_without_batch_owner(self):
        self.assert_rejected_with({
            "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":
                "double CudaBackend::compute_hydro_dt() {\n"
                "return compute_hydro_dt_batch({&current, 1}, cfl).front(); }\n",
        }, "CUDA scalar delegate requires its batch owner")

    def test_rejects_enqueue_hidden_before_scalar_delegate(self):
        self.assert_rejected_with({
            "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":
                "double CudaBackend::compute_hydro_dt() {\n"
                "launch_cuda_backend_hydro_dt();\n"
                "return compute_hydro_dt_batch({&current, 1}, cfl).front(); }\n",
        }, "CUDA bounded work must quiesce before completion")

    def test_rejects_boundary_quiescence_from_another_function(self):
        self.assert_rejected_with({
            "src/cuda/runtime/hydro/CudaBackendHydroControl.cpp":
                "void unrelated() { launch_cuda_backend_boundary_plan(); "
                "quiesce(); for (const auto& phase : "
                "block.boundary.phases) use(phase); }\n"
                "void CudaBackend::execute_physical_boundary() {\n"
                "  launch_cuda_backend_boundary_plan();\n"
                "  for (const auto& phase : block.boundary.phases) use(phase);\n"
                "}\n"
        }, "CUDA boundary completion must follow stream quiescence")

    def test_rejects_runtime_function_in_legacy_monolith(self):
        self.assert_rejected_with({
            "src/cuda/runtime/CudaBackend.cu":
                "void CudaBackend::execute_hydro_stage() {\n"
                "  launch_cuda_backend_hydro_stage_batch(); quiesce();\n"
                "  impl_->runtime_counters.kernel_count += 1;\n"
                "}\n"
        }, "CUDA runtime function has the wrong functional owner")

    def test_rejects_cuda_burn_route_without_failed_nse_continuation(self):
        self.assert_rejected(
            "src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp",
            "execute_burn_policy_cell_without_failed_nse_continuation();")

    def test_rejects_cuda_burn_limiter_using_full_host_state(self):
        self.assert_rejected(
            "src/driver/Driver.h",
            "DriverBurn::combine_full_host_state_minimum();")


if __name__ == "__main__":
    unittest.main()

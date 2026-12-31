"""Public presets, caller-supplied Release flags and host linker/LTO controls."""
import json
import os
from pathlib import Path
import runpy
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class HydroBuildTests(unittest.TestCase):
    def test_device_pool_check_follows_the_actual_windows_and_linux_edge(self):
        api = runpy.run_path(str(ROOT / "validation/srhd/build_graph.py"))
        for sep, suffix in (("/", ".o"), ("\\", ".obj")):
            name = "CMakeFiles/stage.dir/src/cuda/srhd/DeviceStep.cpp" + suffix
            target = name.replace("/", sep)
            self.assertEqual(api["outputs"]("cc -c source -o " + target), {name})
            edge = "\nbuild " + target + ": CXX source\n  pool = "
            other = "\n\nbuild next: CXX next.cpp\n  pool = arch_cuda_heavy\n"
            self.assertTrue(api["heavy_owner"](edge + "arch_cuda_heavy" + other, name))
            for pool in ("arch_regular", "arch_cuda_heavy_extra", ""):
                self.assertFalse(api["heavy_owner"](edge + pool + other, name))
            self.assertFalse(api["heavy_owner"](other, name))

    @unittest.skipUnless(shutil.which("cmake"), "CMake is required")
    def test_model_request_fails_before_toolchain_and_downloads(self):
        for value in ("NEWTONIAN;SRHD", "", "OFF", "newtonian", "GRHD", "srhd", "Both"):
            with self.subTest(value=value), tempfile.TemporaryDirectory() as directory:
                command = ["cmake", "-S", str(ROOT), "-B", directory,
                           "-DARCH_HYDRO_MODELS=" + value,
                           "-DCMAKE_C_COMPILER=deliberately-missing-compiler"]
                result = subprocess.run(command, text=True, capture_output=True, timeout=30)
                self.assertNotEqual(result.returncode, 0)
                output = " ".join(result.stderr.split())
                expected = "Invalid ARCH_HYDRO_MODELS"
                self.assertIn(expected, output)
                self.assertIn("-DARCH_HYDRO_MODELS=NEWTONIAN", output)
                self.assertNotIn("deliberately-missing-compiler", output)

    @unittest.skipUnless(
        os.name == "posix" and all(shutil.which(tool) for tool in ("cmake", "ninja", "c++")),
        "POSIX C++, CMake and Ninja are required",
    )
    def test_common_target_survives_removal_of_newtonian_owners(self):
        # Exercise the actual application graph without configuring providers.
        # Only this fixture clears the internal list. An empty solver is never
        # offered by the public project or linked as a runnable executable.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for folder in ("cmake", "src", "include", "simulation"):
                (root / folder).symlink_to(ROOT / folder, target_is_directory=True)
            project = (
                "cmake_minimum_required(VERSION 3.22)\n"
                "include(cmake/project/HydroModels.cmake)\n"
                "project(HydroOwners LANGUAGES CXX)\n"
                "set(ARCH_CUSTOM_NETWORK_ROOT \"${CMAKE_CURRENT_SOURCE_DIR}/src/physics/network/custom\")\n"
                "if(PRUNE_TEST_OWNERS)\n"
                "  set(ARCH_ENABLED_HYDRO_MODELS \"\")\n"
                "endif()\n"
                "include(cmake/project/Application.cmake)\n")
            (root / "CMakeLists.txt").write_text(project)
            build = root / "build"

            def commands(target):
                return subprocess.check_output(
                    ["ninja", "-C", str(build), "-t", "commands", target], text=True, timeout=30)

            owners = ("arch_newtonian_bindings", "arch_newtonian_initialization",
                      "arch_gravity_cpu", "arch_diffusion_math")
            for prune in ("OFF", "ON"):
                configure = subprocess.run(
                    ["cmake", "-S", str(root), "-B", str(build), "-G", "Ninja",
                     "-DPRUNE_TEST_OWNERS=" + prune], text=True, capture_output=True, timeout=60)
                self.assertEqual(configure.returncode, 0, configure.stdout + configure.stderr)
                self.assertIn("ARCH_HYDRO_MODELS:STRING=NEWTONIAN", (build / "CMakeCache.txt").read_text())
                common = commands("arch_hydro_common")
                for name in ("arch_core", "arch_physics", "arch_numerics", "arch_klu", "arch_run_identity"):
                    self.assertIn(name + ".dir/", common)
                for name in owners + ("arch_driver_runtime", "arch_solver_dispatch", "arch_cases"):
                    self.assertNotIn(name + ".dir/", common)
                full = commands("ARCH")
                for name in owners:
                    self.assertEqual(name + ".dir/" in full, prune == "OFF", name)
                self.assertNotIn("-DARCH_HYDRO_MODELS", full)
                if prune == "OFF":
                    self.assertIn("arch_newtonian_bindings.dir/src/driver/dispatch/bindings/DispatchHydro.cpp", full)
                    self.assertIn("arch_newtonian_initialization.dir/src/core/problem/ProblemHelper.cpp", full)
                    self.assertIn("ARCH_CASE_SOURCE_SHA256", full)
                    self.assertNotIn("CMakeFiles/arch_srhd", full)
                    self.assertNotIn("/src/physics/srhd/", full)


    @unittest.skipUnless(
        os.name == "posix" and all(shutil.which(tool) for tool in ("cmake", "ninja", "c++")),
        "POSIX C++, CMake and Ninja are required",
    )
    def test_reconfigure_selected_equations_in_one_directory(self):
        # Follow the ARCH link target, not dormant rules from a previous model.
        # build_graph.py also checks the full compile database and CLI.
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for folder in ("cmake", "src", "include"):
                (root / folder).symlink_to(ROOT / folder, target_is_directory=True)
            for source in (ROOT / "simulation").rglob("*.cpp"):
                target = root / source.relative_to(ROOT)
                target.parent.mkdir(parents=True, exist_ok=True)
                target.symlink_to(source)
            # Local cases and their boundaries are independent of built-in names.
            custom = root / "simulation/LocalProblem"
            custom.mkdir()
            for name in ("case.cpp", "physical_boundary.cpp"):
                (custom / name).write_text("// test registration source\n")
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "include(cmake/project/HydroModels.cmake)\n"
                "project(Equations LANGUAGES CXX)\n"
                "set(ARCH_CUSTOM_NETWORK_ROOT \"${CMAKE_CURRENT_SOURCE_DIR}/src/physics/network/custom\")\n"
                "set(ARCH_BUILD_SRHD_CUDA 0)\n"
                "include(cmake/project/Application.cmake)\n")
            build = root / "build"
            for mode in ("NEWTONIAN", "BOTH", "SRHD", "BOTH", "NEWTONIAN"):
                with self.subTest(mode=mode):
                    config = subprocess.run(
                        ["cmake", "-S", str(root), "-B", str(build), "-G", "Ninja",
                         "-DARCH_HYDRO_MODELS=" + mode], text=True, capture_output=True, timeout=60)
                    self.assertEqual(config.returncode, 0, config.stdout + config.stderr)
                    graph = subprocess.check_output(
                        ["ninja", "-C", str(build), "-t", "commands", "ARCH"], text=True, timeout=30)
                    newtonian, srhd = mode != "SRHD", mode != "NEWTONIAN"
                    for path in ("src/driver/dispatch/bindings/DispatchHydro.cpp",
                                 "src/numerics/elliptic/CartesianPoisson.cpp", "simulation/Sod/Sod.cpp",
                                 "simulation/LocalProblem/case.cpp", "simulation/LocalProblem/physical_boundary.cpp"):
                        self.assertEqual(path in graph, newtonian, path)
                    for path in ("src/driver/srhd/Evolution.cpp", "src/io/srhd/Checkpoint.cpp",
                                 "simulation/SrWave/SrWave.cpp"):
                        self.assertEqual(path in graph, srhd, path)
                    self.assertIn("simulation/BurnGradient/BurnGradient.cpp", graph)
                    catalog = (build / "generated/BuiltinHydroCases.inc").read_text()
                    self.assertIn('{"Gaussian", HydroCase::Newtonian}', catalog)
                    self.assertIn('{"SrWave", HydroCase::Wave}', catalog)
                    self.assertNotIn("LocalProblem", catalog)
                    for flag, value, count in (("NEWTONIAN", newtonian, 4), ("SRHD", srhd, 4),
                                               ("SRHD_CUDA", False, 2 if srhd else 0)):
                        prefix = "-DARCH_REGISTER_" + flag + "="
                        self.assertEqual(graph.count(prefix), count, flag)
                        self.assertEqual(graph.count(prefix + str(int(value))), count, flag)
                    self.assertNotIn("/cuda/srhd/", graph)

    @unittest.skipUnless(
        os.name == "posix" and all(shutil.which(tool) for tool in ("cmake", "ninja", "c++")),
        "POSIX C++, CMake and Ninja are required",
    )
    def test_case_uses_selected_network_ids_without_private_headers(self):
        # Compile one probe with the real case target's include and definition
        # contract. Selection changes in-place, including an empty registry.
        with tempfile.TemporaryDirectory(prefix="arch case ") as directory:
            root = Path(directory) / "project"
            root.mkdir()
            for folder in ("cmake", "src", "include", "simulation"):
                (root / folder).symlink_to(ROOT / folder, target_is_directory=True)
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "include(cmake/project/HydroModels.cmake)\n"
                "project(CaseRegistry LANGUAGES CXX)\n"
                "include(cmake/project/Application.cmake)\n"
                "target_sources(arch_cases PRIVATE probe.cpp)\n"
                "target_compile_definitions(arch_cases PRIVATE EXPECTED_ID=${EXPECTED_ID})\n")
            (root / "probe.cpp").write_text(
                '#include "src/core/policy/PolicyIds.h"\n'
                '#if __has_include("CustomNetworks.generated.h")\n'
                '#error "Generated network implementations visible to a case"\n#endif\n'
                'static_assert(arch::dispatch::parse_network_id("custom:sample").ok == (EXPECTED_ID == 1));\n'
                'static_assert(arch::dispatch::parse_network_id("custom:other").ok == (EXPECTED_ID == 2));\n')
            for name in ("sample", "other"):
                package = root.parent / "packages" / name
                package.mkdir(parents=True)
                (package / "Net.h").touch()
                (package / "Net.cpp").touch()
                (package / "network.cmake").write_text(
                    f"set(ARCH_CUSTOM_NETWORK_ID {name})\n"
                    f"set(ARCH_CUSTOM_NETWORK_TYPE Net_{name})\n"
                    'set(ARCH_CUSTOM_NETWORK_HEADER "${CMAKE_CURRENT_LIST_DIR}/Net.h")\n'
                    'set(ARCH_CUSTOM_NETWORK_SOURCE "${CMAKE_CURRENT_LIST_DIR}/Net.cpp")\n')
                (package / "manifest.json").write_text(json.dumps({
                    "schema_version": 1, "generator_version": 3, "network_id": name, "species_count": 3}))
            build = root / "build"
            for expected, name in enumerate(("", "sample", "other")):
                packages = root.parent / ("packages" if name else "empty")
                packages.mkdir(exist_ok=True)
                with self.subTest(network=name):
                    for cmd in (["cmake", "-S", root, "-B", build, "-G", "Ninja",
                                 "-DARCH_CUSTOM_NETWORK_ROOT=" + str(packages),
                                 "-DARCH_CUSTOM_NETWORKS=" + name, "-DEXPECTED_ID=" + str(expected)],
                                ["ninja", "-C", build, "CMakeFiles/arch_cases.dir/probe.cpp.o"]):
                        result = subprocess.run(cmd, text=True, capture_output=True, timeout=60)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class BuildPresetTests(unittest.TestCase):
    def effective_preset(self, presets, name):
        # Inheriting presets only declare their deltas, so resolve the full
        # inherited generator and cache variable set exactly like CMake.
        effective = {"cacheVariables": {}}
        preset = presets[name]
        if "inherits" in preset:
            parent = self.effective_preset(presets, preset["inherits"])
            effective.update({key: value for key, value in parent.items()
                              if key != "cacheVariables"})
            effective["cacheVariables"].update(parent["cacheVariables"])
        effective.update({key: value for key, value in preset.items()
                          if key != "cacheVariables"})
        effective["cacheVariables"].update(preset["cacheVariables"])
        return effective

    def test_presets_have_portable_separate_application_outputs(self):
        data = json.loads((ROOT / "CMakePresets.json").read_text())
        presets = {item["name"]: item for item in data["configurePresets"]}
        public = {name: item for name, item in presets.items() if not item.get("hidden")}
        builds = {item["name"]: item for item in data["buildPresets"]}
        old = {"cpu-release", "studio-cpu-release", "cuda-release", "cuda-debug"}
        prepared = {f"{host}-{component}{suffix}" for host in ("linux", "windows")
                    for component in ("core", "desktop") for suffix in ("", "-with-cuda")}
        self.assertEqual(set(public), old | prepared)
        directories = set()
        outputs = set()
        for name, preset in public.items():
            with self.subTest(preset=name):
                effective = self.effective_preset(presets, name)
                self.assertEqual(effective["generator"], "Ninja")
                binary = effective["binaryDir"].replace("${presetName}", name)
                directories.add(binary)
                options = effective["cacheVariables"]
                output = options["ARCH_RUNTIME_OUTPUT_DIRECTORY"].replace("${presetName}", name)
                outputs.add(output)
                self.assertEqual(output, binary + "/bin")
                self.assertEqual(options["CMAKE_BUILD_TYPE"],
                                 "Debug" if name.endswith("debug") else "Release")
                self.assertEqual(options["BUILD_TESTING"],
                                 "ON" if name.endswith("debug") else "OFF")
                cuda = name.startswith("cuda") or name.endswith("-with-cuda")
                self.assertEqual(options["ARCH_ENABLE_CUDA"], "ON" if cuda else "OFF")
                if cuda:
                    self.assertEqual(options["CMAKE_CUDA_ARCHITECTURES"], "native")
                    self.assertNotIn("ARCH_CUDA_HEAVY_COMPILE_JOBS", options)
                    self.assertNotIn("jobs", builds[name])
                else:
                    self.assertEqual(builds[name]["jobs"], 1)
                if name in prepared:
                    self.assertEqual(binary, "${sourceDir}/build/" + name)
                    self.assertEqual(options["ARCH_BUILD_STUDIO"], "ON" if "-desktop" in name else "OFF")
        self.assertEqual(len(directories), len(public))
        self.assertEqual(len(outputs), len(public))
        self.assertEqual({item["name"] for item in data["buildPresets"]}, set(public))
        studio = presets["studio-cpu-release"]
        self.assertEqual(studio["inherits"], "cpu-release")
        studio_options = self.effective_preset(presets, "studio-cpu-release")["cacheVariables"]
        self.assertEqual(studio_options["ARCH_BUILD_STUDIO"], "ON")
        self.assertEqual(studio_options["ARCH_EMIT_LINK_DEPENDENCIES"], "ON")
        self.assertEqual(studio_options["ARCH_RETAIN_LTO_LINK_INPUTS"], "ON")

    @unittest.skipUnless(shutil.which("cmake"), "CMake is required")
    def test_cmake_accepts_preset_schema(self):
        run = subprocess.run(["cmake", "--list-presets"], cwd=ROOT, text=True,
                             capture_output=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        for name in ("cpu-release", "studio-cpu-release", "cuda-release", "cuda-debug"):
            self.assertIn('"' + name + '"', run.stdout)

    @unittest.skipUnless(
        os.name == "posix" and all(shutil.which(tool) for tool in ("cmake", "ninja", "cc", "c++")),
        "POSIX C/C++, CMake and Ninja are required",
    )
    def test_release_uses_caller_flags_in_compilation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "cmake").symlink_to(ROOT / "cmake", target_is_directory=True)
            (root / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "project(ReleaseOptions LANGUAGES C CXX)\n"
                "include(cmake/project/BuildOptions.cmake)\n"
                "add_executable(probe main.cpp)\n")
            (root / "main.cpp").write_text("static_assert(ARCH_CALLER_RELEASE == 17);\nint main() {}\n")
            build = root / "build"
            configure = subprocess.run([
                "cmake", "-S", str(root), "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_CXX_FLAGS=", "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DARCH_CALLER_RELEASE=17",
            ], text=True, capture_output=True, timeout=60)
            self.assertEqual(configure.returncode, 0, configure.stdout + configure.stderr)
            compile_probe = subprocess.run(["cmake", "--build", str(build)], text=True,
                                           capture_output=True, timeout=60)
            self.assertEqual(compile_probe.returncode, 0, compile_probe.stdout + compile_probe.stderr)
            entries = json.loads((build / "compile_commands.json").read_text())
            flags = shlex.split(entries[0]["command"])
            self.assertEqual([flag for flag in flags if flag.startswith("-O")], ["-O1"])
            self.assertNotIn("-march=native", flags)

    @unittest.skipUnless(
        os.name == "posix" and all(shutil.which(tool) for tool in ("cmake", "ninja", "cc", "c++")),
        "POSIX C/C++, CMake and Ninja are required",
    )
    def test_out_of_source_runtime_and_studio_outputs_stay_in_binary_dir(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            src = root / "source"
            studio = src / "studio"
            (studio / "src").mkdir(parents=True)
            (src / "cmake").symlink_to(ROOT / "cmake", target_is_directory=True)
            for name in ("index.html", "tsconfig.json", "vite.config.ts"):
                (studio / name).write_text("")
            (studio / "package.json").write_text("{}")
            (studio / "package-lock.json").write_text("{}")
            (studio / "src/example.ts").write_text("out-of-source bundle")
            fake_node = root / "fake-node24"
            fake_node.write_text(
                f"#!{sys.executable}\n"
                "import sys\n"
                "if '--print' in sys.argv:\n"
                "    print('24' if 'versions' in sys.argv[-1] else 'linux')\n"
            )
            fake_node.chmod(0o755)
            fake_npm = root / "fake-npm"
            fake_npm.write_text(
                f"#!{sys.executable}\n"
                "import pathlib, sys\n"
                "args = sys.argv[1:]\n"
                "if args[0] == 'ci':\n"
                "    for d in ('typescript/bin', 'vite', 'electron'):\n"
                "        pathlib.Path('node_modules/' + d).mkdir(parents=True, exist_ok=True)\n"
                "    for f in ('.package-lock.json', 'typescript/bin/tsc', 'vite/package.json', 'electron/package.json'):\n"
                "        pathlib.Path('node_modules/' + f).write_text('{}')\n"
                "elif args[:2] == ['run', 'build']:\n"
                "    out = pathlib.Path(args[4])\n"
                "    out.mkdir(parents=True, exist_ok=True)\n"
                "    (out / 'index.html').write_text(pathlib.Path('src/example.ts').read_text())\n"
            )
            fake_npm.chmod(0o755)
            (src / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "project(OutOfSourceStudio LANGUAGES C CXX)\n"
                "add_custom_target(ARCH)\n"
                "include(cmake/project/BuildOptions.cmake)\n"
                "include(cmake/studio/Studio.cmake)\n")
            build = root / "build"
            configure = subprocess.run([
                "cmake", "-S", str(src), "-B", str(build), "-G", "Ninja",
                "-DARCH_BUILD_STUDIO=ON",
                f"-DARCH_STUDIO_NODE={fake_node}",
                f"-DARCH_STUDIO_NPM={fake_npm}",
            ], text=True, capture_output=True, timeout=60)
            self.assertEqual(configure.returncode, 0, configure.stdout + configure.stderr)
            run_assets = subprocess.run(
                ["cmake", "--build", str(build), "--target", "arch-studio-assets"],
                text=True, capture_output=True, timeout=60)
            self.assertEqual(run_assets.returncode, 0, run_assets.stdout + run_assets.stderr)
            self.assertFalse((src / "bin").exists())
            self.assertFalse((studio / "dist").exists())
            self.assertFalse((studio / ".local").exists())
            self.assertEqual((build / "studio/dist/index.html").read_text(), "out-of-source bundle")
            manifest = json.loads((build / "studio/linux-tools.json").read_text())
            self.assertTrue(os.path.isabs(manifest["cmake"]))
            self.assertTrue(os.path.isabs(manifest["ninja"]))
            launcher = (build / "bin/arch-studio").read_text()
            self.assertIn(f"ARCH_STUDIO_ASSETS_DIR='{build / 'studio/dist'}'", launcher)
            self.assertIn(f"ARCH_STUDIO_LINUX_TOOLS_FILE='{build / 'studio/linux-tools.json'}'", launcher)


@unittest.skipUnless(os.name == "posix" and shutil.which("cmake")
                     and shutil.which("ninja") and shutil.which("cc")
                     and shutil.which("c++"),
                     "Linux host C/C++ compilers, CMake and Ninja are required")
class IpoLinkerTests(unittest.TestCase):
    def configure(self, directory, *, available=(), reject=(), reject_lto=False,
                  build_type="Release", link_flag="", reject_native=False):
        root = Path(directory)
        # These wrappers only simulate an incompatible optional linker or flag;
        # successful controls still compile/link real C and C++ LTO objects.
        for language, compiler in (("c", "cc"), ("cxx", "c++")):
            wrapper = root / (language + "-compiler")
            wrapper.write_text(f'''#!{sys.executable}
import os
import sys
arguments = sys.argv[1:]
if any(flag in arguments for flag in {tuple(reject)!r}):
    sys.stderr.write("fixture: rejected linker option\\n")
    sys.exit(83)
if {reject_native!r} and "-fuse-ld=mold" in arguments and any(
        item.endswith("probe_unused") for item in arguments):
    sys.stderr.write("fixture: rejected native-only unused LTO link\\n")
    sys.exit(85)
if {reject_lto!r} and "-c" not in arguments and any(
        flag.startswith("-flto") for flag in arguments):
    sys.stderr.write("fixture: rejected LTO link\\n")
    sys.exit(84)
os.execv({shutil.which(compiler)!r}, [{shutil.which(compiler)!r}] + arguments)
''')
            wrapper.chmod(0o755)
        (root / "main.cpp").write_text("int main() { return 0; }\n")
        (root / "CMakeLists.txt").write_text(f'''
cmake_minimum_required(VERSION 3.22)
project(LinkerControl LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG")
set(CMAKE_EXE_LINKER_FLAGS_{build_type.upper()} "{link_flag}")
set(MOLD_LINKER "{'fixture-discovery' if 'mold' in available else ''}")
set(LLD_LINKER "{'fixture-discovery' if 'lld' in available else ''}")
include("{ROOT / 'cmake/project/SelectIpoLinker.cmake'}")
arch_select_ipo_linker(selected)
file(WRITE "${{CMAKE_BINARY_DIR}}/selected.txt" "${{selected}}")
add_executable(control main.cpp)
set_property(TARGET control PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
if(selected)
    target_link_options(control PRIVATE "${{selected}}")
endif()
''')
        run = subprocess.run([
            "cmake", "-S", str(root), "-B", str(root / "build"), "-G", "Ninja",
            "-DCMAKE_C_COMPILER=" + str(root / "c-compiler"),
            "-DCMAKE_CXX_COMPILER=" + str(root / "cxx-compiler"),
            "-DCMAKE_BUILD_TYPE=" + build_type,
        ], text=True, capture_output=True, timeout=60)
        return run

    def assert_builds(self, root):
        run = subprocess.run(["cmake", "--build", str(Path(root) / "build"),
                              "--parallel", "1", "--verbose"],
                             text=True, capture_output=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("-flto", run.stdout)
        executable = Path(root) / "build/control"
        self.assertEqual(subprocess.run([str(executable)], timeout=10).returncode, 0)
        return run.stdout

    def test_default_linker_retains_real_lto(self):
        with tempfile.TemporaryDirectory() as root:
            run = self.configure(root)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertEqual((Path(root) / "build/selected.txt").read_text(), "")
            self.assertIn("Using default linker", run.stdout)
            self.assert_builds(root)

    @unittest.skipUnless(shutil.which("mold"), "mold is not installed")
    def test_installed_mold_retains_real_lto(self):
        with tempfile.TemporaryDirectory() as root:
            run = self.configure(root, available=("mold",))
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            selected = (Path(root) / "build/selected.txt").read_text()
            self.assertIn(selected, ("-fuse-ld=mold", ""))
            if not selected:
                error = (Path(root) / "build/CMakeFiles/CMakeError.log").read_text()
                self.assertIn("Native object / unused LTO archive check", error)
                self.assertIn("mold linker rejected", run.stdout)
            self.assert_builds(root)

    def test_native_only_unused_archive_failure_rejects_optional_linker(self):
        with tempfile.TemporaryDirectory() as root:
            run = self.configure(root, available=("mold",), reject_native=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertEqual((Path(root) / "build/selected.txt").read_text(), "")
            error = (Path(root) / "build/CMakeFiles/CMakeError.log").read_text()
            self.assertIn("fixture: rejected native-only unused LTO link", error)
            self.assert_builds(root)

    def test_incompatible_optional_linkers_fall_back_without_disabling_lto(self):
        with tempfile.TemporaryDirectory() as root:
            run = self.configure(root, available=("mold", "lld"),
                                 reject=("-fuse-ld=mold", "-fuse-ld=lld"))
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("mold linker rejected", run.stdout)
            self.assertIn("lld linker rejected", run.stdout)
            self.assertIn("Using default linker", run.stdout)
            self.assert_builds(root)

    def test_no_working_lto_linker_fails_configuration(self):
        with tempfile.TemporaryDirectory() as root:
            run = self.configure(root, available=("mold", "lld"), reject_lto=True)
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("no candidate linker", run.stdout + run.stderr)
            self.assertIn("not been silently disabled", run.stdout + run.stderr)

    def test_configuration_link_flags_are_part_of_the_probe(self):
        for build_type in ("Release", "RelWithDebInfo"):
            with self.subTest(build_type=build_type), tempfile.TemporaryDirectory() as root:
                run = self.configure(root, build_type=build_type,
                                     link_flag="-Wl,--arch-deliberately-unsupported")
                self.assertNotEqual(run.returncode, 0)
                self.assertIn("no candidate linker", run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()

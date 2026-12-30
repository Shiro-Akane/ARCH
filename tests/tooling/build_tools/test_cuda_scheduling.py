"""Exercise the CUDA build budget and Ninja edges without requiring a GPU."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
SCHEDULING = (ROOT / "cmake/project/BuildScheduling.cmake").as_posix()


@unittest.skipUnless(shutil.which("cmake"), "CMake is required")
class CudaSchedulingTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def run_script(self, body):
        script = self.root / "probe.cmake"
        script.write_text(f'cmake_minimum_required(VERSION 3.22)\ninclude("{SCHEDULING}")\n{body}')
        result = subprocess.run(["cmake", "-P", str(script)], cwd=self.root, text=True,
                                capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.splitlines()

    def test_budget_includes_both_pools_and_the_reserve(self):
        cases = [
            ("AUTO", 0, 64000, 1, 0), ("AUTO", 16, 0, 1, 0),
            ("AUTO", 1, 64000, 1, 0), ("AUTO", 8, 5631, 1, 0),
            ("AUTO", 8, 5632, 1, 1), ("AUTO", 16, 6500, 1, 1),
            ("AUTO", 3, 7168, 1, 2), ("AUTO", 2, 32000, 1, 1),
            ("AUTO", 16, 9216, 2, 2), ("AUTO", 6, 12800, 3, 3),
            ("AUTO", 8, 16384, 4, 4), ("AUTO", 8, 64000, 4, 4),
            ("AUTO", 12, 23552, 6, 6), ("AUTO", 16, 30720, 8, 8),
            ("1", 16, 6500, 1, 1), ("2", 16, 6500, 2, 0),
            ("2", 4, 16384, 2, 2), ("3", 1, 0, 3, 0),
        ]
        body = "\n".join(
            f"arch_cuda_pool_sizes({mode} {cpu} {mem} h r why)\n" 'message(STATUS "${h},${r}")'
            for mode, cpu, mem, _, _ in cases)
        self.assertEqual(self.run_script(body), [f"-- {h},{r}" for *_, h, r in cases])

    def test_process_affinity_and_nested_cgroup_budgets(self):
        parent = self.root / "groups"
        child = parent / "task"
        child.mkdir(parents=True)
        (parent / "cpu.max").write_text("250000 100000\n")
        (parent / "memory.max").write_text(f"{12 << 30}\n")
        (parent / "memory.high").write_text(f"{9 << 30}\n")
        (parent / "memory.current").write_text(f"{3 << 30}\n")
        (child / "cpu.max").write_text("max 100000\n")
        (child / "memory.max").write_text("max\n")
        script = """
arch_affinity_count("Cpus_allowed_list: 1,4-7,10-11" n)
arch_limit_by_cgroup("${CMAKE_CURRENT_SOURCE_DIR}/groups" "/task" "${n}" 16000 cpus mib)
message(STATUS "${n},${cpus},${mib}")
"""
        self.assertEqual(self.run_script(script), ["-- 7,2,6144"])
        (child / "cpu.max").write_text("50000 100000\n")
        (child / "memory.max").write_text(f"{5 << 30}\n")
        self.assertEqual(self.run_script(script), ["-- 7,1,0"])
        (child / "memory.current").write_text(f"{2 << 30}\n")
        self.assertEqual(self.run_script(script), ["-- 7,1,3072"])
        self.assertEqual(self.run_script(script.replace("16000", "1500")), ["-- 7,1,1500"])

    @unittest.skipUnless(
        os.name == "posix" and all(shutil.which(cmd) for cmd in ("ninja", "c++")),
        "POSIX C++ and Ninja are required",
    )
    def test_actual_ninja_pools_reconfigure_and_manual_override(self):
        (self.root / "cmake").symlink_to(ROOT / "cmake", target_is_directory=True)
        (self.root / "main.cpp").write_text("int main() {}\n")
        (self.root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.22)
project(Scheduling LANGUAGES CXX)
include(cmake/project/BuildScheduling.cmake)
function(arch_build_resources out_cpus out_mib)
    set(${out_cpus} 6 PARENT_SCOPE)
    set(${out_mib} "${MEM}" PARENT_SCOPE)
endfunction()
arch_configure_cuda_pools()
add_executable(host main.cpp)
target_precompile_headers(host PRIVATE <vector>)
add_library(light OBJECT main.cpp)
set_property(TARGET light PROPERTY JOB_POOL_COMPILE "${ARCH_CUDA_REGULAR_JOB_POOL}")
add_library(dense OBJECT main.cpp)
set_property(TARGET dense PROPERTY JOB_POOL_COMPILE "${ARCH_CUDA_HEAVY_JOB_POOL}")
""")
        build = self.root / "build"

        def configure(*args, invalid=False):
            result = subprocess.run(["cmake", "-G", "Ninja", "-S", str(self.root),
                                     "-B", str(build), *args], capture_output=True,
                                    text=True, timeout=60)
            if invalid:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("-DARCH_CUDA_HEAVY_COMPILE_JOBS=AUTO", result.stderr)
                return
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            rules = (build / "CMakeFiles/rules.ninja").read_text()
            graph = (build / "build.ninja").read_text()
            depths = dict(re.findall(r"pool arch_cuda_(\w+)\s+depth = (\d+)", rules))

            def pool(target):
                edge = re.search(rf"^build {target}: .*?(?=\n\n)", graph, re.M | re.S)
                self.assertIsNotNone(edge, target)
                return re.search(r"  pool = arch_cuda_(\w+)", edge[0])[1]

            self.assertEqual(pool("host"), "heavy")
            self.assertEqual(pool(r"CMakeFiles/host\.dir/cmake_pch\.hxx\.(?:gch|pch)"), "heavy")
            self.assertEqual(pool(r"CMakeFiles/dense\.dir/main\.cpp\.o"), "heavy")
            return depths, pool(r"CMakeFiles/host\.dir/main\.cpp\.o"), pool(r"CMakeFiles/light\.dir/main\.cpp\.o")

        auto = ({"heavy": "1", "regular": "1"}, "regular", "regular")
        self.assertEqual(configure("-DMEM=6500"), auto)
        self.assertEqual(configure("-DMEM=3000"), ({"heavy": "1"}, "heavy", "heavy"))
        flag = "-DARCH_CUDA_HEAVY_COMPILE_JOBS="
        self.assertEqual(configure("-DMEM=6500", flag + "2"), ({"heavy": "2"}, "heavy", "heavy"))
        self.assertEqual(configure("-DMEM=9216"), ({"heavy": "2", "regular": "2"}, "regular", "heavy"))
        self.assertEqual(configure("-DMEM=6500", flag + "AUTO"), auto)
        for bad in ("", "0", "-1", "1.5", "many", "2147483648"):
            with self.subTest(value=bad):
                configure(flag + bad, invalid=True)

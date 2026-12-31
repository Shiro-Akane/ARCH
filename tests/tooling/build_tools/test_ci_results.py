"""Failure controls for CI report completeness, not additional solver tests."""

import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))

from check_ci_results import (CPU_COVERAGE_ANCHORS, DRIVER_CUDA_COVERAGE_ANCHORS,
                              SRHD_CPU_COVERAGE_ANCHORS, check_inventory, check_junit, check_node_tap,
                              check_scope, check_tooling_result, main, scope_path_requires)


class CiResultTests(unittest.TestCase):
    def test_model_specific_cpu_profiles_require_their_own_coverage(self):
        sr = {"hydro_case_selection", "srhd_execution", "srhd_ideal", "srhd_convergence",
              "srhd_exact_reference", "srhd_mesh", "srhd_stellar", "srhd_heat", "srhd_plot_publication"}
        self.assertLessEqual(sr, SRHD_CPU_COVERAGE_ANCHORS)
        for names, profile in ((CPU_COVERAGE_ANCHORS, "srhd-cpu"), (SRHD_CPU_COVERAGE_ANCHORS, "cpu")):
            with self.assertRaises(ValueError):
                check_inventory(self.inventory(names), profile)
        for missing in sr:
            with self.subTest(missing=missing), self.assertRaises(ValueError):
                check_inventory(self.inventory(SRHD_CPU_COVERAGE_ANCHORS - {missing}), "srhd-cpu")
        extra = SRHD_CPU_COVERAGE_ANCHORS | {"new_srhd_test"}
        names = check_inventory(self.inventory(extra), "srhd-cpu")
        with self.assertRaises(ValueError):
            check_junit(self.report(SRHD_CPU_COVERAGE_ANCHORS), names)
        self.assertEqual(check_junit(self.report(extra), names), len(extra))

    def test_tooling_completion_rejects_empty_failed_and_skipped_suites(self):
        result = unittest.TestResult()
        with self.assertRaises(ValueError):
            check_tooling_result(result)
        result.testsRun = 2
        self.assertEqual(check_tooling_result(result), 2)
        result.skipped = [("control", "unavailable")]
        with self.assertRaises(ValueError):
            check_tooling_result(result)
        result.skipped = []
        result.errors = [("control", "error")]
        with self.assertRaises(ValueError):
            check_tooling_result(result)

    def test_path_consumers_select_native_and_studio(self):
        # Each row states both expected consumers independently of the checker.
        for native, studio, paths in (
            (False, False, ("README.md", "README.txt", "LICENSE.txt", "NOTICE.txt", "docs/design.rst",
                            "docs/notes.txt", "notes/guide.md", "studio/README.md", "src/api/docs/PreviewApi.md",
                            "cmake/README.md", "tools/README.md", ".github/workflows/README.md",
                            "validation/README.md")),
            (False, True, ("studio/tests/build-fixture.ts", "studio/tests/host-build.test.ts")),
            (True, False, ("src/cuda/kernel.cu", "src/numerics/update.h", "src/physics/gravity.cpp",
                           "tests/cuda/device.cu", "tests/host/case.cpp", "validation/run.py",
                           "validation/backend/cases.json", "validation/gravity/inputs/jens-short-contract.json")),
            (True, True, ("src/grid/grid.cpp", "src/amr/refine.cpp", "src/driver/step.cpp", "src/io/writer.cpp",
                          "src/api/client.cpp", "include/arch/header.hpp", "simulation/Sod/Sod.par",
                          "tests/api/fixtures/configuration/sod-valid.par", "tests/api/fixtures/parameters/explicit.json",
                          "tests/api/fixtures/grid/response-limit.json", "tests/api/fixtures/workflow/sod-mesh.json",
                          "tests/tooling/check.py", "CMakeLists.txt", "cmake/toolchain.cmake", "cmake/notes.md",
                          ".github/workflows/ci.yml", ".github/workflows/notes.txt", "tools/check_ci_results.py",
                          "tools/not-a-readme.md", "tools/requirements.txt", "build/notes.txt",
                          "config/settings.txt", "cmake/notes.txt", "requirements.txt", "notes/todo.txt",
                          "src/numerics", "notes/todo.MD", "unknown", "studio/src/App.tsx",
                          "studio/host/buildRunner.ts", "studio/tests/nested/helper.ts",
                          "studio/tests/fixtures/schema.json", "studio/tests/fixture.mjs", "studio/tests/native.cpp",
                          "studio/tests/input.par", None, "", "/README.md", "../README.md", "docs/../README.md",
                          "docs//README.md", "./README.md", "docs\\README.md", "README.md\n")),
        ):
            for path in paths:
                for lane, expected in (("native", native), ("studio", studio)):
                    with self.subTest(path=path, lane=lane):
                        self.assertEqual(scope_path_requires(path, lane), expected)

    def test_unavailable_diff_selects_both_lanes(self):
        good = "a" * 40
        with tempfile.TemporaryDirectory() as directory:
            for lane in ("native", "studio"):
                for base, head in (("HEAD", "HEAD"), ("abc", "HEAD"), (None, "HEAD"), ("z"*40, "HEAD"),
                                   (good+"\n", "HEAD"), (good, "HEAD\n"), (good, good+"\n"),
                                   (good, None), (good, "main"), (good, "HEAD")):
                    with self.subTest(lane=lane, base=base, head=head):
                        result = check_scope(lane, base, head, directory)
                        self.assertTrue(result["required"])
                        self.assertEqual(result["changed_paths"], [])
                        self.assertTrue(result["reason"])

    @unittest.skipUnless(shutil.which("git"), "git is required for real diff semantics")
    def test_committed_diff_scopes_include_mixed_deleted_and_unknown_paths(self):
        root, git = self.git_repo()
        git("config", "diff.renames", "true")

        def commit(path, content):
            file = root / path
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text(content + "\n", encoding="utf-8")
            git("add", "-A")
            git("commit", "-qm", path)
            return self.head_of(root)

        def expect(base, head, native, studio, paths):
            for lane, expected in (("native", native), ("studio", studio)):
                with self.subTest(lane=lane, base=base, head=head):
                    result = check_scope(lane, base, head, root)
                    self.assertEqual(result["required"], expected)
                    self.assertEqual(sorted(result["changed_paths"]), sorted(paths))

        source = "studio/engine.cpp"
        base = commit(source, "int engine;")
        docs = commit("README.md", "guide")
        expect(base, docs, False, False, ["README.md"])
        expect(docs, docs, True, True, [])
        expect("0"*40, docs, True, True, [])
        helper = "studio/tests/helper.ts"
        node = commit(helper, "export const testOnly = true;")
        expect(docs, node, False, True, [helper])
        fixture = "validation/amr/inputs/sedov.par"
        active = commit(fixture, "density = 1")
        expect(node, active, True, False, [fixture])
        expect(docs, active, True, True, [helper, fixture])
        moved = "src/numerics/engine.cpp"
        (root / moved).parent.mkdir(parents=True)
        git("mv", source, moved)
        git("commit", "-qm", "move engine")
        renamed = self.head_of(root)
        expect(active, renamed, True, True, [source, moved])
        git("rm", moved)
        git("commit", "-qm", "delete source")
        deleted = self.head_of(root)
        expect(renamed, deleted, True, False, [moved])
        shared = "tests/api/fixtures/grid/response-limit.json"
        api = commit(shared, '{"limit": 512}')
        expect(deleted, api, True, True, [shared])
        unknown = commit("unknown/new-input", "data")
        expect(api, unknown, True, True, ["unknown/new-input"])

        if os.name == "posix":
            previous = unknown
            for path in ("docs/line\nbreak.md", "src/numerics/tab\tname.cpp"):
                unusual = commit(path, "data")
                expect(previous, unusual, True, True, [path])
                previous = unusual
            invalid_utf8 = commit(os.fsdecode(b"docs/invalid-\xff.md"), "data")
            expect(previous, invalid_utf8, True, True, [])

        # Exercise the same output-file protocol as both workflow jobs.
        github_output = root / "step-output"
        for head, required in ((docs, "false"), (unknown, "true")):
            with patch("check_ci_results.REPO_ROOT", root), contextlib.redirect_stdout(io.StringIO()) as log, \
                    contextlib.redirect_stderr(io.StringIO()) as diagnostic:
                self.assertEqual(main(["--scope", "studio", "--base", base, "--head", head,
                                       "--github-output", str(github_output)]), 0)
            self.assertEqual(json.loads(log.getvalue())["required"], required == "true")
            self.assertEqual("NOT_APPLICABLE" in diagnostic.getvalue(), required == "false")
        self.assertEqual(github_output.read_text().splitlines(), ["required=false", "required=true"])

    def test_driver_cuda_requires_real_device_coverage_and_rejects_skips(self):
        # Independent literal prevents a self-consistent group union from
        # silently dropping the actual required-EOS failure CUDA owner.
        eos_owner = "cuda_hydro_eos_failure"
        self.assertIn(eos_owner, DRIVER_CUDA_COVERAGE_ANCHORS)
        names = DRIVER_CUDA_COVERAGE_ANCHORS | {"additional_cuda_contract"}
        self.assertEqual(check_inventory(self.inventory(names), "driver-cuda"), names)
        self.assertEqual(check_junit(self.report(names), names), len(names))
        with self.assertRaisesRegex(ValueError, eos_owner):
            check_inventory(self.inventory(names - {eos_owner}), "driver-cuda")
        with self.assertRaisesRegex(ValueError, "complete CTest inventory"):
            check_junit(self.report(names - {eos_owner}), names)
        # Neither zero summary failure counters nor a present inventory entry
        # can turn a skipped/failed required EOS control into device coverage.
        for marker in ("skipped", "failure", "error"):
            eos_report = self.report(names)
            eos_case = next(case for case in eos_report if case.get("name") == eos_owner)
            ET.SubElement(eos_case, marker)
            with self.subTest(eos_marker=marker), self.assertRaisesRegex(ValueError, eos_owner):
                check_junit(eos_report, names)
        with self.assertRaisesRegex(ValueError, "cuda_compile_probe"):
            check_inventory(self.inventory(CPU_COVERAGE_ANCHORS), "driver-cuda")
        report = self.report(names)
        ET.SubElement(report[0], "skipped")
        with self.assertRaises(ValueError):
            check_junit(report, names)
        with self.assertRaisesRegex(ValueError, "unknown coverage profile"):
            check_inventory(self.inventory(), "typo")

    def node_report(self, tests=2, passed=2, failed=0, cancelled=0, skipped=0, todo=0):
        return (f"TAP version 13\nok 1 - first\nok 2 - second\n1..2\n"
                f"# tests {tests}\n# suites 0\n# pass {passed}\n# fail {failed}\n"
                f"# cancelled {cancelled}\n# skipped {skipped}\n# todo {todo}\n")

    def test_node_report_rejects_empty_skipped_cancelled_todo_and_incomplete(self):
        self.assertEqual(check_node_tap(self.node_report()), 2)
        for report in ("", self.node_report(tests=0, passed=0),
                       self.node_report(passed=1), self.node_report(failed=1),
                       self.node_report(cancelled=1), self.node_report(skipped=1),
                       self.node_report(todo=1), self.node_report().replace("1..2", "1..0"),
                       self.node_report().replace("1..2", "1..1"),
                       self.node_report().replace("ok 1 - first\n", ""),
                       self.node_report().replace("ok 2 - second", "ok 1 - second"),
                       self.node_report() + "# tests 2\n",
                       self.node_report().replace("ok 1 - first", "not ok 1 - first"),
                       self.node_report() + "Bail out! interrupted\n"):
            with self.subTest(report=report), self.assertRaises(ValueError):
                check_node_tap(report)

    def test_complete_failed_and_truncated_tap_have_distinct_diagnostics(self):
        failed = self.node_report(passed=1, failed=1).replace("ok 2 - second", "not ok 2 - second")
        with self.assertRaisesRegex(ValueError, "failed test"):
            check_node_tap(failed)
        with self.assertRaisesRegex(ValueError, "does not match completed entries"):
            check_node_tap(failed.replace("not ok 2 - second\n", ""))
        with self.assertRaisesRegex(ValueError, "missing or repeated Node TAP counter"):
            check_node_tap(failed.split("# fail")[0])

    def test_node_cli_failure_controls(self):
        with tempfile.TemporaryDirectory() as directory:
            report = Path(directory) / "tests.tap"
            report.write_text(self.node_report(), encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(main(["--node-tap", str(report)]), 0)
            report.write_text(self.node_report(skipped=1), encoding="utf-8")
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(main(["--node-tap", str(report)]), 1)
                self.assertEqual(main(["--node-tap", str(report), "--junit", "unused"]), 1)
            report.write_text(self.node_report(failed=1).replace(
                "ok 1 - first", "not ok 1 - first%\n  error: broken\n::notice::injected"),
                encoding="utf-8")
            with patch.dict(os.environ, {"GITHUB_ACTIONS": "true"}), \
                    contextlib.redirect_stderr(io.StringIO()) as output:
                self.assertEqual(main(["--node-tap", str(report)]), 1)
            self.assertIn("::error title=CI result failure::not ok 1 - first%25%0A", output.getvalue())
            self.assertIn("%0A::notice::injected", output.getvalue())
            self.assertNotIn("\n::notice::injected", output.getvalue())

    def inventory(self, names=None):
        return {"tests": [{"name": name} for name in sorted(
            CPU_COVERAGE_ANCHORS if names is None else names)]}

    def report(self, names=None):
        names = sorted(CPU_COVERAGE_ANCHORS if names is None else names)
        root = ET.Element("testsuite", tests=str(len(names)), failures="0", skipped="0")
        for name in names:
            ET.SubElement(root, "testcase", name=name, status="run")
        return root

    def test_migrated_configuration_preview_and_jens_cannot_disappear(self):
        # Explicit requirement names are independent of the checker group unions.
        required = {
            "config_input_records", "input_resolution", "case_configuration", "configuration_input",
            "configuration_api_contract", "configuration_entry_contract", "configuration_v3_contract",
            "preview_initial_conversion", "preview_api_contract", "preview_full_model_contract",
            "preview_parameter_reads", "preview_parameter_metadata", "preview_sampling_limits",
            "preview_mesh_geometry", "case_inspection_contract", "preview_session_contract",
            "preview_verified_resources", "preview_exact_sample_cache", "preview_cellular_2d",
            "jeans_diagnostics", "refinement_indicator_math",
        }
        self.assertTrue(required <= CPU_COVERAGE_ANCHORS)
        for name in sorted(required):
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, name):
                check_inventory(self.inventory(CPU_COVERAGE_ANCHORS - {name}))

    def test_low_density_math_cannot_disappear_from_the_cpu_gate(self):
        with self.assertRaisesRegex(ValueError, "low_density_math"):
            check_inventory(self.inventory(CPU_COVERAGE_ANCHORS - {"low_density_math"}))

    def test_release_publication_conservation_and_boundary_contracts_are_required(self):
        required = {
            "plotfile_publication", "checkpoint_conservation_metrics",
            "conservative_acceptance", "rkl_repair_weights",
            "boundary_plan", "amr_flux_surface_plan",
        }
        self.assertTrue(required <= CPU_COVERAGE_ANCHORS)
        for name in sorted(required):
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, name):
                check_inventory(self.inventory(CPU_COVERAGE_ANCHORS - {name}))

    def test_complete_report_accepts_new_tests_without_a_fixed_total(self):
        names = check_inventory(self.inventory(CPU_COVERAGE_ANCHORS | {"new_regression"}))
        self.assertEqual(check_junit(self.report(names), names), len(names))

    def test_empty_malformed_and_duplicate_inventories_fail(self):
        for data in ({}, {"tests": []}, {"tests": [None]},
                     {"tests": [{"name": ""}]},
                     {"tests": [{"name": "a"}, {"name": "a"}]}):
            with self.subTest(data=data), self.assertRaises(ValueError):
                check_inventory(data)

    def test_disabled_klu_cannot_produce_a_complete_cpu_profile(self):
        with self.assertRaisesRegex(ValueError, "sparse_klu_161_equations"):
            check_inventory(self.inventory(CPU_COVERAGE_ANCHORS - {"sparse_klu_161_equations"}))

    def test_missing_extra_and_duplicate_results_fail(self):
        for names in (set(), CPU_COVERAGE_ANCHORS - {"physical_constants"},
                      CPU_COVERAGE_ANCHORS | {"unexpected"}):
            with self.subTest(names=names), self.assertRaises(ValueError):
                check_junit(self.report(names), CPU_COVERAGE_ANCHORS)
        root = self.report()
        root.append(ET.fromstring(ET.tostring(root[0])))
        with self.assertRaises(ValueError):
            check_junit(root, CPU_COVERAGE_ANCHORS)

    def test_failed_or_skipped_entries_fail_even_with_zero_summary_counters(self):
        for marker in ("failure", "error", "skipped"):
            root = self.report()
            ET.SubElement(root[0], marker)
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                check_junit(root, CPU_COVERAGE_ANCHORS)
        for status in ("notrun", "disabled", "fail"):
            root = self.report()
            root[0].set("status", status)
            with self.subTest(status=status), self.assertRaises(ValueError):
                check_junit(root, CPU_COVERAGE_ANCHORS)

    def test_inconsistent_or_nonzero_summary_counters_fail(self):
        for counter, value in (("tests", "0"), ("failures", "1"), ("errors", "1"),
                               ("skipped", "1"), ("disabled", "1"), ("tests", "invalid")):
            root = self.report()
            root.set(counter, value)
            with self.subTest(counter=counter), self.assertRaises(ValueError):
                check_junit(root, CPU_COVERAGE_ANCHORS)

    def test_invalid_xml_root_fails(self):
        with self.assertRaises(ValueError):
            check_junit(ET.Element("not-a-report"), CPU_COVERAGE_ANCHORS)

    def test_cli_propagates_missing_or_malformed_reports(self):
        with tempfile.TemporaryDirectory() as directory:
            inventory = Path(directory) / "inventory.json"
            report = Path(directory) / "junit.xml"
            inventory.write_text(json.dumps(self.inventory()), encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(main(["--inventory", str(inventory)]), 0)
                ET.ElementTree(self.report()).write(report, encoding="unicode")
                self.assertEqual(main(["--inventory", str(inventory), "--junit", str(report)]), 0)
            with contextlib.redirect_stderr(io.StringIO()):
                report.write_text("<broken", encoding="utf-8")
                self.assertEqual(main(["--inventory", str(inventory), "--junit", str(report)]), 1)
                inventory.write_text("[]", encoding="utf-8")
                self.assertEqual(main(["--inventory", str(inventory)]), 1)
                self.assertEqual(main(["--inventory", str(inventory.with_name("missing"))]), 1)
            inventory.write_text(json.dumps(self.inventory()), encoding="utf-8")
            failed = self.report()
            ET.SubElement(failed[0], "failure", message="assertion summary").text = "original numerical assertion"
            ET.SubElement(failed[1], "failure").text = "second independent failure"
            ET.SubElement(failed[0], "system-out").text = "expected 1e-12; observed failure%\n::notice::injected"
            ET.ElementTree(failed).write(report, encoding="unicode")
            with patch.dict(os.environ, {"GITHUB_ACTIONS": "true"}), \
                    contextlib.redirect_stderr(io.StringIO()) as output:
                self.assertEqual(main(["--inventory", str(inventory), "--junit", str(report)]), 1)
            self.assertIn(failed[0].get("name"), output.getvalue())
            self.assertIn("original numerical assertion", output.getvalue())
            self.assertIn("assertion summary", output.getvalue())
            self.assertIn("failed CTests (2)", output.getvalue())
            self.assertIn(failed[1].get("name"), output.getvalue())
            self.assertIn("expected 1e-12; observed failure%25%0A::notice::injected", output.getvalue())
            self.assertNotIn("\n::notice::injected", output.getvalue())

    def git_repo(self):
        """Create a throwaway repo so scope tests exercise real git diff output."""
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        env = dict(os.environ, GIT_AUTHOR_NAME="scope", GIT_AUTHOR_EMAIL="scope@example.com",
                   GIT_COMMITTER_NAME="scope", GIT_COMMITTER_EMAIL="scope@example.com")

        def git(*args):
            subprocess.run(["git", *args], cwd=root, check=True, env=env,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        git("init", "-q")
        return root, git

    @staticmethod
    def head_of(root):
        return subprocess.run(["git", "rev-parse", "HEAD"], cwd=root, check=True,
                              stdout=subprocess.PIPE, text=True).stdout.strip()

    def test_studio_scope_cli_emits_json_and_rejects_mixed_modes(self):
        with contextlib.redirect_stdout(io.StringIO()) as stdout:
            # A missing base object must select work and still emit a usable decision.
            code = main(["--scope", "studio", "--base", "0" * 40, "--head", "HEAD"])
        self.assertEqual(code, 0)
        payload = json.loads(stdout.getvalue())
        self.assertEqual(set(payload), {"required", "reason", "changed_paths"})
        self.assertIsInstance(payload["required"], bool)
        self.assertIsInstance(payload["reason"], str)
        # Base without head stays conservative: malformed-head rule, exit 0.
        with contextlib.redirect_stdout(io.StringIO()) as stdout:
            self.assertEqual(main(["--scope", "studio", "--base", "0" * 40]), 0)
        self.assertTrue(json.loads(stdout.getvalue())["required"])
        # Revision arguments are valid only with a scope decision; alone or
        # paired with --node-tap/--inventory it is rejected, never ignored.
        for argv in (["--head", "HEAD"],
                     ["--node-tap", "unused", "--head", "HEAD"],
                     ["--node-tap", "unused", "--github-output", "unused"],
                     ["--inventory", "unused", "--head", "HEAD"],
                     ["--node-tap", "unused", "--scope", "studio", "--base", "0" * 40]):
            with self.subTest(argv=argv), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    main(argv)
            self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()

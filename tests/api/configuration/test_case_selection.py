"""Distinguish an omitted built-in case from an unknown registry key at every input boundary."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main(exe, model, simulation):
    exe = str(Path(exe).resolve())
    simulation = Path(simulation)
    environment = dict(os.environ, OMP_NUM_THREADS="1")
    with tempfile.TemporaryDirectory(prefix="case-selection-") as folder:
        root = Path(folder)

        def call(*args, text=None):
            return subprocess.run([exe, *args], cwd=root, input=text, text=True, env=environment,
                                  capture_output=True, timeout=60)

        cases = json.loads(call("--list-cases").stdout)["cases"]
        names = {case["caseId"] for case in cases}
        assert len(names) == len(cases)
        assert ("SrWave" in names) == (model != "NEWTONIAN")
        assert ("Gaussian" in names) == ("Sod" in names) == (model != "SRHD")
        assert {"BurnGradient", "BurnOneZone"} <= names
        wave = (simulation / "SrWave/SrWave.par").read_text(encoding="utf-8")
        sod = (simulation / "Sod/Sod_beginner.par").read_text(encoding="utf-8")

        case_codes = {"UNKNOWN_CASE", "CASE_NOT_COMPILED", "CASE_HYDRO_MODEL_CONFLICT"}

        def rejected(case, text, expected, *also, both_only=False):
            path = root / "input.par"
            path.write_text(text, encoding="utf-8")
            for flag in ("--check-run", "--inspect-config"):
                proc = call(flag, case, "--config-stdin", text=text)
                assert proc.returncode == 3, (proc.stdout, proc.stderr)
                errors = json.loads(proc.stdout)["diagnostics"]
                messages = {d["code"]: d["message"] for d in errors}
                assert {expected, *also} <= messages.keys(), errors
                reported = [d["code"] for d in errors if d["code"] in case_codes]
                assert reported == ([expected] if expected in case_codes else []), errors
                assert case in messages[expected]
                guidance = " ".join(d["message"] for d in errors)
                if "UNKNOWN_HYDRO_MODEL" in also:
                    assert "cmake" not in guidance.lower(), errors
                elif expected in ("CASE_NOT_COMPILED", "HYDRO_MODEL_NOT_COMPILED"):
                    assert guidance.count("-DARCH_HYDRO_MODELS=BOTH") == 1, errors
                    assert guidance.count("cmake --build") == 1, errors
                    if "HYDRO_MODEL_NOT_COMPILED" not in messages:
                        assert "cmake --build" in messages[expected]
                    if both_only:
                        assert "requires BOTH" in guidance, errors
                        assert "-DARCH_HYDRO_MODELS=NEWTONIAN" not in guidance
                        assert "-DARCH_HYDRO_MODELS=SRHD" not in guidance
                else:
                    assert "cmake" not in messages[expected]
                    if "HYDRO_MODEL_NOT_COMPILED" in also:
                        assert "Rebuilding alone cannot" in messages["HYDRO_MODEL_NOT_COMPILED"]
            run = call(case, path.name)
            assert run.returncode != 0 and expected in run.stderr, (run.stdout, run.stderr)
            if "UNKNOWN_HYDRO_MODEL" in also:
                assert "UNKNOWN_HYDRO_MODEL" in run.stderr and "cmake" not in run.stderr.lower()
            elif expected == "CASE_NOT_COMPILED" or both_only:
                assert run.stderr.count("cmake --build") == 1
            if both_only:
                assert "requires BOTH" in run.stderr
            assert list(root.iterdir()) == [path]

        rejected("UnknownCaseForTest", wave if model == "SRHD" else sod, "UNKNOWN_CASE")
        if model == "NEWTONIAN":
            rejected("SrWave", wave, "CASE_NOT_COMPILED")
            # Only the case is missing when the input selects Newtonian.
            rejected("SrWave", sod, "CASE_NOT_COMPILED", both_only=True)
        missing = ["HYDRO_MODEL_NOT_COMPILED"] if model == "NEWTONIAN" else []
        rejected("Sod", wave, "CASE_HYDRO_MODEL_CONFLICT", *missing)
        rejected("Sod", wave.replace("gravity_type = none", "gravity_type = self"),
                 "CASE_HYDRO_MODEL_CONFLICT", "SRHD_GRAVITY_CONFLICT", *missing)

        # Wave initial data have a Newtonian limit, but require the SRHD case directory.
        for setting in ("hydro_model = newtonian", ""):
            config = wave.replace("hydro_model = srhd", setting)
            if model == "SRHD":
                rejected("SrWave", config, "HYDRO_MODEL_NOT_COMPILED", both_only=True)
            elif model == "BOTH":
                proc = call("--check-run", "SrWave", "--config-stdin", text=config)
                assert proc.returncode == 0 and json.loads(proc.stdout)["data"]["hydroModel"] == "newtonian"
            else:
                rejected("SrWave", config, "CASE_NOT_COMPILED", both_only=True)

        # A spelling error cannot be repaired by compiling another solver.
        if model != "BOTH":
            case = "Sod" if model == "SRHD" else "SrWave"
            typo = wave.replace("hydro_model = srhd", "hydro_model = newtonain")
            rejected(case, typo, "CASE_NOT_COMPILED", "UNKNOWN_HYDRO_MODEL")
        if model == "SRHD":
            rejected("Sod", sod, "CASE_NOT_COMPILED")
            # The registration key is different from the directory name.
            rejected("Gaussian", sod, "CASE_NOT_COMPILED")
            rejected("GaussianPulse", wave, "UNKNOWN_CASE")


if __name__ == "__main__":
    main(*sys.argv[1:])

"""Exercise the compiled model set through the public CLI in fresh processes."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def set_params(text, **changes):
    for key, value in changes.items():
        pattern = rf"^{re.escape(key)}\s*=.*$"
        text, count = re.subn(pattern, f"{key} = {value}", text, flags=re.MULTILINE)
        assert count <= 1
        if not count:
            text += f"\n{key} = {value}\n"
    return text


def main(exe, template, models, gpu="0"):
    exe = str(Path(exe).resolve())
    base = Path(template).read_text()
    env = dict(os.environ, OMP_NUM_THREADS="1")
    with tempfile.TemporaryDirectory(prefix="srhd-execution-") as tmp:
        root = Path(tmp)

        def query(text, flag="--check-run", *args, status="ok"):
            before = sorted(root.rglob("*"))
            proc = subprocess.run([exe, flag, "SrWave", "--config-stdin", *args], cwd=root,
                                  env=env, input=text, text=True, capture_output=True, timeout=60)
            assert before == sorted(root.rglob("*"))
            assert (proc.returncode == 0) == (status != "error"), (flag, proc.stdout[-3000:], proc.stderr)
            out = json.loads(proc.stdout)
            assert out["status"] == status
            return out

        def run(text, ok=True):
            (root / "input.par").write_text(text)
            proc = subprocess.run([exe, "SrWave", "input.par"], cwd=root, env=env, text=True,
                                  capture_output=True, timeout=60)
            assert (proc.returncode == 0) == ok, (proc.stdout[-1000:], proc.stderr)
            return proc.stdout + proc.stderr

        capabilities = subprocess.check_output([exe, "--preview-capabilities"], cwd=root, env=env, text=True)
        advertised = {m["caseId"]: m for m in json.loads(capabilities)["modelCapabilities"]}
        for case in ("SrWave", "BurnOneZone", "BurnGradient"):
            assert advertised[case]["maxFields"] == 8
            assert advertised[case]["fields"] == ["DENS", "PRES", "TEMP", "VELX", "ENER", "EINT", "VELY", "VELZ"]

        ready = query(base)["data"]
        assert ready["hydroModel"] == "srhd" and ready["resolvedBackend"] == "cpu"
        auto = query(set_params(base, compute_backend="auto"))["data"]
        if gpu=="0":
            assert auto["resolvedBackend"]=="cpu" and "SRHD" in auto["fallbackReason"]
            assert "-DARCH_ENABLE_SRHD_CUDA=ON" in auto["fallbackReason"]
            rejected=set_params(base,compute_backend="cuda",out_dir="unopened")
            diagnostics=query(rejected,status="error")["diagnostics"]
            issue=next(d for d in diagnostics if d["code"]=="SRHD_CUDA_NOT_BUILT")
            assert issue["severity"]=="error" and issue["parameterKey"]=="compute_backend"
            assert issue["remediation"]=={"option":"ARCH_ENABLE_SRHD_CUDA","value":"ON"}
            assert all(option in issue["message"] for option in (
                "SRHD CUDA","-DARCH_HYDRO_MODELS=BOTH","-DARCH_ENABLE_CUDA=ON",
                "-DARCH_ENABLE_SRHD_CUDA=ON","cmake --build build --target ARCH"))
            assert "SRHD CUDA" in run(rejected,False) and not (root/"unopened").exists()
        elif auto["resolvedBackend"]=="cuda":
            assert query(set_params(base,compute_backend="cuda"))["data"]["resolvedBackend"]=="cuda"
        else:
            assert auto["fallbackReason"] and "no SRHD CUDA solver" not in auto["fallbackReason"]
            failed=query(set_params(base,compute_backend="cuda"),status="error")
            assert all("remediation" not in d for d in failed["diagnostics"])
        if gpu != "0":
            # New processes see no device. A compiled solver must suggest a
            # runtime fix here even when the regular test machine has a GPU.
            visible_env = env
            try:
                env = dict(visible_env, CUDA_VISIBLE_DEVICES="-1")
                hidden = query(set_params(base, compute_backend="auto"))["data"]
                assert hidden["resolvedBackend"] == "cpu" and hidden["fallbackReason"]
                requested = set_params(base, compute_backend="cuda", out_dir="hidden-device")
                errors = query(requested, status="error")["diagnostics"]
                issue = next(d for d in errors if d["code"] == "CUDA_RUNTIME_UNAVAILABLE")
                assert issue["parameterKey"] == "cuda_device" and "remediation" not in issue
                assert "CUDA" in run(requested, False) and not (root/"hidden-device").exists()
            finally:
                env = visible_env
        for params, message in [
            (dict(hll_wave_speed="roe"), "davis"),
            (dict(gamma=2.1), "gamma"),
            (dict(x1l_boundary_type="periodic"), "periodic"),
            (dict(solver="HLLC"), "HLL"),
            (dict(hydro_model="grhd"), "UNKNOWN_HYDRO_MODEL"),
        ]:
            text = set_params(base, out_dir="unopened", **params)
            assert message in str(query(text, status="error")["diagnostics"]), params
            assert message in run(text, False) and not (root / "unopened").exists(), params
        if models == "SRHD":
            for text in (base.replace("hydro_model = srhd", ""), set_params(base, hydro_model="newtonian")):
                error = str(query(text, status="error")["diagnostics"])
                assert "HYDRO_MODEL_NOT_COMPILED" in error and "-DARCH_HYDRO_MODELS=BOTH" in error

        for floor in (dict(sml_rho=2), dict(min_eint=1e16), dict(max_eint=1e19)):
            rejected = set_params(base, out_dir="limits", **floor)
            assert "CGS limits" in run(rejected, False) and not (root / "limits").exists()
        bad = set_params(base, v_right=29979245800, out_dir="bad")
        assert "cm/s" in run(bad, False) and not (root / "bad").exists()
        assert "cm/s" in str(query(bad, "--preview", "--samples", "16", status="error")["diagnostics"])
        preview = query(set_params(base, w_right=-3e9), "--preview", "--samples", "16")["data"]
        fields = {v["key"]: v["values"] for v in preview["fields"]}
        assert len(fields["DENS"]) == 16 and abs(fields["VELZ"][-1]+3e9) < 1e-5
        mesh = query(base, "--preview-amr")["data"]
        assert mesh["complete"] and mesh["leafCount"] == 1

        # The launch contract and storage estimate must agree on when
        # three proper-flux planes are active. Use the real input parser.
        c2 = 29979245800.0**2
        heat = set_params(base,rho_left=1,p_left=.05*c2,p_right=.05*c2,amplitude=2.e-5,
                          use_diffusion="true",use_thermal_diff="true",use_species_diff="false",
                          use_viscous_diff="false",alpha_therm=.003*c2,diff_integrator="RKL2",
                          diff_cfl=.8,sr_heat_relaxation_time=.1,out_dir="heat")
        hot = query(heat)["data"]
        assert hot["diffusionIntegrator"]=="sr_heat_rk2" and hot["heatRelaxationSeconds"]==.1
        assert ready["diffusionIntegrator"]=="none" and "heatRelaxationSeconds" not in ready
        cold_pool = query(base,"--amr-resources")["data"]
        hot_pool = query(heat,"--amr-resources")["data"]
        extra = hot_pool["srHeatBytesPerBlock"]
        cells = hot_pool["levels"][0]["activeCells"]
        assert extra==3*8*cells and cold_pool["srHeatBytesPerBlock"]==0
        assert (hot_pool["poolPreallocatedBaseBytes"]-cold_pool["poolPreallocatedBaseBytes"]
                ==extra*hot_pool["configuredPoolCapacity"])
        three = set_params(heat,nblockx1=3)
        requested = query(three,"--amr-resources")["data"]
        measured = query(three,"--preview-amr")["data"]["resources"]
        assert requested["speciesCount"] is None and measured["speciesCount"] == 0
        assert measured["srHeatBytesPerBlock"] == requested["srHeatBytesPerBlock"] == extra
        assert measured["poolPreallocatedBaseBytes"] == requested["poolPreallocatedBaseBytes"]
        assert requested["levels"][0]["activeCells"] == 3*cells
        for level, estimate in enumerate(requested["levels"]):
            actual = measured["levels"][level]
            assert estimate["stateBytesIncludingSpecies"] is None
            assert estimate["baseStateBytes"] == actual["baseStateBytes"] == actual["stateBytesIncludingSpecies"]
            assert estimate["baseStateBytes"] == 3*hot_pool["levels"][level]["baseStateBytes"]
        # Two parents must stay valid until all four children are ready.
        refined = set_params(heat, nblockx1=2, lrefinemin=1, lrefinemax=1)
        for slots, reason, leaves in [
            (1, "root-grid-exceeds-working-capacity", 0),
            (5, "regrid-exceeds-working-capacity", 2),
            (6, None, 4),
        ]:
            view = query(refined, "--preview-amr", "--mesh-max-blocks", str(slots),
                         status="limited" if reason else "ok")["data"]
            assert view["limitedReason"] == reason
            assert view["leafCount"] == len(view["leaves"]) == leaves
            assert view["complete"] == (reason is None)
            assert view["completedPasses"] == int(reason is None)
            assert all(block["level"] == int(reason is None) for block in view["leaves"])

        absent = re.sub(r"^sr_heat_relaxation_time.*$", "", heat, flags=re.MULTILINE)
        assert "proper seconds" in str(query(absent,status="error")["diagnostics"])
        assert "proper seconds" in run(absent,False) and not (root/"heat").exists()
        assert "heat_stages=" in run(heat)

        assert "repairs=0" in run(base)
        middle = root / "output/sr_wave/SrWave_chk_0001.h5"
        assert middle.is_file()
        resumed = set_params(base, restart="true", restart_file=middle, out_dir="resumed")
        assert "repairs=0" in run(resumed)
        assert (root / "resumed/SrWave_chk_0002.h5").is_file()
        assert not (root / "resumed/SrWave_chk_0001.h5").exists()
        assert "does not match" in run(set_params(resumed, gamma=1.4, out_dir="invalid"), False)
        assert not (root / "invalid").exists()


if __name__ == "__main__":
    main(*sys.argv[1:])

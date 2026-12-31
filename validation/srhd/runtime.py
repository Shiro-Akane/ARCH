"""Fresh-process SRHD file checks. Run with the ARCH science Python environment."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import h5py
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/api/srhd"))
from test_execution import set_params
sys.path.insert(0, str(ROOT / "tools"))
from validate_cuda_amr_restart import checkpoint_fields

C = 29979245800.0
BASE = (ROOT / "simulation/SrWave/SrWave.par").read_text()
ENV = dict(os.environ, OMP_NUM_THREADS="1", OPENBLAS_NUM_THREADS="1")


# The analytic, corruption and restart lanes can exercise either executor.
# Model-switch scripts pass explicit, unmodified user inputs separately.
BACKEND = os.environ.get("ARCH_SRHD_VALIDATION_BACKEND", "cpu")
if BACKEND not in ("cpu", "cuda"):
    raise ValueError("Select cpu or cuda in ARCH_SRHD_VALIDATION_BACKEND.")


def run(exe, directory, text, case="SrWave", expect_error=None, *, backend=BACKEND):
    directory.mkdir(parents=True, exist_ok=False)
    text = set_params(text, out_dir="results", compute_backend=backend)
    (directory / "arch.par").write_text(text)
    proc = subprocess.run([str(exe), case, "arch.par"], cwd=directory, env=ENV,
                          text=True, capture_output=True, timeout=300)
    (directory / "stdout.log").write_text(proc.stdout)
    (directory / "stderr.log").write_text(proc.stderr)
    output = directory / "results"
    if expect_error is None:
        assert proc.returncode == 0, (directory, proc.stderr, proc.stdout[-1200:])
        assert output.is_dir()
        plan = dict(line.split("=", 1) for line in
                    (output / f"{case}_backend_plan.txt").read_text().splitlines())
        assert plan["requested"] == plan["resolved"] == backend, (directory, plan)
        if plan["hydro_model"] == "srhd":
            assert ("[SRHD CUDA] imports=1 " in proc.stdout) == (backend == "cuda")
    else:
        assert proc.returncode and expect_error in proc.stderr and not output.exists(), (
            directory, proc.returncode, proc.stderr)
    return output


def metadata(exe, directory, text, flag="--check-run", *args, case="SrWave", backend=BACKEND):
    if backend is not None:
        text = set_params(text, compute_backend=backend)
    result = subprocess.run([str(exe), flag, case, "--config-stdin", *args], input=text,
                            text=True, env=ENV, cwd=directory, capture_output=True, timeout=60)
    assert result.returncode == 0, (result.stderr, result.stdout[-1500:])
    return json.loads(result.stdout)["data"]


def device_control(exe, directory, text, case="SrWave"):
    """Keep the missing-solver check in CPU builds, require explicit execution otherwise."""
    auto = metadata(exe, directory, text, case=case, backend="auto")
    reason = auto["fallbackReason"]
    failure = None if auto["resolvedBackend"] == "cuda" else "CUDA"
    if failure and "no SRHD CUDA solver" in reason:
        failure = "-DARCH_ENABLE_SRHD_CUDA=ON"
    run(exe, directory / "explicit-device", text, case, failure, backend="cuda")


def latest(directory, kind="chk"):
    return sorted(directory.glob(f"*_{kind}_*.h5"))[-1]


def same(a, b):
    """Compare every dataset including signed zero. Executable provenance may differ."""
    for kind in ("chk", "plt"):
        with h5py.File(latest(a, kind)) as f, h5py.File(latest(b, kind)) as g:
            paths = []
            peers = []
            for obj, names in ((f, paths), (g, peers)):
                obj.visititems(lambda k, v: names.append(k) if isinstance(v, h5py.Dataset)
                               and not k.startswith("SourceIdentity/") else None)
            assert paths == peers and paths
            if kind == "chk":
                expected = checkpoint_fields("srhd", composition="X" in f, heat="Q" in f)
                assert set(paths) == {"level", "logical_x1", *expected}
            keys = list(f.attrs) if kind == "chk" else ["time", "dim", "geometry", "energy_reference", "hydro_model"]
            for k in keys:
                assert f.attrs[k] == g.attrs[k], (f.filename, g.filename, k, f.attrs[k], g.attrs[k])
            for k in paths:
                x, y = f[k][...], g[k][...]
                assert x.dtype == y.dtype and x.shape == y.shape and x.tobytes() == y.tobytes(), (
                    f.filename, g.filename, k)


def verify_ideal(directory, gamma=5/3):
    for path in directory.glob("*_plt_*.h5"):
        with h5py.File(path) as f:
            assert f.attrs["hydro_model"] == "srhd" and f.attrs["energy_reference"] == "total-minus-D-c2"
            data = {k: v[...] for k, v in f["Data"].items()}
            assert all(np.isfinite(x).all() for x in data.values())
            rho, p = data["DENS"], data["PRES"]
            assert rho.min() > 0 and p.min() > 0
            b2 = sum((data["VEL"+axis]/C)**2 for axis in "XYZ")
            assert np.max(b2) < 1
            w = 1/np.sqrt(1-b2)
            np.testing.assert_allclose(data["W"], w, rtol=2e-11)
            np.testing.assert_allclose(data["D"], rho*w, rtol=2e-11)
            enthalpy = rho*C*C + gamma/(gamma-1)*p
            for axis in "XYZ":
                v, s = data["VEL"+axis], data["S"+axis]
                inertia = (enthalpy/C**2)*w*w
                tiny = (np.abs(v) < np.finfo(float).tiny) & (np.abs(s) < np.finfo(float).tiny)
                np.testing.assert_array_equal(v[tiny], s[tiny]/inertia[tiny])
                np.testing.assert_allclose(s[~tiny], inertia[~tiny]*v[~tiny], rtol=2e-11, atol=0)
            tau = w**2*(p/(gamma-1)+b2*p+rho*w*C*C*b2/(w+1))
            np.testing.assert_allclose(data["TAU"], tau, rtol=2e-11)
            np.testing.assert_array_equal(data["ENER"], data["TAU"])


def corrupt(file, directory, text, exe):
    def remove(f):
        del f["TAU"]

    def precision(f):
        d = f["D"][...]
        del f["D"]
        f.create_dataset("D", data=d.astype(np.float32))

    def advance_counter(key, extra):
        return lambda f: f.attrs.modify(key, int(f.attrs["step"]) + extra)

    changes = [
        ("version", lambda f: f.attrs.modify("checkpoint_version", 7), "v8"),
        ("model", lambda f: f.attrs.modify("hydro_model", "newtonian"), "v8"),
        ("layout", lambda f: f.attrs.modify("layout", "wrong"), "v8"),
        ("zero", lambda f: f.attrs.modify("energy_reference", "wrong"), "v8"),
        ("identity", lambda f: f.attrs.modify("trajectory_sha256", "wrong"), "does not match"),
        ("missing", remove, "TAU"),
        ("precision", precision, "precision"),
        ("density", lambda f: f["D"].__setitem__(0, -1.0), "recovery"),
        ("rate", lambda f: f["ENUC"].__setitem__(1, np.nan), "ENUC"),
        ("inert_rate", lambda f: f["ENUC"].__setitem__(0, 1.25e17), "ENUC must be zero"),
        ("inert_count", lambda f: f.attrs.create("species_count", np.int32(13)), "reaction state"),
        ("plot_zero", lambda f: f.attrs.modify("next_plot", 0), "counter"),
        ("plot_ahead", advance_counter("next_plot", 2), "counter"),
        ("checkpoint_ahead", advance_counter("checkpoint_index", 1), "counter"),
        ("grid", lambda f: f["logical_x1"].__setitem__(0, 100000), "logical coordinates"),
        ("clock", lambda f: f.attrs.modify("dt_old", np.inf), "time"),
    ]
    for name, change, expected in changes:
        broken = directory / (name + ".h5")
        shutil.copyfile(file, broken)
        with h5py.File(broken, "r+") as f:
            change(f)
        run(exe, directory / ("reject-"+name), set_params(text, restart="true", restart_file=broken),
            expect_error=expected)
    return len(changes)


def qualify(root, executables):
    root.mkdir(parents=True, exist_ok=False)
    sources = []
    text = set_params(BASE, v_left=-0.2*C, w_right=0.1*C)
    for i, exe in enumerate(executables):
        target = run(exe, root / f"source-{i}", text)
        verify_ideal(target)
        data = metadata(exe, root, text, "--preview", "--samples", "16")
        with h5py.File(sorted(target.glob("*_plt_*.h5"))[0]) as f:
            for field in data["fields"]:
                key = field["key"]
                if key == "EINT":
                    continue
                np.testing.assert_array_equal(f["Data"][key][:].ravel(), field["values"])
        sources.append(target)
        same(target, sources[0])
        print("continuous", exe.name, "verified", flush=True)
    for i, source in enumerate(sources):
        checkpoint = source / "SrWave_chk_0001.h5"
        for j, exe in enumerate(executables):
            out = run(exe, root / f"resume-{i}-{j}", set_params(text, restart="true", restart_file=checkpoint))
            same(out, source)
            print("fresh restart", i, j, "bitwise identical", flush=True)
    count = corrupt(sources[0] / "SrWave_chk_0001.h5", root, text, executables[0])
    print("rejected before output", count)


if __name__ == "__main__":
    qualify(Path(sys.argv[1]).resolve(), [Path(p).resolve() for p in sys.argv[2:]])

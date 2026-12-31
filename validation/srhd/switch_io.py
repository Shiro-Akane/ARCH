"""Independent process and file checks shared by the model-switch validation lanes."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import h5py
import numpy as np

from runtime import ENV, ROOT, latest, metadata, set_params

sys.path.insert(0, str(ROOT / "validation/backend"))
import verify_microphysics_coupling as coupling

TEXT = (ROOT / "simulation/BurnGradient/ModelSwitch.par").read_text()
SR = set_params(TEXT, hydro_model="srhd")
SNI = (ROOT / "simulation/SNIaCoupled/SNIaCoupled_2d_cartesian.par").read_text()
TABLE = Path("EOS_toolkit/tables/helmholtz/helm_table.dat")
DIGEST = "c9a57c26c6fd2b2b378b9d5295ca1214022f6fec6289d038b47bf8c8938881a1"
BURN = "BurnGradient"
OUTPUT = Path("output/model_switch")
END = 1.e-10


def launch(exe, directory, text, *, reject=None, case=BURN, trace=False):
    """Keep the input byte-for-byte identical, including relative output and EOS paths."""
    directory.mkdir(parents=True, exist_ok=False)
    asset = directory / TABLE
    asset.parent.mkdir(parents=True)
    try:
        os.link(ROOT / TABLE, asset)
    except OSError:
        shutil.copyfile(ROOT / TABLE, asset)
    config = directory / "arch.par"
    content = text.encode("utf-8")
    config.write_bytes(content)
    env = ENV.copy()
    if trace:
        env["ARCH_TRACE_DIFFUSION_ACTIVITY"] = "1"
    run = subprocess.run([str(exe), case, config.name], cwd=directory, env=env, text=True,
                         capture_output=True, timeout=900)
    (directory / "stdout.log").write_text(run.stdout)
    (directory / "stderr.log").write_text(run.stderr)
    assert config.read_bytes() == content
    if reject:
        assert run.returncode != 0 and not (directory / "output").exists(), (
            directory,run.stderr[-900:],run.stdout[-900:])
        for phrase in reject:
            assert phrase in run.stderr, (directory,phrase,run.stderr[-1000:])
        return
    assert run.returncode == 0, (directory,run.stderr[-1000:],run.stdout[-1000:])
    if case != BURN:
        assert case == "SNIaCoupled" and "Simulation Done." in run.stdout
        return directory / "output/snia_coupled_2d_cartesian"
    result = directory / OUTPUT
    assert result.is_dir()
    return result


def plan(out):
    return dict(line.split("=", 1) for line in (out / "BurnGradient_backend_plan.txt").read_text().splitlines())


def effective(data):
    """Decode the complete length-delimited record, including its type tags."""
    def read():
        nonlocal pos
        end = data.index(b":",pos)
        count = int(data[pos:end])
        pos = end+1+count
        return data[end+1:pos]

    pos, result = 0, {}
    while pos < len(data):
        name = read().decode()
        kind = data[pos:pos+1]
        pos += 1
        value = read()
        assert name not in result and data[pos:pos+1] == b"\n"
        result[name] = (kind,value)
        pos += 1
    assert result["version"] == (b"s",b"arch-effective-configuration-2")
    return result


def identity(out):
    with h5py.File(latest(out,"plt")) as plot:
        source = plot["SourceIdentity"]
        assert source.attrs["case_id"] == BURN and source.attrs["eos_table_sha256"] == DIGEST
        record = source["effective_config_record"][()]
        assert hashlib.sha256(record).hexdigest() == source.attrs["effective_config_sha256"]
        return (source.attrs["case_source_sha256"],source.attrs["eos_identity_sha256"],
                source["species_names"][...].tolist(),effective(record))


def selection(exe, out, text, model, backend):
    root = out.parents[1]
    prepared = metadata(exe, root, text, case=BURN, backend=backend)
    auto = metadata(exe, root, text, case=BURN, backend="auto")
    final = plan(out)
    assert prepared["hydroModel"] == final["hydro_model"] == model
    assert prepared["resolvedBackend"] == final["resolved"] == backend
    assert prepared["linearSolver"] == final["linear"] == "denselu"
    assert final["network"] == "aprox13" and final["eos"] == "helmholtz" and final["ode"] == "be_nr"
    assert prepared["diffusionIntegrator"] == final["diffusion"]
    assert auto["hydroModel"] == model and auto["requestedBackend"] == "auto"
    if model == "srhd":
        assert final["diffusion"] == "sr_heat_rk2" and prepared["heatRelaxationSeconds"] == 2.5e-12
        assert auto["resolvedBackend"] == "cuda" or auto["fallbackReason"]
    else:
        assert final["diffusion"] == "rkl2" and "heatRelaxationSeconds" not in prepared
        assert auto["resolvedBackend"] == "cuda" or auto["fallbackReason"]
    (root / "preflight.json").write_text(json.dumps([prepared,auto],indent=2))
    print("selection",model,final["diffusion"],"auto",auto["resolvedBackend"],auto["fallbackReason"],flush=True)
    return prepared


def compare_plans(exe, newton, sr, backend="cpu"):
    before = selection(exe,newton,TEXT,"newtonian",backend)
    after = selection(exe,sr,SR,"srhd",backend)

    def diff(a,b):
        return {k for k in a.keys() | b.keys() if a.get(k) != b.get(k)}

    assert diff(before,after) == {"hydroModel","diffusionIntegrator","heatRelaxationSeconds"}
    assert diff(plan(newton),plan(sr)) == {"hydro_model","diffusion"}
    a, b = identity(newton), identity(sr)
    assert a[:3] == b[:3] and len(a[2]) == 13
    changes = diff(a[3],b[3])
    print("effective inputs",len(a[3]),len(b[3]),"differences",sorted(changes),flush=True)
    assert changes == {"physics.hydro_model","diffusion","physics.diffusion.sr_heat_relaxation_time"}


def checkpoint(out,index=1):
    path = out / f"BurnGradient_chk_{index:04d}.h5"
    with h5py.File(path) as data:
        assert data.attrs["time"] == index*END/2
    return path


def same_newton(validator, a, b):
    """Use the native grid validator and then require bitwise state and plot data."""
    with h5py.File(latest(a)) as source:
        mixed = np.ptp(source["Blocks/level"][...])>0
    if mixed:
        coupled_compare(validator,a,b)
    else:
        result = coupling.runtime.compare_hdf5_checkpoints(
            latest(a),latest(b),coupling.restart.comparison_policy(),validator)
        assert result["passed"], result["first_mismatch"]
    for kind in ("chk","plt"):
        with h5py.File(latest(a,kind)) as f,h5py.File(latest(b,kind)) as g:
            def fields(data):
                names = []
                data.visititems(lambda k,v: names.append(k) if isinstance(v,h5py.Dataset)
                                and not k.startswith("SourceIdentity/") else None)
                return names
            names = fields(f)
            assert names and names == fields(g)
            assert f.attrs["time"] == g.attrs["time"] == END
            for name in names:
                x,y=f[name][...],g[name][...]
                assert x.shape == y.shape and x.dtype == y.dtype
                if x.dtype.hasobject:
                    np.testing.assert_array_equal(x,y)
                else:
                    assert x.tobytes() == y.tobytes(),(a,b,name)


def coupled_compare(validator, reference, other, at_time=None):
    def case(d):
        return dict(name=str(d),checkpoint=latest(d))
    return coupling.restart.compare(validator,case(reference),case(other),target_time=at_time)


def resume(text, source):
    return set_params(text,restart="true",restart_file=checkpoint(source))

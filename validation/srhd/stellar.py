"""Production SRHD runs with Helmholtz, aprox13, AMR and strict restart."""
from pathlib import Path
import re
import shutil
import sys

import h5py
import numpy as np

from amr import CONSERVE, layout, primitives
from reaction import A, B, MEV, N_A, TABLE
from runtime import C, ROOT, device_control, latest, metadata, run, same, set_params

BURN = (ROOT / "simulation/BurnGradient/SrBurn.par").read_text()
SOURCE = set_params(BURN, eos_table_path=TABLE)
SPECIES = ("he4", "c12", "o16", "ne20", "mg24", "si28", "s32", "ar36",
           "ca40", "ti44", "cr48", "fe52", "ni56")


def summary(target, *, working_directory=None):
    text = ((working_directory or target.parent) / "stdout.log").read_text()
    stats = dict(re.findall(r"(\w+)=([+-]?[\d.]+(?:e[+-]?\d+)?)", text.partition("[SRHD] ")[2]))
    assert "repairs=0" in text
    return {k: float(v) for k, v in stats.items()}


def check_integrals(target, roots):
    opening, worst = {}, 0.
    history = []
    for path in sorted(target.glob("*_chk_*.h5")):
        with h5py.File(path) as f:
            _, dx, _ = layout(f, roots)
            history.append((int(f.attrs["step"]), int(f.attrs["blocks"]), np.max(abs(f["ENUC"][:]))))
            assert f.attrs["species_count"] == len(SPECIES) and f.attrs["dt_burn"] > 0
            x = f["X"][:].reshape(len(SPECIES), -1)
            assert np.all(np.isfinite(x)) and np.min(x) >= 0 and np.max(x) <= 1
            assert np.max(abs(x.sum(axis=0)-1)) < 1e-12
            for field in CONSERVE:
                values = f[field][:]*dx
                assert np.isfinite(values).all()
                total = np.sum(values, dtype=np.longdouble)
                start = opening.setdefault(field, total)
                norm = max(abs(start), sum(abs(values)))
                worst = max(worst, float(abs(start-total)/(norm or 1)))
    print("periodic error", worst, "AMR history", history, flush=True)
    assert worst < 1e-11
    return history


def run_burn(exe, path, text, **kwargs):
    return run(exe, path, text, case="BurnGradient", **kwargs)


def resume_burn(root, cfg, exes):
    targets = [run_burn(exe,root / f"source-{i}",cfg) for i,exe in enumerate(exes)]
    for i, target in enumerate(targets):
        same(targets[0], target)
        middle = sorted(target.glob("*_chk_*.h5"))[1]
        with h5py.File(middle) as chk:
            assert chk.attrs["time"] == 5e-11
        for j, exe in enumerate(exes):
            split = set_params(cfg, restart="true", restart_file=middle)
            new = run_burn(exe, root / f"split-{i}-{j}", split)
            same(target, new)
    print("identical stellar trajectories", len(exes)**2, flush=True)
    return targets[0]


def audit_uniform(exe, path, cfg):
    cfg = set_params(cfg, nblockx1=1, x1_max=10, lrefinemax=0, refine_var="DENS",
                     background_temperature=3e9, peak_temperature=3e9, dt_init=1e-10,
                     dt_max=1e-10, chk_dt=-1, plt_dt=-1, max_steps=1)
    target = run_burn(exe, path, cfg)
    first = primitives(next(target.glob("*_plt_0000.h5")))
    end = primitives(latest(target, "plt"))
    delta = np.array([end[k]-first[k] for k in SPECIES])
    binding = ((B/A) @ delta)*(MEV*N_A)
    assert binding.min() > 0 and np.min(end["TEMP"]-first["TEMP"]) > 0
    with h5py.File(latest(target,"plt")) as frame:
        interval = float(frame.attrs["time"])
        assert interval == 1e-10, "uniform budget requires a full single step"
    np.testing.assert_allclose(end["ENUC"]*interval, binding, rtol=1e-7, atol=1e-14*C**2)
    for name in CONSERVE:
        np.testing.assert_array_equal(end[name], first[name])
    print("uniform release", binding[0], "temperature rise", end["TEMP"][0]-first["TEMP"][0],
          "peak delta X", abs(delta).max(), flush=True)


def corrupt(source, root, exe):
    middle = sorted(source.glob("*_chk_*.h5"))[1]
    cases = [
        ("missing", lambda f: f.__delitem__("X"), "field X"),
        ("norm", lambda f: f["X"].__setitem__(0,.25), "mass fractions"),
        ("negative", lambda f: f["X"].__setitem__(0,-.1), "mass fractions"),
        ("clock", lambda f: f.attrs.modify("dt_burn", np.nan), "dt_burn"),
        ("zero", lambda f: f.attrs.modify("mass_reference","invalid"), "mass_reference"),
        ("table", lambda f: f.attrs.modify("eos_identity_sha256","invalid"), "does not match"),
        ("count", lambda f: f.attrs.modify("species_count",14), "species"),
    ]
    for stem, change, expected in cases:
        path = root / f"bad-{stem}.h5"
        shutil.copyfile(middle,path)
        with h5py.File(path, "r+") as f:
            change(f)
        run_burn(exe,root / ("reject-"+stem),set_params(SOURCE,restart="true",restart_file=path),
                 expect_error=expected)
    print("rejected stellar checkpoint corruptions", len(cases), flush=True)


def main(root, exes):
    root.mkdir(parents=True,exist_ok=False)
    exe = exes[0]
    audit_uniform(exe, root / "uniform", SOURCE)
    one_zone = (ROOT / "validation/burn/inputs/be_nr_reference.par").read_text()
    one_zone = set_params(one_zone, hydro_model="srhd", eos_table_path=TABLE,
                          solver="HLL", hll_wave_speed="davis", reconstruct="pcm",
                          time_integrator="rk2", ode_rtol=1e-7, ode_atol=1e-11)
    isolated = run(exe, root / "one-zone", one_zone, case="BurnOneZone")
    assert summary(isolated)["accepted_substeps"] > 0
    preview = metadata(exe,root,SOURCE,"--preview","--samples","80",case="BurnGradient")
    assert preview["sampling"]["count"]==80
    mesh = metadata(exe,root,SOURCE,"--preview-amr",case="BurnGradient")
    assert mesh["complete"] and mesh["leafCount"] == 5
    active = resume_burn(root,SOURCE,exes)
    first = primitives(next(active.glob("*_plt_0000.h5")))
    fields = {field["key"]:field["values"] for field in preview["fields"]}
    for key in ("DENS","PRES","TEMP","ENER","VELX","VELY","VELZ"):
        np.testing.assert_allclose(first[key],fields[key],rtol=1e-12,atol=0)
    history = check_integrals(active,5)
    stats = summary(active)
    assert history[0][1:] == (5,0) and max(h[1] for h in history)>5 and history[-1][2]>0
    assert stats["accepted_substeps"]>0 and stats["refined"]>0 and stats["cache_hits"]==0
    print("active", stats, flush=True)
    frozen = run_burn(exe,root / "frozen",set_params(SOURCE,nuclearTempMin=1e10))
    assert summary(frozen)["accepted_substeps"]==0
    assert all(h[1:]==(5,0) for h in check_integrals(frozen,5))
    corrupt(active,root,exe)
    device_control(exe, root, SOURCE, "BurnGradient")
    for i,(params, reason) in enumerate([
        (dict(use_nse="true", nseDensThreshold=1e6, nseTempThreshold=5e9),"use_nse"),
        (dict(ode_solver="BD"),"BE_NR"),
        (dict(use_shock_burn_limiter="true"),"shock"),
    ]):
        run_burn(exe,root / f"negative-{i}",set_params(SOURCE, **params),expect_error=reason)


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(),[Path(p).resolve() for p in sys.argv[2:]])

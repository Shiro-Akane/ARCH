"""CPU end-to-end qualification of a single-line hydro_model edit.

Run with the science Python environment. Arguments are an empty output path,
SRHD, BOTH, NEWTONIAN and observed NEWTONIAN executables, in that order.
Build the checkpoint validator in the regular NEWTONIAN build directory.
For a single dual-model binary use --combined OUTPUT BOTH VALIDATOR. This
runs both equations and restores Newtonian without the separate observer.
"""
import re
import shutil
from pathlib import Path
import sys

import h5py
import numpy as np

from runtime import ROOT, latest, same, set_params
from stellar import check_integrals, summary
from switch_io import (DIGEST, END, SNI, SR, TABLE, TEXT, checkpoint, compare_plans, coupling,
                       identity, launch, plan, resume, same_newton)


def observer(out):
    log = (out.parents[1] / "stderr.log").read_text()
    counts = dict(re.findall(r"(\w+)=([+\-.e0-9]+)",log.split("[Newtonian observation]")[-1]))
    return {k:float(counts[k]) for k in ("accepted","rkl","faces","kappa","flux","minimum")}


def newton_budget(validator, out, active=True):
    """Keep the existing coupled Cartesian and chemical budgets intact."""
    for path in sorted(out.glob("*_chk_*.h5")):
        coupling.checkpoint_quality(path)
    if active:
        audit = coupling.balance(validator,checkpoint(out,0),checkpoint(out,2),out.parents[1]/"arch.par")
        assert max(map(abs,audit["species_mass_change"])) > 0
        print("Newtonian first law, mass, charge",
              audit["energy_relative"],audit["mass_relative"],audit["charge_absolute"],flush=True)
    with h5py.File(latest(out)) as chk:
        count = int(chk.attrs["step"])
        assert chk.attrs["time"] == END
        enuc = np.max(np.abs(chk["Data/enuc_rate"][...]))
        assert (enuc>0) == active
        assert len(chk["Blocks/level"]) == (8 if active else 5)
    return count


def activity(out, steps):
    rows = np.genfromtxt(out/"diffusion_activity.tsv",comments="#",ndmin=2)
    time, signed, absolute, visits, halves, macros = rows[-1]
    assert time == END and 0 < absolute and visits>0 and macros == steps and halves == 2*steps
    changes = np.genfromtxt(out/"BurnGradient_regrid.tsv",names=True,dtype=None,encoding="utf-8")
    events = changes[changes["topology_changed"]==1]
    assert list(zip(events["old_blocks"],events["new_blocks"])) == [(5,8)]
    print("Newtonian diffusion",steps,int(halves),signed,absolute,
          "regrid at step",int(events[0]["macro_step"]),flush=True)


def fields(out):
    with h5py.File(latest(out,"plt")) as f:
        return {k:v[...] for k,v in f["Data"].items()}


def burning(newton, sr, validator):
    steps = newton_budget(validator,newton)
    activity(newton,steps)
    history = check_integrals(sr,5)
    stats = summary(sr,working_directory=sr.parents[1])
    assert history[0][1] == 5 and history[-1][1] == 8 and history[-1][2]>0
    assert stats["refined"] == 3 and stats["heat_interfaces"]>0 and stats["accepted_substeps"]>0
    assert stats["heat_stages"] == 2*stats["steps"] and stats["reaction_calls"] == stats["heat_points"]
    assert stats["peak_heat_flux"]>0 and stats["peak_face_heat_flux"]>0
    assert 0<stats["min_conductivity"]<=stats["peak_conductivity"] and stats["max_relaxation_cfl"]<=.8
    assert stats["cache_hits"] == stats["repairs"] == stats["rejected"] == 0
    print("SRHD",stats,flush=True)
    for label,out in (("Newtonian",newton),("SRHD",sr)):
        data = fields(out)
        delta = np.max(np.abs(data["c12"]-.5))
        assert delta>1.e-12 and np.max(data["ENUC"])>0
        if label == "SRHD":
            assert np.min(data["KAPPA"])>0 and np.max(np.abs(data["QHEAT"]))>0
        print(label,"peak change in C12",delta,"peak ENUC",np.max(data["ENUC"]),flush=True)
    return steps


def controls(root, exe, cfg, sr, validator, observed):
    frozen = set_params(cfg,nuclearTempMin=1e10)
    quiet = set_params(frozen,background_temperature=3.e9)
    for name,text in (("frozen",frozen),("uniform",quiet)):
        out = launch(exe,root/name,text)
        data = fields(out)
        assert np.max(abs(data["ENUC"])) == 0 and np.max(abs(data["c12"]-.5))<1e-12
        if sr:
            history = check_integrals(out,5)
            stats = summary(out,working_directory=out.parents[1])
            assert stats["accepted_substeps"] == 0 and stats["heat_stages"]>0
            assert all(n==5 for _,n,_ in history) and data["KAPPA"].min()>0
            peak = stats["peak_face_heat_flux"]
            assert (peak==0) == (stats["peak_heat_flux"]==0)
        else:
            newton_budget(validator,out,False)
            probe = launch(observed,root/(name+"-observed"),text)
            same_newton(validator,out,probe)
            obs = observer(probe)
            assert obs["accepted"] == 0 and obs["kappa"]>0 and obs["rkl"]>0
            peak = obs["flux"]
        print(root.name,name,"heat peak",peak,flush=True)
        assert (peak==0) == (name=="uniform")

    # One equal-duration step on the same grid removes differences in dt,
    # AMR events and reactive heating from the thermal contrast.
    single = set_params(frozen,lrefinemax=0,tmax=1.e-12,dt_max=1.e-12)
    off = set_params(single,use_diffusion="false",use_thermal_diff="false")
    on_out = launch(exe,root/"gradient",single)
    off_out = launch(exe,root/"no-conduction",off)
    for result in (on_out,off_out):
        with h5py.File(latest(result)) as f:
            assert f.attrs["time"]==1.e-12 and f.attrs["step"]==1
    on,off = fields(on_out)["TEMP"],fields(off_out)["TEMP"]
    contrast = np.max(np.abs(on-off))
    assert contrast>64*np.spacing(np.max(off)) and np.max(on)<np.max(off)
    print(root.name,"gradient one-step max temperature response",contrast,flush=True)


def snia(root, exe):
    attempted = set_params(SNI, hydro_model="srhd")
    launch(exe,root/"incompatible",attempted,case="SNIaCoupled",
           reject=["SNIaCoupled","gravity_type=self","hydro_model=newtonian","sr_heat_relaxation_time"])
    assert attempted.removesuffix("\nhydro_model = srhd\n")==SNI
    result = launch(exe,root/"restored",SNI,case="SNIaCoupled")
    with h5py.File(latest(result)) as f:
        assert f.attrs["gravity_type"]=="self" and f.attrs["dim"]==2
        assert f.attrs["time"]==1.e-7 or f.attrs["step"]==120
        print("SNIaCoupled restored",f.attrs["step"],f.attrs["time"],flush=True)


def plot_negatives(root, active, inactive):
    """Keep corrupted Studio inputs separate from the scientific output."""
    root.mkdir()
    # The resolved backend must both be recognized and agree with the
    # immutable plan, even for otherwise complete SRHD publications.
    for name, backend in (("unknown-backend", "other"), ("wrong-backend", "cuda")):
        path = root / (name + ".h5")
        shutil.copyfile(latest(active, "plt"), path)
        with h5py.File(path, "r+") as plot:
            identity = plot["SourceIdentity"]
            assert identity.attrs["resolved_backend"] == "cpu"
            identity.attrs["resolved_backend"] = backend
    for name,field,key,value in (
        ("unit","QHEAT","unit","erg/g/s"),
        ("basis","KAPPA","basis","cartesian"),
        ("averaging","QHEAT","averaging","derived-from-cell-averages"),
        ("missing","KAPPA",None,None),
        ("inactive","QHEAT",None,None),
    ):
        path = root / (name + ".h5")
        shutil.copyfile(latest(inactive if name=="inactive" else active,"plt"),path)
        with h5py.File(path,"r+") as plot:
            data = plot["Data"]
            if name=="inactive":
                data[field] = data["TEMP"]
            elif name=="missing":
                del data[field]
            else:
                data[field].attrs.modify(key,value)


def combined(root, both, validator):
    """Test the one-line change and the return run on one executable."""
    import hashlib
    assert hashlib.sha256((ROOT/TABLE).read_bytes()).hexdigest()==DIGEST
    assert TEXT.replace("hydro_model = newtonian","hydro_model = srhd")==SR
    assert set_params(SR,hydro_model="newtonian")==TEXT
    root.mkdir(parents=True,exist_ok=False)
    n = launch(both,root/"newtonian",TEXT,trace=True)
    s = launch(both,root/"srhd",SR)
    again = launch(both,root/"newtonian-again",set_params(SR,hydro_model="newtonian"))
    compare_plans(both,n,s)
    assert plan(again)==plan(n) and identity(n)==identity(again)
    same_newton(validator, n, again)
    return n, s, burning(n, s, validator)


def main(root,single_sr,both,single_n,observed):
    validator = single_n.parents[1] / "arch_cuda_single_level_validation"
    n, s, steps = combined(root, both, validator)
    n_only = launch(single_n,root/"newtonian-only",TEXT)
    s_only = launch(single_sr,root/"srhd-only",SR)
    probe = launch(observed,root/"newtonian-observer",TEXT)
    for out in (n_only,probe):
        assert identity(out)==identity(n)
        same_newton(validator,n,out)
    same(s,s_only)
    assert identity(s)==identity(s_only)
    obs = observer(probe)
    assert obs["accepted"]>0 and obs["rkl"]>=2*steps and min(obs.values())>0
    print("observed Newtonian",obs,flush=True)
    for label, sources, exes, text in (
        ("srhd",[s,s_only],[both,single_sr],SR),
        ("newtonian",[n,n_only],[both,single_n],TEXT)):
        for i,source in enumerate(sources):
            for j,exe in enumerate(exes):
                out = launch(exe,root/f"resume-{label}-{i}-{j}",resume(text,source))
                if label=="srhd":
                    same(source,out)
                else:
                    same_newton(validator,source,out)
        print(label,"all four fresh-process continuations identical",flush=True)
    launch(both,root/"wrong-n",resume(TEXT,s),reject=["SRHD checkpoint v8","Newtonian"])
    launch(both,root/"wrong-s",resume(SR,n),reject=["SRHD v8","Newtonian"])
    controls(root/"control-n",both,TEXT,False,validator,observed)
    controls(root/"control-s",both,SR,True,validator,observed)
    snia(root/"gravity",both)
    plot_negatives(root/"invalid-plots",s,root/"control-s/no-conduction/output/model_switch")
    print("one-line CPU switch passed",flush=True)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--combined"]:
        if len(sys.argv) != 5:
            raise SystemExit("Usage: switch.py --combined OUTPUT BOTH VALIDATOR")
        combined(*(Path(x).resolve() for x in sys.argv[2:]))
        print("combined CPU switch passed", flush=True)
    else:
        main(*(Path(x).resolve() for x in sys.argv[1:]))

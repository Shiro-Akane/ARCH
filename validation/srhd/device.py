"""Compare fresh-process SRHD trajectories with an independent CPU executable.

Run under the project resource guard, one batch at a time. No CPU fallback
is allowed in a CUDA lane, including the fresh-process restart destinations.
"""
import argparse
import json
from pathlib import Path
import re

import h5py
import numpy as np

from amr import contact, drift, uniform
from heat import wave
from runtime import BASE, C, latest, run, same, set_params, verify_ideal
from stellar import SOURCE, SPECIES, check_integrals, summary
from switch_io import BURN, ROOT, SR, TABLE


def distance(a, b, name, *, absolute=False):
    assert a.shape == b.shape and a.dtype == b.dtype, name
    assert np.isfinite(a).all() and np.isfinite(b).all(), name
    delta = float(np.max(np.abs(a-b)))
    scale = float(max(np.max(np.abs(a)), np.max(np.abs(b))))
    error = delta if absolute or not scale else delta/scale
    limit = 1.e-12 if absolute else 1.e-8
    assert error <= limit, (name, error, delta, scale)
    return error


def datasets(f):
    paths = []
    f.visititems(lambda k, v: paths.append(k) if isinstance(v, h5py.Dataset)
                 and not k.startswith("SourceIdentity/") else None)
    return paths


def compare(a, b, *, all_outputs=True):
    """Compare every field. Use an absolute budget for mass fractions only."""
    errors = {}
    for kind in ("chk", "plt"):
        pairs = sorted(a.glob(f"*_{kind}_*.h5")) if all_outputs else [latest(a,kind)]
        if all_outputs:
            assert [p.name for p in pairs] == sorted(p.name for p in b.glob(f"*_{kind}_*.h5"))
        assert pairs
        for path in pairs:
            with h5py.File(path) as f, h5py.File(b / path.name) as g:
                assert f.attrs["hydro_model"] == g.attrs["hydro_model"] == "srhd"
                assert set(f.attrs) == set(g.attrs)
                for k in f.attrs:
                    if k in ("dt_old", "dt_burn"):
                        error = distance(np.asarray(f.attrs[k]), np.asarray(g.attrs[k]), k)
                        errors[k] = max(errors.get(k, 0.), error)
                    else:
                        assert f.attrs[k] == g.attrs[k], (path, k, f.attrs[k], g.attrs[k])
                if kind == "plt":
                    src, dst = f["SourceIdentity"], g["SourceIdentity"]
                    assert src.attrs["eos_identity_sha256"] == dst.attrs["eos_identity_sha256"]
                    for k in ("species_names", "species_A", "species_Z"):
                        assert (k in src) == (k in dst)
                        if k in src:
                            np.testing.assert_array_equal(src[k][...], dst[k][...])
                names = datasets(f)
                assert names == datasets(g) and names
                for key in names:
                    left, right = f[key], g[key]
                    assert left.shape == right.shape and left.dtype == right.dtype
                    assert set(left.attrs) == set(right.attrs)
                    for k in left.attrs:
                        np.testing.assert_array_equal(left.attrs[k], right.attrs[k])
                    x, y = left[...], right[...]
                    if key in ("level", "logical_x1") or key.startswith(("Grid/", "NativeGrid/")):
                        assert x.tobytes() == y.tobytes(), (path, key)
                    else:
                        species = key == "X" or key.removeprefix("Data/") in SPECIES
                        error = distance(x, y, (path, key), absolute=species)
                        errors[key] = max(errors.get(key, 0.), error)
    return errors


def resources(out, *, log_dir=None):
    lines = ((log_dir or out.parent) / "stdout.log").read_text().splitlines()
    entries = [s for s in lines if s.startswith("[SRHD CUDA] ")]
    assert len(entries) >= 2
    counts = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", entries[0])}
    assert counts["imports"] == 1 and counts["launches"] > 0
    assert counts["pool_peak_bytes"] >= counts["pool_bytes"] > 0
    assert counts["pool_allocations"] == counts["pool_replacements"] + counts["pool_live"]
    assert counts["pool_live"] > 0
    assert counts["h2d"] > 0 and counts["d2h"] > 0
    events = set()
    for kind in ("plt", "chk"):
        for path in out.glob(f"*_{kind}_*.h5"):
            with h5py.File(path) as f:
                events.add(f.attrs["time"])
                if kind=="plt":
                    assert f["SourceIdentity"].attrs["resolved_backend"] == "cuda"
    assert counts["exports"] == len(events), counts
    kernels = {}
    for s in entries[1:]:
        kernel = dict(re.findall(r"(\w+)=(\w+)", s))
        assert 0 < int(kernel["active_warps"]) <= int(kernel["max_warps"])
        kernels[kernel["kernel"]] = kernel
    assert "update" in kernels and ("reaction" in kernels) == (counts["burn_workspaces"] > 0)
    return {"traffic": counts, "kernels": kernels}


def controls(out):
    values = summary(out)
    assert values["rejected"] == values["repairs"] == 0
    assert values["faces"] > 0
    keys = ("faces", "interfaces", "regrids", "refined", "coarsened", "limited", "constant",
            "reaction_calls", "skipped", "accepted_substeps", "rejected_substeps",
            "heat_stages", "heat_points", "heat_interfaces", "steps")
    return {k: int(values[k]) for k in keys if k in values}


def cases(batch):
    if batch == "ideal":
        yield "transverse", set_params(BASE, v_left=-.2*C, w_right=.1*C), 1
        yield "periodic", contact(BASE), 1
        yield "wall", set_params(BASE,x1l_boundary_type="reflecting",
                                 x1r_boundary_type="reflecting"), 1
    if batch == "amr":
        cfg = set_params(uniform(128, "plm"), lrefinemax=2, regrid_interval=3,
                         refine_threshold=.48, derefine_threshold=.18, chk_dt=.05, plt_dt=.05)
        for sign in (-1,1):
            yield f"contact-{sign}", contact(cfg, 0, sign*.35, 1.8), 8
    if batch == "stellar":
        yield "burn", SOURCE, 5
        # One extra block beyond the workspace cap forces reuse inside a launch.
        yield "workspace", set_params(SOURCE, nblockx1=257, max_blocks=270,
                                      lrefinemax=0, tmax=2.e-13, dt_init=1.e-13,
                                      dt_max=1.e-13, chk_dt=1.e-13, plt_dt=1.e-13,
                                      background_temperature=3.e9), 257
    if batch == "heat":
        yield "wave", wave(256, "plm", .2), 16
        yield "both", set_params(SR, eos_table_path=ROOT / TABLE), 5


def trajectory(root, name, cfg, blocks, reference, device):
    reacting = name in ("burn", "workspace", "both")
    case = BURN if reacting else "SrWave"
    lanes = {"cpu":reference, "cuda":device}
    results = {}
    for backend, exe in lanes.items():
        out = run(exe, root / backend, cfg, case, backend=backend)
        results[backend] = out
        metrics = controls(out)
        if reacting:
            check_integrals(out,blocks)
            assert metrics["accepted_substeps"] > 0
        elif name != "wave":
            verify_ideal(out)
        if name in ("periodic", "wave") or name.startswith("contact"):
            drift(out,blocks)
        if name in ("wave", "both"):
            assert metrics["heat_stages"] == 2*metrics["steps"]
        if name.startswith("contact"):
            assert min(metrics[k] for k in ("refined", "coarsened", "interfaces")) > 0
    cpu, gpu = results.values()
    assert controls(cpu) == controls(gpu), (controls(cpu), controls(gpu))
    report = dict(controls=controls(gpu), resources=resources(gpu))
    counts = report["resources"]["traffic"]
    assert counts["migrations"] == report["controls"]["regrids"]
    assert counts["burn_workspaces"] <= 4096
    if not reacting and not report["controls"]["regrids"]:
        # Import once, then Courant gather + limit, two sets of traces,
        # fluxes and updates, and only one intermediate gather.
        assert counts["launches"] == 1 + 9*report["controls"]["steps"]
    if name == "workspace":
        assert counts["burn_workspaces"] == 4096
    report["continuous"] = compare(cpu,gpu)
    for src, origin in results.items():
        paths = sorted(origin.glob("*_chk_*.h5"))
        assert len(paths) >= 3
        cfg_restart = set_params(cfg,restart="true",restart_file=paths[len(paths)//2])
        for dest, exe in lanes.items():
            route = src+"-to-"+dest
            out = run(exe, root / route, cfg_restart, case, backend=dest)
            assert controls(out)["steps"] == report["controls"]["steps"]
            if dest == "cuda":
                resources(out)
            if src == dest:
                same(results[dest],out)
                report[route] = "bitwise"
            else:
                report[route] = compare(results[dest],out,all_outputs=False)
    (root / "checks.json").write_text(json.dumps(report,indent=2,allow_nan=False))
    print(name, "continuous", max(report["continuous"].values()),
          "steps", report["controls"]["steps"], "traffic", counts, "four restarts passed", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("reference", type=Path)
    parser.add_argument("cuda", type=Path)
    parser.add_argument("batch", choices=("ideal","amr","stellar","heat"))
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True,exist_ok=False)
    for name, text, blocks in cases(args.batch):
        trajectory(args.output / name, name, text, blocks, args.reference.resolve(), args.cuda.resolve())

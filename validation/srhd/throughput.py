"""Interleave single-process SRHD executables at identical physical endpoints.

A lane is an executable and its explicit backend. For example, use --lane
cpu /path/to/ARCH --lane cuda /path/to/ARCH. The first sample in each lane
is a warmup. Keep all logs and verify the actual end states before comparing.
"""
import argparse
import json
from pathlib import Path
import re
from statistics import median
from time import perf_counter

import h5py

from device import (BURN, cases, compare, contact, controls, latest, resources,
                    run, same, set_params, uniform, wave)


def profiles():
    for size in (16, 16384):
        # A non-stationary transverse contact without AMR or a Riemann shock.
        cfg = contact(uniform(size, "plm"))
        yield f"ideal{size}", set_params(cfg, max_blocks=size//16 + 8,
                                        tmax=min(.4, 64/size), plt_dt=1, chk_dt=1)
    yield "contact", next(cases("amr"))[1]
    yield "wave", wave(1024, "plm", .2, duration=.13)
    for name, text, _ in cases("stellar"):
        yield name, text
    yield "both", list(cases("heat"))[-1][1]


def measurement(out, backend, wall):
    data = {"wall_s": wall, **controls(out)}
    text = (out.parent / "stdout.log").read_text()
    if backend == "cuda":
        data.update(resources(out)["traffic"])
    with h5py.File(latest(out, "chk")) as f:
        data["end"] = float(f.attrs["time"])
        data["blocks"] = len(f["level"])
    for line in text.splitlines():
        if not line.startswith("[SRHD timing] "):
            continue  # Earlier CPU revisions report only wall time.
        data.update({k: float(v) for k, v in re.findall(r"(\w+)=([\d.eE+-]+)", line)})
        core = data["advance_s"] + data["courant_s"]
        assert core > 0 and data["cell_updates"] > 0
        data.update(core_s=core, zones_per_s=data["cell_updates"]/core)
    return data


def report(values):
    middle = median(values)
    return dict(median=middle, mad=median(abs(x-middle) for x in values))


def evaluate(root, lanes, name, text, repetitions):
    reference, outputs, samples = {}, {}, {}
    states = None
    for rep in range(repetitions + 1):
        for offset in range(len(lanes)):
            i = (offset + rep) % len(lanes)
            backend, exe = lanes[i]
            key = str(i) + "-" + backend
            start = perf_counter()
            out = run(exe, root/name/key/str(rep), text,
                      BURN if name in ("burn", "workspace", "both") else "SrWave", backend=backend)
            data = measurement(out, backend, perf_counter() - start)
            if key not in reference:
                reference[key] = out
                outputs[key] = dict(binary=str(exe), warmup=data)
                samples[key] = []
            else:
                same(reference[key], out)
                samples[key].append(data)
            if states is None:
                states = controls(out)
            assert controls(out) == states, (key, rep, data, states)
        if rep == 0:
            first = next(iter(reference.values()))
            for key, out in reference.items():
                if out != first:
                    outputs[key]["errors"] = compare(first, out)
    for key, rows in samples.items():
        stats = {k: report([row[k] for row in rows]) for k in rows[0]
                 if k.endswith("_s")}
        outputs[key].update(samples=rows, statistics=stats)
        print(name, key, states["steps"], rows[0]["end"], stats, flush=True)
    (root/name/"results.json").write_text(json.dumps(outputs, allow_nan=False, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--lane", nargs=2, action="append", required=True,
                        metavar=("BACKEND", "EXE"))
    parser.add_argument("--repeat", type=int, default=6)
    tests = dict(profiles())
    parser.add_argument("--only", choices=tests, nargs="+")
    args = parser.parse_args()
    if args.repeat < 1 or not all(backend in ("cpu", "cuda") for backend, _ in args.lane):
        parser.error("Select cpu or cuda for each lane and at least one timed repetition.")
    lanes = [(backend, Path(exe).resolve(strict=True)) for backend, exe in args.lane]
    root = args.root.resolve()
    root.mkdir(parents=True, exist_ok=False)
    for name in args.only or tests:
        evaluate(root, lanes, name, tests[name], args.repeat)

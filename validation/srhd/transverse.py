"""Independent transverse tube test for actual uniform and AMR states.

Run from the repository root with a new directory and one SRHD executable.
ARCH_SRHD_VALIDATION_BACKEND selects cpu (default) or cuda. Pass --compare
with a completed run on the other backend to check every output.
"""
import argparse
import json
from pathlib import Path

import h5py
import numpy as np

from amr import BLOCK, CONSERVE, adaptive_grid, layout, statistics, transverse_tube, uniform
from exact_transverse import reference_checks
from runtime import BACKEND, C, latest, run, set_params, verify_ideal

TIME = .25
UNITS = np.array([1., C, C, C, C*C])


def read(target, roots):
    verify_ideal(target)
    with h5py.File(latest(target)) as f, h5py.File(latest(target, "plt")) as plot:
        assert f.attrs["time"] == plot.attrs["time"] == TIME
        x, dx, order = layout(f, roots)
        np.testing.assert_array_equal(f["level"][:], plot["Grid/level"][:])
        np.testing.assert_array_equal(f["logical_x1"][:], plot["NativeGrid/logical_x1"][:])
        np.testing.assert_allclose(plot["Grid/x"][:]/C, x, rtol=0, atol=2e-15)
        fields = np.column_stack([f[k][:].ravel() for k in CONSERVE])
        for i, k in enumerate(CONSERVE):
            np.testing.assert_array_equal(fields[:, i], plot["Data/"+k][:].ravel())
        fields /= UNITS
        pressure = plot["Data/PRES"][:].ravel()/C**2
    edges = np.append((x-dx/2)[order], 1.)
    assert np.all(np.diff(edges) == dx[order])
    return edges, fields[order], pressure[order]


def norms(dx, values):
    return dx@np.abs(values)


def check(target, roots, solution, adaptive=False):
    stats = statistics(target)
    if adaptive:
        assert stats["interfaces"] > 0 and stats["regrids"] > 2
    edges, measured, pressure = read(target, roots)
    dx = np.diff(edges)
    if adaptive:
        assert min(dx) == 1/(4*roots*BLOCK) and max(dx) == 1/(roots*BLOCK)
    else:
        assert len(dx) == roots*BLOCK and np.all(dx == 1/(roots*BLOCK))
    exact = solution.average(edges, TIME)
    scale = norms(dx, exact)
    assert np.all(scale > 0)
    error = norms(dx, measured-exact)/scale
    # The self-similar waves have not reached either boundary.
    # Only the longitudinal momentum receives a net pressure impulse.
    with h5py.File(next(target.glob("*_chk_0000.h5"))) as f:
        assert f.attrs["time"] == 0.
        x, width, _ = layout(f, roots)
        start = np.column_stack([f[k][:].ravel() for k in CONSERVE])/UNITS
        initial = np.where(x[:, None] < .5, solution.left.conserved(), solution.right.conserved())
        np.testing.assert_allclose(start, initial, rtol=2e-13, atol=0)
    times = []
    residual = np.zeros(5)
    for path in sorted(target.glob("*_chk_*.h5")):
        with h5py.File(path) as f:
            t = f.attrs["time"]
            times.append(t)
            _, weights, _ = layout(f, roots)
            current = np.column_stack([f[k][:].ravel() for k in CONSERVE])/UNITS
        expected = width@start
        expected[1] += t*(solution.left.p-solution.right.p)
        residual = np.maximum(residual, abs(weights@current-expected)/scale)
    np.testing.assert_allclose(times, np.linspace(0., TIME, 6), rtol=0, atol=2e-15)
    assert np.max(residual) < 1e-11, residual
    np.testing.assert_allclose(dx@exact, expected, rtol=1e-12, atol=1e-14)

    # Level membership changes during regridding. Attribute the absolute
    # error by current level, without assuming closed boundaries per level.
    levels = {}
    for level in range(3 if adaptive else 1):
        mask = dx == 1/(roots*BLOCK*2**level)
        assert np.any(mask)
        part = norms(dx[mask], measured[mask]-exact[mask])/scale
        levels[str(level)] = dict(cells=int(mask.sum()), contribution=part.tolist())
    np.testing.assert_allclose(sum(np.array(row["contribution"]) for row in levels.values()),
                               error, rtol=1e-13, atol=0)
    crossing = edges[1:][pressure > .5*solution.hot.p][-1]
    location = abs(crossing-(.5+TIME*solution.front))*roots*BLOCK
    print(target.parent.name, "L1", error, "shock (base cells)", location,
          "budget", max(residual), flush=True)
    return dict(l1=error.tolist(), shock=location, budget=residual.tolist(), levels=levels, stats=stats)


def compare_outputs(out, peer, checks):
    from device import compare

    other = json.loads((peer / "transverse.json").read_text())
    assert {other["backend"], BACKEND} == {"cpu", "cuda"}
    assert set(other["checks"]) == set(checks)
    runs = [f"uniform-{n}" for n in checks if n.isdigit()] + ["adaptive", "rotated"]
    maxima = {}
    for name in runs:
        fields = compare(peer / name / "results", out / name / "results")
        maxima[name] = max(fields.values())
    print("CPU/CUDA maxima", maxima)
    return maxima


def main(out, exe, peer):
    out.mkdir(parents=True, exist_ok=False)
    solution = reference_checks()
    checks = {}
    for n in (256, 512, 1024, 2048, 4096):
        target = run(exe, out / f"uniform-{n}", transverse_tube(uniform(n, "plm")))
        checks[str(n)] = check(target, n//BLOCK, solution)
    errors = np.array([v["l1"] for v in checks.values()])
    assert np.all(np.diff(errors, axis=0) < 0), errors
    for n in (1024, 2048, 4096):
        assert max(checks[str(n)]["l1"]) < .05 and checks[str(n)]["shock"] < 6

    config = transverse_tube(adaptive_grid())
    target = run(exe, out / "adaptive", config)
    result = check(target, 8, solution, True)
    assert max(result["l1"]) < .10 and result["shock"] < 4, result
    checks["adaptive"] = result

    # Rotate the tangential plane by +pi/2 about the shock normal.
    rotated = set_params(config, v_left=0, w_left=-.2*C, v_right=-.1*C, w_right=0)
    other = run(exe, out / "rotated", rotated)
    edges, measured, _ = read(target, 8)
    grid, turned, _ = read(other, 8)
    np.testing.assert_array_equal(grid, edges)
    turned[:, [2, 3]] = turned[:, [3, 2]] * [1, -1]
    dx = np.diff(edges)
    rotation = norms(dx, measured-turned)/norms(dx, measured)
    assert np.max(rotation) < 2e-11, rotation
    print(BACKEND, "rotation", rotation, flush=True)
    report = dict(backend=BACKEND, fields=CONSERVE, checks=checks, rotation=rotation.tolist())
    if peer:
        report["comparison"] = compare_outputs(out, peer, checks)
    (out / "transverse.json").write_text(json.dumps(report, indent=2, allow_nan=False))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("exe", type=Path)
    parser.add_argument("--compare", type=Path)
    args = parser.parse_args()
    main(args.output.resolve(), args.exe.resolve(), args.compare)

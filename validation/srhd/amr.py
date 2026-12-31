"""End-to-end leaf ordering, convergence, synchronous reflux and AMR restart."""
from math import fsum
from pathlib import Path
import re
import sys

import h5py
import numpy as np

import ideal
from runtime import BASE, C, latest, metadata, run, same, set_params, verify_ideal

CONSERVE = ("D", "SX", "SY", "SZ", "TAU")
BLOCK = 16


def uniform(n, method):
    assert n % BLOCK == 0
    return set_params(BASE, nblockx1=n//BLOCK, max_blocks=256, reconstruct=method,
                      limiter="mc", chk_dt=0.2, plt_dt=0.2)


def contact(text, amplitude=0.2, velocity=0.35, rho2=1):
    return set_params(text, amplitude=amplitude, x1l_boundary_type="periodic",
                      x1r_boundary_type="periodic", rho_left=1, rho_right=rho2,
                      p_left=0.3*C*C, p_right=0.3*C*C, u_left=velocity*C, u_right=velocity*C,
                      v_left=-0.2*C, v_right=-0.2*C, w_left=0.15*C, w_right=0.15*C)


def primitives(path):
    with h5py.File(path) as f:
        return {k: item[...].ravel() for k, item in f["Data"].items()}


def layout(file, roots):
    levels = file["level"][:].astype(np.int64)
    start = file["logical_x1"][:].astype(np.int64)
    dx = np.repeat(1/(roots*BLOCK*(2**levels)), BLOCK)
    x = (start[:, None]*BLOCK+np.arange(BLOCK)+0.5).ravel()*dx
    ids = np.argsort(x)
    assert abs(fsum(dx)-1) < 1e-14
    np.testing.assert_allclose((x-dx/2)[ids], np.cumsum(dx[ids])-dx[ids], atol=1e-14, rtol=0)
    assert np.max(np.abs(np.diff(np.repeat(levels, BLOCK)[ids]))) <= 1
    return x, dx, ids


def statistics(target):
    log = (target.parent / "stdout.log").read_text()
    assert "repairs=0" in log
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", log.partition("[SRHD] ")[2].splitlines()[0])}


def drift(target, roots, fields=CONSERVE):
    original = {}
    error = 0
    for path in sorted(target.glob("*_chk_*.h5")):
        with h5py.File(path) as f:
            _, dx, _ = layout(f, roots)
            for name in fields:
                quantities = f[name][:]*dx
                integral = fsum(quantities)
                initial, norm = original.setdefault(name, (integral, fsum(abs(quantities))))
                error = max(error, abs(integral-initial)/(norm or 1))
    assert original and error < 1e-11, error
    return error


def convergence(root, exe, method):
    def sample(test, n):
        text = uniform(n, method)
        if test != "tube":
            text = contact(text, 0.2 if test == "wave" else 0)
        target = run(exe, root / f"{method}-{test}-{n}", text)
        verify_ideal(target)
        init = primitives(next(target.glob("*_plt_0000.h5")))
        end = primitives(latest(target, "plt"))
        with h5py.File(latest(target)) as chk:
            assert chk.attrs["time"] == 0.4
            x, _, ids = layout(chk, n//BLOCK)
        return np.column_stack((x, end["DENS"], end["PRES"]/C**2, end["VELX"]/C,
                                *(state[k] for state in (init, end) for k in CONSERVE)))[ids].tolist()

    print("production", method, flush=True)
    for n in (BLOCK, 8*BLOCK):
        steady = sample("uniform", n)
        assert all(row[4:9] == row[9:] for row in steady)
    ideal.qualify(sample, 0.8 if method == "pcm" else 1.6)


def resume(root, name, text, executables):
    targets = [run(exe, root / f"{name}-{i}", text) for i, exe in enumerate(executables)]
    for i, target in enumerate(targets):
        verify_ideal(target)
        same(targets[0], target)
        files = sorted(target.glob("*_chk_*.h5"))
        assert len(files) > 2
        for j, exe in enumerate(executables):
            restart = set_params(text, restart="true", restart_file=files[len(files)//2])
            resumed = run(exe, root / f"{name}-{i}-to-{j}", restart)
            same(target, resumed)
    return targets[0]


def adaptive_grid():
    return set_params(uniform(128, "plm"), lrefinemax=2, regrid_interval=3,
                      refine_threshold=0.48, derefine_threshold=0.18,
                      chk_dt=0.05, plt_dt=0.05)


def transverse_tube(par):
    return set_params(par, v_left=-0.2*C, w_right=0.1*C, tmax=0.25, plt_dt=0.05,
                      chk_dt=0.05, refine_var="DENS, PRES, VELY, VELZ")


def adapt(root, executables):
    exe = executables[0]
    text = adaptive_grid()
    for sign in (1, -1):
        cfg = contact(text, 0, sign*0.35, 1.8)
        preview = metadata(exe, root, cfg, "--preview-amr")
        target = resume(root, f"contact-{sign}", cfg, executables)
        with h5py.File(target / "SrWave_chk_0000.h5") as f:
            levels = f["level"][:]
            assert preview["complete"] and preview["leafCount"] == len(levels)
            assert levels.max() == 2 and levels.min() < 2
        stats = statistics(target)
        print("contact", sign, "drift", drift(target, 8), stats, flush=True)
        assert stats["interfaces"] and stats["refined"] and stats["coarsened"]
        end = primitives(latest(target, "plt"))
        assert np.max(abs(end["PRES"]/C**2-0.3)) < 1e-11
        assert np.max(abs(end["VELX"]/C-sign*0.35)) < 1e-11

    target = resume(root, "transverse", transverse_tube(text), executables)
    reference = run(exe, root / "finest", transverse_tube(uniform(512, "plm")))
    stats = statistics(target)
    with h5py.File(latest(target)) as f:
        x, dx, _ = layout(f, 8)
    actual = primitives(latest(target, "plt"))["PRES"]/C**2
    uniform_p = primitives(latest(reference, "plt"))["PRES"]/C**2
    edges = np.rint((x-dx/2)*512).astype(int)
    widths = np.rint(dx*512).astype(int)
    average = np.array([np.mean(uniform_p[i:i+k]) for i, k in zip(edges, widths)])
    relative = fsum(abs(actual-average)*dx)/fsum(average*dx)
    front = np.max((x+dx/2)[actual > 0.7])
    position = abs(front-(np.where(uniform_p > 0.7)[0][-1]+1)/512)*128
    print("transverse L1", relative, "root cells", position, stats, flush=True)
    assert relative < 0.1 and position < 4 and stats["interfaces"] and stats["regrids"] > 2


def main(root, *executables):
    root = Path(root).resolve()
    root.mkdir(parents=True, exist_ok=False)
    for method in ("pcm", "plm"):
        convergence(root, executables[0], method)
    adapt(root, executables)


if __name__ == "__main__":
    main(sys.argv[1], *(Path(x).resolve() for x in sys.argv[2:]))

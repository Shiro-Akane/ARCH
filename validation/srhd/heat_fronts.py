"""Weak thermal Riemann fans and insulating walls, using only public SrWave inputs."""
import math
from pathlib import Path
import sys

import h5py
import numpy as np
from scipy.linalg import eig

from amr import primitives
from heat import AMP, GAMMA, P0, wave
from heat_math import pencil
from runtime import C, latest, run, set_params
from stellar import summary

W0 = 1+GAMMA*P0/(GAMMA-1)
RELAX = 1.e5
END = .55


def step(n, beta, boundary, duration=END, amp=AMP, length=1.):
    # Keep heat inertia fixed while taking the short-time limit.
    base = wave(n, "plm", beta, length, duration, P0, .03*RELAX, RELAX, 0.)
    return set_params(base, rho_left=1-amp, rho_right=1+amp,
                      x1l_boundary_type=boundary, x1r_boundary_type=boundary)


def modes(beta):
    u = P0/W0
    cv = u/(GAMMA-1)
    a, b = pencil(cv, u, u, cv*.03, 0., beta)
    speeds, vectors = eig(b, a)
    assert np.all(speeds.imag == 0) and np.all(np.abs(speeds) < 1)
    order = np.argsort(speeds.real)
    basis = vectors.real[:,order]
    weights = np.linalg.solve(basis, [1., -1., 0., 0.])
    assert min(abs(weights)) > .1
    return speeds.real[order], basis*weights


def state(data, t0, beta, amplitude):
    return np.vstack([data["DENS"]-1, data["TEMP"]/t0-1,
                      np.arctanh(data["VELX"]/C)-np.arctanh(beta),
                      data["QHEAT"]/(W0*C**3)])/amplitude


def temperature(out):
    data = primitives(next(out.glob("*_plt_0000.h5")))
    assert np.all(data["QHEAT"] == 0.)
    return np.mean(data["DENS"]*data["TEMP"])


def balance(out, beta, wall=False):
    """The undisturbed far fields have equal p and v and zero heat flux.

    Their net inflow is beta times the opening jump in the conserved
    density. At an insulating wall the momentum receives a wall impulse.
    """
    fields = ("D", "TAU") if wall else ("D", "SX", "TAU")
    openings = {}
    worst = 0.
    for path in sorted(out.glob("*_chk_*.h5")):
        with h5py.File(path) as f:
            for key in fields:
                values = f[key][:].ravel()
                assert np.isfinite(values).all()
                total = math.fsum(values)/values.size
                norm = math.fsum(abs(values))/values.size
                ref, scale, flux = openings.setdefault(
                    key, (total, norm, beta*(values[0]-values[-1])))
                defect = total-ref-flux*f.attrs["time"]
                worst = max(worst, abs(defect)/(max(norm, scale) or 1.))
    assert openings and worst < 1.e-11, worst
    return worst


def fronts(root, exe, beta):
    speeds, basis = modes(beta)
    fronts = .5+speeds*END
    print("fan", beta, "speeds", speeds.tolist(), flush=True)
    errors = []
    for n in (256,512,1024):
        out = run(exe, root / f"contact-{beta}-{n}", step(n,beta,"outflow"))
        with h5py.File(latest(out)) as f:
            assert f.attrs["time"] == END
        x = (np.arange(n)+.5)/n
        data = state(primitives(latest(out,"plt")),temperature(out),beta,AMP)
        projected = np.linalg.solve(basis, data)
        exact = np.sign(x-fronts[:,None])
        error = abs(projected-exact)
        errors.append(float(error.mean()))
        position = np.max(abs(x[np.argmin(abs(projected),axis=1)]-fronts))*n
        outer = np.max(error[:, (x < fronts[0]-.04) | (x > fronts[3]+.04)])
        inner = (fronts[1]+fronts[2])/2
        q0 = basis[3] @ np.sign(inner-fronts)
        assert q0 > 0
        plateau = abs(np.mean(data[3,abs(x-inner)<.01])/q0-1)
        drift = balance(out,beta)
        print("wave", n, "L1", errors[-1], "cells", position, "outer", outer,
              "flux", plateau, "budget", drift, flush=True)
    order = math.log2(errors[-2]/errors[-1])
    print("order", order, flush=True)
    assert errors[0] > errors[1] > errors[2] and order > .45 and errors[-1] < .05
    assert position <= 4 and outer < 1.e-3 and plateau < .03


def walls(root, exe):
    n, amp = 256, 1.e-3
    wall = run(exe, root / "wall", step(n,0.,"reflecting",4.5,amp))
    mirror = run(exe, root / "periodic", step(2*n,0.,"periodic",4.5,amp,2.))
    t0 = temperature(wall)
    assert summary(wall)["peak_heat_flux"] > 0
    drift = balance(wall,0.,wall=True)
    for i,time in enumerate([2.25,4.5],1):
        def load(out):
            path = next(out.glob(f"*_plt_{i:04d}.h5"))
            with h5py.File(path) as f:
                assert f.attrs["time"] == time
            return state(primitives(path),t0,0.,amp)
        single, double = load(wall), load(mirror)
        reference = double[:,n//2:3*n//2]
        assert max(abs(reference[3])) > 0.
        error = np.max(abs(single-reference))
        print("wall", time, "max", error, "budget", drift, flush=True)
        assert error < 1.e-6


if __name__ == "__main__":
    target, binary = (Path(x).resolve() for x in sys.argv[1:])
    target.mkdir(parents=True,exist_ok=False)
    for velocity in (0.,.2,-.2):
        fronts(target,binary,velocity)
    walls(target,binary)

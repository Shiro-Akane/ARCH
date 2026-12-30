"""Independent longitudinal heat checks using a matrix pencil and direct tensor derivatives."""
from io import StringIO
from pathlib import Path
import subprocess
import sys

import numpy as np
from scipy.linalg import eigvals

GAMMA = 5/3


def pencil(capacity, compression, pressure, inertia, flux, beta):
    """Rest perturbations are relative density, relative T, rapidity and heat/w."""
    at = np.array([[1, 0, 0, 0], [1-pressure, capacity, 2*flux, 0],
                   [0, 0, 1, 1], [0, 0, inertia, 1.]])
    ax = np.array([[0, 0, 1, 0], [0, 0, 1, 1],
                   [compression, pressure, 2*flux, 0], [0, inertia, 0, 0.]])
    lorentz = (1-beta*beta)**(-0.5)
    return lorentz*(at+beta*ax), lorentz*(ax+beta*at)


def probe(exe, flag, rows):
    inputs = StringIO()
    np.savetxt(inputs, rows, fmt="%.17g")
    output = subprocess.run([str(exe), flag], input=inputs.getvalue(), text=True,
                            capture_output=True, check=True, timeout=30)
    data = np.loadtxt(StringIO(output.stdout))
    assert len(data) == len(rows) and np.isfinite(data).all()
    return data


def symbols(exe, rng):
    # Independent thermodynamic ratios, nonzero Q and forward/backward boosts.
    rows = []
    for _ in range(256):
        capacity = 10**rng.uniform(-3, -0.5)
        compression = capacity*rng.uniform(.25, 1.1)
        pressure = capacity*rng.uniform(.15, .9)
        inertia = capacity*10**rng.uniform(-6, -.05)
        flux = capacity*rng.uniform(-.08, .08)
        for beta in (0., .8, -.93):
            rows.append((capacity, compression, pressure, inertia, flux, beta))
    actual = probe(exe, "--spectrum", rows)
    worst, growth, accepted = 0., 0., 0
    for row, (ok, left, right) in zip(rows, actual):
        at, ax = pencil(*row)
        speed = eigvals(ax, at)
        if not ok:
            # Rejection may also be due to loss of strict source interlacing.
            at0, ax0 = pencil(*row[:-1], 0.)
            reduced = eigvals(ax0[:3, :3], at0[:3, :3])
            full = eigvals(ax0, at0)
            assert max(abs(full.imag)) > 1e-10 or max(abs(full)) >= 1 or not np.all(
                np.diff(np.sort(np.r_[full.real, reduced.real])) > 0) or not (
                np.all(np.sort(full.real)[:-1] < np.sort(reduced.real)) and
                np.all(np.sort(reduced.real) < np.sort(full.real)[1:]))
            continue
        accepted += 1
        assert max(abs(speed.imag)) < 1e-9 and max(abs(speed)) < 1
        lo, hi = min(speed.real)-left, right-max(speed.real)
        assert min(lo, hi) >= -1e-10 and max(lo, hi) < 1e-7
        worst = max(worst, abs(lo), abs(hi))
        for k in (0., .0001, .1, 1., 10., 1e3, 1e5):
            modes = eigvals(-1j*k*ax-np.diag([0., 0., 0., 1.]), at)
            assert np.isfinite(modes).all()
            growth = max(growth, float(max(modes.real))/(1+abs(k)))
            if not k:
                assert min(modes.real) < 0 and np.count_nonzero(abs(modes) < 1e-10) == 3
    assert accepted >= 100 and accepted < len(rows) and growth <= 1e-9
    print("matrix spectra", accepted, "rejected", len(rows)-accepted,
          "max outer margin", worst, "max scaled growth", growth)


def rates(exe, rng):
    # Differentiate D, M, E directly for arbitrarily prescribed primitive
    # rates. Eliminate Q_t using only the original covariant heat equation.
    rows, exact = [], []
    for _ in range(512):
        p = 10**rng.uniform(-3, -.35)
        beta = rng.uniform(-.9, .9)
        w = 1+2.5*p
        W = (1-beta*beta)**(-.5)
        q = rng.uniform(-.01, .01)*p/w
        tr = rng.uniform(.05, .2)
        H = .003*1.5*p/(tr*w)
        n, t, h, qx, tx, hx = rng.uniform(-1., 1., 6)
        qt = -beta*qx-H*(beta*t+tx+h+beta*hx)-q/(tr*W)
        dd = W*(n+beta*h)
        dp = p*(n+t)/w
        dw = n/w+2.5*dp
        # E+p=(w+2 beta Q) W^2 and M=beta(E+p)+Q, normalized by w0.
        total = W**2*(dw+2*beta*qt+2*(1-beta**2)*q*h+2*beta*h*(1+2*beta*q))
        de = total-dp
        dm = beta*total+(1+2*beta*q)*h+qt
        rows.append((p, beta, q, tr, dd, dm, de, qx, tx, hx))
        exact.append(qt)
    error = np.max(abs(probe(exe, "--rates", rows)-exact))
    print("tensor derivatives", len(rows), "max error", error)
    assert error < 1e-10


if __name__ == "__main__":
    executable = Path(sys.argv[1]).resolve()
    generator = np.random.default_rng(104729)
    symbols(executable, generator)
    rates(executable, generator)

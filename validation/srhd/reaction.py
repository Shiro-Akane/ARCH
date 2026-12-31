"""Independent closed-zone reference using forward physics, rapidity and Radau.

Run with the science environment and the path to arch_srhd_stellar. The test
process supplies only forward table and rate queries to the reference. Its
backward-Euler output is read separately, after integrating the reference.
"""
from contextlib import contextmanager
from math import atanh, cosh, fsum, log2, sinh, tanh
from pathlib import Path
import subprocess
import sys

import numpy as np

TABLE = Path(__file__).resolve().parents[2] / "EOS_toolkit/tables/helmholtz/helm_table.dat"
C = 2.99792458e10
A = np.arange(4., 57., 4.)
A = A[A != 8]
B = np.array([28.29603, 92.16294, 127.62093, 160.64788, 198.25790, 236.53790, 271.78250,
              306.72020, 342.05680, 375.47720, 411.46900, 447.70800, 484.00300])
N_A = 6.0221417930e23
MEV = 1.60217648740e-6
MASS = (A*0.5*(1.67492721184e-24+1.67262163783e-24+9.1093837139e-28)-B*MEV/C**2)
T0, RHO0, DT = 3e9, 1e7, 1e-10
X0 = np.full(len(A), 1e-20)
X0[1:3] = 0.5


def chemical(x):
    return fsum(x*(N_A*MASS/A-1))*C**2


@contextmanager
def library(exe):
    with subprocess.Popen([str(exe), str(TABLE), "--reference"], text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=1) as proc:
        for line in proc.stdout:
            if line.strip() == "READY":
                break
        else:
            raise RuntimeError("The stellar reference probe did not load its table.")

        def ask(op, *values):
            proc.stdin.write(op+" "+" ".join(format(v, ".17g") for v in values)+"\n")
            proc.stdin.flush()
            reply = np.fromstring(proc.stdout.readline(), sep=" ")
            sizes = {"forward":15, "solve":19, "conductivity":1, "heat-zone":17}
            assert reply.size == sizes[op], (op, reply)
            assert np.all(np.isfinite(reply))
            return reply
        try:
            yield ask
        finally:
            proc.stdin.close()
            assert proc.wait(timeout=20) == 0


def reference(ask, beta, interval):
    # Other validation lanes share the mass data without solving this ODE.
    from scipy.integrate import solve_ivp
    from scipy.optimize import root

    # Solve the full forward energy and momentum in rapidity, independently
    # of the production pressure root and its analytic thermodynamic jet.
    def lab(eta, t, x):
        w, u = cosh(eta), sinh(eta)
        rho = d/w
        p, thermal, *rates = ask("forward", rho, t, *x)
        h = C**2 + thermal + chemical(x) + p/rho
        momentum = h*u/C**2
        energy = (w*h-p/d)/C**2
        return momentum, energy, np.asarray(rates)/w, rho

    initial_eta = atanh(beta)
    d = RHO0*cosh(initial_eta)
    momentum, energy, *_ = lab(initial_eta, T0, X0)

    def state(x):
        def residual(pair):
            m, e, *_ = lab(pair[0], T0*pair[1], x)
            return m-momentum, e-energy
        solved = root(residual, [initial_eta, 1.], method="hybr", options={"xtol": 1e-11})
        assert max(abs(solved.fun)) < 3e-14, solved.message
        return solved.x[0], solved.x[1]*T0

    def rhs(_, y):
        eta, temp = state(y[:-1])
        rates = lab(eta, temp, y[:-1])[2]
        return np.r_[rates, 1/cosh(eta)]

    solution = solve_ivp(rhs, (0., interval), np.r_[X0, 0.], method="Radau",
                         atol=1e-16, rtol=2e-11, max_step=interval/8)
    assert solution.success and solution.t[-1] == interval
    x, proper = solution.y[:-1, -1], solution.y[-1, -1]
    eta, t = state(x)
    return np.r_[t, d/cosh(eta), tanh(eta), proper, 0, fsum((x-X0)*B/A)*N_A*MEV, x]


def qualify(exe):
    evolved = []
    with library(exe) as ask:
        for beta in (0., 0.6):
            exact = reference(ask, beta, DT)
            errors = []
            for count in (4, 8, 16):
                result = ask("solve", beta, DT, count)
                assert result[4] <= 1e-3 and np.all(result[6:] >= 0)
                assert abs(fsum(result[6:])-1) < 1e-12
                errors.append(max(abs(result[0]/exact[0]-1), np.max(abs(result[6:]-exact[6:]))))
            order = log2(errors[-2]/errors[-1])
            print("BE", beta, "errors", errors, "order", order, flush=True)
            assert errors[0] > errors[1] > errors[2] and order >= 0.8
            result = ask("solve", beta, DT, 0)
            print("adaptive", beta, "delta_T", result[0]-T0, "delta_X", max(abs(result[6:]-X0)),
                  "temperature error", abs(result[0]/exact[0]-1),
                  "max X error", max(abs(result[6:]-exact[6:])),
                  "proper/lab", result[3]/DT, "Q", result[5], flush=True)
            assert result[4] <= 1e-3 and result[5] > 0 and result[0] > T0
            assert max(abs(result[6:]-X0)) > 1e-10 and max(abs(result[6:]-exact[6:])) < 1e-7
            assert abs(result[0]/exact[0]-1) < 1e-6
            assert abs(fsum(result[6:])-1) < 1e-12 and min(result[6:]) >= 0
            np.testing.assert_allclose(result[1:4], exact[1:4], rtol=2e-8, atol=1e-20)
            assert abs(result[5]-fsum((result[6:]-X0)*B/A)*MEV*N_A) < 1e-14*C**2
            if beta:
                assert result[1] != RHO0 and result[2] != beta
            evolved.append(result)
    assert abs(evolved[0][3]/DT-1) < 1e-12
    assert max(abs(evolved[0][6:]-evolved[1][6:])) > 1e-11
    assert evolved[1][3] < evolved[0][3] and evolved[1][5] != evolved[0][5]


if __name__ == "__main__":
    qualify(Path(sys.argv[1]).resolve())

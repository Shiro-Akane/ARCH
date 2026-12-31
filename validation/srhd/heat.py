"""Conduction through the public SrWave entry. Compare the full linear evolution and the long-wave limit."""
import math
from pathlib import Path
import shutil
import sys

import h5py
import numpy as np
from scipy.linalg import expm

from amr import BLOCK, CONSERVE, layout, primitives, uniform
from heat_math import GAMMA, pencil
from runtime import C, device_control, latest, metadata, run, same, set_params
from stellar import summary

AMP = 2e-5
P0, ALPHA, TR = .05, .003, .1


def wave(n, method, beta, length=1., duration=.4, pressure=P0, alpha=ALPHA, tr=TR, amp=AMP):
    return set_params(uniform(n, method), x1l_boundary_type="periodic", x1r_boundary_type="periodic",
                      x1_max=length*C, amplitude=amp, x_pos=0.5*length*C, rho_left=1, rho_right=1,
                      u_left=beta*C, u_right=beta*C, p_left=pressure*C**2, p_right=pressure*C**2,
                      use_diffusion="true", diff_integrator="RKL2", diff_max_stages=5,
                      diff_cfl=.8, use_thermal_diff="true", use_viscous_diff="false",
                      use_species_diff="false", alpha_therm=alpha*C**2,
                      sr_heat_relaxation_time=tr, tmax=duration, chk_dt=duration/2, plt_dt=duration/2)


def load_result(out, n, duration, amplitude=AMP):
    initial = primitives(next(out.glob("*_plt_0000.h5")))
    final = primitives(latest(out, "plt"))
    assert np.all(initial["QHEAT"] == 0) and min(final["KAPPA"]) > 0
    with h5py.File(latest(out, "plt")) as f:
        assert f.attrs["time"] == duration
    totals = {}
    worst = 0.
    for path in sorted(out.glob("*_chk_*.h5")):
        with h5py.File(path) as f:
            x, dx, order = layout(f, n//BLOCK)
            assert np.array_equal(order, np.arange(n))
            assert "Q" in f and f.attrs["heat_unit"] == "proper-longitudinal-flux-over-c-erg-per-cm3"
            for name in CONSERVE:
                values = f[name][...]*dx
                total = math.fsum(values)
                start, norm = totals.setdefault(name, (total, math.fsum(abs(values))))
                worst = max(worst, abs(total-start)/(max(norm, math.fsum(abs(values))) or 1.))
    assert worst < 1e-11, worst
    with h5py.File(latest(out)) as f:
        np.testing.assert_array_equal(final["QHEAT"], C*f["Q"][...])
    stats = summary(out)
    assert stats["heat_stages"] == 2*stats["steps"] and stats["heat_points"] == n*stats["heat_stages"]
    assert 0 < stats["max_heat_speed"] < C and stats["max_relaxation_cfl"] <= .8
    if amplitude:
        assert stats["peak_heat_flux"] > 0 and max(abs(final["QHEAT"])) > 0
    return initial, final, x, worst


def linear(reference_beta):
    w = 1+GAMMA*P0/(GAMMA-1)
    U = P0/w
    capacity = U/(GAMMA-1)
    at, ax = pencil(capacity, U, U, capacity*ALPHA/TR, 0, reference_beta)
    operator = -np.linalg.solve(at, 2j*np.pi*ax+np.diag([0., 0., 0., 1/TR]))
    return expm(.4*operator) @ np.array([1., -1., 0., 0.])


def compare_modes(root, exe, method, beta):
    mode = linear(beta)
    w = 1+GAMMA*P0/(GAMMA-1)
    errors = []
    for n in (64, 128, 256):
        out = run(exe, root / f"{method}-{beta}-{n}", wave(n, method, beta))
        initial, final, x, drift = load_result(out, n, .4)
        # Initial SrWave pressure is fixed. rho*T recovers the uniform T0.
        t0 = np.mean(initial["TEMP"]*initial["DENS"])
        computed = np.vstack([final["DENS"]-1, final["TEMP"]/t0-1,
                              np.arctanh(final["VELX"]/C)-np.arctanh(beta),
                              final["QHEAT"]/(w*C**3)])/AMP
        exact = np.imag(mode[:, None]*np.exp(2j*np.pi*x))
        error = np.sum(np.mean(abs(computed-exact), axis=1))
        errors.append(float(error))
        p_err = np.mean(abs((final["PRES"]/(P0*C**2)-1)/AMP-sum(exact[:2])))/np.mean(abs(sum(exact[:2])))
        q_err = np.mean(abs(computed[3]-exact[3]))/np.mean(abs(exact[3]))
        print("waves", method, beta, n, error, "P", p_err, "q", q_err, "budget", drift, flush=True)
    order = math.log2(errors[1]/errors[2])
    print("order", method, beta, order, flush=True)
    assert errors[0] > errors[1] > errors[2]
    if method == "pcm":
        assert order > .8
    else:
        assert order > 1.5 and errors[-1] < .01 and max(p_err, q_err) < .05
    return out


def diffusion_limit(root, exe):
    rates = []
    for length in (1., 2.):
        duration = 5*length**2
        n, alpha = 256, .00025
        text = wave(n, "plm", 0., length, duration, .001, alpha, .005)
        target = run(exe, root / f"diffusion-{length}", text)
        opening, final, x, drift = load_result(target, n, duration)

        def harmonic(data):
            s = np.log(data["TEMP"]/opening["TEMP"].mean())-(GAMMA-1)*np.log(data["DENS"])
            return abs(np.mean(s*np.exp(-2j*np.pi*x)))

        rate = -math.log(harmonic(final)/harmonic(opening))/duration
        theory = alpha*(2*np.pi/length)**2/GAMMA
        print("entropy", length, "rate", rate, "limit", theory, "budget", drift, flush=True)
        assert abs(rate/theory-1) < .05
        rates.append(rate)
    assert abs(rates[0]/rates[1]/4-1) < .05


def controls(root, exe):
    cfg = wave(64, "plm", 0., amp=0)
    control = run(exe, root / "uniform", cfg)
    opening, final, _, _ = load_result(control, 64, .4, 0)
    for name in final:
        np.testing.assert_array_equal(final[name], opening[name])
    for face in ("reflecting", "outflow"):
        text = set_params(cfg, x1l_boundary_type=face, x1r_boundary_type=face)
        data = run(exe, root / face, text)
        for name, values in primitives(latest(data, "plt")).items():
            np.testing.assert_array_equal(values, opening[name])
    plan = metadata(exe, root, cfg)
    assert plan["diffusionIntegrator"] == "sr_heat_rk2" and plan["heatRelaxationSeconds"] == TR
    device_control(exe, root, cfg)

    def reject(name, text, expected):
        run(exe, root / ("reject-"+name), text, expect_error=expected)
    absent = "\n".join(line for line in cfg.splitlines() if not line.startswith("sr_heat_relaxation_time"))+"\n"
    reject("absent", absent, "sr_heat_relaxation_time")
    for i, (change, message) in enumerate([
        (dict(sr_heat_relaxation_time=0.), "sr_heat_relaxation_time"),
        (dict(sr_heat_relaxation_time=.0001), "sr_heat_relaxation_time"),
        (dict(use_species_diff="true", D_spec=1.), "species"),
        (dict(use_viscous_diff="true", nu_visc=1.), "viscous"),
        (dict(v_right=.1*C), "transverse"), (dict(alpha_therm=0), "alpha_therm"),
        (dict(diff_integrator="sr_heat_rk2"), "diff_integrator"),
    ]):
        reject(str(i), set_params(cfg, **change), message)


def checkpoints(root, cfg, targets, executables):
    for i, out in enumerate(targets):
        same(targets[0], out)
        middle = sorted(out.glob("*_chk_*.h5"))[1]
        with h5py.File(middle) as f:
            assert f.attrs["time"] == .2 and max(abs(f["Q"][...])) > 0
        for j, exe in enumerate(executables):
            resumed = run(exe, root / f"resume-{i}-{j}", set_params(cfg, restart="true", restart_file=middle))
            same(out, resumed)
    for name, change, message in [
        ("missing", lambda f: f.__delitem__("Q"), "field Q"),
        ("invalid", lambda f: f["Q"].__setitem__(0, np.nan), "heat flux"),
        ("unphysical", lambda f: f["Q"].__setitem__(0, 2*C**2), "recovery"),
        ("unit", lambda f: f.attrs.__delitem__("heat_unit"), "unit"),
        ("layout", lambda f: f.attrs.modify("layout","srhd-flat-1d-D-Sxyz-tau-X-ENUC-f64-v1"), "layout"),
    ]:
        bad = root / f"{name}.h5"
        shutil.copyfile(middle, bad)
        with h5py.File(bad, "r+") as f:
            change(f)
        run(executables[0], root / ("bad-"+name), set_params(cfg, restart="true", restart_file=bad), expect_error=message)
    run(executables[0], root / "bad-relaxation",
        set_params(cfg, restart="true", restart_file=middle, sr_heat_relaxation_time=TR*2),
        expect_error="controls")
    print("heat restart", len(executables)**2, "identical, six invalid restarts rejected")


def main(root, executables):
    root.mkdir(parents=True, exist_ok=False)
    exe = executables[0]
    controls(root, exe)
    for beta in (0., .2):
        for scheme in ("pcm", "plm"):
            out = compare_modes(root, exe, scheme, beta)
    text = wave(256, "plm", .2)
    other = [run(exe, root / f"repeat-{i}", text) for i, exe in enumerate(executables[1:])]
    checkpoints(root, text, [out, *other], executables)
    diffusion_limit(root, exe)


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), [Path(p).resolve() for p in sys.argv[2:]])

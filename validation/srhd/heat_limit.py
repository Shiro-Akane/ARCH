"""Low-speed, low-enthalpy thermal limit through both production SrWave routes."""
import math
from pathlib import Path
import sys

import h5py
import numpy as np
from scipy.linalg import expm

from amr import primitives
from heat import AMP, GAMMA, wave
from heat_math import pencil
from runtime import BACKEND, C, latest, metadata, run, set_params
from stellar import summary


N, K, U, DIFF, STOP = 512, 2*np.pi, .2, .02, .4


def exact(eps, sr):
    if sr:
        p = eps**2
        beta = U*eps
        ratio = p/(1+GAMMA*p/(GAMMA-1))
        capacity = ratio/(GAMMA-1)
        a, b = pencil(capacity, ratio, ratio, DIFF*capacity, 0., beta)
        g = -np.linalg.solve(a, 1j*K*b+np.diag([0.,0.,0.,1/eps]))
        mode = (expm(STOP/eps*g) @ [1.,-1.,0.,0.])[:3]
        mode[2] *= (1-beta**2)/eps  # rapidity to scaled velocity
    else:
        a = np.array([[U,0.,1.],[0.,U,GAMMA-1],[1.,1.,U]])
        g = -1j*K*a-np.diag([0.,DIFF*K**2,0.])
        mode = expm(STOP*g) @ [1.,-1.,0.]
    return np.imag(mode[:,None]*np.exp(1j*K*(np.arange(N)+.5)/N))


def numerical(root, exe, eps, text, sr):
    name = "srhd" if sr else "newtonian"
    out = run(exe, root/f"{name}-{eps}", text)
    plan = metadata(exe,root,text)
    assert plan["hydroModel"] == name and plan["resolvedBackend"] == BACKEND
    assert plan["diffusionIntegrator"] == ("sr_heat_rk2" if sr else "rkl2")
    if sr:
        stats = summary(out)
        assert stats["heat_stages"] > 0 and stats["peak_face_heat_flux"] > 0
    with h5py.File(latest(out,"plt")) as f:
        assert f.attrs["time"] == STOP/eps
    start = primitives(next(out.glob("*_plt_0000.h5")))
    final = primitives(latest(out,"plt"))
    rho = start["DENS"]
    np.testing.assert_allclose(rho,1+AMP*np.sin(K*(np.arange(N)+.5)/N),rtol=0,atol=2.e-14)
    t0 = np.mean(start["TEMP"]*rho)
    return np.vstack([final["DENS"]-1,final["TEMP"]/t0-1,final["VELX"]/(C*eps)-U])/AMP


def norm(a,b):
    return float(np.sum(np.mean(abs(a-b),axis=1)))


def main(root, exe):
    gaps = []
    root.mkdir(parents=True,exist_ok=False)
    for eps in (.2,.1,.05):
        sr_input = wave(N, "plm", U*eps, pressure=eps**2, alpha=DIFF*eps,
                        tr=eps, duration=STOP/eps)
        newton_input = set_params(sr_input,hydro_model="newtonian")
        assert set_params(newton_input,hydro_model="srhd") == sr_input
        n = numerical(root,exe,eps,newton_input,False)
        s = numerical(root,exe,eps,sr_input,True)
        nr, sr = exact(eps,False), exact(eps,True)
        gaps.append(norm(n,s))
        errors = [norm(n,nr),norm(s,sr)]
        print("eps",eps,"gap",gaps[-1],"linear",norm(nr,sr),"errors",errors,flush=True)
        assert max(errors) < 5.e-4
    order = math.log2(gaps[-2]/gaps[-1])
    print("convergence", order,flush=True)
    assert gaps[0] > gaps[1] > gaps[2] and order > 1.5


if __name__=="__main__":
    main(*(Path(x).resolve() for x in sys.argv[1:]))

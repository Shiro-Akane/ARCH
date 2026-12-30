"""Independent homogeneous reacting heat reference in laboratory time.

Only forward thermodynamic, reaction-rate and conductivity queries enter
the reference. The production comparison exercises both half reactions
and both RK stages on a periodic, initially uniform block.
"""
from math import atanh, cosh, exp, fsum, log2, sinh, tanh
from pathlib import Path
import sys

import numpy as np

from reaction import A, RHO0, T0, X0, chemical, library
from runtime import C

RELAX = 2.5e-12
H0 = RHO0*C**2
TANGENT = np.zeros_like(X0)
TANGENT[1:3] = 1., -1.   # add C12, remove O16 at fixed Ye
DY = 1/12-1/16


def derivative(f):
    h = .001
    return (8*(f(h)-f(-h))-(f(2*h)-f(-2*h)))/(12*h)


def reference(ask, beta, steps):
    d = RHO0*cosh(atanh(beta))

    def tensor(eta, log_t, q, x, offset):
        w, b = cosh(eta), tanh(eta)
        rho = d/w
        p, e = ask("forward",rho,T0*exp(log_t),*x)[:2]
        h = rho*(C**2+e+offset)+p
        return np.array([w*w*b*h/H0+q*cosh(2*eta),
                         (w*w*h-p)/H0+q*sinh(2*eta)])

    def rhs(state):
        eta, y, q = state[:3]
        x = state[3:]
        assert x.min() >= 0 and abs(fsum(x)-1) < 1.e-12 and min(x[1:3]) > .002
        w, b = cosh(eta), tanh(eta)
        rho, temp = d/w, T0*exp(y)
        xp = (RELAX/w)*ask("forward",rho,temp,*x)[2:]
        kappa = ask("conductivity",rho,temp,*x)[0]
        assert kappa > 0
        k = kappa*temp/(RELAX*C**2*H0)
        e = chemical(x)
        # Hold D and the current heat variable fixed during both derivatives.
        f_eta = derivative(lambda z: tensor(eta+z,y,q,x,e))
        f_log = derivative(lambda z: tensor(eta,y+z,q,x,e))
        # Helmholtz uses Y and Ye. First vary the thermal terms only,
        # then add the true nuclear mass change of all thirteen species.
        fx = derivative(lambda z: tensor(eta,y,q,x+z*TANGENT,e))*(fsum(xp/A)/DY)
        fx += rho*chemical(xp)/H0*w*w*np.array([b,1.])
        matrix = np.array([[f_eta[0],f_log[0],cosh(2*eta)],
                           [f_eta[1],f_log[1],sinh(2*eta)],
                           [k,b*k,1.]])
        rates = np.linalg.solve(matrix,[-fx[0],-fx[1],-q/w])
        return np.r_[rates,xp]

    state = np.r_[atanh(beta),0.,0.,X0]
    opening = tensor(*state[:3],X0,chemical(X0))
    dt = 4./steps
    worst = 0.
    for _ in range(steps):
        a = rhs(state)
        b = rhs(state+.5*dt*a)
        c = rhs(state+.5*dt*b)
        d4 = rhs(state+dt*c)
        state += dt/6*(a+2*b+2*c+d4)
        current = tensor(*state[:3],state[3:],chemical(state[3:]))
        worst = max(worst, max(abs(current-opening)))
    assert worst < 1.e-11
    eta, y, q = state[:3]
    print("reference",beta,steps,"tensor drift",worst,"Q",q*H0,flush=True)
    return np.r_[T0*exp(y),d/cosh(eta),tanh(eta),q*H0,state[3:]]


def qualify(exe):
    heat = []
    with library(exe) as ask:
        for beta in (0.,.6,-.6):
            coarse = reference(ask,beta,64)
            exact = reference(ask,beta,128)
            if beta:
                assert abs(coarse[3]/exact[3]-1) < 1.e-6
            else:
                assert coarse[3] == exact[3] == 0
            errors = []
            for steps in (8,16,32,64):
                got = ask("heat-zone",beta,steps)
                assert got[0] > T0 and abs(got[0]/exact[0]-1) < 1.e-6
                np.testing.assert_allclose(got[1:3],exact[1:3],rtol=2.e-8,atol=1.e-20)
                assert min(got[4:]) >= 0 and abs(fsum(got[4:])-1) < 1.e-12
                assert max(abs(got[4:]-exact[4:])) < 1.e-7
                if beta:
                    errors.append(abs(got[3]/exact[3]-1))
                    assert got[3]*beta < 0
                else:
                    assert got[3] == 0
            heat.append(got[3])
            if beta:
                order = log2(errors[-2]/errors[-1])
                print("split",beta,"Q",got[3],"errors",errors,"order",order,flush=True)
                assert errors[-1] < .003 and order >= .8
    assert heat[0] == 0 and abs(heat[1]/heat[2]+1) < 1.e-10


if __name__=="__main__":
    qualify(Path(sys.argv[1]).resolve())

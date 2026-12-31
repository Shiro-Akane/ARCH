"""Self-similar transverse shock tube, c=1. Both initial normal speeds vanish.

Pons, Martí & Müller (2000), https://arxiv.org/abs/astro-ph/0005038,
sections 3 and 4. Solve in normal rapidity, keeping both components of
h W v_t fixed along the wave from each side. The reference uses no ARCH
physics routines, numerical flux, or interpolation from another grid.
"""
from math import asinh, log, sqrt, tanh
from typing import NamedTuple

import numpy as np

from exact_riemann import G, GAMMA, LEFT, RIGHT, bisection, sound, taub

NODES, WEIGHTS = np.polynomial.legendre.leggauss(32)


class State(NamedTuple):
    rho: float
    p: float
    x: float = 0.
    y: float = 0.
    z: float = 0.

    @property
    def h(self):
        return 1 + G*self.p/self.rho

    @property
    def w(self):
        return 1/sqrt(1-self.x**2-self.y**2-self.z**2)

    @property
    def transverse(self):
        return self.h*self.w*np.array([self.y, self.z])

    def conserved(self):
        d = self.rho*self.w
        m = (self.rho+G*self.p)*self.w**2
        tau = d*(self.w-1)+self.p*(G*self.w**2-1)
        return np.array([d, m*self.x, m*self.y, m*self.z, tau])

    def potential(self, xi):
        # Total energy here includes rest mass. Subtract D only after
        # integrating the conservation law over the cell.
        d = self.rho*self.w
        a = self.rho*self.h*self.w**2
        u = np.array([d, a*self.x, a*self.y, a*self.z, a-self.p])
        flux = self.x*u + np.array([0, self.p, 0, 0, self.x*self.p])
        return xi*u - flux

    def characteristic(self, sign):
        # Boost the normal acoustic speed back from the frame with vx = 0.
        a = self.transverse
        cs = sound(self.rho, self.p)
        b = sign*cs/sqrt(1+(a@a)*(1-cs**2)/self.h**2)
        return (self.x+b)/(1+self.x*b)


def state(rho, p, x, a):
    hw = sqrt(((1+G*p/rho)**2+a@a)/(1-x*x))
    return State(rho, p, x, float(a[0]/hw), float(a[1]/hw))


class Riemann:
    def __init__(self, left=State(*LEFT, -.2, 0.), right=State(*RIGHT, 0., .1)):
        assert left.p > right.p > 0 and left.x == right.x == 0
        self.left, self.right = left, right
        self.a, self.b = left.transverse, right.transverse
        p = bisection(lambda p: self.fan(p).x-self.shock(p)[0].x, right.p, left.p)
        self.hot = self.fan(p)
        self.dense, self.front = self.shock(p)
        self.head = left.characteristic(-1)
        self.tail = self.hot.characteristic(-1)
        self.contact = self.hot.x

    def fan(self, p):
        # Integrate d(atanh vx)/d(log p) down the left isentrope.
        length = log(self.left.p/p)
        q = self.left.p*np.exp(-.5*length*(NODES+1))
        rho = self.left.rho*(q/self.left.p)**(1/GAMMA)
        h = 1+G*q/rho
        cs2 = GAMMA*q/(h*rho)
        a2 = self.a@self.a
        slope = q*np.sqrt((h*h+(1-cs2)*a2)/cs2)/(rho*(h*h+a2))
        x = tanh(.5*length*(WEIGHTS@slope))
        return state(self.left.rho*(p/self.left.p)**(1/GAMMA), p, x, self.a)

    def shock(self, p):
        r = self.right
        if p == r.p:
            return r, r.characteristic(1)
        rho, j2 = taub(p, r.rho, r.p)
        # Baryon flux in the shock frame fixes the relative rapidities.
        eta = asinh(sqrt(j2)/(r.rho*r.w))
        h = 1+G*p/rho
        delta = asinh(sqrt(j2)/(rho*sqrt(1+(self.b@self.b)/h**2)))
        return state(rho, p, tanh(eta-delta), self.b), tanh(eta)

    def sample(self, xi):
        if xi <= self.head:
            return self.left
        if xi < self.tail:
            p = bisection(lambda q: self.fan(q).characteristic(-1)-xi,
                          self.hot.p, self.left.p)
            return self.fan(p)
        if xi < self.contact:
            return self.hot
        return self.dense if xi < self.front else self.right

    def average(self, edges, time):
        # For a self-similar weak solution, d(xi U - F)/d xi = U.
        # The jump conditions make xi U - F continuous at both fronts.
        xi = (edges-.5)/time
        boundary = np.array([self.sample(q).potential(q) for q in xi])
        means = np.diff(boundary, axis=0)/np.diff(xi)[:, None]
        means[:, 4] -= means[:, 0]
        return means

    def verify(self):
        assert -1 < self.head < self.tail < self.contact < self.front < 1
        assert abs(self.contact-self.dense.x) < 2e-13
        assert log(self.dense.p/self.right.p) > GAMMA*log(self.dense.rho/self.right.rho)
        for u, v, xi in ((self.hot, self.dense, self.contact),
                         (self.dense, self.right, self.front)):
            np.testing.assert_allclose(u.potential(xi), v.potential(xi), rtol=2e-12, atol=2e-12)
        for a, b in ((self.hot,self.left), (self.dense,self.right)):
            np.testing.assert_allclose(a.transverse, b.transverse, rtol=2e-13, atol=0)


def check_integral(solution):
    # Integrate conserved variables directly in smooth pieces. The chosen
    # cells also straddle rarefaction edges, the contact and the shock.
    edges = np.array([0., .34, .40, .53, .60, .69, .74, 1.])
    time = .25
    xi = (edges-.5)/time
    waves = [solution.head, solution.tail, solution.contact, solution.front]
    expected = []
    for lo, hi in zip(xi[:-1], xi[1:]):
        knots = [lo, *(x for x in waves if lo < x < hi), hi]
        integral = np.zeros(5)
        for a, b in zip(knots[:-1], knots[1:]):
            for node, weight in zip(NODES, WEIGHTS):
                s = solution.sample(.5*((b-a)*node+a+b))
                integral += .5*(b-a)*weight*s.conserved()
        expected.append(integral/(hi-lo))
    np.testing.assert_allclose(solution.average(edges, time), expected, rtol=2e-12, atol=2e-13)


def reference_checks():
    import exact_riemann as normal

    normal.verify()
    s = Riemann(State(*LEFT), State(*RIGHT))
    s.verify()
    np.testing.assert_allclose([s.hot.p,s.head,s.tail,s.contact,s.front],
                               [normal.P_STAR,normal.HEAD,normal.TAIL,normal.CONTACT,normal.FRONT],
                               atol=2e-13, rtol=0)
    # Table 1 of Pons et al., both transverse magnitudes 0.9.
    benchmark = Riemann(State(1.,1000.,0.,.9,0.), State(1.,.01,0.,.9,0.))
    benchmark.verify()
    np.testing.assert_allclose([benchmark.hot.p,benchmark.contact,benchmark.front],
                               [.904,.319,.445], rtol=0, atol=.0005)
    result = Riemann()
    result.verify()
    check_integral(result)
    print('transverse star', result.hot, result.dense)
    print('fronts', result.head, result.tail, result.contact, result.front)
    return result


if __name__ == "__main__":
    reference_checks()

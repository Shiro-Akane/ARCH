"""Independent ideal-gas shock tube reference in c=1 units.

Use a left isentrope and right Taub shock. Nothing here calls the finite
volume solver. The Rankine-Hugoniot residual uses total energy including
rest mass, independent of the evolved reduced energy.
"""
from math import atanh, log, sqrt, tanh

GAMMA = 5.0 / 3.0
LEFT = (10.0, 13.33, 0.0)
RIGHT = (1.0, 1.0e-6, 0.0)
G = GAMMA / (GAMMA - 1.0)


def bisection(f, lo, hi):
    assert f(lo) >= 0 >= f(hi)
    for _ in range(64):
        mid = (lo + hi) / 2
        if f(mid) > 0:
            lo = mid
        else:
            hi = mid
    return (lo + hi) / 2


def sound(rho, p):
    return sqrt(GAMMA * p / (rho + G * p))


def invariant(cs):
    a = sqrt(GAMMA - 1)
    return 2 * atanh(cs / a) / a


def isentrope(p):
    rho = LEFT[0] * (p / LEFT[1]) ** (1 / GAMMA)
    v = tanh(invariant(sound(*LEFT[:2])) - invariant(sound(rho, p)))
    return rho, p, v


def taub(p, rho0, p0):
    """Post-shock proper density and squared invariant mass flux."""
    assert p > p0
    h0 = 1 + G * p0 / rho0
    k = (p - p0) / (G * p)
    h = (sqrt(k*k + 4*(1-k)*(h0*h0 + (p-p0)*h0/rho0)) - k) / (2*(1-k))
    rho = G * p / (h-1)
    return rho, (p-p0)/(h0/rho0-h/rho)


def shock(p):
    rho0, p0, _ = RIGHT
    if p == p0:
        return RIGHT, sound(rho0, p0)
    rho, j2 = taub(p, rho0, p0)
    # The invariant velocity between the two states depends on their
    # proper energies, and is the lab speed here because the right gas rests.
    e0, e = rho0 + (G-1)*p0, rho + (G-1)*p
    v = sqrt((p-p0)*(e-e0)/((e0+p)*(e+p0)))
    return (rho, p, v), sqrt(j2/(rho0*rho0+j2))


def characteristic(state):
    rho, p, v = state
    a = sound(rho, p)
    return (v-a)/(1-v*a)


P_STAR = bisection(lambda p: isentrope(p)[2]-shock(p)[0][2], RIGHT[1], LEFT[1])
FAN_STAR = isentrope(P_STAR)
SHOCK_STAR, FRONT = shock(P_STAR)
HEAD, TAIL = characteristic(LEFT), characteristic(FAN_STAR)
CONTACT = FAN_STAR[2]


def sample(xi):
    if xi <= HEAD:
        return LEFT
    if xi < TAIL:
        return isentrope(bisection(lambda p: characteristic(isentrope(p))-xi, P_STAR, LEFT[1]))
    if xi < CONTACT:
        return FAN_STAR
    return SHOCK_STAR if xi < FRONT else RIGHT


def jump(state):
    rho, p, v = state
    w = 1/sqrt(1-v*v)
    d, m, e = rho*w, (rho+G*p)*w*w*v, (rho+G*p)*w*w-p
    return d*(v-FRONT), m*(v-FRONT)+p, m-FRONT*e


def verify():
    assert HEAD < TAIL < CONTACT < FRONT < 1
    assert abs(CONTACT-SHOCK_STAR[2]) < 2e-14
    assert log(P_STAR/RIGHT[1]) > GAMMA*log(SHOCK_STAR[0]/RIGHT[0])
    assert max(abs(a-b) for a, b in zip(jump(SHOCK_STAR), jump(RIGHT))) < 2e-14
    for i in range(1, 100):
        xi = HEAD + (TAIL-HEAD)*i/100
        rho, p, v = sample(xi)
        assert abs(characteristic((rho, p, v))-xi) < 2e-14
        assert abs(atanh(v)+invariant(sound(rho, p))-invariant(-HEAD)) < 2e-14


if __name__ == "__main__":
    verify()
    print("star", FAN_STAR, SHOCK_STAR, "waves", HEAD, TAIL, CONTACT, FRONT)

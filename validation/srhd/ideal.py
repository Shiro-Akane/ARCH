"""Physical acceptance of SRHD gamma-law profiles in c=1 units."""
from math import fsum, log2, pi, sin
from pathlib import Path
import subprocess
import sys

import exact_riemann as reference


def shock_error(profile):
    n = len(profile)
    exact = [reference.sample((x-0.5)/0.4) for x, *_ in profile]
    assert all(rho > 0 and p > 0 and abs(v) < 1 for _, rho, p, v, *_ in profile)
    # A first-order numerical stencil extends beyond the exact fan. Report
    # the precursor separately from the shock and integral error gates.
    assert all(state == reference.LEFT for row, state in zip(profile, exact) if row[0] < 0.02)
    far = max(abs(p-13.33) for x, _, p, *_ in profile if x < 0.02)
    print("far-left pressure error", n, far, "below 1e-8", far < 1e-8)
    errors = [fsum(abs(row[k+1]-s[k]) for row, s in zip(profile, exact))
              / fsum(s[k] for s in exact) for k in (0, 1)]
    # The pressure half-height isolates the shock even when the contact smears.
    crossing = max(i for i, row in enumerate(profile) if row[2] > 0.5*reference.P_STAR)
    offset = abs(crossing+1 - n*(0.5 + 0.4*reference.FRONT))
    print("tube", n, "relative L1 rho, p", errors, "shock offset in cells", offset)
    return (*errors, offset, far)


def waves_error(profile):
    n = len(profile)
    error = fsum(abs(rho-1-0.2*sin(2*pi*(x-0.35*0.4))) for x, rho, *_ in profile)/n
    assert max(abs(row[2]-0.3) for row in profile) < 1e-11
    assert max(abs(row[3]-0.35) for row in profile) < 1e-11
    drift = max(abs(fsum(row[k+5]-row[k] for row in profile))
                / fsum(abs(row[k]) for row in profile) for k in range(4, 9))
    print("wave", n, "absolute L1 rho", error, "conservation", drift)
    assert drift < 1e-11
    return error


def qualify(profile, min_order=0.8):
    reference.verify()
    waves = [waves_error(profile("wave", n)) for n in (64, 128, 256)]
    assert waves[0] > waves[1] > waves[2]
    order = log2(waves[1]/waves[2])
    print("last density order", order)
    assert order >= min_order
    tube = [shock_error(profile("tube", n)) for n in (256, 512, 1024)]
    assert all(tube[0][k] > tube[1][k] > tube[2][k] for k in (0, 1))
    assert tube[-1][1] < 0.05 and tube[-1][2] <= 6
    assert tube[-1][3] < 1e-8 and tube[-1][3] <= max(tube[0][3], 2e-13)


def main(executable):
    def sample(case, count):
        result = subprocess.run([str(Path(executable).resolve()), case, str(count)],
                                text=True, check=True, capture_output=True, timeout=120)
        rows = [list(map(float, line.split())) for line in result.stdout.splitlines()]
        assert len(rows) == count and all(len(row) == 14 for row in rows)
        return rows

    steady = sample("uniform", 64)
    assert all(row[4:9] == row[9:] for row in steady)
    for n in (256, 512, 1024):
        interior = sample("tube", n)
        expanded = sample("extended", 2*n)[n//2:3*n//2]
        assert all(a[0] == b[0] for a, b in zip(interior, expanded))
        error = max(abs(a[k]-b[k]) for a, b in zip(interior, expanded)
                    if 0.1 <= a[0] <= 0.9 for k in (1, 2, 3))
        print("boundary sensitivity", n, error)
        assert error < 2e-10
    qualify(sample)


if __name__ == "__main__":
    main(sys.argv[1])

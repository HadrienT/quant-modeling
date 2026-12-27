"""#770 item 2: why affine.py's linear stand-in and the C++'s differ by 0.56
to 0.79 bp on BENCHOP-SLV 3's mirror case (rho_sr +0.5, rho_vr -0.5).

Refines, one at a time, what either side discretises, and prints the
implied-vol error against the recorded Monte Carlo of CASES:
- the table of (a(t), b(t)) affine.py interpolates (400 uniform intervals),
  uniformly and on nodes clustered at t = 0, and its Runge-Kutta steps;
- the COS truncation range of hhw_common.cos_call_prices, [-L w, L w] with w
  from a proxy of the variance (L = 10 by default).

The range is the cause: at L = 10 it cuts the fat left tail of this case.
The C++ builds its range from the cumulants (c4 included, L = 14), and its own
mesh (12/24 intervals against 16384) moves this case by at most 0.03 bp
(HestonHullWhiteH1Linear.MeshResolvesTheRegressionNearTimeZero).

usage: linear_reference_check.py  (from this folder, ~2 min on one core)
"""

import sys

import numpy as np

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from affine import affine_phi, regression_tables  # noqa: E402
from hhw_common import (  # noqa: E402
    CASES,
    cos_call_prices,
    iv_bp_error,
    sqrt_regression,
)


def clustered_tables(c, n):
    """regression_tables on t = T (k / n)^3 (rho_sr > 0: b needs no cap)."""
    if c.rho_sr < 0:
        raise ValueError("clustered_tables: the cap of b is not applied here")
    t = c.T * (np.arange(n + 1) / n) ** 3
    ab = np.array([sqrt_regression(c, ti) for ti in t])
    return t, ab[:, 0], ab[:, 1]


def errors(c, tables, steps, L=10.0, N=160):
    p = cos_call_prices(
        lambda u: affine_phi(u, c, tables=tables, steps=steps), c, N=N, L=L
    )
    return [
        iv_bp_error(p[k], c.mc_call[k], c.F, c.strikes[k], c.T, c.P) for k in range(3)
    ]


if __name__ == "__main__":
    c = CASES[1]
    print(c.name, "error against the recorded MC, bp; C++ (12/24 mesh):", c.lin_bp)
    for n in (400, 1600, 6400):
        e = errors(c, regression_tables(c, n=n), 2000)
        print(f"  uniform table   n {n:5d}: " + "  ".join(f"{x:+8.3f}" for x in e))
    for n in (200, 800):
        for steps in (2000, 8000):
            e = errors(c, clustered_tables(c, n), steps)
            print(
                f"  clustered table n {n:5d}, {steps} RK4 steps: "
                + "  ".join(f"{x:+8.3f}" for x in e)
            )
    tables = clustered_tables(c, 800)
    for L, N in ((10.0, 1024), (14.0, 1024), (20.0, 1024), (28.0, 2048), (40.0, 2048)):
        e = errors(c, tables, 2000, L, N)
        print(
            f"  clustered table n   800, COS range L {L:4.0f}, N {N:4d}: "
            + "  ".join(f"{x:+8.3f}" for x in e)
        )

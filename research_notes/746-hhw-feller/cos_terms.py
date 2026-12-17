"""How many COS terms, and how many of them need the PDE?

BENCHOP-SLV 3's Heston function decays slowly in u (kappa theta / xi^2 =
0.02: the law of ln F has a sharp peak), so |phi| > 1e-12 on every term of
a 160-term expansion. (1) the COS price's convergence in N (linear stand-in,
cheap); (2) a hybrid: the PDE for the first n_pde terms only, the linear
stand-in's phi beyond -- the error against the all-PDE price, in bp.
"""

import math
import sys

import numpy as np

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from affine import affine_phi, regression_tables  # noqa: E402
from fourier_fd import fourier_fd_phi  # noqa: E402
from hhw_common import CASES, cos_call_prices, implied_vol  # noqa: E402


def ivs(c, p):
    return np.array([implied_vol(p[k], c.F, c.strikes[k], c.T, c.P) for k in range(3)])


for c in CASES[:4]:
    tab = regression_tables(c)
    print(c.name)
    ref = ivs(
        c,
        cos_call_prices(
            lambda u: affine_phi(u, c, "linear", tables=tab, steps=4000), c, N=2048
        ),
    )
    for N in (32, 64, 96, 128, 160, 256, 512):
        p = ivs(
            c,
            cos_call_prices(
                lambda u: affine_phi(u, c, "linear", tables=tab, steps=4000), c, N=N
            ),
        )
        print(
            f"  linear stand-in, N {N:4d} vs N 2048: "
            + " ".join(f"{e:+8.3f}" for e in 1e4 * (p - ref))
        )
    full = None
    for n_pde in (160, 64, 32, 16, 8):

        def phi(u):
            out = affine_phi(u, c, "linear", tables=tab, steps=4000)
            out[:n_pde] = fourier_fd_phi(
                u[:n_pde],
                c,
                M=100,
                Nt=40,
                control="heston",
                tables=tab,
                power=4,
                vmax=8.0,
            )
            return out

        p = ivs(c, cos_call_prices(phi, c, N=160))
        if full is None:
            full = p
        print(
            f"  PDE on the first {n_pde:3d} of 160 terms, linear beyond, vs all PDE: "
            + " ".join(f"{e:+8.3f}" for e in 1e4 * (p - full))
        )
    sys.stdout.flush()

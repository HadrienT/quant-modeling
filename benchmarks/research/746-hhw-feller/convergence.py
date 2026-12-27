"""Candidate E's discretisation: how coarse can the grid be?

For each case, the Fourier-FD price at (M, Nt) against the reference
M = 800, Nt = 320, in bp of implied vol, plus the Richardson value
(4 p(2M) - p(M)) / 3 (the error is ~M^-2 on the power-4 grid), and the
number of COS terms carrying |phi| > 1e-12 (the only ones a C++ port needs
to solve the PDE for: the others are dropped from the sum).

Also the pure-Heston check (sigma_r = 0, no control: g itself on the grid)
against the closed form, which isolates the v = 0 boundary treatment.
"""

import copy
import math
import sys

import numpy as np

sys.path.insert(0, __file__.rsplit("/", 1)[0])

from affine import regression_tables  # noqa: E402
from fourier_fd import fourier_fd_phi  # noqa: E402
from hhw_common import CASES, cos_call_prices, heston_phi, implied_vol  # noqa: E402


def ivs(c, p):
    return np.array([implied_vol(p[k], c.F, c.strikes[k], c.T, c.P) for k in range(3)])


def main():
    c = copy.deepcopy(CASES[0])
    c.sigma_r, c.rho_sr, c.rho_vr = 1e-12, 0.0, 0.0
    ex = ivs(c, cos_call_prices(lambda u: heston_phi(u, c), c, N=160))
    print(
        "== pure Heston (BENCHOP-SLV 3 variance, sigma_r = 0), no control, error vs closed form, bp"
    )
    for M in (50, 100, 200, 400, 800):
        p = cos_call_prices(
            lambda u: fourier_fd_phi(
                u, c, M=M, Nt=320, control="none", power=4, vmax=8.0
            ),
            c,
            N=160,
        )
        print(f"  M {M:4d}", " ".join(f"{e:+7.3f}" for e in 1e4 * (ivs(c, p) - ex)))

    print(
        "== HHW, Heston control, power-4 grid on [0, 8]: error vs M = 800 / Nt = 320, bp"
    )
    for c in CASES[:4]:
        tab = regression_tables(c)

        def price(M, Nt, N=160):
            return ivs(
                c,
                cos_call_prices(
                    lambda u: fourier_fd_phi(
                        u,
                        c,
                        M=M,
                        Nt=Nt,
                        control="heston",
                        tables=tab,
                        power=4,
                        vmax=8.0,
                    ),
                    c,
                    N=N,
                ),
            )

        ref = price(800, 320)
        # significant COS terms (cos_call_prices' interval: L = 10 standard deviations each side)
        total_var = c.v0 * c.T + c.theta * c.T + c.int_s2() + 0.2 * c.xi * c.T
        width = 20 * math.sqrt(total_var) + 0.5 * total_var
        uu = np.arange(160) * math.pi / width
        nsig = int(np.sum(np.abs(heston_phi(uu, c)) > 1e-12))
        print(f"  {c.name}: COS terms with |phi_Heston| > 1e-12: {nsig} of 160")
        for M, Nt in (
            (25, 10),
            (25, 20),
            (50, 10),
            (50, 20),
            (50, 40),
            (100, 20),
            (100, 40),
            (200, 80),
        ):
            p = price(M, Nt)
            line = f"    M {M:3d} Nt {Nt:3d} " + " ".join(
                f"{e:+7.3f}" for e in 1e4 * (p - ref)
            )
            if M <= 100:
                p2 = price(2 * M, Nt)
                rich = (4 * p2 - p) / 3
                line += "   Richardson M/2M " + " ".join(
                    f"{e:+7.3f}" for e in 1e4 * (rich - ref)
                )
            print(line)
        p = price(100, 40, N=nsig + 4)
        print(
            f"    M 100 Nt 40 with N = {nsig + 4} COS terms: "
            + " ".join(f"{e:+7.3f}" for e in 1e4 * (p - ref))
        )
        sys.stdout.flush()


if __name__ == "__main__":
    main()

"""Reads results/mc_*.txt (mc_forward.py) and sets the independent Monte
Carlo beside the recorded one and beside candidate E (Fourier-FD at
M = 800, Nt = 320), in implied vol.

For each case and dt: the independent MC's iv minus candidate E's (bp, with
its s.e.), and the recorded C++ MC's iv minus candidate E's. The sigma_r = 0
runs (pure Heston, BENCHOP-SLV 3's variance) are set against Heston's closed
form: they measure the full-truncation Euler scheme's own bias in dt.
"""

import copy
import glob
import re
import sys

import numpy as np

sys.path.insert(0, __file__.rsplit("/", 1)[0])
from affine import regression_tables  # noqa: E402
from fourier_fd import fourier_fd_phi  # noqa: E402
from hhw_common import (
    CASES,
    black_vega,
    cos_call_prices,
    heston_phi,
    implied_vol,
)  # noqa: E402

LINE = re.compile(
    r"dt=1/(\d+) paths=2\^(\d+) seed=(\d+) K=\s*([\d.]+) call ([\d.]+) se ([\d.]+) iv ([\d.]+)"
)


def load(pattern, exclude=None):
    out = {}
    for f in glob.glob(pattern):
        if exclude and exclude in f:
            continue
        for line in open(f):
            m = LINE.search(line)
            if m:
                spy = int(m.group(1))
                out.setdefault(spy, []).append(
                    (
                        float(m.group(4)),
                        float(m.group(5)),
                        float(m.group(6)),
                        float(m.group(7)),
                    )
                )
    return dict(sorted(out.items()))


def main():
    here = __file__.rsplit("/", 1)[0]
    print(
        "== independent conditional MC (T-forward, full-truncation Euler, 2^21 paths) vs candidate E, bp of iv"
    )
    for ci, c in enumerate(CASES):
        runs = load(f"{here}/results/mc_{ci}_*.txt", exclude="_0.0.txt")
        if not runs:
            continue
        tab = regression_tables(c)
        ref = cos_call_prices(
            lambda u: fourier_fd_phi(
                u, c, M=800, Nt=320, control="heston", tables=tab, power=4, vmax=8.0
            ),
            c,
            N=160,
        )
        iv_ref = [implied_vol(ref[k], c.F, c.strikes[k], c.T, c.P) for k in range(3)]
        rec = [
            1e4 * (implied_vol(c.mc_call[k], c.F, c.strikes[k], c.T, c.P) - iv_ref[k])
            for k in range(3)
        ]
        print(
            f"{c.name}: recorded C++ MC (QE dt 1/48) minus E: "
            + "  ".join(f"{r:+6.2f}" for r in rec)
        )
        for spy, rows in runs.items():
            if len(rows) != 3:
                continue
            cells = []
            for k, (K, p, se, iv) in enumerate(rows):
                vega = black_vega(c.F, K, c.T, iv, c.P)
                cells.append(f"{1e4 * (iv - iv_ref[k]):+6.2f} ({1e4 * se / vega:4.2f})")
            print(f"   dt 1/{spy:<4d} MC minus E: " + "  ".join(cells))
    print(
        "== the same Euler scheme at sigma_r = 0 (pure Heston) vs Heston's closed form, bp of iv (s.e.)"
    )
    c = copy.deepcopy(CASES[0])
    c.sigma_r, c.rho_sr, c.rho_vr = 1e-12, 0.0, 0.0
    ex = cos_call_prices(lambda u: heston_phi(u, c), c, N=512)
    ivx = [implied_vol(ex[k], c.F, c.strikes[k], c.T, c.P) for k in range(3)]
    for spy, rows in load(f"{here}/results/mc_0_*_0.0.txt").items():
        cells = []
        for k, (K, p, se, iv) in enumerate(rows):
            vega = black_vega(c.F, K, c.T, iv, c.P)
            cells.append(f"{1e4 * (iv - ivx[k]):+7.2f} ({1e4 * se / vega:5.2f})")
        print(f"   dt 1/{spy:<4d}: " + "  ".join(cells))


if __name__ == "__main__":
    main()

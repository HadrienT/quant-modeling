"""Issue #917's acceptance: gamma of the at-the-money call against the size of the spot bump.

Gamma = (delta(S (1 + h)) - delta(S (1 - h))) / (2 h S), deltas of the local-vol PDE, local vol fixed
in absolute strike. Accepted: gamma at h = 0.25 % within 10 % of gamma at h = 4 %. CPU only.
The Dupire grid of "AH lam_x=0.5" starts at 0.004 year here (surf478.T_dense), which hides part of the
spike issue #479 measured on its own, finer grid; the direct surfaces do not depend on it.
Environment: TICKERS, DAY, MATURITY (years), STEPS, and NX=1281 for the first expiry."""

import math
import os
import sys
from datetime import date

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g  # noqa: E402
import greeks_pde_478 as gp  # noqa: E402
import m_ah_direct as d  # noqa: E402
import oos478 as o  # noqa: E402
import surf478 as h  # noqa: E402

BUMPS = (0.0025, 0.005, 0.01, 0.02, 0.04, 0.08)
LAMS = [float(x) for x in os.environ.get("LAMS", "0.5,0.1,0").split(",")]
OFFSETS = (-6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6)  # % of the spot
MATURITY = float(os.environ.get("MATURITY", "0.5"))


def main():
    print("gamma x spot, by bump: " + " ".join(f"{100 * b:g}%" for b in BUMPS))
    for ticker in os.environ.get("TICKERS", "SPY,TSLA,NVDA").split(","):
        g.TICKER = ticker
        g.DAY = date.fromisoformat(os.environ.get("DAY", "2026-12-04"))
        prod = g.market(100, 50)
        D = h.Data()
        for s in D.slices:
            s["train"] = np.ones(len(s["k"]), bool)
        fitted = o.spaced(D.slices, o.GAP)
        surfaces = [
            (
                "prod eSSVI",
                prod,
                (list(prod.K_grid), list(prod.T_grid), list(prod.sigma_loc_flat)),
            ),
            (
                "AH lam_x=0.5",
                D.m,
                h.dupire_grid(D, o.ah_build(D, fitted, True, 0.5, 0.0))[:3],
            ),
        ]
        for lam in LAMS:
            surfaces.append((f"direct lam_x={lam:g}", D.m, d.grid(D, fitted, lam)[:3]))
        S = D.m.spot
        call = dict(is_call=True, strike=S, maturity=MATURITY)
        for name, m, grid in surfaces:
            G = []
            for b in BUMPS:
                up, dn = (gp.price(m, grid, S * (1 + e), call)[1] for e in (b, -b))
                G.append((up - dn) / (2 * b))
            # where the gamma sits: the same at other spots, bump of 0.5 %
            local = []
            for z in OFFSETS:
                x = 1 + z / 100
                up, dn = (
                    gp.price(m, grid, S * (x + e), call)[1] for e in (0.005, -0.005)
                )
                local.append((up - dn) / 0.01)
            K, T, flat = grid
            lv = np.array(flat).reshape(len(K), len(T))
            j = int(np.argmin(abs(np.array(T) - 3 / 365)))
            near = [np.interp(S * z, K, lv[:, j]) for z in (0.985, 1.0, 1.015)]
            print(
                f"{ticker:5s} {name:18s} "
                + " ".join(f"{x:7.3f}" for x in G)
                + f"  0.25%/4% {G[0] / G[4]:5.2f}  local vol at 3 days, 98.5/100/101.5 %: "
                + "/".join(f"{x:.3f}" for x in near)
                + f"\n{'':24s} gamma x spot with the spot at -6 % to +6 %: "
                + " ".join(f"{x:.2f}" for x in local)
                + f"\n{'':24s} local vol there at 3 days: "
                + " ".join(
                    f"{np.interp(S * (1 + z / 100), K, lv[:, j]):.3f}" for z in OFFSETS
                ),
                flush=True,
            )


if __name__ == "__main__":
    main()

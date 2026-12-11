"""Issue #479, CPU part: are greeks smooth under a rougher local vol?

The backward local-vol PDE (price_pde_local_vol) prices products across a scan of spots, with the
local-vol grid held fixed in absolute strike (sticky strike) and the forward curve scaled with the
spot. Surfaces: the production eSSVI grid, and Andreasen-Huge (piecewise linear, 25 %-spaced
expiries, all quotes) with and without the time change, through the harness's Dupire grid.

Per greek profile along the spot:
  wiggle = total variation / (max - min): 1 for a monotone profile, 2 for one hump (gamma),
           more when it oscillates;
  for gamma, also the rms gap between the PDE's gamma and the finite difference of its delta.
"""

import math
import os
import sys
from datetime import date

import numpy as np

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g  # noqa: E402
import oos478 as o  # noqa: E402
import surf478 as h  # noqa: E402

qm = g.qm
STEPS = int(os.environ.get("STEPS", "1000"))
NS = int(os.environ.get("NS", "121"))


def products(S):
    return [
        ("put ATM 1m", dict(is_call=False, strike=S, maturity=1 / 12)),
        ("put ATM 3m", dict(is_call=False, strike=S, maturity=0.25)),
        ("put 90% 3m", dict(is_call=False, strike=0.9 * S, maturity=0.25)),
        ("call ATM 1y", dict(is_call=True, strike=S, maturity=1.0)),
        (
            "DO call 85% 6m",
            dict(is_call=True, strike=S, maturity=0.5, lower_barrier=0.85 * S),
        ),
        (
            "Amer put ATM 3m",
            dict(is_call=False, strike=S, maturity=0.25, exercise="american"),
        ),
    ]


def price(m, grid, S, prod):
    K_grid, T_grid, flat = grid
    i = qm.PdeLocalVolInput()
    i.spot, i.rate, i.dividend = S, m.rate, m.dividend
    kw = m.curve_kwargs()
    scale = S / m.spot
    i.forward_times = kw["forward_times"]
    i.forwards = [f * scale for f in kw["forwards"]]
    i.forward_dfs = kw["forward_dfs"]
    i.K_grid, i.T_grid, i.sigma_loc_flat = K_grid, T_grid, flat
    i.space_steps = i.time_steps = STEPS
    for k, v in prod.items():
        setattr(i, k, v)
    r = qm.price_pde_local_vol(i)
    gk = r["greeks"]
    return r["npv"], gk["delta"], gk["gamma"], gk["vega"], gk["theta"]


def wiggle(y):
    y = np.asarray([np.nan if v is None else v for v in y], float)
    if np.isnan(y).any():
        return float("nan")
    rng = y.max() - y.min()
    return float(np.sum(np.abs(np.diff(y))) / rng) if rng > 0 else float("nan")


def surfaces(ticker, day):
    g.TICKER, g.DAY = ticker, date.fromisoformat(day)
    m = g.market(100, 50)  # the production grid as it is
    out = [("prod eSSVI", m, (list(m.K_grid), list(m.T_grid), list(m.sigma_loc_flat)))]
    D = h.Data()
    for s in D.slices:
        s["train"] = np.ones(len(s["k"]), bool)
    fitted = o.spaced(D.slices, o.GAP)
    variants = (("AH linear", 0.0, 0.0, False), ("AH lin+time change", 0.0, 0.0, True))
    if os.environ.get("VARIANTS") == "short-end":
        variants = (
            ("AH linear", 0.0, 0.0, False),
            ("AH lam_x=1", 1.0, 0.0, False),
            ("AH from 0.05 y", 0.0, 0.05, False),
            ("AH 0.05 y + lam_x=1", 1.0, 0.05, False),
        )
    for name, lam_x, min_ttm, tc in variants:
        use = [s for s in fitted if s["T"] >= min_ttm] if min_ttm > 0 else fitted
        c = o.ah_build(D, use, True, lam_x, 0.0, tc)
        K, T, flat, _ = h.dupire_grid(D, c)
        out.append((name, D.m, (K, T, flat)))
    return out


def main():
    ticker = os.environ.get("TICKER", "SPY")
    day = os.environ.get("DAY", "2026-12-04")
    surf = surfaces(ticker, day)
    S0 = surf[0][1].spot
    spots = S0 * np.linspace(0.85, 1.15, NS)
    print(
        f"{ticker} {day} spot {S0:.2f}: {NS} spots in +-15 %, PDE {STEPS}x{STEPS}, sticky strike"
    )
    print(
        "wiggle = TV/(max-min) along the spot (1 monotone, 2 one hump); "
        "gamma gap = rms |gamma - d delta/dS| / max|gamma|"
    )
    print(
        f"{'product':16s} {'surface':19s} {'delta':>6s} {'gamma':>6s} {'vega':>6s} {'theta':>6s} {'gamma gap':>9s}"
        f" {'price':>9s}"
    )
    only = os.environ.get("PRODUCTS")
    for pname, _ in products(S0):
        if only and pname not in only.split(","):
            continue
        for sname, m, grid in surf:
            rows = np.array(
                [price(m, grid, S, dict(products(S0))[pname]) for S in spots],
                dtype=float,
            )
            npv, de, ga, ve, th = rows.T
            fd = np.gradient(de, spots)
            gap = math.sqrt(np.mean((ga - fd) ** 2)) / np.max(np.abs(ga))
            mid = NS // 2
            print(
                f"{pname:16s} {sname:19s} {wiggle(de):6.2f} {wiggle(ga):6.2f} {wiggle(ve):6.2f} "
                f"{wiggle(th):6.2f} {gap:9.4f} {npv[mid]:9.3f}",
                flush=True,
            )
            np.save(
                os.path.join(
                    os.environ.get("OUT", "/tmp"),
                    f"greeks_{ticker}_{pname.replace(' ', '_')}_"
                    f"{sname.replace(' ', '_').replace('+', '')}.npy",
                ),
                np.vstack([spots, rows.T]),
            )


if __name__ == "__main__":
    main()

"""Issue #479: the surfaces under test, as markets the API's own pricing code reads.

Each candidate replaces only the Dupire grid of the production LocalVolMarket (spot, forward
curve, quotes and Heston targets are the same), and `use()` hands it to the API in place of the
database read. A product is then priced, conditioned, smoothed and differentiated exactly as the
Pricing page does it, on another local vol.

Surfaces (Andreasen-Huge: piecewise linear, expiries spaced by 25 %, every quote fitted):
  essvi       production: eSSVI, its own 100 x 50 grid
  essvi_h     the same eSSVI surface through this harness's Dupire grid: the harness's own effect
  ah          Andreasen-Huge as published
  ah_x05      its levels smoothed in strike, lam_x = 0.5 (best out of sample in #479)
  ah_x05_tc   and the time change driven by a smoothed at-the-money variance
  direct_05, direct_03, direct_02, direct_01
              issue #917: each interval solved to convergence, the fitted levels being the local vol,
              lam_x = 0.5 to 0.1; asked for by name, they need NX=1281
"""

import copy
import os
import pickle
import sys
from datetime import date

import numpy as np
from scipy.interpolate import PchipInterpolator
from scipy.optimize import least_squares

os.environ.setdefault("NX", "641")
os.environ.setdefault("NT_DENSE", "120")
os.environ.setdefault("JWT_SECRET", "study-only")
os.environ.setdefault("QM_GPU_MEMORY_FRACTION", "0.25")
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "..", "478-vol-surface")]
import dupire_grid_478 as g  # noqa: E402
import m_ah_direct  # noqa: E402
import m_ah_tc  # noqa: E402
import oos478 as o  # noqa: E402
import surf478 as h  # noqa: E402
from m_ah import INTR, step  # noqa: E402

qm, ms = g.qm, g.ms
CACHE = os.environ.get("CACHE479", "/tmp")
NAMES = ("essvi", "essvi_h", "ah", "ah_x05", "ah_x05_tc")
DIRECT = {"direct_05": 0.5, "direct_03": 0.3, "direct_02": 0.2, "direct_01": 0.1}
ATM_BP = 10.0  # the at-the-money error the smoothed term structure may cost, bp of vol


def smooth_atm(Ts, W, lam):
    """At-the-money total variances W(Ts) smoothed: ln forward variance penalised on its slope in
    ln T, against each expiry's vol in units of ATM_BP."""
    Ts, W = np.asarray(Ts), np.asarray(W)
    dt = np.diff(np.concatenate([[0.0], Ts]))
    s = np.sqrt(W / Ts)
    f0 = np.log(np.maximum(np.diff(np.concatenate([[0.0], W])), 1e-4 * dt) / dt)
    u = np.diff(np.log(np.maximum(Ts - 0.5 * dt, 1e-4)))

    def res(f):
        w = np.cumsum(np.exp(f) * dt)
        return np.concatenate(
            [
                (np.sqrt(w / Ts) - s) * 1e4 / ATM_BP,
                np.sqrt(lam) * np.diff(f) / np.sqrt(u),
            ]
        )

    return np.cumsum(np.exp(least_squares(res, f0).x) * dt)


def ah_smooth_tc(D, fitted, lam_x, lam):
    """The quotes of each fitted slice shifted (one vol factor per slice) onto the smoothed
    at-the-money term structure, fitted by AH, then the paper's time change through a monotone
    cubic of those variances."""
    Ts = [s["T"] for s in fitted]
    W = [float(np.interp(0.0, s["k"], s["iv"])) ** 2 * s["T"] for s in fitted]
    W2 = smooth_atm(Ts, W, lam)
    moved = []
    for s, a, b in zip(fitted, W, W2):
        q = dict(s)
        q["iv"] = s["iv"] * np.sqrt(b / a)
        moved.append(q)
    shift = [1e4 * (np.sqrt(b / t) - np.sqrt(a / t)) for a, b, t in zip(W, W2, Ts)]
    return o.ah_build(D, moved, True, lam_x, 0.0, True), shift


def prices_of(name, D, fitted):
    if name == "essvi_h":
        return h.essvi_prod(D), None
    if name == "ah":
        return o.ah_build(D, fitted, True, 0.0, 0.0), None
    if name == "ah_x05":
        return o.ah_build(D, fitted, True, 0.5, 0.0), None
    if name == "ah_x05_tc":
        return ah_smooth_tc(D, fitted, 0.5, 1.0)
    raise KeyError(name)


def trimmed(have):
    """The harness's first column (T = 0.004, a day and a half) dropped: the Dupire quotient is
    unusable there (0.247 at the money against 0.174 one column later on the same eSSVI surface),
    and gamma at the spot reads the local vol at T = 0. The engines extend the next column flat.
    """
    for n in NAMES[1:]:
        m = have.get(n, {}).get("market")
        if m is not None and m.T_grid[0] < 0.0045:
            nt = len(m.T_grid)
            m.sigma_loc_flat = [v for i, v in enumerate(m.sigma_loc_flat) if i % nt]
            m.T_grid = list(m.T_grid)[1:]
    return have


def build(ticker, day, names=NAMES):
    path = os.path.join(CACHE, f"surf479_{ticker}_{day}.pkl")
    have = pickle.load(open(path, "rb")) if os.path.exists(path) else {}
    if all(n in have for n in names):
        return trimmed(have)
    g.TICKER, g.DAY = ticker, date.fromisoformat(day)
    have.setdefault("essvi", dict(market=g.market(100, 50)))
    D = h.Data()
    for s in D.slices:
        s["train"] = np.ones(len(s["k"]), bool)
    fitted = o.spaced(D.slices, o.GAP)
    for n in names:
        if n in have:
            continue
        if n in DIRECT:
            shift = None
            K, T, flat, st = m_ah_direct.grid(D, fitted, DIRECT[n], n_strikes=261)
        else:
            c, shift = prices_of(n, D, fitted)
            K, T, flat, st = h.dupire_grid(D, c)
        # every second strike of the harness's 261: 2 % spacing, production's is 1.2 %/col of k
        m = copy.copy(have["essvi"]["market"])
        m.K_grid, m.T_grid, m.sigma_loc_flat = K, T, flat
        have[n] = dict(market=m, bad=st["bad"], rough=st["rough"], atm_shift=shift)
    have["slices"] = D.slices
    have["fitted_T"] = [s["T"] for s in fitted]
    pickle.dump(have, open(path, "wb"))
    return trimmed(have)


def use(market):
    """The API prices on this market from now on, whatever ticker, date or horizon it asks."""

    def fake(ticker, rate, valuation_date, horizon=None):
        return market

    ms.local_vol_market = fake
    ms.snapshot_date = lambda ticker, valuation_date: market.valuation_date


if __name__ == "__main__":
    for tk in os.environ.get("TICKERS", "SPY").split(","):
        for d in os.environ.get("DAYS", "2026-12-04").split(","):
            b = build(tk, d)
            for n in NAMES:
                e = b[n]
                m = e["market"]
                print(
                    tk,
                    d,
                    n,
                    f"grid {len(m.K_grid)}x{len(m.T_grid)}",
                    "bad",
                    e.get("bad"),
                    "TV%",
                    {k: round(v) for k, v in (e.get("rough") or {}).items()},
                    "atm shift bp",
                    [round(x, 1) for x in e["atm_shift"]] if e.get("atm_shift") else "",
                    flush=True,
                )

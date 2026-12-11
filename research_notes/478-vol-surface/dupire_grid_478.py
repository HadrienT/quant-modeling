"""Issue #478 step 1: is the short-end gap the grid's sampling, or the surface?

SPY on a stored date, production settings (chain_iv, eSSVI). The Dupire grid is
rebuilt at several sizes from the same eSSVI surface (the local vol is analytic,
so a denser grid converges to the exact local vol), each priced by one forward
PDE solve, implied vols compared to the eSSVI slices:
  - pillars (in_surface): the surface itself at their maturity;
  - other feasible slices: their own fit, which the surface only interpolates.
"""

import math
import os
import sys
from datetime import date

sys.path.insert(0, os.path.join(os.getcwd(), "api"))
os.environ.setdefault("QM_OPTION_DATA", "chain_iv")
os.environ.setdefault("QM_VOL_SURFACE", "essvi")

import quantmodeling as qm  # noqa: E402
from app import market_snapshot as ms  # noqa: E402

TICKER = os.environ.get("TICKER", "SPY")
DAY = date.fromisoformat(os.environ.get("DAY", "2026-12-04"))
PDE = int(os.environ.get("PDE", "1600"))
SIZES = [
    tuple(int(x) for x in p.split("x"))
    for p in os.environ.get("SIZES", "100x50,200x100,400x200,800x400").split(",")
]
K_POINTS = [-0.25, -0.2, -0.15, -0.1, -0.05, -0.025, 0.0, 0.025, 0.05, 0.1]


def svi_w(s, k):
    d = k - s["m"]
    return s["a"] + s["b"] * (s["rho"] * d + math.sqrt(d * d + s["sigma"] ** 2))


def black_undisc(F, K, T, vol):
    if vol <= 0:
        return max(F - K, 0.0)
    sd = vol * math.sqrt(T)
    d1 = (math.log(F / K) + 0.5 * sd * sd) / sd
    n = lambda x: 0.5 * math.erfc(-x / math.sqrt(2))
    return F * n(d1) - K * n(d1 - sd)


def implied(F, K, T, price):
    # out of the money side for accuracy: put by parity when K < F
    lo, hi = 1e-4, 5.0
    target = price
    for _ in range(200):
        mid = 0.5 * (lo + hi)
        if black_undisc(F, K, T, mid) > target:
            hi = mid
        else:
            lo = mid
    return 0.5 * (lo + hi)


def market(n_strikes, n_maturities):
    ms.N_STRIKES, ms.N_MATURITIES = n_strikes, n_maturities
    ms._surfaces = ms.KeyedCache(32)
    return ms._local_vol_market(TICKER, None, DAY, None)


def measure(m, slices):
    mats = [s["ttm"] for s in slices]
    kw = m.curve_kwargs()
    # strikes per maturity differ (k at each forward): one solve, strikes = union
    F_of = {}
    probe = qm.pde_local_vol_calls(
        m.spot,
        m.rate,
        m.dividend,
        m.K_grid,
        m.T_grid,
        m.sigma_loc_flat,
        mats,
        [m.spot],
        space_steps=PDE,
        time_steps=PDE,
        **kw,
    )
    for T, F in zip(probe["maturities"], probe["forwards"]):
        F_of[round(T, 12)] = F
    out = []
    for s in slices:
        T = s["ttm"]
        F = F_of[round(T, 12)]
        ks = [k for k in K_POINTS if s["k_lo"] - 1e-12 <= k <= s["k_hi"] + 1e-12]
        strikes = [F * math.exp(k) for k in ks]
        res = qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            [T],
            strikes,
            space_steps=PDE,
            time_steps=PDE,
            **kw,
        )
        errs = []
        for k, K, c in zip(ks, strikes, res["calls"][0]):
            target = math.sqrt(svi_w(s, k) / T)
            errs.append((k, 1e4 * (implied(F, K, T, c) - target)))
        out.append((T, s["in_surface"], errs))
    return out


def main():
    base = market(*SIZES[0])
    feasible = [s for s in base.svi_slices if s.get("converged") and s["ttm"] <= 2.05]
    print(
        f"{TICKER} {base.valuation_date} surface={base.surface_model} spot={base.spot:.2f} "
        f"pillars={sum(s['in_surface'] for s in feasible)} feasible={len(feasible)} "
        f"first grid T={base.T_grid[0]:.4f} k=[{base.k_min:.3f},{base.k_max:.3f}] PDE={PDE}"
    )
    print(
        "slices: "
        + " ".join(
            f"{s['ttm']:.3f}{'*' if s['in_surface'] else ''}[{s['k_lo']:.2f},{s['k_hi']:.2f}]"
            for s in feasible
        )
    )
    for size in SIZES:
        m = base if size == SIZES[0] else market(*size)
        rows = measure(m, feasible)
        print(
            f"\n=== grid {size[0]} strikes x {size[1]} maturities (T_grid[0]={m.T_grid[0]:.4f})"
        )
        for flag, label in ((True, "pillar"), (False, "other")):
            allv = []
            for T, pil, errs in rows:
                if pil != flag:
                    continue
                v = [e for _, e in errs]
                allv += v
                if T < 0.5 or flag:
                    print(
                        f"  {label:6s} T={T:.4f}  "
                        + " ".join(f"{k:+.3f}:{e:+6.1f}" for k, e in errs)
                    )
            if allv:
                rms = math.sqrt(sum(e * e for e in allv) / len(allv))
                print(
                    f"  {label}: rms {rms:.1f} bp, worst {max(allv, key=abs):+.1f} bp, n={len(allv)}"
                )


if __name__ == "__main__":
    main()

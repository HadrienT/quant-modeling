"""Issue #478: the surface (priced through a dense local-vol grid, which reprices
it to ~2 bp) and each slice's own fit, against the market's quotes."""

import math
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g  # noqa: E402

qm = g.qm


def main():
    size = tuple(int(x) for x in os.environ.get("DENSE", "800x400").split("x"))
    m = g.market(*size)
    kw = m.curve_kwargs()
    rows = []
    for s in m.svi_slices:
        if not s.get("converged") or s["ttm"] > 0.5 or not s["quotes"]:
            continue
        T = s["ttm"]
        qs = [q for q in s["quotes"] if s["k_lo"] - 1e-12 <= q[0] <= s["k_hi"] + 1e-12]
        probe = qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            [T],
            [m.spot],
            space_steps=g.PDE,
            time_steps=g.PDE,
            **kw,
        )
        F = probe["forwards"][0]
        strikes = [F * math.exp(q[0]) for q in qs]
        res = qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            [T],
            strikes,
            space_steps=g.PDE,
            time_steps=g.PDE,
            **kw,
        )
        surf, fit, wings = [], [], []
        for (k, iv, w), K, c in zip(qs, strikes, res["calls"][0]):
            e_s = 1e4 * (g.implied(F, K, T, c) - iv)
            e_f = 1e4 * (math.sqrt(g.svi_w(s, k) / T) - iv)
            surf.append(e_s)
            fit.append(e_f)
            if k <= -0.15:
                wings.append(e_s)
        rms = lambda v: math.sqrt(sum(x * x for x in v) / len(v)) if v else float("nan")
        mean = lambda v: sum(v) / len(v) if v else float("nan")
        rows.append(
            (T, s["in_surface"], len(qs), rms(fit), rms(surf), mean(surf), mean(wings))
        )
    print(
        f"dense grid {size}: surface vs market quotes (bp of implied vol), slices up to 0.5 y"
    )
    print(
        "   T      pillar  n   fit rms  surface rms  surface mean  surface mean k<=-0.15"
    )
    for T, p, n, fr, sr, sm, wm in rows:
        print(
            f"  {T:.4f}  {'*' if p else ' '}   {n:4d}  {fr:7.1f}  {sr:10.1f}  {sm:+11.1f}  {wm:+11.1f}"
        )


if __name__ == "__main__":
    main()

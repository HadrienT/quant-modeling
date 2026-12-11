"""Issue #478: eSSVI pillar spacing (surface_min_relative_gap) on SPY, CPU only.
For each gap: number of pillars; the local vol (one forward PDE per slice) against
the market quotes of every feasible slice; against its own pillars; and how much
the local vol jumps from one time column to the next."""

import functools, math, os, sys, time

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g

qm, ms = g.qm, g.ms
_orig = qm.calibrate_vol_surface
GAPS = [float(x) for x in os.environ.get("GAPS", "0.25,0.15,0.10,0.05").split(",")]
NT = [int(x) for x in os.environ.get("NT", "200,400").split(",")]


def build(gap, nt):
    qm.calibrate_vol_surface = functools.partial(
        _orig, essvi_surface_min_relative_gap=gap
    )
    t = time.perf_counter()
    m = g.market(100, nt)
    return m, time.perf_counter() - t


def vs_market(m, slices):
    kw = m.curve_kwargs()
    buckets = {}
    for s in slices:
        T = s["ttm"]
        qs = [q for q in s["quotes"] if s["k_lo"] - 1e-12 <= q[0] <= s["k_hi"] + 1e-12]
        if not qs:
            continue
        F = qm.pde_local_vol_calls(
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
        )["forwards"][0]
        Ks = [F * math.exp(q[0]) for q in qs]
        c = qm.pde_local_vol_calls(
            m.spot,
            m.rate,
            m.dividend,
            m.K_grid,
            m.T_grid,
            m.sigma_loc_flat,
            [T],
            Ks,
            space_steps=g.PDE,
            time_steps=g.PDE,
            **kw,
        )["calls"][0]
        b = "<0.25" if T < 0.25 else ("0.25-1" if T <= 1.0 else ">1")
        for (k, iv, w), K, p in zip(qs, Ks, c):
            e = 1e4 * (g.implied(F, K, T, p) - iv)
            buckets.setdefault(b, []).append((e, w))
            if k <= -0.15:
                buckets.setdefault(b + " wing", []).append((e, w))
    return {
        b: math.sqrt(sum(w * e * e for e, w in v) / sum(w for _, w in v))
        for b, v in buckets.items()
    }


def roughness(m):
    nK, nT = len(m.K_grid), len(m.T_grid)
    out = {}
    for k in (-0.2, 0.0, 0.1):
        iK = min(range(nK), key=lambda i: abs(math.log(m.K_grid[i] / m.spot) - k))
        col = [m.sigma_loc_flat[iK * nT + j] for j in range(nT)]
        jumps = [
            abs(math.log(col[j + 1] / col[j]))
            for j in range(nT - 1)
            if m.T_grid[j] >= 0.05 and col[j] > 0 and col[j + 1] > 0
        ]
        tv = sum(jumps)
        out[k] = (max(jumps) * 100, tv * 100)
    return out


def main():
    base, _ = build(0.25, NT[0])
    feas = [s for s in base.svi_slices if s.get("converged") and s["ttm"] <= 2.05]
    print(
        f"SPY {base.valuation_date} feasible slices <= 2y: {len(feas)}  PDE {g.PDE}",
        flush=True,
    )
    for nt in NT:
        for gap in GAPS:
            m, secs = build(gap, nt)
            sl = [s for s in m.svi_slices if s.get("converged") and s["ttm"] <= 2.05]
            pil = [s for s in sl if s["in_surface"]]
            own = [e for _, _, errs in g.measure(m, pil) for _, e in errs]
            own_rms = math.sqrt(sum(e * e for e in own) / len(own))
            mk = vs_market(m, sl)
            r = roughness(m)
            print(
                f"\nnT={nt} gap={gap:.2f}: pillars {len(pil)}/{len(sl)}, build {secs:.2f} s, first T col {m.T_grid[0]:.4f}"
            )
            print(
                f"  LV vs own pillars: rms {own_rms:.1f} bp, worst {max(own, key=abs):+.1f}"
            )
            print(
                "  LV vs market (vega-weighted rms bp): "
                + "  ".join(
                    f"{b} {mk[b]:.1f}"
                    for b in (
                        "<0.25",
                        "<0.25 wing",
                        "0.25-1",
                        "0.25-1 wing",
                        ">1",
                        ">1 wing",
                    )
                    if b in mk
                )
            )
            print(
                "  LV column jumps T>=0.05 (max % / total variation %): "
                + "  ".join(f"k={k:+.1f} {a:.1f}/{t:.0f}" for k, (a, t) in r.items()),
                flush=True,
            )


if __name__ == "__main__":
    main()

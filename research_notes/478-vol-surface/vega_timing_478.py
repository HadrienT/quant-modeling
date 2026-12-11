"""Issue #478: cost of 50 -> 200 time columns on the paths that carry one number per grid node."""

import os, sys, time

sys.path.insert(0, os.path.dirname(__file__))
import dupire_grid_478 as g
from datetime import date
from app import market_snapshot, market_vega
from app.schemas import ScriptedProductRequest

for nt in (50, 200):
    m = g.market(100, nt)
    market_snapshot.local_vol_market = lambda *a, **k: m
    req = ScriptedProductRequest(
        product="european-call",
        ticker="SPY",
        valuation_date=g.DAY,
        n_paths=50_000,
        seed=5,
    )
    t = time.perf_counter()
    out = market_vega.market_vega(req)
    tv = time.perf_counter() - t
    script = market_vega.product_templates.render("european-call", {}, m.valuation_date)

    def mc(greeks):
        return g.qm.price_script(
            script,
            m.spot,
            m.rate,
            m.dividend,
            0.0,
            m.valuation_date.isoformat(),
            n_paths=50_000,
            seed=1,
            greeks_method=greeks,
            model="local_vol",
            K_grid=m.K_grid,
            T_grid=m.T_grid,
            sigma_loc_flat=m.sigma_loc_flat,
            steps_per_year=252,
            device="cpu",
            **m.curve_kwargs(),
        )

    t = time.perf_counter()
    mc("none")
    t0 = time.perf_counter() - t
    t = time.perf_counter()
    r = mc("aad")
    ta = time.perf_counter() - t
    print(
        f"nT={nt}: market vega (8 batches, CPU) {tv:.2f} s, {len(out.quotes)} quotes | MC LV 50k no greeks {t0:.2f} s"
        f" | MC LV 50k AAD {ta:.2f} s ({len(r['risks'])} risks)",
        flush=True,
    )

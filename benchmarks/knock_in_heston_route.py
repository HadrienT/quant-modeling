"""#380 step 1: the knock-ins' Heston route through the API, at equal time.

The down-and-in put and the bonus certificate under Heston, priced by the
Pricing page's route (pricing_service.price_scripted_product) two ways:

  old  the hard script (the price from an unsmoothed run, the greeks from a
       second run smoothed at the product's eps: `# greeks: separate`);
  new  the signed parts (#380): the European part in closed form (COS on
       the curve, its risks by central differences), the knock-out part by
       Monte Carlo with the step conditioned on survival (#369), its greeks
       as _knock_out_library takes them under Heston.

For the price and for each greek the gain is (se_old^2 t_old) / (se_new^2
t_new): the variance per unit of time, above 1 the new route wins; t is the
route's wall time (every run it makes), se^2 the mean of the reported
variances over the seeds (one 16-batch variance alone is +-36 %), t the
fastest seed's.

The market is SPY's of 2026-12-04 frozen in benchmarks/data/
slv_spy_2026-12-04.txt (its forward curve and its Heston fit, Feller ratio
0.18), the request the page's (api/app/page_requests.json: 50,000 paths,
Philox, AAD greeks, maturity 1 year), the steps production's.

    .venv/bin/python benchmarks/knock_in_heston_route.py [device=cpu|gpu] [seeds=8]
"""

from __future__ import annotations

import math
import sys
import time
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "api"), str(ROOT)]

from app import market_snapshot, pricing_service, product_templates  # noqa: E402
from app import stochastic_vol  # noqa: E402
from app.chain_iv import MarketCurve  # noqa: E402
from app.schemas import ScriptedProductRequest  # noqa: E402

FIXTURE = ROOT / "benchmarks/data/slv_spy_2026-12-04.txt"
PRODUCTS = {
    "down-and-in-put": {"strike": 1, "barrier": 0.7},
    "bonus-certificate": {"notional": 1000, "bonus": 1.2, "barrier": 0.7},
}


def read_fixture():
    kv = {}
    for line in FIXTURE.read_text().splitlines():
        if line.startswith("#") or not line.strip():
            continue
        key, *values = line.split()
        if key != "slice":
            kv[key] = values
    num = lambda k: [float(x) for x in kv[k]]  # noqa: E731
    snap = date.fromisoformat(kv["snapshot"][0])
    m = market_snapshot.LocalVolMarket(
        ticker=kv["ticker"][0],
        valuation_date=snap,
        spot=num("spot")[0],
        dividend=num("dividend")[0],
        K_grid=num("K_grid"),
        T_grid=num("T_grid"),
        sigma_loc_flat=num("sigma_loc"),
        svi_slices=[],
        rate=num("rate")[0],
    )
    m.curve = MarketCurve(
        tuple(num("curve_times")),
        tuple(num("curve_forwards")),
        tuple(num("curve_dfs")),
        (),
    )
    v0, kappa, theta, xi, rho = num("heston")
    sv = stochastic_vol.StochasticVol(
        ticker=m.ticker,
        snapshot=snap,
        heston=dict(v0=v0, kappa=kappa, theta=theta, xi=xi, rho=rho),
        iv_rmse=0.0046,
        iv_worst=0.0,
        n_quotes=0,
        n_maturities=0,
        feller=2 * kappa * theta > xi * xi,
        leverage_flat=(),
        leverage_K_grid=(),
        leverage_T_grid=(),
        leverage_min=1.0,
        leverage_max=1.0,
        leverage_clamped_share=0.0,
        leverage_clamped_mass=0.0,
        leverage_method="pde",
        leverage_steps_per_year=0,
        seconds=0.0,
    )
    return m, sv


def main() -> None:
    args = dict(a.split("=", 1) for a in sys.argv[1:])
    device, seeds = args.get("device", "cpu"), int(args.get("seeds", 8))
    market, sv = read_fixture()
    market_snapshot.local_vol_market = lambda *a, **k: market
    stochastic_vol.calibrate = lambda m: sv

    def route(product, new, seed):
        t = product_templates.get(product)
        saved = t.parts_models
        if not new:  # the hard script: the parts under no model
            object.__setattr__(t, "parts_models", ("none",))
        try:
            req = ScriptedProductRequest(
                product=product,
                terms=PRODUCTS[product],
                maturity=1,
                model="heston",
                ticker=market.ticker,
                rate=market.rate,
                valuation_date=market.valuation_date,
                n_paths=50000,
                seed=seed,
                greeks_method="aad",
                device=device,
                rng="philox",
            )
            t0 = time.perf_counter()
            r = pricing_service.price_scripted_product(req)
            return r, time.perf_counter() - t0
        finally:
            object.__setattr__(t, "parts_models", saved)

    print(
        f"SPY 2026-12-04 (Heston fit {sv.heston}), 50,000 paths, Philox, "
        f"{device}, {seeds} seeds\n"
    )
    print(
        f"{'product':18} {'route':5} | {'price':>11} {'se':>9} | {'delta':>10} {'se':>9} "
        f"| {'time s':>7} | gain price / delta"
    )
    for product in PRODUCTS:
        out = {}
        for new in (False, True):
            route(product, new, 100)  # warm: the GPU kernel's compile
            var = {"npv": 0.0, "delta": 0.0}
            val = {"npv": 0.0, "delta": 0.0}
            best = math.inf
            for s in range(1, seeds + 1):
                r, dt = route(product, new, s)
                best = min(best, dt)
                val["npv"] += r.npv / seeds
                var["npv"] += r.mc_std_error**2 / seeds
                val["delta"] += r.greeks.delta / seeds
                var["delta"] += r.greeks.delta_std_error**2 / seeds
            out[new] = (val, var, best, r)
            print(
                f"{product:18} {'new' if new else 'old':5} | {val['npv']:11.5f} "
                f"{math.sqrt(var['npv']):9.5f} | {val['delta']:10.5f} "
                f"{math.sqrt(var['delta']):9.5f} | {best:7.3f} |"
            )
        (_, vo, to, _), (_, vn, tn, rn) = out[False], out[True]
        gains = [vo[k] * to / (vn[k] * tn) for k in ("npv", "delta")]
        print(f"{'':18} {'gain':5} | price {gains[0]:.2f}, delta {gains[1]:.2f}")
        print(f"{'':18} new diagnostics: {rn.diagnostics[:300]}")
        print(f"{'':18} new risks: {[e.label for e in rn.risks or []][:12]}\n")


if __name__ == "__main__":
    main()

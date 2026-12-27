"""Issue #908: a request with greeks under SLV, the bumped prices behind its
variance risks by Euler (before) and by QE (after). SPY's frozen market of
2026-12-04, the library's default terms, the page's 50,000 paths.

    QM_SV_DEVICE=gpu python benchmarks/slv_bump_scheme.py [repeats=5] [seeds=6]

Per product: the median time of a request, kernels compiled, then the mean and
the deviation between seeds of the risks to v0, kappa, theta, xi and rho.
"""

import os
import statistics
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "api"), str(ROOT / "api" / "tests")]
os.environ.setdefault("JWT_SECRET", "benchmark-only")
os.environ["QM_OPTION_DATA"], os.environ["QM_VOL_SURFACE"] = "chain_iv", "essvi"

from app import market_snapshot  # noqa: E402
from app import pricing_service as ps  # noqa: E402
from app import stochastic_vol  # noqa: E402
from app.schemas import ScriptedProductRequest  # noqa: E402
from test_heston_greeks_step import TODAY, frozen_spy  # noqa: E402

PRODUCTS = ("cliquet", "athena-autocall", "one-touch", "phoenix-autocall")
RISKS = ("spot", "v0", "kappa", "theta", "xi", "rho")


def main(repeats: int = 5, seeds: int = 6) -> None:
    market = frozen_spy()
    market_snapshot.local_vol_market = lambda *a, **k: market
    market_snapshot.snapshot_date = lambda *a, **k: TODAY
    # in memory: nothing is written to the site's calibration store
    fit = stochastic_vol._calibrate(market)
    stochastic_vol.calibrate = lambda m: fit
    after = ps._risk_run_steps

    def before(req, model, steps):
        return {} if model == "slv" else after(req, model, steps)

    def price(product, seed):
        return ps.price_scripted_product(
            ScriptedProductRequest(
                product=product,
                ticker="SPY",
                model="slv",
                valuation_date=TODAY,
                greeks_method="aad",
                seed=seed,
                device=os.environ.get("QM_SV_DEVICE", "cpu"),
            )
        )

    for product in PRODUCTS:
        for name, steps in (("euler", before), ("qe", after)):
            ps._risk_run_steps = steps
            r = price(product, 1)
            times = []
            for _ in range(repeats):
                t = time.perf_counter()
                price(product, 1)
                times.append(time.perf_counter() - t)
            runs = [
                {x.label: x.value for x in price(product, s).risks}
                for s in range(1, seeds + 1)
            ]
            cells = "  ".join(
                f"{k} {statistics.mean(v):.5g} ({statistics.stdev(v):.2g})"
                for k in RISKS
                if (v := [x[k] for x in runs if k in x])
            )
            print(
                f"{product:18s} {name:6s} {statistics.median(times):.3f} s on the "
                f"{r.device}  npv {r.npv:.10g}  {cells}",
                flush=True,
            )


if __name__ == "__main__":
    main(*(int(a) for a in sys.argv[1:]))

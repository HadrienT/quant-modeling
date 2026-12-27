"""Issue #479, GPU part 1: exotic prices, time-step bias, SLV and greeks under each surface.

One JSON line per (ticker, day, surface, model, product). Prices: Sobol, PATHS paths, plain engine
with its step bias estimated; greeks: the page's own adjoint route, first and second order, with
their standard errors; `page`: the page's default request (50,000 paths, multilevel under local
vol), for its cost."""

import json
import os
import sys
import time
import traceback

import numpy as np

import surf479 as s
from app import pricing_service as ps, storage, stochastic_vol
from app.schemas import ScriptedProductRequest as Req

storage._INSTANCE = storage.LocalJsonStorage(
    __import__("pathlib").Path(s.CACHE) / "store"
)
PATHS = int(os.environ.get("PATHS", str(1 << 20)))
GPATHS = int(os.environ.get("GPATHS", str(1 << 18)))
DEVICE = os.environ.get("DEVICE", "gpu")
OUT = os.environ.get("OUT", "exotics479.jsonl")

PRODUCTS = [  # (row, slug, terms, maturity)
    ("put 90% 3m", "european-put", dict(strike=0.9), 0.25),
    ("call ATM 3m", "european-call", dict(strike=1.0), 0.25),
    ("put 80% 1y", "european-put", dict(strike=0.8), 1.0),
    ("call ATM 1y", "european-call", dict(strike=1.0), 1.0),
    ("call 110% 1y", "european-call", dict(strike=1.1), 1.0),
    ("digital call ATM 6m", "digital-call", dict(strike=1.0), 0.5),
    ("DI put 100/80 6m", "down-and-in-put", dict(strike=1.0, barrier=0.8), 0.5),
    ("DI put 100/70 1y", "down-and-in-put", dict(strike=1.0, barrier=0.7), 1.0),
    ("UO call 100/110 3m", "up-and-out-call", dict(strike=1.0, barrier=1.1), 0.25),
    ("UO call 100/120 1y", "up-and-out-call", dict(strike=1.0, barrier=1.2), 1.0),
    (
        "double KO 80/120 1y",
        "double-barrier-call",
        dict(strike=1.0, low=0.8, high=1.2),
        1.0,
    ),
    ("one-touch 80% 1y", "one-touch", dict(level=0.8), 1.0),
    ("phoenix 2y", "phoenix-autocall", {}, 2.0),
    ("athena 2y", "athena-autocall", {}, 2.0),
    ("fwd start call 6w->6m", "forward-start-call", {}, 0.5),
    ("fwd start call 3m->1y", "forward-start-call", {}, 1.0),
    ("cliquet 1y (4 x 3m)", "cliquet", {}, 1.0),
    ("floored cliquet 1y (12 x 1m)", "globally-floored-cliquet", {}, 1.0),
]


def run(tk, val, model, slug, terms, mat, **kw):
    req = Req(
        product=slug,
        terms=terms,
        maturity=mat,
        model=model,
        ticker=tk,
        valuation_date=val,
        device=DEVICE,
        rng="philox",
        sampler="sobol",
        seed=7,
        **kw,
    )
    t = time.perf_counter()
    r = ps.price_scripted_product(req)
    return r, time.perf_counter() - t


def main():
    only = os.environ.get("ONLY")
    names = os.environ.get("SURFACES", ",".join(s.NAMES)).split(",")
    out = open(OUT, "a")
    for tk in os.environ.get("TICKERS", "SPY").split(","):
        for day in os.environ.get("DAYS", "2026-12-04").split(","):
            b = s.build(tk, day)
            for name in names:
                m = b[name]["market"]
                s.use(m)
                for model in os.environ.get("MODELS", "local_vol,slv").split(","):
                    base = dict(
                        ticker=tk, day=day, surface=name, model=model, spot=m.spot
                    )
                    if model == "slv":
                        t = time.perf_counter()
                        sv = stochastic_vol.calibrate(m)
                        out.write(
                            json.dumps(
                                dict(
                                    base,
                                    row="_calibration",
                                    heston=sv.heston,
                                    lmin=sv.leverage_min,
                                    lmax=sv.leverage_max,
                                    clamped_share=sv.leverage_clamped_share,
                                    clamped_mass=sv.leverage_clamped_mass,
                                    seconds=time.perf_counter() - t,
                                    stored_seconds=sv.seconds,
                                )
                            )
                            + "\n"
                        )
                    for row, slug, terms, mat in PRODUCTS:
                        if only and row not in only.split(","):
                            continue
                        d = dict(base, row=row)
                        try:
                            r, sec = run(
                                tk,
                                m.valuation_date,
                                model,
                                slug,
                                terms,
                                mat,
                                n_paths=PATHS,
                                mlmc="off",
                                greeks_method="none",
                            )
                            d.update(
                                npv=r.npv,
                                se=r.mc_std_error,
                                bias=r.discretisation_bias,
                                bias_se=r.discretisation_bias_std_error,
                                device=r.device,
                                sec=sec,
                            )
                            a, sec = run(
                                tk,
                                m.valuation_date,
                                model,
                                slug,
                                terms,
                                mat,
                                n_paths=GPATHS,
                                mlmc="off",
                                greeks_method="aad",
                                second_order=True,
                            )
                            k = a.greeks
                            d.update(
                                aad_sec=sec,
                                aad_device=a.device,
                                second=a.second_order_method,
                                **{
                                    x: getattr(k, x)
                                    for x in (
                                        "delta",
                                        "gamma",
                                        "vega",
                                        "vanna",
                                        "volga",
                                        "theta",
                                        "delta_std_error",
                                        "gamma_std_error",
                                        "vega_std_error",
                                        "vanna_std_error",
                                        "volga_std_error",
                                    )
                                },
                            )
                            if model == "local_vol":
                                lv = [x for x in a.risks if x.label.startswith("lvol[")]
                                v = np.array([x.value for x in lv])
                                e = np.array([x.std_error for x in lv])
                                # vega: a parallel move of the local vol; node noise: the nodes' own
                                # errors against the size of their risks
                                d.update(
                                    vega=float(v.sum()),
                                    nodes=len(v),
                                    node_noise=float(
                                        np.sqrt((e**2).sum() / (v**2).sum())
                                    ),
                                )
                                if not os.environ.get("NOPAGE"):
                                    p, sec = run(
                                        tk,
                                        m.valuation_date,
                                        model,
                                        slug,
                                        terms,
                                        mat,
                                        n_paths=50000,
                                        greeks_method="none",
                                    )
                                    d.update(
                                        page_npv=p.npv,
                                        page_se=p.mc_std_error,
                                        page_sec=sec,
                                        page_diag=p.diagnostics,
                                    )
                        except Exception as e:  # reported, never dropped
                            d["error"] = f"{type(e).__name__}: {str(e)[:300]}"
                            traceback.print_exc(limit=3, file=sys.stderr)
                        out.write(json.dumps(d) + "\n")
                        out.flush()
    out.close()


if __name__ == "__main__":
    main()

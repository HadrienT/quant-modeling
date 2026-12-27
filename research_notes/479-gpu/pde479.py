"""Issue #479: the Monte Carlo's first and second order against the 1D PDE on the same local vol,
and the first order against a bump of the spot on common random numbers."""

import json
import os

import exotics479 as e
import explain479 as x
import surf479 as s

ROWS = (
    "put 90% 3m",
    "call ATM 1y",
    "UO call 100/110 3m",
    "UO call 100/120 1y",
    "double KO 80/120 1y",
    "DI put 100/70 1y",
)
out = open(os.environ.get("OUT", "pde479.jsonl"), "a")
tk, day = os.environ.get("TICKER", "SPY"), os.environ.get("DAY", "2026-12-04")
b = s.build(tk, day)
for name in s.NAMES:
    m = b[name]["market"]
    s.use(m)
    for row, slug, terms, mat in e.PRODUCTS:
        if row not in ROWS:
            continue
        d = dict(ticker=tk, day=day, surface=name, row=row)
        try:
            p, sec = e.run(
                tk, m.valuation_date, "local_vol", slug, terms, mat, engine="pde"
            )
            d.update(npv=p.npv, delta=p.greeks.delta, gamma=p.greeks.gamma, sec=sec)
        except Exception as ex:
            d["error"] = str(ex)[:300]
        out.write(json.dumps(d) + "\n")
    w = x.world(m)
    for tr, script in x.trades(round(m.spot)).items():
        r = x.value(script, w, True)
        h = 0.005 * w["spot"]
        up, dn = (x.value(script, w, False, w["spot"] + z) for z in (h, -h))
        k = r["greeks"]
        out.write(
            json.dumps(
                dict(
                    ticker=tk,
                    day=day,
                    surface=name,
                    trade=tr,
                    npv=r["npv"],
                    delta=k["delta"],
                    delta_se=k["delta_std_error"],
                    bump=(up["npv"] - dn["npv"]) / (2 * h),
                    bump_se=(up["mc_std_error"] ** 2 + dn["mc_std_error"] ** 2) ** 0.5
                    / (2 * h),
                    gamma=k["gamma"],
                    gamma_se=k["gamma_std_error"],
                    gamma_bump=(up["npv"] - 2 * r["npv"] + dn["npv"]) / h**2,
                )
            )
            + "\n"
        )
    out.flush()

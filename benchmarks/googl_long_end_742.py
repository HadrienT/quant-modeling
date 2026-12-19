"""#742: the page default (everest / himalaya on AAPL, MSFT, GOOGL, model auto)
priced in-process; the engine call is captured and repriced with one spot bumped
by +-1 % on common random numbers, the levels fixed on the unbumped spots.

Run from the repository root with the data-ingest database reachable:
    QM_OPTION_DATA=chain_iv QM_VOL_SURFACE=essvi python benchmarks/googl_long_end_742.py everest 8
"""

import json, sys, numpy as np

sys.path.insert(0, "api")
from market_settings import production_market

production_market()

from app import pricing_service as ps
from app.schemas import ScriptedProductRequest
import quantmodeling as qm

prod, nbump = sys.argv[1], int(sys.argv[2])
d = json.load(open("api/app/page_requests.json"))


def walk(o):
    if isinstance(o, dict):
        if o.get("product") == prod and o.get("model") == "auto" and "body" in o:
            yield o["body"]
        for v in o.values():
            yield from walk(v)
    elif isinstance(o, list):
        for v in o:
            yield from walk(v)


body = next(walk(d))
cap = {}
orig = qm.price_script


def rec(*a, **k):
    cap["a"], cap["k"] = a, dict(k)
    return orig(*a, **k)


ps.qm.price_script = rec
ps.price_scripted_product(
    ScriptedProductRequest(**dict(body, seed=1, valuation_date="2026-12-16"))
)
a, k = list(cap["a"]), cap["k"]
print("historical_fixings", str(k.get("historical_fixings"))[:300])


def npv(seed, i, f, greeks):
    aa = list(a)
    kk = dict(k)
    aa[10] = seed
    if not greeks:
        aa[12] = "none"
        kk["second_order"] = False
    sp = list(kk["spots"])
    sp[i] *= f
    kk["spots"] = sp
    if i == 0:
        aa[1] = sp[0]
    r = orig(*aa, **kk)
    return r


r0 = npv(1, 2, 1.0, True)
print("result keys", list(r0.keys())[:30] if isinstance(r0, dict) else type(r0))
h = 0.01
for i, tk in enumerate(["AAPL", "MSFT", "GOOGL"]):
    s = k["spots"][i]
    cd = []
    for seed in range(1, nbump + 1):
        up = npv(seed, i, 1 + h, False)
        dn = npv(seed, i, 1 - h, False)
        cd.append((up["npv"] - dn["npv"]) / (2 * h * s))
    cd = np.array(cd)
    print(
        f"{prod} {tk}: CRN central difference h=1% (levels fixed) {cd.mean():.5f} +- {cd.std(ddof=1)/np.sqrt(len(cd)):.5f} ({len(cd)} seeds)"
    )

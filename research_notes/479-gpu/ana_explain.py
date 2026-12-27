import json, collections, numpy as np, os, sys

# usage: ana_explain.py [file.jsonl [ticker]]
PATH = (
    sys.argv[1]
    if len(sys.argv) > 1
    else os.path.join(os.path.dirname(__file__), "out/explain.jsonl")
)
TK = sys.argv[2] if len(sys.argv) > 2 else "SPY"
rows = [json.loads(l) for l in open(PATH)]
print("errors", sum("error" in r for r in rows), len(rows))
g = collections.defaultdict(list)
for r in rows:
    if r.get("ticker") != TK:
        continue
    if "pnl" in r:
        g[(r["trade"], r["surface"])].append(r)
surf = list(dict.fromkeys(r["surface"] for r in rows))
f = lambda x: float(np.sqrt(np.mean(np.square(x))))
print(
    "RMS daily unexplained: par | buckets ; RMS pnl ; sd daily delta change (|dDelta-gamma dS|)/ gamma std err"
)
for t in dict.fromkeys(k[0] for k in g):
    for s in surf:
        R = g[(t, s)]
        if not R:
            continue
        a = lambda k: np.array([r[k] for r in R])
        up = a("pnl") - a("time") - a("spot_pnl") - a("par")
        ub = a("pnl") - a("time") - a("spot_pnl") - a("buckets")
        hedged = a("pnl") - a("time") - a("spot_pnl")
        print(
            f"{t:22s}{s:10s} n={len(R)} pnl {f(a('pnl')):7.3f} hedged {f(hedged):7.3f} unexpl_par {f(up):7.3f} unexpl_bk {f(ub):7.3f} medpar {np.median(abs(up)):6.3f} medbk {np.median(abs(ub)):6.3f} delta {np.mean(a('delta')):7.3f} dd {f(a('ddelta')-a('gamma_dS')):7.4f} npv {np.mean(a('npv')):8.3f} seG {np.mean(a('gamma_std_error')):.1e}"
        )

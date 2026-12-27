import json, sys, collections, numpy as np

R = collections.OrderedDict()
for f in sys.argv[1:]:
    for l in open(f):
        r = json.loads(l)
        R[(r["ticker"], r["day"], r["model"], r["row"], r["surface"])] = r
print("errors", [(k, r["error"][:120]) for k, r in R.items() if "error" in r][:10])
sf = ["essvi", "essvi_h", "ah", "ah_x05", "ah_x05_tc"]
for q in ("npv", "delta", "gamma", "vega"):
    print("##", q, "(se)")
    done = set()
    for t, d, m, row, _ in R:
        k = (t, d, m, row)
        if k in done or row == "_calibration":
            continue
        done.add(k)
        s = f"{t} {d[5:]} {m[:5]} {row:28s}"
        for x in sf:
            r = R.get(k + (x,), {})
            v = r.get(q)
            e = r.get("se" if q == "npv" else q + "_std_error")
            s += (
                f"{v:10.4f}({e:.0e})"
                if v is not None and e is not None
                else (f"{v:10.3f}       " if v is not None else "       -        ")
            )
        print(s)
for k, r in R.items():
    if k[3] == "_calibration":
        print(
            k[0],
            k[1],
            k[4],
            {
                a: (round(v, 4) if isinstance(v, float) else v)
                for a, v in r.items()
                if a in ("lmin", "lmax", "clamped_share", "clamped_mass", "seconds")
            },
        )

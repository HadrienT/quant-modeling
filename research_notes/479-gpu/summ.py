import json, sys, numpy as np, glob, os

R = {}
for f in glob.glob(os.path.dirname(__file__) + "/out/exotics_*.jsonl"):
    for l in open(f):
        r = json.loads(l)
        if "error" not in r:
            R[(r["ticker"], r["day"], r["model"], r["row"], r["surface"])] = r
cases = sorted({k[:2] for k in R})
rows = []
for k in R:
    if k[3] not in rows:
        rows.append(k[3])
for m in ("local_vol", "slv"):
    print(
        "##",
        m,
        "price vs production, % of production price (bp of notional for autocalls); columns ah/ah_x05/ah_x05_tc then harness",
    )
    for row in rows:
        if row == "_calibration":
            continue
        s = row.ljust(30)
        for c in cases:
            a = R.get(c + (m, row, "essvi"))
            if not a:
                s += " | -"
                continue
            v = []
            for x in ("ah", "ah_x05", "ah_x05_tc", "essvi_h"):
                b = R.get(c + (m, row, x))
                if not b:
                    v.append("   -  ")
                    continue
                v.append(
                    "%+6.1f"
                    % (
                        (b["npv"] - a["npv"])
                        / (
                            a["npv"]
                            if "phoenix" not in row and "athena" not in row
                            else 1000 * 1e-4 * 1.0
                        )
                        * (100 if "phoenix" not in row and "athena" not in row else 1)
                    )
                )
            s += " | " + " ".join(v)
        print(s)
print(cases)
print(
    "## noise: gamma std err / |gamma|, vega node noise, page cost: medians over products"
)
for m in ("local_vol", "slv"):
    for c in cases:
        for x in ("essvi", "essvi_h", "ah", "ah_x05", "ah_x05_tc"):
            q = [
                r
                for k, r in R.items()
                if k[:2] == c and k[2] == m and k[4] == x and k[3] != "_calibration"
            ]
            if not q:
                continue
            md = lambda f: float(
                np.nanmedian([f(r) if f(r) is not None else np.nan for r in q])
            )
            cal = R.get(c + (m, "_calibration", x), {})
            print(
                m[:5],
                *c,
                x.ljust(10),
                "n",
                len(q),
                "seGamma/max %.4f"
                % md(
                    lambda r: r["gamma_std_error"]
                    * r["spot"]
                    / 100
                    / (abs(r["delta"]) + 1e-9)
                ),
                "seDelta med %.1e max %.1e"
                % (
                    md(lambda r: r["delta_std_error"]),
                    max(r["delta_std_error"] for r in q),
                ),
                "seGamma med %.1e max %.1e"
                % (
                    md(lambda r: r["gamma_std_error"]),
                    max(r["gamma_std_error"] for r in q),
                ),
                "pageSec %.3f"
                % (md(lambda r: r.get("page_sec")) if m == "local_vol" else 0),
                "node %.3f"
                % (md(lambda r: r.get("node_noise")) if m == "local_vol" else 0),
                "clamp",
                cal.get("clamped_share"),
                "calib",
                cal.get("stored_seconds"),
                cal.get("seconds"),
            )

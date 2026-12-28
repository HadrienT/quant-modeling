"""The tables of the Bermudan file, from results/*.json, and its criteria."""

from __future__ import annotations

import math
from typing import Any, Dict, List

from ..autocall_slv.tables import num, table

Data = Dict[str, Any]
TRADES = ("payer", "receiver")
NAMES = {"payer": "6-year payer", "receiver": "10-year receiver"}
CHECKS = {
    "european": "Europeans",
    "lattice": "Bermudan by PDE",
    "limit_cases": "limit cases",
    "calibration": "calibration",
}


def _planted(d: Data) -> List[Dict]:
    return [m for m in d["planted"]["mistakes"] if m["mistake"]]


def _greek_gap(d: Data, *names: str) -> float:
    g = d["greeks"]
    return 100 * max(
        abs(g[t]["site"][n] / g[t]["own"][n] - 1) for t in TRADES for n in names
    )


def _conventions(d: Data) -> float:
    keys = ("notice_week", "day_count_at_the_money")
    return max(abs(d["conventions"][t][k]) for t in TRADES for k in keys)


def _smile(d: Data) -> float:
    return max(abs(r["gap"]) for r in d["smile"]["rows"] if abs(r["strike"]) <= 100)


def criteria(d: Data) -> List[Dict[str, Any]]:
    h, cal, sc = d["history"], d["calibration"], d["script"]
    recovered = max(cal["max_recovered_sigma_bp"], 1e4 * cal["max_recovered_a"])
    effect = max(
        abs(h[t]["effect_of_worst"][k]) for t in TRADES for k in ("min", "max")
    )
    rows = [
        ("Discount curve gives the swap quotes back", 0.001, d["curve"]["max_par_gap_bp"], " bp of rate", 3),
        ("Europeans: library against the formula rewritten", 0.01, d["european"]["max_gap"], "", 3),
        ("Bermudans up to 10 years: library against finite differences", 0.01, d["lattice"]["max_gap"], "", 4),
        ("Limit cases with a known value", 0.01, d["limit_cases"]["max_gap"], "", 6),
        ("**Bermudans up to 30 years**: the same", 0.01, d["long"]["max_gap"], "", 4),
        ("Far markets and strikes, 6-year payer and 10-year receiver", 0.01, d["stress"]["max_gap"], "", 4),
        ("Calibration: library against another optimiser", 0.1, cal["max_vol_gap_bp"], " bp of vol", 3),
        ("Calibration: known parameters found again", 0.1, recovered, " bp", 3),
        ("Fit to the 11 vols of the test market, worst error", 10.0, cal["worst"], " bp of vol", 1),
        ("**Fit on past days**: share of days with a worst error above 10 bp of vol", 10.0, 100 * (1 - h["days_within_10"] / h["days"]), " %", 0),
        ("**One quote**: move of either trade on past days when the worst one is removed", 2.0, effect, "", 0),
        ("**Strikes 100 bp away**: other models with the same at-the-money vols", 5.0, _smile(d), "", 0),
        ("**Conventions left out**: notice period, day count", 1.0, _conventions(d), "", 1),
        ("The site's other route (simulated script): bias", 1.0, max(abs(sc[t]["bias"]) for t in TRADES), "", 2),
        ("The same: one deviation of one run", 1.0, max(sc[t]["sd_one_run"] for t in TRADES), "", 2),
        ("Rate sensitivity and vega of the site against finite differences", 1.0, _greek_gap(d, "dv01", "vega"), " %", 2),
        ("**Gamma** of the site: the same", 1.0, _greek_gap(d, "gamma"), " %", 1),
        ("**Planted mistakes no test sees**", 0.0, float(sum(not m["seen_by"] for m in _planted(d))), "", 0),
    ]  # fmt: skip
    return [
        {"what": w, "limit": lim, "value": v, "unit": u, "digits": n, "ok": v <= lim}
        for w, lim, v, u, n in rows
    ]


def criteria_table(d: Data) -> str:
    rows = []
    for c in criteria(d):
        name = c["what"] if not c["ok"] else c["what"].replace("**", "")
        value = num(c["value"], c["digits"]) + c["unit"]
        limit = f"{c['limit']:g}{c['unit']}"
        rows.append((name, limit, value, "pass" if c["ok"] else "**fail**"))
    return table(("Criterion", "Limit", "Measured", "Result"), rows)


def criteria_count(d: Data) -> str:
    c = criteria(d)
    return f"{sum(x['ok'] for x in c)} of {len(c)}"


def lattice(d: Data) -> str:
    rows = [
        (
            NAMES[r["trade"]],
            num(r["strike"], 0, True),
            num(r["library"]),
            num(r["pde"]),
            num(r["gap"], 4, True),
        )
        for r in d["lattice"]["rows"]
        if abs(r["strike"]) != 50
    ]
    head = ("Swaption", "Strike less forward, bp", "Library", "Challenger", "Gap")
    return table(head, rows)


def long(d: Data) -> str:
    rows = []
    for r in d["long"]["rows"]:
        side = "payer" if r["side"] > 0 else "receiver"
        values = (num(r["library"], 1), num(r["pde"], 1), num(r["gap"], 4, True))
        rows.append((f"{r['years']}-year {side}", *values))
    return table(("Swaption", "Library", "Challenger", "Gap"), rows)


def lattice_points(d: Data) -> str:
    exact = {str(r["years"]): r["pde"] for r in d["long"]["rows"] if r["side"] > 0}
    years = list(d["lattice_points"]["rows"][0]["prices"])
    rows = [
        (str(r["points"]), *(num(r["prices"][y] - exact[y], 3, True) for y in years))
        for r in d["lattice_points"]["rows"]
    ]
    return table(("Lattice points", *(f"{y}-year payer" for y in years)), rows)


def limit_cases(d: Data) -> str:
    rows = [
        (r["what"][0].upper() + r["what"][1:], num(r["price"]), num(r["exact"]))
        for r in d["limit_cases"]["rows"]
    ]
    return table(("Case", "Library", "Known value"), rows)


def fit(d: Data) -> str:
    rows = [
        (
            f"{r['expiry']:g} y into {r['tenor']:g} y",
            num(r["error_bp"], 1, True),
            num(r["price_error"], 1, True),
        )
        for r in d["calibration"]["rows"]
    ]
    return table(
        ("European swaption", "Model less quote, bp of vol", "In price, bp"), rows
    )


def history(d: Data) -> str:
    h = d["history"]
    lines = (
        ("Mean reversion a", "a", 3),
        ("Volatility σ, bp a year", "sigma_bp", 0),
        ("Fit error, root mean square, bp of vol", "rmse", 1),
        ("Fit error, worst quote, bp of vol", "worst", 0),
        ("6-year payer at the money", "payer", 0),
        ("10-year receiver at the money", "receiver", 0),
    )
    rows = [
        (name, *(num(h[key][k], n) for k in ("min", "median", "max")))
        for name, key, n in lines
    ]
    return table((f"Over {h['days']} days", "Lowest", "Median", "Highest"), rows)


def bad_quote_range(d: Data) -> str:
    x = [r[t] for r in d["bad_quote"]["rows"] for t in TRADES]
    return f"{num(min(x), 0, True)} to {num(max(x), 0, True)}"


def quote_effect(d: Data) -> str:
    h = d["history"]
    x = [abs(h[t]["effect_of_worst"][k]) for t in TRADES for k in ("min", "max")]
    return num(max(x), 0)


def good_share(d: Data) -> str:
    return f"{d['history']['days_within_10']} of {d['history']['days']}"


def good_share_without(d: Data) -> str:
    return f"{d['history']['days_within_10_without']} of {d['history']['days']}"


def smile(d: Data) -> str:
    rows = [
        (
            NAMES[r["trade"]],
            num(r["strike"], 0, True),
            num(r["price"], 0),
            num(r["lognormal"], 0),
            num(r["gap"], 0, True),
        )
        for r in d["smile"]["rows"]
    ]
    head = ("Swaption", "Strike less forward, bp", "Model", "Lognormal rate", "Gap")
    return table(head, rows)


def smile_at_100(d: Data) -> str:
    return num(_smile(d), 0)


def conventions(d: Data) -> str:
    c = d["conventions"]
    lines = (
        ("The holder gives a week's notice", "notice_week"),
        ("Coupons count actual days over 360, as SOFR swaps do", "day_count_at_the_money"),
    )  # fmt: skip
    rows = [(what, *(num(c[t][k], 1, True) for t in TRADES)) for what, k in lines]
    return table(("Left out", *(NAMES[t] for t in TRADES)), rows)


def _spec(r: Dict) -> str:
    if r["kind"] == "reversion":
        return f"One factor, mean reversion {num(100 * r['spec'], 1)} %"
    if r["kind"] == "lognormal":
        shift = f" shifted by {100 * r['spec']:.0f} %" if r["spec"] else ""
        return f"Lognormal short rate{shift}"
    (a1, a2), _, rho = r["spec"]
    how = "fitted to the quotes" if r["fitted"] else "chosen by hand"
    return f"Two factors, reversions {a1:.2f} and {a2:.2f}, correlation {num(rho, 1)}, {how}"


def rivals(d: Data) -> str:
    base = d["rivals"]["base"]
    rows = [("**The model**", *(f"**{num(base[t], 1)}**" for t in TRADES))]
    for r in d["rivals"]["rows"]:
        rows.append((_spec(r), *(num(r[t] - base[t], 1, True) for t in TRADES)))
    return table(("Model", *(NAMES[t] for t in TRADES)), rows)


def greeks(d: Data) -> str:
    g = d["greeks"]
    rows = []

    def line(what, f, n=2):
        rows.append((what, *(num(f(g[t]), n, True) for t in TRADES)))

    line("Rates + 1 bp, site", lambda x: x["site"]["dv01"])
    line("the same, challenger", lambda x: x["own"]["dv01"])
    line("the same, model fitted again to unchanged vols", lambda x: x["dv01_refitted"])
    line("the same, vols following the rates (lognormal)", lambda x: x["dv01_lognormal"])  # fmt: skip
    line("Gamma for 1 bp, site", lambda x: x["site"]["gamma"], 4)
    line("the same, challenger", lambda x: x["own"]["gamma"], 4)
    line("σ + 1 bp, site", lambda x: x["site"]["vega"])
    line("the same, challenger", lambda x: x["own"]["vega"])
    line("Every quoted vol + 1 bp, model fitted again", lambda x: x["vega_all_quotes"])
    return table(("Move of the price, bp", *(NAMES[t] for t in TRADES)), rows)


def dv01_spread(d: Data) -> str:
    g = d["greeks"]
    x = [100 * abs(g[t]["dv01_lognormal"] / g[t]["own"]["dv01"] - 1) for t in TRADES]
    return f"{min(x):.0f} to {max(x):.0f} %"


def vega_by_quote(d: Data) -> str:
    g = d["greeks"]
    rows = [
        (f"{x['expiry']:g} y into {x['tenor']:g} y", num(x["vega"]), num(y["vega"]))
        for x, y in zip(g["payer"]["vega_by_quote"], g["receiver"]["vega_by_quote"])
    ]
    return table(("Quote moved by 1 bp of vol", *(NAMES[t] for t in TRADES)), rows)


def stress(d: Data) -> str:
    rows = [
        (
            r["case"][0].upper() + r["case"][1:],
            num(r["library"], 1),
            num(r["pde"], 1),
            num(r["gap"], 4, True),
        )
        for r in d["stress"]["rows"]
    ]
    return table(("Market", "Library", "Challenger", "Gap"), rows)


def planted(d: Data) -> str:
    rows = []
    for m in _planted(d):
        seen = ", ".join(CHECKS[c] for c in CHECKS if c in m["seen_by"])
        worst = max(abs(r["gap"]) for r in m["rows"] if r["check"] == "lattice")
        size = num(worst, 3) if math.isfinite(worst) else "no price"
        rows.append((m["label"].capitalize(), size, seen or "**nobody**"))
    head = ("Mistake", "Largest gap to the challenger", "Seen by")
    lines = table(head, rows).splitlines()
    lines[1] = "|---|---:|---|"
    return "\n".join(lines)


def planted_count(d: Data) -> str:
    m = _planted(d)
    return f"{sum(bool(x['seen_by']) for x in m)} of {len(m)}"


def planted_alarms(d: Data) -> str:
    rows = d["planted"]["mistakes"][0]["rows"]
    return f"{sum(r['seen'] for r in rows)} of {len(rows)}"


def script(d: Data) -> str:
    rows = []
    for t in TRADES:
        x = d["script"][t]
        bias = f"{num(x['bias'], 2, True)} ± {num(x['bias_se'])}"
        rows.append(
            (t.capitalize(), num(x["pde"], 1), num(x["mean"], 1), bias, num(x["sd_one_run"]))
        )  # fmt: skip
    head = (
        "6-year, at the money",
        "Challenger",
        "Site, mean",
        "Gap",
        "One run, one deviation",
    )
    return table(head, rows)


def reserve(d: Data) -> str:
    r = d["reserve"]
    lines = (
        ("Lowest alternative", lambda x: x["low"] - x["fair"], True),
        ("Highest alternative", lambda x: x["high"] - x["fair"], True),
        ("Reserve for the holder, 90 % point", lambda x: x["holder_reserve"], False),
        ("Reserve for the seller, 90 % point", lambda x: x["seller_reserve"], False),
    )
    rows = [(w, *(num(f(r[t]), 1, s) for t in TRADES)) for w, f, s in lines]
    return table(("bp of notional", *(NAMES[t] for t in TRADES)), rows)


def conventions_worst(d: Data) -> str:
    keys = ("notice_week", "day_count_at_the_money")
    total = [sum(d["conventions"][t][k] for k in keys) for t in TRADES]
    return num(max(map(abs, total)), 1)


def european_gap(d: Data) -> str:
    return next(f"{x:.9f}".rstrip("0") for x in (1e-9, 1e-6, 1e-3, 1.0) if d["european"]["max_gap"] < x)  # fmt: skip


def gamma_gap(d: Data) -> str:
    return num(_greek_gap(d, "gamma"), 1)


def rivals_low(d: Data) -> str:
    r = d["reserve"]["receiver"]
    return num(max(r["fair"] - r["low"], r["high"] - r["fair"]), 0)


def vols_a_day(d: Data) -> str:
    n = [r["vols"] for r in d["history"]["rows"]]
    return f"{min(n)} to {max(n)}"

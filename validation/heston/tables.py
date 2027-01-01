"""The tables of the Heston file, from results/*.json, and its criteria."""

from __future__ import annotations

from typing import Any, Dict, List

from .. import jumps as with_jumps
from ..autocall_slv.tables import num, table

Data = Dict[str, Any]
PRODUCTS = ("put", "forward", "cliquet")
NAMES = {
    "put": "Down-and-in put",
    "forward": "Forward-start call",
    "cliquet": "Capped cliquet",
}
CHECKS = {
    "formula": "formula on SPY",
    "random": "random parameters",
    "recovery": "known parameters found again",
    "fit": "fit error",
    "forward": "forward",
    "coarse": "12 steps a year",
    "exotics": "the three exotics",
}
#: The unit each sensitivity is shown for.
UNITS = {
    "delta": ("Spot + 1 %", 0.01),
    "v0": ("Today's variance + 0.01", 0.01),
    "theta": ("Long-run variance + 0.01", 0.01),
    "kappa": ("Mean reversion + 1", 1.0),
    "xi": ("Vol of vol + 0.1", 0.1),
    "rho": ("Correlation + 0.1", 0.1),
}


def _planted(d: Data) -> List[Dict]:
    return [m for m in d["planted"]["mistakes"] if m["mistake"]]


def _delta_gap(d: Data, name: str) -> float:
    g = d["greeks"][name]
    return 100 * abs(g["site"]["delta"] / g["exact"]["delta"] - 1)


def _stress(d: Data) -> float:
    return max(abs(r[n]["gap"]) for r in d["stress"]["rows"] for n in PRODUCTS)


def criteria(d: Data) -> List[Dict[str, Any]]:
    f, r, c, e = d["formula"], d["random"], d["calibration"], d["exotics"]
    published = max(x["library_gap"] for x in f["published"].values())
    site = max(
        abs(e[n]["site"] - e[n]["exact"]) / e[n]["site_se"] for n in PRODUCTS
    )  # fmt: skip
    rows = [
        ("Formula: published prices", 1e-8, published, "", 10),
        ("Formula: library against the challenger, SPY's parameters", 1e-6, f["spy_gap"], "", 9),
        ("Formula: 2,000 random sets in a market's range, worst", 1.0, r["market"]["worst"]["error_bp"], " bp of vol", 2),
        ("Formula: 2,000 random sets in the whole box of the search, worst of those priced", 1.0, r["box"]["worst"]["error_bp"], " bp of vol", 2),
        ("Calibration: fit error above another optimiser's", 0.01, max(c["library_rmse"] - c["own_rmse"], 0), " vol point", 4),
        ("Calibration: known parameters found again", 0.001, c["recovered_worst"], "", 6),
        ("Calibration: exotics' move for a noise of 0.2 vol point on every quote", 0.5, max(c["noise_price_sd"].values()), "", 2),
        ("Fit to SPY's vols, root mean square", 0.5, d["inputs"]["fit_rmse"], " vol point", 2),
        ("**Fit to SPY's vols**, worst", 1.0, d["inputs"]["fit_worst"], " vol point", 2),
        ("**Plain options against the surface**, worst price", 1.0, d["vanillas"]["worst"], "", 1),
        ("Exotics: simulation against the exact price", 0.25, max(abs(e[n]["gap"]) for n in PRODUCTS), "", 2),
        ("Exotics: one run of the site, distance to the exact price in its own errors", 3.0, site, "", 1),
        ("Exotics: one deviation of one run", 0.5, max(e[n]["sd_one_run"] for n in PRODUCTS), "", 2),
        ("**Exotics in stressed markets**: simulation, many paths, against the exact price", 0.5, _stress(d), "", 1),
        ("Delta of the site: put and forward start", 1.0, max(_delta_gap(d, n) for n in PRODUCTS[:2]), " %", 1),
        ("Delta of the site: cliquet", 1.0, _delta_gap(d, "cliquet"), " %", 1),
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


def by_expiry(d: Data) -> str:
    rows = [
        (
            f"{r['t']:.2f}",
            num(r["rmse"]),
            num(r["worst"], 2, True),
            num(100 * r["at_strike"], 0) + " %",
        )
        for r in d["inputs"]["by_expiry"]
    ]
    head = ("Expiry, years", "Root mean square", "Worst", "at strike / forward")
    return table(head, rows)


def vanillas(d: Data) -> str:
    found = {(r["t"], r["strike"]): r for r in d["vanillas"]["rows"]}
    times = sorted({t for t, _ in found})
    rows = [
        (f"{100 * K:.0f} %", *(num(found[t, K]["price_error"], 1, True) for t in times))
        for K in sorted({K for _, K in found})
    ]
    return table(("Call, strike / spot", *(f"{t:g} y" for t in times)), rows)


def exotics(d: Data) -> str:
    rows = []
    for n in PRODUCTS:
        x = d["exotics"][n]
        rows.append(
            (
                NAMES[n],
                num(x["exact"]),
                f"{num(x['price'])} ± {num(x['se'])}",
                num(x["gap"], 2, True),
                f"{num(x['site'])} ± {num(x['site_se'])}",
                num(x["sd_one_run"]),
            )
        )
    head = ("Product", "Exact", "Library, 1.6 million paths", "Gap", "One run of the site", "One deviation of one run")  # fmt: skip
    return table(head, rows)


def steps(d: Data) -> str:
    rows = [
        (str(r["steps"]), *(f"{num(r[n]['gap'], 2, True)} ± {num(r[n]['se'])}" for n in PRODUCTS[1:]))
        for r in d["steps"]["rows"]
    ]  # fmt: skip
    return table(("Steps a year", *(NAMES[n] for n in PRODUCTS[1:])), rows)


def greeks(d: Data) -> str:
    rows = []
    for p, (label, unit) in UNITS.items():
        cells = []
        for n in PRODUCTS:
            g = d["greeks"][n]
            cells.append(num(unit * g["exact"][p], 2, True))
            sd = num(unit * g["site_sd"][p])
            cells.append(f"{num(unit * g['site'][p], 2, True)} ({sd})")
        rows.append((label, *cells))
    head = ["Move of the price"]
    for n in PRODUCTS:
        head += [f"{NAMES[n]}, exact", "site"]
    return table(head, rows)


def deltas(d: Data) -> str:
    g = d["greeks"]
    lines = (
        ("Spot + 1 %, variance unchanged", lambda x: 0.01 * x["exact"]["delta"]),
        ("Spot + 1 %, variance moving with it as the model expects", lambda x: 0.01 * x["delta_with_variance"]),
        ("Every implied vol up by 1 point at the money, model fitted again", lambda x: x["vega_refitted"]),
    )  # fmt: skip
    rows = [(w, *(num(f(g[n]), 2, True) for n in PRODUCTS)) for w, f in lines]
    return table(("Exact prices", *(NAMES[n] for n in PRODUCTS)), rows)


def _move(d: Data, value: float, n: str) -> str:
    return num(value - d["rivals"]["base"][n], 1, True)


def rivals(d: Data) -> str:
    r = d["rivals"]
    rows = [
        ("**The model**", num(d["inputs"]["fit_rmse"]), *(f"**{num(r['base'][n], 1)}**" for n in PRODUCTS))
    ]  # fmt: skip
    for x in r["refits"]:
        label = "Heston, " + x["label"]
        rows.append((label, num(x["rmse_all"]), *(_move(d, x[n], n) for n in PRODUCTS)))
    for key, label, fit in (
        ("local_vol", "Local vol", "given back"),
        ("slv", "Stochastic local vol", "given back"),
        ("rough_bergomi", "Rough Bergomi", num(r["rough_fit_error"])),
        ("black_scholes", "Black-Scholes at the money, dismissed", "no smile"),
    ):
        rows.append((label, fit, *(_move(d, r[key][n]["price"], n) for n in PRODUCTS)))
    head = ("Model", "Misfit, vol points", *(NAMES[n] for n in PRODUCTS))
    return table(head, rows)


def jumps(d: Data) -> str:
    return with_jumps.table(d["jumps"], NAMES)


def jumps_gain(d: Data) -> str:
    return num(d["jumps"]["rows"][0]["rmse"] - d["jumps"]["rows"][1]["rmse"])


def jumps_forward(d: Data) -> str:
    s = d["jumps"]["summary"]["forward"]
    return num(max(-s["low"], s["high"]), 1)


def jumps_put_holder(d: Data) -> str:
    return num(-d["jumps"]["summary"]["put"]["low"], 1)


def stress(d: Data) -> str:
    rows = []
    for r in d["stress"]["rows"]:
        label = r["case"].replace("-0", "\N{MINUS SIGN}0")
        cells = []
        for n in PRODUCTS:
            cells += [num(r[n]["exact"], 1), f"{num(r[n]['gap'], 2, True)} ± {num(r[n]['se'])}"]  # fmt: skip
        rows.append((label[0].upper() + label[1:], num(r["feller"]), *cells))
    head = ["Change", "Feller ratio"]
    for n in PRODUCTS:
        head += [NAMES[n], "gap"]
    return table(head, rows)


def planted(d: Data) -> str:
    rows = [
        (
            m["label"][0].upper() + m["label"][1:],
            ", ".join(CHECKS[c] for c in CHECKS if c in m["seen_by"]) or "**nobody**",
        )
        for m in _planted(d)
    ]
    lines = table(("Mistake", "Seen by"), rows).splitlines()
    lines[1] = "|---|---|"
    return "\n".join(lines)


def planted_count(d: Data) -> str:
    m = _planted(d)
    return f"{sum(bool(x['seen_by']) for x in m)} of {len(m)}"


def planted_alarms(d: Data) -> str:
    rows = d["planted"]["mistakes"][0]["rows"]
    return f"{sum(r['seen'] for r in rows)} of {len(rows)}"


def reserve(d: Data) -> str:
    r = d["reserve"]
    lines = (
        ("Lowest alternative", lambda x: x["low"] - x["fair"], True),
        ("Highest alternative", lambda x: x["high"] - x["fair"], True),
        ("Reserve for the holder, 90 % point", lambda x: x["holder_reserve"], False),
        ("Reserve for the seller, 90 % point", lambda x: x["seller_reserve"], False),
    )
    rows = [(w, *(num(f(r[n]), 1, s) for n in PRODUCTS)) for w, f, s in lines]
    return table(("Per 1,000", *(NAMES[n] for n in PRODUCTS)), rows)


def cliquet_to_local_vol(d: Data) -> str:
    r = d["rivals"]
    return num(r["base"]["cliquet"] - r["local_vol"]["cliquet"]["price"], 1)


def cliquet_delta_gap(d: Data) -> str:
    return num(_delta_gap(d, "cliquet"), 1)


def stress_worst(d: Data) -> str:
    return num(_stress(d), 1)


def own_move(d: Data) -> str:
    own, base = d["calibration"]["own_prices"], d["rivals"]["base"]
    return num(max(abs(own[n] - base[n]) for n in PRODUCTS))


def recovered(d: Data) -> str:
    return "one part in a million" if d["calibration"]["recovered_worst"] < 1e-6 else num(d["calibration"]["recovered_worst"], 4)  # fmt: skip


def one_year_vanilla(d: Data) -> str:
    rows = [r for r in d["vanillas"]["rows"] if r["t"] == 1.0]
    return num(max(abs(r["price_error"]) for r in rows), 1)


def cliquet_limit(d: Data) -> str:
    rows = [
        (f"{r['xi']:g}", num(r["feller"]), num(r["exact"], 1), f"{num(r['gap'], 2, True)} ± {num(r['se'])}")
        for r in d["cliquet_limit"]["rows"]
    ]  # fmt: skip
    return table(("Vol of vol", "Feller ratio", "Capped cliquet", "Gap"), rows)


def put_delta_ratio(d: Data) -> str:
    g = d["greeks"]["put"]
    return num(g["delta_with_variance"] / g["exact"]["delta"], 1)


def _kappa_refits(d: Data) -> List[Dict]:
    return [r for r in d["rivals"]["refits"] if "reversion" in r["label"]]


def kappa_misfit(d: Data) -> str:
    return num(max(r["rmse_all"] for r in _kappa_refits(d)))


def kappa_move(d: Data) -> str:
    base = d["rivals"]["base"]
    moves = [abs(r[n] - base[n]) for r in _kappa_refits(d) for n in PRODUCTS]
    return num(max(moves), 1)


def put_delta_noise(d: Data) -> str:
    g = d["greeks"]["put"]
    return num(100 * abs(g["site_sd"]["delta"] / g["exact"]["delta"]), 1)


def cliquet_xi_gap(d: Data) -> str:
    g = d["greeks"]["cliquet"]
    return num(100 * abs(g["site"]["xi"] / g["exact"]["xi"] - 1), 0)

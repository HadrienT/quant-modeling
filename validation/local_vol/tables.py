"""The tables of the local vol file, from results/*.json, and its criteria."""

from __future__ import annotations

from typing import Any, Dict, List

from ..autocall_slv.tables import num, table

Data = Dict[str, Any]
PRODUCTS = ("american", "up_out", "down_in", "touch", "asian")
GRIDDED = PRODUCTS[:4]
NAMES = {
    "american": "American put",
    "up_out": "Up-and-out call",
    "down_in": "Down-and-in put",
    "touch": "One-touch",
    "asian": "Asian call",
}
CHECKS = {
    "grid": "local vol, node by node",
    "vanillas": "plain options",
    "products": "the four products on the grid",
    "average": "the Asian call",
    "vega": "vega",
    "four": "four exercise dates",
    "gamma": "gamma near a barrier, four dates",
}
RIVALS = {
    "slv": "**Stochastic local vol**",
    "slv_low": "Stochastic local vol, half the vol of vol",
    "slv_high": "Stochastic local vol, a quarter more vol of vol",
    "heston": "Heston",
    "bates": "Bates: jumps fitted",
    "published": "Bates: jumps of Bakshi, Cao and Chen (1997)",
    "crash": "Bates: a crash imposed",
    "rough_bergomi": "Rough Bergomi",
}
HEAD = tuple(NAMES[n] for n in PRODUCTS)


def _gaps(d: Data) -> Dict[str, float]:
    return {n: d["products"][n]["gap"] for n in PRODUCTS}


def _delta_gap(d: Data, name: str) -> float:
    g = d["greeks"][name]
    return 100 * abs(g["site"]["delta"] / g["exact"]["delta"] - 1)


def _planted(d: Data) -> List[Dict]:
    return [m for m in d["planted"]["mistakes"] if m["mistake"]]


def _vanilla_bp(d: Data) -> float:
    """Worst gap in vol where the option is worth 0.1 at least."""
    rows = [r for r in d["vanillas"]["rows"] if r["quoted"] and r["exact"] >= 0.1]
    return max(abs(r["gap_bp"]) for r in rows)


def _stress_market(d: Data) -> float:
    return max(abs(r[n]["gap"]) for r in d["stress"]["markets"] for n in PRODUCTS)


def _stress_terms(d: Data) -> float:
    return max(abs(r["gap"]) for r in d["stress"]["terms"])


def _simulated(d: Data, steps: int) -> float:
    return max(abs(d["simulation"][f"{n}_{steps}"]["gap"]) for n in PRODUCTS)


def criteria(d: Data) -> List[Dict[str, Any]]:
    s, p, g = d["surface"]["frozen"], d["products"], d["greeks"]
    nodes = max(s["nodes_worst"], s["past_band_worst"])
    unannounced = max(abs(p[n]["gap"]) - p[n]["announced"] for n in GRIDDED)
    vega = max(
        100 * abs(g[n]["site"]["vega"] / g[n]["exact"]["vega"] - 1) for n in PRODUCTS
    )
    gamma = max(abs(g[n]["site"]["gamma"] - g[n]["exact"]["gamma"]) for n in GRIDDED)
    theta = max(abs(g[n]["site"]["theta"] - g[n]["exact"]["theta"]) for n in GRIDDED)
    rows = [
        ("Local vol at the grid's nodes, against the formula", 0.01, nodes, " vol point", 6),
        ("Local vol between the nodes, 99 % of points", 0.25, s["between_99"], " vol point", 2),
        ("Plain options against the surface, worst price", 0.25, d["vanillas"]["worst"], "", 2),
        ("Plain options worth 0.1 or more, worst", 10.0, _vanilla_bp(d), " bp of vol", 1),
        ("**Site's price of the five products**, against ours from the surface's formulas", 0.25, max(map(abs, _gaps(d).values())), "", 2),
        ("Solver alone, the same local vol grid on both sides", 0.05, max(abs(p[n]["solver"]) for n in GRIDDED), "", 3),
        ("**The site's calibration on vols it can fit**, worst quote", 10.0, d["surface"]["quotes_worst_bp"], " bp of vol", 0),
        ("**Gap beyond the error the site announces**", 0.05, unannounced, "", 2),
        ("Asian call: one deviation of one run of the site", 0.25, d["noise"]["deviation"], "", 2),
        ("**Plain simulation, 252 steps a year**, as a check of the grid", 0.5, _simulated(d, 252), "", 2),
        ("Site's delta: the four on the grid", 1.0, max(_delta_gap(d, n) for n in GRIDDED), " %", 1),
        ("**Site's delta: Asian call**", 1.0, _delta_gap(d, "asian"), " %", 1),
        ("Site's vega", 1.0, vega, " %", 1),
        ("Site's gamma, per 1 % squared", 0.05, gamma, "", 3),
        ("**Site's theta**, per day", 0.01, theta, "", 3),
        ("**Stressed markets**, same local vol grid on both sides", 0.25, _stress_market(d), "", 2),
        ("**Hard terms**, same local vol grid on both sides", 0.25, _stress_terms(d), "", 2),
        ("**Hard terms**, against ours from the surface's formulas", 0.25, max(abs(r["total"]) for r in d["stress"]["terms"]), "", 2),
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
        value = (
            "under 0.00001" if 0 < c["value"] < 1e-5 else num(c["value"], c["digits"])
        )
        limit = f"{c['limit']:g}{c['unit']}"
        rows.append((name, limit, value + c["unit"], "pass" if c["ok"] else "**fail**"))
    return table(("Criterion", "Limit", "Measured", "Result"), rows)


def criteria_count(d: Data) -> str:
    c = criteria(d)
    return f"{sum(x['ok'] for x in c)} of {len(c)}"


def _quotes(d: Data, n: str) -> str:
    """90 % point of a normal error whose deviation is the noise line of §7.1."""
    return num(1.2816 * d["surfaces"][n]["noise"], 1)


def values(d: Data) -> str:
    r, g, p = d["reserve"], d["greeks"], d["products"]
    lines = (
        ("Value on the test market", lambda n: num(p[n]["site"], 1)),
        ("Reserve for the holder (§11)", lambda n: num(r[n]["holder"], 1)),
        ("Reserve for the seller (§11)", lambda n: num(r[n]["seller"], 1)),
        ("To add for the quotes, either side (§11)", lambda n: _quotes(d, n)),
        ("Move for one vol point more on every local vol (§8)", lambda n: num(g[n]["exact"]["vega"], 1, True)),
    )  # fmt: skip
    return table(
        ("Per 1,000", *HEAD), [(w, *(f(n) for n in PRODUCTS)) for w, f in lines]
    )


def smile(d: Data) -> str:
    v = d["inputs"]["vols"]
    rows = [("Implied vol, one year", *(num(100 * x, 1) + " %" for x in v.values()))]
    return table(("Strike / spot", *(f"{100 * float(k):.0f} %" for k in v)), rows)


def vanillas(d: Data) -> str:
    found = {(r["t"], r["strike"]): r for r in d["vanillas"]["rows"]}
    times = sorted({t for t, _ in found})

    def cell(r) -> str:
        if not r["quoted"]:
            return "not quoted"
        if r["exact"] < 0.1:
            return f"{num(r['gap'], 3, True)}"
        return f"{num(r['gap'], 3, True)} ({num(r['gap_bp'], 1, True)})"

    rows = [
        (f"{100 * K:.0f} %", *(cell(found[t, K]) for t in times))
        for K in sorted({K for _, K in found})
    ]
    names = ("1 month", "3 months", "6 months", "1 year", "18 months", "2 years")
    return table(("Strike / spot", *names), rows)


def products(d: Data) -> str:
    rows = []
    for n in PRODUCTS:
        x = d["products"][n]
        paths = f"{num(x['paths'])} ± {num(x['paths_se'])}" if "paths" in x else "—"
        on_grid = n in GRIDDED
        rows.append(
            (
                NAMES[n],
                num(x["own"]),
                paths,
                num(x["site"]),
                num(x["gap"], 2, True),
                num(x["solver"], 3, True) if on_grid else "—",
                num(x["announced"], 3) if on_grid else f"{num(d['noise']['announced'])} (noise)",
            )
        )  # fmt: skip
    head = ("Product", "Ours", "Ours, simulated ± one standard error", "Site", "Gap", "Gap of the solver alone", "Error announced")  # fmt: skip
    return table(head, rows)


def simulation(d: Data) -> str:
    rows = []
    for steps in d["simulation"]["steps"]:
        cells = [d["simulation"][f"{n}_{steps}"] for n in PRODUCTS]
        rows.append((f"{steps} steps a year", *(f"{num(x['gap'], 2, True)} ± {num(x['se'])}" for x in cells)))  # fmt: skip
    return table(("Simulation less exact", *HEAD), rows)


def forward_smile(d: Data) -> str:
    names = {0: "Today", 0.25: "In 3 months", 0.75: "In 9 months", 1.75: "In 21 months"}
    rows = [
        (names[r["start"]], *(num(100 * r[k], 1) + " %" for k in ("0.9", "1", "1.1")), num(r["slope"], 1))
        for r in d["forward_smile"]["rows"]
    ]  # fmt: skip
    return table(("A three-month option struck", "strike 90 %", "100 %", "110 %", "90 % less 110 %, points"), rows)  # fmt: skip


def rivals(d: Data) -> str:
    r = d["rivals"]
    rows = [
        (
            "**The model**",
            "given back",
            *(f"**{num(r['base'][n], 1)}**" for n in PRODUCTS),
        )
    ]
    found = {x["label"]: x for x in r["rows"]}
    for key, label in RIVALS.items():
        x = found[key]
        fit = "given back" if key.startswith("slv") else num(x["misfit"])
        cells = []
        for n in PRODUCTS:
            se = f" ± {num(x[n]['se'], 1)}" if x[n]["se"] >= 0.05 else ""
            cells.append(num(x[n]["move"], 1, True) + se)
        rows.append((label, fit, *cells))
    flat = (num(r["black_scholes"][n], 1, True) for n in PRODUCTS)
    rows.append(("Black-Scholes, dismissed", "no smile", *flat))
    return table(("Model", "Misfit, vol points", *HEAD), rows)


def surfaces(d: Data) -> str:
    lines = (
        ("flat_wings", "Local vol held flat past the last quoted strikes"),
        ("linear", "Variance linear in time between two expiries"),
        ("svi", "Each expiry fitted on its own (SVI)"),
        ("noise", "0.2 vol point of noise on each expiry, one deviation"),
    )
    s = d["surfaces"]
    rows = []
    for key, label in lines:
        rows.append((label, *(num(s[n][key], 2, key != "noise") for n in PRODUCTS)))
    return table(("Another reading of the same quotes", *HEAD), rows)


def greeks(d: Data) -> str:
    lines = (
        ("delta", "Spot + 1 %, local vol held", 2),
        ("gamma", "The same move of the delta", 3),
        ("vega", "Every local vol + 1 point", 2),
        ("rho", "Rate + 1 point", 2),
        ("theta", "One day", 3),
    )
    rows = []
    for k, label, digits in lines:
        for who in ("exact", "site"):
            cells = []
            for n in PRODUCTS:
                v = d["greeks"][n][who].get(k)
                cells.append("none" if v is None else num(v, digits, True))
            rows.append((f"{label}: {'ours' if who == 'exact' else 'site'}", *cells))
    return table(("Move of the price", *HEAD), rows)


def deltas(d: Data) -> str:
    g = d["greeks"]
    lines = (
        ("Smile following the spot", lambda x: x["delta_moneyness"]),
        ("Smile moving as measured on the S&P 500", lambda x: x["delta_measured"]),
        ("**Local vol, the site's**", lambda x: x["exact"]["delta"]),
    )
    rows = [(w, *(num(f(g[n]), 1, True) for n in PRODUCTS)) for w, f in lines]
    return table(("Spot + 1 %", *HEAD), rows)


def first_column(d: Data) -> str:
    f = d["first_column"]
    rows = [
        ("Price moved by the first days held", *(num(f[n]["price"], 2, True) for n in PRODUCTS)),
        ("Site's delta, gap in %", *(num(f[n]["site_percent"], 1, True) for n in PRODUCTS)),
        ("Ours with the local vol of the first days held, gap in %", *(num(f[n]["delta_percent"], 1, True) for n in PRODUCTS)),
    ]  # fmt: skip
    return table(("", *HEAD), rows)


def stress_markets(d: Data) -> str:
    rows = []
    for r in d["stress"]["markets"]:
        cells = [
            f"{num(r[n]['exact'], 1)} ({num(r[n]['gap'], 2, True)})" for n in PRODUCTS
        ]
        rows.append((r["case"][0].upper() + r["case"][1:], *cells))
    return table(("Market", *HEAD), rows)


def stress_terms(d: Data) -> str:
    rows = [
        (
            NAMES[r["product"]],
            r["case"],
            num(r["exact"]),
            num(r["gap"], 3, True),
            num(r["total"], 3, True),
            num(r["announced"], 3),
        )
        for r in d["stress"]["terms"]
    ]
    lines = table(
        (
            "Product",
            "Terms",
            "Ours",
            "Gap of the solver alone",
            "Whole gap",
            "Error announced",
        ),
        rows,
    ).splitlines()
    lines[1] = "|---|---|---:|---:|---:|---:|"
    return "\n".join(lines)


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
        ("Lowest alternative", lambda x: num(x["low"], 1, True)),
        ("Highest alternative", lambda x: num(x["high"], 1, True)),
        ("**Reserve for the holder**, 90 % point", lambda x: num(x["holder"], 1)),
        ("**Reserve for the seller**, 90 % point", lambda x: num(x["seller"], 1)),
    )
    rows = [(w, *(f(r[n]) for n in PRODUCTS)) for w, f in lines]
    rows.append(
        ("**To add for the quotes**, either side", *(_quotes(d, n) for n in PRODUCTS))
    )
    return table(("Per 1,000", *HEAD), rows)


def vanilla_bp(d: Data) -> str:
    return num(_vanilla_bp(d), 1)


def terms_worst(d: Data) -> str:
    return num(_stress_terms(d), 2)


def market_worst(d: Data) -> str:
    return num(_stress_market(d), 2)


def asian_delta_gap(d: Data) -> str:
    return num(_delta_gap(d, "asian"), 1)


def grid_delta_gap(d: Data) -> str:
    return num(max(_delta_gap(d, n) for n in GRIDDED), 1)


def _delta_excess(d: Data, n: str) -> float:
    """How far the site's delta is from the measured one, in % of the first."""
    g = d["greeks"][n]
    return 100 * (1 - g["delta_measured"] / g["exact"]["delta"])


def delta_too_large(d: Data) -> str:
    x = [_delta_excess(d, n) for n in ("american", "down_in", "touch")]
    return f"{num(min(x), 0)} % to {num(max(x), 0)} %"


def delta_too_small(d: Data) -> str:
    x = [-_delta_excess(d, n) for n in ("up_out", "asian")]
    return f"{num(min(x), 0)} % to {num(max(x), 0)} %"


def short_touch(d: Data) -> str:
    return num(
        min(r["total"] for r in d["stress"]["terms"] if r["product"] == "touch"),
        1,
        True,
    )


def jumps_on_heston(d: Data) -> str:
    base = _row(d, "heston")["touch"]["move"]
    moves = [
        _row(d, k)["touch"]["move"] - base for k in ("bates", "published", "crash")
    ]
    return f"{num(min(moves), 1, True)} to {num(max(moves), 1, True)}"


def slv_touch_range(d: Data) -> str:
    moves = [_row(d, k)["touch"]["move"] for k in ("slv_low", "slv", "slv_high")]
    return f"{num(min(moves), 1, True)} to {num(max(moves), 1, True)}"


def surfaces_worst(d: Data) -> str:
    keys = ("flat_wings", "linear", "svi")
    return num(max(abs(d["surfaces"][n][k]) for n in PRODUCTS for k in keys), 2)


def own_refined(d: Data) -> str:
    p = d["products"]
    return num(max(abs(p[n]["own_finer"] - p[n]["own"]) for n in PRODUCTS), 4)


def solver_worst(d: Data) -> str:
    return num(max(abs(d["products"][n]["solver"]) for n in GRIDDED), 2)


def _row(d: Data, label: str) -> Dict:
    return next(x for x in d["rivals"]["rows"] if x["label"] == label)


def slv_moves(d: Data) -> str:
    moves = [_row(d, "slv")[n]["move"] for n in PRODUCTS]
    return f"{num(min(moves), 1)} to {num(max(moves), 1)}"


def rough_touch(d: Data) -> str:
    return num(_row(d, "rough_bergomi")["touch"]["move"], 1, True)


def rough_misfit(d: Data) -> str:
    return num(_row(d, "rough_bergomi")["misfit"])


def heston_misfit(d: Data) -> str:
    return num(_row(d, "heston")["misfit"])


def touch_without_rough(d: Data) -> str:
    """The holder's distance to the lowest of the other alternatives."""
    moves = [x["touch"]["move"] for x in d["rivals"]["rows"] if x["label"] != "rough_bergomi"]  # fmt: skip
    return num(-min(moves), 1)


def run_minutes(d: Data) -> str:
    seconds = sum(x["run"]["seconds"] for k, x in d.items() if k != "planted")
    return f"about {5 * max(round(seconds / 300), 1)}"


def harmless(d: Data) -> str:
    """The largest move that the mistake nobody sees makes on a compared price."""
    by = {m["mistake"]: m["rows"] for m in d["planted"]["mistakes"]}
    unseen = [m for m in _planted(d) if not m["seen_by"]]
    prices = ("vanillas", "products", "four")
    moves = [
        abs(a["gap"] - b["gap"])
        for m in unseen
        for a, b in zip(m["rows"], by[0])
        if a["check"] in prices
    ]
    return num(max(moves, default=0.0), 3)


def refit_worst(d: Data) -> str:
    return num(max(abs(d["surfaces"][n]["refit"]) for n in PRODUCTS), 2)


def touch_theta_gap(d: Data) -> str:
    g = d["greeks"]["touch"]
    return num(100 * (1 - g["site"]["theta"] / g["exact"]["theta"]), 0)

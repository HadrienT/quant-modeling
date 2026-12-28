"""The tables of the CVA file, from results/*.json, and its criteria."""

from __future__ import annotations

import math
from typing import Any, Dict, List, Sequence

Data = Dict[str, Any]
SETS = {
    "single_swap": "10-year payer swap",
    "bought_swaption": "bought swaption, 1 year into 10",
    "sold_swaption": "sold swaption, 1 year into 10",
    "directional": "four payer swaps, 2 to 20 years",
    "balanced": "balanced book, 5 swaps and an option",
}
COLLATERALISED = "10-year payer swap, collateral called daily"


def table(head: Sequence[str], rows: Sequence[Sequence[str]]) -> str:
    """Text columns to the left, the others to the right."""
    lines = ["| " + " | ".join(head) + " |"]
    lines.append(
        "|" + "|".join("---" if i == 0 else "---:" for i in range(len(head))) + "|"
    )
    return "\n".join(lines + ["| " + " | ".join(r) + " |" for r in rows])


def num(x: float, digits: int = 0, sign: bool = False) -> str:
    x = round(x, digits) + 0.0  # no minus zero
    text = f"{x:+,.{digits}f}" if sign else f"{x:,.{digits}f}"
    return text.replace("-", "\N{MINUS SIGN}")


def pct(x: float, digits: int = 1, sign: bool = True) -> str:
    return num(x, digits, sign) + " %"


# --------------------------------------------------------------------------
# The criteria


def _pairs(d: Data, which: str) -> List[Dict]:
    """Every comparison of a library figure with the challenger's."""
    if which == "exposure":
        return [d["exposure"][s][k] for s in SETS for k in ("cva", "dva")]
    if which == "collateral":
        rows = d["collateral"]["single_swap"] + d["collateral"]["balanced"]
        return [r[k] for r in rows for k in ("cva", "dva")]
    if which == "wrong_way":
        return [
            r["cva"]
            for s in ("single_swap", "balanced")
            for r in d["wrong_way"][s]["rows"]
        ]
    return [r["cva"] for r in d["stress"]["rows"]]


def _worst(pairs: List[Dict], key: str = "z") -> float:
    return max(abs(p[key]) for p in pairs)


def _all_z(d: Data) -> float:
    kinds = ("exposure", "collateral", "wrong_way", "stress")
    return max(_worst(_pairs(d, k)) for k in kinds)


def _same_dates(d: Data) -> float:
    found = _pairs(d, "exposure") + _pairs(d, "collateral") + _pairs(d, "wrong_way")
    return max(abs(p["percent"]) for p in found)


def _berm(d: Data, key: str) -> float:
    return max(
        abs(d["bermudan"][k][key]["percent"]) for k in ("bermudan", "cancellable")
    )


def _risks(d: Data) -> float:
    return max(
        abs(100 * (r[k]["library"] / r[k]["challenger"] - 1))
        for r in d["sensitivities"]["rows"]
        for k in ("cva", "dva")
    )


def _dates(d: Data, collateral: bool, former: str = "") -> List[float]:
    """The gap to fine dates, CVA then DVA of each set, in percent."""
    g = d["date_grid"]
    names = [s + "_csa" for s in ("single_swap", "balanced")] if collateral else SETS
    return [g[s][f"{former}{k}_percent"] for s in names for k in ("cva", "dva")]


def _former_quotes(d: Data) -> List[float]:
    rows = d["former_quotes"]["sets"].values()
    return [r[k] for r in rows for k in ("percent", "dva_percent")]


def _former_rule(d: Data) -> float:
    sets = ("single_swap", "balanced")
    rows = [r for s in sets for r in d["wrong_way"][s]["rows"]]
    return max(abs(r["former_percent"]) for r in rows)


def _largest(x: Sequence[float]) -> float:
    return max(abs(v) for v in x)


def _announced(d: Data) -> float:
    return max(
        abs(100 * (r["announced"] / r["deviation"] - 1))
        for k, r in d["noise"].items()
        if k != "run"
    )


def _noise(d: Data) -> float:
    return d["noise"]["single_swap_5000"]["percent"]


ADDED = "option before expiry"


def _unseen(d: Data) -> List[Dict]:
    """Not seen by the checks written before the mistakes."""
    rows = [r for r in d["planted"]["rows"] if r["number"]]
    return [r for r in rows if not set(r["seen"]) - {ADDED}]


def criteria(d: Data) -> List[Dict]:
    i = d["inputs"]
    rows = [
        (
            "Curve, Hull-White fit and hazard rates rebuilt by the challenger",
            0.01,
            100
            * max(
                i["curve_gap"],
                i["hazard_gap"],
                abs(i["our_sigma"] / i["sigma"] - 1),
                abs(i["our_a"] / i["a"] - 1),
            ),
            "%",
        ),
        (
            "Until it expires, a paid option is worth its price",
            0.5,
            d["degenerate"]["option_percent"],
            "%",
        ),
        (
            "CVA and DVA on the same dates: no collateral, collateral, wrong-way",
            1.0,
            _same_dates(d),
            "%",
        ),
        (
            "The same comparisons and the stressed markets",
            3.5,
            _all_z(d),
            "standard errors",
        ),
        ("Bermudan options: CVA", 1.0, _berm(d, "cva"), "%"),
        ("Bermudan options: DVA", 1.0, _berm(d, "dva"), "%"),
        ("Sensitivities against bumps of the challenger", 2.0, _risks(d), "%"),
        (
            "Announced standard error against the spread of 200 seeds",
            15.0,
            _announced(d),
            "%",
        ),
        (
            "Noise of one run at the page's 5,000 paths, one deviation",
            1.0,
            _noise(d),
            "% of the CVA",
        ),
        (
            "Dates: CVA and DVA without collateral against fine dates",
            1.0,
            _largest(_dates(d, False)),
            "%",
        ),
        (
            "Dates: CVA and DVA under collateral against fine dates",
            1.0,
            _largest(_dates(d, True)),
            "%",
        ),
        (
            "Dates: CVA and DVA of the Bermudan options against fine dates",
            1.0,
            _largest(
                d["bermudan"][n]["dates"][k]
                for n in ("bermudan", "cancellable")
                for k in ("cva", "dva")
            ),
            "%",
        ),
        ("Fit of the swaption vols", 5.0, i["rmse"], "bp of vol"),
        (
            "Planted mistakes the first checks missed",
            0.0,
            float(len(_unseen(d))),
            "mistakes",
        ),
    ]
    return [dict(label=a, limit=b, value=c, unit=u, ok=c <= b) for a, b, c, u in rows]


def criteria_table(d: Data) -> str:
    return table(
        ["Criterion", "Limit", "Measured", "Unit", "Result"],
        [
            [
                r["label"],
                f"{r['limit']:g}",
                num(r["value"], 3 if r["limit"] < 0.1 and r["limit"] else 2),
                r["unit"],
                "pass" if r["ok"] else "**fail**",
            ]
            for r in criteria(d)
        ],
    )


def criteria_count(d: Data) -> str:
    rows = criteria(d)
    return f"{sum(r['ok'] for r in rows)} of {len(rows)}"


# --------------------------------------------------------------------------
# Decision


def headline(d: Data) -> str:
    rows = []
    for k, label in {**SETS, "collateralised": COLLATERALISED}.items():
        x = d["reserve"]["sets"][k]
        if k == "collateralised":
            rows.append([label, num(x["cva"]), "none proposed (§7.3)", "indicative"])
            continue
        rows.append(
            [label]
            + [num(v) for v in (x["cva"], x["reserve"], x["cva"] - x["reserve"])]
        )
    return table(
        [
            "CVA in dollars",
            "The model, no noise",
            "Reserve to hold on top (§11)",
            "With the reserve",
        ],
        rows,
    )


def _range(x: Sequence[float], digits: int = 0) -> str:
    a, b = sorted(abs(v) for v in x)[:: max(len(x) - 1, 1)]
    return f"{a:.{digits}f} to {b:.{digits}f} %"


def fixed(d: Data) -> str:
    """The defects found, on the CVA: + is a cost that was too large."""
    g, q = d["date_grid"], d["former_quotes"]["sets"]
    rows = []
    for k, label in {**SETS, "collateralised": COLLATERALISED}.items():
        x = g["single_swap_csa" if k == "collateralised" else k]
        rows.append(
            [
                label,
                pct(q[k]["percent"]),
                pct(x["former_cva_percent"]),
                pct(x["cva_percent"]),
            ]
        )
    return table(
        [
            "Error on the CVA",
            "Quotes fitted before (issue #887)",
            "Dates before (issue #886)",
            "Dates now",
        ],
        rows,
    )


def former_csa(d: Data) -> str:
    g = d["date_grid"]
    names = ("single_swap_csa", "balanced_csa")
    return _range([g[s]["former_cva_percent"] for s in names])


def former_open(d: Data) -> str:
    berm = [
        d["bermudan"][k]["former_dates"]["cva"] for k in ("bermudan", "cancellable")
    ]
    return _range([d["date_grid"][s]["former_cva_percent"] for s in SETS] + berm, 1)


def dates_worst(d: Data) -> str:
    return pct(_largest(_dates(d, False) + _dates(d, True)), 1, False)


def worst_gap(d: Data) -> str:
    return pct(max(abs(p["percent"]) for p in _pairs(d, "exposure")), 1, False)


# --------------------------------------------------------------------------
# Inputs


def vols(d: Data) -> str:
    return table(
        [
            "Expiry into tenor, years",
            "Trades",
            "Median, bp",
            "Quartiles, bp",
            "Model of the site",
        ],
        [
            [
                f"{r['expiry']:g} into {r['tenor']:g}",
                str(r["trades"]),
                num(r["market"], 1),
                f"{r['low']:.0f} to {r['high']:.0f}",
                num(r["model"], 1),
            ]
            for r in d["inputs"]["vols"]
        ],
    )


def quote_worst(d: Data) -> str:
    return pct(_largest(_former_quotes(d)), 0, False)


# --------------------------------------------------------------------------
# Tests


def _row(label: str, p: Dict) -> List[str]:
    return [
        label,
        num(p["challenger"]),
        num(p["library"]),
        num(p["error"]),
        pct(p["percent"], 2),
        num(abs(p["z"]), 1),
    ]


HEAD = [
    "Dollars",
    "Challenger",
    "Library",
    "Standard error",
    "Gap",
    "In standard errors",
]


def exposure(d: Data) -> str:
    rows = []
    for k, label in SETS.items():
        for q in ("cva", "dva"):
            rows.append(_row(f"{label}: {q.upper()}", d["exposure"][k][q]))
    return table(HEAD, rows)


def second_method(d: Data) -> str:
    worst = max(
        abs(100 * (r["our_simulation"] / r["cva"]["challenger"] - 1))
        for k, r in d["exposure"].items()
        if k in SETS
    )
    return pct(worst, 1, False)


def incremental(d: Data) -> str:
    names = [
        "payer 10 years, 10 M",
        "receiver 10 years, 8 M",
        "payer 5 years, 6 M",
        "receiver 7 years, 6 M",
        "receiver 2 years, 10 M",
        "bought swaption 2 into 10, 5 M",
    ]
    return table(
        [
            "What the trade adds to the CVA of the book",
            "Challenger",
            "Library",
            "Standard error",
        ],
        [
            [n, num(r["challenger"]), num(r["library"]), num(r["error"])]
            for n, r in zip(names, d["exposure"]["incremental"])
        ],
    )


def collateral(d: Data) -> str:
    rows = []
    for k in ("single_swap", "balanced"):
        name = "swap" if k == "single_swap" else "book"
        for r in d["collateral"][k]:
            for q in ("cva", "dva"):
                rows.append(_row(f"{name}, {r['label']}: {q.upper()}", r[q]))
    return table(HEAD, rows)


def wrong_way(d: Data) -> str:
    rows = []
    for k in ("single_swap", "balanced"):
        name = "swap" if k == "single_swap" else "book"
        for r in d["wrong_way"][k]["rows"]:
            row = _row(
                f"{name}, b = {r['b']:g}".replace("-", "\N{MINUS SIGN}"), r["cva"]
            )
            rows.append(row + [num(r["ratio"], 2), pct(r["former_percent"])])
    return table(
        HEAD
        + [
            "CVA over the independent one",
            "The former rule (issue #896), against this one",
        ],
        rows,
    )


def bermudan(d: Data) -> str:
    names = {"bermudan": "Bermudan, 1 to 9 years", "cancellable": "cancellable swap"}
    return table(
        HEAD,
        [
            _row(f"{names[k]}: {q.upper()}", d["bermudan"][k][q])
            for k in names
            for q in ("cva", "dva")
        ],
    )


def date_grid(d: Data) -> str:
    rows = []
    names = {
        **{k: SETS[k] for k in SETS},
        "single_swap_csa": "10-year payer swap, collateral",
        "balanced_csa": "balanced book, collateral",
    }
    for k, label in names.items():
        g = d["date_grid"][k]
        rows.append(
            [label, str(g["dates"]), num(g["limit"]), num(g["site"])]
            + [
                pct(g[x + "_percent"])
                for x in ("cva", "dva", "former_cva", "former_dva")
            ]
        )
    return table(
        [
            "Dollars",
            "Dates",
            "CVA, fine dates",
            "CVA, library's dates",
            "Gap",
            "DVA, gap",
            "Dates before issue #886: CVA",
            "DVA",
        ],
        rows,
    )


def noise(d: Data) -> str:
    names = {
        "single_swap_5000": "swap, no collateral, 5,000 paths",
        "single_swap": "swap, no collateral",
        "single_swap_20000": "swap, no collateral, 20,000 paths",
        "balanced": "book, no collateral",
        "single_swap_csa": "swap, collateral",
        "single_swap_wrong_way": "swap, wrong-way b = 10",
    }
    return table(
        [
            "One run, 10,000 paths unless stated",
            "Mean of 200 seeds",
            "Deviation",
            "In % of the CVA",
            "Announced",
        ],
        [
            [
                label,
                num(d["noise"][k]["mean"]),
                num(d["noise"][k]["deviation"]),
                pct(d["noise"][k]["percent"], 1, False),
                num(d["noise"][k]["announced"]),
            ]
            for k, label in names.items()
        ],
    )


# --------------------------------------------------------------------------
# Rivals


def rivals(d: Data) -> str:
    r = d["rivals"]
    clean = r["one_factor"][0]["single"]
    rows = [
        [
            x["label"],
            num(x["single"]),
            pct(100 * (x["single"] / clean - 1)),
            num(x["book"]),
            num(x["collateral"]),
            num(x["vol_error"], 1),
        ]
        for x in r["one_factor"]
    ]
    for x in r["two_factors"]:
        rows.append(
            [
                f"two factors, correlation {x['correlation']:.2f}",
                num(x["single"]),
                pct(100 * (x["single"] / clean - 1)),
                "",
                "",
                num(x["vol_error"], 1),
            ]
        )
    s = r["strip"]
    for label, k in (
        ("the quoted vol of each remaining swap, normal", "market_vols"),
        ("the same, lognormal", "lognormal"),
    ):
        rows.append(
            [
                label,
                num(s[k]),
                pct(100 * (s[k] / clean - 1)),
                "",
                "",
                "0 by construction",
            ]
        )
    return table(
        [
            "Model of the rate",
            "CVA of the swap",
            "Against the first line",
            "CVA of the book",
            "CVA of the swap, collateral",
            "Error on the quotes, bp",
        ],
        rows,
    )


def two_factors(d: Data) -> str:
    r = d["rivals"]
    clean = r["one_factor"][0]
    rows = [["one factor", "1.00", num(clean["swaps"]), ""]]
    for x in r["two_factors"]:
        rows.append(
            [
                "two factors",
                f"{x['correlation']:.2f}",
                num(x["swaps"]),
                pct(100 * (x["swaps"] / clean["swaps"] - 1)),
            ]
        )
    return table(
        [
            "The book without its option",
            "Correlation of the 2- and 10-year rates",
            "CVA",
            "Against one factor",
        ],
        rows,
    )


def two_factor_worst(d: Data) -> str:
    r = d["rivals"]
    clean = r["one_factor"][0]
    return pct(
        max(100 * (x["swaps"] / clean["swaps"] - 1) for x in r["two_factors"]), 0, False
    )


def credit_model(d: Data) -> str:
    c = d["credit_model"]
    rows = [["the site: flat hazard rate, recovery 40 %", num(c["base"]), ""]]

    def add(label: str, x: float) -> None:
        rows.append([label, num(x), pct(100 * (x / c["base"] - 1))])

    for r in c["recovery"]:
        if r["recovery"] != 0.4:
            add(f"recovery {100 * r['recovery']:.0f} %, same spread", r["cva"])
    for r in c["spread"]:
        add(f"spread x {r['factor']:g}", r["cva"])
    for r in c["slope"]:
        add("hazard rate " + r["label"], r["cva"])
    return table(["Credit of the counterparty", "CVA of the swap", "Move"], rows)


def random_hazard(d: Data) -> str:
    rows = [
        [
            f"{100 * r['vol']:.0f} %",
            num(r["correlation"], 2, True) if r["correlation"] else "0",
            num(r["cva"]),
            pct(100 * (r["ratio"] - 1)),
        ]
        for r in d["credit_model"]["random"]
    ]
    return table(
        [
            "Vol of the hazard rate",
            "Correlation with rates",
            "CVA of the swap",
            "Against independence",
        ],
        rows,
    )


def sensitivities(d: Data) -> str:
    rows = []
    for r in d["sensitivities"]["rows"]:
        rows.append(
            [r["label"]]
            + [num(r["cva"][k], 1) for k in ("challenger", "library", "error")]
            + [num(r["dva"][k], 1) for k in ("challenger", "library")]
        )
    return table(
        [
            "Dollars, swap without collateral",
            "CVA: challenger",
            "CVA: library",
            "Standard error",
            "DVA: challenger",
            "DVA: library",
        ],
        rows,
    )


def stress(d: Data) -> str:
    return table(
        HEAD,
        [
            _row(
                f"{r['label']}, {'swap' if r['set'] == 'single_swap' else 'book'}".replace(
                    "-", "\N{MINUS SIGN}"
                ),
                r["cva"],
            )
            for r in d["stress"]["rows"]
        ],
    )


def _signed(gaps: Dict[str, float]) -> Dict[str, float]:
    """As everywhere in the file, + on a CVA is a larger cost."""
    return {k: -v if k.endswith("CVA") else v for k, v in gaps.items() if k != "noise"}


def planted(d: Data) -> str:
    rows = []
    for r in d["planted"]["rows"]:
        if not r["number"]:
            continue
        moves = _signed(r["gaps"])
        worst = max(moves, key=lambda k: abs(moves[k]))
        seen = "yes, by " + str(len(r["seen"])) if r["seen"] else "**no**"
        base = _signed(d["planted"]["rows"][0]["gaps"])[worst]
        only = abs(moves[worst] - base) < 0.01
        rows.append(
            [
                str(r["number"]),
                r["label"],
                seen,
                (
                    "none"
                    if only
                    else f"{worst.replace(chr(95), chr(32))}, {pct(moves[worst])}"
                ),
            ]
        )
    return table(["No.", "Mistake", "Seen, by how many checks", "Largest gap"], rows)


def planted_count(d: Data) -> str:
    rows = [r for r in d["planted"]["rows"] if r["number"]]
    return f"{sum(bool(r['seen']) for r in rows)} of {len(rows)}"


def false_alarms(d: Data) -> str:
    return str(len(d["planted"]["rows"][0]["seen"]))


def option_check(d: Data) -> str:
    rows = d["planted"]["rows"]
    return f"{pct(rows[0]['gaps'][ADDED])} to {pct(rows[9]['gaps'][ADDED])}"


def missed_moves(d: Data) -> str:
    """Mistake 9: its gaps on the two sets it touches."""
    gaps = d["planted"]["rows"][9]["gaps"]
    a, b = gaps["bought_swaption CVA"], gaps["balanced CVA"]
    return f"{pct(abs(a), 1, False)} on the bought swaption and {pct(abs(b), 1, False)} on the book"


def first_count(d: Data) -> str:
    rows = [r for r in d["planted"]["rows"] if r["number"]]
    return f"{len(rows) - len(_unseen(d))} of {len(rows)}"


def dependence(d: Data) -> str:
    x = _dependences(d)
    return f"{min(x):.0f} to {max(x):.0f} %"


def two_factor_swap(d: Data) -> str:
    r = d["rivals"]
    clean = r["one_factor"][0]
    x = [100 * (y["single"] / clean["single"] - 1) for y in r["two_factors"]]
    return f"{pct(min(x))} to {pct(max(x))}"


def vol_count(d: Data) -> str:
    return str(len(d["inputs"]["vols"]))


def announced(d: Data) -> str:
    return pct(_announced(d), 0, False)


def risks_worst(d: Data) -> str:
    return pct(_risks(d), 1, False)


def bermudan_worst(d: Data) -> str:
    return pct(max(_berm(d, "cva"), _berm(d, "dva")), 2, False)


def former_rule(d: Data) -> str:
    return pct(_former_rule(d), 0, False)


def single_name(d: Data) -> str:
    """At the volatility of a single name, correlation +0.5."""
    rows = d["credit_model"]["random"]
    x = next(r for r in rows if r["vol"] == 0.8 and r["correlation"] == 0.5)
    return pct(100 * (x["ratio"] - 1), 0, False)


def bermudan_defects(d: Data) -> str:
    names = {"bermudan": "Bermudan, 1 to 9 years", "cancellable": "cancellable swap"}
    b = d["bermudan"]
    kinds = ("dates", "former_dates", "former_quotes")
    return table(
        [
            "Error from",
            "Dates now: CVA",
            "DVA",
            "Dates before: CVA",
            "DVA",
            "Quotes before: CVA",
            "DVA",
        ],
        [
            [label] + [pct(b[k][x][q]) for x in kinds for q in ("cva", "dva")]
            for k, label in names.items()
        ],
    )


def _dependences(d: Data) -> List[float]:
    """Without collateral."""
    return [d["reserve"]["sets"][k]["dependence_percent"] for k in SETS]


def general_reserve(d: Data) -> str:
    """The largest reserve measured, rounded up to the next 5 %."""
    return f"{5 * math.ceil(max(_dependences(d)) / 5)} %"


def trade_count(d: Data) -> str:
    return num(sum(r["trades"] for r in d["inputs"]["vols"]))


def trade_range(d: Data) -> str:
    x = [r["trades"] for r in d["inputs"]["vols"]]
    return f"{min(x)} to {max(x)}"


def csa_seeds(d: Data) -> str:
    return str(d["date_grid"]["single_swap_csa"]["seeds"])


def _credit_move(d: Data, x: float) -> float:
    return 100 * (x / d["credit_model"]["base"] - 1)


def slope_moves(d: Data) -> str:
    up, down = (_credit_move(d, r["cva"]) for r in d["credit_model"]["slope"])
    return f"{pct(up, 0)} or {pct(down, 0)}"


def spread_up(d: Data) -> str:
    """A spread 30 % higher."""
    return pct(_credit_move(d, d["credit_model"]["spread"][-1]["cva"]), 0, False)


def stress_widest(d: Data) -> str:
    """The widest gap in percent, and the size of the CVA it is on."""
    r = max((r["cva"] for r in d["stress"]["rows"]), key=lambda c: abs(c["percent"]))
    return (
        f"{pct(abs(r['percent']), 1, False)}, on a CVA of "
        f"{num(abs(r['challenger']))} dollars: {num(abs(r['z']), 1)} standard errors"
    )


def failures(d: Data) -> str:
    names = [r["label"][0].lower() + r["label"][1:] for r in criteria(d) if not r["ok"]]
    return "; ".join(names)


def site_cva(d: Data) -> str:
    return num(d["inputs"]["site_cva"], 2)


def site_rerun(d: Data) -> str:
    return num(d["inputs"]["site_rerun"], 2)


def site_exact(d: Data) -> str:
    return num(d["inputs"]["site_exact"])


def site_errors(d: Data) -> str:
    i = d["inputs"]
    return num(abs(i["site_cva"] - i["site_exact"]) / i["site_error"], 1)


def former_csa_dva(d: Data) -> str:
    names = ("single_swap_csa", "balanced_csa")
    x = [d["date_grid"][s]["former_dva_percent"] for s in names]
    return pct(_largest(x), 0, False)


def former_cancellable(d: Data) -> str:
    return pct(abs(d["bermudan"]["cancellable"]["former_dates"]["dva"]), 0, False)


def quote_worst_all(d: Data) -> str:
    berm = [
        d["bermudan"][n]["former_quotes"][k]
        for n in ("bermudan", "cancellable")
        for k in ("cva", "dva")
    ]
    return pct(_largest(_former_quotes(d) + berm), 0, False)


def two_factor_dollars(d: Data) -> str:
    r = d["rivals"]
    clean = r["one_factor"][0]["swaps"]
    return num(max(abs(x["swaps"]) for x in r["two_factors"]) - abs(clean))


def bad_quote(d: Data) -> str:
    return num(d["former_quotes"]["worst_vol"], 1)


def csa_mean(d: Data) -> str:
    return num(d["noise"]["single_swap_csa"]["mean"])


def csa_exact(d: Data) -> str:
    return num(d["collateral"]["single_swap"][0]["cva"]["challenger"])


def csa_reserve(d: Data) -> str:
    return num(d["reserve"]["sets"]["collateralised"]["reserve"])


def _receiver(d: Data, k: str) -> str:
    x = d["assumptions"]["receiver"][k]
    z = num(abs(x["z"]), 1)
    return f"{num(x['library'])} against {num(x['challenger'])} ({z} standard errors)"


def receiver_cva(d: Data) -> str:
    return _receiver(d, "cva")


def receiver_dva(d: Data) -> str:
    return _receiver(d, "dva")


def reversion(d: Data) -> str:
    rows = d["assumptions"]["reversion"]
    return table(
        ["Return to the mean, a year", "Rise of the CVA of the swap"],
        [
            [f"{100 * r['reversion']:.0f} %" if r["reversion"] > 0.01 else "none"]
            + [pct(r["percent"], 0)]
            for r in rows
        ],
    )


def reversion_top(d: Data) -> str:
    return pct(max(r["percent"] for r in d["assumptions"]["reversion"]), 0, False)


def reversion_used(d: Data) -> str:
    rows = d["assumptions"]["reversion"]
    return pct(next(r["percent"] for r in rows if r["reversion"] == 0.2), 0, False)


def reversion_range(d: Data) -> str:
    x = [r["percent"] for r in d["assumptions"]["reversion"]]
    return f"{min(x):.0f} to {max(x):.0f} %"


def _margin(d: Data) -> Dict[int, float]:
    return {r["days"]: r["cva"] for r in d["assumptions"]["margin"]}


def margin(d: Data) -> str:
    x = _margin(d)
    return table(
        ["Margin period, business days", "CVA in dollars", "Against 10 days"],
        [[str(k), num(v), pct(100 * (v / x[10] - 1), 0)] for k, v in x.items()],
    )


def margin_moves(d: Data) -> str:
    x = _margin(d)
    short, long = (100 * (x[k] / x[10] - 1) for k in (5, 20))
    return f"{pct(short, 0)} to {pct(long, 0)}"


def jump(d: Data) -> str:
    rows = d["assumptions"]["jump"]
    return table(
        ["Jump of the 10-year rate, bp", "CVA in dollars", "Times the figure shown"],
        [
            [str(r["bp"]), num(r["cva"]), num(r["cva"] / rows[0]["cva"], 1)]
            for r in rows
        ],
    )


def jump_factor(d: Data) -> str:
    x = {r["bp"]: r["cva"] for r in d["assumptions"]["jump"]}
    return num(x[25] / x[0], 1)

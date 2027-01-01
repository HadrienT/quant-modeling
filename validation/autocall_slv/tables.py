"""The tables of the autocall file, from results/*.json, and its criteria."""

from __future__ import annotations

import math

from typing import Any, Dict, List, Sequence

from .. import jumps as with_jumps

Data = Dict[str, Any]
NOTES = ("athena", "phoenix")


def table(head: Sequence[str], rows: Sequence[Sequence[str]]) -> str:
    """Text columns to the left, the others to the right."""
    lines = ["| " + " | ".join(head) + " |"]
    lines.append(
        "|" + "|".join("---" if i == 0 else "---:" for i in range(len(head))) + "|"
    )
    return "\n".join(lines + ["| " + " | ".join(r) + " |" for r in rows])


def num(x: float, digits: int = 2, sign: bool = False) -> str:
    x = round(x, digits) + 0.0  # no minus zero
    text = f"{x:+.{digits}f}" if sign else f"{x:.{digits}f}"
    return text.replace("-", "\N{MINUS SIGN}")


# --------------------------------------------------------------------------
# The criteria: limits per 1,000 of notional unless said


def _worst_vanilla(d: Data, model: str = "slv") -> float:
    return max(
        abs(r[model + "_bp"]) for r in d["repricing"]["rows"] if model + "_bp" in r
    )


def _worst_digital(d: Data, model: str = "slv") -> float:
    return max(abs(r[model]) for r in d["repricing"]["rows"] if r["kind"] == "digital")


def _step_bias(d: Data) -> float:
    rows = {r["steps"]: r for r in d["convergence"]["steps"]}
    return max(abs(rows[504][n]["price"] - rows[1008][n]["price"]) for n in NOTES)


def _noise(d: Data) -> float:
    """One price run at the site's 50,000 paths: the measured deviation
    between seeds at 2^15 paths, scaled by the square root of the paths."""
    row = next(r for r in d["convergence"]["noise"] if r["paths"] == 2**15)
    return max(row[n]["sd_between_seeds"] for n in NOTES) * (2**15 / 50_000) ** 0.5


def noise(d: Data) -> str:
    return num(_noise(d))


def _delta_noise(d: Data) -> float:
    g = d["greeks"]
    worst = max(g[n]["site"]["sd_one_run"] / abs(g[n]["held"]) for n in NOTES)
    return 100 * worst * (g["athena"]["site"]["paths"] / 50_000) ** 0.5


def criteria(d: Data) -> List[Dict[str, Any]]:
    lv, he, e2e = d["local_vol"], d["heston"], d["end_to_end"]
    price = {r["note"]: r["price"] for r in d["slv_pde"]["rows"] if not r["terms"]}
    seen = [m for m in d["planted"]["mistakes"] if m["mistake"]]
    rows = [
        (
            "Flat vol: library against the exact integral",
            0.05,
            d["black_scholes"]["max_gap"],
            "",
        ),
        (
            "Limit cases with a known value",
            0.5,
            max(abs(r["price"] - r["exact"]) for r in d["degenerate"]["rows"]),
            "",
        ),
        (
            "Heston alone: library against the challenger's PDE",
            0.5,
            max(
                abs(he[n][k]["price"] - he[n]["pde"])
                for n in NOTES
                for k in ("heston", "slv_unit")
            ),
            "",
        ),
        (
            "SLV, same leverage: library against the PDE, 9 notes",
            0.5,
            d["slv_pde"]["max_abs_gap"],
            "",
        ),
        (
            "SLV from the implied surface, no line of the library",
            1.0,
            max(abs(price[n] - e2e[n]["price"]) for n in NOTES),
            "",
        ),
        ("Calls and puts repriced, SLV", 10.0, _worst_vanilla(d), "bp of vol"),
        ("Digitals repriced, SLV", 1.0, _worst_digital(d), ""),
        (
            "Local vol grid against the surface it comes from",
            0.5,
            max(abs(lv[n]["pde_same_grid"] - lv[n]["pde_no_grid"]) for n in NOTES),
            "",
        ),
        ("Time step: 504 against 1,008 steps a year", 0.5, _step_bias(d), ""),
        (
            "Calibration settings, each one changed",
            0.25,
            d["calibration"]["max_move"],
            "",
        ),
        ("Noise of one price on the site (one deviation)", 0.5, _noise(d), ""),
        (
            "Noise of one delta on the site (one deviation)",
            10.0,
            _delta_noise(d),
            "% of delta",
        ),
        (
            "Stressed markets the site prices: library against the PDE",
            1.0,
            max(abs(r["gap"]) for r in d["stress"]["rows"] if r["served"]),
            "",
        ),
        (
            "Planted mistakes no check sees",
            0.0,
            float(sum(not m["seen_by"] for m in seen)),
            "mistakes",
        ),
    ]
    return [
        {"what": w, "limit": lim, "value": v, "unit": u, "ok": v <= lim}
        for w, lim, v, u in rows
    ]


def criteria_table(d: Data) -> str:
    return table(
        ["Criterion", "Limit", "Measured", "Unit", "Result"],
        [
            [
                r["what"],
                f"{r['limit']:g}",
                num(r["value"]),
                r["unit"] or "per 1,000",
                "pass" if r["ok"] else "**fail**",
            ]
            for r in criteria(d)
        ],
    )


def criteria_count(d: Data) -> str:
    rows = criteria(d)
    return f"{sum(r['ok'] for r in rows)} of {len(rows)}"


# --------------------------------------------------------------------------
# The sections


def black_scholes(d: Data) -> str:
    return table(
        ["Note, flat vol", "Exact", "Library", "Gap", "Standard error"],
        [
            [
                f"{r['note']}, {r['vol']:.0%}",
                num(r["exact"], 3),
                num(r["price"], 3),
                num(r["price"] - r["exact"], 3, True),
                num(r["se"], 3),
            ]
            for r in d["black_scholes"]["rows"]
        ],
    )


def degenerate(d: Data) -> str:
    return table(
        ["Case", "Known value", "Library, SLV", "Gap", "Standard error"],
        [
            [
                r["case"],
                num(r["exact"]),
                num(r["price"]),
                num(r["price"] - r["exact"], 2, True),
                num(r["se"]),
            ]
            for r in d["degenerate"]["rows"]
        ],
    )


TERMS = {
    "autocall": "autocall level",
    "protection": "protection",
    "coupon_barrier": "coupon barrier",
}


def slv_pde(d: Data) -> str:
    def label(r):
        terms = ", ".join(f"{TERMS[k]} {v:.0%}" for k, v in r["terms"].items())
        return f"{r['note']}, {terms or 'standard terms'}"

    return table(
        ["Note", "PDE", "Library", "Gap", "Standard error", "Gap / error"],
        [
            [
                label(r),
                num(r["pde"]),
                num(r["price"]),
                num(r["gap"], 2, True),
                num(r["se"]),
                num(r["z"], 1, True),
            ]
            for r in d["slv_pde"]["rows"]
        ],
    )


def repricing(d: Data) -> str:
    rows = []
    for r in d["repricing"]["rows"]:
        cells = [f"{r['kind']} {r['level']:.0%}, {r['t']:.0f} y", num(r["surface"])]
        for model in ("local_vol", "slv"):
            cells.append(num(r[model], 2, True))
            cells.append(
                num(r[model + "_bp"], 0, True) if model + "_bp" in r else "n/a"
            )
        rows.append([*cells, num(r["slv_se"])])
    head = [
        "Vanilla",
        "Surface",
        "LV gap",
        "LV, bp of vol",
        "SLV gap",
        "SLV, bp of vol",
    ]
    return table([*head, "SLV standard error"], rows)


def convergence(d: Data) -> str:
    return table(
        ["Steps a year", "Athena", "Standard error", "Phoenix", "Standard error"],
        [
            [f"{r['steps']}"]
            + [x for n in NOTES for x in (num(r[n]["price"]), num(r[n]["se"]))]
            for r in d["convergence"]["steps"]
        ],
    )


def calibration(d: Data) -> str:
    rows = [
        [r["label"], num(r["athena_move"], 2, True), num(r["phoenix_move"], 2, True)]
        for r in d["calibration"]["rows"][1:]
    ]
    own = d["calibration"]["own_dupire"]
    rows.append(
        [
            "local vol grid filled by the challenger's formula",
            num(own["athena"], 2, True),
            num(own["phoenix"], 2, True),
        ]
    )
    return table(["Calibration changed", "Athena", "Phoenix"], rows)


def dupire_grid(d: Data) -> str:
    x = d["dupire_grid"]
    base = x["rows"][0]
    rows = [
        [r["label"]]
        + [
            num(r[n][k]) if r is base else num(r[n][k] - base[n][k], 2, True)
            for n in NOTES
            for k in ("local_vol", "slv")
        ]
        for r in x["rows"]
    ]
    gaps = [num(x["no_grid"][n] - base[n]["local_vol"], 2, True) for n in NOTES]
    rows.append(["no grid: the formula at every point", gaps[0], "n/a", gaps[1], "n/a"])
    return table(
        ["Local vol grid", "Athena, LV", "Athena, SLV", "Phoenix, LV", "Phoenix, SLV"],
        rows,
    )


def low_strikes(d: Data) -> str:
    x = d["dupire_grid"]
    lines = [(r["label"], r["low_strikes"]) for r in x["rows"]]
    lines.append(("no grid: the formula at every point", x["no_grid"]["low_strikes"]))
    return table(
        ["Local vol grid"]
        + [f"{k}, {t} y" for k in ("Put, bp of vol", "Digital") for t in (1, 2, 3)],
        [
            [name]
            + [num(r["put_bp"], 1, True) for r in rows]
            + [num(r["digital"], 2, True) for r in rows]
            for name, rows in lines
        ],
    )


def dynamics(d: Data) -> str:
    base = next(r for r in d["dynamics"]["mixing"] if r["label"] == "1")
    rows = []
    for r in d["dynamics"]["mixing"] + d["dynamics"]["others"]:
        name = r["label"]
        if name[0].isdigit():
            name = f"vol of vol x {name}" + (" (**the model**)" if name == "1" else "")
        rows.append(
            [name]
            + [x for n in NOTES for x in (num(r[n]), num(r[n] - base[n], 2, True))]
            + [
                " / ".join(num(x, 0, True) for x in r["puts_bp"]),
                mass(r["clamped_mass"]),
            ]
        )
    head = ["Dynamics, vanillas refitted", "Athena", "Move", "Phoenix", "Move"]
    return table([*head, "Puts at 1 / 3 y, bp of vol", "Mass at the cap"], rows)


def rivals(d: Data) -> str:
    price = {r["note"]: r["price"] for r in d["slv_pde"]["rows"] if not r["terms"]}
    lines = [
        ("SLV (the model)", [price[n] for n in NOTES]),
        ("Local vol", [d["local_vol"][n]["library"]["price"] for n in NOTES]),
        ("Heston", [d["heston"][n]["heston"]["price"] for n in NOTES]),
        ("Rough Bergomi", [d["rivals"][n]["rough_bergomi"]["price"] for n in NOTES]),
        (
            "Black-Scholes, at-the-money vol",
            [d["rivals"][n]["black_scholes"] for n in NOTES],
        ),
    ]
    return table(
        ["Model", "Athena", "Against SLV", "Phoenix", "Against SLV"],
        [
            [name]
            + [
                x
                for n, v in zip(NOTES, values)
                for x in (num(v), num(v - price[n], 2, True))
            ]
            for name, values in lines
        ],
    )


def jumps(d: Data) -> str:
    names = {"athena": "Athena", "phoenix": "Phoenix", "put": "Put at 60 %"}
    return with_jumps.table(d["jumps"], names, 2)


def jumps_worst(d: Data) -> str:
    """The largest move of either note under any set of jumps."""
    s = d["jumps"]["summary"]
    return num(max(max(-s[n]["low"], s[n]["high"]) for n in NOTES), 1)


def jumps_noise(d: Data) -> str:
    """Two standard errors of the noisiest of those moves."""
    base, *rows = d["jumps"]["rows"]
    return num(
        2 * max(math.hypot(r[n]["se"], base[n]["se"]) for r in rows for n in NOTES), 1
    )


def forward_smile(d: Data) -> str:
    return table(
        [
            "Strike / forward",
            "Today, 1 year",
            "Local vol, 1 year in 1 year",
            "SLV, 1 year in 1 year",
        ],
        [
            [f"{r['moneyness']:.0%}"]
            + [f"{100 * r[k]:.1f} %" for k in ("today", "local_vol", "slv")]
            for r in d["forward_smile"]["rows"]
        ],
    )


def stochastic_rates(d: Data) -> str:
    x = d["stochastic_rates"]
    return table(
        [
            "Rates (Hull-White on Heston)",
            "Athena",
            "Phoenix",
            "Standard error of the move",
        ],
        [
            [
                f"vol {a['sigma']:.1%}, correlation to equity {a['rho']:+.1f}",
                num(a["move"], 2, True),
                num(b["move"], 2, True),
                num(
                    max(
                        math.hypot(x[n][0]["se"], r["se"])
                        for n, r in zip(NOTES, (a, b))
                    )
                ),
            ]
            for a, b in list(zip(x["athena"], x["phoenix"]))[1:]
        ],
    )


def rates_worst(d: Data) -> str:
    moves = [r["move"] for n in NOTES for r in d["stochastic_rates"][n]]
    return f"{max(abs(x) for x in moves):.1f}"


def end_to_end(d: Data) -> str:
    price = {r["note"]: r for r in d["slv_pde"]["rows"] if not r["terms"]}
    e = d["end_to_end"]
    return table(
        [
            "Note",
            "Challenger alone",
            "Standard error",
            "Library",
            "Standard error",
            "Gap",
        ],
        [
            [
                n,
                num(e[n]["price"]),
                num(e[n]["se"]),
                num(price[n]["price"]),
                num(price[n]["se"]),
                num(price[n]["price"] - e[n]["price"], 2, True),
            ]
            for n in NOTES
        ],
    )


def delta_noise(d: Data) -> str:
    return f"{_delta_noise(d):.0f}"


def slv_gap(d: Data) -> str:
    return num(d["slv_pde"]["max_abs_gap"], 1)


def bs_gap(d: Data) -> str:
    price = next(r["price"] for r in d["slv_pde"]["rows"] if r["note"] == "phoenix")
    return num(d["rivals"]["phoenix"]["black_scholes"] - price, 0)


def athena_low(d: Data) -> str:
    return num(d["reserve"]["athena"]["to_local_vol"], 1)


def phoenix_low(d: Data) -> str:
    return num(d["reserve"]["phoenix"]["to_local_vol"], 1)


def stress_worst(d: Data) -> str:
    return num(max(abs(r["gap"]) for r in d["stress"]["rows"]), 1)


def _old_grid(d: Data) -> Data:
    """The local-vol grid the library made before issue #880."""
    return d["dupire_grid"]["rows"][-1]


def old_grid_notes(d: Data) -> str:
    base, old = d["dupire_grid"]["rows"][0], _old_grid(d)
    low = sorted(base[n][k] - old[n][k] for n in NOTES for k in ("local_vol", "slv"))
    return f"{num(low[0], 1)} to {num(low[-1], 1)}"


def old_grid_put(d: Data) -> str:
    return num(max(-r["put_bp"] for r in _old_grid(d)["low_strikes"]), 0)


def old_grid_digital(d: Data) -> str:
    return num(max(abs(r["digital"]) for r in _old_grid(d)["low_strikes"]), 1)


def listed(d: Data) -> str:
    return str(d["inputs"]["n_slices"] - len(d["inputs"]["slices_past_curve"]))


def slv_pde_phoenix(d: Data) -> str:
    gaps = [r["gap"] for r in d["slv_pde"]["rows"] if r["note"] == "phoenix"]
    return f"{num(min(gaps))} to {num(max(gaps))}"


def vanilla_worst(d: Data) -> str:
    return num(_worst_vanilla(d), 0)


def lv_bias(d: Data) -> str:
    x = d["local_vol"]
    return num(
        max(abs(x[n]["library"]["price"] - x[n]["pde_same_grid"]) for n in NOTES)
    )


def digital_worst(d: Data) -> str:
    return num(_worst_digital(d), 1)


def half_reserve(d: Data) -> str:
    return " and ".join(num(d["reserve"][n]["to_local_vol"] / 2, 1) for n in NOTES)


def rough_gap(d: Data) -> str:
    price = next(r["price"] for r in d["slv_pde"]["rows"] if r["note"] == "athena")
    return num(d["rivals"]["athena"]["rough_bergomi"]["price"] - price, 1)


def greeks(d: Data) -> str:
    g = d["greeks"]
    lines = [
        ("Delta, leverage held", "held"),
        ("Delta, leverage refitted, local vol fixed in strike", "local_vol"),
        ("Delta, leverage refitted, smile moves with the spot", "moneyness"),
        ("Gamma, leverage held", "gamma_held"),
        ("Vega, vols scaled together, per point at the money", "vega"),
    ]
    rows = [[name] + [num(g[n][k], 2, True) for n in NOTES] for name, k in lines]
    s = [g[n]["site"] for n in NOTES]
    rows.append(
        ["Delta of the site, mean of 12 runs"] + [num(x["mean"], 2, True) for x in s]
    )
    rows.append(["Its standard error"] + [num(x["se_of_mean"]) for x in s])
    rows.append(["Deviation of one run"] + [num(x["sd_one_run"]) for x in s])
    return table(
        ["Per 1,000, for +1 % of spot or +1 vol point", "Athena", "Phoenix"], rows
    )


def stress(d: Data) -> str:
    return table(
        [
            "Note and market",
            "PDE",
            "PDE, finer less coarser",
            "Library",
            "Gap",
            "Standard error",
            "Mass at the cap",
        ],
        [
            [
                f"{r['note']}, {r['label']}",
                num(r["pde"]),
                num(r["pde_grid_move"], 2, True),
                num(r["price"]),
                num(r["gap"], 2, True),
                num(r["se"]),
                mass(r["clamped_mass"]),
            ]
            for r in d["stress"]["rows"]
        ],
    )


def mass(x: float) -> str:
    return "0 %" if x < 5e-5 else f"{100 * x:.2f} %"


def stress_past_cap(d: Data) -> str:
    rows = [r for r in d["stress"]["rows"] if r["note"] == "athena"]
    return "; ".join(
        f"{r['label']} ({mass(r['clamped_mass'])})" for r in rows if not r["served"]
    )


def refused(d: Data) -> str:
    rows = d["stress"]["rows"] + d["limit"]["rows"]
    return f"{sum(not r['served'] for r in rows)} of {len(rows)}"


def stress_worst_inside(d: Data) -> str:
    """The largest gap over the markets the site prices."""
    rows = [r for r in d["stress"]["rows"] if r["served"]]
    return num(max(abs(r["gap"]) for r in rows))


def limit_edge(d: Data) -> str:
    """The last vol of vol under the threshold and the first one past it."""
    rows = d["limit"]["rows"]
    k = next(i for i, r in enumerate(rows) if not r["served"])
    a, b = rows[k - 1], rows[k]
    fit = rows[0]["xi"]
    return (
        f"The model breaks between a vol of vol of {num(a['xi'], 1)} and {num(b['xi'], 1)}, "
        f"{num(a['xi'] / fit, 1)} to {num(b['xi'] / fit, 1)} times the fit. At {mass(a['clamped_mass'])} "
        f"of mass at the cap the put is right to {num(abs(a['put_bp']), 0)} basis points of vol; at "
        f"{mass(b['clamped_mass'])} it is wrong by {num(abs(b['put_bp']), 0)}."
    )


def limit_steps(d: Data) -> str:
    x = d["limit"]
    rows = [
        [f"library, {r['steps']} steps a year", num(r["price"]), num(r["se"])]
        for r in x["steps"]
    ]
    rows += [
        ["PDE, usual grid", num(x["grids"][0]), "0"],
        ["PDE, finer grid", num(x["grids"][1]), "0"],
    ]
    return table(["Athena at a vol of vol of 3", "Price", "Standard error"], rows)


def limit(d: Data) -> str:
    head = [
        "Vol of vol",
        "Feller ratio",
        "Mass at the leverage cap",
        "3-year put, bp of vol",
    ]
    return table(
        [*head, "Athena, PDE", "Athena, library", "Standard error"],
        [
            [
                num(r["xi"]) + (" (the fit)" if i == 0 else ""),
                num(r["feller"], 3),
                mass(r["clamped_mass"]),
                num(r["put_bp"], 0, True),
                num(r["pde"]),
                num(r["price"]),
                num(r["se"]),
            ]
            for i, r in enumerate(d["limit"]["rows"])
        ],
    )


CHECKS = {
    "forward": "forward",
    "heston": "Heston by PDE",
    "coarse": "Heston at 12 steps",
    "slv": "SLV by PDE",
    "vanillas": "vanillas",
    "end_to_end": "end to end",
}


def _planted_moves(d: Data, m: Data) -> List[float]:
    """What the mistake does to each note: the end-to-end rows share their
    reference and their random numbers, so their difference is the price's."""

    def gaps(x):
        return {r["what"]: r["gap"] for r in x["rows"] if r["check"] == "end_to_end"}

    right, wrong = gaps(d["planted"]["mistakes"][0]), gaps(m)
    return [wrong[n] - right[n] for n in NOTES]


def planted(d: Data) -> str:
    rows = []
    for m in d["planted"]["mistakes"][1:]:
        moves = [num(x, 2, True) for x in _planted_moves(d, m)]
        seen = ", ".join(v for k, v in CHECKS.items() if k in m["seen_by"])
        rows.append([f"{m['mistake']}. {m['label']}", *moves, seen or "**nothing**"])
    return table(["Mistake", "Athena moves by", "Phoenix moves by", "Seen by"], rows)


def planted_unseen_move(d: Data) -> str:
    unseen = [m for m in d["planted"]["mistakes"][1:] if not m["seen_by"]]
    return f"{max(abs(x) for m in unseen for x in _planted_moves(d, m)):.2f}"


def planted_alarms(d: Data) -> str:
    rows = d["planted"]["mistakes"][0]["rows"]
    return f"{sum(r['seen'] for r in rows)} of {len(rows)}"


def planted_count(d: Data) -> str:
    rows = [m for m in d["planted"]["mistakes"] if m["mistake"]]
    return f"{sum(bool(m['seen_by']) for m in rows)} of {len(rows)}"


def reserve(d: Data) -> str:
    r = d["reserve"]
    lines = [
        ("Value of the model", "fair", False),
        ("Lowest of the alternatives", "low", False),
        ("Highest of the alternatives", "high", False),
        ("90 % point, holder of the note", "holder_point", False),
        ("90 % point, issuer of the note", "issuer_point", False),
        ("Reserve, holder, 90 % of this set", "holder_reserve", False),
        ("Reserve, issuer, 90 % of this set", "issuer_reserve", False),
        (
            "**Reserve, holder, all the way to local vol (recommended)**",
            "to_local_vol",
            True,
        ),
    ]
    return table(
        ["Per 1,000", "Athena", "Phoenix"],
        [
            [name] + [f"**{num(r[n][k])}**" if bold else num(r[n][k]) for n in NOTES]
            for name, k, bold in lines
        ],
    )


def stress_refused_gap(d: Data) -> str:
    """The widest gap in the markets the site refuses."""
    return num(max(abs(r["gap"]) for r in d["stress"]["rows"] if not r["served"]), 1)


def end_to_end_gap(d: Data) -> str:
    price = {r["note"]: r["price"] for r in d["slv_pde"]["rows"] if not r["terms"]}
    return num(max(abs(price[n] - d["end_to_end"][n]["price"]) for n in NOTES))


def moved_spot(d: Data) -> str:
    label = {0.7: "down 30 %", 1.0: "unchanged", 1.2: "up 20 %"}
    return table(
        [
            "Spot",
            "Mass at the cap",
            "Maturity",
            "Vol under local vol",
            "SLV, bp of vol",
        ],
        [
            [
                label[r["factor"]],
                mass(r["clamped_mass"]),
                f"{q['t']:.0f} y",
                f"{100 * q['vol']:.1f} %",
                num(q["bp"], 0, True),
            ]
            for r in d["moved_spot"]["rows"]
            for q in r["puts"]
        ],
    )

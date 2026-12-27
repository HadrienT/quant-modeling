#!/usr/bin/env python3
"""Generate the ISDA SIMM parameters from their data files.

Usage:
    python3 scripts/gen_simm_parameters.py [--check]

Every src/risk/simm_parameters/isda-simm-<version>.json becomes one
`ParameterSet` (risk/simm_parameters.hpp) of src/risk/simm_parameters.cpp.
ISDA recalibrates SIMM regularly (Gregory, The xVA Challenge, §9.4.4): a new
version is a new JSON file next to the others and a rerun of this script. The
older ones stay, so that a margin computed under them can be computed again.
Which one is used when none is named is `default_version`, in the header: not
decided here. Nothing is read from disk at run time.

With --check, writes nothing and exits 1 when the committed source is not the
one the data files give (api/tests/test_simm_parameters.py runs it).
"""

import json
import math
import sys
from fractions import Fraction
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "src/risk/simm_parameters"
SOURCE = ROOT / "src/risk/simm_parameters.cpp"

GROUPS = (
    "regular_well_traded",
    "regular_less_traded",
    "low_volatility",
    "high_volatility",
)
RISK_CLASSES = [
    "interest_rate",
    "credit_qualifying",
    "credit_non_qualifying",
    "equity",
    "commodity",
    "fx",
]


def literal(x) -> str:
    """A C++ double literal that parses to the same double as the JSON value.

    A fraction "a/b" is written as the division a.0 / b.0, which the compiler
    folds exactly as it did for the hand-written constant.
    """
    if isinstance(x, str):
        f = Fraction(x)
        return f"{float(f.numerator)!r} / {float(f.denominator)!r}"
    return repr(float(x))


def row(values) -> str:
    return ", ".join(literal(v) for v in values)


def millions(values) -> str:
    return ", ".join(f"{literal(v)} * 1e6" for v in values)


def text(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def names(values) -> str:
    return "{" + ", ".join(text(v) for v in values) + "}"


def figure_of(key: str) -> str | None:
    """What a key of the data file holds, by its name."""
    positive = ("risk_weight", "concentration_threshold", "historical_volatility_ratio")
    if any(part in key for part in positive) or key == "years":
        return "positive"
    return "correlation" if "correlation" in key else None


def check_figure(x, name: str, figure: str) -> None:
    if isinstance(x, list):
        for i, child in enumerate(x):
            check_figure(child, f"{name}[{i}]", figure)
        return
    try:
        v = float(Fraction(x)) if isinstance(x, str) else float(x)
    except (TypeError, ValueError, ZeroDivisionError):
        raise ValueError(f"{name}: not a number: {x!r}") from None
    if figure == "positive" and not (math.isfinite(v) and v > 0.0):
        raise ValueError(f"{name}: must be finite and > 0, not {x}")
    if figure == "correlation" and not -1.0 <= v <= 1.0:
        raise ValueError(f"{name}: must be a correlation, in [-1, 1], not {x}")


def check_figures(node: dict, path: str = "", inherited: str | None = None) -> None:
    """Every figure can be computed with: a threshold or a ratio of 0 divides,
    a NaN (which json reads) goes through to the margin (#871). A figure's kind
    is that of the nearest key above it that says one. The checks of
    bindings/python/bind_simm.cpp, for the parameters a caller gives."""
    for key, child in node.items():
        name = f"{path}.{key}" if path else key
        own = figure_of(key)
        figure = own or inherited
        if isinstance(child, dict):
            check_figures(child, name, figure)
        elif own or (figure and key in ("value", "values", "matrix")):
            check_figure(child, name, figure)


def square(node: dict, n: int, unit_diagonal: bool = True) -> list:
    """The matrix of a node, checked: a cell shifted by the extraction of the
    PDF breaks the symmetry."""
    m = node["matrix"]
    where = node["paragraph"]
    if len(m) != n or any(len(r) != n for r in m):
        raise ValueError(f"{where}: the matrix must be {n} x {n}")
    for k in range(n):
        if unit_diagonal and m[k][k] != 1.0:
            raise ValueError(f"{where}: the diagonal must be 1")
        if any(m[k][l] != m[l][k] for l in range(n)):
            raise ValueError(f"{where}: the matrix must be symmetric")
    return m


def version_key(data: dict) -> tuple:
    return tuple(int(p) for p in data["version"].replace("+", ".").split("."))


def render_rates(ir: dict) -> list[str]:
    years = ir["vertices"]["years"]
    n = len(years)
    if n != 12:
        raise ValueError("risk/simm_parameters.hpp has 12 vertices")
    groups = ir["currency_groups"]
    out = [
        "                RatesParameters{",
        f"                    // Vertices ({ir['vertices']['paragraph']}): {', '.join(ir['vertices']['labels'])}.",
        f"                    {{{row(years)}}},",
        f"                    // Correlations between vertices ({ir['correlation']['paragraph']}).",
        "                    {{",
    ]
    out += [
        f"                        {{{row(r)}}}," for r in square(ir["correlation"], n)
    ]
    out += [
        "                    }},",
        f"                    {literal(ir['vega_risk_weight']['value'])}, // VRW ({ir['vega_risk_weight']['paragraph']})",
        f"                    {literal(ir['historical_volatility_ratio']['value'])}, // HVR ({ir['historical_volatility_ratio']['paragraph']})",
        f"                    // Per currency group: {groups['paragraph']}.",
        "                    {{",
    ]
    for name in GROUPS:
        g = groups[name]
        if len(g["risk_weight"]) != n:
            raise ValueError(f"{name}: one risk weight per vertex")
        out += [
            f"                        // {g['table']}: {', '.join(g['currencies'])}.",
            f"                        {{{{{row(g['risk_weight'])}}},",
            f"                         {millions([g['delta_concentration_threshold_usd_mm_per_bp']])},",
            f"                         {millions([g['vega_concentration_threshold_usd_mm']])}}},",
        ]
    out += ["                    }},", "                    {{"]
    out += [
        f"                        {names(groups[name]['currencies'])},"
        for name in GROUPS[:3]
    ]
    out += ["                    }}},"]
    return out


def render_buckets(label: str, c: dict) -> list[str]:
    n = c["buckets"]
    size = n + (1 if c["residual"] else 0)

    def per_bucket(key: str, default=None) -> dict:
        node = c.get(key, default)
        if len(node["values"]) != size:
            raise ValueError(f"{label}.{key}: {size} values, one per bucket")
        return node

    one = {"paragraph": "one name is one risk factor", "values": [1.0] * size}
    pad = " " * 24
    out = [
        f"{pad[4:]}// {label}",
        f"{pad[4:]}BucketedParameters{{",
        f"{pad}{n}, {'true' if c['residual'] else 'false'},",
    ]
    for key, render, default in (
        ("risk_weight", row, None),
        ("vega_risk_weight", row, None),
        ("delta_concentration_threshold_usd_mm", millions, None),
        ("vega_concentration_threshold_usd_mm", millions, None),
        ("same_name_correlation", row, one),
        ("other_name_correlation", row, None),
    ):
        node = per_bucket(key, default)
        out += [
            f"{pad}// {key} ({node['paragraph']})",
            f"{pad}{{{render(node['values'])}}},",
        ]
    gamma = c["bucket_correlation"]
    out += [f"{pad}// bucket_correlation ({gamma['paragraph']})", f"{pad}{{"]
    out += [f"{pad}    {{{row(r)}}}," for r in square(gamma, n)]
    out += [f"{pad}}},"]
    hvr = c.get("historical_volatility_ratio", {"paragraph": "none", "value": 1.0})
    out += [f"{pad}{literal(hvr['value'])}}}, // HVR ({hvr['paragraph']})"]
    return out


def render_portfolio(data: dict) -> list[str]:
    if "credit_qualifying" not in data:
        return ["                std::nullopt,"]
    r = data["interest_rate_portfolio"]
    fx = data["fx"]
    base = data["base_correlation"]
    psi = data["risk_class_correlation"]
    if psi["order"] != RISK_CLASSES:
        raise ValueError("risk_class_correlation: unexpected order")
    pad = " " * 20

    def scalar(node: dict, what: str, comma: str = ",") -> str:
        return f"{literal(node['value'])}{comma} // {what} ({node['paragraph']})"

    def two(node: dict) -> str:
        return ", ".join(f"{{{row(v)}}}" for v in square(node, 2, False))

    out = [
        "                PortfolioParameters{",
        f"{pad}RatesPortfolioParameters{{",
        f"{pad}    {scalar(r['inflation_risk_weight'], 'inflation risk weight')}",
        f"{pad}    {scalar(r['cross_currency_basis_risk_weight'], 'cross-currency basis risk weight')}",
        f"{pad}    {scalar(r['sub_curve_correlation'], 'between sub-curves')}",
        f"{pad}    {scalar(r['inflation_correlation'], 'inflation and any yield')}",
        f"{pad}    {scalar(r['cross_currency_basis_correlation'], 'cross-currency basis and any yield')}",
        f"{pad}    {scalar(r['currency_correlation'], 'between currencies', '},')}",
    ]
    out += render_buckets("credit_qualifying", data["credit_qualifying"])
    out += [
        f"{pad}{scalar(base['risk_weight'], 'base correlation risk weight')}",
        f"{pad}{scalar(base['correlation'], 'between index families')}",
    ]
    out += render_buckets("credit_non_qualifying", data["credit_non_qualifying"])
    out += render_buckets("equity", data["equity"])
    out += render_buckets("commodity", data["commodity"])
    vega = fx["vega_concentration_threshold_usd_mm"]
    regular = fx["correlation_regular_calculation_currency"]
    high = fx["correlation_high_calculation_currency"]
    out += [
        f"{pad}FxParameters{{",
        f"{pad}    // High volatility ({fx['high_volatility']['paragraph']})",
        f"{pad}    {names(fx['high_volatility']['currencies'])},",
        f"{pad}    // Risk weights ({fx['risk_weight']['paragraph']})",
        f"{pad}    {{{{{two(fx['risk_weight'])}}}}},",
        f"{pad}    {scalar(fx['historical_volatility_ratio'], 'HVR')}",
        f"{pad}    {scalar(fx['vega_risk_weight'], 'VRW')}",
        f"{pad}    // Correlations ({regular['paragraph']}; {high['paragraph']})",
        f"{pad}    {{{{{{{{{two(regular)}}}}}, {{{{{two(high)}}}}}}}}},",
        f"{pad}    {scalar(fx['vega_correlation'], 'volatilities and curvatures')}",
        f"{pad}    // Categories 1 and 2 ({fx['categories']['paragraph']})",
        f"{pad}    {{{{{names(fx['categories']['category_1'])}, {names(fx['categories']['category_2'])}}}}},",
        f"{pad}    // Delta thresholds ({fx['delta_concentration_threshold_usd_mm']['paragraph']})",
        f"{pad}    {{{millions(fx['delta_concentration_threshold_usd_mm']['values'])}}},",
        f"{pad}    // Vega thresholds ({vega['paragraph']})",
        f"{pad}    {{{{{', '.join('{' + millions(v) + '}' for v in square(vega, 3, False))}}}}}}},",
        f"{pad}// Between risk classes ({psi['paragraph']}): {', '.join(RISK_CLASSES)}",
        f"{pad}{{{{",
    ]
    out += [f"{pad}    {{{row(v)}}}," for v in square(psi, len(RISK_CLASSES))]
    out += [f"{pad}}}}}}},"]
    return out


def render(sets: list[dict]) -> str:
    out = [
        "// AUTO-GENERATED by scripts/gen_simm_parameters.py from the data files of",
        "// src/risk/simm_parameters/ -- do not edit. A new ISDA version is a new file.",
        "",
        '#include "quantModeling/risk/simm_parameters.hpp"',
        "",
        "// clang-format off",
        "namespace quantModeling::simm",
        "{",
        "    const std::vector<ParameterSet> &parameter_sets()",
        "    {",
        "        static const std::vector<ParameterSet> sets = {",
    ]
    for data in sets:
        out += [
            f"            // {data['methodology']} {data['version']}",
            "            ParameterSet{",
            f"                {text(data['version'])},",
            f"                {text(data['effective_date'])},",
            f"                {text(data['calibration'])},",
            f"                {text(data['source'])},",
        ]
        out += render_rates(data["interest_rate"])
        out += render_portfolio(data)
        out += ["            },"]
    out += [
        "        };",
        "        return sets;",
        "    }",
        "} // namespace quantModeling::simm",
        "// clang-format on",
        "",
    ]
    return "\n".join(out)


def main() -> int:
    files = sorted(DATA.glob("isda-simm-*.json"))
    sets = [json.loads(f.read_text(encoding="utf-8")) for f in files]
    for f, data in zip(files, sets):
        if f.name != f"isda-simm-{data['version']}.json":
            raise ValueError(f"{f.name} holds version {data['version']}")
        check_figures(data)
    generated = render(sorted(sets, key=version_key))
    if "--check" in sys.argv:
        if not SOURCE.exists() or SOURCE.read_text(encoding="utf-8") != generated:
            print(f"{SOURCE} is stale: run python3 scripts/gen_simm_parameters.py")
            return 1
        return 0
    SOURCE.write_text(generated, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())

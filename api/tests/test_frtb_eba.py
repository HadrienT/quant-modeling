"""The sensitivities-based method against the EBA's 2025 benchmarking exercise.

Annex X of the benchmarking standards gives the banks 387 portfolios as net
sensitivities and curvature results, so nothing has to be priced; the EBA's
report gives, for 386 of them, the distribution of the banks' charges in the
high correlation scenario. Every row must match the median to the unit the
report prints, or be listed below with our figure and the cause of the gap
(blueprint/wp/37-frtb-sa.md, "The EBA's portfolios"). Nothing is tuned: a new
gap is to be explained from the text, not absorbed.
"""

import json
from pathlib import Path

import pytest
import quantmodeling as qm

DATA = json.loads(
    (Path(__file__).parent / "data" / "frtb_eba_2025.json").read_text("utf-8")
)
#: The two ERM II currencies of the exercise: Bulgaria joined the euro area on
#: 2026-01-01, after it (bands: WP 37, "Readings").
BANDS = {"DKK": 0.0225, "BGN": 0.15}
#: Half a unit, the rounding of the report, and that of an average of two.
ROUNDING = 0.5001

_VEGA_FLAT = """The published median multiplies the vega of inflation or of the
basis by the delta correlation of 40 % or 0 %. MAR21.93 and Art. 325ay(1) give
GIRR vega the option and residual maturities only."""
_ERM = """The banks give the Danish krone the full interest rate weights;
Art. 325bd(5a) counts an ERM II currency as liquid, hence divided by sqrt(2).
Without that division ours is 1047.8 and 2.9, the lower quartile of 54 and the
median of 56. In 54 some banks also report delta plus vega (1048 + 3525 = 4573)
in both rows. The EBA's paragraph 93 names both portfolios as inconsistent."""
_INDEX = """The banks read the rating factor of Art. 325aj(c) and (d) in three
ways for the index buckets 19 and 20: always (the text, ours), only between the
two of them, never (as in MAR21.57(1)). The three readings give 2036, 2040 and
2111 in N040, 2586, 2667 and 2721 in N041, 1302, 1222 and 988 in N059, 25297,
26000 and 26120 in N099, 18423, 19166 and 19327 in N100."""
_INDEX_PARTLY = """The index buckets again (as N099 and N100, whose positions they
contain); ours is the lower quartile, no single reading gives the median."""
_INDEX_NAMES = """Two names of one index bucket. Ours, at 80 % (Art. 325ai(1)), is
the lower quartile, the maximum is 35 %; the banks at the median are at neither."""
_AVERAGE = """The median is the average of two groups of banks, ours being the
lower one (the lower quartile); the upper one's reading was not identified."""

#: Rows whose published median is not ours: our figure and the cause.
GAPS = {
    ("G040", "GIRR", "VEGA"): (250.0, _VEGA_FLAT),
    ("G041", "GIRR", "VEGA"): (0.0, _VEGA_FLAT),
    ("G045", "GIRR", "VEGA"): (3524.7, _VEGA_FLAT),
    ("G054", "GIRR", "VEGA"): (3524.7, _VEGA_FLAT),
    ("G054", "GIRR", "DELTA"): (1049.3, _ERM),
    ("G056", "GIRR", "DELTA"): (2.4, _ERM),
    ("N040", "CSR_NON_SEC", "DELTA"): (2036.5, _INDEX),
    ("N041", "CSR_NON_SEC", "DELTA"): (2585.5, _INDEX),
    ("N059", "CSR_NON_SEC", "VEGA"): (1301.7, _INDEX),
    ("N099", "CSR_NON_SEC", "CURVATURE"): (25296.9, _INDEX),
    ("N100", "CSR_NON_SEC", "CURVATURE"): (18423.1, _INDEX),
    ("N103", "CSR_NON_SEC", "CURVATURE"): (56189.7, _INDEX_PARTLY),
    ("N104", "CSR_NON_SEC", "CURVATURE"): (56189.7, _INDEX_PARTLY),
    ("N087", "CSR_NON_SEC", "CURVATURE"): (15321.2, _INDEX_NAMES),
    ("N088", "CSR_NON_SEC", "CURVATURE"): (6741.3, _INDEX_NAMES),
    ("C080", "COMMODITY", "CURVATURE"): (45980.2, _AVERAGE),
    ("C081", "COMMODITY", "CURVATURE"): (45980.2, _AVERAGE),
    ("F022", "FX", "CURVATURE"): (62891.5, _AVERAGE),
    ("F023", "FX", "CURVATURE"): (62891.5, _AVERAGE),
}


def charge(row: dict) -> float:
    positions = [dict(DATA["instruments"][i]) for i in row["instruments"]]
    # The annex has an FX curvature bucket for the euro itself: the exercise
    # does not reveal the reporting currency there, and it plays no part.
    euro_bucket = row["risk_class"] == "FX" and row["measure"] == "CURVATURE"
    if row["measure"] == "CURVATURE":
        for p in positions:
            del p["measure"]
    result = qm.frtb_sbm_capital(
        [] if row["measure"] == "CURVATURE" else positions,
        positions if row["measure"] == "CURVATURE" else [],
        "EU",
        "USD" if euro_bucket else "EUR",
        BANDS,
    )
    classes = result["scenarios"]["HIGH"]["classes"]
    return classes[row["risk_class"]][row["measure"]]["value"]


@pytest.mark.parametrize(
    "row",
    DATA["rows"],
    ids=lambda r: f"{r['portfolio']}-{r['risk_class']}-{r['measure']}",
)
def test_median_or_explained_gap(row):
    ours, published = charge(row), row["published"]
    gap = GAPS.get((row["portfolio"], row["risk_class"], row["measure"]))
    if gap is None:
        assert ours == pytest.approx(published["median"], abs=ROUNDING)
        return
    figure, cause = gap
    assert ours == pytest.approx(figure, abs=0.05), cause
    assert abs(ours - published["median"]) > ROUNDING  # else drop it from GAPS


def test_every_gap_is_a_row():
    rows = {(r["portfolio"], r["risk_class"], r["measure"]) for r in DATA["rows"]}
    assert GAPS.keys() <= rows

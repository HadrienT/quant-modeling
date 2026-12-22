"""The sensitivities-based method against the EBA's 2025 benchmarking exercise.

Annex X of the benchmarking standards gives the banks 387 portfolios as net
sensitivities and curvature results, so nothing has to be priced; the EBA's
report gives, for 386 of them, the distribution of the banks' charges in the
high correlation scenario. Every row must match the median to the unit the
report prints, or be listed below with our figure and the cause of the gap
(blueprint/wp/37-frtb-sa.md, "The EBA's portfolios"). Nothing is tuned: a new
gap is to be explained from the text, not absorbed. The causes say what the
figures are consistent with: the EBA does not give the banks' own.

158 of the 393 rows hold one instrument and test a weight more than an
aggregation; 16 medians are zero; a row has 8 to 10 banks.

Source of the figures: © EBA, see data/frtb_eba_2025.NOTICE.
"""

import json
from math import sqrt
from pathlib import Path

import frtb_reference as reference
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
GIRR vega the option and residual maturities only. With the other reading
(girr_vega_delta_correlation) ours is the median."""
_ERM = """Consistent with full interest rate weights for the Danish krone, as
in the CRR before CRR3: Art. 325bd(5a), which counts the ERM II currencies as
liquid, hence divided by sqrt(2), was inserted by Regulation (EU) 2024/1623.
Without that division ours is 1047.8 and 2.9, the lower quartile of 54 and the
median of 56. In 54 some banks also report delta plus vega (1048 + 3525 = 4573)
in both rows. The EBA's paragraph 93 names both portfolios as inconsistent."""
_INDEX = """The rating factor of Art. 325aj for the index buckets 19 and 20,
which the CRR had none of before CRR3. The figures are consistent with three
readings: always, by the quality in the bucket's name (the text, ours), only
between the two of them, never (as in MAR21.57(1)). They give 2036, 2040 and
2111 in N040, 2586, 2667 and 2721 in N041, 1302, 1222 and 988 in N059, 25297,
26000 and 26120 in N099, 18423, 19166 and 19327 in N100."""
_INDEX_PARTLY = """The index buckets again (as N099 and N100, whose positions they
contain); ours is the lower quartile, no single reading gives the median."""
_INDEX_NAMES = """Two names of one index bucket. Ours, at 80 % (Art. 325ai(1)), is
the lower quartile; the maximum is what 35 % gives, the only figure of the CRR
before CRR3. The banks at the median are at neither."""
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


def positions_of(row: dict) -> list:
    return [dict(DATA["instruments"][i]) for i in row["instruments"]]


def reporting_currency(row: dict) -> str:
    """EUR, but for FX curvature: the annex has a bucket for the euro there, and
    a reporting currency has none. USD, which the annex's positions leave free,
    plays no other part: curvature results are given, not weighted."""
    fx_curvature = row["risk_class"] == "FX" and row["measure"] == "CURVATURE"
    return "USD" if fx_curvature else "EUR"


def charge(row: dict, **readings) -> float:
    positions = positions_of(row)
    if row["measure"] == "CURVATURE":
        for p in positions:
            del p["measure"]
    result = qm.frtb_sbm_capital(
        [] if row["measure"] == "CURVATURE" else positions,
        positions if row["measure"] == "CURVATURE" else [],
        rules="EU",
        reporting_currency=reporting_currency(row),
        erm2_bands=BANDS,
        **readings,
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


def test_the_other_reading_of_the_vega_of_inflation_and_basis():
    """It turns the four gaps of cause A into matches and loses none: known when
    the option was added, and no reason by itself to change the default."""
    matched = {
        (r["portfolio"], r["risk_class"], r["measure"])
        for r in DATA["rows"]
        if charge(r, girr_vega_delta_correlation=True)
        == pytest.approx(r["published"]["median"], abs=ROUNDING)
    }
    assert len(matched) == len(DATA["rows"]) - len(GAPS) + 4
    assert GAPS.keys() & matched == {k for k in GAPS if k[2] == "VEGA"} - {
        ("N059", "CSR_NON_SEC", "VEGA")
    }


# The CRR as Regulation (EU) 2019/876 left it, before Regulation (EU) 2024/1623.


def _one_name_correlation(cls, bucket, same_name, eu, now=reference.name_rho):
    """Old Art. 325ai(1): 35 % between two names, in every bucket."""
    if cls == "CSR_NON_SEC":
        return 1.0 if same_name else 0.35
    return now(cls, bucket, same_name, eu)


def _half_with_an_index(cls, b, c, eu, now=reference.gamma):
    """Old Art. 325aj: 50 % unless the two buckets are both of steps 1 to 3 or
    both of steps 4 to 6, and the index buckets have neither."""
    if cls != "CSR_NON_SEC" or b == c or not {b, c} & {"19", "20"} or "18" in (b, c):
        return now(cls, b, c, eu)
    (_, i, _), (_, j, _) = (reference.CSR_BUCKETS["EU"][x] for x in sorted((b, c)))
    i, j = sorted((i, j))
    sector = 1.0 if i == j else reference.CSR_SECTOR_GAMMA[i][j - i - 1] / 100
    return 0.5 * sector


def _full_flat_weights(cls, measure, bucket, key, eu, rep, now=reference.risk_weight):
    """Old Art. 325ae(3): divided by sqrt(2), "the risk weights of the risk-free
    rate risk factors", hence not those of inflation and of the basis."""
    weight = now(cls, measure, bucket, key, eu, rep)
    if cls == "GIRR" and measure == "DELTA" and key[0] != "YIELD":
        return reference.GIRR_RW_FLAT
    return weight


@pytest.mark.parametrize(
    "portfolio, statistic, function, replacement",
    [
        ("G011", "max", "risk_weight", _full_flat_weights),
        ("G012", "max", "risk_weight", _full_flat_weights),
        ("G033", "min", "risk_weight", _full_flat_weights),
        ("G055", "max", "risk_weight", _full_flat_weights),
        ("N029", "max", "name_rho", _one_name_correlation),
        ("N030", "max", "name_rho", _one_name_correlation),
        ("N031", "max", "name_rho", _one_name_correlation),
        ("N050", "max", "name_rho", _one_name_correlation),
        ("N051", "max", "name_rho", _one_name_correlation),
        ("N087", "max", "name_rho", _one_name_correlation),
        ("N088", "max", "name_rho", _one_name_correlation),
        ("N035", "max", "gamma", _half_with_an_index),
        ("N038", "min", "gamma", _half_with_an_index),
        ("N056", "max", "gamma", _half_with_an_index),
        ("N094", "p25", "gamma", _half_with_an_index),
    ],
)
def test_figures_that_the_text_before_crr3_gives(
    monkeypatch, portfolio, statistic, function, replacement
):
    """Figures away from the median that one superseded passage reproduces to the
    unit and today's text does not: some banks may still have used it."""
    (row,) = (r for r in DATA["rows"] if r["portfolio"] == portfolio)
    monkeypatch.setattr(reference, "ERM_II_BANDS", BANDS)
    monkeypatch.setattr(reference, "EU_INFLATION_AND_BASIS_VEGA", True)

    def value():
        positions = positions_of(row)
        for p in positions:
            p["cvr_up"], p["cvr_down"] = p.get("up"), p.get("down")
        classes = reference.sbm(positions, "EU", reporting_currency(row))["scenarios"]
        return classes["HIGH"][row["risk_class"]][row["measure"]]

    published = pytest.approx(row["published"][statistic], abs=ROUNDING)
    assert value() != published
    monkeypatch.setattr(reference, function, replacement)
    assert value() == published

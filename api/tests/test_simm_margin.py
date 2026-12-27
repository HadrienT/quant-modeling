"""The SIMM of a portfolio from Python (WP 38). The formulas are tested in
C++ (tests/testSimmPortfolio.cpp); here, the reading of the rows."""

import json
from pathlib import Path

import pytest

qm = pytest.importorskip("quantmodeling")

VERSION = "2.9+2606"


def row(**fields) -> dict:
    return {
        "ProductClass": "Equity",
        "RiskType": "Risk_Equity",
        "Qualifier": "SPX",
        "Bucket": "11",
        "Label1": "",
        "Label2": None,
        "Amount": 900.0,
        "AmountCurrency": "EUR",
        "AmountUSD": 1000.0,
        **fields,
    }


def test_a_margin_comes_back_by_product_class_risk_class_and_type():
    m = qm.simm_margin([row()], "USD", VERSION, "collect")
    assert (m["version"], m["calculation_currency"]) == (VERSION, "USD")
    assert m["side"] == "collect"
    equity = m["product_classes"]["Equity"]
    assert equity["risk_classes"]["Equity"]["delta"] == pytest.approx(16_000)
    assert equity["simm"] == m["simm"] == m["total"] == pytest.approx(16_000)
    assert set(m["product_classes"]) == {"RatesFX", "Credit", "Equity", "Commodity"}
    assert set(equity["risk_classes"]) == {
        "Rates", "CreditQ", "CreditNonQ", "Equity", "Commodity", "FX",
    }  # fmt: skip


@pytest.mark.parametrize(
    "fields, why",
    [
        ({"Bucket": "13"}, "row 1: Risk_Equity: unknown bucket '13'"),
        ({"RiskType": "Risk_Eq"}, "unknown risk type"),
        ({"AmountUSD": None}, "needs its value in USD"),
        ({"Amount": None, "AmountUSD": None}, "no amount"),
        ({"Amout": 1.0}, "unknown column 'Amout'"),
        ({"Amount": -900.0}, "have opposite signs"),
        ({"AmountCurrency": "USD"}, "should be the same"),
        ({"AmountCurrency": "UDS"}, "unknown currency of the amount 'UDS'"),
    ],
)
def test_a_row_the_methodology_does_not_describe_is_refused(fields, why):
    with pytest.raises(RuntimeError) as error:
        qm.simm_margin([row(**fields)], "USD", VERSION, "collect")
    assert why in str(error.value)


def test_the_version_and_the_side_have_to_be_named():
    with pytest.raises(TypeError):
        qm.simm_margin([row()], "USD")
    with pytest.raises(TypeError):
        qm.simm_margin([row()], "USD", VERSION)
    with pytest.raises(RuntimeError, match="'collect' or 'post', not 'received'"):
        qm.simm_margin([row()], "USD", VERSION, "received")


def test_a_long_option_is_collected_on_and_not_posted_on():
    option = row(
        RiskType="Risk_EquityVol", Label1="1m", Amount=1e5, AmountCurrency="USD", AmountUSD=1e5
    )  # fmt: skip
    collected, posted = (
        qm.simm_margin([option], "USD", VERSION, side) for side in ("collect", "post")
    )
    assert posted["side"] == "post"
    assert collected["total"] == pytest.approx(5.92e6, rel=1e-3)
    assert posted["total"] == pytest.approx(0.560e6, rel=1e-3)


# ── A version the caller holds ──────────────────────────────────────────────

DATA = Path(__file__).resolve().parents[2] / "src/risk/simm_parameters"


def published() -> dict:
    return json.loads((DATA / f"isda-simm-{VERSION}.json").read_text())


def one_row_of_each_class() -> list[dict]:
    usd = {"AmountCurrency": "USD"}
    rates = {"ProductClass": "RatesFX", "Bucket": "", **usd}
    return [
        row(**usd, Amount=1000.0),
        row(**usd, Amount=-3e6, AmountUSD=-3e6, Qualifier="NKY"),
        row(**usd, RiskType="Risk_EquityVol", Label1="3m", Amount=1000.0),
        row(**rates, RiskType="Risk_IRCurve", Qualifier="USD", Label1="10y", Label2="OIS",
            Amount=1000.0),
        row(**rates, RiskType="Risk_IRCurve", Qualifier="JPY", Label1="2y", Label2="OIS",
            Amount=1000.0),
        row(**rates, RiskType="Risk_IRVol", Qualifier="EUR", Label1="5y", Amount=1000.0),
        row(**rates, RiskType="Risk_FX", Qualifier="EUR", Amount=1000.0),
        row(**rates, RiskType="Risk_FXVol", Qualifier="EURTRY", Label1="1y", Amount=1000.0),
        row(**usd, ProductClass="Commodity", RiskType="Risk_Commodity", Qualifier="Oil", Bucket="2",
            Amount=1000.0),
        row(**usd, ProductClass="Credit", RiskType="Risk_CreditQ", Qualifier="A", Bucket="3",
            Label1="5y", Amount=1000.0),
        row(**usd, ProductClass="Credit", RiskType="Risk_BaseCorr", Qualifier="CDX IG", Bucket="",
            Amount=1000.0),
        row(**usd, ProductClass="Credit", RiskType="Risk_CreditNonQ", Qualifier="B", Bucket="1",
            Label1="5y", Label2="G", Amount=1000.0),
    ]  # fmt: skip


@pytest.mark.parametrize("side", ["collect", "post"])
def test_a_version_given_by_the_caller_is_the_library_s_own_to_the_bit(side):
    rows = one_row_of_each_class()
    own = qm.simm_margin(rows, "USD", VERSION, side)
    assert qm.simm_margin(rows, "USD", VERSION, side, published()) == own
    assert all(p["simm"] > 0.0 for p in own["product_classes"].values())


def test_the_figures_given_are_the_ones_used():
    given = published()
    given["equity"]["risk_weight"]["values"][10] *= 2
    m = qm.simm_margin([row()], "USD", VERSION, "collect", given)
    assert m["simm"] == pytest.approx(32_000)


@pytest.mark.parametrize(
    "left_out", ["credit_qualifying", "credit_non_qualifying", "commodity"]
)
def test_a_class_without_parameters_is_refused_and_the_others_are_not(left_out):
    prefix = {
        "credit_qualifying": ("Risk_CreditQ", "Risk_BaseCorr"),
        "credit_non_qualifying": ("Risk_CreditNonQ",),
        "commodity": ("Risk_Commodity",),
    }[left_out]
    given = published()
    del given[left_out]
    rows = one_row_of_each_class()
    for bad in (r for r in rows if r["RiskType"] in prefix):
        with pytest.raises(RuntimeError, match="has no parameters for this risk class"):
            qm.simm_margin([bad], "USD", VERSION, "collect", given)
    kept = [r for r in rows if r["RiskType"] not in prefix]
    assert qm.simm_margin(kept, "USD", VERSION, "collect", given) == qm.simm_margin(
        kept, "USD", VERSION, "collect"
    )


def test_a_file_that_is_not_the_version_asked_for_or_is_damaged_is_refused():
    with pytest.raises(RuntimeError, match="the parameters given are those of 2.9"):
        qm.simm_margin([row()], "USD", "2.2", "collect", published())
    given = published()
    given["interest_rate"]["correlation"]["matrix"][0][1] = 0.5
    with pytest.raises(RuntimeError, match="'correlation' is not a symmetric 12 x 12"):
        qm.simm_margin([row()], "USD", VERSION, "collect", given)
    given = published()
    given["equity"]["risk_weight"]["values"].pop()
    with pytest.raises(
        RuntimeError, match="'risk_weight'|'values' has 12 values, 13 expected"
    ):
        qm.simm_margin([row()], "USD", VERSION, "collect", given)

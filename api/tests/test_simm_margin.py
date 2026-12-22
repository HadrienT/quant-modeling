"""The SIMM of a portfolio from Python (WP 38). The formulas are tested in
C++ (tests/testSimmPortfolio.cpp); here, the reading of the rows."""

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

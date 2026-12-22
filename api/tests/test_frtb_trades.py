"""Sensitivities and capital from the trades, against the EBA's 2025 exercise.

The instruments of Annex V that we price (frtb_eba_trades.py) go through
frtb_trade_sensitivities and frtb_sbm_capital. A figure must fall in the
central half of the banks, 1 % beyond its ends included (the dispersion the
EBA's report itself calls homogeneous for a sensitivity, paragraph 58), or be
listed in GAPS with its cause (blueprint/wp/37-frtb-sa.md, "Lot 2"). Nothing is
tuned: a volatility or a spread comes from the banks' present value, never from
the sensitivity or the charge compared here.
"""

import frtb_eba_trades as eba
import pytest
import quantmodeling as qm

SBM = eba.DATA["sbm"]
HOMOGENEOUS = 0.01

_201 = """All 42 banks report 38.46m for the rate sensitivity of 201 against
43.03m for 219, and the two present values are not opposite either; the annex we
have (2026) words them as the same swap, received and paid. The terms of 2025
must differ. With the banks' sensitivity for 201, ours is 304,686 in 2001,
386,164 in 2204 and 40,651 in 2205 (medians 312,369, 384,751 and 35,180)."""

#: Portfolios away from the banks: our figure and the cause.
GAPS = {
    "1012": (25362, """A put a week from expiry and 1.3 % out of the money: with the listed strike 24
in place of 90 % of the booked price (24.22), 23,406 (upper quartile 22,542)."""),
    "1104": (44515, """The difference of two options on one share, 2 % of either leg; both legs are in
their central half (1009, 1010)."""),
    "2001": (345337, _201),
    "2003": (35003, """Within the range; cause not identified. The present value is off too (25,108
against 20,722 USD): the banks' swap has other terms or another curve."""),
    "2204": (352632, _201),
    "2205": (0, _201),
    "3007": (593630, """The upper quartile is what a volatility 0.7 point under the solved one gives: the
pound fell by 0.6 % between that window and 13 June, towards the strike."""),
    "3008": (1201614, """1.2 % under the lower quartile: government yields for the yen curve, and one
volatility for an option 6 % in the money."""),
    "3010": (238374, """No krone curve in the database (the euro's here). Consistent in part with the full
interest rate weights of the CRR before CRR3 (lot 1): 242,192."""),
}  # fmt: skip

#: Likewise for the sensitivities (of those published, the rows with ten banks
#: or more: the base currency approach and a rate curvature of 306 have 5 or 6).
SENSITIVITY_GAPS = {
    ("306", "FX_CU"): (142145, "Within the range; a flat volatility under a 10.6 % move, no smile. Not explained further."),
    ("505", "CSR_NON_SEC_D_CDS"): (3985882, "1.2 % under the median: one level of spread on every tenor."),
    ("505", "FX_D"): (14604, "In dollars, as the other rows of 505. In euros it is 12,686, the banks' median 12,497."),
}  # fmt: skip


def agrees(ours, banks):
    low, high = banks[2], banks[4]
    return low - HOMOGENEOUS * abs(low) <= ours <= high + HOMOGENEOUS * abs(high)


def charges(portfolio):
    """In the annex's currency, without then with the FX risk of the value.

    The annex excludes the risk of the reporting currency, but a third to a half
    of the banks count that of a value in dollars or pounds against their euro
    (paragraph 60 on portfolio 2013): the quartiles are the two groups.
    """
    currency = eba.currency_of(portfolio)
    out = [eba.capital(portfolio)["requirement"]]
    if currency != "EUR":
        out.append(
            eba.capital(portfolio, "EUR")["requirement"]
            * eba.fx(eba.REFERENCE)[currency]
        )
    return out


@pytest.mark.parametrize("portfolio", SBM)
def test_the_capital_of_the_trades(portfolio):
    ours = charges(portfolio)
    if portfolio in GAPS:
        figure, cause = GAPS[portfolio]
        assert ours[0] == pytest.approx(figure, abs=0.5) and cause
        assert not any(agrees(x, SBM[portfolio]) for x in ours), "no longer a gap"
    else:
        assert any(agrees(x, SBM[portfolio]) for x in ours), (ours, SBM[portfolio])


def test_the_two_groups_of_banks_on_a_dollar_cds():
    # 5001: the quartiles are the charge without and with the FX risk.
    _, _, low, _, high, _ = SBM["5001"]
    without, with_fx = charges("5001")
    assert without == pytest.approx(low, rel=HOMOGENEOUS)
    assert with_fx == pytest.approx(high, rel=HOMOGENEOUS)


def _sensitivity(row):
    instrument, factor, bucket = row["instrument"], row["factor"], row["bucket"]
    own = (
        "EUR"
        if instrument in ("106", "306")
        else eba.currency_of(eba.portfolio_of(instrument))
    )
    currency = "EUR" if factor == "FX_D" else own
    p = qm.frtb_trade_sensitivities(
        [eba.trade(instrument, booked=True)],
        eba.market([instrument], eba.solved_inputs(), currency=currency),
        eba.classes([instrument]),
        rules="EU",
    )
    unit = eba.fx(eba.REFERENCE)[own] / eba.fx(eba.REFERENCE)[currency]
    risk_class, kind = factor.split("_")[0], factor.split("_")[-1]
    if kind in ("CU", "CD"):
        side = "up" if kind == "CU" else "down"
        found = [
            x[side]
            for x in p["curvature"]
            if x["bucket"] == bucket and x["risk_class"] == risk_class
        ]
    else:
        measure = "VEGA" if kind == "V" else "DELTA"
        found = [
            x["amount"]
            for x in p["sensitivities"]
            if x["bucket"] == bucket
            and x["measure"] == measure
            and x["risk_class"].startswith(risk_class)
            and (risk_class != "EQ" or x["factor"] == kind)
        ]
    return unit * sum(found)


@pytest.mark.parametrize(
    "row",
    eba.DATA["sensitivities"],
    ids=lambda r: f"{r['instrument']}-{r['factor']}-{r['bucket']}",
)
def test_the_sensitivities_of_the_trades(row):
    ours, gap = _sensitivity(row), SENSITIVITY_GAPS.get(
        (row["instrument"], row["factor"])
    )
    if gap:
        assert ours == pytest.approx(gap[0], abs=0.5) and gap[1]
        assert not agrees(ours, row["banks"]), "no longer a gap"
        return
    assert agrees(ours, row["banks"]), (ours, row["banks"])


def test_the_values_we_did_not_solve_for():
    # The banks' present value of the trades that need no volatility nor spread,
    # from the curves of the database: gross errors only, as the banks' curves
    # are others. Basis points of notional.
    for instrument, notional, points in (
        ("204", 1.18e7, 3), ("218", 1e7, 35), ("219", 1e7, 3), ("301", 1e7, 15),
        ("302", 1.2e7, 1), ("303", 8.7e6, 15), ("310", 1e7, 4),
    ):  # fmt: skip
        ours = eba.mean_value(instrument, {})
        banks = eba.DATA["present_value"][eba.portfolio_of(instrument)][3]
        assert abs(ours - banks) <= points * 1e-4 * notional, (instrument, ours, banks)


@pytest.mark.parametrize("bond", ["207", "212", "213"])
def test_the_coupons_are_those_the_banks_values_imply(bond):
    # Priced on the issuer's own curve, the present value gives the coupon: the
    # nearest eighth of a point. The Treasury bond (215) has no such curve here.
    currency = eba.BONDS[bond][0]

    def value(coupon):
        total = 0.0
        for day in eba.WINDOW:
            t = {
                "type": "BOND",
                "currency": currency,
                "curve": currency,
                "flows": eba._bond_flows(day, bond, coupon),
            }
            total += qm.trade_risks(t, eba.market([], {}, day, currency))["value"]
        return total / len(eba.WINDOW)

    zero, one = value(0.0), value(1.0)
    implied = (eba.DATA["present_value"][eba.portfolio_of(bond)][3] - zero) / (
        one - zero
    )
    assert abs(implied - eba.COUPON[bond]) < 1 / 16


@pytest.mark.parametrize(
    "instrument", ["110", "202", "204", "213", "301", "306", "501", "528"]
)
def test_the_adjoint_is_the_bump(instrument):
    trade = eba.trade(instrument)
    market = eba.market([instrument], eba.solved_inputs(), currency="EUR")
    adjoint, bumped = (
        qm.trade_risks(trade, market, bumped=b)["risks"] for b in (False, True)
    )
    scale = {}
    for r in bumped:
        scale[r["factor"]] = max(scale.get(r["factor"], 0.0), abs(r["derivative"]))
    for a, b in zip(adjoint, bumped, strict=True):
        assert (a["factor"], a["name"], a["time"]) == (
            b["factor"],
            b["name"],
            b["time"],
        )
        assert (
            abs(a["derivative"] - b["derivative"]) <= 1e-5 * scale[a["factor"]] + 1e-6
        )


def test_what_is_refused():
    market = eba.market([], {})
    with pytest.raises(Exception, match="type of trade"):
        qm.trade_risks({"type": "BARRIER"}, market)
    with pytest.raises(Exception, match="no equity 'X'"):
        qm.trade_risks({"type": "EQUITY", "equity": "X", "quantity": 1.0}, market)
    with pytest.raises(Exception, match="quantite"):
        qm.trade_risks({"type": "EQUITY", "equity": "X", "quantite": 1.0}, market)

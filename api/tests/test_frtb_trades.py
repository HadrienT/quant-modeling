"""Sensitivities and capital from the trades, against the EBA's 2025 exercise.

The instruments of Annex V that we price (frtb_eba_trades.py) go through
frtb_trade_sensitivities and frtb_sbm_capital. A charge must fall in the central
half of the banks, 1 % beyond its ends included (the dispersion the EBA's report
itself calls homogeneous for a sensitivity, paragraph 58), or be listed with its
cause (blueprint/wp/37-frtb-sa.md, "Lot 2").

One convention holds for every portfolio, the annex's (section 1, point jj): in
the portfolio's currency, without the foreign exchange risk of its value against
the bank's own currency (GAPS). Many banks count that risk (paragraph 60 of the
report); the charge read that way everywhere is compared apart (EURO_GAPS). A
portfolio is never given the better of the two. Nothing is tuned: a volatility
or a spread comes from the banks' present value, never from the charge.
"""

import frtb_eba_trades as eba
import pytest
import quantmodeling as qm

SBM = eba.DATA["sbm"]
HOMOGENEOUS = 0.01

_WITH_FX = """Dollars: the quartiles are the groups of banks without and with the
exchange risk of the value; ours is under the lower one."""

#: Portfolios away from the banks: our figure and the cause.
GAPS = {
    "1012": (25362, """A put a week from expiry and 1.3 % out of the money: with the listed strike 24
in place of 90 % of the booked price (24.22), 23,406 (upper quartile 22,542)."""),
    "1104": (44515, """The difference of two options on one share, 2 % of either leg; both legs are in
their central half (1009, 1010)."""),
    "2004": (126100, """The annex says pounds; the banks' present value (144,423) and charge (163,000)
are ours in euros (164,031 with the exchange risk of the value)."""),
    "2207": (448999, """Cause not found: 201 and 202 agree when alone. With 201 maturing in January 2030
477,392, but 201 alone is then 11 % over the banks."""),
    "3007": (593630, """The upper quartile is what a volatility 0.7 point under the solved one gives: the
pound fell by 0.6 % between that window and 13 June, towards the strike."""),
    "3008": (1201614, """1.2 % under the lower quartile: government yields for the yen curve, and one
volatility for an option 6 % in the money."""),
    "3010": (238374, """No krone curve in the database (the euro's here). Consistent in part with the full
interest rate weights of the CRR before CRR3 (lot 1): 242,192."""),
    "5002": (20864, _WITH_FX),
    "5005": (77601, _WITH_FX),
    "5018": (72636, _WITH_FX),
    "5029": (563826, """The annex says June 2029 and "on-the-run": the series on the run in January 2025
matures in December 2029, which gives 638,375, in the central half."""),
    "5502": (91966, _WITH_FX),
    "5504": (1541, _WITH_FX),
    "5513": (293, _WITH_FX),
}  # fmt: skip

_WITHOUT_FX = "The central half is that of the banks that leave the exchange risk out."

#: The same for the charge in euros, with the exchange risk of the value: only
#: the portfolios in another currency differ.
EURO_GAPS = {
    **{p: GAPS[p] for p in ("1104", "2207", "3007", "3008", "3010", "5029")},
    "1012": (25524, GAPS["1012"][1]),
    "1017": (194023682, _WITHOUT_FX),
    "2003": (35068, _WITHOUT_FX),
    "2004": (139509, GAPS["2004"][1]),
    "2015": (146850, _WITHOUT_FX + " 1.7 % over the upper quartile."),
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


def charge(portfolio, currency=None):
    """In the portfolio's currency; `currency`: the one the bank reports in."""
    home = eba.currency_of(portfolio)
    figure = eba.capital(portfolio, currency)["requirement"]
    rates = eba.fx(eba.REFERENCE)
    return figure * rates[home] / rates[currency or home]


@pytest.mark.parametrize(
    "currency, gaps", [(None, GAPS), ("EUR", EURO_GAPS)], ids=["own", "euro"]
)
@pytest.mark.parametrize("portfolio", SBM)
def test_the_capital_of_the_trades(portfolio, currency, gaps):
    ours = charge(portfolio, currency)
    if portfolio in gaps:
        figure, cause = gaps[portfolio]
        assert ours == pytest.approx(figure, abs=1) and cause
        assert not agrees(ours, SBM[portfolio]), "no longer a gap"
    else:
        assert agrees(ours, SBM[portfolio]), (ours, SBM[portfolio])


def test_the_two_groups_of_banks_on_a_dollar_cds():
    # 5001: the quartiles are the charge without and with the FX risk.
    _, _, low, _, high, _ = SBM["5001"]
    assert charge("5001") == pytest.approx(low, rel=HOMOGENEOUS)
    assert charge("5001", "EUR") == pytest.approx(high, rel=HOMOGENEOUS)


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
        ("201", 1e7, 12), ("203", 1e6, 15), ("204", 1.18e7, 3), ("218", 1e7, 35), ("219", 1e7, 3), ("301", 1e7, 15),
        ("302", 1.2e7, 1), ("303", 8.7e6, 15), ("310", 1e7, 4),
    ):  # fmt: skip
        ours = eba.mean_value(instrument, {})
        if instrument == "204":  # published in euros
            ours *= eba.fx(eba.REFERENCE)["EUR"] / eba.fx(eba.REFERENCE)["GBP"]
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

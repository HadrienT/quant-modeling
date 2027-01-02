"""Sensitivities and capital from the trades, against the EBA's 2025 exercise.

The instruments of Annex V that we price (frtb_eba_trades.py) go through
frtb_trade_sensitivities and frtb_sbm_capital. A charge agrees when it falls in
the central half of the banks, 1 % beyond its ends included, or it is listed
with its cause (blueprint/wp/37-frtb-sa.md, "Lot 2").

One convention holds for every portfolio, the annex's (section 1, point jj): in
the portfolio's currency, without the foreign exchange risk of its value against
the bank's own currency ("own"). Many banks count that risk; the charge read
that way everywhere is compared apart ("euro"). A portfolio is never given the
better of the two.

This comparison tests sizes, not signs nor tenors (the WP has the calculations
made wrong on purpose): those are tested in tests/testTradeRisks.cpp.

The public data covers 70 instruments of 94, in 112 portfolios of 151. The rest
needs a file that is not in git: those tests are skipped without it.
"""

import frtb_eba_trades as eba
import pytest
import quantmodeling as qm

SBM = eba.DATA["sbm"]
HOMOGENEOUS = 0.01

_WITH_FX = """Dollars: the quartiles are the groups of banks without and with the
exchange risk of the value; ours is under the lower one."""
_ABOVE_BOTH = """Dollars: over the upper quartile, 1 to 7 %, itself among the banks that count the
exchange risk of the value; in the portfolio's currency the charge agrees."""
_WITHOUT_FX = "The central half is that of the banks that leave the exchange risk out."
_TREASURY = """Treasury yields in place of the SOFR swaps: with these (local file)
the charge agrees."""

CAUSES = {
    "1012": """A put a week from expiry and close to its strike, 90 % of the booked price: a
strike rounded to the listed one takes most of the gap away.""",
    "1017": _WITHOUT_FX,
    "1104": """The difference of two options on one share, 2 % of either leg; both legs are in
their central half (1009, 1010).""",
    "2003": _TREASURY + " In euros: " + _WITHOUT_FX,
    "2004": """The annex says pounds; the banks' present value (144,423) and charge (163,000)
are ours in euros (164,031 with the exchange risk of the value).""",
    "2015": _WITHOUT_FX + " 1.7 % over the upper quartile.",
    "2207": """The two swaptions share an expiry and an underlying, yet their solved
volatilities are 66 and 83 bp: the government curve gives the wrong forward.""",
    "2209": _TREASURY,
    "3007": """The upper quartile is what a volatility 0.7 point under the solved one gives: the
pound fell by 0.6 % between that window and 13 June, towards the strike.""",
    "3008": """1.2 % under the lower quartile: government yields for the yen curve, and one
volatility for an option 6 % in the money.""",
    "3010": """No krone curve in the database (the euro's here). Consistent in part with the full
interest rate weights of the CRR before CRR3 (lot 1): 242,192.""",
    "5004": _TREASURY,
    "5024": _TREASURY,
    "5026": _TREASURY,
    "5028": _TREASURY,
    "5029": """The annex says June 2029 and "on-the-run": the series on the run in January 2025
matures in December 2029, which gives 638,375, in the central half.""",
    "5520": _TREASURY,
    **{p: _WITH_FX for p in ("5002", "5005", "5018", "5502", "5504", "5513")},
    **{p: _WITH_FX for p in ("2005", "4002", "4005", "4403")},
    **{p: _ABOVE_BOTH for p in ("2016", "2208", "5032", "5507", "5515", "5516")},
    "1011": "Worth nothing a week before its expiry, 20 % out of the money: 1 to 178 dollars.",
    "1015": """The dividend of September is left out; with it (13.1p) the charge is under the lower
quartile instead.""",
    "1018": """Over the whole range: one volatility at the last date, solved on the value, where the
banks have a smile and a term structure; its vega is two thirds of our charge.""",
    "1019": """Banks that look through the index (1001: 19 % of the value at the median, against the
15 % of an index). The published sensitivities of the others are ours.""",
    "1105": "As 1012, its only leg with a value: a put a week from expiry, close to its strike.",
    "2205": """4.5 % over the upper quartile with the curves of the euro short-term rate and of
EURIBOR; in the central half with the government curve: the difference of two swaps, an eighth of either.""",
    "3009": """Not explained. No volatility from 8 to 12 %, nor an Australian rate 0.45 point lower,
closes the gap.""",
    "4402": """Proportional to the forward of Brent, assumed: 0.1 % over the upper quartile, so in
the margin, with 0.96 of the spot price in place of 0.977.""",
    "5027": """1.5 % over the upper quartile. Not explained: the same method is within 0.4 % of the
median for the bonds of 2037 and 2040.""",
    "5030": """The shock of 1.5 % exceeds the spread. Downwards the option only loses its value, and the
loss beyond the delta is almost the whole delta; the upward loss alone gives 534,957, in the
central half. Nothing published says that banks use it: explained in part.""",
    "1020": "As 1019.",
    "1103": "As 1015.",
}

#: Our figure where it does not agree, by data and convention. None: on shares,
#: an index or gold, where the charge would give a price back.
GAPS = {
    ("public", "own"): {
        "2003": 32429, "2004": 126100, "2005": 410656, "2207": 448999, "2209": 25740, "3007": 593630,
        "3008": 1201614, "3009": 1293845, "3010": 238374, "4402": 779991, "5002": 20734, "5004": 19643,
        "5005": 77104, "5018": 72155, "5024": 62008, "5026": 78710, "5027": 165080, "5028": 82627,
        "5029": 563826, "5030": 692513, "5502": 91378, "5504": 1535, "5513": 291, "5520": 180078,
    },
    ("public", "euro"): {
        "2004": 139509, "2015": 146761, "2016": 176413, "2207": 448999, "2208": 211649, "3007": 593630,
        "3008": 1201614, "3009": 1293845, "3010": 238374, "4402": 786807, "5027": 165080, "5029": 563826,
        "5030": 692513, "5032": 339557, "5507": 177864, "5515": 160967, "5516": 183565,
    },
    ("local", "own"): {
        "1011": None, "1012": None, "1015": None, "1018": None, "1019": None, "1020": None, "1104": None,
        "1105": None, "2004": 126100, "2005": 401011, "2205": 37532, "2207": 453122, "3007": 593630,
        "3008": 1201614, "3009": 1293845, "3010": 238374, "4002": None, "4005": None, "4402": 779959,
        "4403": None, "5002": 20864, "5005": 77601, "5018": 72636, "5027": 165080, "5029": 563826,
        "5030": 692513, "5502": 91966, "5504": 1541, "5513": 293,
    },
    ("local", "euro"): {
        "1011": None, "1012": None, "1015": None, "1017": None, "1018": None, "1019": None, "1020": None,
        "1103": None, "1104": None, "1105": None, "2003": 35068, "2004": 139509, "2015": 146850, "2016": 176416,
        "2205": 37532, "2207": 453122, "2208": 211696, "3007": 593630, "3008": 1201614, "3009": 1293845,
        "3010": 238374, "4402": 786782, "5027": 165080, "5029": 563826, "5030": 692513, "5032": 340777,
        "5507": 178470, "5515": 161044, "5516": 183959,
    },
}  # fmt: skip


@pytest.fixture(scope="module", params=["public", "local"], autouse=True)
def data(request):
    """Every test runs on the public data, then with the local file."""
    if request.param == "local" and not eba.LOCAL_FILE.exists():
        pytest.skip(
            f"{eba.LOCAL_FILE.name} is not there: share prices and SOFR swap averages "
            "whose terms forbid redistribution"
        )
    eba.use_local_data(request.param == "local")
    yield request.param
    eba.use_local_data(False)


def skip_shares(data, portfolio):
    if data == "public" and eba.needs_shares(portfolio):
        pytest.skip("shares: closing prices are not in the public data")


#: Likewise for the sensitivities (of those published, the rows with ten banks
#: or more: the base currency approach and a rate curvature of 306 have 5 or 6).
SENSITIVITY_GAPS = {
    ("306", "FX_CU"): ((137748, 142145), "Within the range; a flat volatility under a 10.6 % move, no smile. Not explained further."),
    ("505", "CSR_NON_SEC_D_CDS"): ((3960338, 3985882), "1.2 % under the median: one level of spread on every tenor."),
    ("505", "FX_D"): ((14600, 14604), "In dollars, as the other rows of 505. In euros it is 12,686, the banks' median 12,497."),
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


@pytest.mark.parametrize("convention", ["own", "euro"])
@pytest.mark.parametrize("portfolio", SBM)
def test_the_capital_of_the_trades(data, portfolio, convention):
    skip_shares(data, portfolio)
    ours = charge(portfolio, "EUR" if convention == "euro" else None)
    gaps = GAPS[data, convention]
    if portfolio in gaps:
        assert CAUSES[portfolio]
        assert not agrees(ours, SBM[portfolio]), "no longer a gap"
        if gaps[portfolio] is not None:
            assert ours == pytest.approx(gaps[portfolio], abs=1)
    else:
        assert agrees(ours, SBM[portfolio]), (ours, SBM[portfolio])


def _scaled(sensitivities, curvature, only_delta=False):
    def alter(p):
        rows = [
            {**x, "amount": sensitivities * x["amount"]}
            for x in p["sensitivities"]
            if not (only_delta and x["measure"] == "VEGA")
        ]
        bent = [
            {**x, "up": curvature * x["up"], "down": curvature * x["down"]}
            for x in p["curvature"]
        ]
        return {"sensitivities": rows, "curvature": bent}

    return alter


#: Portfolios that agree when the calculation is wrong on purpose, on the public
#: and on the local data: 88 of 112 and 122 of 151 when it is right.
CONTROLS = {
    "every delta and vega reversed": (_scaled(-1.0, 1.0), 88, 122),
    "5 % too much": (_scaled(1.05, 1.05), 42, 50),
    "5 % too little": (_scaled(0.95, 0.95), 15, 22),
    "no vega": (_scaled(1.0, 1.0, only_delta=True), 77, 105),
}


@pytest.mark.parametrize("mistake", CONTROLS)
def test_what_the_comparison_sees(data, mistake):
    # The size, sharply; not the signs. The other controls are in the WP.
    alter, *expected = CONTROLS[mistake]
    found = sum(
        agrees(eba.capital(p, alter=alter)["requirement"], SBM[p])
        for p in SBM
        if data == "local" or not eba.needs_shares(p)
    )
    assert found == expected[data == "local"]


def test_the_two_groups_of_banks_on_a_dollar_cds():
    # 5001: the quartiles are the charge without and with the FX risk, within
    # 1.1 % on Treasury yields and 0.6 % on SOFR swaps.
    _, _, low, _, high, _ = SBM["5001"]
    assert charge("5001") == pytest.approx(low, rel=0.015)
    assert charge("5001", "EUR") == pytest.approx(high, rel=0.015)


def _sensitivity(row):
    instrument, factor, bucket = row["instrument"], row["factor"], row["bucket"]
    own = (
        "EUR"
        if instrument in ("106", "306")
        else eba.currency_of(eba.portfolio_of(instrument))
    )
    currency = "EUR" if factor == "FX_D" else own
    p = qm.frtb_trade_sensitivities(
        eba.trades(instrument, booked=True),
        eba.market([instrument], eba.solved_inputs(), currency=currency),
        eba.classes([instrument]),
        rules="EU",
    )
    unit = eba.fx(eba.REFERENCE)[own] / eba.fx(eba.REFERENCE)[currency]
    risk_class, kind = factor.split("_")[0], factor.split("_")[-1]
    risk_class = {"CM": "COMMODITY"}.get(risk_class, risk_class)
    if kind in ("CU", "CD"):
        side = "up" if kind == "CU" else "down"
        found = [
            x[side]
            for x in p["curvature"]
            if x["bucket"] == bucket and x["risk_class"].startswith(risk_class)
        ]
    else:
        measure = "VEGA" if kind == "V" else "DELTA"
        found = [
            x["amount"]
            for x in p["sensitivities"]
            if x["bucket"] == bucket
            and x["measure"] == measure
            and x["risk_class"].startswith(risk_class)
            and (risk_class != "EQ" or kind == "V" or x["factor"] == kind)
        ]
    return unit * sum(found)


@pytest.mark.parametrize(
    "row",
    eba.DATA["sensitivities"],
    ids=lambda r: f"{r['instrument']}-{r['factor']}-{r['bucket']}",
)
def test_the_sensitivities_of_the_trades(data, row):
    skip_shares(data, eba.portfolio_of(row["instrument"]))
    ours, gap = _sensitivity(row), SENSITIVITY_GAPS.get(
        (row["instrument"], row["factor"])
    )
    if gap:
        assert ours == pytest.approx(gap[0][data == "local"], abs=0.5) and gap[1]
        assert not agrees(ours, row["banks"]), "no longer a gap"
        return
    assert agrees(ours, row["banks"]), (ours, row["banks"])


def test_the_values_we_did_not_solve_for():
    # The banks' present value of the trades that need no volatility nor spread,
    # from the curves of the database: gross errors only, as the banks' curves
    # are others. Basis points of notional.
    for instrument, notional, points in (
        ("201", 1e7, 12), ("203", 1e6, 40), ("204", 1.18e7, 3), ("218", 1e7, 35), ("219", 1e7, 7), ("301", 1e7, 15),
        ("302", 1.2e7, 1), ("303", 8.7e6, 15), ("310", 1e7, 4), ("311", 1e7, 10),
        ("101", 5.3e6, 10), ("401", 1.2e7, 5), ("402", 1.2e7, 20),
    ):  # fmt: skip
        if eba.needs_shares(eba.portfolio_of(instrument)) and not eba.LOCAL:
            continue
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
    "instrument",
    [
        "110",
        "202",
        "204",
        "213",
        "301",
        "306",
        "501",
        "528",
        "118",
        "119",
        "206",
        "220",
        "223",
        "401",
        "403",
    ],
)
def test_the_adjoint_is_the_bump(data, instrument):
    skip_shares(data, eba.portfolio_of(instrument))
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

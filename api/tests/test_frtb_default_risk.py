"""Default risk and residual risks against the EBA's 2025 exercise.

The convention, the inputs, our figures and the calculations made wrong on
purpose were committed before the banks' charges were read
(blueprint/wp/37-frtb-sa.md, "Lot 3"). A charge agrees when it falls in the
central half of the banks, 1 % beyond its ends included, or it is listed with
its cause. The EBA prints a figure from five banks with a charge upwards.

The shares need the local file of test_frtb_trades.py: without it 29 of the 34
charges and 45 of the 58 expected zeros are compared.
"""

import frtb_eba_default_risk as drc
import frtb_eba_trades as eba
import pytest

BANKS = drc.DATA["default_risk"]

_NET = """The small difference of two large jumps, named as fragile in advance: {} of the
two weighted. Our values are averages of ten days, the charge is of the last one."""
_YEAR = "The banks take three months for a share, the other choice of Art. 325x(4)."

#: Ours where it does not agree, and why. None: on shares, where the charge
#: would give a price back.
GAPS = {
    "1002": (None, _YEAR),
    "1015": (107, "The value of the call on 13 June may be under its average; not verified."),
    "1106": (None, _YEAR + """ And they keep the floor of three months on the option that
offsets it, as Basel; Art. 325x(2) has none (reading 1)."""),
    "1110": (None, _YEAR),
    "5501": (71, _NET.format("under 0.01 %")),
    "5504": (479, _NET.format("0.04 %")),
    "5505": (133, _NET.format("0.02 %")),
    "5507": (17371, """2 % under the lower quartile, a small difference too; not explained. The upper
quartile is the weight of the lowest rating, 30 % against 15 %."""),
    "5509": (43, _NET.format("0.07 %")),
    "5516": (3863, _NET.format("0.14 %")),
    "5517": (2740, _NET.format("0.09 %")),
}  # fmt: skip
#: The same with shares at three months, compared after the charges were read.
GAPS_AT_THREE_MONTHS = {p: g for p, g in GAPS.items() if p not in ("1002", "1110")}

_HOME = """Few banks charge a euro-area state in its own currency. Report, paragraph 113:
the weight of 0 % was "not correctly assigned"."""
#: Portfolios we expect at zero and for which at least five banks have a charge.
CHARGED = {
    **{p: _HOME for p in "2008 2009 2010 2014 2022 2202 2203 2210 2211".split()},
    "2013": """19 banks weigh the United Kingdom at 0.5 %. Rated AA, Aa3 and AA-, it is of step 1:
0 % by Art. 114(2) and 325y(2).""",
    "5510": """Nine banks do not offset a bond and a CDS of Telefonica. Paragraph 110: "nearly the
same issuer", an issuing company of the group.""",
}


@pytest.fixture(scope="module", params=["public", "local"], autouse=True)
def data(request):
    if request.param == "local" and not eba.LOCAL_FILE.exists():
        pytest.skip(f"{eba.LOCAL_FILE.name} is not there: closing prices of shares")
    eba.use_local_data(request.param == "local")
    yield request.param
    eba.use_local_data(False)


def agrees(ours, banks):
    return 0.99 * banks[2] <= ours <= 1.01 * banks[4]


def ours(portfolio, **options):
    return drc.charge(portfolio, **options)["requirement"]


def charged():
    return [p for p in drc.portfolios() if ours(p) > 0.5]


def test_what_is_compared(data):
    every, found = drc.portfolios(), charged()
    assert (len(found), len(every) - len(found)) == (
        (34, 58) if data == "local" else (29, 45)
    )


@pytest.mark.parametrize("three_months", [False, True])
def test_the_charges(three_months):
    gaps = GAPS_AT_THREE_MONTHS if three_months else GAPS
    for p in charged():
        figure = ours(p, shares_at_three_months=three_months)
        if p not in gaps:
            assert agrees(figure, BANKS[p]), (p, figure, BANKS[p])
            continue
        published, cause = gaps[p]
        assert cause and not agrees(figure, BANKS[p]), f"{p} is no longer a gap"
        if published is not None:
            assert figure == pytest.approx(published, abs=0.5), p


def test_the_zeros():
    # Fewer than five banks have a charge, or it is explained.
    found = {p for p in drc.portfolios() if ours(p) == 0.0 and p in BANKS}
    assert found == set(CHARGED)


def test_the_banks_that_charge_euro_states():
    # With their step instead of 0 %, ours are in or near the range of those
    # banks: the calculation is the same, the weight is not.
    alter = drc.CONTROLS["euro states at their step"]
    for p in CHARGED:
        if p != "5510":
            low, high = BANKS[p][1], BANKS[p][5]
            assert 0.99 * low <= ours(p, alter=alter) <= 1.01 * high, p


def test_the_floor_of_three_months_the_banks_keep(data):
    if data == "public":
        pytest.skip("shares: closing prices are not in the public data")
    # Portfolio 1106 with Basel's floor (MAR22.15) and the same weights.
    weights = {"CQS3": "BBB"}
    book = [
        {**x, "quality": weights[x["quality"]]}
        for x in (drc.exposure(n, "EUR") for n in drc.instruments("1106"))
    ]
    figure = drc.qm.frtb_default_risk_charge(
        book, rules="BASEL", shares_at_three_months=True
    )["requirement"]
    assert BANKS["1106"][2] <= figure <= BANKS["1106"][4]


#: Portfolios that agree when the calculation is wrong on purpose, of 29 on the
#: public data and 34 with the local file; right: 21 and 23.
SEEN = {
    "every direction reversed": (0, 0),
    "amounts 5 % too large": (6, 7),
    "amounts 5 % too small": (6, 6),
    "LGD of 100 % for senior debt": (1, 3),
    "LGD of 60 % for senior debt": (1, 3),
    "value left out": (5, 7),
    "shorts ignored": (19, 21),
    "hedge benefit ratio of 1": (20, 22),
    "no scaling by the maturity": (21, 21),
    "euro states at their step": (21, 23),
    "one credit quality step worse": (3, 3),
}


@pytest.mark.parametrize("mistake", drc.CONTROLS)
def test_what_the_comparison_sees(data, mistake):
    alter = drc.CONTROLS[mistake]
    found = sum(agrees(ours(p, alter=alter), BANKS[p]) for p in charged())
    assert found == SEEN[mistake][data == "local"]


def test_the_residual_risk_add_on():
    banks = drc.DATA["residual_risk"]
    # The autocallable: 19 banks, all but one at 0.1 % of a million.
    assert drc.add_on("1018") == banks["1018"][3] == 1000.0
    # Five to eight banks add 0.1 % for a callable bond; we expect none.
    # Portfolio 1021, outside our list, is a call on the VIX, charged 1 %.
    assert set(banks) - {"1018", "1021"} == {
        "2016", "2017", "2208", "5031", "5032", "5033", "5034", "5515", "5516", "5517",
    }  # fmt: skip
    # No figure for the tranches, 6601 to 6605: ours is not compared.
    assert not set(banks) & (set(drc.RESIDUAL) - {"1018"})

"""Default risk and residual risks against the EBA's 2025 exercise.

The convention, the inputs, our figures and the calculations made wrong on
purpose were committed before the banks' charges were read
(blueprint/wp/37-frtb-sa.md, "Lot 3"). A charge agrees when it falls in the
central half of the banks, 1 % beyond its ends included, or it is listed with
its cause. The EBA prints a figure from five banks with a charge upwards.

Two rules were corrected after the charges were read, each on a published answer
of the EBA: the three-month floor (Q&A 2024_7129), and the obligor as the legal
entity (Q&A 2024_7230). As committed in advance, 23 of 34 agreed; now 24 of 35.

The shares need the local file of test_frtb_trades.py: without it 30 of the 35
charges with a figure, and 43 of the 56 expected zeros, are compared.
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
    "1015": (107, """The median is the charge of a call worth 10 % less than its average, a share about
8 pence lower. Likely, not verified."""),
    "1106": (None, _YEAR),
    "1110": (None, _YEAR),
    "5501": (71, _NET.format("under 0.01 %")),
    "5504": (479, _NET.format("0.04 %")),
    "5505": (133, _NET.format("0.02 %")),
    "5507": (17371, """A small difference too, explained by the value of 13 June
(AT_THE_BANKS_VALUES). The upper quartile is the weight of the lowest rating, 30 %."""),
    "5509": (43, _NET.format("0.07 %")),
    "5516": (3863, _NET.format("0.14 %")),
    "5517": (2740, _NET.format("0.09 %")),
}  # fmt: skip
#: The same with shares at three months, compared after the charges were read.
GAPS_AT_THREE_MONTHS = {p: g for p, g in GAPS.items() if g[1] != _YEAR}

_HOME = """Few banks charge a euro-area state in its own currency. Report, paragraph 113:
the weight of 0 % was "not correctly assigned"."""
#: Portfolios we expect at zero and for which at least five banks have a charge.
CHARGED = {
    **{p: _HOME for p in "2008 2009 2010 2014 2022 2202 2203 2210 2211".split()},
    "2013": """19 banks weigh the United Kingdom at 0.5 %. Rated AA, Aa3 and AA-, it is of step 1:
0 % by Art. 114(2) and 325y(2).""",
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


def compared():
    return [p for p in charged() if p in BANKS]


def test_what_is_compared(data):
    every, found = drc.portfolios(), charged()
    assert (len(found), len(every) - len(found)) == (
        (36, 56) if data == "local" else (31, 43)
    )
    # A bond of TotalEnergies' issuing company and a CDS of the parent, 1,407:
    # four banks have a charge, the EBA prints no figure.
    assert [p for p in found if p not in BANKS] == ["5511"]


@pytest.mark.parametrize("three_months", [False, True])
def test_the_charges(three_months):
    gaps = GAPS_AT_THREE_MONTHS if three_months else GAPS
    for p in compared():
        figure = ours(p, shares_at_three_months=three_months)
        if p not in gaps:
            assert agrees(figure, BANKS[p]), (p, figure, BANKS[p])
            continue
        published, cause = gaps[p]
        assert cause and not agrees(figure, BANKS[p]), f"{p} is no longer a gap"
        if published is not None:
            assert figure == pytest.approx(published, abs=0.5), p


#: Of 30 portfolios on the public data and 35 with the local file.
AGREE = {"public": 22, "local": 24}


def test_how_many_agree(data):
    assert sum(agrees(ours(p), BANKS[p]) for p in compared()) == AGREE[data]


def test_the_zeros():
    # Fewer than five banks have a charge, or it is explained.
    found = {p for p in drc.portfolios() if ours(p) == 0.0 and p in BANKS}
    assert found == set(CHARGED)


def test_the_banks_that_charge_euro_states():
    # With their step instead of 0 %, ours agree with those banks: the
    # calculation is the same, the weight is not.
    alter = drc.CONTROLS["euro states at their step"]
    for p in CHARGED:
        assert agrees(ours(p, alter=alter), BANKS[p]), p


def _hedges_in_full(book):
    return drc.CONTROLS["hedge benefit ratio of 1"](book)


def _nets_nothing(book):
    return [{**x, "obligor": f"{x['obligor']} {i}"} for i, x in enumerate(book)]


#: Small differences at the values of 13 June that the banks' charges on one
#: instrument reveal: ours; with a hedge benefit ratio of 1; without offsetting.
AT_THE_BANKS_VALUES = {
    "5504": (444, 0, 444),
    "5507": (18137, 18137, 64954),
    "5516": (4173, 4173, 58289),
    "5517": (3037, 614, 79106),
}


@pytest.mark.parametrize("portfolio", AT_THE_BANKS_VALUES)
def test_small_differences_at_the_banks_values(portfolio):
    # Done after the charges were read, on a reviewer's idea: an explanation of
    # four gaps, not a part of the result. It makes 5501, 5505 and 5509 worse.
    values = drc.at_the_banks_values(portfolio)
    right, *wrong = AT_THE_BANKS_VALUES[portfolio]
    assert ours(portfolio, alter=values) == pytest.approx(right, abs=0.5)
    assert agrees(right, BANKS[portfolio])
    for change, expected in zip((_hedges_in_full, _nets_nothing), wrong, strict=True):
        found = ours(portfolio, alter=lambda book: change(values(book)))
        assert found == pytest.approx(expected, abs=0.5)
        assert expected == right or not agrees(found, BANKS[portfolio])
    for p in ("5501", "5505", "5509"):
        assert ours(p, alter=drc.at_the_banks_values(p)) < min(ours(p), BANKS[p][2])


#: Portfolios that agree when the calculation is wrong on purpose, of 30 on the
#: public data and 35 with the local file; right: 22 and 24.
SEEN = {
    "every direction reversed": (0, 0),
    "amounts 5 % too large": (5, 6),
    "amounts 5 % too small": (7, 7),
    "LGD of 100 % for senior debt": (1, 3),
    "LGD of 60 % for senior debt": (1, 3),
    "value left out": (5, 7),
    "shorts ignored": (19, 21),
    "hedge benefit ratio of 1": (20, 22),
    "no scaling by the maturity": (22, 22),
    "euro states at their step": (22, 24),
    "one credit quality step worse": (3, 3),
}


@pytest.mark.parametrize("mistake", drc.CONTROLS)
def test_what_the_comparison_sees(data, mistake):
    alter = drc.CONTROLS[mistake]
    found = sum(agrees(ours(p, alter=alter), BANKS[p]) for p in compared())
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

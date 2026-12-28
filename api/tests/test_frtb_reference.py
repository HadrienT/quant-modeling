"""The C++ sensitivities-based method against a second implementation.

`frtb_reference.py` was written from the regulation alone, by a separate agent
that had not seen the C++ (blueprint/wp/37-frtb-sa.md, "Independent check"; for
the UK and the US, another agent and §12). The two securitisation classes were
added to it by the author of the C++ (§14).
Both compute the same random portfolios here, compared charge by charge, so
that an error of either shows up unless both misread the text in the same way.

`FRTB_PORTFOLIOS=5000 pytest api/tests/test_frtb_reference.py` runs more than
the default four hundred portfolios per rule set.
"""

import collections
import os
import random

import frtb_reference as reference
import pytest
import quantmodeling as qm

PORTFOLIOS = int(os.environ.get("FRTB_PORTFOLIOS", "400"))
#: Relative to the gross size of the class: a hedged charge is a small difference,
#: and the square root of a rounding. Twelve thousand portfolios stay below 1e-15.
TOLERANCE = 1e-12

CURRENCIES = ("EUR", "USD", "GBP", "JPY", "CHF", "PLN", "DKK", "CNY")
GIRR_FACTORS = ("YIELD", "YIELD", "YIELD", "INFLATION", "XCCY")


@pytest.fixture(autouse=True)
def readings(monkeypatch):
    """The readings of the EU and UK texts taken in the C++ (WP 37, "Readings")."""
    monkeypatch.setattr(reference, "EU_INFLATION_AND_BASIS_VEGA", True)
    monkeypatch.setattr(reference, "UK_INFLATION_AND_BASIS_VEGA", True)
    monkeypatch.setattr(reference, "ERM_II_BANDS", {"DKK": 0.0225})


def random_portfolio(rng: random.Random, rules: str, reporting: str = "EUR") -> list:
    """Positions in the reference's format.

    Few buckets and names, so that positions net, hedge and meet in one bucket;
    signs that lean one way per bucket, so that the alternative S_b occurs.
    """
    text = "EU" if rules == "EU_RELIEF" else rules
    # The rouble: liquid for foreign exchange in the UK, not in the US.
    currencies = CURRENCIES + (("RUB",) if rules in ("UK", "US") else ())
    foreign = [c for c in currencies if c != reporting]
    # One curvature factor per curve in the US, or per currency by election.
    curves = rules == "US" and rng.random() < 0.7
    credit = rng.sample(sorted(reference.CSR_BUCKETS[text]), 5)
    trading = rng.sample(sorted(reference.CTP_BUCKETS[text]), 5)
    tranches = rng.sample([str(i) for i in range(1, 25)], 3) + ["25"]
    equity = rng.sample(sorted(reference.EQUITY_BUCKETS), 4)
    goods = rng.sample(list(reference.COMMODITY_TABLES[text]), 4)
    # The reference has no zero maturity in the EU (Art. 325p(2)); the C++
    # accepts it, for the EBA's portfolios.
    goods_tenors = reference.COMMODITY_TENORS[text]
    lean = collections.defaultdict(lambda: rng.choice((-0.9, 0.0, 0.9)))
    names = [f"N{i}" for i in range(rng.choice((2, 5, 20)))]

    def amount(bucket):
        sign = 1.0 if rng.random() < 0.5 * (1.0 + lean[bucket]) else -1.0
        return sign * rng.lognormvariate(8.0, 1.0)

    out = []
    for _ in range(rng.randint(1, 60)):
        cls = rng.choice(reference.CLASSES)
        measure = rng.choice(reference.MEASURES)
        p = {"risk_class": cls, "measure": measure, "factor": ""}
        if cls in ("GIRR", "FX"):
            p["bucket"] = rng.choice(currencies if cls == "GIRR" else foreign)
        else:
            buckets = {
                "CSR_NON_SEC": credit,
                "CSR_SEC_CTP": trading,
                "CSR_SEC_NON_CTP": tranches,
                "EQUITY": equity,
                "COMMODITY": goods,
            }
            p["bucket"] = rng.choice(buckets[cls])
            p["name"] = rng.choice(names)
        if measure == "CURVATURE":
            p["cvr_up"], p["cvr_down"] = amount(p["bucket"]), amount(p["bucket"])
            if cls == "FX":
                p["fx_no_reporting_currency"] = rng.random() < 0.3
            if cls == "GIRR" and curves:
                p["name"] = rng.choice(("OIS", "3M", "6M"))
            out.append(p)
            continue
        p["amount"] = amount(p["bucket"])
        if cls == "GIRR":
            p["factor"] = rng.choice(GIRR_FACTORS)
            p["name"] = rng.choice(
                ("USD", "EUR") if p["factor"] == "XCCY" else ("OIS", "3M", "6M")
            )
        if measure == "VEGA":
            p["tenor"] = rng.choice(reference.VEGA_TENORS)
            if cls == "GIRR" and p["factor"] == "YIELD":
                p["underlying_tenor"] = rng.choice(reference.VEGA_TENORS)
            if cls == "FX":
                p["bucket"] = "_".join(rng.sample(currencies, 2))
        elif cls == "GIRR" and p["factor"] == "YIELD":
            p["tenor"] = rng.choice(reference.GIRR_TENORS)
        elif cls in reference.CREDIT:
            p["factor"] = rng.choice(("BOND", "CDS"))
            p["tenor"] = rng.choice(reference.CSR_TENORS)
            if rules == "UK" and cls == "CSR_NON_SEC" and p["bucket"] == "8":
                p["best_quality"] = p["name"] in ("N0", "N1")
        elif cls == "EQUITY":
            p["factor"] = rng.choice(("SPOT", "REPO"))
            if p["factor"] == "REPO":
                p["amount"] *= 100.0
        elif cls == "COMMODITY":
            p["tenor"] = rng.choice(goods_tenors)
            p["location"] = rng.choice(("", "ARA", "NYH"))
        out.append(p)
    return out


def spread_portfolio(rng: random.Random) -> list:
    """Many names long in one bucket and short in another: |S_b| is above K_b
    where names are weakly correlated, and the aggregate can turn negative
    (MAR21.4(5)(b)). A random portfolio almost never gets there."""
    cls, buckets = rng.choice(
        (("EQUITY", ("5", "9", "10")), ("COMMODITY", ("8", "9", "10")))
    )
    long, short = rng.sample(buckets, 2)
    legs = [(long, 1.0), (short, -1.0)] * rng.randint(10, 60)
    common = dict(risk_class=cls, measure="DELTA")
    if cls == "EQUITY":
        common["factor"] = "SPOT"
        weights = {b: reference.EQUITY_BUCKETS[b][0] for b in buckets}
    else:
        common["tenor"] = 1.0
        weights = {b: reference.COMMODITY_BUCKETS[b][0] for b in buckets}
    return [
        {
            **common,
            "bucket": bucket,
            "name": f"N{i}",
            "amount": sign * rng.uniform(0.5, 1.5) / weights[bucket],
        }
        for i, (bucket, sign) in enumerate(legs)
    ]


def library(positions: list, rules: str, reporting="EUR", **readings) -> dict:
    linear, bent = [], []
    for p in positions:
        if p["measure"] != "CURVATURE":
            keys = {"best_quality": "best_quality_covered_bond"}
            linear.append({keys.get(k, k): v for k, v in p.items()})
            continue
        bent.append(
            {
                "risk_class": p["risk_class"],
                "bucket": p["bucket"],
                "name": p.get("name", ""),
                "up": p["cvr_up"],
                "down": p["cvr_down"],
                "fx_without_reporting_currency": p.get(
                    "fx_no_reporting_currency", False
                ),
            }
        )
    return qm.frtb_sbm_capital(
        linear, bent, rules=rules, reporting_currency=reporting, **readings
    )


def gross(positions: list) -> dict:
    """A scale per class and measure: the sum of the absolute positions."""
    size = collections.Counter()
    for p in positions:
        numbers = [p.get(k, 0.0) for k in ("amount", "cvr_up", "cvr_down")]
        size[p["risk_class"], p["measure"]] += sum(map(abs, numbers))
    return size


@pytest.mark.parametrize("rules", ["BASEL", "EU", "EU_RELIEF", "UK", "US"])
@pytest.mark.parametrize("part", range(4))
def test_random_portfolios_agree(rules, part):
    rng = random.Random(f"{rules}-{part}")
    seen = collections.Counter()
    worst = 0.0
    for i in range(-(-PORTFOLIOS // 4)):
        spread = i % 5 == 4
        # A reporting currency on neither list of liquid interest rates.
        reporting = "CHF" if rules in ("UK", "US") and i % 2 else "EUR"
        if spread:
            positions = spread_portfolio(rng)
        else:
            positions = random_portfolio(rng, rules, reporting)
        theirs = reference.sbm(positions, rules, reporting)
        ours = library(positions, rules, reporting)
        size = gross(positions)
        for scenario, classes in theirs["scenarios"].items():
            for cls, measures in classes.items():
                for measure, value in measures.items():
                    charge = ours["scenarios"][scenario]["classes"][cls][measure]
                    if not size[cls, measure]:
                        assert charge["value"] == 0.0
                        continue
                    error = abs(charge["value"] - value) / size[cls, measure]
                    worst = max(worst, error)
                    assert error < TOLERANCE, (i, scenario, cls, measure, positions)
                    seen["charges"] += 1
                    seen["alternative_s"] += charge.get("alternative_s", False)
        assert ours["requirement"] == pytest.approx(theirs["requirement"], rel=1e-10)
        seen[ours["binding_scenario"]] += 1
    # The branches the comparison is there for were taken.
    print(rules, part, dict(seen), f"worst {worst:.1e}")  # pytest -s
    assert seen["LOW"] and seen["HIGH"] and seen["alternative_s"]


def test_a_bond_against_a_cds_and_the_reading_where_the_two_differ(monkeypatch):
    """One passage settled by the EBA, one the reference reads otherwise (WP 37)."""

    def both(*positions):
        theirs = reference.sbm(list(positions), "EU", "EUR")["requirement"]
        return library(list(positions), "EU")["requirement"], theirs

    # EBA Q&A 2023_6746: a bond against a CDS of one issuer, two curves at
    # 99.90 % for delta and one curve for curvature.
    leg = dict(risk_class="CSR_NON_SEC", measure="DELTA", bucket="5", name="X")
    ours, theirs = both(
        {**leg, "factor": "BOND", "tenor": 5.0, "amount": 1e6},
        {**leg, "factor": "CDS", "tenor": 5.0, "amount": -1e6},
    )
    # 99.80 % in the low scenario, 3 % of 1e6.
    assert ours == pytest.approx(30000.0 * (2.0 * 0.002) ** 0.5)
    assert theirs == pytest.approx(ours)
    bent = dict(risk_class="CSR_NON_SEC", measure="CURVATURE", bucket="5", name="X")
    ours, theirs = both(
        {**bent, "cvr_up": 100.0, "cvr_down": 0.0},
        {**bent, "cvr_up": -100.0, "cvr_down": 0.0},
    )
    assert ours == theirs == 0.0

    # MAR21.93 or the banks: the vega of inflation against a yield's.
    rate = dict(risk_class="GIRR", measure="VEGA", bucket="USD", tenor=1.0, amount=1e2)
    book = [
        {**rate, "factor": "YIELD", "underlying_tenor": 5.0},
        {**rate, "factor": "INFLATION"},
    ]
    for banks, rho in ((True, 0.4), (False, 1.0)):
        monkeypatch.setattr(reference, "GIRR_VEGA_DELTA_CORRELATION", banks)
        ours = library(book, "EU", girr_vega_delta_correlation=banks)
        theirs = reference.sbm(book, "EU", "EUR")["scenarios"]["MEDIUM"]
        ours = ours["scenarios"]["MEDIUM"]["classes"]["GIRR"]["VEGA"]["value"]
        assert ours == pytest.approx(1e2 * (2.0 + 2.0 * rho) ** 0.5)
        assert theirs["GIRR"]["VEGA"] == pytest.approx(ours)

    # Art. 325l(7): the vega of an inflation option.
    monkeypatch.setattr(reference, "EU_INFLATION_AND_BASIS_VEGA", False)
    ours, theirs = both(
        dict(
            risk_class="GIRR",
            measure="VEGA",
            bucket="USD",
            factor="INFLATION",
            tenor=1.0,
            amount=100.0,
        )
    )
    assert (ours, theirs) == (pytest.approx(100.0), 0.0)


def test_binding_refuses_what_it_does_not_read():
    fx = dict(risk_class="FX", measure="DELTA", bucket="USD", amount=1.0)
    book = dict(rules="BASEL", reporting_currency="EUR")
    qm.frtb_sbm_capital([fx], **book)
    for bad in (
        {**fx, "tenors": 1.0},
        {**fx, "tenor": 1.0},
        {**fx, "bucket": "USB"},
        {**fx, "amount": 1e200},
        {**fx, "measure": "GAMMA"},
        {**fx, "risk_class": "DRC"},
        {k: v for k, v in fx.items() if k != "amount"},
        dict(
            risk_class="GIRR",
            measure="DELTA",
            bucket="USD",
            factor="YIELD",
            name="OIS",
            amount=1.0,
        ),  # no tenor
        dict(risk_class="COMMODITY", measure="DELTA", bucket="2", name="X", amount=1.0),
    ):
        with pytest.raises(RuntimeError):
            qm.frtb_sbm_capital([bad], **book)
    with pytest.raises(RuntimeError):
        qm.frtb_sbm_capital([fx], rules="CH", reporting_currency="EUR")
    with pytest.raises(RuntimeError):
        qm.frtb_sbm_capital([fx], **book, erm2_bands={"DKK": 0.0225})
    with pytest.raises(RuntimeError):
        qm.frtb_sbm_capital(
            [fx], rules="EU", reporting_currency="EUR", erm2_bands={"DKR": 0.0225}
        )


def test_the_us_text_leaves_no_choice_on_the_vega_of_inflation():
    """Section .209(c)(3)(ii)(A): the option of the other rule sets is refused."""
    rate = dict(risk_class="GIRR", measure="VEGA", bucket="USD", tenor=1.0, amount=1e2)
    book = [
        {**rate, "factor": "YIELD", "underlying_tenor": 5.0},
        {**rate, "factor": "INFLATION"},
    ]
    vega = library(book, "US")["scenarios"]["MEDIUM"]["classes"]["GIRR"]["VEGA"]
    assert vega["value"] == pytest.approx(1e2 * 2.8**0.5)
    with pytest.raises(RuntimeError, match="applies the delta correlation"):
        library(book, "US", girr_vega_delta_correlation=False)


def test_no_default_rule_set_nor_currency():
    fx = dict(risk_class="FX", measure="DELTA", bucket="USD", amount=1.0)
    for missing in (dict(rules="EU"), dict(reporting_currency="EUR"), {}):
        with pytest.raises(TypeError):
            qm.frtb_sbm_capital([fx], **missing)
        with pytest.raises(TypeError):
            qm.frtb_curvature_risk_weight("FX", "USD", **missing)
    relief = qm.frtb_sbm_capital([fx], rules="EU_RELIEF", reporting_currency="EUR")
    assert (relief["applies_from"], relief["applies_to"]) == (
        "2027-01-01",
        "2029-12-31",
    )
    for rules, day in (("UK", "2027-01-01"), ("US", "2028-01-01")):
        later = qm.frtb_sbm_capital([fx], rules=rules, reporting_currency="EUR")
        assert (later["applies_from"], later["applies_to"]) == (day, None)
    eu = qm.frtb_sbm_capital([fx], rules="EU", reporting_currency="EUR")
    assert eu["applies_from"] is None and eu["applies_to"] is None

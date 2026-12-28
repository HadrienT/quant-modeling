"""The C++ of the securitisations against a second writing, and the bindings of the
indices and funds (blueprint/wp/37-frtb-sa.md §14).

`frtb_securitisation_reference.py` integrates the formula of the approaches numerically; the
C++ has its closed form. Same author: see its docstring.
"""

import random

import frtb_drc_reference as names
import frtb_securitisation_reference as reference
import pytest
import quantmodeling as qm

RULES = ["BASEL", "EU", "EU_RELIEF", "UK", "US"]


def random_tranche(rng, rules):
    a, d = sorted(rng.choice((0.0, rng.random(), 0.3 * rng.random())) for _ in range(2))
    if d == 0.0:
        d = rng.random() or 1.0
    t = {"attachment": a, "detachment": d, "senior": rng.random() < 0.5}
    kind = rng.choice(("", "resecuritisation") + ("simple",) * (rules != "US"))
    return {**t, kind: True} if kind else t


@pytest.mark.parametrize("rules", RULES)
def test_tranche_weights_agree(rules):
    rng = random.Random(f"tranches-{rules}")
    floors, uncapped = 0, 0
    for _ in range(2000):
        t = random_tranche(rng, rules)
        k = rng.choice((0.0, 0.08, 0.3 * rng.random(), rng.random()))
        again = t.get("resecuritisation", False)
        w = 0.0 if again and rules != "US" else rng.choice((0.0, rng.random()))
        unknown = 0.0 if again or rules == "US" else rng.choice((0.0, 0.03, 0.05, 0.2))
        pool = {"capital_charge": k, "delinquent_share": w, "unknown_share": unknown}
        n, lgd, retail = rng.choice((1.0, 10.0, 25.0, 300.0)), rng.random(), False
        facts = {"effective_number": n, "loss_given_default": lgd}

        ours = qm.frtb_tranche_risk_weight(
            {**t, **pool}, approach="SEC_SA", rules=rules
        )
        theirs = reference.sec_sa(t, rules, k, w, unknown)
        assert ours == pytest.approx(theirs, rel=1e-10)
        floors += ours <= 0.2
        uncapped += 0.2 < ours < 12.5
        if rules == "UK" and not again:
            years = rng.uniform(1.0, 5.0)
            ours = qm.frtb_tranche_risk_weight(
                {**t, **pool, **facts, "p_from_pool": True, "maturity": years},
                approach="SEC_SA",
                rules=rules,
            )
            theirs = reference.sec_sa(t, rules, k, w, unknown, (n, lgd, retail, years))
            assert ours == pytest.approx(theirs, rel=1e-10)
        if rules != "US" and not again:
            retail = rng.random() < 0.3
            ours = qm.frtb_tranche_risk_weight(
                {**t, **facts, "capital_charge": k, "retail": retail},
                approach="SEC_IRBA",
                rules=rules,
            )
            theirs = reference.sec_irba(t, rules, k, n, lgd, retail)
            assert ours == pytest.approx(theirs, rel=1e-10)
            i = rng.randrange(18)
            ours = qm.frtb_tranche_risk_weight(
                {**t, "rating": reference.rating_name(i, rules)},
                approach="SEC_ERBA",
                rules=rules,
            )
            assert ours == pytest.approx(reference.sec_erba(t, rules, i), rel=1e-14)
    assert floors > 50 and uncapped > 300  # neither end hides the formula


def amounts(rng):
    size = rng.choice((-1.0, 1.0)) * rng.lognormvariate(3.0, 1.0)
    return {"value": size, "maturity": rng.choice((0.0, 0.1, 0.4, 1.0, 7.0))}


def compare(ours, theirs, size):
    charges, total = theirs
    assert ours["buckets"].keys() == charges.keys()
    for bucket, charge in charges.items():
        got = ours["buckets"][bucket]["requirement"]
        assert got == pytest.approx(charge, abs=1e-13 * size)
    assert ours["requirement"] == pytest.approx(total, abs=1e-13 * size)
    return total


@pytest.mark.parametrize("rules", RULES)
def test_default_charges_agree(rules):
    rng = random.Random(f"securitisation-{rules}")
    seen = {"non_ctp": 0, "ctp": 0, "negative": 0}
    for _ in range(500):
        tranches = [
            {
                "pool": f"P{pool}",
                "tranche": rng.choice("ABC"),
                "asset_class": ("CORPORATE", "RMBS", "CLO")[pool % 3],
                "region": ("", "EUROPE", "ASIA")[pool % 3],
                **amounts(rng),
            }
            for pool in (rng.randrange(6) for _ in range(rng.randint(1, 25)))
        ]
        for x in tranches:  # one weight for a tranche
            x["risk_weight"] = 0.15 + 3.1 * (ord(x["tranche"]) - 65 + int(x["pool"][1]))
            x["risk_weight"] = min(x["risk_weight"], 12.5)
        size = sum(abs(x["value"]) for x in tranches)
        ours = qm.frtb_securitisation_default_charge(tranches, rules=rules)
        seen["non_ctp"] += compare(ours, reference.drc_non_ctp(tranches), size) > 0

        us = rules == "US"
        products = {}
        for i in range(8):
            if rng.random() < 0.5:
                products[i] = {"risk_weight": rng.uniform(0.15, 12.5)}
                continue
            bucket = rng.choice(names.BUCKETS_US if us else names.BUCKETS)
            weights = names.WEIGHTS_US[bucket] if us else names.WEIGHTS[rules]
            products[i] = {"bucket": bucket, "quality": rng.choice(sorted(weights))}
            if products[i]["quality"] != "DEFAULTED" and rng.random() < 0.2:
                products[i]["zero_weight"] = not us or bucket == "SOVEREIGN"
            products[i]["seniority"] = rng.choice(("COVERED", "SENIOR", "NON_SENIOR"))
        book = [
            {"index": f"I{i % 3}", "name": f"S{i}", **products[i], **amounts(rng)}
            for i in (rng.randrange(8) for _ in range(rng.randint(1, 15)))
        ]
        size = sum(abs(x["value"]) for x in book)
        ours = qm.frtb_correlation_trading_default_charge(book, rules=rules)
        seen["ctp"] += compare(ours, reference.drc_ctp(book, rules), size) > 0
        seen["negative"] += any(b["requirement"] < 0 for b in ours["buckets"].values())
    assert seen["non_ctp"] > 300 and seen["ctp"] > 300
    assert (seen["negative"] == 0) == (rules == "UK")


def index(n=20, **changes):
    names_ = [
        {
            "name": f"N{i}",
            "weight": 1 / n,
            "bucket": "5" if i % 2 else "6",
            "upper_quality": True,
            "quality": "UNRATED",
        }
        for i in range(n)
    ]
    x = {"name": "INDEX", "risk_class": "EQUITY", "constituents": names_}
    return {**x, "listed": True, "capitalisation": 50e9, **changes}


def test_an_index_from_python():
    one = qm.frtb_index_as_one_name(index(), rules="EU")
    assert one == {"allowed": True, "refusal": None, "bucket": "12"}
    one = qm.frtb_index_as_one_name(index(n=10), rules="EU")
    assert not one["allowed"] and "fewer than 20" in one["refusal"]

    spot = {"risk_class": "EQUITY", "measure": "DELTA", "bucket": "12"}
    spot.update(factor="SPOT", name="INDEX", amount=1000.0)
    delta = qm.frtb_index_look_through(index(), [spot], rules="EU")
    assert sum(x["amount"] for x in delta) == pytest.approx(1000.0)

    def held(move):
        return 1000.0 * (1.0 + move)

    curvature = qm.frtb_index_curvature(index(), 1000.0, 1000.0, held, rules="EU")
    capital = qm.frtb_sbm_capital(
        delta, curvature, rules="EU", reporting_currency="EUR"
    )
    assert capital["requirement"] > 0
    assert max(abs(x["up"]) for x in curvature) < 1e-9

    def default(name, loss):
        return 1000.0 * (1.0 - loss / 20)

    x = qm.frtb_index_default_exposures(index(), 1000.0, 1.0, default, rules="EU")
    charge = qm.frtb_default_risk_charge(x, rules="EU")
    assert charge["requirement"] == pytest.approx(150.0)


def test_a_fund_from_python():
    facts = {"visible_share": 0.6, "mandate_known": True, "daily_quotes": True}
    assert "PARTIAL_LOOK_THROUGH" in qm.frtb_fund_treatments(facts, rules="UK")
    assert "PARTIAL_LOOK_THROUGH" not in qm.frtb_fund_treatments(facts, rules="EU")
    one = qm.frtb_fund_as_equity("FUND", 1000.0, rules="EU")
    capital = qm.frtb_sbm_capital([one["delta"]], rules="EU", reporting_currency="EUR")
    assert capital["requirement"] == pytest.approx(700.0)
    assert one["sensitivities_apart"] and one["default_apart"]
    assert qm.frtb_fund_default_weight({"CCC": 0.5}, rules="BASEL") == 0.5 * 0.65


def test_what_the_bindings_refuse():
    t = {"attachment": 0.1, "detachment": 0.2, "capital_charge": 0.08}
    for bad, approach, why in (
        (t, "SSFA", "SEC_IRBA, SEC_ERBA or SEC_SA"),
        ({**t, "rating": "AAA"}, "SEC_SA", "rating"),
        ({"attachment": 0.1}, "SEC_SA", "detachment"),
    ):
        with pytest.raises(Exception, match=why):
            qm.frtb_tranche_risk_weight(bad, approach=approach, rules="EU")

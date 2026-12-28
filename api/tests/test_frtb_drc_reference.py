"""The C++ default risk charge and residual risk add-on against a second one.

`frtb_drc_reference.py` was written from the texts alone, by a separate agent
that had not seen the C++ (blueprint/wp/37-frtb-sa.md, "Lot 3"; for the UK and
the US, another agent and §12). Both compute
the same random portfolios, bucket by bucket.

`FRTB_PORTFOLIOS=5000 pytest api/tests/test_frtb_drc_reference.py` runs more
than the default four hundred portfolios per rule set.
"""

import collections
import itertools
import os
import random

import frtb_drc_reference as reference
import pytest
import quantmodeling as qm

PORTFOLIOS = int(os.environ.get("FRTB_PORTFOLIOS", "400"))
#: Relative to the gross size of the portfolio. Ninety-six thousand portfolios stay
#: below 1e-14.
TOLERANCE = 1e-13

RATINGS = ("AAA", "AA", "A", "BBB", "BB", "B", "CCC")
STEPS = tuple(f"CQS{k}" for k in range(1, 7))
BUCKETS = ("CORPORATE", "SOVEREIGN", "LOCAL_GOVERNMENT")
DEBT = ("COVERED", "SENIOR", "NON_SENIOR")


def random_portfolio(rng, rules):
    """Few obligors, so that ranks, maturities and signs meet inside each."""
    us = rules == "US"
    steps = rules in ("EU", "EU_RELIEF")
    qualities = (STEPS if steps else RATINGS) + ("UNRATED", "DEFAULTED")
    buckets = reference.BUCKETS_US if us else BUCKETS
    bucket = {f"N{i}": rng.choice(buckets) for i in range(rng.choice((1, 3, 12)))}
    out = []
    for _ in range(rng.randint(1, 25)):
        name = rng.choice(sorted(bucket))
        kind = rng.choice(
            (
                "BOND",
                "CDS",
                "EQUITY",
                "EQUITY_DERIVATIVE",
                "DEBT_DERIVATIVE",
                "UNLINKED",
            )
        )
        if us and bucket[name] == "PSE_GSE" and kind.startswith("EQUITY"):
            kind = "BOND"  # a bucket for debt; a GSE's shares: tests/testFrtbDefaultRisk.cpp
        size = rng.choice((-1.0, 1.0)) * rng.lognormvariate(3.0, 1.0)
        p = {
            "obligor": name,
            "bucket": bucket[name],
            "quality": rng.choice(
                sorted(reference.WEIGHTS_US[bucket[name]]) if us else qualities
            ),
            "zero_weight": False,
            "seniority": (
                "EQUITY"
                if kind.startswith("EQUITY")
                else rng.choice(
                    DEBT
                    + ("EQUITY",) * (kind == "UNLINKED" and bucket[name] != "PSE_GSE")
                )
            ),
            "kind": kind,
        }
        p["zero_weight"] = rng.random() < 0.1 and p["quality"] != "DEFAULTED"
        if us:
            p["zero_weight"] = p["zero_weight"] and p["bucket"] == "SOVEREIGN"
            pse_gse = p["bucket"] in ("PSE_GSE", "DEFAULTED")
            if pse_gse and p["seniority"] == "SENIOR" and rng.random() < 0.5:
                p["issuer_class"] = rng.choice(("US_PSE", "GSE_GUARANTEED"))
            if kind == "BOND" and rng.random() < 0.4:
                p["hedged_maturity"] = rng.choice((0.1, 0.4, 2.0))
        if kind != "EQUITY":
            p["maturity"] = rng.choice((0.0, 0.1, 0.25, 0.4, 0.9, 1.0, 3.0))
        elif rules in ("EU_RELIEF", "US") and rng.random() < 0.4:
            p["hedged_maturity"] = rng.choice((0.1, 0.4, 2.0))
        if kind == "BOND":
            p.update(face=size, value=size * rng.uniform(0.1, 1.3))
        elif kind == "CDS":
            p.update(notional=size, value=abs(size) * rng.uniform(-0.9, 0.3))
        else:
            p["value"] = size
        after = p["value"] * rng.choice((0.0, rng.uniform(-3.0, 3.0)))
        if kind == "EQUITY_DERIVATIVE":
            p["value_at_zero"] = after
        elif kind == "UNLINKED":
            p["value_at_default"] = after
        elif kind == "DEBT_DERIVATIVE":
            p["value_zero_recovery"] = after
            p["value_lgd_recovery"] = after + rng.random() * (p["value"] - after) * 1.2
        out.append(p)
    return out


NAMES = {
    "kind": "instrument",
    "face": "notional",
    "value_at_default": "value_at_zero",
    "value_zero_recovery": "value_at_zero",
    "value_lgd_recovery": "value_at_recovery",
}


def library(positions, rules, **options):
    return qm.frtb_default_risk_charge(
        [{NAMES.get(k, k): v for k, v in p.items()} for p in positions],
        rules=rules,
        **options,
    )


@pytest.mark.parametrize("rules", ["BASEL", "EU", "EU_RELIEF", "UK", "US"])
@pytest.mark.parametrize("part", range(4))
def test_random_portfolios_agree(rules, part):
    rng = random.Random(f"drc-{rules}-{part}")
    seen, worst = collections.Counter(), 0.0
    for _ in range(-(-PORTFOLIOS // 4)):
        positions = random_portfolio(rng, rules)
        shares, derivatives = rng.random() < 0.5, rng.random() < 0.5
        derivatives = derivatives and rules in ("EU_RELIEF", "UK")
        theirs = reference.drc(
            positions,
            rules,
            cash_equity_maturity="THREE_MONTHS" if shares else "ONE_YEAR",
            equity_derivatives_at_three_months=derivatives,
        )
        ours = library(
            positions,
            rules,
            shares_at_three_months=shares,
            equity_derivatives_at_three_months=derivatives,
        )
        size = sum(map(abs, ours["gross"])) or 1.0
        pairs = [(ours["requirement"], theirs["requirement"])]
        assert ours["buckets"].keys() == theirs["buckets"].keys()
        for b in ours["buckets"]:
            a, c = ours["buckets"][b], theirs["buckets"][b]
            pairs += [
                (a["net_long"], c["long"]),
                (a["net_short"], c["short"]),
                (a["requirement"], c["requirement"]),
            ]
            assert a["hedge_benefit_ratio"] == pytest.approx(
                c["hedge_benefit_ratio"], abs=1e-9
            )
            seen["hedged"] += a["net_long"] > 0 < a["net_short"]
            seen["floored"] += a["net_long"] > 0 == a["requirement"]
        for a, c in pairs:
            worst = max(worst, abs(a - c) / size)
            assert abs(a - c) <= TOLERANCE * size, (a, c, positions)
    print(rules, part, dict(seen), f"worst {worst:.1e}")  # pytest -s
    assert seen["hedged"] > 20 and seen["floored"] > 5


@pytest.mark.parametrize("rules", ["BASEL", "EU", "EU_RELIEF", "UK", "US"])
def test_every_residual_risk_agrees(rules, monkeypatch):
    # The prudent reading of the C++ (WP 37 §12, reading 6).
    monkeypatch.setattr(reference, "REALISED_VOLATILITY_IS_EXOTIC_US", True)
    names = ["listed", "clearable", "back_to_back"]
    names += ["simple_option"] if rules == "US" else []
    risks = (
        "LONGEVITY WEATHER NATURAL_DISASTER FUTURE_REALISED_VOLATILITY OTHER_EXOTIC "
        "PATH_DEPENDENT FORWARD_START COMPOUND DISCONTINUOUS HOLDER_MODIFIES_TERMS "
        "BERMUDAN QUANTO MULTI_UNDERLYING SAME_CURRENCY_CMS_SPREAD BEHAVIOURAL "
        "CORRELATION_TRADING"
    ).split()
    sets = [[], *([r] for r in risks), *map(list, itertools.permutations(risks, 2))]
    for reasons in sets:
        for flags in itertools.product((False, True), repeat=len(names)):
            flags = dict(zip(names, flags))
            ours = qm.frtb_residual_risk_add_on(
                [{"notional": 1e6, "risks": reasons, **flags}], rules=rules
            )
            theirs = reference.rrao(
                [{"notional": 1e6, "reasons": reasons, **flags}], rules
            )
            assert ours == pytest.approx(theirs["requirement"], abs=1e-9), reasons


def test_the_floor_of_three_months(monkeypatch):
    """EBA Q&A 2024_7129; and what both files read before it was found."""
    share = dict(obligor="X", bucket="CORPORATE", quality="CQS2", seniority="EQUITY")
    book = [
        {**share, "kind": "EQUITY", "value": 100.0},
        {
            **share,
            "kind": "EQUITY_DERIVATIVE",
            "value": 0.0,
            "value_at_zero": 100.0,
            "maturity": 0.1,
        },
    ]
    assert library(book, "EU")["requirement"] == pytest.approx(0.03 * 75.0)
    assert reference.drc(book, "EU")["requirement"] == pytest.approx(0.03 * 75.0)
    monkeypatch.setattr(reference, "EU_FLOOR_WHEN_OFFSETTING", False)
    assert reference.drc(book, "EU")["requirement"] == pytest.approx(0.03 * 90.0)


def test_binding_refuses_what_it_does_not_read():
    good = dict(
        obligor="X",
        bucket="CORPORATE",
        quality="CQS3",
        seniority="SENIOR",
        instrument="CDS",
        value=0.0,
        notional=100.0,
        maturity=5.0,
    )
    out = qm.frtb_default_risk_charge([good], rules="EU")
    assert out["gross"] == [75.0] and out["rules"] == "EU"
    assert out["requirement"] == pytest.approx(4.5)
    for bad, message in (
        ({**good, "maturities": 5.0}, "maturities"),
        ({**good, "bucket": "SECURITISATION"}, "a charge of its own"),
        ({**good, "bucket": "SECURITISATION_CTP"}, "a charge of its own"),
        ({**good, "instrument": "TRANCHE"}, "TRANCHE"),
        ({**good, "seniority": "MEZZANINE"}, "MEZZANINE"),
        ({**good, "quality": "BBB"}, "BBB"),
        ({k: v for k, v in good.items() if k != "seniority"}, "seniority"),
        ({k: v for k, v in good.items() if k != "maturity"}, "maturity"),
        ({**good, "notional": 0.0}, "notional is zero"),
        ({**good, "value": 101.0}, "worth more"),
        ({**good, "instrument": "BOND", "value": 98.0, "notional": 1e6}, "per 100"),
        ({**good, "zero_weight": True, "quality": "DEFAULTED"}, "defaulted"),
    ):
        with pytest.raises(RuntimeError, match=message):
            qm.frtb_default_risk_charge([bad], rules="EU")
    us = {**good, "quality": "SPECULATIVE"}
    assert qm.frtb_default_risk_charge([us], rules="US")["buckets"].keys() == {
        "CORPORATE",
        "SOVEREIGN",
        "PSE_GSE",
        "DEFAULTED",
    }
    for bad, rules, message in (
        (good, "US", "CQS3"),
        ({**us, "bucket": "LOCAL_GOVERNMENT"}, "US", "no bucket LOCAL_GOVERNMENT"),
        ({**good, "bucket": "PSE_GSE"}, "EU", "no bucket PSE_GSE"),
        ({**us, "quality": "DEFAULTED"}, "US", "DEFAULTED"),
        ({**us, "zero_weight": True}, "US", "sovereigns only"),
        ({**us, "issuer_class": "FHLB"}, "US", "FHLB"),
        ({**us, "issuer_class": "US_PSE"}, "US", "goes with the bucket PSE_GSE"),
        ({**good, "issuer_class": "US_PSE"}, "EU", "issuer class"),
    ):
        with pytest.raises(RuntimeError, match=message):
            qm.frtb_default_risk_charge([bad], rules=rules)
    with pytest.raises(RuntimeError, match="simple options"):
        qm.frtb_residual_risk_add_on(
            [{"notional": 1.0, "risks": ["QUANTO"], "simple_option": True}], rules="UK"
        )
    exotic = dict(notional=1.0, risks=["WEATHER"])
    assert qm.frtb_residual_risk_add_on([exotic], rules="EU") == 0.01
    for bad in ({**exotic, "listing": True}, {"risks": []}, {"notional": 1.0}):
        with pytest.raises(RuntimeError):
            qm.frtb_residual_risk_add_on([bad], rules="EU")
    for call in (qm.frtb_default_risk_charge, qm.frtb_residual_risk_add_on):
        with pytest.raises(TypeError):
            call([])

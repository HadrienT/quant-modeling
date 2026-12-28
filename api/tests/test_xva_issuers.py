"""The credit curve of a named issuer in the xVA (#928), on the real C++ library,
the fake store of the xVA tests and the made-up CDS trades of the issuer curves.

Properties: with the switch off nothing changes and an issuer is refused; with it
on, the simulation and the sensitivities run on the curve of the trades; an issuer
without a usable curve keeps its rating's figures, to the bit, and says why; a
recorded run replays on its own curves.
"""

from __future__ import annotations

import math
from dataclasses import replace
from datetime import timedelta

import pytest

import quantmodeling as qm
from api.app import db, portfolio_xva
from api.app import replay as valuation_replay
from api.app import xva_record
from api.app.xva import issuers
from api.app.xva.market import _spreads
from api.tests import test_issuer_credit as cds
from api.tests.test_portfolio_xva import _pf, _swap
from api.tests.test_xva import PATHS, _recorded, client, run, store  # noqa: F401

JPM = issuers.ISSUERS["jpmorgan_chase"].red_entity


@pytest.fixture
def trades(monkeypatch):
    """The switch on, and JPMorgan's trades in the store. The list may be changed
    by a test, `publish` making it a new day."""
    monkeypatch.setenv("QM_XVA_CDS", "1")
    monkeypatch.setattr(issuers, "_last", None)
    monkeypatch.setattr(issuers, "MAX_AGE_DAYS", 10**6)
    monkeypatch.setattr(db, "table_last_date", lambda table, column: cds.DAY)
    rows = [replace(t, red_entity=JPM) for t in cds.bank_trades()]
    monkeypatch.setattr(db, "dtcc_cds_messages", lambda since, until: list(rows))
    monkeypatch.setattr(db, "dtcc_swap_curves", lambda product, since: cds.SWAPS)
    return rows


def refused(**body) -> str:
    r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
    assert r.status_code == 422, r.text
    return r.text


def test_without_the_switch_an_issuer_is_refused(monkeypatch):
    monkeypatch.delenv("QM_XVA_CDS", raising=False)
    assert "by rating only" in refused(counterparty_issuer="jpmorgan_chase")
    assert "by rating only" in refused(own_issuer="jpmorgan_chase")


def test_the_switch_alone_changes_no_figure(trades, monkeypatch):
    on = run()
    monkeypatch.delenv("QM_XVA_CDS")
    off = run()
    for body in (on, off):
        del body["compute_ms"]
    assert on == off


def test_an_unknown_issuer_is_refused_by_name(trades):
    assert "acme" in refused(counterparty_issuer="acme")


def test_the_simulation_runs_on_the_curve_of_the_trades(trades):
    """The CVA is −LGD Σ E[D V⁺] PD with the default probabilities of the CDS: on
    the same paths, only they differ from the rating's run."""
    named = run(counterparty_issuer="jpmorgan_chase", own_issuer=None)
    party = named["market"]["counterparty"]
    assert party["source"] == "cds" and party["issuer"] == "JPMorgan Chase"
    assert party["not_cds"] is None
    # The hazard rates the trades were made from.
    assert party["hazards"][:-1] == pytest.approx(cds.BANK_CURVE[1], rel=1e-6)
    assert [q["trades"] for q in party["quotes"]] == [2, 2, 3, 2]
    again = qm.cds_legs(5.0, 0.01, party["times"], party["hazards"], *cds.DISCOUNT, 0.4)
    assert party["spread"] == pytest.approx(again["par_spread"], rel=1e-12)

    flat = run()
    assert flat["market"]["own"] == named["market"]["own"]
    assert named["exposure"]["epe"] == pytest.approx(flat["exposure"]["epe"], rel=0.05)
    ratio = named["adjustments"]["cva"]["value"] / flat["adjustments"]["cva"]["value"]
    # The exposure of a swap at par spreads over its ten years: what counts is
    # close to the mean hazard rate over them.
    survival = qm.survival_probabilities(party["times"], party["hazards"], [10.0])[0]
    assert ratio == pytest.approx(
        -math.log(survival) / 10.0 / flat["market"]["counterparty"]["hazard"], rel=0.15
    )
    assert "CDS trades published by DTCC" in " ".join(named["warnings"])
    assert "not on one scale" in " ".join(named["warnings"])
    assert "Named issuers" in [s["title"] for s in named["methodology"]]
    assert "Credit curves" not in [s["title"] for s in named["methodology"]]
    assert "Named issuers" not in [s["title"] for s in flat["methodology"]]


def test_after_the_last_quote_the_level_does_not_depend_on_what_traded(trades):
    """A curve that rises: the ten-year spread is the one of the last quote,
    whatever maturities are quoted before it."""

    def ten_year() -> float:
        issuers._last = None
        party = run(counterparty_issuer="jpmorgan_chase")["market"]["counterparty"]
        assert party["times"][-1] == issuers.HELD_UNTIL
        legs = qm.cds_legs(
            10.0, 0.01, party["times"], party["hazards"], *cds.DISCOUNT, 0.4
        )
        return legs["par_spread"]

    whole = ten_year()
    trades[:] = [t for t in trades if t.maturity == cds.M6]
    # A trade at six years alone is settled by a published spread there.
    trades += [replace(cds.published(cds.M6), red_entity=JPM)]
    assert ten_year() == pytest.approx(whole, rel=0.03)
    last_step = qm.cds_legs(10.0, 0.01, *cds.BANK_CURVE, *cds.DISCOUNT, 0.4)
    assert last_step["par_spread"] > 1.1 * whole


def test_the_banks_own_curve_moves_its_dva_only_through_its_default(trades):
    flat = run(portfolio="balanced")
    own = run(portfolio="balanced", own_issuer="jpmorgan_chase")
    assert own["market"]["own"]["source"] == "cds"
    assert own["market"]["counterparty"] == flat["market"]["counterparty"]
    assert own["adjustments"]["dva"]["value"] != flat["adjustments"]["dva"]["value"]


@pytest.mark.parametrize("key", [k for k, i in issuers.ISSUERS.items() if i.reference_missing])  # fmt: skip
def test_a_european_bank_keeps_the_figures_of_its_rating(trades, key):
    flat, named = run(counterparty_rating="A"), run(
        counterparty_rating="A", counterparty_issuer=key
    )
    assert named["adjustments"] == flat["adjustments"]
    party = named["market"]["counterparty"]
    assert party["source"] == "rating" and party["issuer"]
    assert "side of the coupon" in party["not_cds"]
    assert any(party["not_cds"] in w for w in named["warnings"])


def test_an_issuer_without_a_usable_curve_says_why(trades, monkeypatch):
    def reason() -> str:
        monkeypatch.setattr(issuers, "_last", None)
        party = run(counterparty_issuer="jpmorgan_chase")["market"]["counterparty"]
        assert party["source"] == "rating" and party["hazards"] is None
        return party["not_cds"]

    # No trade of another bank.
    other = run(counterparty_issuer="citigroup")["market"]["counterparty"]
    assert "CDS trades of Citigroup" in other["not_cds"]
    # A curve that stops at three years would be held flat to the tenth.
    short = [replace(cds.published(cds.M3), red_entity=JPM) for _ in range(2)]
    trades[:] = short
    assert "3.1 years left" in reason()
    trades[:] = []
    assert "CDS trades of JPMorgan Chase" in reason()
    monkeypatch.setattr(issuers, "MAX_AGE_DAYS", 5)
    monkeypatch.setattr(
        db, "table_last_date", lambda table, column: cds.DAY - timedelta(days=4000)
    )
    assert "latest CDS trades in the store are from" in reason()
    monkeypatch.setattr(db, "table_last_date", lambda table, column: None)
    assert "No CDS trade in the store" in reason()


def test_a_day_of_trades_is_read_once(trades, monkeypatch):
    reads = []
    rows = list(trades)
    monkeypatch.setattr(
        db, "dtcc_cds_messages", lambda since, until: reads.append(until) or rows
    )
    for _ in range(2):
        run(counterparty_issuer="jpmorgan_chase", own_issuer="citigroup")
    assert reads == [cds.DAY]


def test_swap_curves_that_land_after_the_trades_are_read(trades, monkeypatch):
    monkeypatch.setattr(db, "dtcc_swap_curves", lambda product, since: {})
    body = {"counterparty_issuer": "jpmorgan_chase"}
    assert run(**body)["market"]["counterparty"]["source"] == "rating"
    monkeypatch.setattr(db, "dtcc_swap_curves", lambda product, since: cds.SWAPS)
    monkeypatch.setattr(
        db,
        "table_last_date",
        lambda table, column: cds.DAY + timedelta(days="swap" in table),
    )
    assert run(**body)["market"]["counterparty"]["source"] == "cds"


def test_the_sensitivities_take_the_spreads_of_the_curve(trades):
    body = {"paths": PATHS, "counterparty_issuer": "jpmorgan_chase"}
    r = client.post("/api/xva/sensitivities", json=body)
    assert r.status_code == 200, r.text
    levels = [row["level"] for row in r.json()["counterparty_spreads"]]
    # Six months, one, three, five and ten years: the hazard rate is flat up to
    # the first maturity, then rises, and so do the spreads.
    assert len(levels) == 5 and levels[0] == pytest.approx(levels[1], rel=1e-9)
    assert levels[1] < levels[2] < levels[3] < levels[4]
    whole = run(counterparty_issuer="jpmorgan_chase", paths=20000)
    assert r.json()["adjustments"]["cva"]["value"] == pytest.approx(
        whole["adjustments"]["cva"]["value"], rel=0.1
    )


def test_a_rating_has_one_spread_at_every_tenor():
    party = issuers.CreditInput(rating="A", spread=0.01, hazard=0.02, as_of=cds.DAY)
    assert _spreads(party, (1.0, 5.0), None, 0.4) == [(1.0, 0.01), (5.0, 0.01)]


def test_a_run_on_cds_replays_on_its_own_curves(store, trades, monkeypatch):
    event = _recorded(
        store, counterparty_issuer="jpmorgan_chase", own_issuer="barclays"
    )
    recorded = event["payload"]["request"][xva_record.CREDIT_CURVES]
    assert [c["source"] for c in recorded] == ["cds", "rating"]
    names = [i["name"] for i in event["payload"]["market_inputs"]]
    assert "cds_curve:JPMorgan Chase" in names and "credit_spread:A" in names
    # Two weeks later its trades are gone, and the switch is off again.
    trades.clear()
    monkeypatch.setattr(issuers, "_last", None)
    monkeypatch.delenv("QM_XVA_CDS")
    result = xva_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    assert result.differences == [] and result.replayed == result.recorded


def test_a_run_that_fell_back_on_the_rating_replays_on_it(store, trades, monkeypatch):
    """Its bank has a curve since, or the switch is off: the run had neither."""
    rows = list(trades)
    trades.clear()
    event = _recorded(store, counterparty_issuer="jpmorgan_chase")
    trades += rows
    monkeypatch.setattr(issuers, "_last", None)
    again = xva_record.replay(event)
    assert again.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    monkeypatch.delenv("QM_XVA_CDS")
    again = xva_record.replay(event)
    assert again.outcome == valuation_replay.ReplayOutcome.REPRODUCED


def test_a_portfolios_counterparty_can_be_a_named_issuer(trades):
    pf = _pf(_swap(0.04))
    party = next(c for c in pf.counterparties if c.id == "example-corporate")
    party.issuer = "jpmorgan_chase"
    req = portfolio_xva.PortfolioXvaRequest(
        portfolio=pf,
        netting_set_id="example-corporate-isda",
        own_issuer="barclays",
        paths=PATHS,
    )
    asked = portfolio_xva.request(req)
    assert asked.counterparty_issuer == "jpmorgan_chase"
    assert asked.own_issuer == "barclays"
    market = portfolio_xva.compute(req)[1].market
    assert market.counterparty.source == "cds" and market.own.source == "rating"

"""The library's products on one share in a portfolio's netting set (#173,
#154 M8): digital, barrier, average, lookback and the notes built on them.

Properties: a digital is its closed form; a knock-out and its knock-in are the
European; a product keeps the fixings its share has already made, on the
stored closes; what the standardised approach describes stays under it, the
rest goes to the internal model; every single-share product of the library is
simulated or left out by name; beside them the other trades keep their
figures to the bit; what has no sensitivity, or no jump at default, says so.
"""

from __future__ import annotations

import math
from datetime import date, timedelta
from types import SimpleNamespace

import pytest

from api.app import compute_slots, db, portfolio_models, product_templates
from api.app import portfolio_scripts as ps
from api.app import xva_record
from api.app.portfolio_schemas import ScriptSpec, add_years
from api.app.xva import calculation
from api.app.xva_schemas import XvaRequest, XvaResponse
from api.tests.test_portfolio_xva import (  # noqa: F401 — fixture `shares`
    SHARE,
    _option,
    _pf,
    _swap,
    ledger,
    post,
    risks,
    shares,
)
from api.tests.test_xva import AS_OF, store  # noqa: F401 — fixture

#: Six months before the valuation date.
BOOKED = AS_OF - timedelta(days=182)


def _book(product, terms=None, start=BOOKED, underlying="AAA", **more):
    return ps.book(product, terms or {}, start, underlying, **more)


def _close(d: date, ticker="AAA") -> float:
    return [c for day, c in SHARE(ticker, date(2020, 1, 1)) if day <= d][-1]


def _pf_of(*specs, **more):
    pf = _pf(*specs, **more)
    for t, spec in zip(pf.transactions, specs, strict=True):
        t.trade_date = min(getattr(spec, "start", t.trade_date), AS_OF)
    return pf


def _phi(x: float) -> float:
    return 0.5 * math.erfc(-x / math.sqrt(2.0))


def test_a_digital_of_the_ledger_is_its_closed_form():
    booked = _book("digital-call", {"strike": 1.02, "payout": 250.0})
    body = ledger(_pf_of(booked, quantity=10.0))
    (trade,) = body["trades"]
    assert (trade["kind"], trade["underlying"]) == ("equity_digital", "AAA")
    assert trade["notional"] == 250.0 and trade["payer"] is True
    strike = 1.02 * _close(booked.start)
    assert trade["fixed_rate"] == pytest.approx(strike, rel=1e-12)
    assert trade["value_today_error"] is None and body["pilot_paths"] == 0
    # The share's volatility is calibrated on this very strike and date.
    (e,) = body["market"]["equities"]
    assert e["calibration_strike"] == pytest.approx(strike)
    T, vol = trade["maturity"], e["market_volatility"]
    # Black's formula at a rate between 3 and 6 %: digitals of the two rates.
    low, high = sorted(
        2500.0
        * math.exp(-r * T)
        * _phi(
            (math.log(e["spot"] / strike) + (r - 0.015 - 0.5 * vol**2) * T)
            / (vol * math.sqrt(T))
        )
        for r in (0.03, 0.06)
    )
    assert low < trade["value_today"] < high
    # The standardised approach reads it as a collar.
    assert body["capital"]["method"] == "sa_ccr"
    assert "collar" in body["capital"]["method_reason"]
    assert any("depends on the smile" in w and "Trade 0" in w for w in body["warnings"])


def test_a_barrier_an_average_and_a_lookback_are_simulated_on_their_own_dates():
    call = _book("european-call", {"strike": 1.0})
    out = _book("up-and-out-call", {"strike": 1.0, "barrier": 1.1})
    average = _book("asian-call", {"strike": 1.0})
    highest = _book("fixed-lookback-call", {"strike": 1.0})
    body = ledger(_pf_of(call, out, average, highest, quantity=1000.0))
    kinds = [t["kind"] for t in body["trades"]]
    assert kinds == ["equity_option"] + 3 * ["equity_script"]
    assert not any("eft out" in w for w in body["warnings"])
    european, knocked, mean, high = (t["value_today"] for t in body["trades"])
    assert 0.0 <= knocked < european < high
    assert 0.0 < mean < european
    assert all(t["value_today_error"] > 0 for t in body["trades"][2:])
    # The dates of the contract are read, not kept: a cube of a few dozen
    # dates for the daily barrier.
    assert len(body["exposure"]["times"]) < 40
    # What each has read so far is the stored closes.
    fixed = body["trades"][2]["fixings"]
    assert len(fixed) == sum(
        d <= AS_OF for d in ps.event_dates(average.script, average.start)
    )
    for day, level in fixed.items():
        assert level == pytest.approx(_close(date.fromisoformat(day)))
    # A barrier and a lookback have no supervisory description.
    assert body["capital"]["method"] == "internal_model"
    assert "written as a script" in body["capital"]["method_reason"]


def test_a_barrier_never_reached_is_the_european_and_one_already_hit_is_nothing():
    far = _book("up-and-out-call", {"strike": 1.0, "barrier": 50.0})
    hit = _book("up-and-out-call", {"strike": 0.5, "barrier": 0.6})
    call = _book("european-call", {"strike": 1.0})
    body = ledger(_pf_of(call, far, hit, quantity=100.0))
    european, alive, dead = body["trades"]
    assert alive["value_today"] == pytest.approx(
        european["value_today"], abs=4 * alive["value_today_error"]
    )
    assert alive["standalone_cva"] == pytest.approx(
        european["standalone_cva"], rel=0.05
    )
    assert dead["value_today"] == 0.0 and dead["standalone_cva"] == 0.0


def test_an_average_keeps_the_standardised_approach():
    average = _book("asian-call", {"strike": 1.0})
    body = ledger(_pf_of(average, quantity=1000.0))
    assert body["capital"]["method"] == "sa_ccr"
    assert "average so far" in body["capital"]["method_reason"]
    assert body["capital"]["ead_today"] > 0
    # Less moved by the share than the European: its average has begun.
    assert body["trades"][0]["value_today_error"] > 0


def test_beside_them_the_other_trades_keep_their_figures():
    """The rest of the netting set is valued on the same scenarios, when the
    product brings no date of its own to the exposure and does not set the
    share's volatility."""
    option = _option(100.0, years=2)
    other = _book("digital-put", {"strike": 1.0}, underlying="BBB", start=AS_OF)
    alone = ledger(_pf_of(option, _option(90.0, underlying="BBB")))
    # Correlated on the same weeks: the first share's trade is the same.
    beside = ledger(_pf_of(option, _option(90.0, underlying="BBB"), other))
    for figure in ("value_today",):
        assert beside["trades"][0][figure] == alone["trades"][0][figure]
    assert beside["trades"][2]["kind"] in ("equity_digital", "equity_script")


def test_a_sold_note_is_owed_and_collateral_and_margin_work_with_scripts():
    note = _book("reverse-convertible")
    barrier = _book("down-and-in-put", {"strike": 1.0, "barrier": 0.8})
    pf = _pf_of(note, barrier, quantity=-100.0, netting_set="example-dealer-vm")
    body = ledger(pf, "example-dealer-vm")
    assert all(t["value_today"] <= 0 for t in body["trades"])
    assert body["exposure"]["epe"] < 0.2 * abs(body["value_today"])
    assert body["exposure_uncollateralised"] is not None


def test_a_jump_at_default_takes_a_digital_and_refuses_a_script():
    digital = _book("digital-call", {"strike": 1.0})
    plain = ledger(_pf_of(digital))
    jumped = ledger(_pf_of(digital), jump_at_default={"AAA": -0.4})
    # Bought, it loses with its share: right-way.
    assert (
        0
        > jumped["trades"][0]["standalone_cva"]
        > 0.8 * (plain["trades"][0]["standalone_cva"])
    )
    r = post(_pf_of(_book("asian-call")), jump_at_default={"AAA": -0.4})
    assert r.status_code == 422
    assert "Trade 0" in r.json()["message"] and "script" in r.json()["message"]


def test_the_sensitivities_leave_them_out_and_say_so():
    digital, average = _book("digital-call"), _book("asian-call")
    r = risks(_pf_of(_swap(0.047), digital, average))
    assert r.status_code == 200, r.text
    warned = r.json()["warnings"]
    assert any("Trade 1: a digital option is not" in w for w in warned)
    assert any("Trade 2: a script on a share" in w for w in warned)
    swap = risks(_pf(_swap(0.047))).json()
    assert r.json()["adjustments"] == swap["adjustments"]
    r = risks(_pf_of(digital))
    assert r.status_code == 422 and "holds a digital option." in r.text
    r = risks(_pf_of(average))
    assert r.status_code == 422 and "a script on a share, valued by" in r.text


def _single_share() -> list:
    found = map(product_templates.get, product_templates.templates())
    return [
        t.slug
        for t in found
        if t.market != "rates" and t.underlyings == 1 and not t.quanto
    ]


#: Those with a choice to make that is not an American option's.
CHOICES = {"chooser", "compound"}


@pytest.mark.parametrize("start", [AS_OF, BOOKED], ids=["new", "seasoned"])
def test_every_product_on_one_share_is_simulated_or_left_out_by_name(start):
    slugs = _single_share()
    assert len(slugs) > 30 and CHOICES < set(slugs)
    specs = [_book(slug, start=start) for slug in slugs]
    live = [s for s in specs if s.expiry > AS_OF]
    # More of them than one pilot holds: they are fitted in several.
    body = ledger(_pf_of(*live), paths=1000)
    said, kept = [], set()
    for k, spec in enumerate(live):
        said += [
            spec.product + w.removeprefix(f"Trade {k}")
            for w in body["warnings"]
            if w.startswith(f"Trade {k}:") and "eft out" in w
        ]
        if f"Trade {k}" in {t["description"] for t in body["trades"]}:
            kept.add(spec.product)
    for spec in live:
        name = spec.product
        if spec.product in CHOICES:
            assert name not in kept
            assert any(w.startswith(f"{name}:") for w in said), spec.product
        else:
            assert name in kept, (spec.product, said)


def test_a_missing_close_leaves_the_product_out_by_name(monkeypatch):
    first = BOOKED + timedelta(days=20)
    monkeypatch.setattr(
        db,
        "price_history",
        lambda t, since: [c for c in SHARE(t, since) if c[0] >= first],
    )
    body = ledger(_pf_of(_swap(0.047), _book("asian-call")))
    assert len(body["trades"]) == 1
    assert any("Trade 1: No close of AAA" in w for w in body["warnings"])


def test_the_audit_record_holds_the_script_and_the_hash_of_its_fixings():
    body = ledger(_pf_of(_book("asian-call")))
    response = XvaResponse.model_validate(body)
    record = xva_record.payload(
        XvaRequest(portfolio="ledger"), response, trades=True
    ).model_dump(mode="json")
    (trade,) = record["request"]["trades"]
    assert "pays max(acc / n" in trade["script"] and trade["underlying"] == "AAA"
    (read,) = [i for i in record["market_inputs"] if i["name"] == "fixings:AAA"]
    # No price in the event: the hash alone.
    assert read["value_hash"] and "fixings" not in trade
    assert date.fromisoformat(read["as_of"]) <= AS_OF
    assert add_years(BOOKED, 1) > AS_OF


def test_initial_margin_and_wrong_way_risk_take_them():
    specs = [_book("up-and-out-call", {"barrier": 1.2}), _book("digital-call")]
    pf = _pf_of(*specs, quantity=1000.0, netting_set="example-dealer-im")
    body = ledger(pf, "example-dealer-im")
    # Under an initial margin the margin is regressed, not SIMM.
    assert body["initial_margin"]["model"] == "regression"
    assert body["initial_margin"]["today"] > 0
    pf = _pf_of(*specs, quantity=1e5)
    plain, wrong = ledger(pf), ledger(pf, wrong_way_risk=20.0)
    assert (
        wrong["adjustments"]["cva"]["value"] < plain["adjustments"]["cva"]["value"] < 0
    )


# ── What is left out, and for what ───────────────────────────────────────────


def _bermudan():
    return _swap(0.045, start=add_years(AS_OF, 1), years=5).model_copy(
        update={"product": "bermudan"}
    )


def _without_market(monkeypatch, *tickers):
    stale = AS_OF - timedelta(days=30)
    monkeypatch.setattr(
        db,
        "price_history",
        lambda t, since: [
            c for c in SHARE(t, since) if t not in tickers or c[0] <= stale
        ],
    )


def test_a_share_without_a_market_does_not_take_the_swaps_with_it(monkeypatch):
    alone = ledger(_pf(_swap(0.047)))
    _without_market(monkeypatch, "AAA")
    body = ledger(_pf_of(_swap(0.047), _book("digital-call")))
    assert body["adjustments"] == alone["adjustments"]
    assert any("No close of AAA" in w for w in body["warnings"])
    # Nothing else to value: the reason is the answer.
    r = post(_pf_of(_book("digital-call")))
    assert r.status_code == 503 and "No close of AAA" in r.text


def test_a_note_does_not_take_the_place_of_a_bermudan(monkeypatch):
    alone = ledger(_pf(_bermudan()))
    digital = _book("digital-call")
    body = ledger(_pf_of(_bermudan(), digital))
    assert body["adjustments"] == alone["adjustments"]
    assert any(w.startswith("Trade 1: a product on a share") for w in body["warnings"])
    # An option on a share does, as it did, unless its share has no market.
    both = ledger(_pf_of(_bermudan(), digital, _option(100.0)))
    assert [t["description"] for t in both["trades"]] == ["Trade 1", "Trade 2"]
    _without_market(monkeypatch, "AAA")
    left = ledger(_pf_of(_bermudan(), digital, _option(100.0)))
    assert left["adjustments"] == alone["adjustments"]


def test_a_note_does_not_change_what_an_option_beside_it_is_worth(monkeypatch):
    """The share's volatility is that of the longest option, not of the note."""
    read = []

    def smile(option, params, as_of, md, strike, expiry):
        read.append((strike, expiry))
        source = SimpleNamespace(status="calibrated", source="a smile")
        return 0.15 + 0.05 * expiry, source, None, None

    monkeypatch.setattr(portfolio_models, "_asset_vol", smile)
    option, note = _option(100.0, years=1), _book("athena-autocall", start=AS_OF)
    assert note.expiry > option.expiry
    alone = ledger(_pf(option))["trades"][0]["value_today"]
    beside = ledger(_pf_of(option, note))
    assert beside["trades"][0]["value_today"] == alone
    assert len(set(read)) == 1


def test_a_jump_leaves_the_scripts_out_of_a_netting_set_with_others():
    digital, average = _book("digital-call"), _book("asian-call")
    jump = {"jump_at_default": {"AAA": -0.4}}
    body = ledger(_pf_of(digital, average), **jump)
    assert body["adjustments"] == ledger(_pf_of(digital), **jump)["adjustments"]
    assert any(w.startswith("Trade 1: a jump at default") for w in body["warnings"])
    # Nothing left of what jumps: the refusal names the script.
    r = post(_pf_of(_swap(0.047), average), **jump)
    assert r.status_code == 422 and "Trade 1: the payoff of a script" in r.text


def test_shares_of_trades_left_out_are_not_differentiated(monkeypatch):
    monkeypatch.setattr(calculation, "_MAX_SHARES_DIFFERENTIATED", 1)
    pf = _pf_of(_option(100.0), _book("asian-call", underlying="BBB"))
    r = risks(pf)
    assert r.status_code == 200, r.text
    assert {q["label"] for q in r.json()["second_factor"]} == {
        q["label"] for q in risks(_pf(_option(100.0))).json()["second_factor"]
    }


#: Remembers the spots of seven dates, more than a regression takes.
def _seven_strikes() -> ScriptSpec:
    dates = [AS_OF + timedelta(days=60 * k) for k in range(1, 9)]
    lines = [f"{d.isoformat()}\n    s{k} = spot()" for k, d in enumerate(dates[:7])]
    paid = " + ".join(f"max(spot() - s{k}, 0)" for k in range(7))
    lines.append(f"{dates[-1].isoformat()}\n    pays {paid}\n")
    return ScriptSpec(
        product="custom",
        script="\n".join(lines),
        underlying="AAA",
        start=dates[0],
        expiry=dates[-1],
    )


def test_a_script_that_remembers_too_much_is_left_out_by_name():
    pf = _pf_of(_option(100.0), _seven_strikes(), _swap(0.047))
    body = ledger(pf)
    assert [t["description"] for t in body["trades"]] == ["Trade 2", "Trade 0"]
    assert any(
        w.startswith("Trade 1:") and "remembers 7 numbers" in w and "Left out" in w
        for w in body["warnings"]
    )
    r = post(_pf_of(_seven_strikes()))
    assert r.status_code == 422 and "remembers 7 numbers" in r.text
    # It is left out before the netting set is put together: a Bermudan stays.
    body = ledger(_pf_of(_bermudan(), _seven_strikes()))
    assert [t["kind"] for t in body["trades"]] == ["bermudan"]


def test_too_many_paths_for_a_regression_is_a_refusal_not_a_trade_less(monkeypatch):
    valued = calculation.qm.xva_netting_set

    def short_of_memory(*args, **kwargs):
        raise RuntimeError("trade 1: the pilot needs 9 MiB, over the memory limit of 1")

    monkeypatch.setattr(calculation.qm, "xva_netting_set", short_of_memory)
    r = post(_pf_of(_swap(0.047), _book("asian-call")))
    assert r.status_code == 422, r.text
    assert "Trade 1" in r.text and "ask for fewer paths" in r.text
    monkeypatch.setattr(calculation.qm, "xva_netting_set", valued)
    assert len(ledger(_pf_of(_swap(0.047), _book("asian-call")))["trades"]) == 2


def test_a_large_valuation_does_not_keep_a_slot_waiting_for_long(monkeypatch):
    monkeypatch.setattr(compute_slots, "SLOT_WAIT_S", 0.3)
    with calculation._LARGE_RUN:
        r = post(_pf_of(_book("asian-call")))
        assert r.status_code == 429 and "another large xVA" in r.text, r.text
        ledger(_pf(_option(100.0)))
    ledger(_pf_of(_book("asian-call")))


def test_what_is_left_out_of_the_sensitivities_keeps_the_correlations(monkeypatch):
    """One sample for the netting set: BBB, on fewer weeks, sets it for both."""
    recent = AS_OF - timedelta(days=500)
    monkeypatch.setattr(
        db,
        "price_history",
        lambda t, since: [c for c in SHARE(t, since) if t == "AAA" or c[0] >= recent],
    )
    pf = _pf_of(_option(100.0), _book("asian-call", underlying="BBB"))
    share = ledger(pf)["market"]["equities"][0]
    rows = {q["label"]: q["level"] for q in risks(pf).json()["second_factor"]}
    level = rows["correlation of the dollar rate and AAA"]
    assert level == share["correlation"]["value"]
    alone = ledger(_pf(_option(100.0)))["market"]["equities"][0]
    assert level != alone["correlation"]["value"]


def test_large_valuations_wait_for_one_another(monkeypatch):
    held, valued = [], calculation.qm.xva_netting_set

    def watched(*args, **kwargs):
        held.append(calculation._LARGE_RUN.locked())
        return valued(*args, **kwargs)

    monkeypatch.setattr(calculation.qm, "xva_netting_set", watched)
    ledger(_pf(_option(100.0)))
    ledger(_pf_of(_book("asian-call")))
    ledger(_pf(_swap(0.047)), funding_detail=True)
    monkeypatch.setattr(calculation, "_LARGE_BOOK", 1000)
    ledger(_pf(_option(100.0)))
    assert held == [False, True, True, True] and not calculation._LARGE_RUN.locked()


@pytest.mark.parametrize("asked", ["wrong_way_everywhere", "funding_detail"])
def test_the_detailed_figures_take_fewer_paths(asked):
    r = post(_pf(_swap(0.047)), paths=50_000, **{asked: True})
    assert r.status_code == 422 and "20,000 paths at most" in r.text

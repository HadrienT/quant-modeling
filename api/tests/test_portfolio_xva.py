"""xVA of a netting set of a portfolio — `portfolio_xva.py` and
`/api/xva/portfolio`, on the real C++ library and the fake store of the xVA
tests.

Properties: a portfolio that recomposes a teaching portfolio of the xVA page
gives its figures to the bit; the counterparty's rating and the netting set's
collateral agreement are the ledger's; what the engine cannot hold is left
out and said; a position on the other side is the opposite trade.
"""

from __future__ import annotations

import math
from datetime import date, timedelta

import pandas as pd
import pytest

from api.app import db

from api.app import portfolio_counterparties as cp
from api.app import portfolio_scripts, portfolio_xva, xva_fx
from api.app.xva import calculation
from api.app.portfolio_schemas import (
    DerivativeSpec,
    Instrument,
    Portfolio,
    RateFxSpec,
    Trade,
    add_years,
)
from api.app.xva_schemas import CsaInput
from api.tests import test_xva
from api.tests.test_xva import AS_OF, PATHS, client, run, store  # noqa: F401

NOTIONAL = 10_000_000.0


def _swap(rate: float, years=10, start=AS_OF, payer=True, **more) -> RateFxSpec:
    return RateFxSpec(
        product="swap",
        currency="USD",
        notional=NOTIONAL,
        payer=payer,
        start=start,
        maturity=add_years(start, years),
        fixed_rate=rate,
        **more,
    )


def _pf(*specs, netting_set="example-corporate-isda", quantity=1.0) -> Portfolio:
    instruments = [
        Instrument(id=f"i{k}", label=f"Trade {k}", spec=s, netting_set_id=netting_set)
        for k, s in enumerate(specs)
    ]
    return Portfolio(
        id="p",
        version=2,
        counterparties=cp.examples(),
        instruments=instruments,
        transactions=[
            Trade(
                id=f"t{k}",
                instrument_id=i.id,
                trade_date=min(AS_OF, date(2025, 1, 2)),
                quantity=quantity,
                price=0.0,
            )
            for k, i in enumerate(instruments)
        ],
    )


def _option(strike=100.0, call=True, underlying="AAA", years=2, **more):
    return DerivativeSpec(
        **{
            "product": "vanilla",
            "params": {"strike": strike, "is_call": call},
            "underlying": underlying,
            "expiry": add_years(AS_OF, years),
            "currency": "USD",
            **more,
        }
    )


SHARE_DAYS = [d.date() for d in pd.bdate_range(date(2019, 1, 1), AS_OF)]


def _rate_history() -> pd.Series:
    """A daily rate around 4 %, in percent, up to the valuation date."""
    days = pd.bdate_range(date(2016, 1, 4), AS_OF)
    values, r = [], 4.0
    for k in range(len(days)):
        shock = math.sin(12.9898 * k) * 43758.5453
        r += 0.0012 * (2.5 - r) + 0.05 * (2.0 * (shock - math.floor(shock)) - 1.0)
        values.append(r)
    return pd.Series(values, index=days)


def SHARE(ticker, since):
    """The closes of the two fake shares, ending at 100."""
    if ticker not in ("AAA", "BBB"):
        return []
    salt = 1.0 if ticker == "AAA" else 2.3
    out, level = [], 100.0
    for k, d in enumerate(SHARE_DAYS):
        level *= math.exp(0.012 * math.sin(salt * k * 1.7) * math.cos(k / 7.0))
        out.append((d, level))
    scale = 100.0 / out[-1][1]
    return [(d, v * scale) for d, v in out if d >= since]


@pytest.fixture(autouse=True)
def shares(monkeypatch, store):  # noqa: F811 — after the store it completes
    """Two listed shares around 100, with five years of closes; no option
    chain (the realised volatility stands in) and a 1.5 % dividend yield."""
    monkeypatch.setattr(
        db, "fred_series", lambda series_id, since=None: _rate_history()
    )

    monkeypatch.setattr(db, "price_history", SHARE)
    # The swap curve of every day since 2025, for the fixing of a coupon in
    # progress: the quotes of the day of the valuation, every day.
    monkeypatch.setattr(
        db,
        "dtcc_swap_curves",
        lambda product, since: {
            d: [db.SwapRate(t, r, 10) for t, r in test_xva.PAR.items()]
            for d in SHARE_DAYS
            if d >= date(2025, 1, 1)
        },
    )
    monkeypatch.setattr(db, "ticker_currency", lambda t: "USD")
    monkeypatch.setattr(
        db,
        "dividend_yield_history",
        lambda t, since: [(AS_OF - timedelta(days=5), 0.015)],
    )
    monkeypatch.setattr(db, "options_snapshot_date_on_or_before", lambda t, d: None)
    monkeypatch.setattr(db, "rates_curve_history", lambda table, ids, since: [])


def post(pf: Portfolio, netting_set="example-corporate-isda", **body):
    return client.post(
        "/api/xva/portfolio",
        json={
            "portfolio": pf.model_dump(mode="json"),
            "netting_set_id": netting_set,
            "paths": PATHS,
            **body,
        },
    )


def ledger(pf: Portfolio, netting_set="example-corporate-isda", **body) -> dict:
    r = post(pf, netting_set, **body)
    assert r.status_code == 200, r.text
    return r.json()


def test_the_teaching_swap_recomposed_in_a_portfolio_gives_the_same_figures():
    page = run(
        portfolio="single_swap",
        counterparty_rating="BBB",
        # The sector of the ledger's counterparty weighs its CVA capital.
        capital={"sector": "basic_materials_energy_industrials"},
    )
    par = page["trades"][0]["fixed_rate"]
    mine = ledger(_pf(_swap(par)))
    assert mine["portfolio"] == "ledger"
    assert mine["portfolio_label"] == (
        "Meridian Industries (corporate): ISDA, uncollateralised"
    )
    for key in ("exposure", "adjustments", "capital", "risk"):
        assert mine[key] == page[key], key
    assert mine["trades"][0]["description"] == "Trade 0"
    assert mine["trades"][0]["fixed_rate"] == par


def test_the_counterparty_and_the_collateral_are_those_of_the_ledger():
    page = run(portfolio="single_swap", counterparty_rating="BBB")
    par = page["trades"][0]["fixed_rate"]
    # The dealer is rated A and posts variation margin.
    dealer = ledger(
        _pf(_swap(par), netting_set="example-dealer-vm"), "example-dealer-vm"
    )
    assert dealer["market"]["counterparty"]["rating"] == "A"
    assert dealer["exposure_uncollateralised"] is not None
    assert dealer["exposure"]["epe"] < 0.5 * dealer["exposure_uncollateralised"]["epe"]
    assert abs(dealer["adjustments"]["cva"]["value"]) < abs(
        page["adjustments"]["cva"]["value"]
    )


def test_a_swap_off_the_market_is_worth_what_its_rate_makes_it():
    page = run(portfolio="single_swap")
    par = page["trades"][0]["fixed_rate"]
    cheap = ledger(_pf(_swap(par - 0.01)))  # pays 1 % less than the market
    assert cheap["value_today"] > 0.05 * NOTIONAL
    assert cheap["exposure"]["epe"] > page["exposure"]["epe"]
    # The other side of the same contract: the exposures swap places.
    other = ledger(_pf(_swap(par - 0.01), quantity=-1.0))
    assert other["value_today"] == pytest.approx(-cheap["value_today"])
    assert other["exposure"]["ene"] == pytest.approx(
        [-x for x in cheap["exposure"]["ee"]]
    )


@pytest.mark.parametrize("payer", [True, False])
def test_a_hazard_on_the_level_of_rates_reads_the_side_of_the_swap(payer):
    title = "A hazard that follows the level of rates"
    par = run(portfolio="single_swap")["trades"][0]["fixed_rate"]
    book = _pf(_swap(par), quantity=1.0 if payer else -1.0)
    plain = ledger(book)
    assert title not in [s["title"] for s in plain["methodology"]]
    # Zero is the report without it, to the bit.
    zero = ledger(book, wrong_way_rates=0.0)
    for key in ("adjustments", "trades", "exposure"):
        assert zero[key] == plain[key]
    up, down = (ledger(book, wrong_way_rates=c) for c in (0.5, -0.5))
    before = plain["adjustments"]["cva"]
    for body in (up, down):
        assert title in [s["title"] for s in body["methodology"]]
        test_xva._expect_unmoved(
            body["adjustments"]["cva_independent"], before, body, plain
        )
        # The only trade carries the whole CVA.
        (trade,) = body["trades"]
        assert trade["marginal_cva"] == pytest.approx(
            body["adjustments"]["cva"]["value"], rel=1e-9
        )
    # A name that suffers when rates rise: dearer for who pays fixed, cheaper
    # for who receives; the other way round for the other name.
    dear, cheap = (up, down) if payer else (down, up)
    assert dear["adjustments"]["cva"]["value"] < 1.15 * before["value"] < 0
    assert 0 > cheap["adjustments"]["cva"]["value"] > 0.9 * before["value"]


def test_a_swap_already_running_is_its_known_coupon_and_the_swap_after_it():
    started = date(2025, 3, 31)  # next coupon 2027-03-31, then 8 more
    body = ledger(_pf(_swap(0.045, years=10, start=started)))
    coupon, rest = body["trades"]
    assert (
        coupon["kind"] == "cashflow" and "fixed on 2026-03-31" in coupon["description"]
    )
    assert 0.4 < coupon["maturity"] < 0.6 and coupon["fixed_rate"] is None
    # The amount is known: its value today is that amount, discounted.
    par_1y = test_xva.PAR[1]
    amount = NOTIONAL * (par_1y - 0.045)
    # (the fixing is a simple rate over 365 days of a 365.25-day year)
    assert coupon["notional"] == pytest.approx(amount, rel=0.1)
    assert coupon["value_today"] == pytest.approx(coupon["notional"], rel=0.03)
    assert rest["kind"] == "swap" and rest["tenor"] == 8 and 0.4 < rest["start"] < 0.6
    assert not any("left out" in w for w in body["warnings"])


def test_on_a_coupon_date_a_running_swap_is_the_swap_of_what_is_left():
    # Traded a year ago to the day for ten years: nine coupons are left, the
    # first one fixed today. The same thing as a nine-year swap struck today
    # at that rate — which the engine holds as one trade.
    K = 0.045
    running = ledger(_pf(_swap(K, years=10, start=add_years(AS_OF, -1))))
    fresh = ledger(_pf(_swap(K, years=9)))
    assert [t["kind"] for t in running["trades"]] == ["cashflow", "swap"]
    assert running["value_today"] == pytest.approx(fresh["value_today"], rel=5e-3)
    assert running["exposure"]["epe"] == pytest.approx(
        fresh["exposure"]["epe"], rel=1e-2
    )
    # The capital sees one swap of nine years too: the coupon and the swap
    # after it have, together, its supervisory duration.
    assert running["capital"]["ead_today"] == pytest.approx(
        fresh["capital"]["ead_today"], rel=1e-2
    )
    assert running["adjustments"]["cva"]["value"] == pytest.approx(
        fresh["adjustments"]["cva"]["value"], rel=1e-2
    )


def test_a_cross_currency_swap_already_running_stays_in_the_netting_set():
    ccs = RateFxSpec(
        product="cross_currency_swap",
        currency="EUR",
        notional=9_000_000.0,
        payer=True,
        start=date(2026, 3, 31),
        maturity=date(2031, 3, 31),
        fixed_rate=0.047,
        foreign_rate=0.025,
        domestic_notional=10_100_000.0,
    )
    body = ledger(_pf(ccs))
    (trade,) = body["trades"]
    assert trade["kind"] == "cross_currency_swap" and 4.4 < trade["maturity"] < 4.6
    assert not any("left out" in w for w in body["warnings"])
    assert body["adjustments"]["cva"]["value"] < 0


def test_a_bermudan_of_the_ledger_is_valued_without_a_pilot():
    bermudan = RateFxSpec(
        product="bermudan",
        currency="USD",
        notional=NOTIONAL,
        payer=True,
        start=add_years(AS_OF, 1),
        maturity=add_years(AS_OF, 10),
        fixed_rate=0.048,
    )
    body = ledger(_pf(bermudan))
    (trade,) = body["trades"]
    assert trade["kind"] == "bermudan" and trade["fixed_rate"] == 0.048
    assert 0.99 < trade["start"] < 1.01 and trade["tenor"] == 9
    # Bought: an asset until it is exercised.
    assert trade["value_today"] > 0 and body["pilot_paths"] == 0
    assert body["adjustments"]["cva"]["value"] < 0
    # Its regression is differentiated (X8-A1), its approximation said.
    r = risks(_pf(bermudan), paths=20_000)
    assert r.status_code == 200, r.text
    base = r.json()
    assert "exact lattice" in " ".join(base["warnings"])

    # Against the quotes moved together: the curve, the model and the
    # regression fitted again. A wide move, because a refitted rule jumps.
    h, valued = 1e-3, {}

    def moved(quotes: dict, move) -> float:
        kept = dict(quotes)
        try:
            for sign in (+1, -1):
                quotes.update({k: move(v, sign * h) for k, v in kept.items()})
                body = risks(_pf(bermudan), paths=20_000).json()
                valued[sign] = body["adjustments"]["cva"]["value"]
        finally:
            quotes.update(kept)
        return (valued[1] - valued[-1]) / (2 * h)

    rates = sum(q["cva"]["value"] for q in base["swap_rates"])
    assert rates == pytest.approx(moved(test_xva.PAR, lambda q, x: q + x), rel=0.05)


def test_what_the_engine_cannot_hold_is_left_out_and_said():
    chooser = portfolio_scripts.book("chooser", {}, date(2025, 1, 2), "AAA")
    chooser = chooser.model_copy(update={"expiry": add_years(AS_OF, 1)})
    body = ledger(_pf(_swap(0.047), chooser))
    assert len(body["trades"]) == 1
    assert any("exercise()" in w and "Left out" in w for w in body["warnings"])
    # Nothing left to simulate is an error, not an empty result.
    r = post(_pf(chooser))
    assert r.status_code == 422 and "no trade the exposure engine" in r.text
    r = post(_pf(_swap(0.047)), "nowhere")
    assert r.status_code == 422 and "no netting set" in r.text
    # A trade under another netting set is not in this one.
    r = post(_pf(_swap(0.047)), "example-dealer-vm")
    assert r.status_code == 422


def test_a_closed_position_is_not_in_the_netting_set():
    pf = _pf(_swap(0.047), _swap(0.03, years=5))
    pf.transactions.append(
        Trade(
            id="close",
            instrument_id="i1",
            trade_date=date(2025, 6, 2),
            quantity=-1.0,
            price=0.0,
        )
    )
    assert [t["description"] for t in ledger(pf)["trades"]] == ["Trade 0"]


def test_trades_in_two_currencies_net_in_dollars():
    forward = RateFxSpec(
        product="fx_forward",
        currency="EUR",
        notional=9_000_000.0,
        payer=True,
        start=AS_OF,
        maturity=add_years(AS_OF, 2),
        fixed_rate=1.20,
    )
    ccs = RateFxSpec(
        product="cross_currency_swap",
        currency="EUR",
        notional=9_000_000.0,
        payer=False,
        start=AS_OF,
        maturity=add_years(AS_OF, 5),
        fixed_rate=0.047,
        foreign_rate=0.025,
        domestic_notional=10_400_000.0,
    )
    body = ledger(_pf(_swap(0.047), forward, ccs))
    kinds = [t["kind"] for t in body["trades"]]
    assert kinds == ["swap", "fx_forward", "cross_currency_swap"]
    assert body["trades"][1]["fixed_rate"] == 1.20
    assert body["trades"][2]["foreign_rate"] == 0.025
    assert body["market"]["foreign"] is not None and body["device"] == "cpu"
    assert body["adjustments"]["cva"]["value"] < 0


# ── Lot X14: equity options ──────────────────────────────────────────────────


def test_a_bought_equity_option_is_an_asset_until_it_expires():
    body = ledger(_pf(_option(105.0), quantity=1000.0))
    (trade,) = body["trades"]
    # booked with the hand-written pricer: read as the library's European,
    # its strike k of the first trade's close (WP 36 lot 4)
    assert (trade["kind"], trade["quantity"]) == ("equity_option", 1000.0)
    assert trade["fixed_rate"] == pytest.approx(105.0, rel=1e-12)
    assert trade["value_today"] > 0 and 1.99 < trade["maturity"] < 2.01
    exposure = body["exposure"]
    # It can only be owed to the bank: no negative exposure, no DVA.
    assert max(exposure["ee"]) > 0 and min(exposure["ene"]) == 0.0
    assert body["adjustments"]["cva"]["value"] < 0
    assert body["adjustments"]["dva"]["value"] == 0.0
    # Until the expiry its discounted expected exposure is its price.
    discounted = body["exposure"]["discounted_ee"][0]
    assert discounted == pytest.approx(
        body["value_today"], rel=5 * 1.96 / math.sqrt(PATHS)
    )
    assert body["device"] == "cpu" and body["risk"] is None


def test_a_sold_equity_option_has_no_exposure():
    body = ledger(_pf(_option(95.0, call=False), quantity=-500.0))
    assert body["value_today"] < 0
    assert max(body["exposure"]["ee"]) == 0.0
    assert body["adjustments"]["cva"]["value"] == 0.0
    assert body["adjustments"]["dva"]["value"] > 0


def test_the_share_says_what_it_rests_on():
    body = ledger(_pf(_option(100.0), quantity=100.0))
    (e,) = body["market"]["equities"]
    assert body["market"]["equity_correlations"] == []
    assert e["ticker"] == "AAA" and e["spot"] == pytest.approx(100.0)
    assert e["dividend_yield"] == 0.015
    # No option chain: the realised volatility, a proxy, and it says so.
    assert e["volatility_proxied"] and "realised vol" in e["volatility_source"]
    assert 0.02 < e["market_volatility"] < 1.0
    assert e["calibration_strike"] == 100.0
    assert (
        e["correlation"]["low"] < e["correlation"]["value"] < e["correlation"]["high"]
    )
    # The share's own volatility differs from the option's: rates move too.
    assert e["spot_volatility"] != e["market_volatility"]
    assert e["spot_volatility"] == pytest.approx(e["market_volatility"], rel=0.05)
    warned = " ".join(body["warnings"])
    assert "historical estimate" in warned and "a proxy" in warned
    assert "Equity options in the netting set" in [
        m["title"] for m in body["methodology"]
    ]
    assert body["capital"] is not None  # SA-CCR describes an equity option


def test_equity_options_net_with_dollar_swaps():
    alone = ledger(_pf(_swap(0.047)))
    both = ledger(_pf(_swap(0.047), _option(100.0, call=False)))
    assert [t["kind"] for t in both["trades"]] == ["swap", "equity_option"]
    # The swap is the same trade in both netting sets.
    assert both["trades"][0]["value_today"] == pytest.approx(
        alone["trades"][0]["value_today"]
    )
    assert both["value_today"] > alone["value_today"]


def test_an_american_put_is_worth_more_than_the_european_and_ends_when_exercised():
    """#173: before, only European options were simulated."""
    put = {"call": False, "years": 2}
    european = ledger(_pf(_swap(0.047), _option(100.0, **put), quantity=1000.0))
    american = ledger(
        _pf(
            _swap(0.047),
            _option(100.0, product="american_vanilla", **put),
            quantity=1000.0,
        )
    )
    swap, trade = american["trades"]
    assert (trade["kind"], trade["underlying"]) == ("american_option", "AAA")
    # Exercisable on any day: on the dates of the simulation, and it says so.
    assert trade["exercise_times"] is None and trade["payer"] is False
    assert any("dates of the simulation" in w for w in american["warnings"])
    assert not any("left out" in w for w in american["warnings"])
    gain = trade["value_today"] - european["trades"][1]["value_today"]
    assert gain > 10 * trade["value_today_error"] > 0
    assert european["trades"][1]["value_today_error"] is None
    assert american["pilot_paths"] > 0 and european["pilot_paths"] == 0
    # The other trades are valued on the same paths, to the bit.
    for figure in ("value_today", "standalone_cva", "standalone_cva_error"):
        assert swap[figure] == european["trades"][0][figure]
    # Exercised before its expiry on some paths, it is exposed for less long.
    assert abs(trade["standalone_cva"]) < abs(european["trades"][1]["standalone_cva"])
    assert american["capital"]["method"] == "sa_ccr"


def test_an_american_with_few_dates_keeps_its_own():
    booked = portfolio_scripts.book(
        "american-put",
        {"strike": 1.1},
        AS_OF,
        "AAA",
        end=add_years(AS_OF, 2),
        observation_frequency="6M",
    )
    pf = _pf(booked, _option(110.0, product="american_vanilla", call=False))
    pf.transactions[0].trade_date = AS_OF
    few, daily = ledger(pf)["trades"]
    times = few["exercise_times"]
    # The day after the start, then every six months, then the expiry.
    assert len(times) == 6 and times == sorted(times)
    assert times[-1] == pytest.approx(few["maturity"])
    assert few["fixed_rate"] == pytest.approx(daily["fixed_rate"])
    # Fewer dates to exercise on are worth less.
    assert few["value_today"] < daily["value_today"]


def test_options_on_several_shares_are_simulated_together():
    """#173: before, only the options on the first share were kept."""
    two = ledger(_pf(_option(100.0), _option(100.0, underlying="BBB"), _option(110.0)))
    assert [t["fixed_rate"] for t in two["trades"]] == pytest.approx(
        [100.0, 100.0, 110.0]
    )
    assert [t["underlying"] for t in two["trades"]] == ["AAA", "BBB", "AAA"]
    warned = " ".join(two["warnings"])
    assert "left out" not in warned
    assert "AAA has one volatility" in warned and "BBB has one" not in warned
    assert "with each other are historical estimates" in warned

    first, second = two["market"]["equities"]
    assert (first["ticker"], second["ticker"]) == ("AAA", "BBB")
    (pair,) = two["market"]["equity_correlations"]
    assert (pair["first"], pair["second"]) == ("AAA", "BBB")
    rho = pair["estimate"]
    assert -1.0 < rho["low"] < rho["value"] < rho["high"] < 1.0
    # Every correlation rests on the same weeks.
    weeks = {
        rho["weeks"],
        first["correlation"]["weeks"],
        second["correlation"]["weeks"],
    }
    assert len(weeks) == 1
    assert first["correlation_start"] == second["correlation_start"]

    # Only the longest expiry of a share sets its volatility: a share next to
    # another one keeps its own trades' values, and adds its own.
    alone = {
        t: ledger(_pf(*(_option(k, underlying=t) for k in strikes)))
        for t, strikes in {"AAA": (100.0, 110.0), "BBB": (100.0,)}.items()
    }
    values = [t["value_today"] for t in two["trades"]]
    apart = [t["value_today"] for t in alone["AAA"]["trades"]]
    apart.insert(1, alone["BBB"]["trades"][0]["value_today"])
    assert values == pytest.approx(apart, rel=1e-3)
    # Bought options are never owed by the bank: their CVAs add up whatever
    # the correlation, the quantile of their sum does not.
    cva = [b["adjustments"]["cva"] for b in (two, alone["AAA"], alone["BBB"])]
    assert cva[0]["value"] == pytest.approx(
        cva[1]["value"] + cva[2]["value"], abs=4 * sum(c["error"] for c in cva)
    )
    peak = [max(b["exposure"]["pfe"]) for b in (two, alone["AAA"], alone["BBB"])]
    assert max(peak[1:]) < peak[0] < peak[1] + peak[2]


def test_each_share_has_its_own_jump_at_default():
    pf = _pf(_option(), _option(underlying="BBB"))
    plain = ledger(pf)
    body = ledger(pf, jump_at_default={"BBB": -0.4})
    first, second = (
        (t["standalone_cva"], u["standalone_cva"])
        for t, u in zip(body["trades"], plain["trades"], strict=True)
    )
    assert first[0] == first[1]
    # A bought call loses with its share: right-way.
    assert 0 > second[0] > 0.5 * second[1]
    r = post(pf, jump_at_default={"CCC": -0.4})
    assert r.status_code == 422 and "names CCC" in r.json()["message"]
    # Whether an American was exercised is decided on the prices before the jump:
    # it is left out, or the answer when nothing else is on the share.
    american = _option(product="american_vanilla")
    jump = {"jump_at_default": {"AAA": -0.4}}
    body = ledger(_pf(_option(), american), **jump)
    assert body["adjustments"] == ledger(_pf(_option()), **jump)["adjustments"]
    assert any("American" in w and "jump" in w for w in body["warnings"])
    for specs in ((american,), (_swap(0.047), american)):
        r = post(_pf(*specs), **jump)
        assert r.status_code == 422 and "American" in r.json()["message"]


def test_the_first_share_does_not_see_the_others():
    """The paths of a share do not depend on the shares added after it: its
    trades keep their value and stand-alone CVA to the last bit, when its
    correlation with the rate rests on the same weeks."""
    one = ledger(_pf(_option(100.0)))
    two = ledger(_pf(_option(100.0), _option(100.0, underlying="BBB")))
    for key in ("value_today", "standalone_cva"):
        assert two["trades"][0][key] == one["trades"][0][key]


def test_a_share_without_a_market_is_left_out_when_another_remains(monkeypatch):
    def stopped(ticker, since):
        """BBB has not been stored for a month."""
        last = AS_OF - timedelta(days=30 if ticker == "BBB" else 0)
        return [c for c in SHARE(ticker, since) if c[0] <= last]

    monkeypatch.setattr(db, "price_history", stopped)
    body = ledger(_pf(_option(100.0, underlying="BBB"), _option(100.0)))
    assert [t["underlying"] for t in body["trades"]] == ["AAA"]
    assert [e["ticker"] for e in body["market"]["equities"]] == ["AAA"]
    assert any(
        "options on BBB are left out" in w and "No close of BBB" in w
        for w in body["warnings"]
    )


def test_a_share_that_cannot_be_calibrated_leaves_the_others(monkeypatch):
    """A share that moves less than the interest rate alone moves its
    forward: the model has no volatility for it."""

    def still(ticker, since):
        closes = SHARE(ticker, since)
        if ticker == "BBB":
            return [(d, 100.0 + 0.01 * (v - 100.0)) for d, v in closes]
        return closes

    monkeypatch.setattr(db, "price_history", still)
    pf = _pf(_option(100.0, underlying="BBB"), _option(100.0), _swap(0.047))
    for body in (ledger(pf), risks(pf).json()):
        assert any(
            "options on BBB are left out" in w and "cannot be set" in w
            for w in body["warnings"]
        )
    assert [t["underlying"] for t in ledger(pf)["trades"]] == [None, "AAA"]
    # Alone, there is nothing left to simulate: the reason is the answer.
    r = post(_pf(_option(100.0, underlying="BBB")))
    assert r.status_code == 503 and "rates" in r.text, r.text


def test_a_share_on_too_few_common_weeks_is_an_explicit_error(monkeypatch):
    """Each share has a year of weeks with the rate, not with the other share:
    no correlation between them is made up."""
    half = date(2024, 12, 20)  # both have a close on the day of the trades

    def apart(ticker, since):
        closes = SHARE(ticker, since)
        if ticker == "AAA":
            return [c for c in closes if c[0] >= half]
        # The last closes are kept for its price of the day.
        return [
            c for c in closes if c[0] < date(2025, 1, 3) or (AS_OF - c[0]).days < 100
        ]

    monkeypatch.setattr(db, "price_history", apart)
    r = post(_pf(_option(100.0), _option(100.0, underlying="BBB")))
    assert r.status_code == 503, r.text
    assert "common weeks" in r.text and "AAA, BBB" in r.text


# ── Euros and shares in one netting set ──────────────────────────────────────


def _forward(rate=1.20, years=3) -> RateFxSpec:
    return RateFxSpec(
        product="fx_forward",
        currency="EUR",
        notional=9_000_000.0,
        payer=True,
        start=AS_OF,
        maturity=add_years(AS_OF, years),
        fixed_rate=rate,
    )


@pytest.fixture
def euro_history(monkeypatch):
    """Histories of the euro rate and of the exchange rate: the first follows
    the dollar rate in part, the second the share AAA."""
    dollar = _rate_history()
    share = dict(SHARE("AAA", SHARE_DAYS[0]))

    def noise(k):
        x = math.sin(78.233 * k) * 43758.5453
        return x - math.floor(x) - 0.5

    walk, euro, fx = 0.0, [], {}
    for k, d in enumerate(SHARE_DAYS):
        walk += 0.05 * noise(k)
        euro.append((d, 0.6 * float(dollar[pd.Timestamp(d)]) + walk))
        fx[d] = 1.1 * math.exp(0.6 * math.log(share[d] / 100.0) + 0.02 * noise(k + 7))
    monkeypatch.setattr(
        db, "rates_history", lambda *a: [x for x in euro if x[0] >= a[2]]
    )
    monkeypatch.setattr(
        xva_fx.fx,
        "pair_history",
        lambda _f, _d, since: pd.Series({d: v for d, v in fx.items() if d >= since}),
    )


def test_euros_and_shares_are_simulated_together(euro_history):
    """#173: before, the equity options were left out next to a second currency."""
    pf = _pf(
        _swap(0.047),
        _forward(),
        _option(100.0),
        _option(100.0, underlying="BBB"),
    )
    pf.transactions[2].quantity = pf.transactions[3].quantity = 20_000.0
    both = ledger(pf)
    assert [t["kind"] for t in both["trades"]] == [
        "swap",
        "fx_forward",
        "equity_option",
        "equity_option",
    ]
    warned = " ".join(both["warnings"])
    assert "left out" not in warned
    assert "correlations with the euro rate and with the exchange rate" in warned
    market = both["market"]
    assert market["foreign"]["currency"] == "EUR"
    assert [e["ticker"] for e in market["equities"]] == ["AAA", "BBB"]
    # Every correlation, those of the euro side too, rests on the same weeks.
    estimates = [
        market["foreign"][f"correlation_{k}"]
        for k in ("rates", "domestic_fx", "foreign_fx")
    ] + [
        e[k]
        for e in market["equities"]
        for k in ("correlation", "correlation_foreign_rate", "correlation_fx")
    ]
    estimates += [c["estimate"] for c in market["equity_correlations"]]
    assert len(estimates) == 10
    assert len({e["weeks"] for e in estimates}) == 1
    assert all(-1 < e["low"] < e["value"] < e["high"] < 1 for e in estimates)
    # The history was made so.
    assert market["foreign"]["correlation_rates"]["low"] > 0.2
    assert market["equities"][0]["correlation_fx"]["low"] > 0.2

    # Each trade alone keeps its value; one netting set costs less than two.
    euros = ledger(_pf(_swap(0.047), _forward()))
    shares = _pf(_option(100.0), _option(100.0, underlying="BBB"))
    for t in shares.transactions:
        t.quantity = 20_000.0
    shares = ledger(shares)
    assert "correlation_fx" not in str(euros["market"]["equities"])
    assert shares["market"]["equities"][0]["correlation_fx"] is None
    apart = euros["trades"] + shares["trades"]
    for t, u in zip(both["trades"], apart, strict=True):
        assert t["value_today"] == pytest.approx(u["value_today"], rel=1e-3)
        assert t["standalone_cva"] == pytest.approx(
            u["standalone_cva"],
            abs=4 * math.hypot(t["standalone_cva_error"], u["standalone_cva_error"]),
        )
    cva = [b["adjustments"]["cva"]["value"] for b in (both, euros, shares)]
    assert cva[1] + cva[2] < cva[0] < min(cva[1], cva[2])

    # SA-CCR: the asset classes add up, the replacement costs net.
    ead = [b["capital"]["ead_today"] for b in (both, euros, shares)]
    assert max(ead[1:]) < ead[0] <= ead[1] + ead[2] + 1e-6
    titles = [m["title"] for m in both["methodology"]]
    assert "The euro and the shares together" in titles
    assert "add up" in both["capital"]["method_reason"]


def test_the_sensitivities_of_a_portfolio_refuse_two_euro_curves():
    r = client.post(
        "/api/xva/portfolio/sensitivities",
        json={
            "portfolio": _pf(_forward()).model_dump(mode="json"),
            "netting_set_id": "example-corporate-isda",
            "euro_two_curves": True,
        },
    )
    assert r.status_code == 422 and "one euro curve" in r.json()["message"]


def test_two_euro_curves_hold_next_to_shares(euro_history):
    pf = _pf(_forward(), _option(100.0))
    off, on = ledger(pf), ledger(pf, euro_two_curves=True)
    assert "€STR" in on["market"]["foreign"]["discount_curve_label"]
    assert on["trades"][0]["value_today"] > off["trades"][0]["value_today"]
    assert on["trades"][1]["value_today"] == off["trades"][1]["value_today"]


def test_two_euro_curves_reach_a_netting_set_of_the_portfolio():
    pf = _pf(_forward())
    off, on = ledger(pf), ledger(pf, euro_two_curves=True)
    assert off["market"]["foreign"]["discount_curve_label"] is None
    assert "€STR" in on["market"]["foreign"]["discount_curve_label"]
    # Euros bought at a contract rate, discounted 20 bp lower: worth more.
    assert on["value_today"] > off["value_today"]


def test_a_jump_at_default_names_the_euro_or_a_share(euro_history):
    pf = _pf(_forward(), _option())
    pf.transactions[1].quantity = 20_000.0
    plain = ledger(pf)
    jumped = ledger(pf, jump_at_default={"AAA": -0.4})
    forward, option = (
        (t["standalone_cva"], u["standalone_cva"])
        for t, u in zip(jumped["trades"], plain["trades"], strict=True)
    )
    assert forward[0] == forward[1]
    assert 0 > option[0] > 0.5 * option[1]
    euro = ledger(pf, jump_at_default={"EUR": -0.2})["trades"]
    assert euro[0]["standalone_cva"] > 0.9 * forward[1]
    assert euro[1]["standalone_cva"] == option[1]


def test_euros_and_shares_say_what_stays_refused(euro_history):
    pf = _pf(_forward(), _option())
    simm = {"initial_margin": True, "initial_margin_model": "simm"}
    pf.counterparties = [
        c.model_copy(
            update={
                "netting_sets": [
                    n.model_copy(update={"csa": CsaInput(**simm)})
                    for n in c.netting_sets
                ]
            }
        )
        for c in pf.counterparties
    ]
    r = post(pf)
    assert r.status_code == 422 and "share" in r.json()["message"]
    r = post(_pf(_forward(), _option()), device="gpu")
    assert r.status_code == 422 and "CPU" in r.json()["message"]
    # A Bermudan is still left out, the rest valued.
    bermudan = _swap(0.045, start=add_years(AS_OF, 1), years=5).model_copy(
        update={"product": "bermudan"}
    )
    body = ledger(_pf(_forward(), bermudan, _option()))
    assert [t["kind"] for t in body["trades"]] == ["fx_forward", "equity_option"]
    assert any("a Bermudan swaption or a script" in w for w in body["warnings"])


def test_an_american_stands_next_to_euros(euro_history):
    american = _option(100.0, call=False, product="american_vanilla")
    body = ledger(_pf(_forward(), american))
    forward, option = body["trades"]
    assert (forward["kind"], option["kind"]) == ("fx_forward", "american_option")
    alone = ledger(_pf(american))["trades"][0]
    error = math.hypot(option["value_today_error"], alone["value_today_error"])
    assert option["value_today"] == pytest.approx(
        alone["value_today"], rel=1e-3, abs=4 * error
    )
    # No jump at default with it; its sensitivities go through its regression.
    jumped = ledger(_pf(_forward(), american), jump_at_default={"EUR": -0.2})
    assert [t["kind"] for t in jumped["trades"]] == ["fx_forward"]
    assert any("jump" in w and "American" in w for w in jumped["warnings"])
    assert (
        jumped["adjustments"]
        == ledger(_pf(_forward()), jump_at_default={"EUR": -0.2})["adjustments"]
    )
    r = risks(_pf(_forward(), american)).json()
    assert not any("Left out" in w for w in r["warnings"])
    assert any(w.startswith("American options:") for w in r["warnings"])
    assert {"EUR/USD spot", "price of AAA"} <= {q["label"] for q in r["second_factor"]}


def test_without_a_model_of_the_shares_the_euros_are_still_valued(
    euro_history, monkeypatch
):
    """The options leave, and the netting set is that of the euros alone."""
    alone = ledger(_pf(_forward()))
    stopped = SHARE("AAA", SHARE_DAYS[0])[:-30]
    with monkeypatch.context() as m:
        m.setattr(db, "price_history", lambda ticker, since: stopped)
        unknown = ledger(_pf(_forward(), _option()))
    # AAA has a price and a year of weeks with the rate, none with the euro.
    monkeypatch.setattr(
        db,
        "rates_history",
        lambda *a: (
            [(d, 2.0 + 0.1 * (k % 7)) for k, d in enumerate(SHARE_DAYS[:300])]
            if a[2] < SHARE_DAYS[250]
            else [(d, 2.0 + 0.1 * (k % 7)) for k, d in enumerate(SHARE_DAYS[-100:])]
        ),
    )
    short = ledger(_pf(_forward(), _option()))
    for body, why in ((unknown, "No close of AAA"), (short, "common weeks")):
        assert [t["kind"] for t in body["trades"]] == ["fx_forward"]
        assert body["market"]["equities"] == []
        assert any("on shares are left out" in w and why in w for w in body["warnings"])
        assert body["adjustments"] == alone["adjustments"]


def test_a_share_without_history_is_an_explicit_error():
    r = post(_pf(_option(100.0, underlying="ZZZ")))
    assert "No close of ZZZ" in r.text, r.text


# ── Sensitivities of a netting set, by adjoint differentiation ───────────────


def risks(pf: Portfolio, netting_set="example-corporate-isda", **body):
    return client.post(
        "/api/xva/portfolio/sensitivities",
        json={
            "portfolio": pf.model_dump(mode="json"),
            "netting_set_id": netting_set,
            "paths": PATHS,
            **body,
        },
    )


def test_the_sensitivities_of_the_teaching_swap_recomposed_are_the_same():
    page = client.post(
        "/api/xva/sensitivities",
        json={
            "portfolio": "single_swap",
            "paths": PATHS,
            "sector": "basic_materials_energy_industrials",
        },
    ).json()
    par = run(portfolio="single_swap")["trades"][0]["fixed_rate"]
    r = risks(_pf(_swap(par)))
    assert r.status_code == 200, r.text
    mine = r.json()
    assert mine["portfolio"] == "ledger"
    for key in ("adjustments", "swap_rates", "swaption_vols", "sa_cva"):
        assert mine[key] == page[key], key


def test_adjoint_sensitivities_of_a_trade_off_the_market_match_bumped_quotes():
    # Off the market, starting in a year, on the other side: nothing the
    # teaching portfolios have.
    pf = _pf(
        _swap(0.040, years=7, start=add_years(AS_OF, 1), payer=False),
        _swap(0.052, years=4),
        quantity=1.0,
    )
    base = risks(pf, seed=3).json()
    tenors = [q["tenor"] for q in base["swap_rates"]]
    for tenor in (5, 10):
        reported = base["swap_rates"][tenors.index(float(tenor))]
        bumped = {}
        quoted = test_xva.PAR[tenor]
        try:
            for sign in (+1, -1):
                test_xva.PAR[tenor] = quoted + sign * 1e-4
                bumped[sign] = risks(pf, seed=3).json()["adjustments"]
        finally:
            test_xva.PAR[tenor] = quoted
        for name in ("cva", "dva"):
            finite = (bumped[1][name]["value"] - bumped[-1][name]["value"]) / 2e-4
            assert reported[name]["value"] == pytest.approx(
                finite, rel=0.03, abs=3 * reported[name]["error"]
            ), (tenor, name)
    # Both trades end before 10 years... the 8-year receiver does not: the
    # 10-year quote matters, the 30-year one does not.
    assert base["swap_rates"][tenors.index(10.0)]["cva"]["value"] != 0.0
    assert base["swap_rates"][-1]["cva"]["value"] == 0.0


def test_the_euro_quote_risks_match_bumped_quotes():
    # Contracts written in numbers: the page's teaching trades are struck at
    # the par rate of the curve, and would move with the quote.
    euro_swap = _swap(0.034, years=8, payer=False).model_copy(
        update={"currency": "EUR"}
    )
    pf = _pf(
        _swap(0.045, years=7),
        euro_swap,
        RateFxSpec(
            product="cross_currency_swap",
            currency="EUR",
            notional=NOTIONAL,
            start=AS_OF,
            maturity=add_years(AS_OF, 6),
            fixed_rate=0.045,
            foreign_rate=0.030,
            domestic_notional=1.12 * NOTIONAL,
        ),
    )
    base = risks(pf, seed=3).json()
    assert len(base["foreign_swap_rates"]) == len(test_xva.EUR_PAR)

    # The curve bootstrapped again, Hull-White fitted again, the exchange
    # rate's volatility in the model calibrated again: the same draws.
    h = 1e-7

    def finite(quotes: dict, key, move) -> dict:
        kept, valued = quotes[key], {}
        try:
            for sign in (+1, -1):
                quotes[key] = move(kept, sign * h)
                valued[sign] = risks(pf, seed=3).json()["adjustments"]
        finally:
            quotes[key] = kept
        return {
            name: (valued[1][name]["value"] - valued[-1][name]["value"]) / (2 * h)
            for name in ("cva", "dva")
        }

    checks = [
        (row, test_xva.EUR_PAR, tenor, lambda q, x: q + x)
        for row, tenor in zip(base["foreign_swap_rates"], test_xva.EUR_PAR)
    ] + [
        (row, test_xva.EUR_VOLS, key, lambda q, x: (q[0] + x, q[1]))
        for row, key in zip(base["foreign_swaption_vols"], test_xva.EUR_VOLS)
    ]
    # Two of each here; measured on all eleven, 4.6e-5 at worst.
    for row, quotes, key, move in checks:
        if key not in (5, 10, (1, 5), (2, 10)):
            continue
        for name, bump in finite(quotes, key, move).items():
            assert bump != 0.0, (row["label"], name)
            assert row[name]["value"] == pytest.approx(bump, rel=1e-4), (
                row["label"],
                name,
            )


def test_a_netting_set_with_a_share_has_the_sensitivities_of_both_factors():
    pf = _pf(_swap(0.047), _option(100.0), quantity=1.0)
    pf.transactions[1].quantity = 3000.0  # 3 000 calls next to the swap
    r = risks(pf, seed=5)
    assert r.status_code == 200, r.text
    body = r.json()
    by_label = {q["label"]: q for q in body["second_factor"]}
    assert set(by_label) == {
        "dividend yield of AAA",
        "price of AAA",
        "market volatility of AAA",
        "correlation of the dollar rate and AAA",
    }
    # Bought calls: the bank is owed more when the share rises or moves more
    # (the CVA, a cost, grows), less when it pays more dividends.
    assert by_label["price of AAA"]["cva"]["value"] < 0
    assert by_label["market volatility of AAA"]["cva"]["value"] < 0
    assert by_label["dividend yield of AAA"]["cva"]["value"] > 0
    assert by_label["dividend yield of AAA"]["level"] == pytest.approx(0.015)
    # The delta against the share's price moved in the store, same draws.
    valued = {}
    for sign in (+1, -1):
        scale = 1.0 + sign * 0.001

        def moved(ticker, since, scale=scale):
            return [(d, v * scale) for d, v in SHARE(ticker, since)]

        original = db.price_history
        db.price_history = moved
        try:
            valued[sign] = risks(pf, seed=5).json()["adjustments"]["cva"]["value"]
        finally:
            db.price_history = original
    finite = (valued[1] - valued[-1]) / (0.002 * by_label["price of AAA"]["level"])
    reported = by_label["price of AAA"]["cva"]
    assert reported["value"] == pytest.approx(
        finite, rel=0.05, abs=3 * reported["error"]
    )
    # SA-CVA: a relative shift of the price, in the bucket of an unknown sector.
    sa = body["sa_cva"]
    (aaa,) = sa["equities"]
    assert (aaa["name"], aaa["bucket"], aaa["bucket_source"]) == (
        "AAA",
        11,
        "unassigned",
    )
    price = by_label["price of AAA"]
    assert aaa["delta"] == pytest.approx(
        price["level"] * price["cva_unilateral"]["value"], rel=1e-9
    )
    assert sa["capital_equity_delta"] == pytest.approx(0.7 * abs(aaa["delta"]))
    assert sa["capital_equity_vega"] == pytest.approx(abs(aaa["vega"]))
    assert sa["capital"] > sa["capital_credit_spread_delta"] > 0
    warned = " ".join(body["warnings"])
    assert "sector of AAA are not in the store" in warned
    assert "nor for a dividend yield" in warned
    # The swap rates still have theirs.
    assert any(q["cva"]["value"] != 0.0 for q in body["swap_rates"])


def test_each_share_of_a_netting_set_has_its_sensitivities(monkeypatch):
    pf = _pf(_option(100.0), _option(100.0, underlying="BBB"), quantity=100.0)
    # A sold option too, so that the correlation between the shares matters.
    pf.transactions[1].quantity = -100.0
    body = risks(pf, seed=5).json()
    by_label = {q["label"]: q for q in body["second_factor"]}
    assert set(by_label) == {
        f"{what} {ticker}"
        for ticker in ("AAA", "BBB")
        for what in (
            "dividend yield of",
            "price of",
            "market volatility of",
            "correlation of the dollar rate and",
        )
    } | {"correlation of AAA and BBB"}
    # The sold option offsets more of the bought one when the shares move
    # together: a smaller CVA, which is a cost.
    pair = by_label["correlation of AAA and BBB"]
    assert pair["cva"]["value"] > 0 and pair["move_label"] == "+0.01"
    assert by_label["price of AAA"]["cva"]["value"] < 0
    assert by_label["price of BBB"]["cva"]["value"] > 0

    # In one bucket the two offset each other in full; in two, at 15 %.
    together = body["sa_cva"]
    a, b = (e["delta"] for e in together["equities"])
    assert a * b < 0
    assert together["capital_equity_delta"] == pytest.approx(0.7 * abs(a + b))
    given = risks(pf, seed=5, equity_buckets={"AAA": 5, "bbb": 8}).json()
    apart = given["sa_cva"]
    assert [(e["bucket"], e["bucket_source"]) for e in apart["equities"]] == [
        (5, "given"),
        (8, "given"),
    ]
    wa, wb = 0.30 * a, 0.50 * b
    assert apart["capital_equity_delta"] == pytest.approx(
        math.sqrt(wa * wa + wb * wb + 2 * 0.15 * wa * wb)
    )
    assert not any("are not in the store" in w for w in given["warnings"])
    assert given["adjustments"] == body["adjustments"]
    assert risks(pf, equity_buckets={"AAA": 14}).status_code == 422
    assert "fixed" in " ".join(body["warnings"])

    # The delta against BBB's price moved in the store, same draws.
    valued = {}
    for sign in (+1, -1):

        def moved(ticker, since, scale=1.0 + sign * 0.001):
            k = scale if ticker == "BBB" else 1.0
            return [(d, v * k) for d, v in SHARE(ticker, since)]

        monkeypatch.setattr(db, "price_history", moved)
        valued[sign] = risks(pf, seed=5).json()["adjustments"]["cva"]["value"]
    row = by_label["price of BBB"]
    finite = (valued[1] - valued[-1]) / (0.002 * row["level"])
    assert row["cva"]["value"] == pytest.approx(
        finite, rel=0.05, abs=3 * row["cva"]["error"]
    )


def test_euros_and_shares_have_their_sensitivities_together(euro_history):
    pf = _pf(_swap(0.047), _forward(), _option(100.0))
    pf.transactions[2].quantity = -20_000.0
    r = risks(pf, seed=5)
    assert r.status_code == 200, r.text
    body = r.json()
    by_label = {q["label"]: q for q in body["second_factor"]}
    assert set(by_label) == {
        "EUR/USD spot",
        "market volatility of EUR/USD",
        "correlation of dollar and euro rates",
        "correlation of the dollar rate and EUR/USD",
        "correlation of the euro rate and EUR/USD",
        "dividend yield of AAA",
        "price of AAA",
        "market volatility of AAA",
        "correlation of the dollar rate and AAA",
        "correlation of the euro rate and AAA",
        "correlation of EUR/USD and AAA",
    }
    # Euros bought, a call sold: the netting set offsets more as they move
    # together, and its CVA, a cost, shrinks.
    assert by_label["correlation of EUR/USD and AAA"]["cva"]["value"] > 0
    assert by_label["EUR/USD spot"]["cva"]["value"] < 0
    assert by_label["price of AAA"]["cva"]["value"] > 0
    assert len(body["foreign_swap_rates"]) == len(test_xva.EUR_PAR)
    assert any(q["cva"]["value"] != 0.0 for q in body["foreign_swap_rates"])
    # SA-CVA has every class.
    sa = body["sa_cva"]
    assert [c["currency"] for c in sa["currencies"]] == ["EUR"]
    assert [e["name"] for e in sa["equities"]] == ["AAA"]
    classes = [
        sa[f"capital_{k}"]
        for k in (
            "interest_rate_delta",
            "interest_rate_vega",
            "credit_spread_delta",
            "fx_delta",
            "fx_vega",
            "equity_delta",
            "equity_vega",
        )
    ]
    assert min(classes) > 0 and sa["capital"] == pytest.approx(sum(classes))
    spot = by_label["EUR/USD spot"]
    assert sa["currencies"][0]["fx_delta"] == pytest.approx(
        spot["level"] * spot["cva_unilateral"]["value"], rel=1e-9
    )


def test_too_many_shares_for_the_sensitivities_are_refused(monkeypatch):
    monkeypatch.setattr(calculation, "_MAX_SHARES_DIFFERENTIATED", 1)
    pf = _pf(_option(100.0), _option(100.0, underlying="BBB"))
    r = risks(pf)
    assert r.status_code == 422 and "at most 1 shares" in r.text, r.text
    assert len(ledger(pf)["market"]["equities"]) == 2  # still valued


def test_fewer_shares_are_differentiated_next_to_euros(monkeypatch, euro_history):
    monkeypatch.setattr(calculation, "_MAX_SHARES_BESIDE_CURRENCY", 1)
    options = [_option(100.0), _option(100.0, underlying="BBB")]
    r = risks(_pf(_forward(), *options))
    assert r.status_code == 422 and "at most 1 shares next to" in r.text, r.text
    assert risks(_pf(*options)).status_code == 200


def test_the_share_sensitivities_run_one_at_a_time_and_say_when_they_do_not_fit(
    monkeypatch,
):
    held = []

    def too_large(*args, **kwargs):
        held.append(calculation._LARGE_RUN.locked())
        raise RuntimeError("aad::blocklist: memory ceiling exceeded (1 blocks)")

    monkeypatch.setattr(calculation.qm, "xva_sensitivities", too_large)
    r = risks(_pf(_option(100.0)))
    assert r.status_code == 422 and "more memory than one computation" in r.text
    assert "blocklist" not in r.text
    # Held during the run, given back after its failure; for a regression too.
    r = client.post("/api/xva/sensitivities", json={"portfolio": "bermudan"})
    assert r.status_code == 422 and "too many trades" in r.text
    assert held == [True, True] and not calculation._LARGE_RUN.locked()


def test_a_book_of_options_too_large_for_the_container_is_refused():
    # Each option keeps its value and its share's price on every path.
    pf = _pf(*[_option(80.0 + k, years=5) for k in range(60)])
    r = post(pf, paths=50_000)
    assert r.status_code == 422 and "exceed the memory limit" in r.text, r.text


def test_sensitivities_say_what_they_do_not_cover():
    r = risks(_pf(_swap(0.047), netting_set="example-dealer-im"), "example-dealer-im")
    assert r.status_code == 422 and "initial margin" in r.text
    digital = _option(product="digital", params={"strike": 100.0, "is_call": True})
    r = risks(_pf(digital))
    assert r.status_code == 422 and "holds a digital option" in r.text
    # A swap already running has its sensitivities: its coupon in progress
    # is a known amount, differentiated like any cash flow.
    body = risks(_pf(_swap(0.045, start=date(2025, 3, 31)))).json()
    assert body["adjustments"]["cva"]["value"] < 0


def test_the_margin_of_the_sensitivities_is_chosen_on_the_whole_netting_set():
    # The digital is left out of them; because of it, the margin the valuation
    # shows is the regression's, not SIMM's.
    digital = _option(product="digital", params={"strike": 100.0, "is_call": True})
    pf = _pf(_swap(0.047), digital, netting_set="example-dealer-im")
    margin = ledger(pf, "example-dealer-im")["initial_margin"]
    assert margin["model"] == "regression"
    r = risks(pf, "example-dealer-im", borrowing_spread=0.004)
    assert r.status_code == 200, r.text
    assert r.json()["adjustments"]["mva"]["value"] < 0
    assert any("Left out of these" in w for w in r.json()["warnings"])


def test_an_american_under_initial_margin_says_how_far_it_is_from_the_valuation():
    put = _option(110.0, call=False, product="american_vanilla")
    for spec, said in ((put, True), (_option(110.0, call=False), False)):
        pf = _pf(spec, netting_set="example-dealer-im", quantity=-1000.0)
        body = risks(pf, "example-dealer-im").json()
        assert said == any("with an American option" in w for w in body["warnings"])


def test_a_portfolio_has_the_sensitivities_of_the_kva_it_shows():
    pf = _pf(_swap(0.047))
    shown = ledger(pf, cost_of_capital=0.08)["adjustments"]["kva"]
    body = risks(pf, cost_of_capital=0.08).json()
    assert body["adjustments"]["kva"]["value"] == pytest.approx(shown, rel=0.02)
    assert risks(pf).json()["adjustments"]["kva"] is None


def test_an_american_option_has_its_sensitivities():
    """X8-A1 of WP 23 §20: before, it was left out of them."""
    put = _option(100.0, product="american_vanilla", call=False, years=2)
    pf = _pf(_swap(0.047), put, quantity=1.0)
    pf.transactions[1].quantity = 3000.0
    body = risks(pf, seed=5, paths=10_000)
    assert body.status_code == 200, body.text
    body = body.json()
    said = " ".join(body["warnings"])
    assert "eft out" not in said
    assert "American options: against" in said and "dates of the simulation" in said
    by_label = {q["label"]: q for q in body["second_factor"]}
    # A bought put: more exposure when the share moves more or pays more.
    vega = by_label["market volatility of AAA"]["cva"]["value"]
    assert vega < 0 and by_label["dividend yield of AAA"]["cva"]["value"] < 0
    # In the SA-CVA too.
    sa = body["sa_cva"]
    (aaa,) = sa["equities"]
    assert aaa["vega"] < 0
    price = by_label["price of AAA"]
    assert aaa["delta"] == pytest.approx(
        price["level"] * price["cva_unilateral"]["value"], rel=1e-9
    )
    assert sa["capital_equity_vega"] == pytest.approx(abs(aaa["vega"]))

    # Its vega against the volatility moved in the model, its regression
    # fitted again on each side.
    from api.app.xva import calculation

    run, valued = calculation.qm.xva_sensitivities, {}
    h = 0.01
    for sign in (+1, -1):

        def moved(*args, foreign, sign=sign, **kwargs):
            for asset in foreign["assets"]:
                asset["market_volatility"] += sign * h
            return run(*args, foreign=foreign, **kwargs)

        calculation.qm.xva_sensitivities = moved
        try:
            valued[sign] = risks(pf, seed=5, paths=10_000).json()
        finally:
            calculation.qm.xva_sensitivities = run
    finite = (
        valued[1]["adjustments"]["cva"]["value"]
        - valued[-1]["adjustments"]["cva"]["value"]
    ) / (2 * h)
    assert vega == pytest.approx(finite, rel=0.05)


def test_the_audit_record_holds_the_trades_and_not_the_portfolio(store):
    ledger(_pf(_swap(0.047)), seed=5)
    ((event_type, payload),) = store["events"]
    assert event_type == "xva.valuation"
    assert payload.request["portfolio"] == "ledger" and payload.request["seed"] == 5
    assert payload.request["counterparty_rating"] == "BBB"
    (trade,) = payload.request["trades"]
    assert trade["kind"] == "swap" and trade["fixed_rate"] == 0.047
    assert "owner" not in str(payload.request)


def test_the_audit_record_names_every_share_and_their_correlation(store):
    ledger(_pf(_swap(0.047), _option(100.0), _option(100.0, underlying="BBB")))
    ((_, payload),) = store["events"]
    swap, first, second = payload.request["trades"]
    assert "underlying" not in swap
    assert (first["underlying"], second["underlying"]) == ("AAA", "BBB")
    names = {i.name for i in payload.market_inputs}
    assert {"spot:AAA", "spot:BBB", "volatility:BBB", "correlation:AAA:BBB"} <= names
    assert {"correlation:DGS5:AAA", "correlation:DGS5:BBB"} <= names


def test_the_audit_record_names_the_share_with_the_euro(store, euro_history):
    store["events"].clear()
    ledger(_pf(_forward(), _option(100.0)))
    ((_, payload),) = store["events"]
    names = {i.name for i in payload.market_inputs}
    assert {
        "correlations:USD_EUR_EURUSD",
        "correlations:EUR_EURUSD:AAA",
        "spot:AAA",
        "fx_spot:EURUSD",
    } <= names


def test_the_audit_record_names_an_american_and_its_dates(store):
    booked = portfolio_scripts.book(
        "american-call",
        {"strike": 1.0},
        AS_OF,
        "AAA",
        end=add_years(AS_OF, 1),
        observation_frequency="3M",
    )
    pf = _pf(booked, _option(100.0, product="american_vanilla"))
    pf.transactions[0].trade_date = AS_OF
    ledger(pf)
    ((_, payload),) = store["events"]
    few, daily = payload.request["trades"]
    assert few["kind"] == daily["kind"] == "american_option"
    assert few["exercise_times"] == sorted(few["exercise_times"])
    assert "exercise_times" not in daily


def test_the_ledger_netting_set_is_not_a_portfolio_of_the_xva_page():
    r = client.post("/api/xva/netting-set", json={"portfolio": "ledger"})
    assert r.status_code == 422
    listed = client.get("/api/xva/portfolios").json()["portfolios"]
    assert "ledger" not in [p["id"] for p in listed]

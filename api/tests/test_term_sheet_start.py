"""A library product started now, later or already, and settled once every
date is past (blueprint/wp/36-term-sheet-schedules.md, lot 2, D3).

The term sheet's `start` places the product against the valuation date:
on it, the start fixing is the day's spot; after it, a forward start
priced by Monte Carlo; before it, the past events are fixed on the
ticker's stored closes (fixings.py, read here from a fake series); every
date past, the response is the settlement, flow by flow, and not a price.
"""

from datetime import date

import pytest

from app import fixings, portfolio_scripts, pricing_service
from app.schemas import ScriptedProductRequest, ScriptRequest

V = date(2026, 12, 31)
TYPED = dict(rate=0.03, spot=100.0, vol=0.25, valuation_date=V, model="black_scholes")
MC = dict(**TYPED, n_paths=20_000, seed=5)

#: A fake SPY history: one close a weekday, rising one cent a day from 90.
CLOSES = {
    date.fromordinal(o): 90.0 + 0.01 * (o - date(2024, 1, 1).toordinal())
    for o in range(date(2024, 1, 1).toordinal(), V.toordinal())
    if date.fromordinal(o).weekday() < 5
}


@pytest.fixture
def stored(monkeypatch):
    """The database's closes replaced by CLOSES (no database in the tests)."""

    def read(ticker, since):
        assert ticker == "SPY"
        return fixings.OnOrBefore((d, c) for d, c in CLOSES.items() if d >= since)

    monkeypatch.setattr(fixings, "stored", read)
    return CLOSES


def price(**kw):
    return pricing_service.price_scripted_product(ScriptedProductRequest(**kw))


def test_a_product_started_on_the_valuation_date_prices_as_today():
    # the page's default case does not move: start = valuation date
    default = price(product="athena-autocall", **MC)
    started = price(product="athena-autocall", start=V, **MC)
    assert started.npv == pytest.approx(default.npv, rel=1e-12)


def test_a_european_started_later_is_the_forward_start_call():
    strike_date, end = date(2027, 4, 5), date(2028, 1, 4)
    later = price(product="european-call", start=strike_date, end=end, **MC)
    forward = price(
        product="forward-start-call", event_dates=[strike_date], end=end, **MC
    )
    assert later.npv == pytest.approx(forward.npv, rel=1e-12)
    assert later.settlement is None


def test_a_started_product_on_the_closes_is_the_script_with_its_fixings(
    monkeypatch,
):
    # a holiday with no close: its fixing is the close before it
    stored = {d: c for d, c in CLOSES.items() if d != date(2026, 8, 3)}
    monkeypatch.setattr(
        fixings,
        "stored",
        lambda t, since: fixings.OnOrBefore(
            (d, c) for d, c in stored.items() if d >= since
        ),
    )
    start, end = date(2026, 6, 1), date(2027, 6, 1)
    seasoned = price(
        product="asian-call",
        start=start,
        end=end,
        observation_frequency="1M",
        ticker="SPY",
        **MC,
    )
    script = seasoned.script
    dates = portfolio_scripts.event_dates(script, start)
    # each past date on its close, or the last close before it (a weekend)
    past = {d: [stored[max(c for c in stored if c <= d)]] for d in dates if d < V}
    assert len(past) == 7 and date(2026, 8, 3) in past
    by_hand = pricing_service.price_script(
        ScriptRequest(script=script, historical_fixings=past, **MC),
        library=True,
        start_today=True,
    )
    assert seasoned.npv == pytest.approx(by_hand.npv, rel=1e-12)
    codes = [w.code for w in seasoned.warnings]
    assert "started" in codes and "stale_fixing" in codes


def test_the_past_moves_the_price(stored):
    # struck on its 2025 close, four days from its end: worth its intrinsic
    # value on today's spot, far from the same terms started today
    start = date(2025, 1, 2)
    seasoned = price(
        product="european-call", start=start, end=date(2027, 1, 4), ticker="SPY", **MC
    )
    intrinsic = 100.0 - stored[start]
    assert intrinsic > 5.0
    assert seasoned.npv == pytest.approx(intrinsic, abs=0.3)
    fresh = price(product="european-call", start=V, end=date(2027, 1, 4), **MC)
    assert fresh.npv < 1.5


def test_a_missing_close_is_an_explicit_error(monkeypatch):
    monkeypatch.setattr(
        fixings, "stored", lambda t, s: fixings.OnOrBefore([(date(2026, 9, 1), 100.0)])
    )
    with pytest.raises(fixings.MissingFixing, match="SPY on or before .*2026-06-01"):
        price(
            product="european-call",
            start=date(2026, 6, 1),
            end=date(2027, 6, 1),
            ticker="SPY",
            **MC,
        )


def test_an_expired_european_is_settled_on_its_closes(stored):
    start, end = date(2025, 3, 3), date(2026, 3, 2)
    r = price(product="european-call", start=start, end=end, ticker="SPY", **MC)
    s = r.settlement
    assert s is not None
    payoff = max(stored[end] - stored[start], 0.0)
    assert payoff > 0
    assert [(f.date, f.amount) for f in s.flows] == [
        (end, pytest.approx(payoff, rel=1e-12))
    ]
    assert r.npv == s.total == pytest.approx(payoff, rel=1e-12)
    assert r.mc_std_error == 0.0
    assert r.greeks.delta is None and r.greeks.vega is None
    assert s.fixings == {start: [stored[start]], end: [stored[end]]}
    assert r.diagnostics.startswith("settled")


def test_an_autocall_called_early_settles_its_coupon_and_redemption(stored):
    # the fake closes only rise: called on its first call date
    start, first, end = date(2024, 1, 2), date(2025, 1, 2), date(2026, 12, 1)
    r = price(
        product="athena-autocall",
        start=start,
        event_dates=[first, date(2025, 12, 1)],
        end=end,
        ticker="SPY",
        **MC,
    )
    assert [(f.date, f.amount) for f in r.settlement.flows] == [
        (first, pytest.approx(1000 * 1.08))
    ]


def test_an_expired_product_ending_today_waits_for_the_close(stored):
    with pytest.raises(fixings.MissingFixing, match="not stored yet"):
        price(
            product="european-call",
            start=date(2025, 12, 31),
            end=V,
            ticker="SPY",
            **MC,
        )


def test_a_started_product_needs_a_ticker():
    with pytest.raises(ValueError, match="ticker"):
        price(product="european-call", start=date(2026, 6, 1), maturity=1.0, **MC)


@pytest.mark.parametrize(
    "engine, start, why",
    [
        ("pde", date(2027, 3, 1), "does not cover a product starting later"),
        ("analytic", date(2027, 3, 1), "forward smile"),
        ("analytic", date(2026, 6, 1), "ticker"),
    ],
)
def test_analytic_and_pde_refuse_what_they_do_not_cover(engine, start, why, stored):
    # method_coverage: the reason, and never another method in its place
    with pytest.raises(ValueError, match=why):
        price(
            product="european-call",
            start=start,
            maturity=1.0,
            engine=engine,
            **({} if start < V else {"ticker": "SPY"}),
            **TYPED,
        )


def test_a_rates_product_takes_no_start():
    with pytest.raises(ValueError, match="takes no `start`"):
        price(
            product="zero-coupon-bond",
            start=date(2027, 3, 1),
            valuation_date=V,
            model="hull_white",
            rate=0.03,
        )


def test_several_underlyings_cannot_start_in_the_past():
    with pytest.raises(ValueError, match="several underlyings"):
        price(
            product="worst-of-autocall",
            start=date(2026, 6, 1),
            ticker="SPY",
            **MC,
        )


def test_the_end_must_follow_the_start():
    with pytest.raises(ValueError, match="not after the start"):
        ScriptedProductRequest(
            product="european-call",
            start=date(2027, 3, 1),
            end=date(2027, 1, 1),
            **TYPED,
        )


def test_the_market_horizon_follows_the_term_sheet():
    from app import precision

    base = dict(product="european-call", **TYPED)
    assert precision.horizon_years(
        ScriptedProductRequest(**base, end=date(2028, 12, 31)), V
    ) == pytest.approx(2.0, abs=0.01)
    assert precision.horizon_years(
        ScriptedProductRequest(**base, start=date(2027, 12, 31), maturity=1.0), V
    ) == pytest.approx(2.0, abs=0.01)
    assert (
        precision.horizon_years(ScriptedProductRequest(**base, maturity=1.5), V) == 1.5
    )


def test_a_knocked_out_barrier_is_worth_nothing_and_a_live_one_runs_on(stored):
    # the fake closes rise one cent a day: a barrier 2 % above the start is
    # crossed within the first year, one 30 % above it never
    common = dict(
        product="up-and-out-call",
        start=date(2025, 6, 2),
        end=date(2027, 6, 1),
        ticker="SPY",
        **MC,
    )
    knocked = price(terms={"barrier": 1.02}, **common)
    alive = price(terms={"barrier": 1.3}, **common)
    assert knocked.npv == 0.0
    assert alive.npv > 1.0


def test_an_expired_digital_settles_on_its_last_close(stored):
    r = price(
        product="digital-call",
        start=date(2025, 3, 3),
        end=date(2026, 3, 2),
        ticker="SPY",
        **MC,
    )
    assert [(f.date, f.amount) for f in r.settlement.flows] == [
        (date(2026, 3, 2), 100.0)
    ]


def test_a_started_american_takes_its_past_dates_as_rights_not_used(stored):
    r = price(
        product="american-put",
        start=date(2026, 6, 1),
        end=date(2027, 6, 1),
        ticker="SPY",
        **MC,
    )
    assert r.npv > 0.0
    assert "past_rights_unexercised" in [w.code for w in r.warnings]

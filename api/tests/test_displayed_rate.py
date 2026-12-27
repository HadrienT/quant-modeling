"""The market rate a user is shown (#853): -ln DF over the years of interest
DF counts (options.chain_iv_expiries.discount_ttm, data-ingest#111: from the
premium's payment to the exercise's), not over the calendar time to the expiry.

The prices read DF(T) alone: nothing here may move them, nor what a valuation
records of its inputs."""

import math
from contextlib import contextmanager
from dataclasses import replace
from datetime import date, timedelta

import pytest

from app import chain_iv, db, market_snapshot as ms, replay
from app import valuation
from app.schemas import ScriptRequest

SNAP = date(2026, 11, 26)
SPOT, RATE, YIELD, VOL = 100.0, 0.045, 0.013, 0.20
DAY = 1.0 / 365.0
#: The rounding of ln(exp(x)) / x over a day: 1e-16 / (0.045 / 365).
ROUNDING = 1e-11


def expiry(days, paid, spot=SPOT, stored=True):
    """An expiry `days` ahead whose discount counts `paid` days at RATE, the
    forward financed over the same days; `stored`: its row holds the count."""
    t, tau = days * DAY, paid * DAY
    return db.ChainIvExpiry(
        SNAP + timedelta(days=days),
        "SPXW",
        t,
        SPOT * math.exp(RATE * tau - YIELD * t),
        math.exp(-RATE * tau),
        spot,
        "parity",
        tau if stored else None,
    )


def at(expiries, days, typed=None):
    return chain_iv.MarketCarry.at(expiries, SPOT, days * DAY, typed)


# ── The rate ──────────────────────────────────────────────────────────────


@pytest.mark.parametrize(
    "days, paid", [(1, 3), (3, 1), (15, 17), (30, 32), (365, 367), (7, 7)]
)
def test_the_rate_is_read_over_the_days_the_discount_counts(days, paid):
    c = at([expiry(days, paid)], days)
    assert c.zero_rate == pytest.approx(RATE, abs=ROUNDING)
    # What the pricers take still gives DF and F back at the horizon.
    assert c.rate == c.market_rate == pytest.approx(RATE * paid / days, abs=ROUNDING)
    assert c.rate - c.dividend == pytest.approx(c.carry, abs=1e-15)
    # The yield is the forward's own: F DF / S = exp(-q T), whatever the days.
    assert c.dividend == pytest.approx(YIELD, abs=ROUNDING)


def test_a_row_without_the_count_is_read_over_its_ttm():
    c = at([expiry(30, 30, stored=False), expiry(90, 90, stored=False)], 60)
    assert c.counts_calendar_time
    assert c.zero_rate == c.market_rate == pytest.approx(RATE, abs=ROUNDING)


def test_no_rate_where_both_payments_fall_on_one_day():
    # Friday 11 October 2024: its Monday is Columbus Day, both paid on Tuesday.
    curve = [expiry(3, 0), expiry(4, 1), expiry(5, 2)]
    c = at(curve, 3)
    assert c.interest == 0.0 and c.zero_rate is None
    assert c.market_rate == 0.0 and math.isfinite(c.dividend)
    # Before that expiry too; past it the days counted come back.
    assert at(curve, 1).zero_rate is None
    assert at(curve, 3.5).zero_rate == pytest.approx(RATE, abs=ROUNDING)
    # A curve of that expiry alone counts none, however far it is extended.
    assert at([expiry(3, 0)], 30).zero_rate is None


@pytest.mark.parametrize("days", [1, 2, 6.5, 8, 14.2, 20, 60, 200, 365, 900])
def test_a_curve_may_mix_rows_with_and_without_the_count(days):
    """During the recompute, or SPY's own rows continued on ^SPX's: each DF is
    read over its own count, between the pillars and past the last."""
    curve = [
        expiry(1, 3),
        expiry(8, 8, stored=False),
        expiry(15, 17),
        expiry(30, 30, stored=False),
        expiry(182, 184),
        expiry(365, 365, stored=False),
    ]
    assert at(curve, days).zero_rate == pytest.approx(RATE, abs=ROUNDING)


def test_an_index_expiry_keeps_its_count_on_the_funds_curve():
    fund = [expiry(30, 30, stored=False), expiry(60, 60, stored=False)]
    index = [expiry(30, 32), expiry(90, 93), expiry(365, 368)]
    joined, ext = chain_iv.extended_by_proxy(fund, index, "^SPX", 0.0)
    assert ext is not None
    assert [e.discount_ttm for e in joined] == [None, None, 93 * DAY, 368 * DAY]
    assert at(joined, 365).zero_rate == pytest.approx(RATE, abs=ROUNDING)


# ── The read ──────────────────────────────────────────────────────────────


def fake_cursor(monkeypatch, rows, seen):
    class Cursor:
        def execute(self, sql, params):
            seen.append(sql)

        def fetchall(self):
            return rows

    @contextmanager
    def cursor():
        yield Cursor()

    monkeypatch.setattr(db, "_cursor", cursor)


def test_the_count_is_read_null_and_zero_apart(monkeypatch):
    row = (SNAP, "SPXW", 0.01, 100.0, 0.99, 100.0, "parity")
    seen = []
    fake_cursor(monkeypatch, [(*row, None), (*row, 0.0), (*row, 0.02)], seen)
    got = db.options_chain_iv_expiries("^SPX", SNAP)
    assert [e.discount_ttm for e in got] == [None, 0.0, 0.02]
    # The column may not exist yet: it is named inside the row's JSON only,
    # never as a column (checked on PostgreSQL 16 with and without it).
    assert len(seen) == 1
    assert "discount_ttm" not in seen[0].replace("to_jsonb(e) ->> 'discount_ttm'", "")


def test_a_database_error_is_not_taken_for_a_missing_column(monkeypatch):
    @contextmanager
    def cursor():
        raise db.StoreUnavailable("connection refused")
        yield

    monkeypatch.setattr(db, "_cursor", cursor)
    with pytest.raises(db.StoreUnavailable):
        db.options_chain_iv_expiries("^SPX", SNAP)


# ── The messages, the price and the record ────────────────────────────────

TTMS = (91, 182, 365, 547)
EXTRA = 2  # days of interest each discount counts past the calendar's


def rows(expiries):
    out = []
    for e in expiries:
        for i in range(-16, 17):
            k = 0.025 * i
            strike = e.forward * math.exp(k)
            s = VOL * math.sqrt(e.ttm)
            d1 = (-k + 0.5 * s * s) / s
            n = lambda x: 0.5 * math.erfc(-x / math.sqrt(2.0))  # noqa: E731
            call = e.discount * (e.forward * n(d1) - strike * n(d1 - s))
            price = call if k >= 0 else call - e.discount * (e.forward - strike)
            out.append(
                db.ChainIvRow(
                    expiry=e.expiry,
                    root=e.root,
                    option_type="call" if k >= 0 else "put",
                    strike=strike,
                    ttm=e.ttm,
                    bid=price * 0.99,
                    ask=price * 1.01,
                    mid=price,
                    exercise="european",
                    forward=e.forward,
                    discount=e.discount,
                    implied_vol=VOL,
                    log_moneyness=k,
                    flags=0,
                )
            )
    return out


@pytest.fixture
def store(monkeypatch):
    """Call it with the expiries the database is to hold."""
    monkeypatch.setenv(ms.OPTION_DATA_ENV, "chain_iv")

    def hold(expiries):
        ms.clear_caches()
        chain = rows(expiries)
        load = db.ChainIvLoad(SNAP, len(chain), "synthetic", 8, "parity")
        for name, value in (
            ("options_chain_iv_load_on_or_before", load),
            ("options_chain_iv", chain),
            ("options_chain_iv_expiries", list(expiries)),
            ("options_chain_iv_dividends", []),
            ("price_on_or_before", (SNAP, SPOT)),
        ):
            monkeypatch.setattr(db, name, lambda t, d, value=value: value)

    yield hold
    ms.clear_caches()


def message(code, rate=None, days=365):
    m = ms.local_vol_market("AAA", rate, SNAP, days * DAY)
    [text] = [w["message"] for w in m.warnings if w["code"] == code]
    return text


COUNTED = [expiry(d, d + EXTRA) for d in TTMS]


def test_the_messages_show_the_zero_rate_and_the_days(store):
    store([expiry(1, 3), *COUNTED])
    text = message("market_carry", days=1)
    assert "rate 4.5000%, dividend yield of 1.3000%" in text
    assert "counts 3 days of interest" in text and "over 1 day to" in text
    assert "carry 12.2000%" in text  # 3 days of 4.5 % less one of 1.3 %
    assert "13.5" not in text
    text = message("rate_override", rate=0.03, days=1)
    assert "typed rate 3.0000% replaces the market's 4.5000%" in text
    assert "over 1 day where the market's discount counts 3 days" in text
    assert "so the price differs even at the same rate" in text
    assert "13.5" not in text
    text = message("market_carry", rate=0.045, days=1)
    # 12.2 % of carry against 4.5 % typed: a number of the pricing, and the
    # market's dividend yield stays 1.3 %.
    assert "pricing yield of -7.7000%, which is not the market's" in text
    assert "so a dividend yield" not in text
    assert "rate 4.5000%" not in message("market_carry", rate=0.03, days=1)


def test_the_messages_say_when_there_is_no_rate(store):
    store([expiry(3, 0), *COUNTED])
    text = message("market_carry", days=3)
    assert "no rate" in text and "counts no interest" in text
    text = message("rate_override", rate=0.03, days=3)
    assert "replaces the market's discount, which counts no interest" in text
    assert "0.0000%" not in text


def test_a_stored_row_without_the_count_reads_as_before(store):
    store([expiry(d, d, stored=False) for d in TTMS])
    assert message("market_carry").endswith(
        "at 1.00y: carry 3.2000%, rate 4.5000%, so a dividend yield of 1.3000%."
    )
    assert message("rate_override", rate=0.03) == (
        "The typed rate 3.0000% replaces the market's 4.5000% for discounting; the "
        "forward stays the market's. Leave the rate empty to price on the market's "
        "discount."
    )


@pytest.mark.parametrize("model", ["black_scholes", "local_vol"])
@pytest.mark.parametrize("rate", [None, 0.03])
def test_the_count_moves_no_price_and_no_recorded_input(store, model, rate):
    """The same DFs and forwards with and without the count: the same price,
    risks and recorded inputs to the bit, so a valuation recorded before the
    column replays as reproduced."""
    req = ScriptRequest(
        script=f"{expiry(365, 0).expiry.isoformat()}\n    pays max(spot() - 100, 0)\n",
        ticker="AAA",
        model=model,
        rate=rate,
        valuation_date=SNAP,
        n_paths=2_000,
        seed=7,
    )
    seen = []
    for expiries in ([replace(e, discount_ttm=None) for e in COUNTED], COUNTED):
        store(expiries)
        m = ms.local_vol_market("AAA", rate, SNAP, 365 * DAY)
        seen.append(
            (
                valuation.price("script", req),
                (m.rate, m.dividend, m.curve, m.sigma_loc_flat),
            )
        )
    (before, market), (after, market_after) = seen
    assert market_after == market
    assert after.response.npv == before.response.npv
    assert after.response.greeks == before.response.greeks
    assert after.response.risks == before.response.risks
    assert after.market_inputs == before.market_inputs
    recorded = [i.model_dump(mode="json") for i in before.market_inputs]
    assert any(i["name"] == "carry:AAA" for i in recorded)
    assert replay._drifted(recorded, after.market_inputs) == []
    # And the text is what the count changed.
    assert before.response.warnings != after.response.warnings

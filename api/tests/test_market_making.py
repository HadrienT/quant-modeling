"""The paper market maker's routes, on a fake of data-ingest's rows.

What matters: a page that is late, not quoting or not started says so; the net
result is the gross less the fees; no market price leaves the API; the error of
a mean markout grows when the fills of an hour move together.
"""

from __future__ import annotations

import math
import os
from datetime import date, datetime, timedelta, timezone

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import numpy as np
import pytest
from fastapi.testclient import TestClient

from api.app import db, market_making as mm
from api.app.main import app
from api.app.routers import market_making as routes

NOW = datetime(2026, 12, 31, 15, 30, 20, tzinfo=timezone.utc)
SETTINGS = {
    "gamma": 1e-5,
    "order_size": 0.01,
    "inventory_limit": 0.1,
    "latency": 0.1,
    "maker_fee": 0.003,
    "skew": True,
}


def _account(ts: datetime, **over) -> mm.Account:
    values = dict(
        position=0.02,
        spread=12.0,
        inventory=-15.0,
        fees=400.0,
        fills=150,
        orders_sent=900,
        holes=0,
        unknown_seconds=0.0,
        quoted_width=6.4,
        quoted_sides=2,
    )
    return mm.Account(ts, **{**values, **over})


@pytest.fixture
def client(monkeypatch):
    """A service that wrote the minute 15:29 of the 31st, and quotes."""
    routes._CACHE._store.clear()
    monkeypatch.setattr(routes, "_now", lambda: NOW)
    last = _account(NOW.replace(minute=29, second=0))
    monkeypatch.setattr(mm, "current", lambda: mm.Series("abc", SETTINGS, last))
    quoting = mm.Quoting(NOW.replace(hour=1, minute=25), True, None, date(2026, 12, 30))
    monkeypatch.setattr(mm, "quoting", lambda config, day: [quoting])
    monkeypatch.setattr(
        mm, "minutes", lambda config, day: [last] if day == last.day else []
    )
    monkeypatch.setattr(
        mm,
        "days",
        lambda config, day, count: [
            last,
            _account(datetime(2026, 12, 30, 23, 59, tzinfo=timezone.utc)),
        ],
    )
    yield TestClient(app)
    routes._CACHE._store.clear()


def test_a_running_maker_and_its_account(client):
    body = client.get("/api/market-making/status").json()
    assert body["state"] == "running" and body["reason"] is None
    assert body["settings"]["latency_ms"] == 100
    assert body["calibration_date"] == "2026-12-30"
    account = body["last_minute"]
    # $400 at the flat 0.30 % is $133,333, after as much the day before.
    assert body["volume_30d"] == 267_000 and body["fee_rate"] == 0.001
    assert account["fees"] == 133
    assert account["gross"] == account["spread"] + account["inventory"] == -3.0
    assert account["net"] == account["gross"] - account["fees"]


def test_three_minutes_without_a_row_is_late(client, monkeypatch):
    # The minute 15:29 ends at 15:30: late from 15:33 on, not before.
    for after, state in ((179, "running"), (181, "late")):
        monkeypatch.setattr(
            routes,
            "_now",
            lambda s=after: NOW.replace(second=0) + timedelta(seconds=s),
        )
        assert client.get("/api/market-making/status").json()["state"] == state


def test_a_maker_without_parameters_says_why_it_does_not_quote(client, monkeypatch):
    stopped = mm.Quoting(
        NOW.replace(hour=0, minute=0),
        False,
        "no calibration of the 2 days before",
        None,
    )
    monkeypatch.setattr(mm, "quoting", lambda config, day: [stopped])
    body = client.get("/api/market-making/status").json()
    assert body["state"] == "not_quoting"
    assert body["reason"] == "no calibration of the 2 days before"


def test_before_the_first_run_the_state_is_explicit(client, monkeypatch):
    """The tables do not exist yet: not an outage of the database."""

    class Missing(Exception):
        sqlstate = "42P01"

    def no_table():
        raise db.StoreUnavailable("relation does not exist") from Missing()

    class Cursor:
        def __enter__(self):
            no_table()

        def __exit__(self, *_):
            return False

    monkeypatch.undo()
    monkeypatch.setattr(db, "_cursor", Cursor)
    body = client.get("/api/market-making/status").json()
    assert body["state"] == "not_started" and body["last_minute"] is None
    assert client.get("/api/market-making/days").status_code == 404
    assert client.get("/api/market-making/calibration").status_code == 404


def test_an_unreachable_store_is_a_503_not_an_empty_page(client, monkeypatch):
    def down():
        raise db.StoreUnavailable("connection refused")

    monkeypatch.setattr(mm, "current", down)
    assert client.get("/api/market-making/status").status_code == 503


def test_the_days_say_which_are_complete(client):
    days = client.get("/api/market-making/days").json()["days"]
    assert [(d["date"], d["complete"]) for d in days] == [
        ("2026-12-31", False),
        ("2026-12-30", True),
    ]


def test_a_day_without_rows_is_empty_and_the_range_is_bounded(client):
    body = client.get("/api/market-making/minutes?day=2026-12-01").json()
    assert body["date"] == "2026-12-01" and body["minutes"] == []
    assert client.get("/api/market-making/days?count=91").status_code == 422
    assert client.get("/api/market-making/fills?days=15").status_code == 422


def _fill(ts, edge=2.0, markouts=(1.0, 0.0, None)):
    return mm.Fill(ts, "buy", 0.01, edge, markouts)


def test_the_fills_carry_no_market_price(client, monkeypatch):
    start = NOW.replace(hour=2, minute=0, second=0)
    rows = [_fill(start + timedelta(minutes=10 * i)) for i in range(60)][::-1]
    monkeypatch.setattr(mm, "fills", lambda config, first, last: rows)
    body = client.get("/api/market-making/fills").json()
    assert body["total"] == 60 and len(body["fills"]) == routes.FILLS_SHOWN
    assert [m["seconds"] for m in body["markouts"]] == [0, 1, 10, 60]
    assert body["markouts"][-1] == {
        "seconds": 60,
        "n": 0,
        "mean": None,
        "half_width": None,
    }
    every = client.get("/api/market-making/minutes").json()["minutes"][0]
    for row in (body["fills"][0], every):
        assert not {"price", "mid", "bid", "ask", "mid_before"} & row.keys()


def test_no_price_can_be_worked_out_of_the_account(client, monkeypatch):
    """Fees over size give a price, P&L over position a move of the mid, when
    they are exact."""
    price, size = 88_123.45, 0.01
    before = _account(NOW, position=0.05, fees=400.0, inventory=-15.0)
    after = _account(
        NOW + timedelta(minutes=1),
        position=0.05,
        fees=400.0 + 0.003 * price * size,
        inventory=-15.0 + 0.05 * 7.3,
    )
    a, b = routes._account(before), routes._account(after)
    assert all(
        float(x[k]).is_integer()
        for x in (a, b)
        for k in ("spread", "inventory", "fees", "gross", "net")
    )
    assert abs((b["fees"] - a["fees"]) / (0.003 * size) - price) > 1_000
    assert b["inventory"] == a["inventory"]  # a move of $7 does not show
    assert b["net"] == b["gross"] - b["fees"]


def test_the_fees_follow_the_schedule_step_by_step():
    # 10,000 at 0.30 %, 90,000 at 0.20 %, 400,000 at 0.10 %, 1,000,000 at
    # 0.08 %, 3,500,000 at 0.06 % and 2,800,000 at 0.03 %.
    assert mm.fees_up_to(7.8e6) == pytest.approx(30 + 180 + 400 + 800 + 2100 + 840)
    assert mm.fees_up_to(0) == 0
    for start, rate in mm.FEE_SCHEDULE:
        assert mm.fee_rate(start) == rate
        slope = mm.fees_up_to(start + 100) - mm.fees_up_to(start)
        assert slope == pytest.approx(100 * rate, abs=1e-6)
    assert mm.fee_rate(9_999) == 0.003 and mm.fee_rate(1e12) == 0


def test_the_days_of_a_window_pay_together_what_its_volume_costs(client, monkeypatch):
    """No dollar is charged twice or skipped; the oldest day leaves the window."""
    last = _account(NOW.replace(minute=29, second=0), fees=3_000.0)  # $1 million
    series = mm.Series("abc", SETTINGS, last)
    rows = [mm.replace(last, ts=last.ts - timedelta(days=i)) for i in range(45)]
    fees = [
        mm.charged(series, a, mm.volume_before(series, a.day, rows)).fees
        for a in reversed(rows)
    ]
    assert math.fsum(fees[:30]) == pytest.approx(mm.fees_up_to(30e6))
    # From then on, 29 days are behind each day: $29 million, so 0.02 %.
    assert fees[29:] == pytest.approx([200.0] * 16)

    def read(config, day, count):
        first = day - timedelta(days=count - 1)
        return [a for a in rows if first <= a.day <= day]

    monkeypatch.setattr(mm, "current", lambda: series)
    monkeypatch.setattr(mm, "days", read)
    days = client.get("/api/market-making/days?count=2").json()["days"]
    assert [d["fees"] for d in days] == [200, 200]
    body = client.get("/api/market-making/status").json()
    assert body["volume_30d"] == 30e6 and body["fee_rate"] == 0.0002

    # A day is charged the same minute by minute, the first one included.
    monkeypatch.setattr(
        mm, "minutes", lambda config, day: [a for a in rows if a.day == day]
    )
    for a, fee in ((rows[0], 200), (rows[-1], round(fees[0]))):
        found = client.get(f"/api/market-making/minutes?day={a.day}").json()
        assert [m["fees"] for m in found["minutes"]] == [fee]


def test_the_minutes_of_an_interruption_are_left_out():
    """The service writes them with the account frozen, and adds the length of
    the interruption where the feed comes back."""
    start = NOW.replace(hour=3, minute=0, second=0)
    # Lost from 03:02:30 to 03:06:20: the ends of 03:02 to 03:05 were not seen.
    lost = [0, 0, 0, 0, 0, 0, 230, 230]
    rows = [
        _account(start + timedelta(minutes=i), unknown_seconds=float(u))
        for i, u in enumerate(lost)
    ]
    seen = [r.ts.minute for r in mm.observed(rows)]
    assert seen[:2] == [0, 1] and seen[-2:] == [6, 7]
    assert not {3, 4, 5} & set(seen)


def test_a_date_out_of_range_is_refused(client):
    for path in ("minutes", "fills", "calibration"):
        for day in ("9999-12-31", "0001-01-01"):
            url = f"/api/market-making/{path}?day={day}"
            assert client.get(url).status_code == 422


def test_the_calibration_is_in_dollars_and_hours(client, monkeypatch):
    found = mm.Calibration(
        date(2026, 12, 30),
        {
            "A": (0.04, 0.03, 0.05),
            "k": (0.004, 0.0036, 0.0044),
            "sigma_60s": (440.0, 400.0, 480.0),
            "rate_1000": (0.0016, 0.001, 0.0025),
            "rate_10": (0.037, 0.03, 0.045),
            "rate_of_something": (1.0, 1.0, 1.0),
        },
    )
    monkeypatch.setattr(mm, "calibration", lambda on: found)
    body = client.get("/api/market-making/calibration").json()
    assert body["decay"] == pytest.approx(0.4)
    assert body["volatility"] == pytest.approx(4.4 * math.sqrt(60))
    assert [r["distance"] for r in body["rates"]] == [0.1, 10.0]
    far = body["rates"][1]
    assert far["measured"] == pytest.approx(3600 * 0.0016)
    assert far["model"] == pytest.approx(3600 * 0.04 * math.exp(-4))


def test_the_interval_of_independent_values_is_the_usual_one():
    x = np.random.default_rng(1).normal(1.0, 2.0, 4000)
    found = mm.clustered_mean((i, 0.01, v) for i, v in enumerate(x))
    assert found.mean == pytest.approx(x.mean())
    assert found.half_width == pytest.approx(
        1.96 * x.std(ddof=1) / math.sqrt(len(x)), rel=1e-3
    )


def test_a_mean_markout_is_per_coin():
    start = NOW.replace(hour=2, minute=0, second=0)
    rows = [
        mm.Fill(start, "buy", 0.01, 2.0, (1.0, -10.0, None)),
        mm.Fill(start, "sell", 0.0025, 4.0, (1.0, 10.0, None)),
    ]
    found = dict(mm.markouts(rows))
    assert found[0].mean == pytest.approx(2.4)
    assert found[10].mean == pytest.approx(-6.0)


@pytest.mark.parametrize("hours", [5, 10, 48])
def test_the_interval_covers_when_the_fills_of_an_hour_move_together(hours):
    """A common shock per hour: an interval that ignored it would be too narrow
    by a factor of about 4 and would cover the true mean one time in three."""
    rng = np.random.default_rng(2)
    covered, trials = 0, 1000
    for _ in range(trials):
        shocks = rng.normal(0, 1, hours)
        rows = [
            (h, 1.0, 0.5 + shocks[h] + rng.normal())
            for h in range(hours)
            for _ in range(20)
        ]
        found = mm.clustered_mean(rows)
        covered += abs(found.mean - 0.5) < found.half_width
    # 95 % nominal; four standard errors of a proportion on 1,000 trials: 2.8 %
    assert 0.922 < covered / trials < 0.978


def test_too_few_hours_give_a_mean_without_an_interval():
    found = mm.clustered_mean([(h, 1.0, 1.0 * h) for h in range(4)] + [(9, 1.0, None)])
    assert found == mm.Mean(4, 1.5, None)

"""The historical correlations read nothing after their as-of date (#715).

`xva_equity._correlation` (rho_{S,r} of the Heston-Hull-White route and of
the xVA page) and `xva_fx._correlations` (the two-currency netting set) bin
daily closes into weeks ending Friday. With an as-of date on a Wednesday the
last bin's Friday label lies after it: the reported window must end on the
as-of date, and observations after it must not move the estimate.
"""

from __future__ import annotations

import math
from datetime import date, timedelta

import pandas as pd
import pytest

from api.app import db, fx, heston_hull_white, xva_equity, xva_fx

AS_OF = date(2026, 12, 16)  # a Wednesday
assert AS_OF.weekday() == 2
#: Business days from three years before the as-of date to ten days after it.
DAYS = [
    AS_OF - timedelta(days=3 * 365) + timedelta(days=k)
    for k in range(3 * 365 + 11)
    if (AS_OF - timedelta(days=3 * 365) + timedelta(days=k)).weekday() < 5
]


def _noise(k: int, salt: float) -> float:
    x = math.sin(12.9898 * k + salt) * 43758.5453
    return 2.0 * (x - math.floor(x)) - 1.0


def _paths(after_as_of_shock: float):
    """A rate, a share following it with correlation ~0.4, a second rate and
    an exchange rate; every day after AS_OF gets `after_as_of_shock` added,
    co-moving, so a look-ahead would show in the estimates."""
    rate, share, eur, spot = [4.0], [100.0], [3.0], [1.1]
    for k in range(1, len(DAYS)):
        a, b = _noise(k, 0.0), _noise(k, 1.3)
        shock = after_as_of_shock if DAYS[k] > AS_OF else 0.0
        rate.append(rate[-1] + 0.03 * a + shock)
        share.append(share[-1] * math.exp(0.01 * (0.4 * a + 0.9 * b) + shock))
        eur.append(eur[-1] + 0.03 * (0.6 * a + 0.8 * _noise(k, 2.9)) + shock)
        spot.append(spot[-1] * math.exp(0.005 * _noise(k, 4.1) - shock))
    return rate, share, eur, spot


def _store(monkeypatch, after_as_of_shock: float) -> None:
    rate, share, eur, spot = _paths(after_as_of_shock)
    since_ok = lambda d, since: since is None or d >= since  # noqa: E731
    monkeypatch.setattr(
        db,
        "fred_series",
        lambda series_id, since=None: pd.Series(
            [v for d, v in zip(DAYS, rate) if since_ok(d, since)],
            index=pd.to_datetime([d for d in DAYS if since_ok(d, since)]),
        ),
    )
    monkeypatch.setattr(
        db,
        "price_history",
        lambda ticker, since=None: [
            (d, v) for d, v in zip(DAYS, share) if since_ok(d, since)
        ],
    )
    monkeypatch.setattr(
        db,
        "rates_history",
        lambda table, series_id, since: [
            (d, v) for d, v in zip(DAYS, eur) if since_ok(d, since)
        ],
    )
    spot_series = pd.Series(spot, index=DAYS)
    monkeypatch.setattr(
        fx,
        "pair_history",
        lambda base, quote, since=None: spot_series[
            [since_ok(d, since) for d in spot_series.index]
        ],
    )


def test_spot_rate_window_ends_on_a_wednesday_as_of(monkeypatch):
    _store(monkeypatch, 0.0)
    est, start, end = xva_equity._correlation("SPY", AS_OF, 2)  # noqa: SLF001
    assert end == AS_OF
    assert start > AS_OF - timedelta(days=2 * 365)
    got = heston_hull_white.historical_spot_rate_correlation("SPY", AS_OF)
    assert f"to {AS_OF.isoformat()}," in got.source
    assert got.value == pytest.approx(max(min(est.value, 0.99), -0.99))


def test_spot_rate_estimate_ignores_the_days_after_the_as_of_date(monkeypatch):
    _store(monkeypatch, 0.0)
    calm = xva_equity._correlation("SPY", AS_OF, 2)  # noqa: SLF001
    _store(monkeypatch, 0.5)
    shocked = xva_equity._correlation("SPY", AS_OF, 2)  # noqa: SLF001
    assert shocked == calm
    # The shock is there to be seen one week later.
    later = xva_equity._correlation("SPY", AS_OF + timedelta(days=7), 2)  # noqa: SLF001
    assert later[0].value != pytest.approx(calm[0].value, abs=1e-6)


def test_two_currency_correlations_ignore_the_days_after_the_as_of_date(
    monkeypatch,
):
    _store(monkeypatch, 0.0)
    calm = xva_fx._correlations(AS_OF)  # noqa: SLF001
    _store(monkeypatch, 0.5)
    shocked = xva_fx._correlations(AS_OF)  # noqa: SLF001
    assert shocked == calm
    assert calm[-1] == AS_OF

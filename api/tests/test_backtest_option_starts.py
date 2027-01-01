"""An option strategy started on each day of one of its cycles
(api/app/backtest/option_starts.py), on the synthetic markets of
test_backtest_options.py, made longer."""

import math
from datetime import timedelta

import numpy as np
import pytest
from fastapi.testclient import TestClient

from api.app.audit.sinks import InMemorySink, set_sink_for_testing
from api.app.audit.sinks import reset_sink_for_testing
from api.app.backtest import option_starts as os_
from api.app.backtest import options, record
from api.app.main import app
from api.app.replay import ReplayOutcome
from api.app.tasks import Cancelled, Task

from test_backtest_options import (  # noqa: F401 -- the fixtures
    COVERED,
    SCRIPT,
    START,
    _wait,
    stock,
    store,
)

pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")


def _lengthen(fake, days=200, every=10, scale=1.0):
    """A market that does not repeat itself from one cycle to the next."""
    fake.days = [START + timedelta(days=k) for k in range(days)]
    fake.level = {
        d: scale * 4000.0 * (1 + 0.05 * math.sin(k / 9) + 0.03 * math.sin(k / 4.3))
        for k, d in enumerate(fake.days)
    }
    fake.expiries = [START + timedelta(days=n) for n in range(every, days + 90, every)]
    return fake


@pytest.fixture
def index_market(store):  # noqa: F811
    return _lengthen(store)


@pytest.fixture
def stock_market(stock):  # noqa: F811
    _lengthen(stock, scale=0.1)
    stock.ex_dates = [("MSFT", stock.days[k], 0.75) for k in (4, 60, 120)]
    return stock


def _request(market, **changes):
    return options.OptionStrategyRequest(
        **{**dict(script=SCRIPT, start=START, end=market.days[-1]), **changes}
    )


def _alone(req, day, since):
    """The growth of the run a user would ask from that day, over the same closes."""
    r = options.run_option_strategy(req.model_copy(update={"start": day}))
    return r.equity[-1] / dict(zip(r.dates, r.equity))[since] - 1


def test_each_start_is_the_run_asked_from_that_day(index_market):
    req = _request(index_market)
    found = os_.run_option_starts(req)
    assert found.cycle == 10 and found.starts == index_market.days[:10]
    assert (found.measured_from, found.measured_to) == (
        index_market.days[9],
        index_market.days[-1],
    )
    for day, growth in zip(found.starts, found.growth):
        assert growth == _alone(req, day, found.measured_from)
    assert found.lowest == min(found.growth) < found.median < found.highest
    assert found.highest == max(found.growth)
    assert found.median == pytest.approx(np.median(found.growth))


def test_covered_calls_too_with_their_dividends(stock_market):
    req = _request(
        stock_market, script=COVERED.replace("days=30", "days=10"), root="MSFT"
    )
    found = os_.run_option_starts(req)
    assert len(found.starts) == found.cycle
    for day, growth in zip(found.starts, found.growth):
        assert growth == _alone(req, day, found.measured_from)


def test_a_long_cycle_is_covered_by_a_bounded_number_of_starts(index_market):
    index_market.expiries = [START + timedelta(days=n) for n in range(40, 290, 40)]
    found = os_.run_option_starts(_request(index_market))
    assert found.cycle == 40 and len(found.starts) == os_.MAX_STARTS
    assert found.starts[0] == START and found.starts[-1] == index_market.days[39]
    assert len(set(found.starts)) == os_.MAX_STARTS


def test_a_period_too_short_is_refused_with_what_it_lacks(index_market):
    with pytest.raises(options.UserError, match="longer period"):
        os_.run_option_starts(_request(index_market, end=index_market.days[25]))
    with pytest.raises(options.UserError, match="at least 40 are needed"):
        os_.run_option_starts(_request(index_market, end=index_market.days[35]))


def test_a_cancelled_task_stops_between_or_within_starts(index_market):
    task = Task(id="t", kind="option_starts")
    seen = []
    report = task.report

    def spy(fraction, step=None):
        seen.append(fraction)
        task.cancel_requested = step == "First day 3 of 10"
        return report(fraction, step)

    task.report = spy
    with pytest.raises(Cancelled):
        os_.run_option_starts(_request(index_market), task)
    assert min(np.diff(seen)) > -1e-12 and seen[-1] < 0.5


def test_the_route_runs_a_task_records_it_and_it_replays(index_market):
    sink = InMemorySink()
    set_sink_for_testing(sink)
    try:
        client = TestClient(app)
        asked = _request(index_market).model_dump(mode="json")
        response = client.post("/api/backtest/options/starts", json=asked)
        assert response.status_code == 202
        body = _wait(client, response.json()["id"])
        assert body["status"] == "done", body["error"]
        assert body["options"] is None
        assert len(body["option_starts"]["growth"]) == 10
        (event,) = [e for e in sink.events if e.type == "backtest.run"]
        event = event.model_dump(mode="json")
        assert event["payload"]["kind"] == "option_starts"
        assert event["payload"]["family_id"] is None
        assert event["payload"]["headline"]["starts"] == 10
        replayed = record.replay(event)
        assert replayed.outcome == ReplayOutcome.REPRODUCED
        assert replayed.differences == []
    finally:
        reset_sink_for_testing()

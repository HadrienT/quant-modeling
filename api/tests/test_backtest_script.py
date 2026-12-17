"""A strategy script run on the backtest page (issue #622): the real
`quantbacktest` wheel on the market of test_backtest.py.

What is checked is this repository's half: what the page hands the engine for
a script, what it refuses before running, and that a script whose method is a
built-in one gives the strategy route's figures (quant-backtest B11 §7:
"a script with no signal is the built-in method, bit for bit").
"""

from __future__ import annotations

from datetime import date

import pytest

from api.app.backtest import record, script
from api.app.backtest import schemas as s
from api.app.replay import ReplayOutcome
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    client,
    members,
    sink,
    store,
)

pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

#: The strategy route's STRATEGY request, written as a script.
MIN_VAR = (
    'strategy "Minimum variance"\n'
    "universe all\n"
    "schedule rebalance monthly, execute next_close\n"
    "portfolio minimum_variance(window=120d, max_weight=50%)\n"
    "costs proportional(5bp)\n"
)

SCRIPT = dict(
    script=MIN_VAR,
    tickers=STRATEGY["tickers"],
    start=STRATEGY["start"],
    end=STRATEGY["end"],
    initial_capital=STRATEGY["initial_capital"],
    bootstrap_replications=STRATEGY["bootstrap_replications"],
    mean_block_length=STRATEGY["mean_block_length"],
    seed=STRATEGY["seed"],
    newey_west_lags=STRATEGY["newey_west_lags"],
)


def run(**changes) -> script.StrategyScriptResponse:
    return script.run_script(script.StrategyScriptRequest(**{**SCRIPT, **changes}))


def test_a_built_in_method_as_a_script_gives_the_strategy_route_s_figures(store):
    from api.app.backtest import engine

    by_script = run()
    by_fields = engine.run_strategy(s.StrategyRequest(**STRATEGY))
    assert by_script.strategy.value == by_fields.strategy.value
    assert by_script.equal_weight.value == by_fields.equal_weight.value
    assert by_script.allocations.weights == by_fields.allocations.weights
    assert by_script.dates[0] == date(2016, 6, 1)


def test_the_response_carries_the_engine_s_identity_of_the_script(store):
    r = run()
    assert len(r.fingerprint) == 64
    assert r.read_back.startswith('Strategy "Minimum variance"')
    assert r.script == MIN_VAR
    assert "trading days" in r.warm_up


def test_an_invalid_script_is_refused_with_its_positions(store, client):
    body = {**SCRIPT, "script": MIN_VAR.replace("monthly", "fortnightly")}
    r = client.post("/api/backtest/script", json=body)
    assert r.status_code == 422
    assert "line 3, column" in r.json()["message"]


@pytest.mark.parametrize(
    "line, needs",
    [
        ('signal b = beta(to=factor("mkt_rf"), window=252d)', "factor returns"),
        ("signal bm = value(price_lag=0d)", "fundamentals"),
        ("signal c = carry()", "futures curves"),
    ],
)
def test_a_table_the_page_does_not_read_is_refused_before_running(line, needs):
    text = (
        'strategy "x"\nuniverse all\nschedule rebalance monthly\n'
        f"{line}\nportfolio long_short({line.split()[1]}, long=top 20%)\n"
    )
    checked = script.validate(text)
    assert checked["ok"], checked["errors"]
    import json

    reasons = script.page_support(json.loads(checked["canonical"]))
    assert any(needs in r for r in reasons)


def test_a_group_and_an_unknown_universe_are_refused():
    import json

    text = (
        'strategy "x"\nuniverse russell\nschedule rebalance monthly\n'
        "signal m = momentum(lookback=12m, skip=1m)\n"
        "score s = rank(m) within sector\n"
        "portfolio long_short(s, long=top 20%)\n"
    )
    reasons = script.page_support(json.loads(script.validate(text)["canonical"]))
    assert any('"russell"' in r for r in reasons)
    assert any("sector" in r and "groups" in r for r in reasons)


def test_short_selling_is_not_offered_on_this_page():
    text = (
        'strategy "x"\nuniverse all\nschedule rebalance monthly\n'
        "signal m = momentum(lookback=12m, skip=1m)\n"
        "portfolio long_short(m, long=top 10%, short=bottom 10%)\n"
    )
    checked = script.validate(text)
    assert not checked["ok"]
    assert "allow_short" in checked["errors"][0]["message"]


def test_universe_all_needs_tickers_and_the_sp500_takes_none(store):
    from api.app.backtest import market

    with pytest.raises(market.MissingData, match="at least two tickers"):
        run(tickers=[])
    with pytest.raises(market.MissingData, match="takes no tickers"):
        run(script=MIN_VAR.replace("universe all", "universe sp500_members"))


def test_a_script_on_the_sp500_holds_a_member_only_while_it_is_one(members):
    r = run(
        tickers=[],
        script=(
            'strategy "Equal weight S&P 500"\nuniverse sp500_members\n'
            "schedule rebalance monthly\nportfolio equal_weight(window=120d)\n"
        ),
    )
    col = {t: i for i, t in enumerate(r.tickers)}
    for day, weights in zip(r.allocations.dates, r.allocations.weights):
        if day < date(2018, 1, 2):
            assert weights[col["CCC"]] == 0.0, day
    assert "universe" in r.data.fingerprints


def test_a_script_run_is_recorded_and_replays(store, client, sink):
    r = client.post("/api/backtest/script", json=SCRIPT)
    assert r.status_code == 200, r.text
    (event,) = [
        e.model_dump(mode="json") for e in sink.events if e.type == record.EVENT_TYPE
    ]
    assert event["payload"]["kind"] == "script"
    assert event["payload"]["request"]["script"] == MIN_VAR
    result = record.replay(event)
    assert result.outcome == ReplayOutcome.REPRODUCED

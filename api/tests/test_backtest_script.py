"""A strategy script run on the backtest page (issue #622): the real
`quantbacktest` wheel on the market of test_backtest.py.

What is checked is this repository's half: what the page hands the engine for
a script, what it refuses before running, and that a script whose method is a
built-in one gives the strategy route's figures (quant-backtest B11 §7:
"a script with no signal is the built-in method, bit for bit").
"""

from __future__ import annotations

import json
from datetime import date, timedelta

import numpy as np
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
        ("signal c = carry()", "futures curves"),
        ('signal b = beta(to=factor("vix"), window=252d)', "not a factor"),
        ('signal b = fundamental("ebitda")', "not a fundamental"),
    ],
)
def test_a_table_the_page_does_not_read_is_refused_before_running(line, needs):
    text = (
        'strategy "x"\nuniverse all\nschedule rebalance monthly\n'
        f"{line}\nportfolio long_short({line.split()[1]}, long=top 20%)\n"
    )
    checked = script.validate(text)
    assert checked["ok"], checked["errors"]
    reasons = script.page_support(json.loads(checked["canonical"]))
    assert any(needs in r for r in reasons), reasons


def test_the_page_names_the_tables_a_script_reads():
    text = (
        'strategy "x"\nuniverse all\nschedule rebalance monthly\n'
        'signal a = fundamental("book_equity") / market_equity(lag=0d)\n'
        'signal iv = low_idiosyncratic_volatility(["mkt_rf", "smb", "hml"], 21d)\n'
        'signal f = beta(to=factor("umd"), window=63d)\n'
        "signal p = profitability()\n"
        "signal t = a + iv + f + p\n"
        "portfolio long_short(t, long=top 20%)\n"
    )
    canonical = json.loads(script.validate(text)["canonical"])
    assert script.named_tables(canonical) == (
        {"mkt_rf", "smb", "hml", "umd"},
        {"book_equity", "shares_outstanding", "gross_profit", "total_assets"},
    )
    assert script.page_support(canonical) == []


def test_a_group_the_page_does_not_hold_and_an_unknown_universe_are_refused():
    text = (
        'strategy "x"\nuniverse russell\nschedule rebalance monthly\n'
        "signal m = momentum(lookback=12m, skip=1m)\n"
        "score s = rank(m) within industry\n"
        "portfolio long_short(s, long=top 20%)\n"
    )
    reasons = script.page_support(json.loads(script.validate(text)["canonical"]))
    assert any('"russell"' in r for r in reasons)
    assert any(r.startswith("industry is not a group this page reads") for r in reasons)


# ── Factor returns (issue #734) ──────────────────────────────────────────────

LOW_BETA = (
    'strategy "Low beta"\nuniverse all\nschedule rebalance monthly\n'
    'signal b = beta(to=factor("mkt_rf"), window=126d)\n'
    "portfolio long_short(b, long=bottom 2)\n"
)


def _moved(before, after) -> list[date]:
    """The decisions two runs take differently."""
    assert before.allocations.dates == after.allocations.dates
    return [
        day
        for day, w0, w1 in zip(
            before.allocations.dates,
            before.allocations.weights,
            after.allocations.weights,
        )
        if w0 != w1
    ]


def test_the_assumed_publication_is_the_end_of_the_month_plus_43_days():
    from api.app.backtest import market

    for day, published in [
        (date(2026, 8, 3), date(2026, 10, 13)),
        (date(2026, 8, 31), date(2026, 10, 13)),
        (date(2020, 12, 1), date(2021, 2, 12)),
        (date(2020, 2, 29), date(2020, 4, 12)),
    ]:
        assert market.assumed_publication(day) == published


def test_a_factor_script_runs_past_the_last_factor_day_and_says_so(store):
    """The fake library ends on 2020-10-30, two months before the end asked:
    the later decisions reuse the last window published (issue #783)."""
    r = run(script=LOW_BETA)
    assert r.data.last == date(2020, 12, 31)
    said = r.conventions["factors"]
    assert "end of their month plus 43 days" in said
    assert "the last value is of 2020-10-30, available from 2020-12-13" in said
    assert "script_factors" in r.data.fingerprints


def test_a_factor_return_is_not_read_before_its_publication(store, monkeypatch):
    """No look-ahead: the returns of June 2018 are taken as published on
    2018-08-12. Changing everything from June on leaves every decision before
    that day as it was, and moves later ones."""
    from api.app import db

    cut, published_on = date(2018, 6, 1), date(2018, 8, 12)
    before = run(script=LOW_BETA)
    published = db.french_vintages

    def revised(dataset, start, end):
        return [
            (d, f, v * -3.0 + 1.0 if d >= cut else v, *rest)
            for d, f, v, *rest in published(dataset, start, end)
        ]

    monkeypatch.setattr(db, "french_vintages", revised)
    after = run(script=LOW_BETA)
    moved = _moved(before, after)
    assert moved and min(moved) >= published_on
    # Decisions were taken in between: the test is not vacuous.
    assert any(cut < d < published_on for d in before.allocations.dates)
    assert before.data.fingerprints["script_factors"] != (
        after.data.fingerprints["script_factors"]
    )


def test_a_revision_is_read_from_the_day_it_was_stored(store, monkeypatch):
    """From the second vintage on, `observed_at` dates the value, and the value
    it replaces stays the one read before."""
    from api.app import db

    stored = date(2019, 3, 9)
    before = run(script=LOW_BETA)
    published = db.french_vintages

    def revised(dataset, start, end):
        rows = published(dataset, start, end)
        return rows + [
            (d, f, v * -3.0 + 1.0, stored, False)
            for d, f, v, *_ in rows
            if date(2018, 6, 1) <= d < date(2019, 1, 1)
        ]

    monkeypatch.setattr(db, "french_vintages", revised)
    moved = _moved(before, run(script=LOW_BETA))
    assert moved and min(moved) >= stored


def test_two_versions_stored_on_one_day_are_the_last_one(monkeypatch):
    """The ingestion run twice on a day French revised: the engine takes one
    value per day and availability."""
    from api.app import db
    from api.app.backtest import market

    day, stored = date(2026, 11, 2), date(2026, 12, 12)
    monkeypatch.setattr(
        db,
        "french_vintages",
        lambda *a: [
            (day, "Mkt-RF", 1.0, stored, False),
            (day, "Mkt-RF", 2.0, stored, False),
        ],
    )
    series = market.factor_series(["mkt_rf"], day, day)["mkt_rf"]
    assert list(series.values) == [0.02]
    assert list(series.available_from) == [np.datetime64(stored)]


def test_a_trading_day_without_a_factor_return_is_named(store, monkeypatch):
    from api.app import db
    from api.app.backtest import market

    hole = date(2017, 3, 15)
    published = db.french_vintages
    monkeypatch.setattr(
        db,
        "french_vintages",
        lambda *a: [row for row in published(*a) if row[0] != hole],
    )
    with pytest.raises(
        market.MissingData, match="No mkt_rf factor return on 2017-03-15"
    ):
        run(script=LOW_BETA)


# ── Fundamentals (issue #734) ────────────────────────────────────────────────


class Filings:
    """10-Q and 10-K filings of the four stocks, as fundamentals.items holds
    them: each filing reports its period and a comparative, and a 10-K a
    fiscal year and its fourth quarter."""

    def __init__(self, seed: int = 5):
        rng = np.random.default_rng(seed)
        self.rows = []
        for k, ticker in enumerate(("AAA", "BBB", "CCC", "DDD")):
            for year in range(2014, 2021):
                for q, month in enumerate((3, 6, 9, 12)):
                    period = date(year, month, 28)
                    filed = period + timedelta(days=40 + 20 * (month == 12))
                    form = "10-K" if month == 12 else "10-Q"
                    acc = f"{k}-{year}-{q}"
                    book = float(rng.uniform(50, 150))
                    self.rows += [
                        (ticker, "book_equity", period, 0, book, form, filed, acc),
                        (
                            ticker,
                            "book_equity",
                            period - timedelta(days=365),
                            0,
                            book * 0.9,
                            form,
                            filed,
                            acc,
                        ),
                        (
                            ticker,
                            "shares_outstanding",
                            filed - timedelta(days=10),
                            0,
                            1e6,
                            form,
                            filed,
                            acc,
                        ),
                    ]
                    if form == "10-K":
                        self.rows += [
                            (
                                ticker,
                                "gross_profit",
                                period,
                                364,
                                float(rng.uniform(10, 60)),
                                form,
                                filed,
                                acc,
                            ),
                            (ticker, "gross_profit", period, 91, 1.0, form, filed, acc),
                            (
                                ticker,
                                "total_assets",
                                period,
                                0,
                                200.0,
                                form,
                                filed,
                                acc,
                            ),
                        ]

    def items(self, tickers, items, end):
        return sorted(
            (r for r in self.rows if r[0] in tickers and r[1] in items and r[6] <= end),
            key=lambda r: (r[6], r[7], r[1], r[2]),
        )


@pytest.fixture
def filings(store, monkeypatch):
    from api.app import db

    fake = Filings()
    monkeypatch.setattr(db, "filing_items", fake.items)
    return fake


PROFITABILITY = (
    'strategy "Gross profitability"\nuniverse all\n'
    "schedule rebalance monthly\nsignal gp = profitability()\n"
    "portfolio long_short(gp, long=top 25%)\n"
)


def test_a_fundamental_script_runs_on_the_filings(filings):
    r = run(script=PROFITABILITY)
    assert "fundamentals" in r.data.fingerprints
    assert "gross_profit: the fiscal year of the annual reports" in (
        r.conventions["fundamentals"]
    )
    assert "4 of the 4 tickers have a filing" in r.conventions["fundamentals"]
    # The most profitable of the latest 10-K is held: gross profit over
    # total assets, read from the filing date on.
    col = {t: i for i, t in enumerate(r.tickers)}
    for day, weights in zip(r.allocations.dates, r.allocations.weights):
        known = [
            row
            for row in filings.rows
            if row[1] == "gross_profit" and row[3] == 364 and row[6] <= day
        ]
        if not known:
            continue
        latest = {}
        for row in sorted(known, key=lambda row: row[6]):
            latest[row[0]] = row[4]
        best = max(latest, key=latest.get)
        assert weights[col[best]] > 0, day


def test_a_filing_cannot_move_a_decision_before_its_filing_date(filings, monkeypatch):
    from api.app import db

    cut = date(2018, 6, 29)
    before = run(script=PROFITABILITY)
    later = [
        # DDD's gross profits ten times larger from the cut on: its
        # profitability, gross profit over total assets, ranks first.
        (t, i, p, d, v * 10.0 if (t, i) == ("DDD", "gross_profit") else v, f, fd, a)
        for t, i, p, d, v, f, fd, a in filings.rows
    ]
    moved = [
        row if row[6] <= cut else changed for row, changed in zip(filings.rows, later)
    ]
    monkeypatch.setattr(
        db,
        "filing_items",
        lambda tickers, items, end: [
            r
            for r in sorted(moved, key=lambda r: (r[6], r[7], r[1], r[2]))
            if r[0] in tickers and r[1] in items and r[6] <= end
        ],
    )
    after = run(script=PROFITABILITY)
    pairs = list(
        zip(
            before.allocations.dates,
            before.allocations.weights,
            after.allocations.weights,
        )
    )
    assert all(w0 == w1 for d, w0, w1 in pairs if d <= cut)
    assert any(w0 != w1 for d, w0, w1 in pairs if d > cut)


def test_each_filing_gives_its_latest_period_and_annual_tables_read_10_k_only():
    from api.app.backtest import market

    acc = "0001"
    rows = [
        # A 10-Q and a 10-K/A of the same day (Apple, 2010-01-25): the 10-Q's
        # quarter is the later balance sheet.
        (
            "AAA",
            "book_equity",
            date(2009, 9, 26),
            0,
            31.6,
            "10-Q",
            date(2010, 1, 25),
            "q",
        ),
        (
            "AAA",
            "book_equity",
            date(2009, 12, 26),
            0,
            35.8,
            "10-Q",
            date(2010, 1, 25),
            "q",
        ),
        (
            "AAA",
            "book_equity",
            date(2009, 9, 26),
            0,
            31.6,
            "10-K/A",
            date(2010, 1, 25),
            "r",
        ),
        # A later amendment of an older year says nothing new.
        (
            "AAA",
            "book_equity",
            date(2008, 9, 27),
            0,
            22.3,
            "10-K/A",
            date(2010, 3, 1),
            "s",
        ),
        # Gross profit: the fiscal year of a 10-K, never a quarter or a 10-Q.
        (
            "AAA BBB",
            "gross_profit",
            date(2009, 9, 26),
            364,
            13.1,
            "10-K",
            date(2009, 10, 27),
            acc,
        ),
        (
            "AAA BBB",
            "gross_profit",
            date(2009, 9, 26),
            91,
            4.0,
            "10-K",
            date(2009, 10, 27),
            acc,
        ),
        (
            "AAA BBB",
            "gross_profit",
            date(2009, 12, 26),
            91,
            5.0,
            "10-Q",
            date(2010, 1, 25),
            "q",
        ),
    ]
    out = market.filing_values(rows, ("AAA", "BBB"), ["book_equity", "gross_profit"])
    assets, filed, values = out["book_equity"]
    assert list(assets) == [0] and list(values) == [35.8]
    assert list(filed.astype(object)) == [date(2010, 1, 25)]
    assets, filed, values = out["gross_profit"]
    assert list(assets) == [0, 1] and list(values) == [13.1, 13.1]


# ── Sectors (issue #734) ─────────────────────────────────────────────────────


class Sectors:
    """`prices.sp500_sectors` for the four stocks: one row per spell, with no
    hole, a NULL sector where the sources say nothing. AAA moves as Alphabet
    did on the GICS revision of 2018-09-24, DDD as the REITs on that of
    2016-09-19; BBB's SIC is unknown before its first 10-K under its CIK."""

    def __init__(self):
        rev16, rev18 = date(2016, 9, 19), date(2018, 9, 24)
        gics0 = date(2007, 3, 6)
        self.rows = {
            "gics": [
                ("AAA", gics0, rev18, "Information Technology", None),
                ("AAA", rev18, None, "Communication Services", None),
                ("BBB", gics0, None, "Information Technology", None),
                ("CCC", gics0, None, "Communication Services", None),
                ("DDD", gics0, rev16, "Financials", None),
                ("DDD", rev16, None, "Real Estate", None),
            ],
            "sic": [
                ("AAA", date(1996, 1, 2), None, "BusEq", "Softw"),
                ("BBB", date(1996, 1, 2), date(2017, 2, 10), None, None),
                ("BBB", date(2017, 2, 10), None, "BusEq", "Chips"),
                ("CCC", date(1996, 1, 2), None, "Telcm", "Telcm"),
                ("DDD", date(1996, 1, 2), None, "Money", "Banks"),
            ],
        }

    def read(self, scheme, tickers, start, end):
        return sorted(
            row
            for row in self.rows[scheme]
            if row[0] in tickers
            and row[1] <= end
            and (row[2] is None or row[2] > start)
        )


@pytest.fixture
def sectors(store, monkeypatch):
    from api.app import db

    fake = Sectors()
    monkeypatch.setattr(db, "sp500_sectors", fake.read)
    return fake


WITHIN_SECTOR = (
    'strategy "Momentum within sectors"\nuniverse all\n'
    "schedule rebalance monthly\n"
    "signal m = momentum(lookback=3m, skip=0d)\n"
    "signal d = demean(m) within sector\n"
    "portfolio long_short(d, long=top 2)\n"
)


def test_the_groups_are_a_table_of_dates_and_assets_and_follow_a_change(sectors):
    """Alphabet left Information Technology for Communication Services on
    2018-09-24 (the index applied the revision after the close of Friday
    2018-09-21): the row of the 21st is the old sector, that of the 24th
    the new one."""
    from api.app.backtest import market

    m = market.market(
        ("AAA", "BBB", "CCC", "DDD"), date(2015, 1, 1), date(2020, 12, 31)
    )
    g = market.groups("sector", m)
    assert g.codes.shape == m.close.shape and g.codes.dtype == np.int64
    assert g.labels == (
        "Communication Services",
        "Financials",
        "Information Technology",
        "Real Estate",
    )
    row = {d: i for i, d in enumerate(m.dates.astype(object))}
    label = lambda day, j: g.labels[g.codes[row[day], j]]  # noqa: E731
    assert label(date(2018, 9, 21), 0) == "Information Technology"
    assert label(date(2018, 9, 24), 0) == "Communication Services"
    assert label(date(2016, 9, 16), 3) == "Financials"
    assert label(date(2016, 9, 19), 3) == "Real Estate"
    # A spell the sources say nothing of is in no group: -1, never the next
    # sector carried back.
    sic = market.groups("ff49", m)
    assert (sic.codes[m.dates < np.datetime64("2017-02-10"), 1] == -1).all()
    assert sic.labels[sic.codes[row[date(2017, 2, 10)], 1]] == "Chips"


def test_a_sector_script_runs_and_says_what_it_read(sectors):
    r = run(script=WITHIN_SECTOR)
    said = r.conventions["groups"]
    assert "prices.sp500_sectors" in said
    assert "sector: the GICS sector" in said
    assert "known on 100.0% of the days and stocks" in said
    assert "late, never early" in said and "not shown" in said
    assert "groups" in r.data.fingerprints
    # BBB's SIC is unknown until 2017-02-10, inside the run.
    r = run(script=WITHIN_SECTOR.replace("within sector", "within ff49"))
    assert "Fama-French 49 industry" in r.conventions["groups"]
    assert "known on 100.0%" not in r.conventions["groups"]


def test_a_sector_change_cannot_move_a_decision_before_its_day(sectors):
    """No look-ahead: CCC moved to Information Technology from the cut on
    moves no decision before the cut, and moves one after."""
    cut = date(2018, 3, 1)
    before = run(script=WITHIN_SECTOR)
    rows = sectors.rows["gics"]
    sectors.rows["gics"] = [r for r in rows if r[0] != "CCC"] + [
        ("CCC", date(2007, 3, 6), cut, "Communication Services", None),
        ("CCC", cut, None, "Information Technology", None),
    ]
    after = run(script=WITHIN_SECTOR)
    moved = _moved(before, after)
    assert moved and min(moved) >= cut
    assert any(d < cut for d in before.allocations.dates)
    assert before.data.fingerprints["groups"] != after.data.fingerprints["groups"]


def test_a_missing_classification_is_an_explicit_error(store, monkeypatch):
    from api.app import db
    from api.app.backtest import market

    monkeypatch.setattr(db, "sp500_sectors", lambda *a: [])
    with pytest.raises(market.MissingData, match="holds no gics classification"):
        run(script=WITHIN_SECTOR)


def run_corpus(case):
    """The run of a corpus script, or None when its own limits leave no
    portfolio on this market of four stocks: AAA joins CCC's sector on
    2018-09-24, and 10 % of turnover cannot bring the two back under 40 %."""
    from api.app.backtest import engine

    try:
        return run(script=case["script"])
    except engine.Error as refusal:
        assert str(refusal).startswith("infeasible: "), refusal
        assert "sector_limits(" in case["script"], case["sentence"]
        assert "max_turnover(" in case["script"], case["sentence"]
        return None


def test_sector_limits_and_a_turnover_limit_hold_or_say_they_cannot(filings, sectors):
    """The Black-Litterman script of the corpus: refused by name where its two
    limits contradict each other, run where they do not."""
    import quantbacktest as qb

    from api.app.backtest import engine

    text = next(
        c["script"] for c in qb.strategy_corpus() if "black_litterman(" in c["script"]
    )
    assert "maximum=40%" in text and "max_turnover(10%)" in text
    with pytest.raises(engine.Error, match="infeasible: .* on 2018-10-01"):
        run(script=text)
    r = run(script=text.replace("max_turnover(10%)", "max_turnover(100%)"))
    col = {t: i for i, t in enumerate(r.tickers)}
    # AAA and CCC share a sector from 2018-09-24 on. The weights are targets.
    together = [
        w[col["AAA"]] + w[col["CCC"]]
        for d, w in zip(r.allocations.dates, r.allocations.weights)
        if d >= date(2018, 10, 1)
    ]
    assert together and max(together) == pytest.approx(0.4, abs=1e-9)


def test_the_corpus_scripts_with_groups_run_or_are_refused_by_the_engine(
    filings, sectors
):
    """Acceptance of #734: each script of the engine's corpus that reads a
    group runs on the page, or is refused for another reason with the
    engine's located error (a short leg: short selling is not offered)."""
    import quantbacktest as qb

    with_groups = [
        c
        for c in qb.strategy_corpus()
        if qb.validate_strategy(c["script"], allow_short=True, allow_borrowing=True)[
            "ok"
        ]
        and script.named_groups(
            json.loads(
                qb.validate_strategy(
                    c["script"], allow_short=True, allow_borrowing=True
                )["canonical"]
            )
        )
    ]
    assert with_groups
    ran = 0
    for case in with_groups:
        checked = script.validate(case["script"])
        if not checked["ok"]:
            assert checked["errors"][0]["line"] > 0
            assert case["allow_short"] or case["allow_borrowing"], case["sentence"]
            continue
        assert script.page_support(json.loads(checked["canonical"])) == []
        r = run_corpus(case)
        if r is None:
            continue
        assert "groups" in r.conventions
        ran += 1
    assert ran


def test_the_corpus_scripts_with_fundamentals_run_or_are_refused_by_the_engine(
    filings, sectors
):
    """Acceptance of #734, fundamentals row: each script of the engine's corpus
    that reads a filing (`value`, `profitability`, `market_equity`,
    `fundamental()`) runs on the page, or is refused for another reason with
    the engine's located error (a short leg: short selling is not offered)."""
    import quantbacktest as qb

    with_fundamentals = []
    for c in qb.strategy_corpus():
        checked = qb.validate_strategy(
            c["script"], allow_short=True, allow_borrowing=True
        )
        if checked["ok"] and script.named_tables(json.loads(checked["canonical"]))[1]:
            with_fundamentals.append(c)
    assert with_fundamentals
    ran = 0
    for case in with_fundamentals:
        checked = script.validate(case["script"])
        if not checked["ok"]:
            assert checked["errors"][0]["line"] > 0
            assert case["allow_short"] or case["allow_borrowing"], case["sentence"]
            continue
        assert script.page_support(json.loads(checked["canonical"])) == []
        r = run_corpus(case)
        if r is None:
            continue
        assert "fundamentals" in r.data.fingerprints
        ran += 1
    assert ran


def test_against_data_ingest_when_it_is_reachable():
    """Optional: the real tables, skipped without PGHOST (no database in CI)."""
    import os

    if not os.getenv("PGHOST"):
        pytest.skip("PGHOST is not set: no data-ingest database")
    from api.app.backtest import market

    market._markets._store.clear()
    tickers = ["AAPL", "MSFT", "JNJ", "XOM", "PG"]
    r = run(
        script=LOW_BETA.replace("bottom 2", "bottom 2"),
        tickers=tickers,
        start="2015-01-02",
        end=date.today().isoformat(),
        bootstrap_replications=50,
    )
    # Values are read from their publication, so the run goes past the last one.
    series = market.factor_series(["mkt_rf"], date(2015, 1, 2), date.today())["mkt_rf"]
    assert (series.available_from > series.dates).all()
    assert r.data.last > series.dates[-1].astype(object)
    r = run(
        script=PROFITABILITY,
        tickers=tickers,
        start="2015-01-02",
        end=date.today().isoformat(),
        bootstrap_replications=50,
    )
    # Exxon tags no cost of goods sold, so no gross profit: 4 of the 5
    # (fundamentals.item_coverage: 63% of the members have the item).
    assert "4 of the 5 tickers have a filing" in r.conventions["fundamentals"]


def test_alphabet_s_sector_against_data_ingest_when_it_is_reachable():
    """Optional: the real `prices.sp500_sectors`, skipped without PGHOST or
    before data-ingest's sp500-sectors source has written it."""
    import os

    if not os.getenv("PGHOST"):
        pytest.skip("PGHOST is not set: no data-ingest database")
    from api.app import db

    rows = db.sp500_sectors("gics", ["GOOGL"], date(2018, 9, 21), date(2018, 9, 24))
    if not rows:
        pytest.skip("prices.sp500_sectors holds no gics row yet")
    spells = {(r[1], r[3]) for r in rows}
    assert (date(2018, 9, 24), "Communication Services") in spells
    assert any(s == "Information Technology" for _, s in spells)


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

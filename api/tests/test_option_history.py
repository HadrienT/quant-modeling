"""The option history read from Postgres and from its Parquet files
(api/app/option_history.py): the same arrays, bit for bit, or an error.

The comparison with the SQL needs a throwaway Postgres (`QM_TEST_PG_DSN`,
option_history_data.py). Without one, the files are held against the same
selection written out in Python."""

import math
import shutil
from datetime import date, timedelta

import numpy as np
import pytest
from fastapi.testclient import TestClient
from option_history_data import (  # noqa: F401 -- a fixture
    LOADED,
    fill_expiries,
    fill_postgres,
    needs_postgres,
    postgres,
    registry_of,
    write_files,
)

from api.app import db, option_history

SOURCE, TICKER, ROOT = "thetadata", "^SPX", "SPX"
START, END = date(2024, 1, 3), date(2024, 4, 5)
MAX_DAYS = 70
#: A strike whose log-moneyness is the band itself, to the last bit.
FORWARD, EDGE = 4801.37, 5300.0
BAND = math.log(EDGE / FORWARD)
WINDOW = (SOURCE, TICKER, ROOT, START, END, MAX_DAYS)


#: An expiry data-ingest rejected, whose forward is used all the same.
DISPERSED = "rejected:parity_dispersion"


def history():
    """(rows of chain_history, rows of chain_history_iv_expiries): no session in
    March, sessions before and after the window in the files of its months, an
    expiry rejected, one rejected on its dispersion, one without terms, one on the last day and one past it,
    another root, another ticker and another source, a NULL and a NaN."""
    rng = np.random.default_rng(1)
    days = [
        date(2024, m, d)
        for m, last in ((1, 12), (2, 9), (4, 12))
        for d in range(2, last)
        if date(2024, m, d).weekday() < 5
    ]
    rows, terms = [], []

    def session(source, ticker, root, day):
        for n, status in (
            (0, "accepted"),
            (17, "accepted"),
            (30, "rejected:parity_bounds"),
            (31, DISPERSED),
            (45, None),
            (MAX_DAYS, "accepted"),
            (MAX_DAYS + 1, "accepted"),
        ):
            expiry = day + timedelta(days=n)
            forward = FORWARD if n == 17 else 4800.0 * (1 + 0.02 * rng.uniform(-1, 1))
            if status is not None:
                terms.append((source, ticker, root, day, expiry, forward, 0.99, status))
            for side in ("put", "call"):
                for strike in (3000.0, 4350.0, 4500.0, 4702.5, 5000.0, EDGE, 5325.0):
                    bid = float(rng.uniform(0, 90))
                    rows.append(
                        dict(
                            source=source,
                            date=day,
                            ticker=ticker,
                            expiry=expiry,
                            root=root,
                            option_type=side,
                            strike=strike,
                            bid={4500.0: None, 4702.5: math.nan}.get(strike, bid),
                            ask=None if strike == 5000.0 else bid + 0.1,
                            volume=int(rng.integers(100)),
                        )
                    )

    for day in days:
        session(SOURCE, TICKER, ROOT, day)
        session(SOURCE, TICKER, "SPXW", day)
        session(SOURCE, "SPY", ROOT, day)
        session("optionsdx", TICKER, ROOT, day)
    # An accepted expiry whose session was never loaded: no quote, no error.
    terms.append((SOURCE, TICKER, ROOT, date(2024, 3, 5), date(2024, 3, 15), 4800.0, 1.0, "accepted"))  # fmt: skip
    return rows, terms


ROWS, TERMS = history()
USABLE = ("accepted", DISPERSED)


#: The index closes, but for one session: without a close nor a forward an
#: expiry has no band.
NO_CLOSE = date(2024, 2, 6)
CLOSES = [
    (d, 4750.0 + d.day) for d in sorted({r["date"] for r in ROWS}) if d != NO_CLOSE
]


def selected(start=START, end=END, max_days=MAX_DAYS, band=BAND, root=ROOT):
    """What the SQL selects, written out."""
    forward = {t[:5]: t[5] for t in TERMS if t[7] in USABLE}
    kept = []
    for r in ROWS:
        f = forward.get((r["source"], r["ticker"], r["root"], r["date"], r["expiry"]))
        if (r["source"], r["ticker"], r["root"]) != (SOURCE, TICKER, root):
            continue
        f = f or dict(CLOSES).get(r["date"])
        if f is None or not start <= r["date"] <= end:
            continue
        if (r["expiry"] - r["date"]).days > max_days:
            continue
        if abs(math.log(r["strike"] / f)) <= band:
            kept.append(tuple(r[k] for k in "date expiry option_type strike".split()) + (r["bid"], r["ask"]))  # fmt: skip
    kept.sort(key=lambda q: q[:4])
    return [(d, e, side == "call", k, bid, ask) for d, e, side, k, bid, ask in kept]


def same(a, b):
    assert vars(a).keys() == vars(b).keys()
    for name, x in vars(a).items():
        y = getattr(b, name)
        # The bytes: what the engine's fingerprint is made of.
        assert (x.dtype, x.shape) == (y.dtype, y.shape), name
        assert x.tobytes() == y.tobytes(), name


@pytest.fixture
def files(tmp_path, monkeypatch):
    write_files(tmp_path, "chain_history", ROWS)
    monkeypatch.setenv("QM_OPTION_HISTORY", "files")
    monkeypatch.setenv("QM_OPTION_FILES", str(tmp_path))
    monkeypatch.setattr("api.app.option_files.WAIT_SECONDS", 0.0)
    return tmp_path


@pytest.fixture
def store(monkeypatch):
    """The two small tables read beside the files, and no access to the big one."""
    loads = registry_of(ROWS)

    def terms(source, ticker, root, start, end, max_days):
        return sorted(
            (t[3], t[4], t[5], t[6], t[7] == DISPERSED, None)
            for t in TERMS
            if t[:3] == (source, ticker, root)
            and t[7] in USABLE
            and start <= t[3] <= end
            and t[4] <= t[3] + timedelta(days=max_days)
        )

    def registry(table, source, ticker, start, end):
        assert table == "chain_history"
        return sorted(
            (d, *counted)
            for (s, t, d), counted in loads.items()
            if (s, t) == (source, ticker) and start <= d <= end
        )

    def never(*_):
        raise AssertionError("the table was read")

    monkeypatch.setattr(db, "option_history_terms", terms)
    monkeypatch.setattr(db, "option_history_registry", registry)
    monkeypatch.setattr(db, "option_history_quotes", never)
    return loads


CASES = [
    dict(),
    dict(band=math.nextafter(BAND, 0.0)),  # the strike on the edge goes
    dict(band=1.0, max_days=MAX_DAYS + 1),
    dict(max_days=16),
    dict(start=date(2024, 2, 5), end=date(2024, 2, 5)),
    dict(start=date(2024, 3, 1), end=date(2024, 3, 31)),  # a month without session
    dict(root="SPXW"),
    dict(root="XSP"),
]


def ask(start=START, end=END, max_days=MAX_DAYS, band=BAND, root=ROOT):
    return option_history.quotes(
        SOURCE, TICKER, root, start, end, max_days, band, CLOSES
    )


@pytest.mark.parametrize("case", CASES)
def test_the_files_give_what_the_query_selects(files, store, case):
    same(ask(**case), option_history._from_rows(selected(**case)))


def test_the_cases_hold_what_they_are_there_for():
    rows = selected()
    assert len(rows) > 200 and {r[0].month for r in rows} == {1, 2, 4}
    assert {(r[1] - r[0]).days for r in rows} == {0, 17, 30, 31, 45, MAX_DAYS}
    # Rejected, or without terms: around the close, so not without one.
    alone = {(r[1] - r[0]).days for r in rows if r[0] == NO_CLOSE}
    assert alone == {0, 17, 31, MAX_DAYS}
    assert any(r[4] is None for r in rows) and any(r[5] is None for r in rows)
    assert any(r[4] is not None and math.isnan(r[4]) for r in rows)
    on_edge = sum(r[3] == EDGE and (r[1] - r[0]).days == 17 for r in rows)
    assert on_edge > 0
    inside = selected(band=math.nextafter(BAND, 0.0))
    assert len(rows) - len(inside) == on_edge
    assert not selected(start=date(2024, 3, 1), end=date(2024, 3, 31))


@needs_postgres
@pytest.mark.parametrize("case", CASES)
def test_postgres_and_the_files_give_the_same_arrays(
    postgres, tmp_path, monkeypatch, case  # noqa: F811
):
    fill_postgres(postgres, "chain_history", ROWS)
    fill_expiries(postgres, TERMS)
    write_files(tmp_path, "chain_history", ROWS)
    monkeypatch.delenv("QM_OPTION_HISTORY", raising=False)
    from_table = ask(**case)
    same(from_table, option_history._from_rows(selected(**case)))
    # The tables gone, as they will be.
    postgres.execute("DROP TABLE options.chain_history")
    monkeypatch.setenv("QM_OPTION_HISTORY", "files")
    monkeypatch.setenv("QM_OPTION_FILES", str(tmp_path))
    same(ask(**case), from_table)
    # A session loaded again since the file was written.
    postgres.execute(
        "UPDATE options.chain_history_loads SET loaded_at = loaded_at + interval "
        "'1 microsecond' WHERE date = '2024-02-05'"
    )
    monkeypatch.setattr("api.app.option_files.WAIT_SECONDS", 0.0)
    start, end = case.get("start", START), case.get("end", END)
    if start <= date(2024, 2, 5) <= end and case.get("root") != "XSP":
        with pytest.raises(option_history.OptionHistoryError):
            ask(**case)


@needs_postgres
def test_a_run_has_the_same_fingerprint_on_both(
    postgres, tmp_path, monkeypatch  # noqa: F811
):
    pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")
    from api.app.backtest import options

    fill_postgres(postgres, "chain_history", ROWS)
    fill_expiries(postgres, TERMS)
    write_files(tmp_path, "chain_history", ROWS)
    days = [START + timedelta(days=k) for k in range((END - START).days + 1)]
    monkeypatch.setattr(db, "index_closes", lambda *_: [(d, 4800.0) for d in days])
    monkeypatch.setattr(
        db,
        "fred_first_vintage",
        lambda s, a, b: [(a + timedelta(days=k), 3.0) for k in range((b - a).days + 1)],
    )
    monkeypatch.setattr(db, "final_settlements", lambda _: [(START, 4800.0)])
    monkeypatch.setenv("QM_OPTION_FILES", str(tmp_path))
    whole = [options.SourceSpan(source=SOURCE, first=START, last=END)]
    prints = {}
    for where in option_history.OPTION_HISTORY:
        monkeypatch.setenv("QM_OPTION_HISTORY", where)
        inputs = options.option_inputs(ROOT, whole, START, END, 1e6)
        assert len(inputs.chain["date"]) > 200
        prints[where] = inputs.fingerprint
    assert prints["files"] == prints["postgres"]


# ── What cannot be read is an error, that shows no path ──────────────────────


def drop_a_session(folder, loads):
    del loads[SOURCE, TICKER, date(2024, 2, 5)]


def load_a_session_again(folder, loads):
    count, stamp = loads[SOURCE, TICKER, date(2024, 2, 5)]
    loads[SOURCE, TICKER, date(2024, 2, 5)] = (count, stamp + 1)


def add_a_month(folder, loads):
    loads[SOURCE, TICKER, date(2024, 3, 5)] = (10, 0)


def remove_a_file(folder, loads):
    (folder / "chain_history" / SOURCE / TICKER / "2024-02.parquet").unlink()


def damage_a_file(folder, loads):
    path = folder / "chain_history" / SOURCE / TICKER / "2024-02.parquet"
    path.write_bytes(path.read_bytes()[:-20])


def remove_the_folder(folder, loads):
    shutil.rmtree(folder)


@pytest.mark.parametrize(
    "harm",
    [
        drop_a_session,
        load_a_session_again,
        add_a_month,
        remove_a_file,
        damage_a_file,
        remove_the_folder,
    ],
)
def test_files_that_are_not_what_the_registry_says_are_refused(files, store, harm):
    assert len(ask())
    harm(files, store)
    with pytest.raises(option_history.OptionHistoryError) as refused:
        ask()
    assert str(files) not in str(refused.value) and ".parquet" not in str(refused.value)


@pytest.mark.parametrize("folder", [None, "", "/no/such/folder"])
def test_a_missing_folder_is_refused(store, monkeypatch, folder):
    monkeypatch.setenv("QM_OPTION_HISTORY", "files")
    monkeypatch.delenv("QM_OPTION_FILES", raising=False)
    if folder is not None:
        monkeypatch.setenv("QM_OPTION_FILES", folder)
    with pytest.raises(option_history.OptionHistoryError, match="not available") as e:
        ask()
    assert "/no/such" not in str(e.value)


def test_the_setting(monkeypatch, tmp_path):
    for value in (None, "", " Postgres "):
        monkeypatch.delenv("QM_OPTION_HISTORY", raising=False)
        if value is not None:
            monkeypatch.setenv("QM_OPTION_HISTORY", value)
        assert option_history.files_root() is None
    monkeypatch.setenv("QM_OPTION_HISTORY", "files")
    monkeypatch.setenv("QM_OPTION_FILES", str(tmp_path))
    assert option_history.files_root() == tmp_path
    monkeypatch.setenv("QM_OPTION_HISTORY", "parquet")
    with pytest.raises(option_history.OptionHistoryError, match="postgres, files"):
        option_history.files_root()


def test_postgres_is_read_by_default_and_no_file_is(monkeypatch):
    monkeypatch.delenv("QM_OPTION_HISTORY", raising=False)
    asked = []
    monkeypatch.setattr(
        db, "option_history_quotes", lambda *a: asked.append(a) or selected()
    )
    monkeypatch.setattr(option_history, "file_months", None)
    same(ask(), option_history._from_rows(selected()))
    assert asked == [(*WINDOW, BAND, CLOSES)]


def test_a_strike_that_has_no_logarithm_is_an_error_as_in_sql():
    with pytest.raises(option_history.OptionHistoryError, match="not positive"):
        option_history._within(np.array([1.0, 0.0]), 0.1)
    assert option_history._within(np.array([np.nan, 1.0]), 0.1).tolist() == [False, True]  # fmt: skip


def test_the_registry_query_is_the_reader_s(monkeypatch):
    with pytest.raises(ValueError):
        db.option_history_registry("chain_iv", SOURCE, TICKER, START, END)
    assert LOADED.microsecond  # the stamps compared are not whole seconds


def test_the_page_is_told_and_replay_answers_503(files, store, monkeypatch):
    """The task fails with the sentence; a route that reads at once gives a 503."""
    pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")
    from api.app import tasks
    from api.app.backtest import market, options
    from api.app.main import app

    remove_a_file(files, store)
    monkeypatch.setattr(db, "index_closes", lambda *_: [(START, 4800.0), (END, 4800.0)])
    monkeypatch.setattr(market, "annual_cash_rate", lambda d: np.full(len(d), 0.03))
    script = (
        'strategy "Put-write"\nunderlying SPX\nschedule roll at_expiry\n'
        "options short put(expiry=nearest, days=30, strike=atm_below)\n"
        "size collateral(100%)\ncosts fill(half_spread=50%)\n"
    )
    request = dict(
        script=script, root=ROOT, source=SOURCE, start=str(START), end=str(END)
    )
    client = TestClient(app)
    task_id = client.post("/api/backtest/options", json=request).json()["id"]
    tasks._executor.submit(int).result(timeout=60)
    body = client.get(f"/api/backtest/tasks/{task_id}").json()
    assert body["status"] == "failed"
    assert "load registry" in body["error"] and str(files) not in body["error"]
    with pytest.raises(db.StoreUnavailable):  # what the replay route turns into 503
        options.run_option_strategy(options.OptionStrategyRequest(**request))

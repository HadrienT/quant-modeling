"""Portfolio storage round-trip on the real JSON backend: a ledger (dates in
trades and derivative expiries) is written and read back in the current
form, written back once migrated."""

from datetime import date

import pytest

from api.app import fixings
from api.app import portfolio_ledger as L
from api.app import owner_files, owner_names, portfolio_storage
from api.app.backtest import family
from api.app.portfolio_schemas import (
    DerivativeSpec,
    EquitySpec,
    Instrument,
    Portfolio,
    Trade,
)
from api.app.storage import LocalJsonStorage


def test_a_ledger_with_dates_is_saved_and_read_back(tmp_path, monkeypatch):
    store = LocalJsonStorage(tmp_path)
    monkeypatch.setattr(portfolio_storage, "get_storage", lambda: store)
    # the close the option was struck on (no database in the tests)
    monkeypatch.setattr(fixings, "close_on", lambda t, d: 8000.0)
    pf = Portfolio(
        id="p1",
        owner="alice",
        version=2,
        instruments=[
            Instrument(id="EQ:MC.PA", spec=EquitySpec(ticker="MC.PA")),
            Instrument(
                id="call",
                spec=DerivativeSpec(
                    product="vanilla",
                    underlying="^FCHI",
                    expiry=date(2027, 3, 19),
                    params={"strike": 8200.0, "is_call": True},
                ),
            ),
        ],
        transactions=[
            Trade(
                id="t1",
                instrument_id="EQ:MC.PA",
                trade_date=date(2026, 9, 24),
                quantity=10,
                price=397.1,
            ),
            Trade(
                id="t2",
                instrument_id="call",
                trade_date=date(2026, 9, 24),
                quantity=-2,
                price=205.0,
            ),
        ],
    )
    portfolio_storage.save_portfolio(pf)
    back = portfolio_storage.get_portfolio("p1", "alice")
    # read back in the current form: its option the library's European,
    # struck at 8200 on the close of its first trade (WP 36 lot 4)
    assert back == L.migrate(pf)
    spec = back.instruments[-1].spec
    assert (spec.product, spec.start, spec.expiry) == (
        "european-call",
        date(2026, 9, 24),
        date(2027, 3, 19),
    )
    assert spec.terms["strike"] * 8000.0 == pytest.approx(8200.0)
    # and written back: the next read does not migrate again
    assert store.read_json("portfolios/alice/p1")["version"] == L.VERSION
    [summary] = portfolio_storage.list_portfolios("alice")
    assert summary.n_positions == 2


NAMES = ["john_doe", "john/doe", "john%2fdoe", "a..b", "a_b", "a%2e%2eb", "alice"] + [
    "alice.x",
    "alice.y",
    "alice.json",
    "alice%2ex",
    "google:123",
    "_anon",
    "a.b",
]


def test_two_accounts_never_share_their_files(tmp_path, monkeypatch):
    store = LocalJsonStorage(tmp_path)
    monkeypatch.setattr(portfolio_storage, "get_storage", lambda: store)
    monkeypatch.setattr(family, "get_storage", lambda: store)
    for name in NAMES:
        pf = Portfolio(id="p", name=name, owner=name, version=L.VERSION)
        portfolio_storage.save_portfolio(pf)
    for name in NAMES:
        assert portfolio_storage.get_portfolio("p", name).name == name
        [summary] = portfolio_storage.list_portfolios(name)
        assert summary.name == name
    assert len({family.owner_key(name) for name in NAMES}) == len(NAMES)
    assert portfolio_storage.delete_all_portfolios("john/doe") == 1
    assert portfolio_storage.get_portfolio("p", "john_doe") is not None


def test_an_ordinary_account_keeps_the_directory_it_has():
    for name in ("alice", "john_doe", "google:123", "ann@example.com", "a%b"):
        assert owner_names.directory(name) == name
    assert owner_names.file_stem("google:123") == "google:123"


@pytest.fixture
def old_files(tmp_path, monkeypatch):
    """A store as it was written before owner_names, and its accounts."""
    store = LocalJsonStorage(tmp_path)
    for module in (portfolio_storage, family, owner_files):
        monkeypatch.setattr(module, "get_storage", lambda: store)

    def accounts(*names):
        monkeypatch.setattr(owner_files, "_load_users", lambda: dict.fromkeys(names))
        for name in names:
            old = name.replace("/", "_").replace("..", "_")
            pf = Portfolio(id=f"of-{len(name)}", owner=name, version=L.VERSION)
            store.write_json(f"portfolios/{old}/{pf.id}", pf.model_dump(mode="json"))
            store.write_json(f"{family._OWNERS}/{old}", {"key": f"key of {name}"})
        return store

    return accounts


def test_the_files_of_an_account_follow_its_name(old_files, tmp_path):
    names = ["ann@example.com", "john/doe", "a%b", "c..d", "google:123", "bob"]
    old_files(*names)
    for _ in range(2):  # again: nothing changes
        owner_files.move_all()
        for name in names:
            assert family.owner_key(name, create=False) == f"key of {name}"
            [summary] = portfolio_storage.list_portfolios(name)
            assert summary.id == f"of-{len(name)}"
    # and nothing stays behind once they are deleted
    for name in names:
        assert family.forget_owner(name)
        assert portfolio_storage.delete_all_portfolios(name) == 1
    assert list(tmp_path.rglob("*.json")) == []


def test_an_interrupted_move_ends_at_the_next_start(old_files, tmp_path):
    store = old_files("ann.lee")
    store.write_json(f"{family._OWNERS}/ann%Dlee", {"key": "key of ann.lee"})
    owner_files.move_all()
    assert not (tmp_path / family._OWNERS / "ann.json").exists()
    assert family.owner_key("ann.lee", create=False) == "key of ann.lee"


@pytest.mark.parametrize("names", [("ann.lee", "ann"), ("ann.lee", "ann.ray")])
def test_a_file_two_accounts_may_claim_stays(old_files, caplog, names):
    store = old_files(*names)
    before = store.read_json(f"{family._OWNERS}/{names[0]}")
    with caplog.at_level("WARNING", logger=owner_files.logger.name):
        owner_files.move_all()
        assert store.read_json(f"{family._OWNERS}/{names[0]}") == before
    # their portfolios name their owner, and are found
    for name in names:
        assert len(portfolio_storage.list_portfolios(name)) == 1


def test_an_unreadable_store_does_not_stop_the_start(monkeypatch):
    def broken():
        raise ValueError("not JSON")

    monkeypatch.setattr(owner_files, "_load_users", broken)
    owner_files.move_all()


def test_a_newer_file_wins_and_the_log_says_so(old_files, monkeypatch):
    store = old_files("ann.lee")
    store.write_json(f"{family._OWNERS}/ann%Dlee", {"key": "newer"})
    counted = []
    monkeypatch.setattr(owner_files.logger, "warning", lambda m, n: counted.append(n))
    owner_files.move_all()
    assert counted == [1]
    assert family.owner_key("ann.lee", create=False) == "newer"


def test_an_unreadable_portfolio_does_not_keep_the_others(old_files, tmp_path):
    old_files("john/doe")
    (tmp_path / "portfolios/john_doe/broken.json").write_text("{")
    owner_files.move_all()
    assert len(portfolio_storage.list_portfolios("john/doe")) == 1


def test_a_contested_key_goes_with_the_last_account(old_files, tmp_path, monkeypatch):
    old_files("ann.lee", "ann.ray")
    owner_files.move_all()
    file = tmp_path / family._OWNERS / "ann.json"
    for left in (["ann.ray"], []):
        assert file.exists()
        monkeypatch.setattr(owner_files, "_load_users", lambda: dict.fromkeys(left))
        owner_files.forget("ann.lee" if left else "ann.ray")
    assert not file.exists()

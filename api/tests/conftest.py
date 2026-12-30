import os
import sys
from pathlib import Path

# A test-only JWT secret for the whole session (#740), set before any test
# module imports the API: auth.py refuses to import without one, and the tests
# must not depend on a developer's untracked .env (a git worktree has none).
# setdefault: an exported JWT_SECRET (CI's) still wins. Only pytest loads this
# file; the API itself keeps no default (test_jwt_secret_guard.py).
os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

# The production API prices on the same two cards: a test run that held
# ~10 GB of each for its whole duration sent visitors' requests to the CPU
# (#763). The share bounds the launches, whose size never changes a number;
# `_give_gpu_memory_back` below frees what a module leaves in the pools. Read
# once by the library, so it is set before any test module imports it.
os.environ.setdefault("QM_GPU_MEMORY_FRACTION", "0.25")

# `app` lives in api/, which is not on the path when pytest runs from the repo root.
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import pytest  # noqa: E402


@pytest.fixture(scope="module", autouse=True)
def _give_gpu_memory_back():
    """The GPU pools keep what a request freed until the next synchronisation:
    without a trim, until the process exits (#763). The API has its idle
    watcher for that (gpu_pool.py); a test process gives it back per module."""
    yield
    qm = sys.modules.get("quantmodeling")
    trim = getattr(qm, "gpu_trim_idle_pools", None)
    if callable(trim):
        trim(0)


@pytest.fixture(autouse=True)
def _isolated_store_and_caches(tmp_path, monkeypatch):
    """Each test starts with an empty store (storage.py) and empty
    calibration caches: a calibration stored by one test is never served to
    the next, nor written to the repository's ./data. Tests import the API
    both as `app` and as `api.app`, two module trees: both are isolated."""
    import importlib

    trees = []
    for root in ("app", "api.app"):
        try:
            trees.append(
                [
                    importlib.import_module(f"{root}.{m}")
                    for m in ("storage", "market_snapshot", "stochastic_vol")
                ]
            )
        except ImportError:
            pass
    # The dividend schedule (WP 33 §4.6) is read beside the expiries: a test
    # that fakes the expiries gets no dividend unless it fakes those too,
    # rather than the real database's.
    for root in ("app", "api.app"):
        try:
            monkeypatch.setattr(
                importlib.import_module(f"{root}.db"),
                "options_chain_iv_dividends",
                lambda ticker, as_of: [],
            )
        except ImportError:
            pass
    for storage, market_snapshot, stochastic_vol in trees:
        monkeypatch.setattr(
            storage, "_INSTANCE", storage.LocalJsonStorage(tmp_path / "store")
        )
        market_snapshot.clear_caches()
        stochastic_vol._cache.clear()
    # What a pricing taught path_budget about a request's cost: a slow run in
    # one test lowered another test's path count (2.2M paths fell to one GPU
    # in test_the_response_and_the_audit_say_how_many_gpus).
    for root in ("app", "api.app"):
        try:
            importlib.import_module(f"{root}.path_budget").forget()
        except ImportError:
            pass
    # Every test signs in from the same address.
    for root in ("app", "api.app"):
        try:
            importlib.import_module(f"{root}.auth").reset_rate_limits()
        except ImportError:
            pass
    yield
    for _, market_snapshot, stochastic_vol in trees:
        market_snapshot.clear_caches()
        stochastic_vol._cache.clear()


@pytest.fixture(autouse=True)
def _isolated_trial_ledger(tmp_path):
    """Each test gets its own trial ledger (issue #623) under tmp_path: none
    writes the repository's ./data, none reads another test's trials."""
    import importlib

    modules = []
    for root in ("app", "api.app"):
        try:
            modules.append(importlib.import_module(f"{root}.backtest.ledger"))
        except ImportError:
            pass
    for i, ledger in enumerate(modules):
        ledger.set_ledger_for_testing(
            ledger.TrialLedger(tmp_path / f"ledger-{i}" / "trial_ledger.sqlite3")
        )
    yield
    for ledger in modules:
        ledger.set_ledger_for_testing(None)

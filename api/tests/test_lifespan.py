"""The API's startup and shutdown run through FastAPI's lifespan (#724,
replacing the deprecated on_event hooks): every handler, in order."""

from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

from fastapi.testclient import TestClient  # noqa: E402

from api.app import main  # noqa: E402


def test_the_lifespan_runs_every_startup_then_every_shutdown_in_order(monkeypatch):
    calls: list[str] = []

    def recorder(name):
        return lambda: calls.append(name)

    starts = tuple(f.__name__ for f in main._STARTUP)
    stops = tuple(f.__name__ for f in main._SHUTDOWN)
    monkeypatch.setattr(main, "_STARTUP", tuple(recorder(n) for n in starts))
    monkeypatch.setattr(main, "_SHUTDOWN", tuple(recorder(n) for n in stops))
    with TestClient(main.app) as client:
        assert calls == list(starts)
        assert client.get("/health").status_code == 200
    assert calls == list(starts) + list(stops)
    # the account files first, then what the on_event hooks registered, in order
    assert starts == (
        "move_all",
        "_start_audit_sink",
        "_start_ledger_statements",
        "_warm_up_gpu",
        "_start_calibration_warmup",
        "_warm_chain_cache",
        "_start_kernel_warmup",
        "_start_gpu_pool_trim",
    )
    assert stops == (
        "_stop_gpu_pool_trim",
        "_stop_kernel_warmup",
        "_stop_calibration_warmup",
        "_stop_ledger_statements",
        "_flush_audit_and_telemetry",
        "_close_db_pool",
    )


def test_importing_the_app_raises_no_deprecation_warning_of_ours():
    # In a fresh interpreter: the hooks are registered at import, once.
    code = (
        "import warnings\n"
        "warnings.simplefilter('error', DeprecationWarning)\n"
        "import api.app.main\n"
    )
    root = Path(__file__).resolve().parents[2]
    run = subprocess.run(
        [sys.executable, "-c", code], cwd=root, capture_output=True, text=True
    )
    assert run.returncode == 0, run.stderr[-2000:]

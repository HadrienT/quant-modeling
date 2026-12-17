"""The API refuses to start without a real JWT secret (WP 04, #740).

conftest.py gives the test session a test-only secret; these tests check that
the guard in auth.py still fires when the variable is missing, the placeholder,
or too short. Each import runs in a fresh interpreter, with the session's
secret removed from its environment, so the guard runs on a clean import.
"""

import os
import subprocess
import sys
from pathlib import Path

import pytest

_ROOT = Path(__file__).resolve().parents[2]


def _import_auth(secret):
    env = {k: v for k, v in os.environ.items() if k != "JWT_SECRET"}
    if secret is not None:
        env["JWT_SECRET"] = secret
    return subprocess.run(
        [sys.executable, "-c", "import api.app.auth"],
        cwd=_ROOT,
        env=env,
        capture_output=True,
        text=True,
        timeout=120,
    )


@pytest.mark.parametrize(
    "secret",
    [None, "", "change-me-in-production", "fifteen-chars!!"],
    ids=["unset", "empty", "placeholder", "too-short"],
)
def test_auth_refuses_to_import_without_a_real_secret(secret):
    result = _import_auth(secret)
    assert result.returncode != 0
    assert "JWT_SECRET is unset, too short" in result.stderr


def test_auth_imports_with_a_real_secret():
    result = _import_auth("sixteen-chars-ok")
    assert result.returncode == 0, result.stderr


def test_the_session_secret_is_the_test_only_one_unless_exported():
    # conftest.py's default is recognisably a test secret; CI exports its own.
    assert len(os.environ["JWT_SECRET"]) >= 16
    assert os.environ["JWT_SECRET"] != "change-me-in-production"

"""scripts/backup_volume.py and backup_data.sh: an archive made beside a live
ledger holds one consistent state, and a failed run costs no good archive
(issue #859)."""

from __future__ import annotations

import importlib.util
import io
import os
import sqlite3
import subprocess
import sys
import tarfile
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]


@pytest.fixture(scope="module")
def backup():
    spec = importlib.util.spec_from_file_location(
        "backup_volume", ROOT / "scripts" / "backup_volume.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


@pytest.fixture
def volume(tmp_path):
    """A data volume whose ledger has rows in its WAL only."""
    root = tmp_path / "data"
    (root / "users").mkdir(parents=True)
    (root / "users" / "ada.json").write_text('{"hash": "x"}')
    (root / "users" / "ada.tmp").write_text("half a wri")
    (root / "kernels").mkdir()
    (root / "kernels" / "k.qmk").write_text("cache")
    (root / "backtest").mkdir()
    (root / "backtest" / "trial_ledger.stated.json").write_text("{}")
    live = sqlite3.connect(root / "backtest" / "trial_ledger.sqlite3")
    live.execute("PRAGMA journal_mode = WAL")
    live.execute("PRAGMA wal_autocheckpoint = 0")
    live.execute("CREATE TABLE trials (id INTEGER PRIMARY KEY, body TEXT)")
    live.executemany("INSERT INTO trials (body) VALUES (?)", [("r" * 500,)] * 200)
    live.commit()
    yield root
    live.close()


def _archive(backup, root) -> tarfile.TarFile:
    out = io.BytesIO()
    backup.write_archive(root, out)
    out.seek(0)
    return tarfile.open(fileobj=out)


def test_the_rows_still_in_the_wal_are_in_the_archive(backup, volume, tmp_path):
    with _archive(backup, volume) as tar:
        tar.extractall(tmp_path / "restored", filter="data")
    restored = tmp_path / "restored" / "backtest" / "trial_ledger.sqlite3"
    copy = sqlite3.connect(restored)
    assert copy.execute("SELECT COUNT(*) FROM trials").fetchone() == (200,)
    copy.close()


def test_what_goes_in_and_what_stays_out(backup, volume):
    with _archive(backup, volume) as tar:
        files = [m.name for m in tar.getmembers() if m.isfile()]
    assert sorted(files) == [
        "./backtest/trial_ledger.sqlite3",
        "./backtest/trial_ledger.stated.json",
        "./users/ada.json",
    ]
    # A cursor ahead of the ledger would name a row the ledger does not hold.
    assert files[-1] == "./backtest/trial_ledger.sqlite3"


def test_owners_and_modes_are_kept(backup, volume):
    ledger = volume / "backtest" / "trial_ledger.sqlite3"
    ledger.chmod(0o640)
    with _archive(backup, volume) as tar:
        member = tar.getmember("./backtest/trial_ledger.sqlite3")
    assert (member.uid, member.gid) == (ledger.stat().st_uid, ledger.stat().st_gid)
    assert member.mode == 0o640


def test_a_damaged_database_is_an_error(backup, tmp_path):
    root = tmp_path / "data"
    root.mkdir()
    (root / "l.sqlite3").write_bytes(b"not a database" * 100)
    with pytest.raises(sqlite3.DatabaseError):
        backup.write_archive(root, io.BytesIO())


# ── backup_data.sh, with a docker that runs the script here ──────────────────

DOCKER = """#!/usr/bin/env bash
case "$1" in
  volume) exit 0 ;;
  inspect) echo image ;;
  run) exec "$TEST_PYTHON" "$TEST_SCRIPT" "$TEST_VOLUME" ;;
esac
"""


@pytest.fixture
def run(tmp_path, volume):
    shim = tmp_path / "bin" / "docker"
    shim.parent.mkdir()
    shim.write_text(DOCKER)
    shim.chmod(0o755)

    def _run(source: Path = volume):
        env = dict(
            os.environ,
            PATH=f"{shim.parent}:{os.environ['PATH']}",
            TEST_PYTHON=sys.executable,
            TEST_SCRIPT=str(ROOT / "scripts" / "backup_volume.py"),
            TEST_VOLUME=str(source),
        )
        return subprocess.run(
            ["bash", str(ROOT / "scripts" / "backup_data.sh"), str(tmp_path / "out")],
            env=env,
            capture_output=True,
            text=True,
        )

    return _run


def test_only_the_owner_reads_the_archive(run, tmp_path):
    done = run()
    assert done.returncode == 0, done.stderr
    (archive,) = (tmp_path / "out").iterdir()
    assert archive.stat().st_mode & 0o077 == 0
    assert (tmp_path / "out").stat().st_mode & 0o077 == 0


def test_archives_older_than_the_privacy_page_says_are_removed(run, tmp_path):
    out = tmp_path / "out"
    out.mkdir()
    for days in (13, 14):
        old = out / f"qm_data-{days}.tgz"
        old.touch()
        then = time.time() - days * 86400 + 300  # the timer's random delay
        os.utime(old, (then, then))
    assert run().returncode == 0
    names = {p.name for p in out.iterdir()}
    assert "qm_data-13.tgz" in names and "qm_data-14.tgz" not in names


def test_a_failed_run_replaces_and_removes_nothing(run, tmp_path):
    assert run().returncode == 0
    (archive,) = (tmp_path / "out").iterdir()
    good = archive.read_bytes()
    empty = tmp_path / "empty"
    empty.mkdir()
    assert run(empty).returncode != 0
    assert [p.name for p in (tmp_path / "out").iterdir()] == [archive.name]
    assert archive.read_bytes() == good

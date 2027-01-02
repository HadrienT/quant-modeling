"""scripts/backup_volume.py and backup_data.sh: an archive made beside a live
ledger holds one consistent state, and a failed run costs no good archive
(issue #859)."""

from __future__ import annotations

import importlib.util
import io
import os
import shutil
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
    (root / "desk").mkdir()
    (root / "desk" / "report.json").write_text("{}")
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


def test_a_store_replaced_while_it_is_read_stays_whole(backup, volume, monkeypatch):
    """The application replaces a store between the reading of its size and that
    of its content: the archive holds one version, not the new one cut."""
    store = volume / "users" / "ada.json"
    sized = tarfile.TarFile.gettarinfo

    def replaced_after(self, name=None, arcname=None, fileobj=None):
        member = sized(self, name, arcname, fileobj)
        if member.name.endswith("ada.json"):
            new = store.with_suffix(".new")
            new.write_text('{"hash": "a longer one"}')
            new.replace(store)
        return member

    monkeypatch.setattr(tarfile.TarFile, "gettarinfo", replaced_after)
    with _archive(backup, volume) as tar:
        assert tar.extractfile("./users/ada.json").read() == b'{"hash": "x"}'


@pytest.mark.parametrize("when", ["listed", "read"])
def test_an_account_deleted_meanwhile_is_no_error(backup, volume, monkeypatch, when):
    gone = volume / "portfolios" / "bob"
    gone.mkdir(parents=True)
    (gone / "p.json").write_text("{}")
    walk = os.walk

    def deleting(root, onerror=None):
        for step in walk(root, onerror=onerror):
            before = Path(step[0]) == (gone.parent if when == "listed" else gone)
            if before and gone.exists():
                shutil.rmtree(gone)
            yield step

    monkeypatch.setattr(backup.os, "walk", deleting)
    with _archive(backup, volume) as tar:
        names = tar.getnames()
    assert not gone.exists() and "./portfolios/bob/p.json" not in names
    assert "./backtest/trial_ledger.sqlite3" in names


def test_a_volume_that_is_not_there_is_an_error(backup, tmp_path):
    with pytest.raises(FileNotFoundError):
        backup.write_archive(tmp_path / "none", io.BytesIO())


def test_a_directory_that_cannot_be_listed_is_an_error(backup, volume, monkeypatch):
    scandir = os.scandir

    def refused(path):
        if Path(path).name == "users":
            raise PermissionError(13, "refused", str(path))
        return scandir(path)

    monkeypatch.setattr(os, "scandir", refused)
    with pytest.raises(PermissionError):
        backup.write_archive(volume, io.BytesIO())


def test_a_database_that_opens_but_does_not_verify_is_an_error(backup, tmp_path):
    """An index that disagrees with its table: only integrity_check sees it."""
    root = tmp_path / "data"
    root.mkdir()
    path = root / "l.sqlite3"
    db = sqlite3.connect(path)
    db.execute("CREATE TABLE t (a)")
    db.execute("CREATE INDEX i ON t (a)")
    db.execute("INSERT INTO t VALUES ('needle')")
    db.commit()
    db.close()
    raw = path.read_bytes()
    assert raw.count(b"needle") == 2  # the row, then its entry in the index
    last = raw.rindex(b"needle")
    path.write_bytes(raw[:last] + b"poodle" + raw[last + 6 :])
    with pytest.raises(RuntimeError, match="is damaged"):
        backup.write_archive(root, io.BytesIO())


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
  run)
    printf '%s\n' "$@" >"$TEST_ARGUMENTS"
    if [ -n "$TEST_GARBAGE" ]; then echo "not an archive"; exit 0; fi
    exec "$TEST_PYTHON" "$TEST_SCRIPT" "$TEST_VOLUME" ;;
esac
"""


@pytest.fixture
def run(tmp_path, volume):
    shim = tmp_path / "bin" / "docker"
    shim.parent.mkdir()
    shim.write_text(DOCKER)
    shim.chmod(0o755)

    def _run(source: Path = volume, garbage: str = ""):
        env = dict(
            os.environ,
            PATH=f"{shim.parent}:{os.environ['PATH']}",
            TEST_PYTHON=sys.executable,
            TEST_SCRIPT=str(ROOT / "scripts" / "backup_volume.py"),
            TEST_VOLUME=str(source),
            TEST_ARGUMENTS=str(tmp_path / "arguments"),
            TEST_GARBAGE=garbage,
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


@pytest.mark.parametrize("fault", ["empty volume", "unreadable archive"])
def test_a_failed_run_replaces_and_removes_nothing(run, tmp_path, fault):
    assert run().returncode == 0
    (archive,) = (tmp_path / "out").iterdir()
    good = archive.read_bytes()
    old = tmp_path / "out" / "qm_data-old.tgz"
    old.touch()
    os.utime(old, (0, 0))
    if fault == "empty volume":
        empty = tmp_path / "empty"
        empty.mkdir()
        assert run(empty).returncode != 0
    else:
        assert run(garbage="1").returncode != 0
    assert {p.name for p in (tmp_path / "out").iterdir()} == {archive.name, old.name}
    assert archive.read_bytes() == good


def test_what_a_killed_run_left_is_removed(run, tmp_path):
    out = tmp_path / "out"
    out.mkdir()
    left = out / "qm_data-2026-01-01.tgz.partial"
    left.touch()
    os.utime(left, (0, 0))
    assert run().returncode == 0
    assert not left.exists()


def test_the_volume_is_mounted_writable_and_the_container_has_no_network(run, tmp_path):
    """Read-only, SQLite cannot open a database in WAL mode."""
    assert run().returncode == 0
    arguments = (tmp_path / "arguments").read_text().splitlines()
    assert "quant-modeling-prod_qm_data:/data" in arguments
    assert arguments[arguments.index("--network") + 1] == "none"


def test_the_container_reads_the_disk_after_everything_else(run, tmp_path):
    assert run().returncode == 0
    arguments = (tmp_path / "arguments").read_text().splitlines()
    assert arguments[arguments.index("--entrypoint") + 1] == "ionice"
    assert arguments[arguments.index("image") + 1 :][:2] == ["-c", "3"]

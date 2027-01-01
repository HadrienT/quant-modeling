"""The option history's mount: the site starts without data-ingest's files, and
a setting Docker or the API would refuse stops deploy.sh and restore_data.sh
before they touch it. `docker compose config` is the real one; it needs no daemon."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

FAKE_DOCKER = """#!/usr/bin/env bash
echo "$*" >> "$CALLS"
case "$*" in *" config "*) exec "$REAL_DOCKER" "$@" ;; esac
"""


def has_compose() -> bool:
    docker = shutil.which("docker")
    return (
        bool(docker)
        and not subprocess.run(
            [docker, "compose", "version"], capture_output=True
        ).returncode
    )


pytestmark = pytest.mark.skipif(not has_compose(), reason="needs docker compose")


@pytest.fixture
def site(tmp_path):
    """A production checkout beside data-ingest's files, and a docker that only
    notes what it is asked."""
    prod = tmp_path / "prod"
    (prod / "scripts").mkdir(parents=True)
    for name in ("check_option_files.sh", "deploy.sh", "restore_data.sh"):
        shutil.copy(ROOT / "scripts" / name, prod / "scripts")
    shutil.copy(ROOT / "docker-compose.prod.yml", prod)
    for folder in ("deploy/no-option-files", "deploy/no-paper-portfolios"):
        shutil.copytree(ROOT / folder, prod / folder)
    (tmp_path / "data-ingest/my files/chain_history").mkdir(parents=True)
    (tmp_path / "bin").mkdir()
    (tmp_path / "bin/docker").write_text(FAKE_DOCKER)
    (tmp_path / "bin/docker").chmod(0o755)
    subprocess.run(["git", "init", "-q", prod], check=True)
    return prod


def run(site, settings, *command):
    (site / ".env").write_text(
        f"COMMIT_SHA=dev\nJWT_SECRET=x\nPGPASSWORD=x\n{settings}\n"
    )
    calls = site.parent / "calls"
    calls.write_text("")
    env = {k: v for k, v in os.environ.items() if not k.startswith("QM_OPTION")}
    env |= {
        "HOME": str(site.parent),
        "CALLS": str(calls),
        "REAL_DOCKER": shutil.which("docker"),
        "PATH": f"{site.parent}/bin:{env['PATH']}",
        "DEPLOY_NO_PULL": "1",
    }
    done = subprocess.run(
        [site / "scripts" / command[0], *command[1:]],
        env=env,
        input="no\n",
        capture_output=True,
        text=True,
    )
    return done, calls.read_text()


FOLDER = "../data-ingest/my files"


@pytest.mark.parametrize(
    "settings",
    [
        "",
        "QM_OPTION_HISTORY=\nQM_OPTION_FILES_DIR=",
        "QM_OPTION_HISTORY=' Postgres '",
        f"QM_OPTION_HISTORY=files\nQM_OPTION_FILES_DIR={FOLDER}",
        f"QM_OPTION_HISTORY='Files' # since today\nQM_OPTION_FILES_DIR=\"{FOLDER}\" # its PARQUET_DIR",
        "QM_OPTION_HISTORY=files\nQM_OPTION_FILES_DIR='~/data-ingest/my files'",
        f"QM_OPTION_FILES_DIR={FOLDER}",
    ],
)
def test_what_can_start_is_accepted(site, settings):
    done, _ = run(site, settings, "check_option_files.sh")
    assert done.returncode == 0, done.stderr


@pytest.mark.parametrize(
    "settings, why",
    [
        ("QM_OPTION_FILES_DIR=../nowhere", "not a folder"),
        ("QM_OPTION_HISTORY=files\nQM_OPTION_FILES_DIR=../nowhere", "not a folder"),
        ("QM_PAPER_DIR=../nowhere", "correct QM_PAPER_DIR"),
        ("QM_OPTION_HISTORY=files", "holds no chain_history"),
        ('QM_OPTION_HISTORY="Files" # x', "holds no chain_history"),
        ("QM_OPTION_HISTORY=parquet", "postgres or files"),
    ],
)
def test_what_cannot_is_refused_before_the_site_is_touched(site, settings, why):
    archive = site.parent / "backup.tgz"
    archive.touch()
    for command in (
        ("check_option_files.sh",),
        ("deploy.sh",),
        ("restore_data.sh", str(archive)),
    ):
        done, calls = run(site, settings, *command)
        assert done.returncode == 1 and why in done.stderr, command
        for touch in ("build", "stop", " up ", "run "):
            assert touch not in calls, command


@pytest.mark.parametrize("what", ["folder", "file"])
def test_files_the_container_could_not_read_are_refused(site, what):
    folder = site.parent / "data-ingest/my files"
    held = folder / "chain_history/optionsdx/2021-07.parquet"
    held.parent.mkdir()
    held.touch(mode=0o644)
    # A file data-ingest is writing: the API never reads it.
    (held.parent / "2021-08.partial").touch(mode=0o600)
    settings = f"QM_OPTION_HISTORY=files\nQM_OPTION_FILES_DIR={FOLDER}"
    assert run(site, settings, "check_option_files.sh")[0].returncode == 0
    (folder if what == "folder" else held).chmod(0o700 if what == "folder" else 0o600)
    done, _ = run(site, settings, "check_option_files.sh")
    assert done.returncode == 1 and "cannot be read by the container" in done.stderr


def test_the_default_folder_comes_with_the_checkout():
    """With no setting and no script, a bare `docker compose up` has its mount."""
    tracked = subprocess.run(
        ["git", "ls-files", "deploy/no-option-files"],
        cwd=ROOT,
        capture_output=True,
        text=True,
    ).stdout
    assert tracked.split() == ["deploy/no-option-files/.gitkeep"]
    for name in ("docker-compose.yml", "docker-compose.prod.yml"):
        assert (
            "${QM_OPTION_FILES_DIR:-./deploy/no-option-files}"
            in (ROOT / name).read_text()
        ), name

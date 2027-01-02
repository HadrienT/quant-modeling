"""The key Airflow starts the exotic desk's report with opens one command and nothing
else, and a second installation replaces it."""

import json
import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
OTHER = 'command="/other" ssh-ed25519 AAAA atlas'


@pytest.fixture
def install(tmp_path):
    def run(folder: str, **fakes: str) -> subprocess.CompletedProcess:
        scripts = tmp_path / folder / "scripts"
        scripts.mkdir(parents=True, exist_ok=True)
        shutil.copy(ROOT / "scripts" / "install_desk_access.sh", scripts)
        tools = tmp_path / "bin"
        tools.mkdir(exist_ok=True)
        docker = tools / "docker"
        docker.write_text(
            f'#!/bin/bash\nprintf "%s\\0" "$@" > {tmp_path}/docker.args\n'
        )
        docker.chmod(0o755)
        for name, body in fakes.items():
            (tools / name).write_text(f"#!/bin/bash\n{body}\n")
            (tools / name).chmod(0o755)
        host_key = tmp_path / "host.pub"
        host_key.write_text("ssh-ed25519 HOSTKEY root@host\n")
        return subprocess.run(
            ["bash", str(scripts / "install_desk_access.sh")],
            env={
                **os.environ,
                "HOME": str(tmp_path),
                "USER": "someone",
                "PATH": f"{tools}:{os.environ['PATH']}",
                "QM_DESK_HOST_KEY": str(host_key),
            },
            capture_output=True,
            text=True,
        )

    (tmp_path / ".ssh").mkdir()
    (tmp_path / ".ssh" / "authorized_keys").write_text(OTHER + "\n")
    return run


@pytest.mark.skipif(shutil.which("ssh-keygen") is None, reason="needs ssh-keygen")
def test_the_key_runs_the_report_and_nothing_else(install, tmp_path):
    for _ in range(2):
        done = install("quant-modeling-prod")
        assert done.returncode == 0, done.stderr
    lines = (tmp_path / ".ssh" / "authorized_keys").read_text().splitlines()
    assert len(lines) == 2 and lines[0] == OTHER
    keys = tmp_path / ".ssh" / "authorized_keys"
    assert keys.stat().st_mode & 0o777 == 0o600
    script = tmp_path / "quant-modeling-prod" / "scripts" / "desk_report.sh"
    assert lines[1].startswith(
        f'restrict,from="172.16.0.0/12",command="/bin/bash {script}" ssh-ed25519 '
    )
    args = (tmp_path / "docker.args").read_text().split("\0")
    assert args[args.index("--conn-login") + 1] == "someone"
    extra = json.loads(args[args.index("--conn-extra") + 1])
    assert extra["private_key"].startswith("-----BEGIN OPENSSH PRIVATE KEY-----")
    assert extra["known_hosts"] == "172.17.0.1 ssh-ed25519 HOSTKEY"


@pytest.mark.skipif(shutil.which("ssh-keygen") is None, reason="needs ssh-keygen")
@pytest.mark.parametrize("tool", ["grep", "cp", "mv"])
def test_a_failure_leaves_the_other_keys(install, tmp_path, tool):
    done = install("quant-modeling-prod", **{tool: "exit 2"})
    assert done.returncode != 0
    assert (tmp_path / ".ssh" / "authorized_keys").read_text() == OTHER + "\n"
    left = {p.name for p in (tmp_path / ".ssh").iterdir()}
    assert left <= {"authorized_keys", "authorized_keys.bak"}
    assert not (tmp_path / "docker.args").exists()


def test_it_refuses_a_checkout_that_is_not_the_site(install, tmp_path):
    done = install("quant-modeling")
    assert done.returncode == 1 and "quant-modeling-prod" in done.stderr
    assert (tmp_path / ".ssh" / "authorized_keys").read_text() == OTHER + "\n"
    assert not (tmp_path / "docker.args").exists()

"""The production container stops cleanly (#865): on SIGTERM web/entrypoint.sh
stops nginx and uvicorn and waits for the API's shutdown hooks.

The real script and the real uvicorn, on a small ASGI app that records its
shutdown; nginx is a stub, and the script's fixed paths and port are moved to
a temporary directory and a free port."""

from __future__ import annotations

import os
import shutil
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]

pytestmark = pytest.mark.skipif(
    shutil.which("bash") is None or shutil.which("curl") is None,
    reason="needs bash and curl",
)

APP = """
import asyncio, pathlib

async def app(scope, receive, send):
    if scope["type"] == "lifespan":
        await receive()
        await send({"type": "lifespan.startup.complete"})
        await receive()
        await asyncio.sleep(0.5)  # hooks that take a moment, as a flush does
        pathlib.Path("api.stopped").touch()
        await send({"type": "lifespan.shutdown.complete"})
        return
    if scope["path"] == "/slow":
        pathlib.Path("slow.started").touch()
        await asyncio.sleep(1.5)
    await send({"type": "http.response.start", "status": 200, "headers": []})
    await send({"type": "http.response.body", "body": b"ok"})
"""

# Python, not bash: a script's background commands start with SIGQUIT ignored,
# which bash cannot trap again; nginx, like Python, installs its own handler.
NGINX = f"""#!{sys.executable}
import os, pathlib, signal, sys

def stop(signum, _frame):
    pathlib.Path("nginx.stopped").write_text(signal.Signals(signum).name)
    sys.exit(0)

signal.signal(signal.SIGQUIT, stop)
signal.signal(signal.SIGTERM, stop)
pid = pathlib.Path("nginx.pid.tmp")
pid.write_text(str(os.getpid()))
pid.rename("nginx.pid")
while True:
    signal.pause()
"""


def _executable(path: Path, text: str) -> None:
    path.write_text(text)
    path.chmod(0o755)


def _wait_for(path: Path, timeout: float = 20.0) -> None:
    deadline = time.monotonic() + timeout
    while not path.exists():
        assert time.monotonic() < deadline, f"{path.name} never appeared"
        time.sleep(0.05)


@pytest.fixture
def container(tmp_path):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]

    script = (ROOT / "web" / "entrypoint.sh").read_text()
    for old, new in (
        ("/etc/nginx", f"{tmp_path}/nginx"),
        ("/usr/share/nginx/html", f"{tmp_path}/html"),
        ("8000", str(port)),
    ):
        assert old in script
        script = script.replace(old, new)
    _executable(tmp_path / "entrypoint.sh", script)

    (tmp_path / "html").mkdir()
    (tmp_path / "nginx" / "conf.d").mkdir(parents=True)
    (tmp_path / "nginx" / "templates").mkdir()
    (tmp_path / "nginx" / "templates" / "default.conf.template").touch()
    (tmp_path / "api" / "app").mkdir(parents=True)
    (tmp_path / "api" / "app" / "main.py").write_text(APP)

    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    _executable(bin_dir / "nginx", NGINX)
    _executable(bin_dir / "envsubst", "#!/bin/bash\ncat\n")
    _executable(
        bin_dir / "uvicorn", f'#!/bin/bash\nexec "{sys.executable}" -m uvicorn "$@"\n'
    )

    env = {
        **os.environ,
        "PATH": f"{bin_dir}{os.pathsep}{os.environ['PATH']}",
        "PYTHONPATH": str(tmp_path),
        "NO_PROXY": "127.0.0.1",
    }
    with (tmp_path / "log").open("w") as log:
        process = subprocess.Popen(
            ["bash", "entrypoint.sh"],
            cwd=tmp_path,
            env=env,
            stdout=log,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
    try:
        _wait_for(tmp_path / "nginx.pid")
        yield process, tmp_path, port
    finally:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


def test_sigterm_runs_the_shutdown_hooks_of_the_api(container):
    process, where, _ = container
    process.send_signal(signal.SIGTERM)
    assert process.wait(timeout=8) == 0
    assert (where / "api.stopped").exists(), (where / "log").read_text()
    # the graceful signal: the requests in progress go on
    assert (where / "nginx.stopped").read_text() == "SIGQUIT"
    assert "Application shutdown complete" in (where / "log").read_text()


def test_a_request_in_progress_is_answered_before_the_stop(container):
    process, where, port = container
    slow = subprocess.Popen(
        ["curl", "-s", "--noproxy", "*", f"http://127.0.0.1:{port}/slow"],
        stdout=subprocess.PIPE,
    )
    _wait_for(where / "slow.started")
    process.send_signal(signal.SIGTERM)
    assert slow.communicate(timeout=8)[0] == b"ok"
    assert process.wait(timeout=8) == 0
    assert (where / "api.stopped").exists()


def test_an_nginx_that_dies_stops_the_api_cleanly_and_the_container_fails(container):
    process, where, _ = container
    os.kill(int((where / "nginx.pid").read_text()), signal.SIGKILL)
    assert process.wait(timeout=8) == 128 + signal.SIGKILL
    assert (where / "api.stopped").exists(), (where / "log").read_text()

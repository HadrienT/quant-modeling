"""scripts/deploy.sh: the public address after the swap (issue #1062). Nothing is
deployed: a fake docker keeps which tunnel runs, and a fake curl answers for the
public address what the test gives to that tunnel."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

SCRIPTS = Path(__file__).resolve().parents[1]
ROOT = SCRIPTS.parent

# The main file's `up` starts the tunnel named in $NEXT; another file's `up`, the
# one before.
FAKE_DOCKER = """#!/usr/bin/env bash
echo "$*" >> "$STATE/calls"
case "$*" in
  *" config "*)
    echo '{"services": {"app": {"environment": {}, "volumes":
      [{"source": "/tmp", "target": "/data/option-files"}]}}}' ;;
  *"{{.Id}}"*) cat "$STATE/tunnel" ;;
  *"-f docker-compose.prod.yml"*" up "*) echo "$NEXT" > "$STATE/tunnel"; touch "$STATE/swapped" ;;
  *" up "*)
    f="$(sed -E 's/.* -f ([^ ]+).*/\\1/' <<<"$*")"
    cp "$f" "$STATE/restored"; echo restored > "$STATE/tunnel" ;;
esac
"""
FAKE_CURL = """#!/usr/bin/env bash
case "$*" in
  *127.0.0.1*) echo '{"status":"ok"}'; exit 0 ;;
  *https://site.test/health*) echo >> "$STATE/asked" ;;
  *) exit 99 ;;
esac
tunnel="$(cat "$STATE/tunnel")"
[[ -e "$STATE/swapped" ]] || tunnel=before
code="$(sed -n "s/^$tunnel=//p" "$STATE/codes")"
[[ -e "$STATE/swapped" && -e "$STATE/later" ]] && code="$(cat "$STATE/later")"
printf '%s' "$code"
[[ "$code" != 000 ]]
"""


@pytest.fixture
def prod(tmp_path):
    prod = tmp_path / "prod"
    (prod / "scripts").mkdir(parents=True)
    for name in ("deploy.sh", "check_option_files.sh"):
        shutil.copy(SCRIPTS / name, prod / "scripts")
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    for name, text in (
        ("docker", FAKE_DOCKER),
        ("curl", FAKE_CURL),
        ("sleep", "#!/bin/sh\n"),
    ):
        (bin_dir / name).write_text(text)
        (bin_dir / name).chmod(0o755)
    git(prod, "init", "-q")
    shutil.copytree(ROOT / "deploy/no-option-files", prod / "deploy/no-option-files")
    (prod / ".gitignore").write_text(".env\n")
    for which in ("first", "second"):
        (prod / "docker-compose.prod.yml").write_text(f"# the {which} commit's\n")
        git(prod, "add", ".")
        git(prod, "commit", "-qm", which)
    return prod


def git(where, *args):
    who = ["-c", "user.name=t", "-c", "user.email=t@example.com"]
    done = subprocess.run(
        ["git", *who, *args], cwd=where, capture_output=True, text=True
    )
    assert done.returncode == 0, done.stderr
    return done.stdout.strip()


def deploy(prod, codes, recreated=True, token="x", previous="HEAD~1"):
    """(exit code, the line left for auto-deploy.sh, docker's calls, the output)"""
    state = prod.parent
    previous = git(prod, "rev-parse", "--short", previous)
    (prod / ".env").write_text(
        f"COMMIT_SHA={previous}\nCLOUDFLARE_TUNNEL_TOKEN={token}\n"
        "QM_PUBLIC_URL=https://site.test\nQM_WEB_PORT=8091\nJWT_SECRET=x\nPGPASSWORD=x\n"
    )
    (state / "tunnel").write_text("before\n")
    (state / "codes").write_text("".join(f"{k}={v}\n" for k, v in codes.items()))
    done = subprocess.run(
        ["bash", "scripts/deploy.sh"],
        cwd=prod,
        env={
            **{k: v for k, v in os.environ.items() if not k.startswith("QM_")},
            "PATH": f"{state}/bin:{os.environ['PATH']}",
            "STATE": str(state),
            "NEXT": "after" if recreated else "before",
            "DEPLOY_NO_PULL": "1",
            "DEPLOY_NOTE": str(state / "note"),
            "QM_PREWARM": "0",
        },
        capture_output=True,
        text=True,
        timeout=60,
    )
    note = state / "note"
    return (
        done.returncode,
        note.read_text().strip() if note.exists() else "",
        (state / "calls").read_text(),
        done.stdout + done.stderr,
    )


def restored(prod):
    file = prod.parent / "restored"
    return file.read_text() if file.exists() else None


def test_a_public_site_that_answers_is_a_success(prod):
    code, note, calls, out = deploy(prod, {"before": 200, "after": 200})
    assert code == 0 and note == "public address ok", out
    assert restored(prod) is None and "✓ deployed" in out


def test_a_tunnel_that_does_not_connect_fails_and_the_one_before_is_back(prod):
    code, note, calls, out = deploy(
        prod, {"before": 200, "after": 530, "restored": 200}
    )
    assert code == 1 and "the previous one is back" in note, out
    assert restored(prod) == "# the first commit's\n"
    assert "image prune" not in calls and "✓ deployed" not in out
    [up] = [c for c in calls.splitlines() if " up " in c and "-f docker-" not in c]
    assert up.endswith("--no-deps --force-recreate cloudflared")
    assert f"--project-directory {prod}" in up


def test_when_no_tunnel_connects_the_new_site_stays(prod):
    code, note, _, out = deploy(prod, {"before": 200, "after": 530, "restored": 530})
    assert code == 0 and "Cloudflare or the network" in note, out


@pytest.mark.parametrize("down, fails", [("530", 0), ("502", 1)])
def test_a_tunnel_left_alone_is_not_replaced(prod, down, fails):
    (prod.parent / "later").write_text(down)
    code, note, _, out = deploy(prod, {"before": 200}, recreated=False)
    assert code == fails and f"HTTP {down}" in note, out
    assert restored(prod) is None


@pytest.mark.parametrize("down", ["000", "530", "502"])
def test_what_was_down_before_does_not_fail_a_deployment(prod, down):
    """At boot, for one: the unit runs this script before the network is up."""
    codes = {"before": down, "after": down, "restored": down}
    code, note, _, out = deploy(prod, codes)
    assert code == 0 and "as before this deployment" in note, out
    assert restored(prod) is None
    # three tries before the swap, five after: nothing depends on the answer
    assert len((prod.parent / "asked").read_text().splitlines()) == 8


@pytest.mark.parametrize("down", ["000", "403"])
def test_a_network_that_fails_meanwhile_does_not_fail_a_deployment(prod, down):
    code, note, _, out = deploy(prod, {"before": 200, "after": down})
    assert code == 0 and "no answer from the site" in note, out
    assert restored(prod) is None


def test_a_tunnel_that_cannot_reach_the_site_fails_the_deployment(prod):
    code, note, _, out = deploy(prod, {"before": 200, "after": 502, "restored": 502})
    assert code == 1 and "does not reach the site (HTTP 502)" in note, out


def test_a_tunnel_with_no_commit_before_to_go_back_to_fails(prod):
    """The same commit again, with another token in .env."""
    code, note, _, out = deploy(prod, {"before": 200, "after": 530}, previous="HEAD")
    assert code == 1 and "since the tunnel was recreated" in note, out


def test_without_a_tunnel_the_public_address_is_not_asked(prod):
    code, note, _, out = deploy(prod, {}, token="")
    assert code == 0 and note == "", out

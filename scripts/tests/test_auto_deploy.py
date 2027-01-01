"""scripts/auto-deploy.sh: what it deploys, and what it waits for. A temporary
repository stands for GitHub's, and a fake `gh` answers with the checks a test
gives to each commit. Nothing is deployed: the deploy command writes a file."""

import json
import os
import shutil
import subprocess
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "auto-deploy.sh"

FAKE_GH = """#!/usr/bin/env python3
import json, os, subprocess, sys
url = next(a for a in sys.argv[2:] if a.startswith("repos/"))
if "/actions/runs?" in url:
    runs = json.load(open(os.environ["FAKE_CHECKS"])).get("runs", {})
    if runs == "unreachable":
        sys.exit(1)
    found = runs.get(url.split("head_sha=")[1].split("&")[0], [])
    asked = "event=push" in url
    body = {"workflow_runs": [{"status": s} for e, s in found if e == "push" or not asked]}
    jq = ["jq", "-r", sys.argv[sys.argv.index("--jq") + 1]]
    sys.exit(subprocess.run(jq, input=json.dumps(body), text=True).returncode)
if "/check-runs" not in url:
    sys.exit(0)
checks = json.load(open(os.environ["FAKE_CHECKS"])).get(url.split("/commits/")[1].split("/")[0])
if checks == "unreachable":
    sys.exit(1)
for name, runs in (checks or {}).items():
    for status, conclusion in runs if isinstance(runs[0], list) else [runs]:
        print(status, conclusion, name)
"""

OK = ("completed", "success")
RUNNING = ("in_progress", "null")
FAILED = ("completed", "failure")
SKIPPED = ("completed", "skipped")
GREEN = {"build-test": OK, "pytest": OK, "publish-image": SKIPPED}
BUSY = {"build-test": RUNNING, "pytest": RUNNING}
WAITING = [("push", "pending")]

pytestmark = pytest.mark.skipif(
    not all(shutil.which(tool) for tool in ("git", "flock", "jq")),
    reason="needs git, flock and jq",
)


class Server:
    """The production checkout, its origin, and the CI results of each commit."""

    def __init__(self, root: Path):
        self.root, self.work, self.prod = root, root / "work", root / "prod"
        self.checks = {}
        bin_dir = root / "bin"
        bin_dir.mkdir()
        (bin_dir / "gh").write_text(FAKE_GH)
        (bin_dir / "gh").chmod(0o755)
        self.env = {
            **os.environ,
            "PATH": f"{bin_dir}:{os.environ['PATH']}",
            "FAKE_CHECKS": str(root / "checks.json"),
            "AUTODEPLOY_CMD": str(root / "deploy"),
            "GIT_CONFIG_GLOBAL": os.devnull,
            "GIT_CONFIG_NOSYSTEM": "1",
            **{
                f"GIT_{who}_{what}": value
                for who in ("AUTHOR", "COMMITTER")
                for what, value in (("NAME", "t"), ("EMAIL", "t@example.com"))
            },
        }
        self.env.pop("AUTODEPLOY_IGNORE", None)
        (root / "deploy").write_text(f"#!/bin/sh\ngit rev-parse HEAD > {root}/live\n")
        (root / "deploy").chmod(0o755)
        self.run(root, "init", "-q", "-b", "main", str(self.work))
        (self.work / "scripts").mkdir()
        shutil.copy(SCRIPT, self.work / "scripts" / "auto-deploy.sh")
        self.commit("start")
        self.run(root, "clone", "-q", str(self.work), str(self.prod))

    def run(self, where: Path, *args: str) -> str:
        done = subprocess.run(
            ["git", *args], cwd=where, env=self.env, capture_output=True, text=True
        )
        assert done.returncode == 0, done.stderr
        return done.stdout.strip()

    def git(self, *args: str) -> str:
        return self.run(self.work, *args)

    def commit(self, name: str) -> str:
        (self.work / name).write_text(name)
        self.git("add", ".")
        self.git("commit", "-qm", name)
        return self.git("rev-parse", "HEAD")

    def pull_request(self) -> str:
        self.git("checkout", "-qb", "pr")
        head = self.commit("change")
        self.git("checkout", "-q", "main")
        return head

    def merge(self) -> str:
        self.git("merge", "-q", "--no-ff", "-m", "merge", "pr")
        return self.git("rev-parse", "HEAD")

    def tick(self, **env: str) -> str:
        """Runs the script once; the commit it deployed, or ''."""
        (self.root / "checks.json").write_text(json.dumps(self.checks))
        done = subprocess.run(
            ["bash", "scripts/auto-deploy.sh"],
            cwd=self.prod,
            env={**self.env, **env},
            capture_output=True,
            text=True,
        )
        assert done.returncode == 0, done.stdout + done.stderr
        live = self.root / "live"
        return live.read_text().strip() if live.exists() else ""


@pytest.fixture
def server(tmp_path):
    return Server(tmp_path)


def test_a_merge_its_pull_request_already_tested_does_not_wait(server):
    head = server.pull_request()
    merged = server.merge()
    server.checks = {head: GREEN, merged: BUSY}
    assert server.tick() == merged


def test_a_merge_with_other_content_waits_for_its_own_ci(server):
    head = server.pull_request()
    server.commit("main moved")
    merged = server.merge()
    server.checks = {head: GREEN, merged: BUSY}
    assert server.tick() == ""
    server.checks[merged] = GREEN
    assert server.tick() == merged


def test_a_merge_edited_by_hand_waits_for_its_own_ci(server):
    head = server.pull_request()
    server.git("merge", "-q", "--no-ff", "--no-commit", "pr")
    merged = server.commit("added while merging")
    assert len(server.git("rev-list", "--parents", "-n", "1", merged).split()) == 3
    server.checks = {head: GREEN, merged: BUSY}
    assert server.tick() == ""


def test_the_same_content_from_a_head_behind_main_waits(server):
    """The head lacks a commit of main, so its CI ran on a merge made then, which
    may not be the head's content, even if the two trees agree today."""
    head = server.pull_request()
    server.git("commit", "-q", "--allow-empty", "-m", "main moved")
    merged = server.merge()
    assert server.git("rev-parse", f"{merged}^{{tree}}") == server.git(
        "rev-parse", f"{head}^{{tree}}"
    )
    server.checks = {head: GREEN, merged: BUSY}
    assert server.tick() == ""


@pytest.mark.parametrize("state", [RUNNING, FAILED, SKIPPED, None])
def test_a_pull_request_without_every_check_green_is_no_proof(server, state):
    head = server.pull_request()
    merged = server.merge()
    there = {**GREEN, "pytest": state} if state else {"build-test": OK}
    server.checks = {head: there, merged: BUSY}
    assert server.tick() == ""


@pytest.mark.parametrize("state", [RUNNING, FAILED])
def test_a_red_pull_request_is_no_proof_while_main_lists_few_checks(server, state):
    """GitHub creates main's check runs one by one: the first may be alone."""
    head = server.pull_request()
    merged = server.merge()
    server.checks = {
        head: {"format-check": OK, "build-test": state},
        merged: {"format-check": RUNNING},
    }
    assert server.tick() == ""


@pytest.mark.parametrize("other", [RUNNING, FAILED])
def test_two_runs_of_a_check_must_both_be_green(server, other):
    head = server.pull_request()
    merged = server.merge()
    server.checks = {head: {**GREEN, "pytest": [OK, other]}, merged: BUSY}
    assert server.tick() == ""


def test_an_empty_ignore_list_waits_for_the_image_too(server):
    head = server.pull_request()
    merged = server.merge()
    server.checks = {head: GREEN, merged: BUSY}
    assert server.tick(AUTODEPLOY_IGNORE="") == ""


def test_github_silent_on_the_pull_request_is_no_proof(server):
    head = server.pull_request()
    merged = server.merge()
    server.checks = {head: "unreachable", merged: BUSY}
    assert server.tick() == ""


def test_a_failure_on_main_stops_a_merge_its_pull_request_passed(server):
    head = server.pull_request()
    merged = server.merge()
    server.checks = {head: GREEN, merged: {"build-test": FAILED, "pytest": RUNNING}}
    assert server.tick() == ""
    server.checks[merged] = GREEN
    assert server.tick() == "", "a commit that failed is not tried again"


def test_a_merge_waits_until_its_ci_exists(server):
    head = server.pull_request()
    server.merge()
    server.checks = {head: GREEN}
    assert server.tick() == ""


def second_merge(server, there=GREEN, runs=WAITING, before=BUSY):
    """A merge made while the CI of the previous commit of main still runs."""
    previous = server.commit("previous merge")
    head = server.pull_request()
    merged = server.merge()
    server.checks = {previous: before, head: there, "runs": {merged: runs}}
    return merged


def test_a_merge_whose_ci_waits_its_turn_does_not_wait(server):
    """GitHub runs one CI at a time on main: the second of two merges has a run,
    and no check, until the first one's CI ends."""
    merged = second_merge(server)
    assert server.tick() == merged


@pytest.mark.parametrize(
    "there",
    [{**GREEN, "pytest": RUNNING}, {"build-test": OK}, {}, "unreachable"],
)
def test_a_waiting_ci_needs_every_check_of_the_pull_request_green(server, there):
    second_merge(server, there=there)
    assert server.tick() == ""


@pytest.mark.parametrize("before", [{}, "unreachable"])
def test_a_waiting_ci_needs_the_checks_of_the_previous_commit(server, before):
    second_merge(server, before=before)
    assert server.tick() == ""


@pytest.mark.parametrize("run", [("push", "completed"), ("pull_request", "pending")])
def test_only_a_waiting_run_of_main_counts(server, run):
    second_merge(server, runs=[run])
    assert server.tick() == ""


def test_an_empty_ignore_list_waits_for_the_image_of_a_waiting_ci(server):
    there = {"build-test": OK, "pytest": OK}
    second_merge(server, there=there, before={**BUSY, "publish-image": RUNNING})
    assert server.tick(AUTODEPLOY_IGNORE="") == ""


def test_a_waiting_ci_proves_nothing_for_other_content(server):
    head = server.pull_request()
    previous = server.commit("main moved")
    merged = server.merge()
    server.checks = {previous: BUSY, head: GREEN, "runs": {merged: WAITING}}
    assert server.tick() == ""


def test_a_direct_push_whose_ci_waits_its_turn_waits(server):
    previous = server.commit("previous merge")
    pushed = server.commit("direct push")
    server.checks = {previous: BUSY, "runs": {pushed: WAITING}}
    assert server.tick() == ""


def test_github_silent_on_the_runs_waits(server):
    second_merge(server)
    server.checks["runs"] = "unreachable"
    assert server.tick() == ""


@pytest.mark.parametrize("state", [RUNNING, FAILED])
def test_the_published_image_is_neither_waited_for_nor_read(server, state):
    pushed = server.commit("direct push")
    server.checks = {pushed: {**GREEN, "publish-image": state}}
    assert server.tick() == pushed


@pytest.mark.parametrize("state", [RUNNING, FAILED])
def test_an_empty_ignore_list_reads_the_image_again(server, state):
    pushed = server.commit("direct push")
    server.checks = {pushed: {**GREEN, "publish-image": state}}
    assert server.tick(AUTODEPLOY_IGNORE="") == ""


def test_a_direct_push_waits_for_its_ci(server):
    pushed = server.commit("direct push")
    server.checks = {pushed: BUSY}
    assert server.tick() == ""
    server.checks[pushed] = GREEN
    assert server.tick() == pushed


def test_what_the_deploy_command_says_goes_to_github(server):
    gh = server.root / "bin/gh"
    log = server.root / "statuses"
    gh.write_text(
        gh.read_text().replace(
            'if "/check-runs" not in url:\n',
            'if url.endswith("/deployments"):\n    print(7)\n'
            'if "/statuses" in url:\n'
            f'    print(*sys.argv[2:], file=open("{log}", "a"))\n'
            'if "/check-runs" not in url:\n',
        )
    )
    command = server.root / "deploy"
    says = 'echo "public address ok" > "$DEPLOY_NOTE"\n'
    command.write_text(command.read_text() + says)
    pushed = server.commit("first")
    server.checks = {pushed: GREEN}
    assert server.tick() == pushed
    assert "(public address ok)" in log.read_text()
    # a command that says nothing leaves no trace of the one before
    command.write_text(command.read_text().replace(says, ""))
    log.unlink()
    pushed = server.commit("second")
    server.checks = {pushed: GREEN}
    assert server.tick() == pushed
    assert "state=success" in log.read_text() and "public" not in log.read_text()

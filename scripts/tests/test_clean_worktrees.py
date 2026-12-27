"""scripts/clean_worktrees.py (issue #771): what it removes, and above all what
it leaves, on real git repositories in a temporary directory."""

from __future__ import annotations

import importlib.util
import os
import subprocess
import sys
import time
from pathlib import Path

import pytest

SCRIPT = Path(__file__).resolve().parents[1] / "clean_worktrees.py"
spec = importlib.util.spec_from_file_location("clean_worktrees", SCRIPT)
cw = importlib.util.module_from_spec(spec)
sys.modules["clean_worktrees"] = cw
spec.loader.exec_module(cw)


def run(*args, cwd):
    subprocess.run(args, cwd=cwd, check=True, capture_output=True)


@pytest.fixture
def repo(tmp_path):
    main = tmp_path / "repo"
    main.mkdir()
    run("git", "init", "-q", "-b", "main", cwd=main)
    run("git", "config", "user.email", "t@example.com", cwd=main)
    run("git", "config", "user.name", "t", cwd=main)
    (main / ".gitignore").write_text("build/\n.claude/\n")
    run("git", "add", ".gitignore", cwd=main)
    run("git", "commit", "-qm", "first", cwd=main)
    return main


def worktree(repo: Path, name: str, age_hours: float = 48.0) -> Path:
    path = repo / ".claude" / "worktrees" / name
    run("git", "worktree", "add", "-q", "-b", name, str(path), cwd=repo)
    then = time.time() - age_hours * 3600.0
    os.utime(path / ".git", (then, then))
    return path


def commit(path: Path) -> None:
    (path / "work.txt").write_text("work\n")
    run("git", "add", "work.txt", cwd=path)
    run("git", "commit", "-qm", "work", cwd=path)


def clean(repo, apply=True):
    return cw.clean(repo, "main", 24.0, apply, fetch=False)


def test_a_merged_worktree_goes_with_its_build_tree_and_its_branch_stays(repo):
    path = worktree(repo, "done")
    commit(path)
    run("git", "merge", "-q", "done", cwd=repo)
    (path / "build").mkdir()
    (path / "build" / "big.o").write_text("object")
    assert clean(repo) == 0
    assert not path.exists()
    run("git", "rev-parse", "--verify", "done", cwd=repo)


def test_without_apply_nothing_moves(repo, capsys):
    path = worktree(repo, "done")
    assert clean(repo, apply=False) == 0
    assert path.exists()
    assert "would remove done" in capsys.readouterr().out


@pytest.mark.parametrize(
    "why", ["unmerged", "untracked", "modified", "young", "locked"]
)
def test_what_is_left_alone(repo, capsys, why):
    path = worktree(repo, "kept", age_hours=1.0 if why == "young" else 48.0)
    if why == "unmerged":
        commit(path)
    elif why == "untracked":
        (path / "notes.txt").write_text("not committed")
    elif why == "modified":
        (path / ".gitignore").write_text("changed\n")
    elif why == "locked":
        run("git", "worktree", "lock", str(path), cwd=repo)
    assert clean(repo) == 0
    assert path.exists()
    assert "keep    kept" in capsys.readouterr().out


def test_a_worktree_outside_the_agents_directory_is_never_looked_at(repo, tmp_path):
    prod = tmp_path / "prod"
    run("git", "worktree", "add", "-q", "-b", "prod", str(prod), cwd=repo)
    os.utime(prod / ".git", (0, 0))
    assert clean(repo) == 0
    assert prod.exists() and repo.exists()


def test_a_directory_git_does_not_know_is_reported_not_deleted(repo, capsys):
    stray = repo / ".claude" / "worktrees" / "stray"
    stray.mkdir(parents=True)
    assert clean(repo) == 0
    assert stray.exists()
    assert "unknown stray" in capsys.readouterr().out


def sleeper(path: Path, name: str) -> subprocess.Popen:
    """A process in `path` whose command line carries `name`."""
    return subprocess.Popen(
        [sys.executable, "-c", "import time; time.sleep(60)", name], cwd=path
    )


def test_a_dev_server_is_stopped_and_any_other_process_keeps_the_worktree(repo):
    served, used = worktree(repo, "served"), worktree(repo, "used")
    vite, other = sleeper(served, "node_modules/.bin/vite"), sleeper(used, "editor")
    try:
        assert clean(repo) == 0
        assert vite.wait(timeout=10) != 0
        assert not served.exists()
        assert other.poll() is None
        assert used.exists()
    finally:
        for p in (vite, other):
            p.kill()
            p.wait()

#!/usr/bin/env python3
"""Remove the agent worktrees whose work is merged, and the dev servers left
running in them (issue #771: 36 GB of merged worktrees, each with its own build
tree, and Vite servers recreating files in directories already deleted).

    scripts/clean_worktrees.py            say what would be removed, and why not
    scripts/clean_worktrees.py --apply    remove it

Only the directories under .claude/worktrees/ are looked at: never the main
checkout, never ~/quant-modeling-prod. A worktree goes when all of this holds:

- its commit is contained in origin/main (fetched first; --no-fetch skips it);
- it has no uncommitted change and no untracked file that git does not ignore
  (a build tree is ignored, so it goes with the worktree);
- it is not locked, and not younger than --min-age-hours (24): an agent that
  has just started has a clean tree on origin/main, like a finished one;
- no process runs in it, dev servers (vite, esbuild, uvicorn) apart, which are
  stopped first.

The branch is kept: `git worktree remove` deletes a directory, not commits. A
directory under .claude/worktrees/ that git does not know is reported, never
deleted.
"""

from __future__ import annotations

import argparse
import os
import re
import signal
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

DEV_SERVER = re.compile(r"(^|[/\s])(vite|esbuild|uvicorn)(\.js)?(\s|$)")


def git(repo: Path, *args: str, check: bool = True) -> subprocess.CompletedProcess:
    return subprocess.run(
        ["git", "-C", str(repo), *args], check=check, capture_output=True, text=True
    )


@dataclass
class Process:
    pid: int
    command: str

    @property
    def dev_server(self) -> bool:
        return DEV_SERVER.search(self.command) is not None


@dataclass
class Worktree:
    path: Path
    head: str = ""
    branch: str = "(detached)"
    locked: bool = False
    processes: list[Process] = field(default_factory=list)
    keep: list[str] = field(default_factory=list)  # why it stays; empty: it goes


def listed(repo: Path) -> list[Worktree]:
    """Every worktree git knows, the main checkout first."""
    out: list[Worktree] = []
    for line in git(repo, "worktree", "list", "--porcelain").stdout.splitlines():
        key, _, value = line.partition(" ")
        if key == "worktree":
            out.append(Worktree(Path(value)))
        elif key == "HEAD":
            out[-1].head = value
        elif key == "branch":
            out[-1].branch = value.removeprefix("refs/heads/")
        elif key == "locked":
            out[-1].locked = True
    return out


def processes_in(directory: Path, proc: Path = Path("/proc")) -> list[Process]:
    """This user's processes whose working directory is inside `directory`
    (a deleted one included: Linux appends " (deleted)" to the link)."""
    found = []
    for entry in proc.iterdir():
        if not entry.name.isdigit() or int(entry.name) == os.getpid():
            continue
        try:
            cwd = Path(os.readlink(entry / "cwd").removesuffix(" (deleted)"))
            command = (entry / "cmdline").read_bytes().replace(b"\0", b" ").decode()
        except (OSError, UnicodeDecodeError):
            continue  # gone meanwhile, or another user's
        if cwd == directory or directory in cwd.parents:
            found.append(Process(int(entry.name), command.strip()))
    return sorted(found, key=lambda p: p.pid)


def judge(repo: Path, tree: Worktree, base: str, min_age_hours: float) -> None:
    """Fills `tree.keep` with every reason to leave the worktree alone."""
    if tree.locked:
        tree.keep.append("locked")
    if not tree.path.is_dir():
        tree.keep.append("its directory is gone (git worktree prune)")
        return
    merged = git(repo, "merge-base", "--is-ancestor", tree.head, base, check=False)
    if merged.returncode != 0:
        tree.keep.append(f"not merged into {base}")
    if git(tree.path, "status", "--porcelain").stdout.strip():
        tree.keep.append("uncommitted or untracked files")
    # The .git file is written once, when the worktree is made.
    age = (time.time() - (tree.path / ".git").stat().st_mtime) / 3600.0
    if age < min_age_hours:
        tree.keep.append(f"made {age:.1f} h ago")
    tree.processes = processes_in(tree.path)
    users = [p for p in tree.processes if not p.dev_server]
    if users:
        more = f" and {len(users) - 1} more" if len(users) > 1 else ""
        tree.keep.append(f"in use by {users[0].pid} ({users[0].command[:60]}){more}")


def stop(processes: list[Process], grace_s: float = 5.0) -> None:
    for p in processes:
        try:
            os.kill(p.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
    deadline = time.monotonic() + grace_s
    while time.monotonic() < deadline:
        if not any(Path(f"/proc/{p.pid}").exists() for p in processes):
            return
        time.sleep(0.1)


def clean(repo: Path, base: str, min_age_hours: float, apply: bool, fetch: bool) -> int:
    if fetch:
        git(repo, "fetch", "--quiet", "origin")
    everything = listed(repo)
    root = everything[0].path / ".claude" / "worktrees"
    trees = [t for t in everything[1:] if root in t.path.parents]
    failed = 0
    for tree in trees:
        judge(repo, tree, base, min_age_hours)
        name = f"{tree.path.relative_to(root)} [{tree.branch}]"
        if tree.keep:
            print(f"keep    {name}: {'; '.join(tree.keep)}")
            continue
        servers = "".join(f", stopping {p.pid}" for p in tree.processes)
        if not apply:
            print(f"would remove {name}{servers}")
            continue
        stop(tree.processes)
        # --force only because of the ignored files (build trees); the status
        # checked above is read again, in case something changed meanwhile.
        if git(tree.path, "status", "--porcelain").stdout.strip():
            print(f"keep    {name}: changed while being checked")
            continue
        done = git(repo, "worktree", "remove", "--force", str(tree.path), check=False)
        if done.returncode:
            failed += 1
            print(f"FAILED  {name}: {done.stderr.strip()}")
        else:
            print(f"removed {name}{servers}")
    known = {t.path for t in trees}
    for path in sorted(root.iterdir()) if root.is_dir() else []:
        if path.is_dir() and path not in known:
            if not any(path in t.parents for t in known):
                print(f"unknown {path.name}: not a worktree of git, left as it is")
    return 1 if failed else 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--apply", action="store_true", help="remove, not only say")
    parser.add_argument("--base", default="origin/main")
    parser.add_argument("--min-age-hours", type=float, default=24.0)
    parser.add_argument("--no-fetch", action="store_true")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    return clean(repo, args.base, args.min_age_hours, args.apply, not args.no_fetch)


if __name__ == "__main__":
    sys.exit(main())

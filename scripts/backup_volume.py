"""Writes the data volume as a .tgz on the standard output, for backup_data.sh.

    docker run ... python backup_volume.py /data > qm_data.tgz

It runs in the application's own image, beside the live API. A plain `tar` of
the live volume is not a backup of the trial ledger: SQLite in WAL mode spreads
a database over three files, and `tar` reads them at different moments. Each
database is therefore copied with SQLite's online backup API, which reads one
consistent state and holds up no writer, and the copy is checked before it goes
in. The JSON stores are replaced whole on every write (`api/app/storage.py`):
each is opened once, and read to the end of the version opened. An account
deleted meanwhile is not an error.
"""

from __future__ import annotations

import os
import sqlite3
import sys
import tarfile
import tempfile
from contextlib import closing
from pathlib import Path
from typing import BinaryIO

#: The GPU kernels: a cache, filled again from the image and by compiling. The exotic
#: desk's report and the days it keeps: computed again from the stored closes.
LEFT_OUT = {"kernels", "desk"}
DATABASE = ".sqlite3"
#: SQLite's side files, already in the copy, and writes not finished yet.
PARTIAL = (f"{DATABASE}-wal", f"{DATABASE}-shm", f"{DATABASE}-journal", ".tmp")


def _add_database(tar: tarfile.TarFile, path: Path, name: str) -> None:
    with tempfile.TemporaryDirectory() as scratch:
        copy = Path(scratch) / path.name
        with (
            closing(sqlite3.connect(path, timeout=60)) as live,
            closing(sqlite3.connect(copy)) as target,
        ):
            live.backup(target)
            answer = target.execute("PRAGMA integrity_check").fetchone()[0]
        if answer != "ok":
            raise RuntimeError(f"{name} is damaged: {answer}")
        member = tar.gettarinfo(copy, name)
        original = path.stat()
        member.uid, member.gid = original.st_uid, original.st_gid
        member.mode = original.st_mode & 0o7777
        member.uname = member.gname = ""
        with copy.open("rb") as content:
            tar.addfile(member, content)


def _add_file(tar: tarfile.TarFile, path: Path, name: str) -> None:
    """Size and content from one open file: `tar.add` takes them in two steps,
    and a store replaced in between was cut to its former size."""
    with path.open("rb") as content:
        tar.addfile(tar.gettarinfo(fileobj=content, arcname=name), content)


def write_archive(root: Path, out: BinaryIO) -> int:
    """Archives `root` and returns the number of files written."""
    files: list[Path] = []
    databases: list[Path] = []
    with tarfile.open(fileobj=out, mode="w|gz") as tar:

        def unreadable(error: OSError) -> None:
            # os.walk would skip the directory in silence. One that is gone went
            # with its last file (`storage.delete`); the root cannot.
            gone = isinstance(error, FileNotFoundError)
            if not gone or Path(error.filename) == root:
                raise error

        for folder, subfolders, names in os.walk(root, onerror=unreadable):
            here = Path(folder)
            if here == root:
                subfolders[:] = [d for d in subfolders if d not in LEFT_OUT]
            try:
                tar.add(here, f"./{here.relative_to(root)}", recursive=False)
            except FileNotFoundError:
                continue
            for name in names:
                if name.endswith(DATABASE):
                    databases.append(here / name)
                elif not name.endswith(PARTIAL):
                    files.append(here / name)
        written = 0
        # The databases last: the ledger's cursor (`trial_ledger.stated.json`)
        # must not be ahead of the ledger it is restored with.
        for path in files:
            try:
                _add_file(tar, path, f"./{path.relative_to(root)}")
            except FileNotFoundError:
                continue
            written += 1
        for path in databases:
            _add_database(tar, path, f"./{path.relative_to(root)}")
            written += 1
    return written


if __name__ == "__main__":
    count = write_archive(Path(sys.argv[1]), sys.stdout.buffer)
    if count == 0:
        sys.exit("the volume holds no file: nothing to back up")
    print(f"{count} files", file=sys.stderr)

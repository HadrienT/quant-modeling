#!/usr/bin/env bash
# Can the production container start with its option history settings, and will
# it find the files? deploy.sh and restore_data.sh ask before they touch the
# running site: Docker refuses to start a container whose mounted folder is
# missing. The values are those compose resolves (quotes, comments, ~, relative
# paths, the shell's variables), read as api/app/option_history.py reads them.
set -euo pipefail
cd "$(dirname "$0")/.."

docker compose -f docker-compose.prod.yml config --format json | python3 -c '
import json, sys
from pathlib import Path

app = json.load(sys.stdin)["services"]["app"]
source = (app["environment"].get("QM_OPTION_HISTORY") or "").strip().lower() or "postgres"
folder = Path(next(v["source"] for v in app["volumes"] if v["target"] == "/data/option-files"))
if source not in ("postgres", "files"):
    sys.exit(f"✗ QM_OPTION_HISTORY={source}: postgres or files")
if not folder.is_dir():
    sys.exit(f"✗ {folder} is not a folder: correct QM_OPTION_FILES_DIR in .env, or empty it to read Postgres")
if source == "files" and not (folder / "chain_history").is_dir():
    sys.exit(f"✗ QM_OPTION_HISTORY=files and {folder} holds no chain_history: "
             "set QM_OPTION_FILES_DIR in .env to the PARQUET_DIR of data-ingest")
if source == "files":
    # The container runs as a user of its own, who only has the rights of the others.
    for path in (folder, *(p for t in ("chain_history", "chain_history_iv") for p in (folder / t).rglob("*"))):
        needed = 0o005 if path.is_dir() else 0o004
        if path.stat().st_mode & needed != needed:
            sys.exit(f"✗ {path} cannot be read by the container: "
                     "`ingest parquet-copy copy` in data-ingest, or chmod -R a+rX as its owner")
'

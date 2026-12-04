#!/usr/bin/env bash
#
# Kept for the habit: scripts/test_affected.py now writes the log itself
# (issue #434), so this only runs it.
#
#   scripts/test_run.sh [test_affected.py arguments, e.g. --pr]
#   scripts/test_watch.py            # in a second terminal
#
# Logs go to <build dir>/test-runs/ (build-cuda/ if it exists, else build/),
# one per run, timestamped; latest.log points at the newest. The last line
# is "exit <status>". The terminal gets test_affected.py's compact summary.
# The exit status is test_affected.py's.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
exec "$ROOT_DIR/scripts/test_affected.py" "$@"

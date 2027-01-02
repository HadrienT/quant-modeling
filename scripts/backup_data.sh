#!/usr/bin/env bash
# Dump the self-hosted data (accounts, portfolios, trial ledger): the volume
# `qm_data`, less the GPU kernel cache and the exotic desk's report. Nobody else backs it up.
#
#   scripts/backup_data.sh /mnt/offsite/quant
#
# Installed as a systemd timer (deploy/RUNBOOK.md §5). Safe beside the live site:
# scripts/backup_volume.py says how the databases are copied. The archive appears
# under its name only once whole and readable, so a failed run never replaces nor
# prunes a good one: when every run fails, the old archives stay. It holds
# password hashes: only its owner can read it. Restore with
# scripts/restore_data.sh, and test it: a backup never restored is not a backup.
set -euo pipefail

DEST="${1:?usage: backup_data.sh <destination-dir>}"
VOLUME="${QM_DATA_VOLUME:-quant-modeling-prod_qm_data}"
CONTAINER="${QM_CONTAINER:-quant-modeling}"
# The privacy page states this duration (ProcessingTable.tsx).
KEEP_DAYS="${QM_BACKUP_KEEP_DAYS:-14}"
HERE="$(cd "$(dirname "$0")" && pwd)"

umask 077
mkdir -p "$DEST"

if ! docker volume inspect "$VOLUME" >/dev/null 2>&1; then
  echo "✗ volume '$VOLUME' not found: is the prod stack up?" >&2
  exit 1
fi
# The image the site runs: already on the machine, with the Python and the user
# that own the data.
if ! image="$(docker inspect -f '{{.Image}}' "$CONTAINER" 2>/dev/null)"; then
  echo "✗ container '$CONTAINER' not found: is the prod stack up?" >&2
  exit 1
fi

file="$DEST/qm_data-$(date +%F).tgz"
partial="$file.partial"
trap 'rm -f "$partial"' EXIT

# Not read-only: SQLite needs its side files to read a database in WAL mode.
# `ionice -c 3`: the disk only when nothing else asks for it. Set in the container,
# whose processes are the daemon's children: the unit's own setting stops at the
# docker client. The disk's scheduler must know priorities (mq-deadline, bfq).
docker run --rm --network none --entrypoint ionice \
  -v "$VOLUME:/data" -v "$HERE/backup_volume.py:/backup_volume.py:ro" \
  "$image" -c 3 nice -n 19 python /backup_volume.py /data >"$partial"

tar tzf "$partial" >/dev/null
mv "$partial" "$file"

# An hour of slack: the timer does not start at the same second every night.
find "$DEST" -maxdepth 1 -name 'qm_data-*.tgz' \
  -mmin "+$((KEEP_DAYS * 1440 - 60))" -delete
# Left by a run that was killed, on another day.
find "$DEST" -maxdepth 1 -name 'qm_data-*.tgz.partial' -mmin +1440 -delete
echo "✓ $VOLUME → $file ($(du -h "$file" | cut -f1))"

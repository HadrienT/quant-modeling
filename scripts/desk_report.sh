#!/usr/bin/env bash
# One run of the exotic desk's report (the /desk page), in the image the site runs.
# Airflow (~/data-ingest, DAG `exotic_desk_report`) starts it once the implied vols of
# a session are stored, over SSH, with a key whose forced command is this script
# (scripts/install_desk_access.sh). By hand, from the production directory:
#
#   scripts/desk_report.sh
#
# What it takes and how to check it: deploy/RUNBOOK.md, "The exotic desk's report".
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."
exec docker compose -f docker-compose.prod.yml --profile desk run --rm --no-deps -T desk </dev/null

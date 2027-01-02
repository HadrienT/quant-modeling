#!/usr/bin/env bash
# Lets Airflow (~/data-ingest, DAG `exotic_desk_report`) start the exotic desk's report
# on this host, and nothing else. Same pattern as AgenticEnv's install-refresh-access.sh.
#
# 1. A new ed25519 key, made for this purpose only.
# 2. Its public half in ~/.ssh/authorized_keys with `restrict` (no shell, no tty, no
#    forwarding), `from=` the Docker networks only, and a forced command: whatever the
#    client sends, the key runs scripts/desk_report.sh of this directory.
# 3. The Airflow connection `exotic_desk_ssh` (private key + this host's key) in the
#    data-ingest scheduler; the local copy of the private key is then deleted.
#
# Re-running replaces the key. From the production directory, without sudo:
#
#   cd ~/quant-modeling-prod && scripts/install_desk_access.sh
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HOST_IP="${QM_DESK_HOST_IP:-172.17.0.1}"       # the host as containers reach it
FROM_NETS="${QM_DESK_FROM:-172.16.0.0/12}"     # Docker's default address pools
SCHEDULER="${QM_AIRFLOW_SCHEDULER:-data-ingest-airflow-scheduler-1}"
HOST_KEY="${QM_DESK_HOST_KEY:-/etc/ssh/ssh_host_ed25519_key.pub}"
CONN_ID="exotic_desk_ssh"
TAG="exotic-desk-report"
KEYS="$HOME/.ssh/authorized_keys"

# The key would otherwise run a checkout that is being edited, without the site's .env.
if [[ "$(basename "$REPO")" != "quant-modeling-prod" ]]; then
  echo "✗ run it from ~/quant-modeling-prod, not from $REPO" >&2
  exit 1
fi

work="$(mktemp -d)"
draft=""
trap 'rm -rf "$work" ${draft:+"$draft"}' EXIT

ssh-keygen -q -t ed25519 -N "" -C "$TAG" -f "$work/key"
host_key="$(cut -d' ' -f1,2 "$HOST_KEY")"
extra="$(python3 -c 'import json,sys; print(json.dumps({"private_key": open(sys.argv[1]).read(), "known_hosts": sys.argv[2]}))' \
  "$work/key" "$HOST_IP $host_key")"

mkdir -p "$HOME/.ssh" && chmod 700 "$HOME/.ssh"
touch "$KEYS" && chmod 600 "$KEYS"
# Written beside the file, then renamed over it: a full disk or a stop leaves the other
# keys as they were. `readlink`: the file may be a link. The former one is kept as .bak.
KEYS="$(readlink -f "$KEYS")"
draft="$(mktemp "$KEYS.XXXXXX")"
grep -v " $TAG\$" "$KEYS" > "$draft" || [[ $? -eq 1 ]]  # 1: no other key; 2: an error
echo "restrict,from=\"$FROM_NETS\",command=\"/bin/bash $REPO/scripts/desk_report.sh\" $(cat "$work/key.pub")" >> "$draft"
cp -p "$KEYS" "$KEYS.bak"
mv "$draft" "$KEYS"
echo "→ authorized_keys: forced command for $TAG"

docker exec "$SCHEDULER" airflow connections delete "$CONN_ID" >/dev/null 2>&1 || true
docker exec "$SCHEDULER" airflow connections add "$CONN_ID" \
  --conn-type ssh --conn-host "$HOST_IP" --conn-login "${USER:-$(id -un)}" \
  --conn-description "Starts the exotic desk's report on the host (forced command)" \
  --conn-extra "$extra" >/dev/null
echo "✓ Airflow connection $CONN_ID registered in $SCHEDULER"

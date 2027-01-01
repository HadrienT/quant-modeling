#!/usr/bin/env bash
# Build and (re)start the production stack from this worktree (blueprint WP 14).
#
#   ~/quant-modeling-prod/scripts/deploy.sh
#
# Idempotent, and safe on boot (the systemd unit calls it). Records the deployed
# commit in .env so that a bare `docker compose up -d` brings up the SAME image.
set -euo pipefail

cd "$(dirname "$0")/.."
COMPOSE=(docker compose -f docker-compose.prod.yml)

if [[ ! -f .env ]]; then
  echo "✗ .env is missing. Copy .env.placeholder and fill it in." >&2
  exit 1
fi

# Fast-forward to the remote when reachable. Non-fatal: on boot the network may
# not be up yet, and a stale checkout still deploys a working (older) site.
# Not when scripts/auto-deploy.sh calls (DEPLOY_NO_PULL=1: it deploys exactly
# the commit whose CI it checked), and not onto a commit it had to roll back —
# the boot unit runs this script, and must not bring that commit back.
rolled_back="$(cat "$(git rev-parse --absolute-git-dir)/autodeploy-failed" 2>/dev/null || true)"
if [[ -n "${DEPLOY_NO_PULL:-}" ]]; then
  :
elif git rev-parse --abbrev-ref --symbolic-full-name '@{u}' >/dev/null 2>&1; then
  git fetch --quiet 2>/dev/null || true
  if [[ -n "$rolled_back" && "$(git rev-parse '@{u}')" == "$rolled_back" ]]; then
    echo "⚠ $(git rev-parse --short '@{u}') was rolled back by auto-deploy — staying on $(git rev-parse --short HEAD)"
  else
    git merge --ff-only --quiet '@{u}' 2>/dev/null \
      && echo "→ synced with $(git rev-parse --abbrev-ref '@{u}')" \
      || echo "⚠ git pull skipped (offline or diverged) — deploying the current checkout"
  fi
fi

docker network inspect dataplatform >/dev/null 2>&1 || docker network create dataplatform

# The option history's mount: refuse here what Docker would refuse at the swap.
scripts/check_option_files.sh

COMMIT_SHA="$(git rev-parse --short HEAD)"
export COMMIT_SHA
echo "→ deploying $COMMIT_SHA"

# The tunnel is in the `tunnel` compose profile; include it once the token is set.
if grep -qE '^CLOUDFLARE_TUNNEL_TOKEN=.+' .env; then
  COMPOSE+=(--profile tunnel)
else
  echo "⚠ CLOUDFLARE_TUNNEL_TOKEN not set in .env — deploying 'app' only (see deploy/RUNBOOK.md §3)"
fi

# The commit deployed before this one: its image is kept for auto-deploy.sh's rollback.
previous="$(grep -E '^COMMIT_SHA=' .env | tail -1 | cut -d= -f2)"

# Each deploy tags its image with its commit, and `docker image prune` only removes
# untagged images, so old deploys piled up (~1 GB each). After a healthy deploy, keep
# this image and the previous one, remove the other commit-tagged ones. `docker rmi`
# without -f refuses any image a container still uses.
IMAGE=ghcr.io/hadrient/quant-modeling
remove_old_images() {
  [[ "$COMMIT_SHA" =~ ^[0-9a-f]{7,40}$ ]] || return 0
  local tag
  docker image ls "$IMAGE" --format '{{.Tag}}' | while read -r tag; do
    [[ "$tag" =~ ^[0-9a-f]{7,40}$ ]] || continue
    [[ "$tag" == "$COMMIT_SHA" || "$tag" == "$previous" ]] && continue
    docker rmi "$IMAGE:$tag" >/dev/null 2>&1 && echo "→ removed old image $tag" || true
  done
}

# The Infrastructure page's code figures (issue #404), counted here where the
# sibling repositories are checked out, and built into the front end.
python3 scripts/code_stats.py || echo "⚠ code stats skipped: the page shows — for them"

"${COMPOSE[@]}" build

# The GPU kernels of the Pricing page are compiled on the CPU while the image
# builds and baked into it (issue #560, web/Dockerfile.prod's kernel stage).
# What the image's synthetic inputs cannot reach (the service's rewriting of
# a request on the real market: a product's signed parts, a smoothed price
# run; 26 of the page's 219 requests, 3 to 5 s each on a first pricing) is
# compiled here, in the new image before the swap: the page's own requests on
# the default ticker's market, in a compile-only process (QM_KERNEL_COMPILE_
# ONLY): NVRTC and nvJitLink on the CPU, nothing launched, no GPU memory. The
# running container keeps serving. Only on a swap; QM_PREWARM=0 skips it.
running="$(docker inspect -f '{{.State.Running}} {{.Config.Image}}' quant-modeling 2>/dev/null || true)"
if [[ "${QM_PREWARM:-1}" == "1" && "$running" == "true "* && "$running" != "true $IMAGE:$COMMIT_SHA" ]]; then
  echo "→ compiling the Pricing page's missing GPU kernels in the new image (CPU only) before the swap"
  timeout "${QM_PREWARM_TIMEOUT:-20m}" "${COMPOSE[@]}" run --rm --no-deps -T \
    -e QM_KERNEL_WARMUP=0 -e QM_CALIBRATION_WARMUP=0 app \
    python -m api.app.kernel_warmup --compile --page \
    || echo "⚠ the kernel pass did not finish: a missing kernel compiles on its first request"
fi

# ── The public address (issue #1062) ─────────────────────────────────────────
# A tunnel that does not reconnect cuts the site off while the local gate below
# stays green. Asked before the swap too: what was already down is not this
# deployment's doing.
public="$(grep -E '^QM_PUBLIC_URL=' .env | tail -1 | cut -d= -f2- | tr -d "[:space:]\"'" || true)"
public="${public:-https://quant.tramonihadrien.com}"
public="${public%/}/health"
public_code=000
public_answers() { # public_answers TRIES: a 2xx within that many, 3 s apart
  local try
  for ((try = 1; try <= $1; try++)); do
    public_code="$(curl -s -o /dev/null -w '%{http_code}' --max-time 8 "$public" || true)"
    [[ "$public_code" == 2* ]] && return 0
    ((try == $1)) || sleep 3
  done
  return 1
}
tunnel_id() { docker inspect -f '{{.Id}}' quant-modeling-tunnel 2>/dev/null || true; }
tunnel_before=""
public_before=no
if [[ " ${COMPOSE[*]} " == *" --profile tunnel "* ]]; then
  tunnel_before="$(tunnel_id)"
  if public_answers 3; then public_before=yes; fi
fi

# One line on the public address, for the caller (auto-deploy.sh) and the log.
note() {
  echo "$1"
  if [[ -n "${DEPLOY_NOTE:-}" ]]; then echo "$1" >"$DEPLOY_NOTE"; fi
}

# The tunnel alone, as the commit deployed before this one defines it.
restore_tunnel() {
  local before status=1
  [[ -n "$previous" && "$previous" != "$COMMIT_SHA" ]] || return 1
  before="$(mktemp)"
  if git show "$previous:docker-compose.prod.yml" >"$before" 2>/dev/null; then
    docker compose --project-directory "$PWD" -f "$before" --profile tunnel \
      up -d --no-deps --force-recreate cloudflared && status=0
  fi
  rm -f "$before"
  return "$status"
}

# Fails when this deployment cut the public site off. Cloudflare answers 530
# while no tunnel is connected, and passes on the tunnel's own 502 when it does
# not reach the site. No answer (000) is the network; any other code, Cloudflare.
check_public() {
  if [[ " ${COMPOSE[*]} " != *" --profile tunnel "* ]]; then return 0; fi
  # Already down: what it answers now fails nothing, so do not wait long for it.
  local tries=30
  if [[ "$public_before" == no ]]; then tries=5; fi
  echo "→ waiting for $public"
  if public_answers "$tries"; then
    note "public address ok"
    return 0
  fi
  if [[ "$public_before" == no ]]; then
    note "⚠ public address down (HTTP $public_code), as before this deployment"
    return 0
  fi
  if [[ "$public_code" != 5* ]]; then
    note "⚠ no answer from the site (HTTP $public_code): the network or Cloudflare, not this deployment"
    return 0
  fi
  if [[ "$(tunnel_id)" != "$tunnel_before" ]]; then
    echo "✗ the tunnel was recreated and the public address answers HTTP $public_code" >&2
    docker logs --tail 20 quant-modeling-tunnel >&2 || true
    if ! restore_tunnel; then
      note "✗ public address down (HTTP $public_code) since the tunnel was recreated"
      return 1
    fi
    echo "→ previous tunnel back, waiting for $public"
    if public_answers 30; then
      note "✗ the new tunnel did not connect, the previous one is back"
      return 1
    fi
  fi
  if [[ "$public_code" != 502 ]]; then
    note "⚠ public address down (HTTP $public_code) with the tunnel from before: Cloudflare or the network"
    return 0
  fi
  note "✗ the tunnel does not reach the site (HTTP $public_code)"
  return 1
}

"${COMPOSE[@]}" up -d --remove-orphans

# Persist the tag so `docker compose up -d` (systemd unit, or a bare call) runs
# THIS image, not whatever ${COMMIT_SHA:-latest} last resolved to (e.g. :dev).
if grep -qE '^COMMIT_SHA=' .env; then
  sed -i "s/^COMMIT_SHA=.*/COMMIT_SHA=${COMMIT_SHA}/" .env
else
  printf '\nCOMMIT_SHA=%s\n' "${COMMIT_SHA}" >> .env
fi

# Health gate — poll the container's own healthcheck endpoint.
port="$(grep -E '^QM_WEB_PORT=' .env | cut -d= -f2)"; port="${port:-8091}"
echo -n "→ waiting for health on 127.0.0.1:${port} "
for _ in $(seq 1 60); do
  if curl -sf "http://127.0.0.1:${port}/health" >/dev/null 2>&1; then
    echo "ok"
    curl -s "http://127.0.0.1:${port}/health"; echo
    check_public || exit 1
    docker image prune -f >/dev/null
    remove_old_images
    echo "✓ deployed $COMMIT_SHA"
    exit 0
  fi
  echo -n "."
  sleep 2
done

echo " FAILED" >&2
"${COMPOSE[@]}" logs --tail 40 app >&2
exit 1
